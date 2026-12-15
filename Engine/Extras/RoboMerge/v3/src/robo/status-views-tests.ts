// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger } from '../common/logger'
import { rememberOwnWorkspace } from './own-workspaces'
import { commitErrorOf } from './status-types'
import { changeFolder, projectBranchStatus, shownMessage, StatusViewer } from './status-views'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

const DESCRIPTION = 'Secret project work'
const CONFLICTS_TEXT = 'raw resolve output'

function liveStatus(): any {
	return {
		bot: 'BOT', branch_spec_cl: -1, tick_count: 9, display_name: 'Main', is_blocked: false,
		available: {type: 'available', startedAt: new Date(0)},
		queue: [{cl: 5, who: 'someone', timestamp: 1}],
		def: {
			name: 'Main', upperName: 'MAIN', rootPath: '//Proj/Main/Sub/...', stream: '//Proj/Main', visibility: ['fte'], isMonitored: true,
			flowsTo: ['DEV-A', 'DEV-B'], aliases: ['M'],
			config: {graphNodeColor: '#fff', slackChannel: 'C123', excludeAuthors: ['bot']},
			edgeProperties: [['DEV-A', {lastGoodCLPath: '//Proj/Gate/cl.txt', approval: {channelId: 'C9', description: 'ask'}}], ['DEV-B', {incognitoMode: true}]],
			branchspec: 'stuff'
		},
		conflicts: [{cl: 10, sourceCl: 10, target: 'DEV-A', kind: 'Merge conflict', author: 'a', owner: 'o', nagCount: 1,
			shelfSubmit: {shelfCl: 70, by: 'ART', requestedBy: 'ai-art', state: 'refused', message: 'stale //Proj/Dev-A/Secret/x.cpp'}}],
		edges: {
			'DEV-A': {
				name: 'Main->Dev-A', target: 'Dev-A', rootPath: '//Proj/Dev-A', serverID: 'srv', is_blocked: true,
				incognitoMode: true, excludeAuthors: ['x'], excludeDescriptions: ['y'], disallowSkip: false,
				scheduledShelves: [{cl: 12, shelfCl: 72, resolvedBy: 'ART', requestedBy: 'ai-art', state: 'refused', reason: 'trigger said no',
					descriptionLines: ['#okforgithub sony']}],
				blockage: {
					type: 'branch-stop', change: 10, owner: 'o', startedAt: new Date(0), source: 'source text',
					message: `Merge conflict:\n//Proj/Dev-A/Secret/a.cpp - merging`,
					additionalInfo: {
						client: 'robomerge_ws',
						describeResult: {description: DESCRIPTION, changeType: 'public', path: '//Proj/Dev-A/...',
							entries: Array.from({length: 150}, (_, i) => ({depotFile: `//Proj/Dev-A/Secret/f${i}.cpp`, action: 'integrate', rev: 1, type: 'text'}))},
						resolveResult: {conflictsText: CONFLICTS_TEXT.repeat(1000), hasUnknownConflicts: false, parsingError: '',
							remainingConflicts: [{clientFile: 'd:\\ws\\robomerge_ws\\a.cpp', targetDepotFile: '//Proj/Dev-A/Secret/a.cpp', fromFile: '//Proj/Main/Secret/a.cpp', resolveType: 'content'}]}
					}
				}
			},
			'DEV-B': {
				name: 'Main->Dev-B', target: 'Dev-B', rootPath: '//Proj/Dev-B', serverID: 'srv', is_blocked: true,
				blockage: {
					type: 'branch-stop', change: 11, owner: 'o', startedAt: new Date(0),
					message: `Exclusive check-out:\n//Proj/Dev-B/Art/a.uasset - can't integrate exclusive file already opened`,
					additionalInfo: {
						exclusiveLockUsers: [{user: 'ai-art', userEmail: {}}, {user: 'someone', userEmail: {}}],
						exclusiveFiles: [
							{depotPath: '//Proj/Dev-B/Art/a.uasset', name: 'a.uasset', user: 'ai-art', client: 'art_ws'},
							{depotPath: '//Proj/Dev-B/Art/b.uasset', name: 'b.uasset', user: 'someone', client: 'someone_ws'}
						]
					}
				}
			}
		}
	}
}

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('StatusViews')

	let fails = 0
	let assertions = 0
	let testName = ''
	const assert = (cond: boolean, msg: string) => {
		if (!cond) {
			logger.error(`"${testName}" failed: ${colors.error(msg)}`)
			++fails
		}
		++assertions
	}

	const asked: string[] = []
	const viewer = (who: string, canRead: boolean, isAdmin = false): StatusViewer => ({who, isAdmin,
		canSee: async (serverID, path) => { asked.push(`${serverID} ${path}`); return canRead }})

	testName = 'the default view'
	const src = liveStatus()
	const before = JSON.stringify(src)
	const ux: any = await projectBranchStatus(src, 'ux', viewer('someone.else', true))
	const uxText = JSON.stringify(ux)
	assert(JSON.stringify(src) === before, 'the live status is left as it was')
	assert(asked.length === 0, 'no Perforce check for the default view')
	for (const hidden of [DESCRIPTION, CONFLICTS_TEXT, 'robomerge_ws', 'art_ws', 'someone_ws', 'Secret', 'C123', 'branchspec', 'approval', 'source text',
		'trigger said no', 'okforgithub']) {
		assert(!uxText.includes(hidden), `the default view does not carry '${hidden}'`)
	}
	assert(!('branch_spec_cl' in ux) && !('available' in ux), 'node internals are left out')
	assert(ux.tick_count === 9, 'the tick count stays: it tells a stuck bot from an idle one')
	assert(ux.def.name === 'Main' && ux.def.config.graphNodeColor === '#fff' && Object.keys(ux.def.config).length === 1, 'def keeps what the graph reads')
	assert(JSON.stringify(ux.def.edgeProperties) === JSON.stringify([['DEV-A', {lastGoodCLPath: '//Proj/Gate/cl.txt'}], ['DEV-B', {}]]),
		'def keeps an edgeProperties entry for every flow (the graph looks each one up), with only its gate path')
	const plain: any = await projectBranchStatus({bot: 'BOT', def: {name: 'Plain'}} as any, 'ux', viewer('x', false))
	assert(JSON.stringify(plain.def.config) === '{}', 'def always has a config, which the graph reads graphNodeColor from')
	assert(ux.def.visibility.join() === 'fte', 'def keeps visibility, which the web process filters on')
	assert(ux.def.stream === '//Proj/Main', 'def keeps the stream, which the all-bots graph shares nodes by')
	const edgeA = ux.edges['DEV-A']
	assert(!('incognitoMode' in edgeA) && !('excludeAuthors' in edgeA) && edgeA.disallowSkip === false, 'edge config copies are left out')
	assert(edgeA.blockage.message === 'Merge conflict', 'the message is the failure kind')
	assert(JSON.stringify(edgeA.blockage.additionalInfo) === JSON.stringify({fileCount: 150, conflictCount: 1}), `counts only (got ${JSON.stringify(edgeA.blockage.additionalInfo)})`)
	assert(JSON.stringify(ux.edges['DEV-B'].blockage.additionalInfo) === JSON.stringify({exclusiveFileCount: 2, lockHolders: ['ai-art', 'someone'], roboMergeHoldsLocks: false}),
		`locked files are counted, with who holds them (got ${JSON.stringify(ux.edges['DEV-B'].blockage.additionalInfo)})`)
	assert(ux.conflicts[0].shelfSubmit.state === 'refused' && !('message' in ux.conflicts[0].shelfSubmit), 'a refusal reason is not shown to others')
	assert(ux.queue[0].cl === 5, 'the queue stays')
	assert(JSON.stringify(edgeA.scheduledShelves) === JSON.stringify([{cl: 12, shelfCl: 72, resolvedBy: 'ART', requestedBy: 'ai-art', state: 'refused'}]),
		`a scheduled shelf is shown without its reason or the lines it adds (got ${JSON.stringify(edgeA.scheduledShelves)})`)

	testName = 'the default view for the one who asked for a shelf'
	const art: any = await projectBranchStatus(liveStatus(), 'ux', viewer('AI-ART', false))
	assert(art.conflicts[0].shelfSubmit.message.startsWith('stale'), 'the one who asked sees why the shelf was refused')
	const artScheduled = art.edges['DEV-A'].scheduledShelves[0]
	assert(artScheduled.reason === 'trigger said no' && JSON.stringify(artScheduled.descriptionLines) === '["#okforgithub sony"]',
		'the one who scheduled a shelf sees why it was refused and the lines it adds')

	testName = 'detail for a viewer who cannot read the change'
	asked.length = 0
	const denied: any = await projectBranchStatus(liveStatus(), 'detail', viewer('someone.else', false))
	assert(asked.join('|') === 'srv //Proj/Dev-A/Secret/...|srv //Proj/Dev-B/Art/...', `asked about the folder holding each change's files (asked ${asked.join('|')})`)
	assert(JSON.stringify(denied) === uxText, 'they get the default view')

	testName = 'detail for a viewer who can read the change'
	const shown: any = await projectBranchStatus(liveStatus(), 'detail', viewer('someone.else', true))
	const shownText = JSON.stringify(shown)
	const info = shown.edges['DEV-A'].blockage.additionalInfo
	assert(info.describeResult.description === DESCRIPTION, 'the description')
	assert(info.describeResult.entries.length === 100 && info.describeResult.entriesOmitted === 50, 'the file list, capped')
	assert(info.resolveResult.remainingConflicts[0].targetDepotFile === '//Proj/Dev-A/Secret/a.cpp', 'the conflicted files')
	assert(shown.edges['DEV-A'].blockage.message === 'Merge conflict', `no p4 output in the message (got ${shown.edges['DEV-A'].blockage.message})`)
	for (const hidden of [CONFLICTS_TEXT, 'robomerge_ws', 'art_ws', 'someone_ws', 'merging']) {
		assert(!shownText.includes(hidden), `still no '${hidden}'`)
	}
	const locked = shown.edges['DEV-B'].blockage.additionalInfo
	assert(locked.exclusiveFiles.map((f: any) => `${f.depotPath} ${f.user}`).join() === '//Proj/Dev-B/Art/a.uasset ai-art,//Proj/Dev-B/Art/b.uasset someone', 'every locked file and its holder')
	assert(locked.exclusiveFiles.every((f: any) => !('client' in f)), 'no workspaces, not even the viewer\'s own')
	const artDetail: any = await projectBranchStatus(liveStatus(), 'detail', viewer('ai-art', true))
	assert(!JSON.stringify(artDetail).includes('art_ws'), 'the holder of a lock does not get its workspace either')

	testName = 'detail for an admin'
	asked.length = 0
	const admin: any = await projectBranchStatus(liveStatus(), 'detail', viewer('admin.user', false, true))
	const adminInfo = admin.edges['DEV-A'].blockage.additionalInfo
	assert(asked.length === 0, 'no Perforce check for an admin')
	assert(adminInfo.client === 'robomerge_ws' && adminInfo.resolveResult.conflictsText.length === 10000 && adminInfo.resolveResult.conflictsTextTruncated === true,
		'everything, with the lists and text capped')
	assert(admin.conflicts[0].shelfSubmit.message.startsWith('stale'), 'every refusal reason')
	assert(JSON.stringify(admin.edges['DEV-A'].scheduledShelves[0].descriptionLines) === '["#okforgithub sony"]', 'and the lines a scheduled shelf adds')
	assert(admin.edges['DEV-A'].blockage.message.includes('a.cpp - merging'), 'the whole message')
	const adminUx: any = await projectBranchStatus(liveStatus(), 'ux', viewer('admin.user', false, true))
	assert(adminUx.edges['DEV-A'].blockage.message === 'Merge conflict' && !('describeResult' in adminUx.edges['DEV-A'].blockage.additionalInfo),
		'an admin gets the default view unless asking for detail')

	testName = 'the message RoboMerge notes'
	const noted = 'Merge conflict:\nPartial merge: the filter will block.\n\nRoboMerge will not retry.\n\n{"clientFile":"d:\\\\ws\\\\a.cpp"}'
	assert(shownMessage(noted, true) === 'Merge conflict:\nPartial merge: the filter will block.\n\nRoboMerge will not retry.', `the kind and RoboMerge's notes (got ${shownMessage(noted, true)})`)
	assert(shownMessage(noted, false) === 'Merge conflict', 'the kind alone')
	assert(shownMessage('Syntax error:\n', true) === 'Syntax error', 'a message with nothing after the kind')

	testName = 'locks RoboMerge holds itself'
	const lockedBy = (client: string) => ({...liveStatus(), edges: {'DEV-B': {...liveStatus().edges['DEV-B'], blockage: {type: 'branch-stop', change: 11,
		message: 'Exclusive check-out:\nx', additionalInfo: {exclusiveFiles: [{depotPath: '//Proj/Dev-B/a', user: 'robomerge', client}, {depotPath: '//Proj/Dev-B/b', user: 'robomerge', client: ''}]}}}}})
	const holds = async (client: string) => ((await projectBranchStatus(lockedBy(client), 'ux', viewer('x', false))) as any).edges['DEV-B'].blockage.additionalInfo.roboMergeHoldsLocks
	rememberOwnWorkspace('ROBOMERGE_BOT_Dev-B_FROM_Main_EDGE1')
	assert(await holds('robomerge_bot_dev-b_from_main_edge1') === true, 'a workspace RoboMerge merged in, even with a holder not looked up')
	assert(await holds('robomerge-art-BOT-Dev-B') === undefined, 'unknown when a holder was not looked up and none of the rest is RoboMerge')
	const allKnown = (client: string) => { const s: any = lockedBy(client); s.edges['DEV-B'].blockage.additionalInfo.exclusiveFiles.pop(); return s }
	const knownHolds = async (client: string) => ((await projectBranchStatus(allKnown(client), 'ux', viewer('x', false))) as any).edges['DEV-B'].blockage.additionalInfo.roboMergeHoldsLocks
	assert(await knownHolds('robomerge-art-BOT-Dev-B') === false, 'an agent\'s workspace')
	assert(await knownHolds('ROBOMERGE_BOT_Dev-B_FROM_Main') === false, 'a RoboMerge-looking name RoboMerge has not used since it started')

	testName = 'a commit failure\'s trigger error'
	const failed: any = liveStatus()
	failed.edges['DEV-A'].blockage = {type: 'branch-stop', change: 10, message: 'Commit failure:\nP4 Error: submit -c 5\nSTDERR:\nTrigger says no', commitError: 'Trigger says no\n\nfix x'}
	const failedUx: any = await projectBranchStatus(failed, 'ux', viewer('x', false))
	assert(failedUx.edges['DEV-A'].blockage.commitError === 'Trigger says no\n\nfix x' && failedUx.edges['DEV-A'].blockage.message === 'Commit failure',
		'the trigger error in the default view, without the rest of p4\'s output')
	assert(commitErrorOf({kind: 'Commit failure', commitError: '  Trigger says no\n'}) === 'Trigger says no', 'the submit\'s stderr')
	assert(commitErrorOf({kind: 'Commit failure', commitError: 'e'.repeat(9000)})!.length === 4096, 'capped')
	assert(commitErrorOf({kind: 'Commit failure'}) === null, 'nothing when the failure was not a submit\'s (a backout restore, say)')
	assert(commitErrorOf({kind: 'Merge conflict', commitError: 'x'}) === null, 'commit failures only')

	testName = 'the folder asked about'
	assert(changeFolder(['//D/A/x/1', '//D/A/x/y/2'], '//D/A') === '//D/A/x', 'the deepest common folder')
	assert(changeFolder(['//D/A/1', '//E/B/2'], '//D/A/...') === '//D/A', 'the root when the files share no depot folder')
	assert(changeFolder([], '//D/A') === '//D/A', 'the root when there are no files')
	assert(changeFolder([], undefined) === null, 'nothing to ask about')

	if (fails === 0) {
		logger.info(`Status view tests passed (${assertions} assertions)`)
	}
	else {
		logger.error(`Status view tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
