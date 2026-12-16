// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Track Change's forward projection: the merge description edges write (and the projection reads back), the reason
// each pending merge waits, and chaining predicted merges node to node.

import { ContextualLogger } from '../common/logger'
import { PerforceContext } from '../common/perforce'
import { VersionReader } from '../common/version'
import { Branch, ChangeInfo, MergeAction } from './branch-interfaces'
import { parseIncognitoStripLines } from './bot-process-args'
import { BranchDefs } from './branchdefs'
import { BranchGraph } from './branchgraph'
import { addBranchGraph, BotName, Graph, makeTargetName } from './graph'
import { buildMergeDescription, implicitCommandsDescription, MergeDescriptionEdge, mergeDescriptionEdge } from './merge-description'
import { BotRunState, forgetBranchViews, fullLiveStatus, LiveStatus, mapFiles, PendingHop, projectPending, ProjectionArgs, viewerLiveStatus, waitingReason } from './projection'
import { RoboArgs } from './roboargs'
import { BranchStatus } from './status-types'
import { ChangelistFilter, changelistFilters } from './targets'
import { traceRoute, TraceRouteArgs } from './trace-route'
import { addNotSubmittedChange, addPendingMerges, notSubmittedFiles, trackChange, trackChangeRequest, TrackChangeResults } from './trackchange'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

function changeInfo(fields: Partial<ChangeInfo>): ChangeInfo {
	return {
		branch: {} as Branch,
		cl: 100,
		source_cl: 100,
		author: 'alice',
		source: 'CL 100 in //Proj/Main/...',
		description: 'Fix a bug\n#jira UE-123 FOO-9',
		propagatingNullMerge: false,
		forceCreateAShelf: false,
		sendNoShelfNotification: false,
		forceStompChanges: false,
		overriddenCommand: '',
		macros: [],
		...fields
	}
}

function action(fields: Partial<MergeAction>): MergeAction {
	return {branch: {} as Branch, mergeMode: 'normal', furtherMerges: [], flags: new Set<string>(), ...fields}
}

const EDGE: MergeDescriptionEdge = {graphBotName: 'PROJ', botAliases: ['projalias'], srcName: 'Main', dstName: 'Dev',
	incognitoMode: false, incognitoStripLines: [], isTerminal: false}

const PROJ_BOT = {
	aliases: ['projalias'],
	isDefaultBot: true,
	branches: [
		{name: 'Main', rootPath: '//Proj/Main/...', flowsTo: ['Dev'], forceFlowTo: ['Dev']},
		{name: 'Dev', rootPath: '//Proj/Dev/...', flowsTo: ['Main', 'Feature', '__MainCopy__', '__FeatureCopy__']},
		// flows to Side by an alias
		{name: 'Feature', rootPath: '//Proj/Feature/...', flowsTo: ['Dev', 'SideAlias']},
		{name: 'Side', rootPath: '//Proj/Side/...', aliases: ['SideAlias']},
		// nodes of their own in streams other nodes are in
		{name: '__MainCopy__', rootPath: '//Proj/Main/...', uniqueBranch: true},
		{name: '__FeatureCopy__', rootPath: '//Proj/Feature/...', uniqueBranch: true}
	],
	edges: [
		// an implicit command that adds a target, and one that leads back round
		{from: 'Main', to: 'Dev', implicitCommands: ['#robomerge[PROJ] Feature']},
		{from: 'Dev', to: 'Feature', implicitCommands: ['#robomerge[PROJ] Dev, Side']}
	]
}

// Two bots on the same streams: DEF the default bot, OTHER reaching Far from Rel
const DEF_BOT = {
	isDefaultBot: true,
	branches: [
		{name: 'Main', rootPath: '//Two/Main/...', flowsTo: ['Rel']},
		{name: 'Rel', rootPath: '//Two/Rel/...'}
	]
}
const OTHER_BOT = {
	branches: [
		{name: 'Main', rootPath: '//Two/Main/...', flowsTo: ['Ext', 'Rel'], forceFlowTo: ['Ext', 'Rel']},
		{name: 'Rel', rootPath: '//Two/Rel/...', flowsTo: ['Far']},
		{name: 'Ext', rootPath: '//Two/Ext/...'},
		{name: 'Far', rootPath: '//Two/Far/...'}
	]
}

// Main reaches Far only through a node of its own on Main's path
const SIB_BOT = {
	isDefaultBot: true,
	macros: {'ToRel': ['#robomerge Rel']},
	branches: [
		{name: 'Main', rootPath: '//Sib/Main/...', flowsTo: ['Dev'], forceFlowTo: ['Dev']},
		{name: 'Dev', rootPath: '//Sib/Dev/...', flowsTo: ['Rel']},
		{name: 'Rel', rootPath: '//Sib/Rel/...'},
		{name: '__MainFar__', rootPath: '//Sib/Main/...', uniqueBranch: true, flowsTo: ['Far']},
		{name: 'Far', rootPath: '//Sib/Far/...'}
	],
	edges: [{from: 'Dev', to: 'Rel'}]
}
// for some viewers only: takes everything in Dev on to Vault, which another bot also watches
const HID_BOT = {
	visibility: ['secret'],
	branches: [
		{name: 'Dev', rootPath: '//Sib/Dev/...', flowsTo: ['Vault'], forceFlowTo: ['Vault']},
		{name: 'Vault', rootPath: '//Sib/Vault/...'}
	]
}
const VIS_BOT = {
	branches: [{name: 'Vault', rootPath: '//Sib/Vault/...'}]
}

async function buildGraph(logger: ContextualLogger, bots: [string, object][]) {
	const graph = new Graph
	for (const [botname, config] of bots) {
		const parsed = await BranchDefs.parseAndValidate(logger, JSON.stringify(config))
		if (!parsed.branchGraphDef) {
			throw new Error(`test branchmap for ${botname} did not validate: ${parsed.validationErrors.join('; ')}`)
		}
		const branchGraph = new BranchGraph(botname)
		branchGraph.config = parsed.config
		branchGraph._initFromBranchDefInternal(parsed.branchGraphDef)
		for (const branch of branchGraph.branches) {
			// the projection, like addBranchGraph, only checks that a nodebot exists
			(branch as any).bot = {}
		}
		addBranchGraph(graph, branchGraph)
	}
	return graph
}

function nodeStatus(name: string, fields: any, bot = 'PROJ'): BranchStatus {
	return {def: {name, visibility: 'all'} as any, bot, branch_spec_cl: -1, ...fields}
}

function live(branches: BranchStatus[], botStates?: Map<string, BotRunState>) {
	return new LiveStatus(branches, new Map([['PROJ', Date.now()], ['DEF', Date.now()], ['OTHER', Date.now()]]), botStates)
}

class SubmitPhaseFilter extends ChangelistFilter {
	static readonly submitPhase = true
}
class ThrowingFilter extends ChangelistFilter {
	static async shouldFilter(): Promise<never> {
		throw new Error('filter failed')
	}
}

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('Projection')

	let fails = 0
	let assertions = 0
	let testName = ''
	const assert = (b: boolean, msg: string, details: string[] = []) => {
		if (!b) {
			logger.error(`"${testName}" failed: ${colors.error(msg)}\n` + details.map(s => `\t${s}\n`).join(''))
			++fails
		}
		++assertions
	}
	const assertEq = <T>(actual: T, expected: T, msg: string) => {
		const a = JSON.stringify(actual), e = JSON.stringify(expected)
		assert(a === e, msg, [`expected: ${e}`, `actual:   ${a}`])
	}
	const check = async (name: string, body: () => void | Promise<void>) => {
		testName = name
		try {
			await body()
		}
		catch (err) {
			assert(false, `threw: ${err instanceof Error ? err.stack : err}`)
		}
	}

	const version = VersionReader.getShortVersion()
	const tags = (owner: string) => '#ROBOMERGE-AUTHOR: alice\n' +
		(owner ? `#ROBOMERGE-OWNER: ${owner}\n` : '')

	// ---------------- merge description ----------------

	await check('a merge description carries the source text, tags, further merges and implicit commands', () => {
		const target = action({furtherMerges: [
			{branchName: 'Feature', mergeMode: 'normal'},
			{branchName: 'Rel', mergeMode: 'skip'},
			{branchName: 'Downstream Far', mergeMode: 'normal', otherBot: 'EXT'}
		]})
		const description = buildMergeDescription(changeInfo({}), target, EDGE,
			implicitCommandsDescription(['#robomerge[PROJ] Feature', '#okforgithub ignore']))
		assertEq(description,
			'Fix a bug\n#jira UE-123 FOO-9\n\n' +
			'#ROBOMERGE-AUTHOR: alice\n' +
			'#ROBOMERGE-SOURCE: CL 100 in //Proj/Main/...\n' +
			`#ROBOMERGE-BOT: PROJ (Main -> Dev) (v${version})\n` +
			'#ROBOMERGE[PROJ]: Feature -Rel\n' +
			'#ROBOMERGE[EXT]: Downstream Far\n' +
			'#robomerge[PROJ] Feature\n#okforgithub ignore\n', 'description')
	})

	await check('a null merge on a terminal edge, with an owner, a command override and a macro', () => {
		const info = changeInfo({owner: '@group', overriddenCommand: 'a#b', macros: ['M1'], authorTag: 'bob'})
		const target = action({mergeMode: 'null', flags: new Set(['disregardassetblock', 'disregardexcludedauthors'])})
		assertEq(buildMergeDescription(info, target, {...EDGE, isTerminal: true}, ''),
			'[NULL MERGE]\nFix a bug\n#jira UE-123 FOO-9\n\n' +
			'#ROBOMERGE-OWNER: @ group\n' +
			'#ROBOMERGE-AUTHOR: bob\n' +
			'#robomerge #ignore\n' +
			'#ROBOMERGE-COMMAND: a_b\n' +
			'#ROBOMERGE-COMMAND: M1\n' +
			'#ROBOMERGE-SOURCE: CL 100 in //Proj/Main/...\n' +
			`#ROBOMERGE-BOT: PROJ (Main -> Dev) (v${version})\n` +
			'#ROBOMERGE[ALL]: #DISREGARDEXCLUDEDAUTHORS\n' +
			'#ROBOMERGE[ALL]: #DISREGARDASSETBLOCK\n', 'description')
	})

	await check('incognito keeps only UE Jiras, hides commands, paths and the bot name', () => {
		const info = changeInfo({description: 'Secret\n#jira UE-123 FOO-9\n#jira FOO-1', source: 'CL 90 in //Proj/Rel/... via CL 100',
			source_cl: 90, author: 'robomerge', overriddenCommand: 'x', macros: ['M1'], forceStompChanges: true})
		const target = action({furtherMerges: [{branchName: 'Feature', mergeMode: 'manual'}]})
		assertEq(buildMergeDescription(info, target, {...EDGE, incognitoMode: true}, ''),
			'Secret\n#jira UE-123\n\n\n' +
			'#ROBOMERGE-SOURCE: CL 90 via CL 100\n' +
			`#ROBOMERGE-BOT: (v${version})\n` +
			'#ROBOMERGE-CONFLICT stomped\n' +
			'#ROBOMERGE[projalias]: ~Feature\n', 'description')
	})

	const tail = `#ROBOMERGE-SOURCE: CL 100 in //Proj/Main/...\n#ROBOMERGE-BOT: PROJ (Main -> Dev) (v${version})\n`

	await check('a scheduled resolver shelf brings its text and added lines, with @ made [at]', () => {
		const info = changeInfo({resolverShelf: {cl: 5, resolvedBy: '<@U123|bob>', description: 'Fixed text',
			scheduled: {conflict: true, fixed: true, descriptionLines: ['#okforgithub a@b']}}})
		assertEq(buildMergeDescription(info, action({}), EDGE, ''),
			'Fixed text\n#okforgithub a[at]b\n\n' + tags('') + tail +
			'#ROBOMERGE-CONFLICT resolved by bob\n#ROBOMERGE-FIXED by bob\n', 'description')
	})

	await check('a resolver shelf with no text of its own, and a shelf request', () => {
		assertEq(buildMergeDescription(changeInfo({resolverShelf: {cl: 5, resolvedBy: '<@U123>'}}), action({}), EDGE, ''),
			'Fix a bug\n#jira UE-123 FOO-9\n\n' + tags('') + tail + '#ROBOMERGE-CONFLICT resolved by U123\n', 'resolved by')
		assertEq(buildMergeDescription(changeInfo({forceCreateAShelf: true}), action({}), EDGE, ''),
			'Fix a bug\n#jira UE-123 FOO-9\n\n' + tags('') + tail + '#ROBOMERGE-CONFLICT from-shelf\n', 'from-shelf')
	})

	await check('a Slack mention owner is written by its label, or not at all', () => {
		const ownerLine = (owner: string) => buildMergeDescription(changeInfo({owner}), action({}), EDGE, '')
			.split('\n').filter(line => line.startsWith('#ROBOMERGE-OWNER'))
		assertEq(ownerLine('<@U1|jane>'), ['#ROBOMERGE-OWNER: @ jane'], 'labelled user')
		assertEq(ownerLine('<!subteam^S1|team>'), ['#ROBOMERGE-OWNER: @ team'], 'labelled group')
		assertEq(ownerLine('<@U1>'), [], 'unlabelled')
	})

	await check('another bot\'s further merges keep their null and manual prefixes', () => {
		const target = action({furtherMerges: [{branchName: 'X', mergeMode: 'null', otherBot: 'EXT'}, {branchName: 'Y', mergeMode: 'manual', otherBot: 'EXT'}]})
		assertEq(buildMergeDescription(changeInfo({}), target, EDGE, '').split('\n').filter(line => line.startsWith('#ROBOMERGE[')),
			['#ROBOMERGE[EXT]: !X', '#ROBOMERGE[EXT]: ~Y'], 'lines')
	})

	await check('the edge gives the stream names over branch names, and the source bot\'s aliases', () => {
		const source = {name: 'Main', config: {streamName: 'Main-Stream'}, parent: {botname: 'PROJ', config: {aliases: ['pa']}}} as any
		const target = {name: 'Dev', config: {}} as any
		assertEq(mergeDescriptionEdge(source, target, {incognitoMode: true, terminal: true} as any),
			{graphBotName: 'PROJ', botAliases: ['pa'], srcName: 'Main-Stream', dstName: 'Dev', incognitoMode: true, incognitoStripLines: [], isTerminal: true}, 'edge')
	})

	await check('incognito drops description lines matching the strip patterns, case-insensitively', () => {
		const info = changeInfo({description: 'Fix\n#InternalTag\nkeep #other\n  #secret-x note\n#jira UE-1'})
		const edge = {...EDGE, incognitoMode: true, incognitoStripLines: ['^#internaltag$', '#SECRET-\\w+']}
		assertEq(buildMergeDescription(info, action({}), edge, '').split('\n\n')[0],
			'Fix\nkeep #other\n#jira UE-1', 'stripped')
	})

	await check('strip patterns do nothing on an edge that is not incognito', () => {
		const info = changeInfo({description: 'Fix\n#internaltag'})
		assertEq(buildMergeDescription(info, action({}), {...EDGE, incognitoStripLines: ['#internaltag']}, '').split('\n\n')[0],
			'Fix\n#internaltag', 'kept')
	})

	await check('the edge strips with the service-wide patterns, the source node\'s and its own', () => {
		const source = {name: 'Main', config: {incognitoStripLines: ['a']}, parent: {botname: 'PROJ', config: {aliases: []}}} as any
		const target = {name: 'Dev', config: {}} as any
		const savedArgs = (RoboArgs as any)._args
		try {
			(RoboArgs as any)._args = {...(savedArgs || {}), incognitoStripLines: ['env']}
			assertEq(mergeDescriptionEdge(source, target, {incognitoMode: true, incognitoStripLines: ['b']} as any).incognitoStripLines,
				['env', 'a', 'b'], 'patterns')
		}
		finally {
			(RoboArgs as any)._args = savedArgs
		}
	})

	await check('the service-wide strip list is a JSON list of valid regexes', () => {
		assertEq(parseIncognitoStripLines('["#a", "^#b\\\\s"]'), ['#a', '^#b\\s'], 'parsed')
		assertEq(parseIncognitoStripLines(' '), [], 'empty')
		for (const bad of ['#a', '"#a"', '[1]', '["("]']) {
			let message = ''
			try {
				parseIncognitoStripLines(bad)
			}
			catch (err) {
				message = (err as Error).message
			}
			assert(message.includes('ROBO_INCOGNITO_STRIP_LINES'), `rejects ${bad} naming the setting`, [message])
		}
	})

	await check('a branchmap with a bad strip pattern does not validate', async () => {
		const bad = async (config: object) => (await BranchDefs.parseAndValidate(logger, JSON.stringify(config))).validationErrors
			.filter(err => err.includes('incognitoStripLines'))
		const nodes = (extra: object) => [{name: 'Main', rootPath: '//Proj/Main/...', flowsTo: ['Dev'], ...extra}, {name: 'Dev', rootPath: '//Proj/Dev/...'}]
		assertEq((await bad({branches: nodes({incognitoStripLines: ['#ok', '(']})})).length, 1, 'node bad regex')
		assertEq((await bad({branches: nodes({incognitoStripLines: [7]})})).length, 1, 'node not strings')
		assertEq((await bad({branches: nodes({}), edges: [{from: 'Main', to: 'Dev', incognitoStripLines: ['[']}]})).length, 1, 'edge bad regex')
		assertEq((await bad({branches: nodes({incognitoStripLines: ['#ok']}), edges: [{from: 'Main', to: 'Dev', incognitoStripLines: ['x+']}]})).length, 0, 'valid')
	})

	// ---------------- waiting reasons ----------------

	const reason = (node: BranchStatus | undefined, botState?: BotRunState) => waitingReason(100, 'PROJ', 'Main', 'Dev', node, 'DEV', botState)
	const since = '2026-01-02T03:04:05.000Z'

	await check('no status for the bot, or for the edge', () => {
		assertEq(reason(undefined).state, 'no-state', 'no node')
		assertEq(reason(undefined).reason, 'no live state for PROJ', 'names the bot')
		assertEq(reason(nodeStatus('Main', {last_cl: 100, edges: {}})).state, 'no-state', 'no edge')
	})

	await check('a stopped or crashed bot holds up a waiting merge, not one blocked on the change or passed it', () => {
		const stopped = {running: false, crashed: false}
		const queued = nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99}}})
		assertEq(reason(queued, stopped), {state: 'bot-stopped', reason: 'PROJ is stopped'}, 'stopped')
		assertEq(reason(queued, {running: false, crashed: true}), {state: 'bot-stopped', reason: 'PROJ has crashed'}, 'crashed')
		assertEq(reason(queued, {running: true, crashed: false}).state, 'queued', 'running')
		assertEq(reason(nodeStatus('Main', {last_cl: 90, edges: {}}), stopped).state, 'bot-stopped', 'node behind')
		const nodeBlocked = nodeStatus('Main', {last_cl: 90, blockage: {change: 100, owner: 'd', message: 'Syntax error'}, edges: {}})
		assertEq(reason(nodeBlocked, stopped).state, 'blocked', 'node blocked on the change')
		const paused = nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99, manual_pause: {owner: 'erin'}}}})
		assertEq(reason(paused, stopped).state, 'bot-stopped', 'paused edge')
		const behind = nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 90, blockage: {change: 95, owner: 'd', message: 'Merge conflict'}}}})
		assertEq(reason(behind, stopped).state, 'bot-stopped', 'behind a blockage')
		const blocked = nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99, blockage: {change: 100, owner: 'a', message: 'Merge conflict'}}}})
		assertEq(reason(blocked, stopped).state, 'blocked', 'blocked on the change')
		assertEq(reason(nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 100}}}), stopped).state, 'passed', 'passed')
	})

	await check('the source node has not reached the change', () => {
		assertEq(reason(nodeStatus('Main', {last_cl: 99, edges: {}})), {state: 'waiting-node', reason: 'waiting for Main'}, 'waiting')
		const blocked = reason(nodeStatus('Main', {last_cl: 99, blockage: {change: 100, owner: 'bob', message: 'Syntax error', startedAt: since}}))
		assertEq([blocked.state, blocked.reason, blocked.since], ['blocked', 'Main is blocked: Syntax error (bob)', since], 'node blocked on it')
		const behind = reason(nodeStatus('Main', {last_cl: 90, blockage: {change: 95, owner: 'bob', message: 'Syntax error'}}))
		assertEq([behind.state, behind.reason], ['behind-blockage', 'Main is blocked: behind blockage on CL 95 (bob)'], 'node blocked before it')
		const later = reason(nodeStatus('Main', {last_cl: 99, blockage: {change: 105, owner: 'bob', message: 'Syntax error'}}))
		assertEq(later.state, 'waiting-node', 'a node blockage on a later CL is not why')
		const paused = reason(nodeStatus('Main', {last_cl: 90, manual_pause: {owner: 'carol', message: 'maintenance', startedAt: since}}))
		assertEq([paused.state, paused.reason], ['paused', 'Main is paused by carol: maintenance'], 'node paused')
		const both = reason(nodeStatus('Main', {last_cl: 90, blockage: {change: 100, owner: 'bob', message: 'Syntax error'},
			manual_pause: {owner: 'carol', message: 'maintenance'}}))
		assertEq(both.state, 'blocked', 'a blockage comes before a pause')
	})

	const edge = (fields: any) => reason(nodeStatus('Main', {last_cl: 120, edges: {DEV: {last_cl: 99, ...fields}}}))

	await check('the edge is blocked on the change, or on one before it', () => {
		const onIt = edge({blockage: {change: 100, owner: 'alice', message: 'Merge conflict', startedAt: since}})
		assertEq([onIt.state, onIt.reason, onIt.since, onIt.blockage.owner], ['blocked', 'Merge conflict (alice)', since, 'alice'], 'on it')
		const before = edge({blockage: {change: 95, owner: 'dave', message: 'Exclusive check-out'}})
		assertEq([before.state, before.reason], ['behind-blockage', 'behind blockage on CL 95 (dave)'], 'before it')
		const mention = edge({blockage: {change: 100, owner: '<@U1|Robomerge ART>', message: 'Merge conflict'}})
		assertEq(mention.reason, 'Merge conflict (Robomerge ART)', 'a Slack mention by its label')
		const bare = edge({blockage: {change: 100, owner: '<!subteam^S1>', message: 'Merge conflict'}})
		assertEq(bare.reason, 'Merge conflict', 'a mention with no label')
	})

	await check('an edge past the change has passed it, whatever its pause or gate', () => {
		assertEq(edge({last_cl: 100}), {state: 'passed', reason: 'edge has moved past it (merged since the trace, or skipped)'}, 'passed')
		assertEq(edge({last_cl: 100, manual_pause: {owner: 'erin', message: 'x'}}).state, 'passed', 'paused after')
		assertEq(edge({last_cl: 100, gateClosedMessage: 'paused at gate'}).state, 'passed', 'gate closed after')
		assertEq(edge({last_cl: 110, blockage: {change: 110, owner: 'x', message: 'Merge conflict'}}).state, 'passed', 'blocked later')
	})

	await check('the edge is paused', () => {
		const paused = edge({manual_pause: {owner: 'erin', message: 'release lockdown', startedAt: since}})
		assertEq([paused.state, paused.reason, paused.since], ['paused', 'paused by erin: release lockdown', since], 'paused')
	})

	await check('the edge gate is closed', () => {
		const cis = edge({gateClosedMessage: 'waiting for CIS', lastGoodCL: 98})
		assertEq([cis.state, cis.reason, cis.gate], ['gate', 'waiting for CIS (last good CL 98)', {message: 'waiting for CIS', lastGoodCL: 98}], 'CIS')
		const window = edge({gateClosedMessage: 'waiting for integration window', nextWindowOpenTime: since})
		assertEq([window.state, window.reason], ['gate', `waiting for integration window (opens ${since})`], 'window')
		const both = edge({gateClosedMessage: 'waiting for integration window', lastGoodCL: 98, nextWindowOpenTime: since})
		assertEq([both.reason, both.gate], [`waiting for integration window (last good CL 98, opens ${since})`,
			{message: 'waiting for integration window', lastGoodCL: 98, nextWindowOpenTime: since}], 'both')
	})

	await check('the edge has yet to get to the change', () => {
		assertEq(edge({num_changes_remaining: 3}), {state: 'queued', reason: 'queued'}, 'a batch count is not how many are ahead')
	})

	// ---------------- chaining ----------------

	const savedArgs = (RoboArgs as any)._args
	;(RoboArgs as any)._args = {...(savedArgs || {}), ignoreUnknownTargets: false}
	try {
		const summary = (hops: PendingHop[]) => hops.map(hop => [hop.from.node, hop.targetNode, hop.state, hop.reason])

		const graph = await buildGraph(logger, [['PROJ', PROJ_BOT]])
		const projNode = (name: string) => graph.getNode(makeTargetName('PROJ' as BotName, name))!
		const blockedLive = live([
			nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99, blockage: {change: 100, owner: 'alice', message: 'Merge conflict'}}}})
		])
		const run = (fields: Partial<ProjectionArgs> & {description?: string, files?: string[], filesTruncated?: boolean} = {}) =>
			projectPending({graph, mode: 'full', live: blockedLive, fullLive: blockedLive, visible: () => true, listed: () => true, logger,
				reached: [{cl: 100, node: projNode('Main'), description: fields.description || 'Fix a bug', user: 'alice',
					files: fields.files || ['//Proj/Main/a.txt'], filesTruncated: !!fields.filesTruncated}], ...fields})

		await check('next: only the merges out of the nodes the change reached', async () => {
			const {pending, partial} = await run({mode: 'next'})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Dev', 'blocked', 'Merge conflict (alice)']], 'one hop')
			assertEq([pending[0].from.cl, pending[0].from.reached, pending[0].target, partial], [100, true, '//Proj/Dev', false], 'from the change, to the stream')
		})

		await check('full: an implicit command adds a target, a route back round stops, each later hop is after the one before', async () => {
			const {pending} = await run()
			assertEq(summary(pending), [
				['PROJ:Main', 'PROJ:Dev', 'blocked', 'Merge conflict (alice)'],
				['PROJ:Dev', 'PROJ:Feature', 'after', 'after Main -> Dev'],
				['PROJ:Feature', 'PROJ:Side', 'after', 'after Dev -> Feature']
			], 'hops')
			assertEq(pending[2].route, ['PROJ:Main', 'PROJ:Dev', 'PROJ:Feature', 'PROJ:Side'], 'route')
			assertEq(pending[1].from.cl, undefined, 'a predicted node has no CL')
		})

		await check('a merge the filters leave out is still followed', async () => {
			const {pending} = await run({listed: (_source, target) => target.name !== 'Dev'})
			assertEq(summary(pending).map(hop => hop[1]), ['PROJ:Feature', 'PROJ:Side'], 'Feature and Side')
		})

		await check('a merge the viewer may not see is left out, and so is what comes after it', async () => {
			const {pending} = await run({visible: branch => branch.name !== 'Feature'})
			assertEq(summary(pending).map(hop => hop[1]), ['PROJ:Dev'], 'only Dev')
		})

		await check('the deadline stops it part way', async () => {
			const result = await run({deadlineReached: () => true})
			assertEq([result.pending.length, result.partial], [0, true], 'partial')
		})

		await check('an edge flowing to an alias is found in the status by the branch name', async () => {
			const aliasLive = live([nodeStatus('Feature', {last_cl: 300, edges: {SIDE: {last_cl: 250}}})])
			const {pending} = await run({mode: 'next', live: aliasLive, fullLive: aliasLive,
				reached: [{cl: 300, node: projNode('Feature'), description: 'Fix\n#robomerge Side', user: 'alice', files: ['//Proj/Feature/a.txt'], filesTruncated: false}]})
			assertEq(summary(pending), [['PROJ:Feature', 'PROJ:Side', 'queued', 'queued']], 'queued')
		})

		const passedLive = live([nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 100}}})])

		await check('a manual merge the edge passed is shelved, and not followed', async () => {
			const {pending} = await run({live: passedLive, fullLive: passedLive, description: 'Fix\n#robomerge ~Dev'})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Dev', 'manual', 'shelved for a manual merge']], 'manual')
		})

		await check('a syntax error lists no merges from that node, until the node moves past it', async () => {
			const bad = 'Fix\n#robomerge NoSuchBranch'
			// the other node on Main's path reads it too, and has moved past it
			const copyPast = nodeStatus('__MainCopy__', {last_cl: 100, edges: {}})
			const behindLive = live([nodeStatus('Main', {last_cl: 99, edges: {}}), copyPast])
			const {pending} = await run({description: bad, live: behindLive, fullLive: behindLive})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Main', 'syntax-error', 'syntax error at Main']], 'syntax error')
			assertEq(pending[0].target, '//Proj/Main', 'at the source stream')
			const bothBehindLive = live([nodeStatus('Main', {last_cl: 99, edges: {}}), nodeStatus('__MainCopy__', {last_cl: 99, edges: {}})])
			assertEq(summary((await run({description: bad, live: bothBehindLive, fullLive: bothBehindLive})).pending), [
				['PROJ:Main', 'PROJ:Main', 'syntax-error', 'syntax error at Main'],
				['PROJ:__MainCopy__', 'PROJ:__MainCopy__', 'syntax-error', 'syntax error at __MainCopy__']
			], 'and at the other node on the path, which reads it too')
			const blockedOnItLive = live([nodeStatus('Main', {last_cl: 100, blockage: {change: 100, owner: 'a', message: 'Syntax error'}, edges: {}}), copyPast])
			assertEq((await run({description: bad, live: blockedOnItLive, fullLive: blockedOnItLive})).pending.length, 1, 'node blocked on it')
			const pastLive = live([nodeStatus('Main', {last_cl: 100, edges: {}}), copyPast])
			assertEq((await run({description: bad, live: pastLive, fullLive: pastLive})).pending, [], 'node moved past it')
		})

		await check('a stopped bot says so', async () => {
			const stoppedLive = live([nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99}}})], new Map([['PROJ', {running: false, crashed: false}]]))
			const {pending} = await run({mode: 'next', live: stoppedLive, fullLive: stoppedLive})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Dev', 'bot-stopped', 'PROJ is stopped']], 'stopped')
		})

		const mainToDev = graph.branchGraphAliases.get('PROJ')!.getBranch('Main')!.edgeProperties.get('DEV')! as any
		await check('a submit-time filter decides a queued merge at submit', async () => {
			changelistFilters.set('testsubmitphase', SubmitPhaseFilter)
			mainToDev.changelistFilter = {name: 'testsubmitphase', parameters: []}
			const queuedLive = live([nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99}}})])
			const {pending} = await run({mode: 'next', live: queuedLive, fullLive: queuedLive})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Dev', 'decided-at-submit', 'testsubmitphase filter decides at submit; queued']], 'decided at submit')
		})

		await check('a source the projection can\'t work out shows as no state', async () => {
			changelistFilters.set('testthrowing', ThrowingFilter)
			mainToDev.changelistFilter = {name: 'testthrowing', parameters: []}
			const {pending} = await run({mode: 'next'})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Main', 'no-state', 'could not work out the merges from Main']], 'no state')
		})
		delete mainToDev.changelistFilter

		// ---------------- the change's files ----------------

		const projBranch = (name: string) => graph.branchGraphAliases.get('PROJ')!.getBranch(name)!
		const views: {[name: string]: string[]} = {
			'Main-To-Dev': ['//Proj/Main/Src/... //Proj/Dev/Src/...'],
			'Dev-To-Feature': ['//Proj/Dev/Content/... //Proj/Feature/Content/...']
		}
		let viewFetches = 0
		const branchView = async (_serverId: string | undefined, name: string) => {
			++viewFetches
			return views[name]
		}
		const withBranchspecs = async (body: () => Promise<void>) => {
			forgetBranchViews(['PROJ'])
			projBranch('Main').branchspec.set('DEV', {name: 'Main-To-Dev', reverse: false})
			projBranch('Dev').branchspec.set('FEATURE', {name: 'Dev-To-Feature', reverse: false})
			try {
				await body()
			}
			finally {
				projBranch('Main').branchspec.delete('DEV')
				projBranch('Dev').branchspec.delete('FEATURE')
				forgetBranchViews(['PROJ'])
			}
		}

		await check('a branchspec that maps none of the files drops the merge and all after it', () => withBranchspecs(async () => {
			assertEq((await run({branchView, files: ['//Proj/Main/Content/a.uasset']})).pending, [], 'no merges')
		}))

		await check('only the files a branchspec maps go on, so a later edge can drop them', () => withBranchspecs(async () => {
			const {pending} = await run({branchView, files: ['//Proj/Main/Src/a.cpp', '//Proj/Main/Content/a.uasset']})
			assertEq(summary(pending).map(hop => hop[1]), ['PROJ:Dev'], 'Dev, but not Feature')
		}))

		await check('a list cut short keeps a merge none of its files map', () => withBranchspecs(async () => {
			const {pending} = await run({branchView, files: ['//Proj/Main/Content/a.uasset'], filesTruncated: true})
			assertEq(summary(pending).map(hop => hop[1]), ['PROJ:Dev', 'PROJ:Feature', 'PROJ:Side'], 'all kept')
		}))

		await check('views are kept, and read again once the bot\'s branchmap arrives again', () => withBranchspecs(async () => {
			viewFetches = 0
			await run({branchView, mode: 'next', files: ['//Proj/Main/Src/a.cpp']})
			await run({branchView, mode: 'next', files: ['//Proj/Main/Src/a.cpp']})
			assertEq(viewFetches, 1, 'kept')
			forgetBranchViews(['PROJ'])
			await run({branchView, mode: 'next', files: ['//Proj/Main/Src/a.cpp']})
			assertEq(viewFetches, 2, 'read again')
		}))

		await check('a branchspec that can\'t be read shows that merge as no state', () => withBranchspecs(async () => {
			const {pending} = await run({branchView: async () => { throw new Error('no such branch') }, files: ['//Proj/Main/Src/a.cpp']})
			assertEq(summary(pending), [['PROJ:Main', 'PROJ:Dev', 'no-state', 'could not read the branchspec for Main -> Dev']], 'no state, not followed')
		}))

		// a branch as mapFiles reads it
		const fakeBranch = (name: string, rootPath: string, depot: string, stream?: string, branchspecs: [string, string][] = []) => ({
			name, upperName: name.toUpperCase(), rootPath, depot, stream, config: {},
			parent: {botname: 'MAP'}, branchspec: new Map(branchspecs.map(([to, spec]) => [to, {name: spec, reverse: false}]))
		}) as any as Branch
		const mapView = (lines: string[]) => async () => lines

		await check('a branchspec matches paths whatever their case, as p4 does', async () => {
			forgetBranchViews(['MAP'])
			const source = fakeBranch('Main', '//Proj/Main/...', 'Proj', undefined, [['DEV', 'Map-Case']])
			const target = fakeBranch('Dev', '//Proj/Dev/...', 'Proj')
			const mapped = await mapFiles(source, target, ['//Proj/Main/Src/a.cpp'], mapView(['//proj/main/src/... //Proj/Dev/Src/...']))
			assertEq(mapped, {files: ['//Proj/Dev/Src/a.cpp'], unknown: false}, 'mapped')
			forgetBranchViews(['MAP'])
		})

		await check('root mapping ignores case too', async () => {
			const mapped = await mapFiles(fakeBranch('Main', '//Proj/Main/...', 'Proj'), fakeBranch('Dev', '//Proj/Dev/...', 'Proj'),
				['//proj/MAIN/a.txt'], mapView([]))
			assertEq(mapped.files, ['//Proj/Dev/a.txt'], 'mapped')
		})

		await check('only files under the target\'s root path go on', async () => {
			forgetBranchViews(['MAP'])
			const source = fakeBranch('Main', '//Proj/Main/...', 'Proj', undefined, [['DEV', 'Map-Outside']])
			const target = fakeBranch('Dev', '//Proj/Dev/...', 'Proj')
			const mapped = await mapFiles(source, target, ['//Proj/Main/Src/a.cpp', '//Proj/Main/Lib/b.cpp'],
				mapView(['//Proj/Main/Src/... //Proj/Elsewhere/Src/...', '//Proj/Main/Lib/... //Proj/Dev/Lib/...']))
			assertEq(mapped.files, ['//Proj/Dev/Lib/b.cpp'], 'only the one under //Proj/Dev')
			forgetBranchViews(['MAP'])
		})

		await check('subpath nodes map by root path across depots, by stream within one', async () => {
			const crossSource = fakeBranch('Main', '//D1/Main/A/...', 'D1', '//D1/Main')
			const crossTarget = fakeBranch('Rel', '//D2/Rel/B/...', 'D2', '//D2/Rel')
			assertEq((await mapFiles(crossSource, crossTarget, ['//D1/Main/A/x.txt'], mapView([]))).files, ['//D2/Rel/B/x.txt'], 'across depots')
			const source = fakeBranch('Main', '//D/Main/A/...', 'D', '//D/Main')
			assertEq((await mapFiles(source, fakeBranch('Rel', '//D/Rel/A/...', 'D', '//D/Rel'), ['//D/Main/A/x.txt'], mapView([]))).files,
				['//D/Rel/A/x.txt'], 'same subpath in one depot')
			assertEq((await mapFiles(source, fakeBranch('Rel', '//D/Rel/B/...', 'D', '//D/Rel'), ['//D/Main/A/x.txt'], mapView([]))).files,
				[], 'another subpath in one depot takes none of it')
			const nonStream = fakeBranch('Old', '//D/Old/A/...', 'D')
			assertEq((await mapFiles(nonStream, fakeBranch('Rel', '//D/Rel/B/...', 'D', '//D/Rel'), ['//D/Old/A/x.txt'], mapView([]))).files,
				['//D/Rel/B/x.txt'], 'from a branch that is not a stream')
		})

		await check('without a branchspec, files map by the nodes\' roots', async () => {
			assertEq((await run({files: ['//Elsewhere/a.txt']})).pending, [], 'a file outside the root goes nowhere')
			assertEq(summary((await run({mode: 'next', files: ['//Proj/Main/a.txt']})).pending).map(hop => hop[1]), ['PROJ:Dev'], 'one under it does')
		})

		const devLive = live([nodeStatus('Dev', {last_cl: 200, edges: {}})])
		const fromDev = (description: string, reachedMain: boolean) => projectPending({graph, mode: 'next', live: devLive, fullLive: devLive,
			visible: () => true, listed: () => true, logger, reached: [
				...(reachedMain ? [{cl: 100, node: projNode('Main'), description: 'Fix', user: 'alice', files: ['//Proj/Main/a.txt'], filesTruncated: false}] : []),
				{cl: 200, node: projNode('Dev'), description, user: 'alice', files: ['//Proj/Dev/a.txt'], filesTruncated: false}]})

		await check('a uniqueBranch node in a stream the change reached is not predicted', async () => {
			const {pending} = await fromDev('Fix\n#robomerge __MainCopy__', true)
			assertEq(pending.filter(hop => hop.from.node === 'PROJ:Dev').map(hop => hop.targetNode), [], 'none from Dev')
		})

		await check('one merge per stream', async () => {
			const {pending} = await fromDev('Fix\n#robomerge Feature, __FeatureCopy__', false)
			assertEq(pending.filter(hop => hop.from.node === 'PROJ:Dev').map(hop => hop.target), ['//Proj/Feature'], 'one to the Feature stream')
		})

		await check('merges from a CL the trace left out are left out, and a projection failure keeps the trace', async () => {
			const data: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			const args = {graph, mode: 'next' as const, visible: () => true, listed: () => true, logger, userTags: new Set<string>(),
				viewer: {who: 'bob', isAdmin: false}, reached: [{cl: 100, node: projNode('Main'), description: 'Fix', user: 'alice'}],
				describeFiles: async () => ['//Proj/Main/a.txt']}
			await addPendingMerges(data, {...args, liveStatus: async () => [{botname: 'PROJ', takenAt: Date.now(), running: true, crashed: false,
				branches: [nodeStatus('Main', {last_cl: 100, edges: {DEV: {last_cl: 99}}})]}]})
			assertEq(data.pending, [], 'left out')

			const traced: TrackChangeResults = {originalCL: {cl: 100}, changes: {'100': {streamDisplayName: '//Proj/Main'}}}
			await addPendingMerges(traced, {...args, liveStatus: async () => { throw new Error('no status') }})
			assertEq([traced.pending, Object.keys(traced.changes)], [undefined, ['100']], 'trace kept, pending left out')
			assert(!!traced.projectionMessage, 'says why')
		})

		await check('an unknown projection is refused', async () => {
			const result = await trackChangeRequest({graph: new Graph, branchGraphs: []}, logger, {cl: '5', projection: 'bogus'}, {})
			assertEq(result.statusCode, 400, 'status')
		})

		await check('the viewer sees only the branches they may, in the ux view', async () => {
			const status = await viewerLiveStatus([{botname: 'PROJ', takenAt: Date.now(), running: true, crashed: false, branches: [
				nodeStatus('Main', {last_cl: 1, edges: {DEV: {last_cl: 1, blockage: {change: 5, owner: 'a', message: 'Merge conflict:\nnote\n\np4 said x',
					additionalInfo: {describeResult: {description: 'secret', entries: [{depotFile: '//Proj/Main/a.txt'}]}}}}}}),
				{def: {name: 'Hidden', visibility: ['secret']} as any, bot: 'PROJ', branch_spec_cl: -1, last_cl: 1}
			]}], new Set(['fte']), {who: 'bob', isAdmin: false}, logger)
			assertEq(status.node('PROJ', 'Hidden'), undefined, 'hidden branch')
			const blockage = (status.node('PROJ', 'Main') as any).edges.DEV.blockage
			assertEq([blockage.message, blockage.additionalInfo], ['Merge conflict', {fileCount: 1}], 'redacted blockage')
		})

		// ---------------- two bots ----------------

		const twoBots = (order: [string, object][]) => buildGraph(logger, order)
		const twoLive = live([
			nodeStatus('Main', {last_cl: 90, edges: {REL: {last_cl: 90}}}, 'DEF'),
			nodeStatus('Main', {last_cl: 100, edges: {EXT: {last_cl: 99}, REL: {last_cl: 99}}}, 'OTHER')
		])
		const runTwo = async (order: [string, object][], fields: Partial<ProjectionArgs>) => {
			const twoGraph = await twoBots(order)
			return projectPending({graph: twoGraph, mode: 'full', live: twoLive, fullLive: twoLive, visible: () => true, listed: () => true, logger,
				reached: [{cl: 100, node: twoGraph.getNode(makeTargetName('DEF' as BotName, 'Main'))!,
					description: 'Fix\n#robomerge Rel\n#robomerge[OTHER] Far', user: 'alice', files: ['//Two/Main/a.txt'], filesTruncated: false}], ...fields})
		}

		await check('another bot\'s line is carried on, a non-default bot waits for the default bot', async () => {
			const {pending} = await runTwo([['DEF', DEF_BOT], ['OTHER', OTHER_BOT]], {})
			assertEq(summary(pending), [
				['DEF:Main', 'DEF:Rel', 'waiting-node', 'waiting for Main'],
				['OTHER:Main', 'OTHER:Ext', 'waiting-node', 'waiting for the default bot at Main'],
				['OTHER:Rel', 'OTHER:Far', 'after', 'after Main -> Rel']
			], 'hops')
		})

		await check('a bot the viewer can\'t see is skipped, and takes no merge from one they can', async () => {
			const {pending} = await runTwo([['OTHER', OTHER_BOT], ['DEF', DEF_BOT]], {mode: 'next', visible: branch => branch.parent.botname !== 'OTHER'})
			assertEq(summary(pending), [['DEF:Main', 'DEF:Rel', 'waiting-node', 'waiting for Main']], 'DEF only')
		})

		// ---------------- nodes on the same path, and trace_route ----------------

		const sibGraph = await buildGraph(logger, [['SIB', SIB_BOT], ['PROJ', PROJ_BOT], ['HID', HID_BOT], ['VIS', VIS_BOT]])
		const sibSnapshots = async () => [{botname: 'SIB', takenAt: Date.now(), running: true, crashed: false, branches: [
			nodeStatus('Main', {last_cl: 100, edges: {}}, 'SIB'), nodeStatus('Dev', {last_cl: 50, edges: {}}, 'SIB'),
			nodeStatus('__MainFar__', {last_cl: 100, edges: {}}, 'SIB')]},
			{botname: 'HID', takenAt: Date.now(), running: true, crashed: false, branches: [nodeStatus('Dev', {last_cl: 40, edges: {}}, 'HID')]}]
		const sibLive = fullLiveStatus(await sibSnapshots())

		await check('a uniqueBranch node in the stream a change is in works out its own merges', async () => {
			const {pending} = await projectPending({graph: sibGraph, mode: 'next', live: sibLive, fullLive: sibLive, visible: () => true,
				listed: () => true, logger, reached: [{cl: 100, node: sibGraph.getNode(makeTargetName('SIB' as BotName, 'Main'))!,
					description: 'Fix\n#robomerge Far', user: 'alice', files: ['//Sib/Main/a.txt'], filesTruncated: false}]})
			assertEq(pending.map(hop => [hop.from.node, hop.targetNode]), [['SIB:Main', 'SIB:Dev'], ['SIB:__MainFar__', 'SIB:Far']], 'Far from the other node')
		})

		const trace = (from: string, to: string, fields: {cl?: number, description?: string, files?: string[], userTags?: Set<string>,
				describe?: TraceRouteArgs['describe'], deadlineReached?: () => boolean, notSubmittedFiles?: TraceRouteArgs['notSubmittedFiles']} = {}) =>
			traceRoute({graph: sibGraph, cl: fields.cl || 100, from, to, logger, liveStatus: sibSnapshots, userTags: fields.userTags,
				deadlineReached: fields.deadlineReached, notSubmittedFiles: fields.notSubmittedFiles,
				describe: fields.describe || (async () => ({user: 'alice', status: 'submitted', path: '', date: null,
					description: fields.description || 'Fix', entries: (fields.files || ['//Sib/Main/a.txt']).map(depotFile => ({depotFile} as any))}))})

		await check('trace_route lists each branch merged out of on the route the bots take', async () => {
			const route = [{name: 'SIB:Main', stream: '//Sib/Main', lastCl: 100}, {name: 'SIB:Dev', stream: '//Sib/Dev', lastCl: 50}]
			assertEq(await trace('SIB:Main', 'SIB:Rel', {description: 'Fix\n#robomerge Rel'}), route, 'by bot:branch')
			assertEq(await trace('//Sib/Main/...', '//sib/rel', {description: 'Fix\n#robomerge Rel'}), route, 'by stream')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {description: 'Fix\n#robomerge ToRel'}), route, 'through a macro')
			assertEq(await trace('SIB:Main', 'SIB:Far', {description: 'Fix\n#robomerge Far'}),
				[{name: 'SIB:__MainFar__', stream: '//Sib/Main', lastCl: 100}], 'from the node on the same path that merges it')
			assertEq(await trace('SIB:__MainFar__', 'SIB:Rel', {description: 'Fix\n#robomerge Rel'}), route, 'named by a uniqueBranch node on the path')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {description: 'Fix\n#robomerge ~Dev Rel'}), route, 'on past a manual merge')
		})

		await check('trace_route says why there is no route', async () => {
			assertEq(await trace('SIB:Main', 'SIB:Rel'), 'CHANGE_WILL_NOT_REACH_TARGET', 'not asked for')
			// Main's status is at the CL already
			assertEq(await trace('SIB:Main', 'SIB:Rel', {description: 'Fix\n#robomerge Nowhere'}), 'INVALID_CHANGELIST_DESCRIPTION', 'syntax error')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {files: ['//Sib/Dev/a.txt']}), 'CHANGELIST_NOT_IN_SOURCE_BRANCH', 'CL elsewhere')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {files: []}), 'CHANGELIST_HAS_NO_FILES', 'no files')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {describe: async () => { throw [new Error('P4 Error'), '100 - no such changelist.\n'] }}),
				'CHANGELIST_NOT_FOUND', 'no CL')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {describe: async () => { throw new Error('connection refused') }}), 'PERFORCE_ERROR', 'p4 failed')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {description: 'Fix\n#robomerge Rel', deadlineReached: () => true}), 'TRACE_TIMED_OUT', 'deadline')
			assertEq(await trace('SIB:Dev', 'Main'), 'AMBIGUOUS_TARGET_BRANCH', 'Main in two streams, as a target')
			assertEq(await trace('Nope', 'SIB:Rel'), 'UNKNOWN_SOURCE_BRANCH', 'unknown source')
			assertEq(await trace('SIB:Main', 'NOPE:Rel'), 'UNKNOWN_TARGET_BRANCH', 'unknown bot')
			assertEq(await trace('Main', 'SIB:Rel'), 'AMBIGUOUS_SOURCE_BRANCH', 'Main in two streams')
			assertEq(await trace('SIB:Main', '//Sib/Main'), 'SOURCE_AND_TARGET_THE_SAME', 'same stream')
		})

		await check('trace_route neither names nor follows branches the viewer may not see', async () => {
			const fte = new Set(['fte'])
			const secret = new Set(['fte', 'secret'])
			assertEq(await trace('SIB:Main', 'HID:Vault', {userTags: fte}), 'UNKNOWN_TARGET_BRANCH', 'hidden target')
			assertEq(await trace('SIB:Main', '//Sib/Vault', {userTags: fte}), 'CHANGE_WILL_NOT_REACH_TARGET', 'through a hidden bot')
			assertEq(await trace('SIB:Main', '//Sib/Vault', {userTags: secret}),
				[{name: 'SIB:Main', stream: '//Sib/Main', lastCl: 100}, {name: 'HID:Dev', stream: '//Sib/Dev', lastCl: 40}], 'allowed')
		})

		await check('trace_route blames a failure only on a branch that leads to the target', async () => {
			const devToRel = sibGraph.branchGraphAliases.get('SIB')!.getBranch('Dev')!.edgeProperties.get('REL')! as any
			changelistFilters.set('testthrowing', ThrowingFilter)
			devToRel.changelistFilter = {name: 'testthrowing', parameters: []}
			try {
				assertEq(await trace('SIB:Main', 'SIB:Rel', {description: 'Fix\n#robomerge Rel'}), 'COULD_NOT_WORK_OUT_ROUTE', 'on the way')
				assertEq(await trace('SIB:Main', 'SIB:Far', {description: 'Fix\n#robomerge Rel'}), 'CHANGE_WILL_NOT_REACH_TARGET', 'elsewhere')
			}
			finally {
				delete devToRel.changelistFilter
			}

			const toFar = sibGraph.branchGraphAliases.get('SIB')!.getBranch('__MainFar__')!
			forgetBranchViews(['SIB'])
			toFar.branchspec.set('FAR', {name: 'Main-To-Far', reverse: false})
			try {
				const unreadable = {description: 'Fix\n#robomerge Far', branchView: async () => { throw new Error('no such branch') }}
				assertEq(await traceRoute({graph: sibGraph, cl: 100, from: 'SIB:Main', to: 'SIB:Far', logger, liveStatus: sibSnapshots,
					describe: async () => ({user: 'alice', status: 'submitted', path: '', date: null, description: unreadable.description,
						entries: [{depotFile: '//Sib/Main/a.txt'} as any]}), branchView: unreadable.branchView}),
					'COULD_NOT_WORK_OUT_ROUTE', 'a branchspec into the target that can\'t be read')
				assertEq(await traceRoute({graph: sibGraph, cl: 100, from: 'SIB:Main', to: 'SIB:Rel', logger, liveStatus: sibSnapshots,
					describe: async () => ({user: 'alice', status: 'submitted', path: '', date: null, description: unreadable.description,
						entries: [{depotFile: '//Sib/Main/a.txt'} as any]}), branchView: unreadable.branchView}),
					'CHANGE_WILL_NOT_REACH_TARGET', 'one into a branch that doesn\'t lead to the target')
			}
			finally {
				toFar.branchspec.delete('FAR')
				forgetBranchViews(['SIB'])
			}
		})

		// ---------------- a change not submitted yet ----------------

		await check('a change not submitted yet: its first merges wait on the submit, whatever the status says of its CL', async () => {
			// Main's status is at CL 100 already
			const project = (description: string) => projectPending({graph: sibGraph, mode: 'full', live: sibLive, fullLive: sibLive,
				visible: () => true, listed: () => true, logger, reached: [{cl: 100, node: sibGraph.getNode(makeTargetName('SIB' as BotName, 'Main'))!,
					description, user: 'alice', files: ['//Sib/Main/a.txt'], filesTruncated: false, notSubmitted: true}]})
			const {pending} = await project('Fix\n#robomerge Rel')
			assertEq(pending.map(hop => [hop.from.node, hop.targetNode, hop.state, hop.reason, hop.from.cl]), [
				['SIB:Main', 'SIB:Dev', 'after', 'after it is submitted', 100],
				['SIB:Dev', 'SIB:Rel', 'after', 'after Main -> Dev', undefined],
				['HID:Dev', 'HID:Vault', 'after', 'after Main -> Dev', undefined]
			], 'route')
			assertEq((await project('Fix\n#robomerge Nowhere')).pending.map(hop => [hop.from.node, hop.state]),
				[['SIB:Main', 'syntax-error'], ['SIB:__MainFar__', 'syntax-error']], 'a syntax error shows')
		})

		await check('Track Change lists a change not submitted yet, and where it would go', async () => {
			const data: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			const args = {graph: sibGraph, cl: {cl: 100}, desc: {description: 'Fix\n#robomerge Rel', user: 'alice'} as any,
				files: ['//Elsewhere/x.txt', '//Sib/Main/a.txt'], swarmURL: 'https://swarm', visible: () => true, listed: () => true,
				userTags: new Set<string>(), logger}
			await addNotSubmittedChange(data, {...args, projection: {mode: 'full', viewer: {who: 'bob', isAdmin: false},
				liveStatus: sibSnapshots, deadlineReached: () => false}})
			assertEq(data.changes['100'], {streamDisplayName: '//Sib/Main', swarmLink: 'https://swarm/changes/100', mergeMethod: 'notSubmitted',
				backoutDisabledReason: 'A change that is not submitted cannot be backed out.'}, 'listed')
			assert(!!data.notSubmittedMessage, 'says it is not submitted')
			assertEq((data.pending || []).map(hop => [hop.targetNode, hop.reason]),
				[['SIB:Dev', 'after it is submitted'], ['SIB:Rel', 'after Main -> Dev'], ['HID:Vault', 'after Main -> Dev']], 'pending')

			const elsewhere: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			await addNotSubmittedChange(elsewhere, {...args, files: ['//Elsewhere/x.txt']})
			assertEq([elsewhere.changes, elsewhere.notSubmittedMessage], [{}, undefined], 'nothing for files no bot monitors')
			const hidden: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			await addNotSubmittedChange(hidden, {...args, visible: (branch: Branch) => branch.parent.botname !== 'SIB'})
			assertEq(hidden.changes, {}, 'nor for a branch the viewer may not see')
		})

		await check('trace_route traces a change not submitted yet from its opened and shelved files', async () => {
			const pendingDescribe = async () => ({user: 'alice', status: 'pending', path: '', date: null, description: 'Fix\n#robomerge Rel', entries: []})
			assertEq(await trace('SIB:Main', 'SIB:Rel', {describe: pendingDescribe, notSubmittedFiles: async () => ['//Sib/Main/a.txt']}),
				[{name: 'SIB:Main', stream: '//Sib/Main', lastCl: 100}, {name: 'SIB:Dev', stream: '//Sib/Dev', lastCl: 50}], 'route')
			assertEq(await trace('SIB:Main', 'SIB:Rel', {describe: pendingDescribe, notSubmittedFiles: async () => []}), 'CHANGELIST_HAS_NO_FILES', 'empty')
		})

		await check('a change not submitted yet: opened files are read from its workspace\'s server, shelved ones as well', async () => {
			const calls: any[] = []
			const fakeP4 = (edge: any) => ({
				getWorkspaceEdgeServer: async () => edge,
				describe: async (_cl: number, opts: any) => {
					calls.push(opts)
					return {entries: opts.includeShelved ? [{depotFile: '//Sib/Main/a.txt'}, {depotFile: '//Sib/Main/b.txt'}] : [{depotFile: '//Sib/Main/a.txt'}]}
				}
			}) as any
			const desc = {client: 'ws'} as any
			assertEq(await notSubmittedFiles(fakeP4({id: 'edge1', address: 'edge:1666'}), 100, desc, 1001, logger), ['//Sib/Main/a.txt', '//Sib/Main/b.txt'], 'union')
			assertEq(calls, [{maxFiles: 1001, serverAddress: 'edge:1666'}, {maxFiles: 1001, includeShelved: true}], 'opened from the edge')
			calls.length = 0
			assertEq(await notSubmittedFiles(fakeP4(false), 100, desc, 1001, logger), ['//Sib/Main/a.txt', '//Sib/Main/b.txt'], 'unreachable edge: shelved only')
			assertEq(calls, [{maxFiles: 1001, includeShelved: true}], 'no opened describe')
		})

		await check('Track Change on a change not submitted yet: each stream its files are in, and why there may be nothing', async () => {
			const args = {graph: sibGraph, cl: {cl: 100}, desc: {description: 'Fix\n#robomerge Rel', user: 'alice'} as any,
				files: ['//Sib/Dev/b.txt', '//Sib/Main/a.txt'], visible: () => true, listed: () => true, userTags: new Set<string>(), logger}
			const projection = {mode: 'full' as const, viewer: {who: 'bob', isAdmin: false}, liveStatus: sibSnapshots, deadlineReached: () => false}
			const both: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			assertEq(await addNotSubmittedChange(both, {...args, projection}), undefined, 'something to show')
			assertEq(both.changes['100'].streamDisplayName, '//Sib/Dev, //Sib/Main', 'both streams')
			// in Dev already, so Main's merge to Dev is not one to come
			assertEq((both.pending || []).map(hop => [hop.from.node, hop.targetNode]).sort(),
				[['HID:Dev', 'HID:Vault'], ['SIB:Dev', 'SIB:Rel']], 'merges from each stream it is in')
			assertEq(both.statusAsOf, [], 'no status behind them')

			// the bots filter lists a stream two bots watch by either
			const byHid: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			await addNotSubmittedChange(byHid, {...args, files: ['//Sib/Dev/b.txt'], listed: (source: Branch) => source.parent.botname === 'HID'})
			assertEq(byHid.changes['100'] && byHid.changes['100'].streamDisplayName, '//Sib/Dev', 'listed by its other bot')
			assert(!!byHid.notSubmittedMessage && byHid.notSubmittedMessage.includes('show pending merges'), 'without pending merges, says how to see them')

			const byUnique: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			await addNotSubmittedChange(byUnique, {...args, files: ['//Sib/Main/a.txt'], listed: (source: Branch) => source.name === '__MainFar__'})
			assertEq(byUnique.changes['100'] && byUnique.changes['100'].streamDisplayName, '//Sib/Main', 'listed by a uniqueBranch node on the path')
			assert(/filters leave out/.test(await addNotSubmittedChange({originalCL: {cl: 100}, changes: {}}, {...args, listed: () => false}) || ''),
				'left out by the filters: says so')

			const none: TrackChangeResults = {originalCL: {cl: 100}, changes: {}}
			assert(!!(await addNotSubmittedChange(none, {...args, files: []})), 'empty: says why')
			assert(!!(await addNotSubmittedChange(none, {...args, files: ['//Elsewhere/x.txt']})), 'unmonitored: says why')
			assertEq(none.changes, {}, 'nothing listed')
		})

		await check('a change not submitted yet: a manual merge still shows as one', async () => {
			const {pending} = await projectPending({graph: sibGraph, mode: 'next', live: sibLive, fullLive: sibLive, visible: () => true,
				listed: () => true, logger, reached: [{cl: 100, node: sibGraph.getNode(makeTargetName('SIB' as BotName, 'Main'))!,
					description: 'Fix\n#robomerge ~Dev', user: 'alice', files: ['//Sib/Main/a.txt'], filesTruncated: false, notSubmitted: true}]})
			assertEq(pending.map(hop => [hop.targetNode, hop.state, hop.reason]), [['SIB:Dev', 'manual', 'shelved for a manual merge once submitted']], 'manual')
		})

		await check('trackChange takes a change not submitted yet down its own path', async () => {
			const savedGet = PerforceContext.getServerContext
			let shelvedFiles = ['//Sib/Main/a.txt']
			const fakeP4 = {swarmURL: 'https://swarm', getWorkspaceEdgeServer: async () => null,
				describe: async (_cl: number, opts: any) => ({user: 'alice', status: 'pending', client: 'ws', path: '', date: null,
					description: 'Fix\n#robomerge Rel', entries: opts && opts.includeShelved ? shelvedFiles.map(depotFile => ({depotFile})) : []})}
			;(PerforceContext as any).getServerContext = () => fakeP4
			try {
				const source = {graph: sibGraph, branchGraphs: [], liveStatus: sibSnapshots}
				const viewer = {who: 'bob', isAdmin: false}
				const full = await trackChange(source, logger, {cl: 100}, new Set(['fte']), {}, {mode: 'full', viewer})
				assertEq([full.success, full.data && full.data.changes['100'].mergeMethod, (full.data && full.data.pending || []).map(hop => hop.targetNode)],
					[true, 'notSubmitted', ['SIB:Dev', 'SIB:Rel']], 'full route, not through the bot an fte viewer may not see')
				const none = await trackChange(source, logger, {cl: 100}, new Set(['fte']), {}, {mode: 'none', viewer})
				assertEq([none.success, none.data && none.data.pending], [true, undefined], 'no pending merges asked for')
				shelvedFiles = []
				const empty = await trackChange(source, logger, {cl: 100}, new Set(['fte']), {}, {mode: 'full', viewer})
				assert(!empty.success && /can't see any files/.test(empty.message || ''), 'empty: says why')
			}
			finally {
				(PerforceContext as any).getServerContext = savedGet
			}
		})
	}
	catch (err) {
		assert(false, `suite threw: ${err instanceof Error ? err.stack : err}`)
	}
	finally {
		(RoboArgs as any)._args = savedArgs
		changelistFilters.delete('testsubmitphase')
		changelistFilters.delete('testthrowing')
	}

	if (fails === 0) {
		logger.info(colors.info(`Projection tests succeeded (${assertions} assertions)`))
	}
	return fails
}
