// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Auto-restore for stomped content after a [Backout] integration.
//
// When a CL X_orig that stomped B's content is later backed out in A, the
// backout integrates cleanly to B but restores A's pre-X_orig content, not B's
// pre-stomp content (Vb_pre) -- the wrong result. This module classifies each
// file in the backout; where Vb_pre can be restored safely the caller rewrites
// the pending backout CL in place, otherwise the file surfaces as a blockage.
//
// Classification is state-based: each revision is {present, digest, type} or
// absent (deleted or never existed). Two states match iff both absent, or both
// present with the same digest -- one rule for every p4 action.

import { PerforceContext, IntegratedRecord, DescribeResult, FstatOpts, P4PathError, isExecP4Error } from '../common/perforce'
import { ContextualLogger, sanitizeError } from '../common/logger'
import { runAsCoreOp } from '../common/caller'
import { chunkByArgLength } from '../common/p4util'
import { mapLimited } from '../common/helper'
import { PendingChange } from './branch-interfaces'
import { RoboArgs } from './roboargs'
import { recordBackoutRestoreDecision } from './backout-restore-log'

export type BackoutFileClassification =
	'normal' |
	'restore-candidate' |
	'restore-blocked-by-edits' |
	'no-pre-rev' |
	'no-digest'

// State of a file at a particular revision (target side) or as of a particular
// CL (source side). 'absent' means the file does not exist at that point in
// history -- either it was deleted there, or it never existed there.
export type FileState =
	| { kind: 'present', digest: string, type: string, rev: number }
	| { kind: 'absent' }

export interface BackoutFileEntry {
	depotFileTarget: string       // e.g. //depot/B/F
	depotFileSource: string       // e.g. //depot/A/F (paired by stream-rebase)
	sourceAction: string          // action on the source side at X_orig
	classification: BackoutFileClassification
	nB: number | null             // revision in B where the stomp landed
	vBpreRev: number | null       // nB - 1
	vApreState?: FileState        // source at @(X_orig - 1)
	vApostState?: FileState       // source at @X_orig
	vBpreState?: FileState        // target at #(nB - 1)
	vBpostState?: FileState       // target at #nB
	reason?: string               // human-readable note for blockages
	// Coarse reason category for a blocked file, so the caller can word the block
	// message truthfully: 'edited' (a real stomp with edits/type/rename since),
	// 'unanalyzable' (couldn't locate the original's integration on B), 'no-digest'.
	reasonCategory?: 'edited' | 'unanalyzable' | 'no-digest'
}

// Per-file resolution of the "original target CL" (Y). 'found' carries the CL that
// integrated X_orig's content for this file; 'no-cover' means B has integration
// history for the file but none covers the X_orig source rev (the original's
// content was never integrated to B here -> not a stomp); 'unresolved' means we
// could not even determine the source rev at X_orig (fail closed -> block).
type PerFileYResult =
	| { kind: 'found', cl: number }
	| { kind: 'no-cover' }
	| { kind: 'unresolved' }

export interface BackoutAnalysis {
	abortReason: string | null    // non-null means do nothing (missing data, etc.)
	originalTargetCl: number | null // Y, the prior CL on B that integrated X_orig
	entries: BackoutFileEntry[]
	oversized?: boolean           // abortReason set because a CL is populate-sized
}

// Source-stream root path -> target-stream root path translation. Both look
// like //Depot/Stream/... -- we drop the trailing /... and swap the prefixes.
export function rebasePath(srcPath: string, srcRoot: string, tgtRoot: string): string {
	const srcRootTrimmed = srcRoot.replace(/\/\.\.\.$/, '')
	const tgtRootTrimmed = tgtRoot.replace(/\/\.\.\.$/, '')
	if (!srcPath.startsWith(srcRootTrimmed)) {
		return srcPath
	}
	return tgtRootTrimmed + srcPath.substring(srcRootTrimmed.length)
}

// Longest common directory prefix across the supplied depot paths. Used by the
// multi-hop translation step to figure out which stream a CL actually lives on
// when its files are above this edge's srcRoot (e.g. a backout on //Main/ being
// processed by a //DevB/ -> //DevC/ edge). Returns the prefix WITHOUT a trailing
// slash, so it can be fed straight into rebasePath as a root.
export function computeCommonDirPrefix(paths: string[]): string {
	if (paths.length === 0) return ''
	// Character-level longest common prefix (a substring-containment loop would
	// miss the '/'-boundary and settle mid-segment on sibling streams).
	let p = paths[0]
	for (let i = 1; i < paths.length; ++i) {
		const other = paths[i]
		const lim = Math.min(p.length, other.length)
		let j = 0
		while (j < lim && p[j] === other[j]) ++j
		p = p.substring(0, j)
		if (p === '') return ''
	}
	// Snap back to the last '/' so the prefix ends on a directory boundary: when
	// all paths are identical (cut the basename) or one continues past the prefix
	// mid-segment (//d/Stream vs //d/StreamX).
	const midSegment = paths.some(x => x.length > p.length && x[p.length] !== '/')
	if (midSegment || paths.every(x => x === p)) {
		const idx = p.lastIndexOf('/')
		return idx >= 0 ? p.substring(0, idx) : ''
	}
	return p
}

// Determine X_orig's upstream stream root by looking it up from a list of real
// stream roots: the longest one that contains all of X_orig's files. Uses the
// changelist's real depot paths (not a stream name parsed from the description),
// so it works the same in incognito mode. Returns '' if no stream root contains
// the files -- caller then tries a broader stream list (or blocks). We do NOT
// fall back to a common-dir prefix of the files: a CL touching only a subtree
// (e.g. several plugins under .../GameFeatures) makes that subtree the prefix,
// which is not a stream and sends the Y lookup looking at the wrong paths.
export function pickUpstreamRoot(xOrigPaths: string[], streamRoots: string[]): string {
	if (xOrigPaths.length === 0) return ''
	let best = ''
	for (const root of streamRoots) {
		const trimmed = root.replace(/\/\.\.\.$/, '').replace(/\/+$/, '')
		if (trimmed && trimmed.length > best.length && xOrigPaths.every(p => p.startsWith(trimmed + '/'))) {
			best = trimmed
		}
	}
	return best
}

// p4 actions that mean "the file does not exist at this revision."
const ABSENT_ACTIONS = new Set(['delete', 'move/delete', 'purge', 'archive'])

function fstatToState(record: any): FileState | { kind: 'no-digest', rev: number } {
	if (!record) return { kind: 'absent' }
	const action = String(record.headAction || record.action || '')
	if (action && ABSENT_ACTIONS.has(action)) {
		return { kind: 'absent' }
	}
	const digest = record.digest || record.headDigest || null
	const type = String(record.headType || record.type || '')
	const rev = parseInt(String(record.headRev || record.rev || 0), 10)
	if (!digest) {
		// File appears present but fstat -Ol didn't give a digest. Possible on
		// special filetypes or transient server issues. Caller treats this as
		// 'no-digest' classification rather than absent or present.
		return { kind: 'no-digest', rev: isNaN(rev) ? 0 : rev }
	}
	return { kind: 'present', digest, type, rev: isNaN(rev) ? 0 : rev }
}

// The analysis asks p4 about every file of a CL that can touch hundreds of files, so each question
// goes to p4 as one query over all the files rather than a command per file. queryMany splits the
// paths so no command line overflows and runs at most p4ParallelCommands pieces at once. If p4 reports an error for a
// path, which fails its whole piece, the piece's paths are asked one at a time with `one`, so the
// error costs only its path, as when each path had its own command. A piece that fails for any
// other reason (e.g. no connection) fails the query.
async function queryMany<T>(
	paths: string[],
	many: (chunk: string[]) => Promise<T[]>,
	one: (path: string) => Promise<T[]>,
	what: string,
	logger: ContextualLogger
): Promise<T[]> {
	const results = await mapLimited(chunkByArgLength(paths), RoboArgs.p4ParallelCommands, async chunk => {
		try {
			return await many(chunk)
		}
		catch (err) {
			if (!(err instanceof P4PathError)) {
				throw err
			}
			logger.warn(sanitizeError(`Backout restore: p4 ${what} of ${chunk.length} file(s) failed, asking for them one at a time: ${err.p4Error.trim()}`))
			const records: T[] = []
			for (const path of chunk) {
				records.push(...await one(path))
			}
			return records
		}
	})
	return results.flat()
}

// fstat records by depotFile. Each path names one file, at most once, so records key back to
// their path. A path with no file there has no record.
async function fstatByFile(
	p4: PerforceContext,
	paths: string[],
	includeDigest: boolean,
	one: (path: string, opts: FstatOpts) => Promise<any[]>,
	logger: ContextualLogger
): Promise<Map<string, any>> {
	// asked one at a time, a path is asked as it was when each had its own command
	const records = await queryMany(paths, chunk => p4.fstat(null, chunk, {quiet: true, includeDigest, skipMissing: true}),
		path => one(path, {quiet: true, includeDigest}), 'fstat', logger)
	const byFile = new Map<string, any>()
	for (const r of records) {
		if (r && r.depotFile) {
			byFile.set(r.depotFile, r)
		}
	}
	return byFile
}

// fstat that reads a file p4 errors on as absent
const fstatOrAbsent = (p4: PerforceContext) => (path: string, opts: FstatOpts) => p4.fstat(null, path, opts).catch(() => [])

// p4 integrated records for each target file (an empty list for a file with none). Records are
// matched on toFile, which must equal the target path exactly, as the classification requires.
async function integratedByTarget(
	p4: PerforceContext,
	tgtFiles: string[],
	logger: ContextualLogger
): Promise<Map<string, IntegratedRecord[]>> {
	const records = await queryMany(tgtFiles, chunk => p4.integrated(null, chunk, {quiet: true, skipMissing: true}),
		path => p4.integrated(null, path, {quiet: true}), 'integrated', logger)
	const byTarget = new Map<string, IntegratedRecord[]>(tgtFiles.map(f => [f, []]))
	for (const r of records) {
		byTarget.get(r.toFile)?.push(r)
	}
	return byTarget
}

// filelog records by depotFile, for "//path#begin,end" arguments. No inherited history (-i): it
// would add records for the files each one was branched from, which can't be told from a record
// for another file of the query. A file with no revisions in its range has no record.
async function filelogByFile(
	p4: PerforceContext,
	pathsWithRevs: string[],
	logger: ContextualLogger
): Promise<Map<string, any>> {
	const records = await queryMany(pathsWithRevs, chunk => p4.filelogMany(null, chunk, false, false),
		arg => p4.filelogMany(null, [arg], false, false), 'filelog', logger)
	const byFile = new Map<string, any>()
	for (const r of records as any[]) {
		if (r && r.depotFile) {
			byFile.set(r.depotFile, r)
		}
	}
	return byFile
}

// Match iff both absent, or both present with the same digest. Type is NOT
// compared here -- a filetype change across the stomp is handled by the
// dedicated type-change guard in analyzeBackout.
export function statesMatch(a: FileState, b: FileState): boolean {
	if (a.kind === 'absent' && b.kind === 'absent') return true
	if (a.kind === 'present' && b.kind === 'present') {
		return a.digest === b.digest
	}
	return false
}

// The source revision an integration of more than one source revision started from
// (0 for #none), or null for a single-revision integration, whose base is vApre's revision.
function integrationBaseRev(r: IntegratedRecord): number | null {
	const start = parseInt(String(r.startFromRev).replace(/^#/, ''), 10)
	const end = parseInt(String(r.endFromRev).replace(/^#/, ''), 10)
	const base = isNaN(start) ? 0 : start
	return isNaN(end) || end - base <= 1 ? null : base
}

// What findOriginalTargetCl reads from p4, fetched for all the files at once
interface OriginalTargetInputs {
	srcAtXOrig: Map<string, any>                        // fstat of each source file @X_orig, by depotFile
	integratedByTarget: Map<string, IntegratedRecord[]> // p4 integrated of each target file
}

async function fetchOriginalTargetInputs(
	p4Target: PerforceContext,
	p4Source: PerforceContext,
	xOrig: number,
	backoutFilePairs: { srcFile: string, tgtFile: string }[],
	includeDigest: boolean,
	logger: ContextualLogger
): Promise<OriginalTargetInputs> {
	// Only the classification needs digests: if p4 can't give one for a file, take the file
	// without it (the classification reads it as no-digest) rather than lose its rev
	const [srcAtXOrig, integrated] = await Promise.all([
		fstatByFile(p4Source, backoutFilePairs.map(p => `${p.srcFile}@${xOrig}`), includeDigest,
			(path, opts) => p4Source.fstat(null, path, opts).catch(err => {
				if (!opts.includeDigest) {
					throw err
				}
				return p4Source.fstat(null, path, {...opts, includeDigest: false})
			}), logger),
		integratedByTarget(p4Target, backoutFilePairs.map(p => p.tgtFile), logger),
	])
	return { srcAtXOrig, integratedByTarget: integrated }
}

// Find target CL Y on B that previously integrated X_orig. For each backout
// file, take its source rev as of X_orig, then walk B's `p4 integrated` records
// for one whose source range covers that rev and whose CL is strictly between
// X_orig and X_back. Most file matches wins; ties break to the most recent CL.
// Per-file (not a recent-changes window) so it isn't bounded by window size and
// works in incognito mode. Returns null if no candidate is found.
function findOriginalTargetCl(
	srcRoot: string,
	xOrig: number,
	xBack: number,
	backoutFilePairs: { srcFile: string, tgtFile: string }[],
	inputs: OriginalTargetInputs,
	logger: ContextualLogger,
	// Optional out-param: the per-file Y resolution, so the caller can classify each
	// file against the CL that actually integrated ITS X_orig content (integrations
	// can split across CLs) instead of one global majority. See PerFileYResult.
	perFileYOut?: Map<string, PerFileYResult>
): number | null {
	const srcRootTrimmed = srcRoot.replace(/\/\.\.\.$/, '')
	const clVotes = new Map<number, number>()
	for (const { srcFile, tgtFile } of backoutFilePairs) {
		// Source-file revision at X_orig -- captures "what was the file's rev
		// when the integration happened" so we can find the matching range.
		const fstat = inputs.srcAtXOrig.get(srcFile)
		const headRev = fstat && fstat.headRev
		const srcRevAtXOrig = headRev ? parseInt(String(headRev), 10) : NaN
		if (isNaN(srcRevAtXOrig)) {
			// Couldn't establish the source rev at X_orig -- fail closed: the caller
			// must block this file rather than assume it wasn't stomped.
			perFileYOut?.set(tgtFile, { kind: 'unresolved' })
			continue
		}

		const records = inputs.integratedByTarget.get(tgtFile) || []
		// Per-file votes: which CL integrated THIS file's X_orig content. Kept
		// separate from the global tally so a file integrated in a non-majority CL
		// still resolves correctly.
		const fileVotes = new Map<number, number>()
		for (const r of records) {
			// fromFile must be on the source-stream side
			if (!r.fromFile.startsWith(srcRootTrimmed)) {
				continue
			}
			const cl = Number(r.change)
			if (cl <= xOrig || cl === xBack) {
				continue
			}
			const startFromRev = parseInt(String(r.startFromRev).replace(/^#/, ''), 10)
			const endFromRev = parseInt(String(r.endFromRev).replace(/^#/, ''), 10)
			if (isNaN(endFromRev)) {
				continue
			}
			// Coverage check: source-file rev at X_orig must sit inside the
			// integrated range. startFromRev is the base the integration started
			// from, so the range is startFromRev+1..endFromRev. p4 reports #none for
			// a from-the-start integration, which parses to NaN: the range starts at 1.
			const lower = isNaN(startFromRev) ? 1 : startFromRev + 1
			if (lower <= srcRevAtXOrig && srcRevAtXOrig <= endFromRev) {
				clVotes.set(cl, (clVotes.get(cl) || 0) + 1)
				fileVotes.set(cl, (fileVotes.get(cl) || 0) + 1)
			}
		}
		// Resolve this file's Y: most votes, ties to the most recent CL. No covering
		// record means X_orig's content was never integrated to B here (not a stomp).
		let fileBest: number | null = null
		let fileBestVotes = -1
		for (const [cl, votes] of fileVotes) {
			if (votes > fileBestVotes || (votes === fileBestVotes && cl > (fileBest ?? -Infinity))) {
				fileBest = cl
				fileBestVotes = votes
			}
		}
		perFileYOut?.set(tgtFile, fileBest !== null ? { kind: 'found', cl: fileBest } : { kind: 'no-cover' })
	}

	if (clVotes.size === 0) {
		return null
	}
	// Pick the CL with the most votes; break ties by largest (most recent) CL.
	let best: number | null = null
	let bestVotes = -1
	for (const [cl, votes] of clVotes) {
		if (votes > bestVotes || (votes === bestVotes && cl > (best ?? -Infinity))) {
			best = cl
			bestVotes = votes
		}
	}
	if (best !== null) {
		logger.info(`Found candidate target CL ${best} via p4 integrated walk (${bestVotes}/${backoutFilePairs.length} files matched)`)
	}
	return best
}

// Derive the source-side original changelist from the backout CL's own reverted
// revisions. The [Backout] header's CL number may live several streams upstream,
// but the backout CL itself reverts concrete revisions on THIS stream: for each
// file it touches under srcRoot, the revision immediately before the backout
// revision is the content being undone here, and that revision's changelist is the
// original on this stream. Reading actual revision history makes this independent
// of how many intermediate streams the change cascaded through. Votes across files;
// ties break to the most recent CL. Returns null if nothing resolves.
// p4 describe of a stream populate (or any branch-wide CL) lists the entire
// stream -- hundreds of thousands of files -- and assembling that into a JS
// string overflows V8's String::kMaxLength (~512MB), throwing RangeError and
// taking the node down. Bound every describe whose CL we don't control: -m caps
// the file list at the server, so the output stays small no matter how big the
// CL is. Requesting maxFiles+1 both detects "too big" and, when within bounds,
// returns the complete untruncated list in a single call.
async function describeBounded(
	p4: PerforceContext,
	cl: number,
	maxFiles: number,
	logger: ContextualLogger
): Promise<DescribeResult | 'oversized' | null> {
	let desc: DescribeResult
	try {
		desc = await p4.describe(cl, { maxFiles: maxFiles + 1 })
	}
	catch (err) {
		// A CL number that doesn't exist on this server makes p4 describe throw
		// "no such changelist". This is normal for a backout that cascaded across
		// a server boundary: the [Backout] header carries the source server's CL
		// number verbatim, which means nothing here. Treat it as an absent CL so
		// the caller derives the original from the backout's own reverted
		// revisions instead of surfacing a spurious commit failure.
		if (isExecP4Error(err) && err[1].includes('no such changelist')) {
			logger.info(`Backout restore: CL ${cl} does not exist on this server; treating as absent`)
			return null
		}
		throw err
	}
	if (desc && desc.entries && desc.entries.length > maxFiles) {
		logger.warn(sanitizeError(`Backout restore: CL ${cl} touches more than ${maxFiles} files (likely a stream populate); skipping auto-restore`))
		return 'oversized'
	}
	return desc
}

async function deriveSourceOriginalFromBackout(
	p4Source: PerforceContext,
	srcRootTrimmed: string,
	xBack: number,
	maxFiles: number,
	logger: ContextualLogger
): Promise<number | null> {
	const xBackDescResult = await describeBounded(p4Source, xBack, maxFiles, logger)
	if (xBackDescResult === 'oversized') {
		return null
	}
	const xBackDesc = xBackDescResult
	if (!xBackDesc || !xBackDesc.entries || xBackDesc.entries.length === 0) {
		return null
	}
	const revertedFiles: string[] = []
	const priorRevPaths: string[] = []
	for (const entry of xBackDesc.entries) {
		const depotFile = entry.depotFile
		if (!depotFile.startsWith(srcRootTrimmed)) {
			continue
		}
		const backoutRev = Number(entry.rev)
		if (!Number.isInteger(backoutRev) || backoutRev < 2) {
			continue   // rev 1 has no prior revision to revert
		}
		revertedFiles.push(depotFile)
		priorRevPaths.push(`${depotFile}#${backoutRev - 1}`)
	}
	const priorRevs = await fstatByFile(p4Source, priorRevPaths, false, (path, opts) => p4Source.fstat(null, path, opts).catch(err => {
		logger.warn(sanitizeError(`Backout restore: fstat failed for ${path}: ${err}`))
		return []
	}), logger)
	const clVotes = new Map<number, number>()
	let voters = 0
	for (const depotFile of revertedFiles) {
		const rec = priorRevs.get(depotFile)
		const headChange = rec && rec.headChange
		const cl = headChange != null ? parseInt(String(headChange), 10) : NaN
		if (!isNaN(cl) && cl < xBack) {
			clVotes.set(cl, (clVotes.get(cl) || 0) + 1)
			++voters
		}
	}
	if (clVotes.size === 0) {
		return null
	}
	let best: number | null = null
	let bestVotes = -1
	for (const [cl, votes] of clVotes) {
		if (votes > bestVotes || (votes === bestVotes && cl > (best ?? -Infinity))) {
			best = cl
			bestVotes = votes
		}
	}
	if (best !== null) {
		logger.info(`Backout restore: derived effective original CL ${best} from backout CL ${xBack}'s reverted revisions (${bestVotes}/${voters} files agreed)`)
	}
	return best
}

// Decide whether to restore each file in the backout. xOrig is the CL being
// backed out (info.backoutSourceCl), xBack the CL doing the backout (info.cl).
//
// No restore-of-restore oscillation guard is needed: each backout is classified
// against B's current history, and the state signature only fires when that
// history was genuinely stomped. (edgebot.ts stamps a #ROBOMERGE-CONFLICT
// stomp-restore line for human auditing only; the analyzer ignores it.)
export async function analyzeBackout(args: {
	p4Target: PerforceContext
	p4Source: PerforceContext
	srcRoot: string
	tgtRoot: string
	xOrig: number
	xBack: number
	maxFiles: number
	logger: ContextualLogger
	// The bot's known stream roots, used by multi-hop translation to look up which
	// stream X_orig lives in instead of guessing it from the file paths.
	knownStreamRoots?: string[]
}): Promise<BackoutAnalysis> {
	const { p4Target, p4Source, srcRoot, tgtRoot, xBack, maxFiles, logger } = args
	const knownStreamRoots = args.knownStreamRoots || []
	let xOrig = args.xOrig

	// 1) Find Y: the CL on B that previously integrated X_orig.
	// xOrig (from info.backoutSourceCl) is the CL referenced by the [Backout]
	// header. In a same-stream backout it lives on srcRoot directly. In a
	// multi-hop cascade (Main -> DevB -> DevC) the header still points at the
	// upstream-most CL (Main) even when this edge is processing DevB -> DevC,
	// because the [Backout] description gets copied verbatim during integration.
	// When that happens we translate xOrig from the upstream stream down to the
	// srcRoot-side CL that integrated it, then continue the analysis against
	// the translated CL.
	const srcRootTrimmed = srcRoot.replace(/\/\.\.\.$/, '')
	const xOrigDescResult = await describeBounded(p4Source, xOrig, maxFiles, logger)
	if (xOrigDescResult === 'oversized') {
		return { abortReason: `original CL ${xOrig} touches more than ${maxFiles} files (likely a stream populate); too large to analyze for restore`, originalTargetCl: null, entries: [], oversized: true }
	}
	let xOrigDesc = xOrigDescResult

	// Can we anchor on xOrig (the [Backout] header CL) directly? Only if describe
	// returned entries AND some land under srcRoot. Otherwise the header CL is not
	// usable on THIS server: it may reference an upstream CL on another stream, or --
	// for a backout that cascaded across a server boundary -- a CL number that means
	// nothing on this server (describe comes back empty, or resolves to an unrelated
	// change). In every such case, derive the source-side original from the backout
	// CL's own reverted revisions, which are always local and valid, rather than
	// blocking on the unusable header CL.
	const xOrigHeaderEntries = (xOrigDesc && xOrigDesc.entries && xOrigDesc.entries.length > 0)
		? xOrigDesc.entries : null
	let isUnderSrcRoot = xOrigHeaderEntries !== null && xOrigHeaderEntries.some(e => e.depotFile.startsWith(srcRootTrimmed))
	if (!isUnderSrcRoot) {
		// The [Backout] header points at a CL we can't use directly here (upstream
		// stream, or a cross-server CL number), but the backout CL itself reverts
		// concrete revisions on THIS stream. Primary: read those reverted revisions to
		// get the source-side original directly -- robust no matter how many
		// intermediate streams (or server hops) the change cascaded through.
		let translated = await deriveSourceOriginalFromBackout(p4Source, srcRootTrimmed, xBack, maxFiles, logger)

		// Fallback: older single-hop translation. Resolve xOrig's upstream stream
		// root (from the bot's known roots, then the server's full registry, so it
		// works for a stream another bot manages) and find the srcRoot CL that
		// integrated xOrig directly from it. Only possible when we have xOrig's file
		// paths. Same-server assumption (no cross-server hop).
		if (translated === null && xOrigHeaderEntries) {
			const xOrigPaths = xOrigHeaderEntries.map(e => e.depotFile)
			let upstreamRoot = pickUpstreamRoot(xOrigPaths, knownStreamRoots)
			if (!upstreamRoot) {
				try {
					const serverStreams = await p4Source.streams()
					upstreamRoot = pickUpstreamRoot(xOrigPaths, Array.from(serverStreams.keys()))
				}
				catch (err) {
					logger.warn(sanitizeError(`multi-hop: p4 streams lookup failed for X_orig CL ${xOrig}: ${err}`))
				}
			}
			if (upstreamRoot && upstreamRoot.startsWith('//')) {
				const upstreamPairs = xOrigHeaderEntries.map(e => ({
					srcFile: e.depotFile,
					tgtFile: rebasePath(e.depotFile, upstreamRoot, srcRoot),
				}))
				logger.info(`Multi-hop: X_orig CL ${xOrig} lives on ${upstreamRoot}, translating to a CL on ${srcRootTrimmed}`)
				const upstreamInputs = await fetchOriginalTargetInputs(p4Source, p4Source, xOrig, upstreamPairs, false, logger)
				translated = findOriginalTargetCl(upstreamRoot, xOrig, xBack, upstreamPairs, upstreamInputs, logger)
			}
		}

		if (translated === null) {
			return { abortReason: `multi-hop: could not locate the ${srcRootTrimmed} revision backed out by CL ${xBack} (original CL ${xOrig})`, originalTargetCl: null, entries: [] }
		}
		xOrig = translated
		const translatedDescResult = await describeBounded(p4Source, xOrig, maxFiles, logger)
		if (translatedDescResult === 'oversized') {
			return { abortReason: `translated original CL ${xOrig} touches more than ${maxFiles} files (likely a stream populate); too large to analyze for restore`, originalTargetCl: null, entries: [], oversized: true }
		}
		xOrigDesc = translatedDescResult
		if (!xOrigDesc || !xOrigDesc.entries || xOrigDesc.entries.length === 0) {
			return { abortReason: `multi-hop: translated X_orig ${xOrig} has no file entries`, originalTargetCl: null, entries: [] }
		}
		isUnderSrcRoot = xOrigDesc.entries.some(e => e.depotFile.startsWith(srcRootTrimmed))
		if (!isUnderSrcRoot) {
			return { abortReason: `multi-hop: translated X_orig ${xOrig} still has no files under srcRoot ${srcRoot}`, originalTargetCl: null, entries: [] }
		}
		logger.info(`Multi-hop: continuing analysis with effective X_orig CL ${xOrig} on ${srcRootTrimmed}`)
	}

	// After anchoring, xOrigDesc is present: either the header CL described here,
	// or we translated to a local CL and re-described it (both null-checked above).
	if (!xOrigDesc) {
		return { abortReason: `X_orig CL ${xOrig} has no describe result on this server`, originalTargetCl: null, entries: [] }
	}

	// Include every source action in the Y lookup (not just edit/integrate) so
	// add/delete/move scenarios are analyzable. The xOrig < cl < xBack window plus
	// tie-breaking by max votes / max CL keeps a stray false match from winning.
	const backoutFilePairs = xOrigDesc.entries.map(e => ({
		srcFile: e.depotFile,
		tgtFile: rebasePath(e.depotFile, srcRoot, tgtRoot),
	}))

	const yInputs = await fetchOriginalTargetInputs(p4Target, p4Source, xOrig, backoutFilePairs, true, logger)
	const perFileY = new Map<string, PerFileYResult>()
	const Y = findOriginalTargetCl(srcRoot, xOrig, xBack, backoutFilePairs, yInputs, logger, perFileY)
	if (Y === null) {
		// No file resolved any integration of X_orig on B. We can't establish that a
		// stomp happened anywhere -- keep the conservative CL-level block rather than
		// mass-proceeding every file.
		return { abortReason: 'no-original-target-cl', originalTargetCl: null, entries: [] }
	}

	// 2) Per-file classification. Each step decides what it can for every file, and
	// the files still undecided go on to the next step, so each p4 query runs once
	// over all of them. A file is decided once it has an entry.
	type FileWork = {
		srcFile: string
		tgtFile: string
		sourceAction: string
		entry?: BackoutFileEntry
		Yf?: number
		onY?: IntegratedRecord
		nB?: number
		vBpreRev?: number
		states?: { vApreState: FileState, vApostState: FileState, vBpreState: FileState, vBpostState: FileState }
	}
	const files: FileWork[] = xOrigDesc.entries.map(e => ({
		srcFile: e.depotFile,
		tgtFile: rebasePath(e.depotFile, srcRoot, tgtRoot),
		sourceAction: String(e.action || ''),
	}))
	const undecided = () => files.filter(f => !f.entry)
	const decide = (f: FileWork, fields: Omit<BackoutFileEntry, 'depotFileTarget' | 'depotFileSource' | 'sourceAction'>) => {
		f.entry = { depotFileTarget: f.tgtFile, depotFileSource: f.srcFile, sourceAction: f.sourceAction, ...fields }
	}

	for (const f of files) {
		// Find the revision of tgtFile that landed in the original's integration.
		const integ = yInputs.integratedByTarget.get(f.tgtFile) || []

		// Resolve this file's original target CL (Yf). Prefer the global Y when the
		// file has a record there -- this preserves the original behaviour for every
		// file that landed at the majority CL (including moves, whose integrated
		// rev-range doesn't line up with the new path's source rev, so a coverage
		// check alone would miss them). Only files that did NOT land at the global Y
		// fall back to the per-file resolution: their own covering CL for a split
		// integration, or -- when the original's content was never integrated to B
		// here at all -- 'normal' (integration-anchored, immune to content that
		// recurs across backout / re-land churn; only ever proceeds, never restores).
		let Yf: number
		if (integ.find(r => Number(r.change) === Y && r.toFile === f.tgtFile)) {
			Yf = Y
		}
		else {
			const yres = perFileY.get(f.tgtFile)
			if (!yres || yres.kind === 'unresolved') {
				// Fail closed: couldn't determine where (or whether) X_orig hit B here.
				decide(f, {
					classification: 'no-pre-rev',
					nB: null, vBpreRev: null,
					reason: `could not locate the integration of CL ${xOrig} for ${f.tgtFile} on the target`,
					reasonCategory: 'unanalyzable',
				})
				continue
			}
			if (yres.kind === 'no-cover') {
				decide(f, {
					classification: 'normal',
					nB: null, vBpreRev: null,
					reason: `CL ${xOrig} content was never integrated to ${f.tgtFile}; not a stomp`,
				})
				continue
			}
			Yf = yres.cl
		}

		const onY = integ.find(r => Number(r.change) === Yf && r.toFile === f.tgtFile)
		if (!onY) {
			decide(f, {
				classification: 'no-pre-rev',
				nB: null, vBpreRev: null,
				reason: `no integrated record for ${f.tgtFile} on CL ${Yf}`,
				reasonCategory: 'unanalyzable',
			})
			continue
		}
		f.Yf = Yf
		f.onY = onY
	}

	// p4's integrated record reports endToRev as the rev BEFORE a move/delete
	// (not the rev the integration created). Plain delete via integrate is
	// fine, but move/delete via integrate reports the pre-delete content rev.
	// We can't tell from the integrated record alone which kind it was, so we
	// always go to filelog and find the actual rev created by change == Yf.
	const histories = await filelogByFile(p4Target, undecided().map(f => `${f.tgtFile}#1,#head`), logger)
	for (const f of undecided()) {
		const record = histories.get(f.tgtFile)
		let nB = NaN
		if (record) {
			for (let i = 0; i < 1000; i++) {
				if (record[`rev${i}`] === undefined) break
				if (Number(record[`change${i}`]) === f.Yf) {
					nB = parseInt(String(record[`rev${i}`]).replace(/^#/, ''), 10)
					break
				}
			}
		}
		if (isNaN(nB)) {
			// Fall back to endToRev so we still get partial behaviour if filelog
			// didn't return anything useful.
			nB = parseInt(String(f.onY!.endToRev).replace(/^#/, ''), 10)
		}
		if (isNaN(nB)) {
			decide(f, {
				classification: 'no-pre-rev',
				nB: null, vBpreRev: null,
				reason: `cannot identify pre-stomp rev (nB=${f.onY!.endToRev})`,
				reasonCategory: 'unanalyzable',
			})
			continue
		}
		f.nB = nB
		// vBpreRev = nB - 1. When nB == 1 the file was first added on B at Y, so
		// vBpre is absent -- a valid state the restore path handles, not an error.
		f.vBpreRev = nB - 1
	}

	// 3) Compute four states (target #vBpreRev, target #nB, source @(xOrig-1),
	// source @xOrig). Each is either present-with-digest, absent, or no-digest.
	// Source @xOrig came with the Y lookup; a rev or CL below 1 is absent.
	const stateFiles = undecided()
	const [vBpreRecs, vBpostRecs, vApreRecs] = await Promise.all([
		fstatByFile(p4Target, stateFiles.filter(f => f.vBpreRev! > 0).map(f => `${f.tgtFile}#${f.vBpreRev}`), true, fstatOrAbsent(p4Target), logger),
		fstatByFile(p4Target, stateFiles.filter(f => f.nB! > 0).map(f => `${f.tgtFile}#${f.nB}`), true, fstatOrAbsent(p4Target), logger),
		fstatByFile(p4Source, xOrig > 1 ? stateFiles.map(f => `${f.srcFile}@${xOrig - 1}`) : [], true, fstatOrAbsent(p4Source), logger),
	])
	for (const f of stateFiles) {
		const nB = f.nB!, vBpreRev = f.vBpreRev!
		const vBpreRaw = fstatToState(vBpreRecs.get(f.tgtFile))
		const vBpostRaw = fstatToState(vBpostRecs.get(f.tgtFile))
		const vApreRaw = fstatToState(vApreRecs.get(f.srcFile))
		const vApostRaw = fstatToState(yInputs.srcAtXOrig.get(f.srcFile))

		// If any of the four states is no-digest, we can't reliably compare.
		// Classify as no-digest so the caller treats it like an ambiguous file
		// and either blocks or skips depending on the rest of the CL.
		if (vBpreRaw.kind === 'no-digest' || vBpostRaw.kind === 'no-digest' ||
			vApreRaw.kind === 'no-digest' || vApostRaw.kind === 'no-digest') {
			decide(f, {
				classification: 'no-digest',
				nB, vBpreRev,
				vApreState: vApreRaw.kind === 'no-digest' ? undefined : vApreRaw,
				vApostState: vApostRaw.kind === 'no-digest' ? undefined : vApostRaw,
				vBpreState: vBpreRaw.kind === 'no-digest' ? undefined : vBpreRaw,
				vBpostState: vBpostRaw.kind === 'no-digest' ? undefined : vBpostRaw,
				reason: 'missing digest from fstat on one of the four revisions',
				reasonCategory: 'no-digest',
			})
			continue
		}

		const states = {
			vApreState: vApreRaw as FileState,
			vApostState: vApostRaw as FileState,
			vBpreState: vBpreRaw as FileState,
			vBpostState: vBpostRaw as FileState,
		}

		// Stomp signature: vBpost matches vApost AND vBpre does not match vApre.
		// The second clause rules out a fast-forward clean merge (B was at vApre,
		// the integration brought it to vApost -- no divergence). We deliberately
		// do NOT also require vBpre != vApost, so the delete/delete case (all three
		// absent) still classifies as a candidate and resolves to the noop op,
		// keeping B absent rather than re-adding a file it never had.
		const signatureMatches =
			statesMatch(states.vBpostState, states.vApostState) &&
			!statesMatch(states.vBpreState, states.vApreState)

		// A genuine content stomp overwrites content that already existed on B, so B
		// must have had a real revision before the stomp landed (nB >= 2). When
		// nB == 1 the file's first revision on B IS the integration that carried
		// X_orig's content -- a populate or first-time branch-in -- so vBpre is absent
		// only because there is no rev 0, not because B's own content was stomped.
		// The signature then fires spuriously (absent != vApre) and the restore would
		// delete a file that legitimately exists. Treat nB==1 as normal
		// and let the plain backout integrate revert the content in place.
		if (signatureMatches && nB < 2) {
			logger.info(`Backout restore: ${f.tgtFile} matches the stomp signature but nB=1 (its first revision on B is a branch-in/populate, not a stomp of pre-existing content); treating as normal`)
		}
		const isStomp = signatureMatches && nB >= 2

		if (!isStomp) {
			decide(f, { classification: 'normal', nB, vBpreRev, ...states })
			continue
		}
		f.states = states
	}

	// An integration of several source revisions (a bulk copy) starts from an older
	// source revision than X_orig - 1, so a B that was only behind differs from vApre
	// without any edit of its own. If vBpre holds the source revision the integration
	// started from, nothing on B was overwritten: not a stomp.
	const multiRev = undecided().filter(f => f.onY!.fromFile.startsWith(srcRootTrimmed) && integrationBaseRev(f.onY!) !== null)
	const baseRecs = await fstatByFile(p4Source,
		multiRev.filter(f => integrationBaseRev(f.onY!)! > 0).map(f => `${f.onY!.fromFile}#${integrationBaseRev(f.onY!)}`),
		true, fstatOrAbsent(p4Source), logger)
	for (const f of multiRev) {
		const baseRev = integrationBaseRev(f.onY!)!
		const rec = baseRecs.get(f.onY!.fromFile)
		if (baseRev > 0 && (!rec || parseInt(String(rec.headRev), 10) !== baseRev)) {
			continue
		}
		const baseRaw = baseRev > 0 ? fstatToState(rec) : { kind: 'absent' as const }
		if (baseRaw.kind === 'no-digest') {
			decide(f, {
				classification: 'no-digest',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: 'missing digest from fstat on the source revision the integration started from',
				reasonCategory: 'no-digest',
			})
			continue
		}
		if (statesMatch(baseRaw, f.states!.vBpreState)) {
			decide(f, {
				classification: 'normal',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: `B held source #${baseRev} before CL ${f.Yf} integrated a range of source revisions; behind, not stomped`,
			})
		}
	}

	// Already-restored short-circuit for a backout re-processed against a target
	// that was already restored (e.g. a reconsider that doesn't advance lastCl).
	// If head already holds vBpre and differs from vBpost, a prior pass restored
	// it: classify as restore-candidate WITHOUT the move/type/post-stomp guards
	// (which would see the prior restore as a post-stomp edit and wrongly block),
	// and the rewriter then skips the CL as redundant. Doesn't fire on a first
	// pass (head==vBpost) or for delete/delete noop (vBpre==vBpost).
	const headCheck = undecided().filter(f => !statesMatch(f.states!.vBpreState, f.states!.vBpostState))
	const heads = await fstatByFile(p4Target, headCheck.map(f => f.tgtFile), true, fstatOrAbsent(p4Target), logger)
	for (const f of headCheck) {
		const headRaw = fstatToState(heads.get(f.tgtFile))
		if (headRaw.kind !== 'no-digest' && statesMatch(headRaw, f.states!.vBpreState)) {
			decide(f, {
				classification: 'restore-candidate',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: 'target head already holds pre-stomp content (backout already restored)',
			})
		}
	}

	for (const f of undecided()) {
		const { vBpreState, vBpostState } = f.states!

		// Renames: the backout is a reverse rename, landing the move/delete path
		// present and the move/add path absent. We can overwrite content but can't
		// flip which path ends present/absent (reverting one half reverts both).
		//   - move/delete: reverse rename re-creates this path -> restorable only if
		//     B wants it present (overwrite below); if B wants it absent, block.
		//   - move/add: reaching here means the stomp fired, so B wants it present,
		//     but the reverse rename would delete it -> block. (B wanting it absent
		//     isn't a stomp and was already classified 'normal'.)
		if (f.sourceAction === 'move/delete' && vBpreState.kind !== 'present') {
			decide(f, {
				classification: 'restore-blocked-by-edits',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: 'rename backout would re-create a path B wanted absent; needs manual decouple',
				reasonCategory: 'edited',
			})
			continue
		}
		if (f.sourceAction === 'move/add') {
			decide(f, {
				classification: 'restore-blocked-by-edits',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: 'rename backout would delete a path B wanted present; needs manual decouple',
				reasonCategory: 'edited',
			})
			continue
		}

		// Type-change guard: if both pre and post are present and types differ,
		// don't auto-restore -- leave it to a human.
		if (vBpreState.kind === 'present' && vBpostState.kind === 'present' &&
			vBpreState.type && vBpostState.type && vBpreState.type !== vBpostState.type) {
			decide(f, {
				classification: 'restore-blocked-by-edits',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: `type changed across stomp (${vBpreState.type} -> ${vBpostState.type})`,
				reasonCategory: 'edited',
			})
		}
	}

	// Post-stomp-change guard: block if ANY revision of this file came after the
	// stomp (nB), whatever its change number: restoring pre-stomp content would
	// silently discard it. The pending backout isn't submitted, so it isn't one.
	// (A re-processed backout whose restore already landed is handled earlier by
	// the head==vBpre short-circuit, not here.)
	const postLogs = await filelogByFile(p4Target, undecided().map(f => `${f.tgtFile}#${f.nB! + 1},head`), logger)
	for (const f of undecided()) {
		if (postLogs.has(f.tgtFile)) {
			decide(f, {
				classification: 'restore-blocked-by-edits',
				nB: f.nB!, vBpreRev: f.vBpreRev!,
				...f.states!,
				reason: 'a change landed on this file after the stomp; needs human review',
				reasonCategory: 'edited',
			})
			continue
		}

		decide(f, { classification: 'restore-candidate', nB: f.nB!, vBpreRev: f.vBpreRev!, ...f.states! })
	}

	return { abortReason: null, originalTargetCl: Y, entries: files.map(f => f.entry!) }
}

// Everything the restore writer needs from the edge. p4Source is where A lives
// (the backout's source), p4Target is where B lives (same as p4Source on the
// common same-server path; the cross-server target context otherwise). enabled
// folds the per-edge config + global kill switch into one gate.
export interface BackoutRestoreParams {
	pending: PendingChange
	p4Source: PerforceContext
	p4Target: PerforceContext
	srcRoot: string
	tgtRoot: string
	tgtName: string
	enabled: boolean
	// Upper bound on how many files a describe()'d CL may touch before we treat it
	// as a populate / branch-wide change and refuse to analyze it. Bounding the
	// describe stops a single huge CL from building a >512MB result string and
	// crashing the node with RangeError: Invalid string length.
	maxFiles: number
	logger: ContextualLogger
	// The bot's known stream roots, for multi-hop upstream-stream lookup.
	knownStreamRoots: string[]
}

export type BackoutRestoreOutcome =
	| { outcome: 'proceed' }
	| { outcome: 'restored', restored: BackoutFileEntry[] }
	| { outcome: 'failed', error: Error }
	| { outcome: 'redundant' }

type DepotHead =
	| { kind: 'present', headRev: number, headType: string, headDigest: string }
	| { kind: 'absent' }

// Fresh probe of the current depot head for the target files, keyed by lowercase
// depot path. The rewriter plans ops based on what's actually at head, not what was
// there at the original stomp -- those differ for a backout already restored, or when
// a change was submitted since the analysis. includeDigest lets the caller tell whether
// head already holds the content we would restore (the redundant-revisit skip). A path
// with no depot record is left out (absent); a failed fstat throws.
async function probeDepotHeads(p4: PerforceContext, depotPaths: string[]): Promise<Map<string, DepotHead>> {
	const heads = new Map<string, DepotHead>()
	if (depotPaths.length === 0) {
		return heads
	}
	const recs = await p4.fstat(null, depotPaths, {quiet: true, includeDigest: true, skipMissing: true}) as any[]
	for (const r of recs) {
		if (!r || !r.depotFile) {
			continue
		}
		const action = String(r.headAction || '')
		const headRev = parseInt(String(r.headRev || 0), 10)
		const head: DepotHead = (action === 'delete' || action === 'move/delete' || action === 'purge' || action === 'archive' || !headRev || headRev <= 0)
			? { kind: 'absent' }
			: { kind: 'present', headRev, headType: String(r.headType || ''), headDigest: String(r.headDigest || r.digest || '') }
		heads.set(String(r.depotFile).toLowerCase(), head)
	}
	return heads
}

// Read-only classification of whether a [Backout] CL needs the stomp-restore
// treatment on this edge's target stream. Decides one of:
//   'proceed'    -- not a backout / disabled / no stomp signature / nothing to
//                   restore; let the plain backout merge run as if this feature
//                   were off.
//   'candidates' -- at least one file is a clean restore candidate.
//   'failed'     -- the analyzer itself threw.
// Best-effort and never blocks: we restore every clean candidate and let any file
// we can't safely restore flow through as the plain backout integration. A genuine
// content divergence still surfaces later as an ordinary merge conflict from the
// integrate itself -- we never fabricate a "needs a human" stomp-restore blockage.
export async function classifyBackoutRestore(
	params: BackoutRestoreParams
): Promise<{ outcome: 'proceed' } | { outcome: 'candidates', candidates: BackoutFileEntry[] } | { outcome: 'failed', error: Error }> {
	const { pending, p4Source, p4Target, srcRoot, tgtRoot, tgtName, enabled, maxFiles, logger, knownStreamRoots } = params
	const info = pending.change

	if (!enabled) {
		return { outcome: 'proceed' }
	}
	if (!info.isBackout || info.backoutSourceCl == null) {
		return { outcome: 'proceed' }
	}
	const xOrig = info.backoutSourceCl
	const xBack = info.cl
	const workspace = pending.change.targetWorkspace
	if (!workspace) {
		logger.info(`Backout restore: no target workspace on pending CL ${pending.newCl}; skipping`)
		return { outcome: 'proceed' }
	}

	logger.info(`Backout restore: analyzing pending CL ${pending.newCl} (backout of ${xOrig}) on ${tgtName}`)

	try {
		const analysis = await analyzeBackout({
			p4Target,
			p4Source,
			srcRoot,
			tgtRoot,
			xOrig,
			xBack,
			maxFiles,
			logger,
			knownStreamRoots,
		})

		if (analysis.oversized) {
			// The original (or its translated form) touches more files than we will
			// analyze -- almost always a stream populate or branch-wide CL (the case
			// that hits freshly-created branches, whose content traces back to the
			// populate that made them). We can't establish whether a stomp happened,
			// and on a new branch there's no pre-stomp history to restore anyway. So
			// accept the incoming change: let the plain backout integrate. We only
			// ever block when we CONFIRM a stomp that auto-restore can't fix safely.
			logger.info(sanitizeError(`Backout restore: original of backout CL ${xOrig} on ${tgtName} is too large to analyze (${analysis.abortReason}); cannot determine a stomp, accepting the incoming backout`))
			return { outcome: 'proceed' }
		}

		if (analysis.abortReason) {
			// Confirmed [Backout] but we could not locate the original it backs out on
			// this branch, so we can't tell whether a stomp happened here. Common on a
			// freshly-populated branch (the original predates the branch or lives on
			// another server). Accept the incoming change rather than block: if we
			// can't establish a stomp, the plain backout integration is the right
			// default. A genuine content divergence still surfaces as a normal merge
			// conflict from the integrate itself, not as a fabricated restore block.
			logger.info(sanitizeError(`Backout restore: cannot locate original of backout CL ${xOrig} on ${tgtName} (${analysis.abortReason}); cannot determine a stomp, accepting the incoming backout`))
			return { outcome: 'proceed' }
		}

		const counts = analysis.entries.reduce((m, e) => {
			m.set(e.classification, (m.get(e.classification) || 0) + 1)
			return m
		}, new Map<string, number>())
		const summary = Array.from(counts.entries()).map(([k, v]) => `${k}=${v}`).join(' ')
		logger.info(`Backout restore: classification summary [${summary}]`)
		for (const e of analysis.entries) {
			if (e.classification === 'restore-candidate' || e.classification === 'restore-blocked-by-edits') {
				logger.info(
					`Backout restore: ${e.depotFileTarget} -> ${e.classification}` +
					(e.reason ? ` (${e.reason})` : '') +
					` [nB=${e.nB || '?'} vBpreRev=${e.vBpreRev || '?'}]`
				)
			}
		}

		const candidates = analysis.entries.filter(e => e.classification === 'restore-candidate')
		if (candidates.length === 0) {
			// Nothing we can cleanly restore (no stomp signature, or only files we
			// can't safely rewrite). Let the plain backout merge run untouched, as if
			// this feature were off.
			logger.info(`Backout restore: no clean restore candidates on ${tgtName}; letting the plain backout merge proceed`)
			return { outcome: 'proceed' }
		}

		// Best-effort partial restore: rewrite the clean candidates and let every
		// other file (edited-since-stomp, type change, rename, unanalyzable,
		// no-digest, or a plain non-stomped file) flow through as the plain backout.
		// We never block for a human -- a real divergence on an un-restored file
		// surfaces later as an ordinary merge conflict from the integrate itself.
		const notRestorable = analysis.entries.length - candidates.length
		if (notRestorable > 0) {
			logger.info(`Backout restore: restoring ${candidates.length} file(s) on ${tgtName}; leaving ${notRestorable} other file(s) to the plain backout merge`)
		}

		return { outcome: 'candidates', candidates }
	}
	catch (err) {
		logger.printException(err, `Backout restore: classification failed on CL ${pending.newCl}`)
		return { outcome: 'failed', error: err instanceof Error ? err : new Error(String(err)) }
	}
}

// Called between p4 resolve and p4 submit for a [Backout] of a CL that stomped
// content on B. Outcomes: 'proceed' (no stomp, submit as-is), 'restored'
// (rewritten to pre-stomp content, submit), 'blocked' (don't submit -- caller
// shelves + blocks), 'failed' (don't submit -- caller revertAndDeletes), and
// 'redundant' (already restored on a prior pass -- caller skips as nothing-to-do
// rather than re-applying the backed-out content).
// Entry point. Thin wrapper over the implementation that records each
// meaningful decision (restored / failed / redundant) into the admin panel's
// decision log. The common 'proceed' outcome -- the feature looked and did
// nothing -- is noise and is not recorded.
export async function applyBackoutStompRestore(params: BackoutRestoreParams): Promise<BackoutRestoreOutcome> {
	const outcome = await runAsCoreOp('backoutRestore', () => applyBackoutStompRestoreImpl(params))

	if (outcome.outcome === 'failed' || outcome.outcome === 'redundant') {
		recordBackoutRestoreDecision({
			target: params.tgtName,
			sourceCl: params.pending.change.cl,
			newCl: 0,   // nothing submitted on these paths
			outcome: outcome.outcome,
			fileCount: 0,
			detail: outcome.outcome === 'failed' ? String(outcome.error.message || outcome.error)
				: undefined,
			swarmURL: params.p4Source.swarmURL,
		})
	}

	return outcome
}

async function applyBackoutStompRestoreImpl(params: BackoutRestoreParams): Promise<BackoutRestoreOutcome> {
	const { pending, p4Target, logger } = params

	// Re-entrancy guard. The submit-retry loop (submitChangelist on a
	// concurrent change -> _resolveChangelist again) can call us a second
	// time on a CL we already rewrote. Re-running the rewrite would
	// re-analyze against the now-changed depot head and could overwrite a
	// competing change with stale pre-stomp bytes. Once we've rewritten,
	// leave the CL as-is and let the retry just re-resolve + re-submit.
	if (pending.backoutRestoreApplied) {
		return { outcome: 'proceed' }
	}

	const cls = await classifyBackoutRestore(params)
	if (cls.outcome !== 'candidates') {
		return cls
	}

	const workspace = pending.change.targetWorkspace!  // classify rejects when this is missing
	const candidates = cls.candidates

	// Rewrite each restore-candidate in place. The integration opened each for
	// some action, but 'integrate'/'branch' submit the source bytes, not the
	// workspace bytes -- so we revert each file and rebuild it from scratch as
	// one of four ops keyed on (depot head state, desired vBpre state):
	// restore-to-edit, restore-to-delete, restore-to-add, or noop, each step
	// batched over the files. Depot head is probed fresh (it differs from vBpost for
	// a backout already restored, or when a change was submitted since the analysis).
	// Files not opened in the CL are skipped; a failure part way reverts only what
	// this routine touched and signals 'failed' so the caller doesn't half-commit.
	try {
		let openedByFile: Map<string, string>
		const openedMovedFrom = new Map<string, string>()  // move/add depotFile -> paired move/delete depotFile
		try {
			const openedRecs = await p4Target.opened(workspace, pending.newCl)
			openedByFile = new Map<string, string>()
			for (const r of (openedRecs || []) as any[]) {
				if (r && r.depotFile) {
					openedByFile.set(r.depotFile, String(r.action || ''))
					if (r.movedFile) {
						openedMovedFrom.set(r.depotFile, String(r.movedFile))
					}
				}
			}
		}
		catch (err) {
			logger.printException(err, `Backout restore: p4 opened failed for CL ${pending.newCl}`)
			throw err
		}

		// Plan a per-file rewrite operation. The plan is built before any p4
		// state changes so a where or fstat failure doesn't leave a partial
		// rewrite behind.
		type RewriteOp = {
			entry: BackoutFileEntry
			openedAction: string
			localPath: string
			depotHead: DepotHead
			op: 'restore-to-edit' | 'restore-to-add' | 'restore-to-delete' | 'noop' | 'restore-move-content'
		}
		const skippedNotOpened = candidates.filter(c => !openedByFile.has(c.depotFileTarget))
		const openedCandidates = candidates.filter(c => openedByFile.has(c.depotFileTarget))

		// one where and one fstat over every opened candidate
		const localPathByFile = new Map<string, string>()
		if (openedCandidates.length > 0) {
			for (const w of await p4Target.where(workspace, openedCandidates.map(c => c.depotFileTarget)) as any[]) {
				if (w && w.depotFile && w.path && w.unmap === undefined) {
					localPathByFile.set(String(w.depotFile).toLowerCase(), w.path)
				}
			}
		}
		const depotHeads = await probeDepotHeads(p4Target, openedCandidates.map(c => c.depotFileTarget))

		const rewritePlan: RewriteOp[] = []
		for (const c of openedCandidates) {
			const openedAction = openedByFile.get(c.depotFileTarget)!
			const localPath = localPathByFile.get(c.depotFileTarget.toLowerCase())
			if (!localPath) {
				throw new Error(`Backout restore: p4 where returned no local path for ${c.depotFileTarget}`)
			}
			const depotHead: DepotHead = depotHeads.get(c.depotFileTarget.toLowerCase()) || { kind: 'absent' }
			const wantPresent = c.vBpreState ? c.vBpreState.kind === 'present' : false

			let op: RewriteOp['op']
			if (openedAction === 'move/add') {
				// The backout's reverse rename re-created this path as the
				// move/add half. The analyzer only lets a move/delete-origin
				// entry reach 'restore-candidate' when B wants it present, so
				// we just overwrite the re-created bytes with Vb_pre. We must
				// NOT revert (that would undo the paired move/delete too).
				op = 'restore-move-content'
			}
			else if (depotHead.kind === 'present' && wantPresent) {
				op = 'restore-to-edit'
			}
			else if (depotHead.kind === 'present' && !wantPresent) {
				op = 'restore-to-delete'
			}
			else if (depotHead.kind === 'absent' && wantPresent) {
				op = 'restore-to-add'
			}
			else {
				op = 'noop'
			}

			rewritePlan.push({ entry: c, openedAction, localPath, depotHead, op })
		}

		if (skippedNotOpened.length > 0) {
			logger.warn(`Backout restore: ${skippedNotOpened.length} candidate(s) not opened in pending CL ${pending.newCl}; will not rewrite ` +
				skippedNotOpened.map(c => c.depotFileTarget).join(', '))
		}
		if (rewritePlan.length === 0) {
			logger.info(`Backout restore: no rewritable candidates after opened check; proceeding with plain backout commit`)
			return { outcome: 'proceed' }
		}

		// Redundant-revisit detection. If head already holds the pre-stomp content
		// for every candidate, a prior pass already restored this backout (e.g. a
		// reconsider that didn't advance lastCl). Skip as 'nothing to do' rather
		// than re-submit an identical CL or let the backed-out content land.
		const alreadySatisfied = (r: RewriteOp): boolean => {
			const want = r.entry.vBpreState
			if (!want) return false
			if (want.kind === 'absent') return r.depotHead.kind === 'absent'
			return r.depotHead.kind === 'present' && !!want.digest && r.depotHead.headDigest === want.digest
		}
		if (skippedNotOpened.length === 0 && rewritePlan.every(alreadySatisfied)) {
			logger.info(`Backout restore: depot head already matches pre-stomp content for all ${rewritePlan.length} file(s) on CL ${pending.newCl}; backout already restored, skipping integration`)
			return { outcome: 'redundant' }
		}

		// Files this routine modified, so a failure part way rolls back only these.
		const touched: string[] = []
		try {
			// Rename restore: keep it a real rename instead of add+delete. Revert
			// the move pair, then redo it as a fresh DIRECT p4 move and overwrite
			// the bytes with Vb_pre -- a direct move submits the workspace content
			// (an integrated move/add would carry the move-source bytes instead),
			// so the file lands at Vb_pre while staying a move.
			for (const { entry, localPath } of rewritePlan.filter(r => r.op === 'restore-move-content')) {
				const partner = openedMovedFrom.get(entry.depotFileTarget)
				if (!partner) {
					throw new Error(`Backout restore: move/add ${entry.depotFileTarget} has no paired move/delete; cannot restore rename`)
				}
				// Real revert (not -k): the backout's move/add left bytes on disk and
				// a fresh move can't overwrite them. This clears the path (deleted at
				// head) and restores the partner to disk; then re-move partner -> path.
				await p4Target.revertFile(workspace, entry.depotFileTarget, [])
				touched.push(entry.depotFileTarget)
				await p4Target.sync(workspace, `${partner}#head`, { opts: ['-f'], okToFail: true })
				await p4Target.edit(workspace, pending.newCl, partner, [], true)
				await p4Target.move(workspace, pending.newCl, partner, entry.depotFileTarget, [], true)
				touched.push(partner)
				await p4Target.print(`${entry.depotFileTarget}#${entry.vBpreRev}`, localPath)
			}

			// The rest go in batches, each step over every file before the next.
			// Revert whatever the integration opened first, so the edit/add/delete
			// works against a clean slate. 'noop' (depot absent, want absent) needs
			// only the revert.
			const rest = rewritePlan.filter(r => r.op !== 'restore-move-content')
			const edits = rest.filter(r => r.op === 'restore-to-edit')
			const deletes = rest.filter(r => r.op === 'restore-to-delete')
			const adds = rest.filter(r => r.op === 'restore-to-add')
			const depotFiles = (rs: RewriteOp[]) => rs.map(r => r.entry.depotFileTarget)
			if (rest.length > 0) {
				touched.push(...depotFiles(rest))
				await p4Target.revertFile(workspace, depotFiles(rest), ['-k'])
			}

			// Align have-revs (sync -k) so edit and delete open against head.
			const haveRevs = [...edits, ...deletes].flatMap(r =>
				r.depotHead.kind === 'present' ? [`${r.entry.depotFileTarget}#${r.depotHead.headRev}`] : [])
			if (haveRevs.length > 0) {
				await p4Target.sync(workspace, haveRevs, { opts: ['-k'], okToFail: true })
			}

			// Print Vb_pre bytes. Print MUST precede edit: p4 edit chmods the workspace
			// file, which fails (severity 3) if the integration brought a delete and
			// the file is gone. Printing first ensures it exists and lands the right bytes.
			await mapLimited([...edits, ...adds], RoboArgs.p4ParallelCommands, r =>
				p4Target.print(`${r.entry.depotFileTarget}#${r.entry.vBpreRev}`, r.localPath))

			if (edits.length > 0) {
				await p4Target.edit(workspace, pending.newCl, depotFiles(edits), [], true)
			}
			if (deletes.length > 0) {
				await p4Target.delete(workspace, pending.newCl, depotFiles(deletes), true)
			}

			// One add per filetype. Local paths: add -f would re-encode the @#*%
			// escapes in a depot path. add -f handles the "deleted at head" case too.
			const addsByType = new Map<string | undefined, string[]>()
			for (const r of adds) {
				const filetype = r.entry.vBpreState && r.entry.vBpreState.kind === 'present' ? r.entry.vBpreState.type : undefined
				addsByType.set(filetype, [...(addsByType.get(filetype) || []), r.localPath])
			}
			for (const [filetype, localPaths] of addsByType) {
				await p4Target.add(workspace, pending.newCl, localPaths, filetype, true)
			}
		}
		catch (err) {
			logger.warn(`Backout restore: failed mid-rewrite on CL ${pending.newCl}; rolling back ${touched.length} file(s) we touched`)
			try {
				await p4Target.revertFile(workspace, touched, ['-k'])
			}
			catch (revertErr) {
				logger.printException(revertErr, `Backout restore: rollback of ${touched.length} file(s) after rewrite failure`)
			}
			throw err
		}

		logger.info(`Backout restore: rewrote ${rewritePlan.length} file(s) in pending CL ${pending.newCl} to pre-stomp state`)

		// Stamp a #ROBOMERGE-CONFLICT stomp-restore trailer for human auditing
		// (mirrors the `stomped` line performMerge writes). Non-fatal: the bytes
		// are already correct and will submit regardless.
		try {
			const cur = await p4Target.describe(pending.newCl)
			const curDesc = (cur && cur.description) ? cur.description : ''
			if (curDesc.indexOf('#ROBOMERGE-CONFLICT stomp-restore') < 0) {
				const newDesc = curDesc.endsWith('\n')
					? `${curDesc}#ROBOMERGE-CONFLICT stomp-restore\n`
					: `${curDesc}\n#ROBOMERGE-CONFLICT stomp-restore\n`
				await p4Target.editDescription(workspace, pending.newCl, newDesc)
			}
		}
		catch (descErr) {
			logger.warn(sanitizeError(`Backout restore: failed to stamp #ROBOMERGE-CONFLICT stomp-restore on CL ${pending.newCl} (continuing): ${descErr}`))
		}

		// Mark the CL rewritten so a submit-retry (concurrent change) does not
		// re-run this pass and clobber a competing change with stale bytes.
		pending.backoutRestoreApplied = true
		pending.backoutRestoreFileCount = rewritePlan.length
		return { outcome: 'restored', restored: rewritePlan.map(r => r.entry) }
	}
	catch (err) {
		// The rewrite threw mid-loop, leaving the CL partially rewritten. Submitting
		// would commit a half-restored backout, so signal 'failed' and let the caller
		// revertAndDelete.
		logger.printException(err, `Backout restore: rewrite failed on CL ${pending.newCl}; aborting submit`)
		return { outcome: 'failed', error: err instanceof Error ? err : new Error(String(err)) }
	}
}
