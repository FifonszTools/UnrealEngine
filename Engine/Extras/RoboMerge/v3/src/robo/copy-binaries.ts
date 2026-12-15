// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Integrating a file that needs a content resolve sends the target revision to RoboMerge's workspace, and
// resolving it sends the source revision: twice the file's size for a binary. Where the digests show a binary
// merges cleanly (the target hasn't changed since the base), copy -v opens it as the merge with nothing sent.
// Where both sides changed a binary, the merge blocks on it without integrating any binary: resolve -N records are
// made for the conflicts from the preview, and a stomp copies the binaries once it's verified.

import { ConflictedResolveNFile, DescribeEntry } from '../common/perforce'

// A file in the output of integrate -n -Ob -Or (p4 -ztag -Mj)
export interface PreviewRecord {
	depotFile: string
	clientFile?: string
	fromFile: string
	// a move's target file before the move: the file to name to integrate it
	remappedFrom?: string
	action: string
	workRev?: string
	startFromRev?: string
	endFromRev?: string
	baseName?: string
	baseRev?: string
	resolveType0?: string
	resolveType1?: string
}

// A file revision in the output of fstat -Ol
export interface DigestRecord {
	depotFile: string
	headRev: string | number
	headType?: string
	digest?: string
}

// A file in the output of copy -v
export interface CopyRecord {
	depotFile: string
	clientFile: string
	action: string
	fromFile: string
	workRev?: string
	endFromRev?: string
}

// Files whose only resolve is of content against a base in the file they come from
export function copyCandidates(preview: PreviewRecord[]) {
	return preview.filter(rec => rec.action === 'integrate' && rec.resolveType0 === 'content' && !rec.resolveType1
		&& rec.baseName === rec.fromFile && !!rec.baseRev && !!rec.workRev && !!rec.endFromRev)
}

// The revisions to fstat -Ol for each candidate: target, base and source
export function digestPaths(candidates: PreviewRecord[]) {
	return candidates.flatMap(rec => [`${rec.depotFile}#${rec.workRev}`, `${rec.fromFile}#${rec.baseRev}`, `${rec.fromFile}#${rec.endFromRev}`])
}

function byRevision(digests: DigestRecord[]) {
	const byRev = new Map<string, DigestRecord>()
	for (const rec of digests) {
		byRev.set(`${rec.depotFile}#${rec.headRev}`, rec)
	}
	return byRev
}

// Each candidate's target, base and source digests where all are known and it is a binary of the source's filetype
// (copy takes the source's filetype, where a resolve may keep the target's)
function binaryRevisions(candidates: PreviewRecord[], digests: DigestRecord[]) {
	const byRev = byRevision(digests)
	return candidates.flatMap(rec => {
		const yours = byRev.get(`${rec.depotFile}#${rec.workRev}`)
		const base = byRev.get(`${rec.fromFile}#${rec.baseRev}`)
		const theirs = byRev.get(`${rec.fromFile}#${rec.endFromRev}`)
		return yours && base && theirs && yours.digest && base.digest && theirs.digest
			&& yours.headType && yours.headType.startsWith('binary') && yours.headType === theirs.headType
			? [{rec, yours: yours.digest, base: base.digest, theirs: theirs.digest}] : []
	})
}

// The binaries whose resolve would take the source's content: the target matches the base and the source doesn't
export function cleanBinaryMerges(candidates: PreviewRecord[], digests: DigestRecord[]) {
	return binaryRevisions(candidates, digests)
		// a target that already has the source's content can't be copied: p4 says it's up to date
		.filter(file => file.yours === file.base && file.theirs !== file.yours)
		.map(file => file.rec)
}

// The binaries both sides changed, differently: a resolve can only take one side
export function binaryConflicts(candidates: PreviewRecord[], digests: DigestRecord[]) {
	return binaryRevisions(candidates, digests)
		.filter(file => file.yours !== file.base && file.theirs !== file.base && file.theirs !== file.yours && !!file.rec.clientFile)
		.map(file => file.rec)
}

// What resolve -N would list for a binary conflict
export function conflictRecord(rec: PreviewRecord): ConflictedResolveNFile {
	return {
		clientFile: rec.clientFile!,
		targetDepotFile: rec.depotFile,
		fromFile: rec.fromFile,
		startFromRev: !rec.startFromRev || rec.startFromRev === 'none' ? 1 : parseInt(rec.startFromRev),
		endFromRev: parseInt(rec.endFromRev!),
		resolveType: 'content',
		resolveFlag: 'c',
		contentResolveType: '2wayraw',
	}
}

// What describe would list for a binary left out of the merge, had it been integrated
export function describeEntries(leftOut: PreviewRecord[], digests: DigestRecord[]): DescribeEntry[] {
	const byRev = byRevision(digests)
	return leftOut.map(rec => ({
		depotFile: rec.depotFile,
		action: 'integrate',
		rev: Number(rec.workRev),
		type: byRev.get(`${rec.depotFile}#${rec.workRev}`)!.headType!,
	}))
}

// Whether copy -v opened each file as planned: from the same source revision, over the target revision the digests were for
export function copiedAsPlanned(planned: PreviewRecord[], copied: CopyRecord[]) {
	const byFile = new Map(copied.map(rec => [rec.depotFile, rec]))
	return copied.length === planned.length && planned.every(rec => {
		const copy = byFile.get(rec.depotFile)
		return !!copy && copy.action === 'integrate' && copy.fromFile === rec.fromFile && copy.workRev === rec.workRev && copy.endFromRev === rec.endFromRev
	})
}
