// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Unit tests for the pieces the functional tests can't reach deterministically
// (the restore scenarios themselves are covered there against real Perforce):
//   - detectBackout() / parseDescription() parser contract;
//   - pure helpers (statesMatch, rebasePath, computeCommonDirPrefix);
//   - delete/delete -> noop, whose precondition isn't constructable via p4
//     integrate (see the note in tests/stomp-backout-restore.ts).
// The last two drive a small PerforceContext stub with canned results.

import { ContextualLogger } from '../common/logger'
import { P4PathError, PerforceContext } from '../common/perforce'
import { MAX_ARG_CHARS } from '../common/p4util'
import { TestCustomDescriptionParser } from './changelistparsers/customtestparser'
import { DescriptionParser, descriptionParsers, detectBackout, parseDescription } from './targets'
import {
	analyzeBackout, computeCommonDirPrefix,
	rebasePath, statesMatch, FileState,
	pickUpstreamRoot, classifyBackoutRestore, BackoutRestoreParams,
} from './backout-restore'

// Touch the parser class so the side-effect that registers it in the
// descriptionParsers map runs before parseDescription looks it up by name.
void TestCustomDescriptionParser

// Test-only parser that treats a different team marker as a backout. Stands in
// for the team-specific parsers that aren't in the public tree (wxparser,
// silverincomingparser, etc.). The point is to prove parseDescription respects
// isBackout/backoutSourceCl when the parser sets them itself.
class TestRevertMarkerParser extends DescriptionParser {
	static {
		descriptionParsers.set('testrevertmarker', TestRevertMarkerParser)
	}
	override parse(desc: string, lineEnd: string = '\n') {
		this.descFinal = desc.split(lineEnd)
		const m = desc.match(/\[Revert\][^\n]*?CL\s*(\d{4,})/i)
		if (m) {
			this.isBackout = true
			this.backoutSourceCl = parseInt(m[1], 10)
		}
	}
}
void TestRevertMarkerParser

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

// The analysis asks p4 about many files per command. The mocks below answer one path at a time,
// as p4 does for each path of a command: batched() serves a multi-path call from them, giving
// each fstat record the depotFile p4 would. As with p4, a path with no answer fails a command
// over several paths unless the call says skipMissing.
const depotFileOf = (path: string) => path.replace(/[@#].*$/, '')
function batched(mock: any): PerforceContext {
	const each = (paths: string | string[]) => typeof paths === 'string' ? [paths] : paths
	const missing = (paths: string | string[], opts: any, answered: Set<string>) => {
		const all = each(paths)
		if (all.length > 1 && !opts?.skipMissing && all.some(p => !answered.has(p))) {
			throw new Error(`P4 Error: no answer for some of ${all.join(' ')} and no skipMissing`)
		}
	}
	return {
		...mock,
		async fstat(ws: any, paths: string | string[], opts?: any) {
			const out: any[] = []
			const answered = new Set<string>()
			for (const path of each(paths)) {
				for (const r of await mock.fstat(ws, path, opts)) {
					out.push({ depotFile: depotFileOf(path), ...r })
					answered.add(path)
				}
			}
			missing(paths, opts, answered)
			return out
		},
		async integrated(ws: any, paths: string | string[], opts?: any) {
			const out: any[] = []
			const answered = new Set<string>()
			for (const path of each(paths)) {
				const records = await mock.integrated(ws, path, opts)
				out.push(...records)
				if (records.length > 0) {
					answered.add(path)
				}
			}
			missing(paths, opts, answered)
			return out
		},
		async filelogMany(ws: any, pathsWithRevs: string[]) {
			const out: any[] = []
			for (const arg of pathsWithRevs) {
				const at = arg.indexOf('#')
				const [begin, end] = arg.slice(at + 1).split(',')
				for (const r of await mock.filelog(ws, arg.slice(0, at), begin, end)) {
					out.push({ depotFile: arg.slice(0, at), ...r })
				}
			}
			return out
		},
	} as any as PerforceContext
}

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('BackoutRestore')

	let fails = 0
	let assertions = 0
	let testName = ''
	const assert = (cond: boolean, msg: string, details: string[] = []) => {
		if (!cond) {
			logger.error(`"${testName}" failed: ${colors.error(msg)}` +
				(details || []).map(s => `\t${s}\n`).join(''))
			++fails
		}
		++assertions
	}

	// ---------------- detectBackout regex coverage ----------------

	;(() => {
		testName = 'detectBackout: [Backout] of CL N'
		const r = detectBackout('[Backout] of CL 12345\nsome description')
		assert(r.isBackout && r.sourceCl === 12345, 'mismatch', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: [Backout] CL#N'
		const r = detectBackout('[Backout] CL#12345 something')
		assert(r.isBackout && r.sourceCl === 12345, 'mismatch', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: [Backout]: changelist N'
		const r = detectBackout('[Backout]: changelist 12345')
		assert(r.isBackout && r.sourceCl === 12345, 'mismatch', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: [Backout] with CL on second line'
		const r = detectBackout('[Backout] reverting bad change\nCL: 12345 was wrong')
		assert(r.isBackout && r.sourceCl === 12345, 'mismatch', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: [Backout] without parseable CL'
		const r = detectBackout('[Backout] some description with no CL number anywhere')
		assert(r.isBackout && r.sourceCl === null, 'expected isBackout=true, sourceCl=null', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: [Backout] mid-description does not match'
		const r = detectBackout('Some description with [Backout] in middle CL 12345')
		assert(!r.isBackout && r.sourceCl === null, 'expected no match', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: plain description'
		const r = detectBackout('Fix some bug in some code')
		assert(!r.isBackout && r.sourceCl === null, 'expected no match', [JSON.stringify(r)])
	})()

	;(() => {
		testName = 'detectBackout: empty string'
		const r = detectBackout('')
		assert(!r.isBackout && r.sourceCl === null, 'expected no match', [JSON.stringify(r)])
	})()

	// ---------------- parseDescription parser-contract tests ----------------

	;(() => {
		testName = 'parseDescription with default parser detects [Backout]'
		const desc =
			'[Backout] of CL 12345 due to bad merge\n' +
			'further description\n'
		const parser = parseDescription(desc, {
			isDefaultBot: true,
			graphBotName: 'test',
			cl: 999,
			aliasesUpper: [],
			macros: {},
			logger,
		})
		assert(parser.isBackout && parser.backoutSourceCl === 12345,
			'default parser did not detect [Backout]',
			[`isBackout=${parser.isBackout} backoutSourceCl=${parser.backoutSourceCl}`])
	})()

	// Custom parsers that override parse() without calling super.parse() own
	// their own rule sets and are not subject to default [Backout] detection.
	// testcustomparser does not call super.parse(), so it must NOT pick up
	// isBackout from the default detector even though the description starts
	// with [Backout].
	;(() => {
		testName = 'parseDescription with testcustomparser opts out of default [Backout] detection'
		const desc =
			'[Backout] of CL 12345 due to bad merge\n' +
			'further description\n'
		const parser = parseDescription(desc, {
			isDefaultBot: true,
			graphBotName: 'test',
			cl: 999,
			aliasesUpper: [],
			macros: {},
			logger,
			parser: 'testcustomparser',
		})
		assert(!parser.isBackout && parser.backoutSourceCl === null,
			'custom parser without super.parse() should not inherit default detection',
			[`isBackout=${parser.isBackout} backoutSourceCl=${parser.backoutSourceCl}`])
	})()

	// Different teams use different markers for backouts. parseDescription must
	// respect isBackout/backoutSourceCl when the parser sets them itself.
	;(() => {
		testName = 'parseDescription with custom [Revert] marker sets isBackout via parser'
		const desc =
			'[Revert] of CL 67890 - wrong build\n' +
			'rest of description\n'
		const parser = parseDescription(desc, {
			isDefaultBot: true,
			graphBotName: 'test',
			cl: 999,
			aliasesUpper: [],
			macros: {},
			logger,
			parser: 'testrevertmarker',
		})
		assert(parser.isBackout && parser.backoutSourceCl === 67890,
			'custom marker parser did not propagate isBackout',
			[`isBackout=${parser.isBackout} backoutSourceCl=${parser.backoutSourceCl}`])
	})()

	// ---------------- pure helpers ----------------

	;(() => {
		testName = 'statesMatch: absent vs absent'
		assert(statesMatch({ kind: 'absent' }, { kind: 'absent' }), 'absent should match absent')
	})()
	;(() => {
		testName = 'statesMatch: same digest matches, different digest does not'
		const a: FileState = { kind: 'present', digest: 'AAA', type: 'text', rev: 1 }
		const b: FileState = { kind: 'present', digest: 'AAA', type: 'binary', rev: 9 }
		const c: FileState = { kind: 'present', digest: 'BBB', type: 'text', rev: 1 }
		// digest-only by design: same digest matches even across type/rev; type
		// drift is handled by the separate type-change guard in analyzeBackout.
		assert(statesMatch(a, b), 'same digest should match regardless of type/rev')
		assert(!statesMatch(a, c), 'different digest should not match')
		assert(!statesMatch(a, { kind: 'absent' }), 'present should not match absent')
	})()

	;(() => {
		testName = 'rebasePath: swaps stream roots'
		const got = rebasePath('//Depot/A/sub/file.txt', '//Depot/A/...', '//Depot/B/...')
		assert(got === '//Depot/B/sub/file.txt', 'rebase mismatch', [got])
	})()
	;(() => {
		testName = 'rebasePath: leaves non-matching path unchanged'
		const got = rebasePath('//Other/x', '//Depot/A/...', '//Depot/B/...')
		assert(got === '//Other/x', 'should not rebase unrelated path', [got])
	})()

	;(() => {
		testName = 'computeCommonDirPrefix: files under one stream'
		const got = computeCommonDirPrefix(['//Main/foo.txt', '//Main/bar/baz.txt'])
		assert(got === '//Main', 'mismatch', [got])
	})()
	;(() => {
		// Regression guard for the '/'-boundary fix: prefix-overlapping sibling
		// stream names must NOT settle on a mid-segment prefix like //d/Stream.
		testName = 'computeCommonDirPrefix: sibling streams with overlapping names'
		const got = computeCommonDirPrefix(['//d/Stream/foo', '//d/StreamX/bar'])
		assert(got === '//d', 'should snap back past the shared name segment', [got])
	})()
	;(() => {
		testName = 'computeCommonDirPrefix: single file snaps to its directory'
		const got = computeCommonDirPrefix(['//Main/sub/only.txt'])
		assert(got === '//Main/sub', 'mismatch', [got])
	})()

	// ---------------- analyzeBackout: classification matrix ----------------
	// Drive the per-file classifier through a canned PerforceContext for state
	// shapes functional tests can't construct (delete/delete noop, rename blocks,
	// type-change block, no-divergence normal). Each case fixes the four states
	// (stomp at nB=2) and asserts the classification.

	const X_ORIG = 100, X_BACK = 200, Y = 150
	const srcRoot = '//d/A/...', tgtRoot = '//d/B/...'
	const srcFile = '//d/A/F', tgtFile = '//d/B/F'

	// A state is either { digest, type } (present) or null (absent).
	type MockState = { digest: string, type?: string } | null
	const pres = (digest: string, type = 'text'): MockState => ({ digest, type })
	const ABS: MockState = null

	const fstatRec = (rev: number, s: MockState) => s
		? [{ headRev: rev, headAction: 'edit', headDigest: s.digest, headType: s.type || 'text' }]
		: [{ headRev: rev, headAction: 'delete', headType: 'text' }]

	const classify = async (sourceAction: string, vApre: MockState, vApost: MockState, vBpre: MockState, vBpost: MockState,
		integratedRange?: { startFromRev: string, endFromRev: string }) => {
		const mock = batched({
			async describe(cl: number) {
				if (cl === X_ORIG) {
					return { description: 'x', entries: [{ depotFile: srcFile, action: sourceAction, rev: 2, type: (vApost && vApost.type) || 'text' }] }
				}
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					// srcFile@X_orig serves both findOriginalTargetCl (headRev for the
					// integrated-range walk) and getSourceStateAtCl (vApost).
					case `${srcFile}@${X_ORIG}`: return fstatRec(2, vApost)
					case `${srcFile}@${X_ORIG - 1}`: return vApre ? fstatRec(1, vApre) : []
					case `${tgtFile}#2`: return fstatRec(2, vBpost)   // vBpost (nB)
					case `${tgtFile}#1`: return fstatRec(1, vBpre)    // vBpre (nB-1)
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tgtFile) {
					const range = integratedRange || { startFromRev: '#1', endFromRev: '#2' }
					return [{ change: Y, how: 'edit', toFile: tgtFile, fromFile: srcFile,
						startFromRev: range.startFromRev, endFromRev: range.endFromRev, startToRev: '#2', endToRev: '#2' }]
				}
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				// nB discovery: the stomp landed at rev 2 @ change Y.
				if (String(depotPath) === tgtFile && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: Y, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return [] // post-stomp-edit guard: nothing after nB
			},
		})

		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot, tgtRoot, xOrig: X_ORIG, xBack: X_BACK, maxFiles: 100000, logger })
		return a.entries.length === 1 ? a.entries[0] : null
	}

	const expectClass = async (name: string, sourceAction: string, vApre: MockState, vApost: MockState, vBpre: MockState, vBpost: MockState, want: string) => {
		testName = name
		const e = await classify(sourceAction, vApre, vApost, vBpre, vBpost)
		assert(!!e && e.classification === want, `expected ${want}, got ${e && e.classification}`, [JSON.stringify(e)])
		return e
	}

	// Scenario 1 -- B matched A (no divergence) -> normal, let the backout run.
	await expectClass('classify: no divergence -> normal',
		'edit', pres('v1'), pres('X'), pres('v1'), pres('X'), 'normal')

	// Scenario 2 -- B edited, got stomped -> restore-candidate (also functional).
	await expectClass('classify: B edited -> restore-candidate',
		'edit', pres('v1'), pres('X'), pres('Y'), pres('X'), 'restore-candidate')

	// Scenario 2b -- the integration of X_orig into B was a from-the-start integration,
	// so p4 reports startFromRev as #none (parses to NaN) and endFromRev above the
	// source rev at X_orig (here #5 vs srcRev 2). findOriginalTargetCl must still match
	// Y by treating #none as a lower bound of rev 1; otherwise the candidate is dropped
	// and the whole restore is skipped. Regression guard for the #none coverage fix.
	{
		testName = 'classify: from-start integration (#none start) still finds Y'
		const e = await classify('edit', pres('v1'), pres('X'), pres('Y'), pres('X'),
			{ startFromRev: '#none', endFromRev: '#5' })
		assert(!!e && e.classification === 'restore-candidate',
			`expected restore-candidate via #none coverage, got ${e && e.classification}`, [JSON.stringify(e)])
	}

	// noop precondition -- delete/delete: vBpre and vBpost both absent, vApre
	// present, vApost absent. restore-candidate with vBpre absent (rewriter noop).
	{
		const e = await expectClass('classify: delete/delete -> restore-candidate (vBpre absent => noop)',
			'delete', pres('v1'), ABS, ABS, ABS, 'restore-candidate')
		assert(!!e && !!e.vBpreState && e.vBpreState.kind === 'absent',
			`expected vBpre absent, got ${e && e.vBpreState && e.vBpreState.kind}`, [JSON.stringify(e)])
	}

	// Scenario 6 (classification half) -- rename, B had edited the file. The
	// move/delete entry with B's pre-stomp content present is a restore-candidate;
	// the rewriter overwrites the reverse-rename's move/add half.
	await expectClass('classify: rename move/delete, vBpre present -> restore-candidate',
		'move/delete', pres('v1'), ABS, pres('Y'), ABS, 'restore-candidate')

	// Scenario 7 -- structural rename mismatch -> block.
	// move/delete where B wanted the path ABSENT (reverse rename would re-create it).
	await expectClass('classify: rename move/delete, vBpre absent -> block (structural)',
		'move/delete', pres('v1'), ABS, ABS, ABS, 'restore-blocked-by-edits')
	// move/add where B had its own content (reverse rename would delete it).
	await expectClass('classify: rename move/add stomp -> block (structural)',
		'move/add', ABS, pres('v1'), pres('Z'), pres('v1'), 'restore-blocked-by-edits')
	// move/add where B wanted it absent is NOT a stomp -> normal (delete proceeds).
	await expectClass('classify: rename move/add, no divergence -> normal',
		'move/add', ABS, pres('v1'), ABS, pres('v1'), 'normal')

	// Scenario 10 -- filetype changed across the stomp -> block.
	await expectClass('classify: type change across stomp -> block',
		'edit', pres('v1', 'text'), pres('X', 'text'), pres('Y', 'text'), pres('X', 'binary'), 'restore-blocked-by-edits')

	// ---------------- multi-hop upstream-root resolution ----------------
	// Regression for a production failure: a backout that only touches files
	// deep in one subtree (a plugin), whose original is upstream so
	// multi-hop translation runs. The upstream stream must be looked up from the
	// bot's known stream roots, NOT inferred from the common-dir prefix of the
	// files (which is the plugin subtree, not the stream). The functional tests
	// missed this because their file sat at the stream root, where the common-dir
	// prefix happens to equal the stream. The lookup uses real depot paths, so it
	// behaves the same in incognito mode (no stream name in the description).
	{
		const knownStreams = ['//d/Main/...', '//d/Rel-1/...', '//d/Rel-2/...']
		const pluginPaths = [
			'//d/Rel-1/Game/Plugins/SomePlugin/Source/Foo.cpp',
			'//d/Rel-1/Game/Plugins/SomePlugin/Source/Bar.cpp',
		]
		// Inferring from file geometry gives the plugin subtree (the bug we hit).
		testName = 'pickUpstreamRoot: geometry alone returns the subtree, not the stream'
		assert(computeCommonDirPrefix(pluginPaths) !== '//d/Rel-1',
			`expected common-dir prefix to be the subtree, got ${computeCommonDirPrefix(pluginPaths)}`)
		// The fix: look the stream up from the bot's known roots.
		testName = 'pickUpstreamRoot: deep-subtree backout resolves to its known stream'
		assert(pickUpstreamRoot(pluginPaths, knownStreams) === '//d/Rel-1',
			`expected known-stream lookup, got ${pickUpstreamRoot(pluginPaths, knownStreams)}`)
		// Longest matching stream wins when roots are nested.
		testName = 'pickUpstreamRoot: longest matching stream root wins'
		assert(pickUpstreamRoot(['//d/A/B/file'], ['//d/A/...', '//d/A/B/...']) === '//d/A/B',
			`expected //d/A/B, got ${pickUpstreamRoot(['//d/A/B/file'], ['//d/A/...', '//d/A/B/...'])}`)
		// No stream root contains the files -> '' (NOT the geometry subtree). The
		// caller then tries a broader stream list, or blocks.
		testName = 'pickUpstreamRoot: no matching stream -> empty (no geometry fallback)'
		assert(pickUpstreamRoot(pluginPaths, ['//Other/Stream/...']) === '',
			`expected '' for no matching stream, got '${pickUpstreamRoot(pluginPaths, ['//Other/Stream/...'])}'`)
	}

	// ---------------- multi-hop across bots: stream resolved via p4 streams ----
	// Regression for a cross-bot block. The original lives on a stream
	// (//up/R30) that the processing bot (Main -> Staging) does
	// NOT manage, so it isn't in knownStreamRoots. analyzeBackout must fall back to
	// the server's full stream registry (p4 streams) to resolve the stream, rather
	// than collapsing the multi-plugin paths to a '.../Plugins' subtree and
	// blocking with 'no upstream stream root'.
	{
		const XO = 100, XB = 300
		// X_orig touches two different plugins under .../Plugins, so geometry
		// collapses to that subtree. Its stream //up/R30 is NOT in knownStreamRoots.
		const f1 = '//up/R30/Game/Plugins/PluginA/a.uasset'
		const f2 = '//up/R30/Game/Plugins/PluginB/b.uasset'
		const mainF1 = '//d/Main/Game/Plugins/PluginA/a.uasset'
		const mainF2 = '//d/Main/Game/Plugins/PluginB/b.uasset'
		const M_ORIG = 150   // the Main CL that integrated X_orig from R30
		const mock = batched({
			async streams() {
				// server registry includes the cross-bot upstream stream
				return new Map<string, any>([['//up/R30', {stream: '//up/R30'}], ['//d/Main', {stream: '//d/Main'}]])
			},
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [
					{ depotFile: f1, action: 'edit', rev: 2, type: 'text' },
					{ depotFile: f2, action: 'edit', rev: 2, type: 'text' }] }
				if (cl === M_ORIG) return { description: 'x', entries: [
					{ depotFile: mainF1, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				const s = String(pathArg)
				if (s === `${f1}@${XO}` || s === `${f2}@${XO}`) return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
				return []
			},
			async integrated(_ws: any, depotPath: string) {
				// The Main-side translation walk: mainF1/mainF2 were integrated from R30 at M_ORIG.
				if (String(depotPath) === mainF1) return [{ change: M_ORIG, how: 'edit', toFile: mainF1, fromFile: f1, startFromRev: '#1', endFromRev: '#2' }]
				if (String(depotPath) === mainF2) return [{ change: M_ORIG, how: 'edit', toFile: mainF2, fromFile: f2, startFromRev: '#1', endFromRev: '#2' }]
				return []
			},
			async filelog() { return [] },
		})

		testName = 'analyzeBackout: cross-bot upstream stream resolved via p4 streams (not blocked on root)'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot: '//d/Main/...', tgtRoot: '//d/Tgt/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: ['//d/Main/...', '//d/Tgt/...'] })
		// The streams() fallback resolves //up/R30 and translates xOrig to M_ORIG on
		// Main, so the multi-hop step must NOT abort. (Pre-fix it fell back to the
		// '.../Plugins' subtree, rebased to the wrong paths, and aborted with a
		// 'multi-hop: no ... CL found' reason.)
		assert(!a.abortReason || !a.abortReason.startsWith('multi-hop:'),
			`multi-hop root resolution should succeed, got abort: ${a.abortReason}`)
	}

	// ---------------- header CL not resolvable on this server -> derive from backout
	// A backout that reached this stream by cascading across a SERVER boundary carries a
	// [Backout] header CL number from the OTHER server. Describing that number here comes
	// back empty (or an unrelated change). analyzeBackout must NOT abort on the unusable
	// header CL -- it derives the real source-side original from the backout CL's own
	// reverted revisions (always local and valid) and proceeds. Regression for the
	// cross-server transfer -> same-server downstream edge: without this, the downstream
	// edge blocks with 'X_orig has no file entries' even though the restore is analyzable.
	{
		const HEADER = 555   // header CL: belongs to another server, absent here
		const DERIVED = 100  // the real source-side original on THIS server
		const XB = 200       // the backout CL on this server
		const Y = 150        // where DERIVED was integrated to the target
		const sf = '//d/A/F', tf = '//d/B/F'
		const mock = batched({
			async describe(cl: number) {
				if (cl === HEADER) return { description: '', entries: [] }   // not on this server
				if (cl === XB) return { description: '[Backout]', entries: [{ depotFile: sf, action: 'edit', rev: 3, type: 'text' }] }
				if (cl === DERIVED) return { description: 'x', entries: [{ depotFile: sf, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					// derive: the rev before the backout's rev carries the CL that introduced the content
					case `${sf}#2`: return [{ headRev: 2, headAction: 'edit', headChange: DERIVED, headDigest: 'X', headType: 'text' }]
					case `${sf}@${DERIVED}`:     return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${sf}@${DERIVED - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					case `${tf}#2`: return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${tf}#1`: return [{ headRev: 1, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tf) return [{ change: Y, how: 'edit', toFile: tf, fromFile: sf,
					startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tf && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: Y, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return []
			},
		})

		testName = 'analyzeBackout: header CL absent on this server -> derive original from backout CL (no abort)'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot, tgtRoot, xOrig: HEADER, xBack: XB, maxFiles: 100000, logger })
		assert(a.abortReason === null,
			`expected no abort (should derive DERIVED from the backout), got: ${a.abortReason}`, [JSON.stringify(a)])
		assert(a.originalTargetCl === Y,
			`expected originalTargetCl=${Y} via the derived original, got ${a.originalTargetCl}`, [JSON.stringify(a)])
		assert(a.entries.length === 1 && a.entries[0].classification === 'normal',
			`expected one 'normal' entry (B matched A, no stomp), got ${JSON.stringify(a.entries)}`)
	}

	// ---------------- header CL number is not a valid changelist here -> derive, don't crash
	// The case above returns an EMPTY describe for the foreign header CL. A CL number that
	// doesn't exist on this server at all is different: p4 describe throws
	// "NNN - no such changelist." (the [Error, output] tuple execAndParseArray throws). This
	// is what a cross-server-transferred [Backout] hits -- its header carries the source
	// server's CL number, absent here. Before the fix that throw escaped classifyBackoutRestore
	// as an 'Error ... no such changelist' commit-failure block (the prod incident). analyzeBackout
	// must swallow it and fall through to deriving the original from the backout CL, same as the
	// empty case.
	{
		const HEADER = 987654   // header CL from another server: describing it here throws
		const DERIVED = 100
		const XB = 200
		const Y = 150
		const sf = '//d/A/F', tf = '//d/B/F'
		const mock = batched({
			async describe(cl: number) {
				if (cl === HEADER) {
					// exactly what PerforceContext.describe surfaces for an absent CL
					throw [new Error(`P4 Error: p4 describe ${HEADER}\n${HEADER} - no such changelist.`),
						`${HEADER} - no such changelist.\n`]
				}
				if (cl === XB) return { description: '[Backout]', entries: [{ depotFile: sf, action: 'edit', rev: 3, type: 'text' }] }
				if (cl === DERIVED) return { description: 'x', entries: [{ depotFile: sf, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					case `${sf}#2`: return [{ headRev: 2, headAction: 'edit', headChange: DERIVED, headDigest: 'X', headType: 'text' }]
					case `${sf}@${DERIVED}`:     return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${sf}@${DERIVED - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					case `${tf}#2`: return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${tf}#1`: return [{ headRev: 1, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tf) return [{ change: Y, how: 'edit', toFile: tf, fromFile: sf,
					startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tf && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: Y, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return []
			},
		})

		testName = 'analyzeBackout: header CL throws "no such changelist" -> derive original (no crash)'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot, tgtRoot, xOrig: HEADER, xBack: XB, maxFiles: 100000, logger })
		assert(a.abortReason === null,
			`expected no abort (the throw must be swallowed and the original derived), got: ${a.abortReason}`, [JSON.stringify(a)])
		assert(a.originalTargetCl === Y,
			`expected originalTargetCl=${Y} via the derived original, got ${a.originalTargetCl}`, [JSON.stringify(a)])
	}

	// A describe that throws something OTHER than "no such changelist" must still propagate
	// (we only special-case the absent-CL message, not every P4 error).
	{
		const HEADER = 777, XB = 200
		const mock = batched({
			async describe(cl: number) {
				if (cl === HEADER) throw [new Error('P4 Error: connect: refused'), 'connect: refused\n']
				return { description: '', entries: [] }
			},
			async fstat() { return [] },
			async integrated() { return [] },
			async filelog() { return [] },
		})

		testName = 'analyzeBackout: describe error other than "no such changelist" propagates'
		let threw = false
		try {
			await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot, tgtRoot, xOrig: HEADER, xBack: XB, maxFiles: 100000, logger })
		}
		catch {
			threw = true
		}
		assert(threw, 'a non-"no such changelist" describe error must not be swallowed')
	}

	// ---------------- lagging integration: original's target CL exceeds xBack ----
	// Robomerge iscan integrate the original to the target with a CL number HIGHER than 
	// the backout's source CL (the global counter moved on). findOriginalTargetCl must
	// still find that integration -- bounding the search above by xBack drops it
	// and produces a spurious 'no-original-target-cl' block.
	{
		const XO = 100, XB = 200, Y_LATE = 300   // Y_LATE = target integration of XO, submitted late so > XB
		const sf = '//d/A/F', tf = '//d/B/F'
		const mock = batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [{ depotFile: sf, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					case `${sf}@${XO}`: return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${sf}@${XO - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					case `${tf}#2`: return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${tf}#1`: return [{ headRev: 1, headAction: 'edit', headDigest: 'Y', headType: 'text' }]
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tf) {
					return [{ change: Y_LATE, how: 'edit', toFile: tf, fromFile: sf, startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
				}
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tf && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: Y_LATE, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return []
			},
		})

		testName = 'findOriginalTargetCl: late integration (target CL > xBack) is still found'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot: '//d/A/...', tgtRoot: '//d/B/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: [] })
		assert(a.abortReason === null, `expected no abort, got ${a.abortReason}`)
		assert(a.originalTargetCl === Y_LATE, `expected Y=${Y_LATE} found despite > xBack, got ${a.originalTargetCl}`)
	}

	// ---------------- nB==1 branch-in / populate is NOT a stomp -----------------
	// the file's first revision on B was a populate that branched source revs #1..#7 in
	// one go, so X_orig's content arrived baked into B#1 (nB==1). vBpre is absent
	// only because there is no rev 0 -- B never had its own content to stomp. The
	// old signature (vBpost==vApost && vBpre!=vApre) fired anyway and produced a
	// restore-candidate whose vBpre-absent state deleted a legitimately-present file.
	// A genuine content stomp overwrites a pre-existing B revision (nB>=2), so this
	// must classify as normal and let the plain backout integrate run.
	{
		const XO = 100, XB = 200, Y_POP = 150   // Y_POP populated B#1 from src #1..#7
		const sf = '//d/A/F', tf = '//d/B/F'
		const mock = batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [{ depotFile: sf, action: 'edit', rev: 7, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					case `${sf}@${XO}`: return [{ headRev: 7, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${sf}@${XO - 1}`: return [{ headRev: 6, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					case `${tf}#1`: return [{ headRev: 1, headAction: 'branch', headDigest: 'X', headType: 'text' }] // vBpost==vApost
					case tf: return [{ headRev: 1, headAction: 'branch', headDigest: 'X', headType: 'text' }] // head still present (populate content) -> the delete path, not the already-restored short-circuit
					default: return []   // tf#0 never queried; getTargetStateAtRev returns absent for rev<=0
				}
			},
			async integrated(_ws: any, depotPath: string) {
				// The populate: one branch record spanning source revs #1..#7, covering srcRev 7 at X_orig.
				if (String(depotPath) === tf) {
					return [{ change: Y_POP, how: 'branch', toFile: tf, fromFile: sf, startFromRev: '#none', endFromRev: '#7', startToRev: '#none', endToRev: '#1' }]
				}
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				// nB discovery: the "stomp" landed at rev 1 (the populate) @ change Y_POP.
				if (String(depotPath) === tf && begin === '1' && end === '#head') {
					return [{ rev0: '1', change0: Y_POP, action0: 'branch' }]
				}
				return []   // post-stomp-edit guard: nothing after nB
			},
		})

		testName = 'analyzeBackout: nB==1 populate/branch-in is normal, not a restore-candidate'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot: '//d/A/...', tgtRoot: '//d/B/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: [] })
		const e = a.entries.length === 1 ? a.entries[0] : null
		assert(!!e && e.classification === 'normal',
			`nB==1 branch-in must be normal (else the backout deletes a present file), got ${e && e.classification}`,
			[JSON.stringify(e)])
	}

	// ---------------- classifyBackoutRestore: accept incoming when we can't analyze
	// A confirmed [Backout] whose original we can't locate (or is populate-sized)
	// means we cannot establish that a stomp happened. Rather than block a human --
	// the noise that swamped freshly-created branches, whose content traces back to
	// the populate that made them -- accept the incoming change and let the plain
	// backout integrate. We only block when a stomp is CONFIRMED (see the edited /
	// mixed-candidate cases below). The kill switch and non-backout cases proceed too.
	{
		const mkParams = (mock: any, opts: { enabled?: boolean, isBackout?: boolean, maxFiles?: number } = {}): BackoutRestoreParams => ({
			pending: { change: { isBackout: opts.isBackout ?? true, backoutSourceCl: 100, cl: 200, targetWorkspace: 'ws', source: '' }, newCl: 500 } as any,
			p4Source: mock, p4Target: mock,
			srcRoot: '//d/B/...', tgtRoot: '//d/C/...', tgtName: 'C',
			enabled: opts.enabled ?? true, maxFiles: opts.maxFiles ?? 100000, logger, knownStreamRoots: [],
		})
		// X_orig describe returns no entries -> analyzeBackout aborts.
		const abortMock = batched({
			async opened() { return [] },           // no brand-new-file candidates
			async describe() { return { description: '', entries: [] } },
		})

		testName = 'classify: un-analyzable backout (original not locatable) accepts the incoming change'
		const unlocatable = await classifyBackoutRestore(mkParams(abortMock))
		assert(unlocatable.outcome === 'proceed', `expected proceed when the original can't be located, got ${unlocatable.outcome}`, [JSON.stringify(unlocatable)])

		testName = 'classify: kill switch / disabled -> proceed'
		const disabled = await classifyBackoutRestore(mkParams(abortMock, { enabled: false }))
		assert(disabled.outcome === 'proceed', `expected proceed when disabled, got ${disabled.outcome}`)

		testName = 'classify: non-backout -> proceed'
		const notBackout = await classifyBackoutRestore(mkParams(abortMock, { isBackout: false }))
		assert(notBackout.outcome === 'proceed', `expected proceed for non-backout, got ${notBackout.outcome}`)

		// Oversized original (e.g. a stream populate) must not crash and must not
		// block. The bounded describe (-m) caps the file list; when it comes back
		// over the limit we can't analyze it (and describing it in full would build
		// a >512MB string and take the node down), so we accept the incoming change
		// instead of blocking a human.
		testName = 'classify: oversized original (populate-sized) accepts the incoming change'
		const oversizedMock = batched({
			async opened() { return [] },
			// Honor -m: return maxFiles entries so the bounded probe sees "oversized".
			async describe(_cl: number, maxFiles?: number) {
				const n = maxFiles ?? 1
				const entries = []
				for (let i = 0; i < n; i++) {
					entries.push({ depotFile: `//d/B/f${i}`, rev: '2', action: 'branch' })
				}
				return { description: '', entries }
			},
		})
		const oversized = await classifyBackoutRestore(mkParams(oversizedMock, { maxFiles: 3 }))
		assert(oversized.outcome === 'proceed', `expected proceed on oversized original, got ${oversized.outcome}`, [JSON.stringify(oversized)])
	}

	// ---------------- multi-hop via an intermediate stream --------------------
	// The original cascaded Up -> Mid -> Src -> Tgt, so it reached Src NOT directly
	// from Up but via Mid. There is therefore no "Src integrated X_orig from Up"
	// record, and chasing the upstream CL number across hops whiffs (the live
	// failure). The backout CL on Src, however, reverts a concrete Src revision;
	// the revision just before it holds the original content and its changelist is
	// the real source-side original (S_ORIG). analyzeBackout must read that from the
	// backout's own reverted revision rather than translate the upstream number.
	{
		const XO = 100        // original, on the upstream release stream (Up)
		const S_ORIG = 150    // the Src CL the backout reverts (arrived via Mid, not direct from Up)
		const XB = 200        // the backout, on Src
		const Y_TGT = 175     // Tgt CL that integrated S_ORIG
		const upF = '//d/Up/F'
		const srcF = '//d/Src/F'
		const tgtF = '//d/Tgt/F'
		const mock = batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [{ depotFile: upF, action: 'edit', rev: 2, type: 'text' }] }
				// The backout on Src reverts Src#2 (its own rev is #3).
				if (cl === XB) return { description: '[Backout]', entries: [{ depotFile: srcF, action: 'delete', rev: 3, type: 'text' }] }
				if (cl === S_ORIG) return { description: 'x', entries: [{ depotFile: srcF, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					// deriveSourceOriginalFromBackout: rev before the backout (#2) -> S_ORIG.
					case `${srcF}#2`: return [{ headRev: 2, headChange: S_ORIG, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					// findOriginalTargetCl + per-file classification, against translated xOrig=S_ORIG.
					case `${srcF}@${S_ORIG}`: return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${srcF}@${S_ORIG - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'v1', headType: 'text' }]
					case `${tgtF}#2`: return [{ headRev: 2, headAction: 'edit', headDigest: 'X', headType: 'text' }]
					case `${tgtF}#1`: return [{ headRev: 1, headAction: 'edit', headDigest: 'Y', headType: 'text' }]
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tgtF) {
					return [{ change: Y_TGT, how: 'edit', toFile: tgtF, fromFile: srcF, startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
				}
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tgtF && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: Y_TGT, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return []
			},
			// Old upstream-root path would resolve Up here, then fail to find a direct
			// Up->Src integration record (there is none) -- proving the backout-derived
			// path is what resolves it, not stream-root resolution.
			async streams() { return new Map<string, any>([['//d/Up', { stream: '//d/Up' }], ['//d/Src', { stream: '//d/Src' }]]) },
		})

		testName = 'analyzeBackout: multi-hop via intermediate stream resolves original from the backout revision'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot: '//d/Src/...', tgtRoot: '//d/Tgt/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: ['//d/Src/...', '//d/Tgt/...'] })
		assert(a.abortReason === null, `expected no abort (original derived from backout revision), got ${a.abortReason}`)
		assert(a.originalTargetCl === Y_TGT, `expected Y=${Y_TGT}, got ${a.originalTargetCl}`)
	}

	// ---------------- per-file Y: split integration should not block ------------
	// A backout where one file's original integration to B landed in a DIFFERENT CL
	// than the majority must not drag the whole CL into a block. fileA is a genuine
	// stomp (restore-candidate); fileB's original content was never integrated to B
	// (its only integrated record doesn't cover the source rev at X_orig), so it is
	// 'normal' (plain backout). Expected outcome 'candidates', not 'blocked'. Pre-fix
	// fileB was 'no-pre-rev' under the single global Y and got promoted to a block.
	await (async () => {
		const XO = 100, XB = 200, YA = 150
		const srcRoot = '//d/A/...', tgtRoot = '//d/B/...'
		const srcA = '//d/A/FA', tgtA = '//d/B/FA'
		const srcB = '//d/A/FB', tgtB = '//d/B/FB'
		const mock = batched({
			async opened() { return [] },
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [
					{ depotFile: srcA, action: 'edit', rev: 2, type: 'text' },
					{ depotFile: srcB, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					// fileA: genuine stomp (vApre=P, vApost=Q; vBpre=Zdiff, vBpost=Q; head=Q)
					case `${srcA}@${XO}`: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					case `${srcA}@${XO - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'P', headType: 'text' }]
					case `${tgtA}#2`: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					case `${tgtA}#1`: return [{ headRev: 1, headAction: 'edit', headDigest: 'Zdiff', headType: 'text' }]
					case tgtA: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					// fileB: source rev at X_orig = 2 (drives findOriginalTargetCl coverage)
					case `${srcB}@${XO}`: return [{ headRev: 2, headAction: 'edit', headDigest: 'QB', headType: 'text' }]
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tgtA) return [{ change: YA, how: 'edit', toFile: tgtA, fromFile: srcA, startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
				// fileB: the only record covers source rev #3, NOT the X_orig rev #2 -> no coverage
				if (String(depotPath) === tgtB) return [{ change: 170, how: 'edit', toFile: tgtB, fromFile: srcB, startFromRev: '#2', endFromRev: '#3', startToRev: '#3', endToRev: '#3' }]
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tgtA && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: YA, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return []
			},
		})
		const params: BackoutRestoreParams = {
			pending: { change: { isBackout: true, backoutSourceCl: XO, cl: XB, targetWorkspace: 'ws', source: '' }, newCl: 500 } as any,
			p4Source: mock, p4Target: mock,
			srcRoot, tgtRoot, tgtName: 'B',
			enabled: true, maxFiles: 100000, logger, knownStreamRoots: [],
		}
		testName = 'per-file Y: split integration keeps the genuine candidate and blocks nothing'
		const res = await classifyBackoutRestore(params)
		assert(res.outcome === 'candidates', `expected candidates (fileB is normal, fileA restorable), got ${res.outcome}`, [JSON.stringify(res).slice(0, 300)])
	})()

	// ---------------- unanalyzable file does not block a real candidate ----------
	// If a file's source rev at X_orig can't be resolved (fstat returns nothing) it
	// is unanalyzable. It must NOT be silently reclassified to a restore, but it
	// also must NOT block: the genuine candidate (fileA) is still restored and the
	// unanalyzable file (fileB) is left to the plain backout merge (best-effort
	// partial -- we never fabricate a "needs a human" block).
	await (async () => {
		const XO = 100, XB = 200, YA = 150
		const srcRoot = '//d/A/...', tgtRoot = '//d/B/...'
		const srcA = '//d/A/FA', tgtA = '//d/B/FA'
		const srcB = '//d/A/FB'
		const mock = batched({
			async opened() { return [] },
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [
					{ depotFile: srcA, action: 'edit', rev: 2, type: 'text' },
					{ depotFile: srcB, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					case `${srcA}@${XO}`: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					case `${srcA}@${XO - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'P', headType: 'text' }]
					case `${tgtA}#2`: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					case `${tgtA}#1`: return [{ headRev: 1, headAction: 'edit', headDigest: 'Zdiff', headType: 'text' }]
					case tgtA: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					// srcB@XO deliberately absent -> srcRevAtXOrig NaN -> 'unresolved' -> fail-closed
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tgtA) return [{ change: YA, how: 'edit', toFile: tgtA, fromFile: srcA, startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tgtA && begin === '1' && end === '#head') {
					return [{ rev0: '2', change0: YA, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				}
				return []
			},
		})
		const params: BackoutRestoreParams = {
			pending: { change: { isBackout: true, backoutSourceCl: XO, cl: XB, targetWorkspace: 'ws', source: '' }, newCl: 500 } as any,
			p4Source: mock, p4Target: mock,
			srcRoot, tgtRoot, tgtName: 'B',
			enabled: true, maxFiles: 100000, logger, knownStreamRoots: [],
		}
		testName = 'unanalyzable file does not block: the real candidate is still restored'
		const res = await classifyBackoutRestore(params) as any
		assert(res.outcome === 'candidates', `expected candidates (fileA restorable, fileB unanalyzable but non-blocking), got ${res.outcome}`, [JSON.stringify(res).slice(0, 300)])
		if (res.outcome === 'candidates') {
			assert(res.candidates.length === 1 && res.candidates[0].depotFileTarget === tgtA,
				'only the genuine stomp (fileA) should be a restore candidate; the unanalyzable fileB is left to the plain backout',
				[JSON.stringify(res.candidates).slice(0, 300)])
		}
	})()

	// ---------------- adversarial per-file Y: pick most-recent, no fabricated restore --
	// A churny file with TWO in-window integrations both covering the X_orig source
	// rev. Y ties to the most-recent CL (180). Its content there is NOT the original's,
	// so the file is 'normal' -- the older integration (150), which could have looked
	// like a stomp, must not be used to fabricate a restore. nB==4 proves the 180
	// record drove classification.
	{
		const XO = 100, XB = 200
		const srcF = '//d/A/F', tgtF = '//d/B/F'
		const mock = batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [{ depotFile: srcF, action: 'edit', rev: 2, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					case `${srcF}@${XO}`: return [{ headRev: 2, headAction: 'edit', headDigest: 'Q', headType: 'text' }]
					case `${srcF}@${XO - 1}`: return [{ headRev: 1, headAction: 'edit', headDigest: 'P', headType: 'text' }]
					case `${tgtF}#4`: return [{ headRev: 4, headAction: 'edit', headDigest: 'R', headType: 'text' }]  // vBpost under CL 180: not Q
					case `${tgtF}#3`: return [{ headRev: 3, headAction: 'edit', headDigest: 'P', headType: 'text' }]
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tgtF) return [
					{ change: 150, how: 'edit', toFile: tgtF, fromFile: srcF, startFromRev: '#1', endFromRev: '#2', startToRev: '#3', endToRev: '#3' },
					{ change: 180, how: 'edit', toFile: tgtF, fromFile: srcF, startFromRev: '#1', endFromRev: '#2', startToRev: '#4', endToRev: '#4' },
				]
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tgtF && begin === '1' && end === '#head') {
					return [{ rev0: '4', change0: 180, action0: 'edit', rev1: '3', change1: 150, action1: 'edit', rev2: '1', change2: 90, action2: 'add' }]
				}
				return []
			},
		})
		testName = 'per-file Y: two covering integrations pick the most-recent, no fabricated restore'
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot: '//d/A/...', tgtRoot: '//d/B/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: [] })
		const e = a.entries.length === 1 ? a.entries[0] : null
		assert(!!e && e.classification === 'normal' && e.nB === 4,
			`expected normal via the CL 180 record (nB=4), got ${e && e.classification} nB=${e && e.nB}`, [JSON.stringify(e)])
	}

	// ---------------- multi-revision integrations ----------------
	// Source rev N has digest SN. CL 120 integrated source #6,#7 (B#5), CL 150 copied
	// source #8,#9 (B#6). xRev is the source rev at X_orig; bPre is B#5's content.
	const multiRevMock = (xRev: number, bPre: string) => {
		const XO = 100
		const srcF = '//d/A/F', tgtF = '//d/B/F'
		const rec = (rev: number, digest: string) => [{ headRev: rev, headAction: 'edit', headDigest: digest, headType: 'text' }]
		return batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [{ depotFile: srcF, action: 'edit', rev: xRev, type: 'text' }] }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, pathArg: string) {
				switch (String(pathArg)) {
					case `${srcF}@${XO}`: return rec(xRev, `S${xRev}`)
					case `${srcF}@${XO - 1}`: return rec(xRev - 1, `S${xRev - 1}`)
					case `${srcF}#5`: return rec(5, 'S5')
					case `${srcF}#7`: return rec(7, 'S7')
					case `${tgtF}#4`: return rec(4, 'B4')
					case `${tgtF}#5`: return rec(5, bPre)
					case `${tgtF}#6`: return rec(6, 'S9')
					case tgtF: return rec(6, 'S9')
					default: return []
				}
			},
			async integrated(_ws: any, depotPath: string) {
				if (String(depotPath) === tgtF) return [
					{ change: 120, how: 'merge from', toFile: tgtF, fromFile: srcF, startFromRev: '#5', endFromRev: '#7', startToRev: '#4', endToRev: '#5' },
					{ change: 150, how: 'copy from', toFile: tgtF, fromFile: srcF, startFromRev: '#7', endFromRev: '#9', startToRev: '#5', endToRev: '#6' },
				]
				return []
			},
			async filelog(_ws: any, depotPath: string, begin: string, end: string) {
				if (String(depotPath) === tgtF && begin === '1' && end === '#head') {
					return [{ rev0: '6', change0: 150, action0: 'integrate', rev1: '5', change1: 120, action1: 'integrate', rev2: '4', change2: 90, action2: 'edit' }]
				}
				return []
			},
		})
	}
	const analyzeMultiRev = (xRev: number, bPre: string) => analyzeBackout({ p4Target: multiRevMock(xRev, bPre), p4Source: multiRevMock(xRev, bPre),
		srcRoot: '//d/A/...', tgtRoot: '//d/B/...', xOrig: 100, xBack: 200, maxFiles: 100000, logger, knownStreamRoots: [] })
	{
		// B held S7 before the copy of #8,#9: it was behind, not stomped, though S7 != vApre (S8)
		testName = 'multi-revision integration: B at the base revision is normal, not a stomp'
		const a = await analyzeMultiRev(9, 'S7')
		const e = a.entries.length === 1 ? a.entries[0] : null
		assert(a.originalTargetCl === 150 && !!e && e.classification === 'normal' && e.nB === 6,
			`expected normal via CL 150 (nB=6), got ${e && e.classification} nB=${e && e.nB} Y=${a.originalTargetCl}`, [JSON.stringify(e)])
	}
	{
		testName = 'multi-revision integration: B with its own content before the copy is a restore-candidate'
		const a = await analyzeMultiRev(9, 'M5')
		const e = a.entries.length === 1 ? a.entries[0] : null
		assert(!!e && e.classification === 'restore-candidate',
			`expected restore-candidate, got ${e && e.classification}`, [JSON.stringify(e)])
	}
	{
		// source #7 is in CL 120's range (#6,#7), not CL 150's (#8,#9), though both records name #7
		testName = 'findOriginalTargetCl: startFromRev is the base, not the first integrated revision'
		const a = await analyzeMultiRev(7, 'S7')
		assert(a.originalTargetCl === 120, `expected CL 120, got ${a.originalTargetCl}`, [JSON.stringify(a.entries)])
	}

	// ---------------- one p4 command per step, not per file ----------------
	// Each step must ask about all the files at once, and every answer must still land on
	// its own file. Files by i % 4: 0 and 2 were stomped (restore candidates, except f8 and f12,
	// edited after the stomp, f12 by a change numbered after the backout's: any revision after the
	// stomp blocks); 1 was added by X_orig, and B had only a deleted file before it (normal:
	// absent before X_orig on both sides; p4 has no file at X_orig-1, so early files of that
	// query miss records later ones have); 3 matches A.
	// Digests differ per file, so an answer given to the wrong file changes the outcome.
	const manyFiles = async (n: number, dir: string) => {
		const XO = 100, XB = 200, YC = 150
		const src = (i: number) => `//d/A/${dir}/f${i}`, tgt = (i: number) => `//d/B/${dir}/f${i}`
		const rec = (rev: number, digest: string) => [{ headRev: rev, headAction: 'edit', headDigest: digest, headType: 'text' }]
		const inner = batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: Array.from({length: n}, (_, i) => ({ depotFile: src(i), action: i % 4 === 1 ? 'add' : 'edit', rev: i % 4 === 1 ? 1 : 2, type: 'text' })) }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, path: string) {
				const m = path.match(/^\/\/d\/([AB])\/.*\/f(\d+)(.*)$/)!
				const i = Number(m[2])
				switch (`${m[1]}${m[3]}`) {
					case `A@${XO}`: return rec(i % 4 === 1 ? 1 : 2, `X${i}`)
					case `A@${XO - 1}`: return i % 4 === 1 ? [] : rec(1, `v${i}`)
					case 'B#2': return rec(2, `X${i}`)
					case 'B#1': return i % 4 === 1 ? [{ headRev: 1, headAction: 'delete', headType: 'text' }] : rec(1, i % 2 === 0 ? `Y${i}` : `v${i}`)
					case 'B': return rec(2, `X${i}`)
					default: return []
				}
			},
			async integrated(_ws: any, path: string) {
				const added = Number(path.match(/\/f(\d+)$/)![1]) % 4 === 1
				return [{ change: YC, how: 'edit', toFile: path, fromFile: path.replace('//d/B/', '//d/A/'),
					startFromRev: added ? '#none' : '#1', endFromRev: added ? '#1' : '#2', startToRev: '#2', endToRev: '#2' }]
			},
			async filelog(_ws: any, path: string, begin: string) {
				if (begin === '1') return [{ rev0: '2', change0: YC, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }]
				// p4 gives the values as strings
				if (path.endsWith('/f8')) return [{ rev0: '3', change0: '160', action0: 'edit' }]
				if (path.endsWith('/f12')) return [{ rev0: '3', change0: String(XB + 50), action0: 'edit' }]
				return []
			},
		}) as any
		const calls = { fstat: 0, integrated: 0, filelogMany: 0 }
		const mock = {
			...inner,
			fstat: (...a: any[]) => { ++calls.fstat; return inner.fstat(...a) },
			integrated: (...a: any[]) => { ++calls.integrated; return inner.integrated(...a) },
			filelogMany: (...a: any[]) => { ++calls.filelogMany; return inner.filelogMany(...a) },
		} as any as PerforceContext
		const a = await analyzeBackout({ p4Target: mock, p4Source: mock, srcRoot: '//d/A/...', tgtRoot: '//d/B/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: [] })
		const expected = (i: number) => i === 8 || i === 12 ? 'restore-blocked-by-edits' : i % 2 === 0 ? 'restore-candidate' : 'normal'
		const wrong = a.entries.filter((e, i) => e.depotFileTarget !== tgt(i) || e.classification !== expected(i))
		return { a, calls, wrong }
	}
	{
		testName = 'analyzeBackout: one p4 command per step, whatever the file count'
		const N = 40
		const { a, calls, wrong } = await manyFiles(N, 'sub')
		// fstat: source @X_orig; vBpre, vBpost and vApre together; head for the stomped files.
		// filelog: the history of each file; the revisions after the stomp for the stomped files.
		assert(calls.fstat === 5 && calls.integrated === 1 && calls.filelogMany === 2,
			`expected 5 fstat, 1 integrated and 2 filelog commands for ${N} files`, [JSON.stringify(calls)])
		assert(a.entries.length === N && wrong.length === 0, 'each file should keep its own answers',
			[`${a.entries.length} entries`, JSON.stringify(wrong.slice(0, 2))])
	}
	{
		// paths long enough that each query needs more than one command: every command's answers count
		testName = 'analyzeBackout: answers from every command of a split query are kept'
		const N = 40
		const { a, calls, wrong } = await manyFiles(N, 'x'.repeat(Math.ceil(MAX_ARG_CHARS / 20)))
		assert(calls.integrated > 1, 'expected the query to be split', [JSON.stringify(calls)])
		assert(a.entries.length === N && wrong.length === 0, 'each file should keep its own answers',
			[`${a.entries.length} entries`, JSON.stringify(wrong.slice(0, 2))])
	}

	// ---------------- p4 reports an error for one path: ask per file ----------------
	// An error p4 reports for one path (not a missing file, which is a warning) fails the whole
	// command. The files of that command are then asked about one at a time, so the error costs
	// only its own file, as when each file had its own command: here f1's vBpost reads as absent
	// (not a stomp), and f0 is still classified from its real states. A failure that isn't about
	// a path (no connection) fails the analysis instead of being asked about file by file, and an
	// error on a query whose errors always failed the analysis still does.
	{
		const XO = 100, XB = 200, YC = 150
		const src = (i: number) => `//d/A/f${i}`
		const rec = (rev: number, digest: string) => [{ headRev: rev, headAction: 'edit', headDigest: digest, headType: 'text' }]
		const pathError = () => new P4PathError('P4 Error: librarian', 'librarian error\n')
		const perPath = batched({
			async describe(cl: number) {
				if (cl === XO) return { description: 'x', entries: [0, 1].map(i => ({ depotFile: src(i), action: 'edit', rev: 2, type: 'text' })) }
				return { description: '', entries: [] }
			},
			async fstat(_ws: any, path: string) {
				if (path === '//d/B/f1#2') throw pathError()
				const m = path.match(/^\/\/d\/([AB])\/f\d+(.*)$/)!
				switch (`${m[1]}${m[2]}`) {
					case `A@${XO}`: return rec(2, 'X')
					case `A@${XO - 1}`: return rec(1, 'v1')
					case 'B#2': return rec(2, 'X')
					case 'B#1': return rec(1, 'v1')
					default: return []
				}
			},
			async integrated(_ws: any, path: string) {
				return [{ change: YC, how: 'edit', toFile: path, fromFile: path.replace('//d/B/', '//d/A/'), startFromRev: '#1', endFromRev: '#2', startToRev: '#2', endToRev: '#2' }]
			},
			async filelog(_ws: any, _path: string, begin: string) {
				return begin === '1' ? [{ rev0: '2', change0: YC, action0: 'edit', rev1: '1', change1: 90, action1: 'add' }] : []
			},
		}) as any
		const run = (overrides: any) => analyzeBackout({ p4Target: { ...perPath, ...overrides } as any, p4Source: { ...perPath, ...overrides } as any,
			srcRoot: '//d/A/...', tgtRoot: '//d/B/...', xOrig: XO, xBack: XB, maxFiles: 100000, logger, knownStreamRoots: [] })

		testName = 'analyzeBackout: an error p4 reports for one path costs only that file'
		const a = await run({
			async fstat(ws: any, paths: string | string[], opts?: any) {
				if (Array.isArray(paths) && paths.includes('//d/B/f1#2')) throw pathError()
				return perPath.fstat(ws, paths, opts)
			},
		})
		const [e0, e1] = a.entries
		assert(a.entries.length === 2 && e0.classification === 'normal' && e0.vBpostState?.kind === 'present'
			&& e1.classification === 'normal' && e1.vBpostState?.kind === 'absent',
			'expected f0 normal from its real states and f1 normal with vBpost absent', [JSON.stringify(a.entries)])

		testName = 'analyzeBackout: a failure that is not about a path fails the analysis without asking per file'
		let perFile = 0
		const connectionLost = await run({
			async fstat(ws: any, paths: string | string[], opts?: any) {
				if (!Array.isArray(paths)) ++perFile
				if (Array.isArray(paths) && paths.some(p => p.endsWith('#2'))) throw new Error('P4 Error: Connect to server failed')
				return perPath.fstat(ws, paths, opts)
			},
		}).then(() => 'resolved', () => 'rejected')
		assert(connectionLost === 'rejected' && perFile === 0, 'expected a rejection and no per-file queries', [connectionLost, `${perFile} per-file`])

		testName = 'analyzeBackout: an error p4 reports for one target file in p4 integrated still fails the analysis'
		const integratedError = await run({
			async integrated(ws: any, paths: string | string[], opts?: any) {
				if (Array.isArray(paths) || paths === '//d/B/f1') throw pathError()
				return perPath.integrated(ws, paths, opts)
			},
		}).then(() => 'resolved', () => 'rejected')
		assert(integratedError === 'rejected', 'expected the analysis to fail, as when each file had its own command', [integratedError])

		testName = 'analyzeBackout: a source file p4 has no digest for keeps its rev and reads as no-digest'
		const noDigest = await run({
			async fstat(ws: any, paths: string | string[], opts?: any) {
				const all = typeof paths === 'string' ? [paths] : paths
				if (opts?.includeDigest && all.includes(`//d/A/f0@${XO}`)) throw pathError()
				const recs = await perPath.fstat(ws, paths, opts)
				return opts?.includeDigest ? recs : recs.map(({ headDigest: _, ...r }: any) => r)
			},
		})
		assert(noDigest.originalTargetCl === YC && noDigest.entries[0].classification === 'no-digest' && noDigest.entries[1].classification === 'normal',
			'expected Y found and f0 no-digest', [JSON.stringify(noDigest.entries)])
	}

	if (fails > 0) {
		logger.error(`backout-restore: ${fails} failure(s) of ${assertions} assertion(s)`)
	}
	else {
		logger.info(`backout-restore: ${assertions} assertion(s) passed`)
	}

	return fails
}
