// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { ContextualLogger } from '../common/logger'
import { ResolveResult } from '../common/perforce'
import { binaryConflicts, cleanBinaryMerges, conflictRecord, copiedAsPlanned, copyCandidates, describeEntries, DigestRecord, digestPaths, PreviewRecord } from './copy-binaries'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('CopyBinaries')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}

	// as integrate -n -Ob -Or -ztag -Mj reports a file needing a content resolve
	const preview = (name: string, extra?: Partial<PreviewRecord>): PreviewRecord => ({
		action: 'integrate', depotFile: `//D/Dev/${name}`, fromFile: `//D/Main/${name}`, baseName: `//D/Main/${name}`,
		baseRev: '1', startFromRev: '1', endFromRev: '2', workRev: '3', resolveType0: 'content', ...extra
	})
	// yours, base and theirs digests of a file previewed as above
	const digests = (name: string, yours: string, base: string, theirs: string, type = 'binary'): DigestRecord[] => [
		{ depotFile: `//D/Dev/${name}`, headRev: '3', headType: type, digest: yours },
		{ depotFile: `//D/Main/${name}`, headRev: '1', headType: type, digest: base },
		{ depotFile: `//D/Main/${name}`, headRev: '2', headType: type, digest: theirs },
	]
	const names = (recs: PreviewRecord[]) => recs.map(rec => rec.depotFile.split('/').pop()).join(',')

	// candidates: only a content resolve against the file's own history
	{
		const recs = [
			preview('a.uasset'),
			preview('typechange.uasset', { resolveType1: 'filetype' }),
			preview('moved.uasset', { resolveType1: 'move' }),
			preview('foreignbase.uasset', { baseName: '//D/Dev/foreignbase.uasset' }),
			preview('added.uasset', { action: 'branch', resolveType0: undefined, baseName: undefined, baseRev: undefined }),
			preview('deleted.uasset', { action: 'delete', resolveType0: undefined }),
		]
		assert(names(copyCandidates(recs)) === 'a.uasset', `only the plain content resolve is a candidate (got ${names(copyCandidates(recs))})`)
		assert(digestPaths([recs[0]]).join(' ') === '//D/Dev/a.uasset#3 //D/Main/a.uasset#1 //D/Main/a.uasset#2',
			`fstat target, base and source revisions (got ${digestPaths([recs[0]]).join(' ')})`)
	}

	// classification by digest
	{
		const recs = ['clean', 'same', 'conflict', 'keepyours', 'unchanged', 'text', 'nodigest'].map(name => preview(name))
		const fstat = [
			...digests('clean', 'B', 'B', 'T'),		// target unchanged: takes theirs
			...digests('same', 'X', 'B', 'X'),		// both made the same change: copy says up to date
			...digests('conflict', 'Y', 'B', 'T'),	// both changed: integrates and blocks as usual
			...digests('keepyours', 'Y', 'B', 'B'),	// source unchanged: resolve keeps yours
			...digests('unchanged', 'B', 'B', 'B'),
			...digests('text', 'B', 'B', 'T', 'text'),
			...digests('nodigest', '', 'B', 'T'),
		]
		assert(names(cleanBinaryMerges(recs, fstat)) === 'clean', `clean merges (got ${names(cleanBinaryMerges(recs, fstat))})`)

		// the target moved on since the preview: no digest for the revision previewed
		assert(cleanBinaryMerges([preview('clean', { workRev: '4' })], fstat).length === 0, 'a target revision without digests integrates as usual')

		assert(cleanBinaryMerges([preview('clean')], digests('clean', 'B', 'B', 'T', 'binary+l')).length === 1, 'binary+l is a binary')

		// only the target changed type: copy would take the source's
		const retyped = digests('clean', 'B', 'B', 'T')
		retyped[0].headType = 'binary+l'
		assert(cleanBinaryMerges([preview('clean')], retyped).length === 0, 'a target filetype the source lacks integrates as usual')
	}

	// conflicts: both sides changed a binary, differently
	{
		const recs = ['clean', 'same', 'conflict', 'keepyours', 'text', 'nodigest', 'retyped'].map(name => preview(name, { clientFile: `/ws/${name}` }))
		const fstat = [
			...digests('clean', 'B', 'B', 'T'),
			...digests('same', 'X', 'B', 'X'),
			...digests('conflict', 'Y', 'B', 'T'),
			...digests('keepyours', 'Y', 'B', 'B'),
			...digests('text', 'Y', 'B', 'T', 'text'),
			...digests('nodigest', 'Y', '', 'T'),
			...digests('retyped', 'Y', 'B', 'T'),
		]
		fstat[fstat.length - 3].headType = 'binary+l'
		assert(names(binaryConflicts(recs, fstat)) === 'conflict', `binary conflicts (got ${names(binaryConflicts(recs, fstat))})`)

		const record = conflictRecord(recs[2])
		assert(record.clientFile === '/ws/conflict' && record.targetDepotFile === '//D/Dev/conflict' && record.fromFile === '//D/Main/conflict'
			&& record.startFromRev === 1 && record.endFromRev === 2 && record.resolveType === 'content' && record.contentResolveType === '2wayraw',
			`listed as resolve -N would list it (got ${JSON.stringify(record)})`)
		assert(conflictRecord(preview('first', { clientFile: '/ws/first', startFromRev: 'none' })).startFromRev === 1, 'no start revision is the first')

		const entries = describeEntries([recs[0], recs[2]], fstat)
		assert(entries.map(entry => `${entry.depotFile}#${entry.rev} ${entry.action} ${entry.type}`).join(',') ===
			'//D/Dev/clean#3 integrate binary,//D/Dev/conflict#3 integrate binary', `describe entries (got ${JSON.stringify(entries)})`)

		const result = new ResolveResult(null, [], logger)
		result.addConflicts([record])
		assert(result.hasConflict() && result.successfullyParsedConflicts() && result.getConflicts().length === 1
			&& result.getConflictsText().includes('//D/Main/conflict'), 'conflicts added to an empty resolve')
		// as p4.resolve returns when every file in the changelist resolved
		for (const resolved of [new ResolveResult(null, 'success', logger), new ResolveResult(null, ['success'], logger)]) {
			resolved.addConflicts([record])
			assert(resolved.hasConflict() && resolved.successfullyParsedConflicts() && !resolved.getConflictsText().includes('success'),
				`conflicts added to a resolve with nothing left (got ${resolved.getConflictsText()})`)
		}
		const refused = new ResolveResult(null, [], logger, 'p4 refused')
		refused.addConflicts([record])
		assert(!refused.successfullyParsedConflicts(), 'a refused resolve still has conflicts it could not list')
	}

	// what copy -v opened must match the plan
	{
		const planned = [preview('a'), preview('b')]
		const copy = (name: string, extra?: object) => ({ depotFile: `//D/Dev/${name}`, clientFile: `/ws/${name}`, action: 'integrate',
			fromFile: `//D/Main/${name}`, workRev: '3', endFromRev: '2', ...extra })
		assert(copiedAsPlanned(planned, [copy('a'), copy('b')]), 'opened as planned')
		assert(!copiedAsPlanned(planned, [copy('a')]), 'a file missing')
		assert(!copiedAsPlanned(planned, [copy('a'), copy('b', { workRev: '4' })]), 'target moved on')
		assert(!copiedAsPlanned(planned, [copy('a'), copy('b', { endFromRev: '3' })]), 'a later source revision')
		assert(!copiedAsPlanned(planned, [copy('a'), copy('b', { action: 'branch' })]), 'opened for another action')
		assert(!copiedAsPlanned(planned, [copy('a'), copy('b', { fromFile: '//D/Other/b' })]), 'copied from another file')
	}

	if (fails === 0) {
		logger.info(`Copy binaries tests passed (${assertions} assertions)`)
	}
	return fails
}
