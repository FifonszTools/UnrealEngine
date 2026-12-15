// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { ContextualLogger } from '../common/logger'
import { Node } from './graph'
import { getMoreDescEntries, isArtBulkMerge, isPopulate, isSameRootIntegration, isTrackIgnored, isUnderPrefix, mapPathToRoot, nodeMergeRoot } from './trackchange'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

// Unit tests for the path arithmetic trackChange uses to decide where a change went.
// trackChange used to treat the first two components of a depot path as "the stream", which
// is wrong for nodes with a streamSubpath and for nodes defined by an explicit rootPath.
// These pin the node-based replacement, which maps by the same root a real merge does.
export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('TrackChange')
	let fails = 0
	let assertions = 0
	let testName = ''
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`"${testName}" failed: ${colors.error(msg)}`)
			++fails
		}
	}
	const assertEq = (got: unknown, want: unknown, msg: string) =>
		assert(got === want, `${msg}: got ${JSON.stringify(got)}, wanted ${JSON.stringify(want)}`)

	// A node's `stream` is its rootPath minus '/...'; `streamRoot` is the branch's stream.
	// These mirror what findOrCreateStreamNode builds for each config shape.
	const node = (stream: string, streamRoot?: string) => new Node(stream as any, undefined, streamRoot)
	const subpath = node('//Depot/Main/Sub', '//Depot/Main')		// streamSubpath '/Sub/...'
	const targetSubpath = node('//Depot/Other/Sub', '//Depot/Other')	// same subpath, other stream
	const plainTarget = node('//Depot/Other', '//Depot/Other')		// no subpath
	const rootPathOnly = node('//Depot/Proj/Branches/One')			// explicit rootPath, no stream
	const siblingRootPath = node('//Depot/Proj/Branches/Two')
	// uniqueBranch: makeBranchId uses the branch name, but branch.stream is still set.
	const unique = node('SomeName', '//Depot/SomeName');

	(() => {
		testName = 'merge root comes from the stream, not the subpath root'
		assertEq(nodeMergeRoot(subpath), '//Depot/Main', 'streamSubpath node')
		assertEq(nodeMergeRoot(rootPathOnly), '//Depot/Proj/Branches/One', 'rootPath-only node')
		assertEq(nodeMergeRoot(undefined), null, 'no node')
		// A uniqueBranch node's own id is not a path, but its stream is, so it stays usable
		// as a merge target -- it used to be skipped outright.
		assertEq(nodeMergeRoot(unique), '//Depot/SomeName', 'uniqueBranch node')
	})();

	(() => {
		testName = 'prefix test respects path boundaries and server case insensitivity'
		assert(isUnderPrefix('//Depot/Main/a/b.txt', '//Depot/Main'), 'path under its root')
		assert(!isUnderPrefix('//Depot/MainRelease/a.txt', '//Depot/Main'),
			'sibling sharing a character prefix is not under it')
		assert(!isUnderPrefix('//Depot/Main', '//Depot/Main'),
			'the root itself is not under the root')
		assert(isUnderPrefix('//depot/MAIN/a.txt', '//Depot/Main'), 'case insensitive')
	})();

	(() => {
		testName = 'a subpath survives the map, on either end of the edge'
		// The subpath is a filter on which files flow, not a path shift, so it has to come
		// out the far side intact.
		assertEq(mapPathToRoot('//Depot/Main/Sub/a.txt', nodeMergeRoot(subpath)!, nodeMergeRoot(plainTarget)!),
			'//Depot/Other/Sub/a.txt', 'subpath source to plain target')
		// The target carrying its own subpath must not double it.
		assertEq(mapPathToRoot('//Depot/Main/Sub/a.txt', nodeMergeRoot(subpath)!, nodeMergeRoot(targetSubpath)!),
			'//Depot/Other/Sub/a.txt', 'subpath source to subpath target')
		// Two nodes on one stream share a merge root, and mapping between them would hand
		// back the source path and search the change's own files. The call sites skip that
		// pair rather than relying on node identity, which does not catch it.
		assertEq(nodeMergeRoot(plainTarget), nodeMergeRoot(targetSubpath),
			'a plain node and a subpath node on one stream share a merge root')
		assertEq(mapPathToRoot('//Depot/Other/a.txt', nodeMergeRoot(plainTarget)!, nodeMergeRoot(targetSubpath)!),
			'//Depot/Other/a.txt', 'equal roots map a path to itself')
		assertEq(mapPathToRoot('//Depot/Elsewhere/a.txt', '//Depot/Main', '//Depot/Other'), null,
			'a path outside the root does not map')
		assertEq(mapPathToRoot('//Depot/MainRelease/a.txt', '//Depot/Main', '//Depot/Other'), null,
			'a sibling sharing a character prefix does not map')
		assertEq(mapPathToRoot('//depot/main/Sub/a.txt', '//Depot/Main', '//Depot/Other'),
			'//Depot/Other/Sub/a.txt', 'case-differing prefix still slices at the right offset')
	})();

	(() => {
		testName = 'same-root integration records are reverts, not forward merges'
		const root = nodeMergeRoot(subpath)!
		assert(isSameRootIntegration({toFile: '//Depot/Main/Sub/a.txt', fromFile: '//Depot/Main/Sub/a.txt'}, root),
			'a record inside the root is a revert')
		assert(!isSameRootIntegration({toFile: '//Depot/Main/Sub/a.txt', fromFile: '//Depot/Other/Sub/a.txt'}, root),
			'a record leaving the root is a forward merge')
		// The root says nothing about a record whose own queried side sits outside it, so
		// those fall back to comparing the record against itself.
		assert(isSameRootIntegration({toFile: '//Depot/Main/Elsewhere/a.txt', fromFile: '//Depot/Main/Other/a.txt'}, root),
			'outside the root, an in-stream record is still a revert')
		assert(!isSameRootIntegration({toFile: '//Depot/Main/Elsewhere/a.txt', fromFile: '//Depot/Other/a.txt'}, root),
			'outside the root, a cross-stream record is still a merge')
		assert(isSameRootIntegration({toFile: '//Depot/Main/a.txt', fromFile: '//depot/MAIN/b.txt'}, null),
			'no root: fallback is case insensitive')
	})();

	(() => {
		testName = 'sibling rootPath nodes are no longer collapsed'
		// Both roots share their first two components, so the old two-component guess could
		// not tell them apart and read every merge between them as a revert.
		const root = nodeMergeRoot(rootPathOnly)!
		assert(root !== nodeMergeRoot(siblingRootPath), 'sibling rootPath nodes stay distinct')
		assert(!isSameRootIntegration(
				{toFile: '//Depot/Proj/Branches/One/a.txt', fromFile: '//Depot/Proj/Branches/Two/a.txt'}, root),
			'a merge between sibling rootPath branches is not a revert')
		assertEq(mapPathToRoot('//Depot/Proj/Branches/One/a.txt', root, nodeMergeRoot(siblingRootPath)!),
			'//Depot/Proj/Branches/Two/a.txt', 'and it maps without re-inserting the source root')
	})();

	(() => {
		testName = 'deeper stream depots need no special casing'
		const deep = node('//Deep/Team/Stream', '//Deep/Team/Stream')
		assert(isUnderPrefix('//Deep/Team/Stream/a.txt', nodeMergeRoot(deep)!),
			'a file in a depth-2 stream is under its node root')
		assert(!isSameRootIntegration(
				{toFile: '//Deep/Team/Stream/a.txt', fromFile: '//Deep/Team/Other/a.txt'}, nodeMergeRoot(deep)!),
			'two depth-2 streams in one depot are not the same root')
	})();

	(() => {
		testName = 'isPopulate matches populate formats, not the word'
		for (const desc of [
			'Initial branch of files from Main (//Depot/Main) to Dev-A (//Depot/Dev-A)\n',
			'Initial branch of files from //Depot/Main to //Depot/Dev-A',
			'Populate -S //Depot/Release-1 -r.',
			'Populate -r -S //Depot/Dev-A from //Depot/Main@1234',
			'Populate Release-2 from Dev-Release-2 at CL 1234',
			'Populate Release-1 from Dev-Release-1 at CL1234',
			'Populate Dev-A from Main at CL 1234 (part 3/218)\r\nextra line',
			'Populate //Depot/Dev-A from //Depot/Main@1234 (slice 3/218)',
			'Populate //Depot/Dev-B from //Depot/Release-1 @ 1234',
		]) {
			assert(isPopulate(desc), `populate: ${JSON.stringify(desc)}`)
		}
		for (const desc of [
			'New city: Populated all the denizens',
			'Populate the city with denizens',
			'Populate the city from the spreadsheet',
			'Fix PopulateWidgets crash\n\nPopulate -S in a later line',
			'Thanks to Pat Populate',
			'Merging //Depot/Main to Dev-A (//Depot/Dev-A)',
		]) {
			assert(!isPopulate(desc), `not a populate: ${JSON.stringify(desc)}`)
		}
	})();

	(() => {
		testName = 'isArtBulkMerge matches the line ART ends a bulk merge with'
		assert(isArtBulkMerge('Updating //Depot/Dev-B from //Depot/Dev-A @ CL# 1234 [1 of 1]\n\n\t#robomerge -Dev-A\n\nBulk merge by ART (robomerge-art)\n'),
			'bulk merge')
		assert(!isArtBulkMerge('Updating //Depot/Dev-B from //Depot/Dev-A @ CL# 1234\n'), 'a manual merge')
		assert(!isArtBulkMerge('Fix the bulk merge by ART docs'), 'mid-line')
	})();

	(() => {
		testName = 'isTrackIgnored reads the tag as targets.ts does'
		for (const desc of [
			'Fix\n#ROBOMERGE-TRACK-IGNORE\n',
			'Fix\n#robomerge-track-ignore',
			'Fix\n  #ROBOMERGE-TRACK-IGNORE: bad merge',
			'Fix\n\u00a0#ROBOMERGE-TRACK-IGNORE',	// trim() strips a pasted non-breaking space too
		]) {
			assert(isTrackIgnored(desc), `ignored: ${JSON.stringify(desc)}`)
		}
		for (const desc of [
			'Fix\n#ROBOMERGE-TRACK-IGNORED',
			'Fix\n#ROBOMERGE-TRACK-IGNORE-ME',
			'Fix mentioning #ROBOMERGE-TRACK-IGNORE mid-line',
		]) {
			assert(!isTrackIgnored(desc), `not ignored: ${JSON.stringify(desc)}`)
		}
	})();

	await (async () => {
		testName = 'getMoreDescEntries samples a root change a slice of directories at a time'
		const entry = (depotFile: string, action = 'edit') => ({ depotFile, action, rev: 1, type: 'text' })
		const asked: string[] = []
		const dirs = ['A', 'B', 'C', 'D', 'E', 'F', 'G'].map(d => `//Depot/Main/${d}`)
		const p4 = {
			files: async (path: string, max?: number) => {
				asked.push(`${path} ${max}`)
				return path.startsWith('//Depot/Main/*') ? [] : [entry(path.replace('/...@=7', '/x')), entry(path.replace('/...@=7', '/m'), 'move/delete')]
			},
			dirs: async (path: string) => { asked.push(`dirs ${path}`); return dirs },
			describe: async () => { throw new Error('a root change is not described') },
		} as any
		const desc = { path: '//Depot/Main/...', entries: [entry('//Depot/Main/first')] } as any
		await getMoreDescEntries(p4, 7, desc)
		assertEq(asked.join(), '//Depot/Main/*@=7 5,dirs //Depot/Main/*@=7,' + dirs.slice(0, 5).map(d => `${d}/...@=7 5`).join(), 'files asked for')
		assertEq(desc.entries.map((e: any) => e.depotFile).join(), ['//Depot/Main/first', ...dirs.slice(0, 5).map(d => `${d}/x`)].join(), 'entries, without moves')

		testName = 'getMoreDescEntries goes on to the next slice of directories while it has only one file'
		const sliced: string[] = []
		const sparse = {
			files: async (path: string) => {
				sliced.push(path)
				return path.startsWith('//Depot/Main/F/') ? [entry('//Depot/Main/F/x')] : [entry(path.replace('/...@=7', '/m'), 'move/delete')]
			},
			dirs: async () => dirs,
		} as any
		const sparseDesc = { path: '//Depot/Main/...', entries: [entry('//Depot/Main/first')] } as any
		await getMoreDescEntries(sparse, 7, sparseDesc)
		assertEq(sliced.length, 1 + dirs.length, 'files asked for')
		assertEq(sparseDesc.entries.map((e: any) => e.depotFile).join(), '//Depot/Main/first,//Depot/Main/F/x', 'entries')

		testName = 'getMoreDescEntries describes a block of a change elsewhere'
		let describedWith: any
		let describedCL = 0
		const other = { describe: async (cl: number, opts: any) => { describedCL = cl; describedWith = opts; return { entries: [entry('//Depot/Main/Sub/a'), entry('//Depot/Main/Sub/b')] } } } as any
		const subDesc = { path: '//Depot/Main/Sub/a', entries: [entry('//Depot/Main/Sub/a')] } as any
		await getMoreDescEntries(other, 7, subDesc)
		assertEq(describedCL, 7, 'change described')
		assertEq(describedWith && describedWith.maxFiles, 100, 'described up to')
		assertEq(subDesc.entries.length, 2, 'entries')
	})();

	if (fails === 0) {
		logger.info(colors.info(`TrackChange tests passed (${assertions} assertions)`))
	}
	else {
		logger.error(`TrackChange tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
