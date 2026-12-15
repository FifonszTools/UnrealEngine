// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// What the query process builds and applies from what the bot process sends it

import { ContextualLogger } from '../common/logger'
import { mergeViews } from '../common/caller-stats'
import { BranchDefs } from './branchdefs'
import { BranchGraph } from './branchgraph'
import { addBranchGraph, Graph } from './graph'
import { buildQueryGraph, publishBranchmap, PublishedBranchmap } from './query-graph'
import { applyQuerySettings, fromQueryProcess, QueryProcessCommand, runningQueryProcessCommands } from './query-ipc'
import { RoboArgs } from './roboargs'

const mainBot = {
	aliases: ['mainalias'],
	visibility: ['fte'],
	enableBackout: false,
	macros: {'Everywhere': ['#robomerge Dev']},
	branches: [
		// building shares the node's integrationWindow with its edges, the edge entry below included
		{name: 'Main', rootPath: '//Test/Main/...', flowsTo: ['Dev', 'Release'], forceFlowTo: ['Dev'],
			integrationWindow: [{startHourUTC: 1, durationHours: 2}]},
		{name: 'Dev', rootPath: '//Test/Dev/...', aliases: ['Development'], flowsTo: ['Main']},
		{name: 'Release', rootPath: '//Test/Release/...', flowsTo: ['Main']},
		{name: 'Retired', rootPath: '//Test/Retired/...', disabled: true}
	],
	edges: [
		{from: 'Main', to: 'Release', disallowSkip: true}
	]
}

const otherBot = {
	visibility: ['restricted'],
	branches: [
		{name: 'Main', rootPath: '//Test/Main/...', flowsTo: ['Side']},
		{name: 'Side', rootPath: '//Test/Side/...'}
	]
}

// As the bot process does it, keeping what it published before building
async function botProcessBuild(logger: ContextualLogger, bots: [string, object][]) {
	const graph = new Graph
	const published: PublishedBranchmap[] = []
	for (const [botname, config] of bots) {
		const parsed = await BranchDefs.parseAndValidate(logger, JSON.stringify(config), false, botname)
		if (!parsed.branchGraphDef) {
			throw new Error(`test branchmap for ${botname} did not validate: ${parsed.validationErrors.join('; ')}`)
		}
		published.push(publishBranchmap(botname, parsed.config, parsed.branchGraphDef))
		const branchGraph = new BranchGraph(botname)
		branchGraph.config = parsed.config
		branchGraph._initFromBranchDefInternal(parsed.branchGraphDef)
		for (const branch of branchGraph.branches) {
			(branch as any).bot = {}
		}
		addBranchGraph(graph, branchGraph)
	}
	return {graph, published}
}

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('Query Process')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string, details = '') => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}${details ? `\n\t${details}` : ''}`)
			++fails
		}
	}
	const check = async (name: string, body: () => Promise<void> | void) => {
		try {
			await body()
		}
		catch (err) {
			assert(false, `${name} threw`, String(err))
		}
	}

	await check('same graph as the bot process', async () => {
		const {graph, published} = await botProcessBuild(logger, [['MAINBOT', mainBot], ['OTHERBOT', otherBot]])
		// over IPC, as JSON
		const query = buildQueryGraph(JSON.parse(JSON.stringify(published)), logger)
		const expected = JSON.stringify(graph.dump())
		const actual = JSON.stringify(query.graph.dump())
		assert(actual === expected, 'the query graph has the bot process\'s nodes, names and edges', `expected ${expected}\n\tactual   ${actual}`)
		assert([...query.graph.branchGraphAliases.keys()].sort().join() === [...graph.branchGraphAliases.keys()].sort().join(),
			'bot names and aliases resolve the same')
		assert(query.branchGraphs.map(bg => bg.botname).join() === 'MAINBOT,OTHERBOT', 'one branch graph per bot, in order')
	})

	await check('what a query reads of an edge\'s bot', async () => {
		const {published} = await botProcessBuild(logger, [['MAINBOT', mainBot]])
		const query = buildQueryGraph(published, logger)
		const main = query.graph.getNode('MAINBOT:main' as any)!
		const edges = [...query.graph.getEdgesBySource(main)]
		assert(edges.length === 2, 'Main has its two edges')
		for (const edge of edges) {
			assert(edge.sourceAnnotation.branch.name === 'Main', 'the edge\'s bot is for its source node')
			assert(edge.sourceAnnotation.branchGraph.botname === 'MAINBOT', 'and knows its bot')
			assert(edge.sourceAnnotation.branchGraph.config.enableBackout === false, 'with the bot\'s settings')
		}
		const mainGraph = query.branchGraphs[0]
		assert(Object.getPrototypeOf(mainGraph.config.macros) === null && mainGraph.config.macros['everywhere'] !== undefined,
			'macros come back as parsed, with no inherited keys')
		assert(mainGraph.config.macros['constructor'] === undefined, 'so an unknown macro name finds nothing')
	})

	await check('published before the build changes the definition', async () => {
		const parsed = await BranchDefs.parseAndValidate(logger, JSON.stringify(mainBot), false, 'MAINBOT')
		const published = publishBranchmap('MAINBOT', parsed.config, parsed.branchGraphDef)
		const branchGraph = new BranchGraph('MAINBOT')
		branchGraph.config = parsed.config
		branchGraph._initFromBranchDefInternal(parsed.branchGraphDef)
		assert(JSON.stringify(published.definition!.branches[0].flowsTo) === '["Dev","Release"]', 'the copy keeps the branchmap\'s own spelling')
		assert(buildQueryGraph([published], logger).branchGraphs[0].getBranch('Main')!.flowsTo.join() === 'DEV,RELEASE', 'and builds the same flows')
		// why: a copy of a built definition holds the integrationWindow its edges shared as separate copies, which conflict
		const copiedAfter = publishBranchmap('MAINBOT', parsed.config, parsed.branchGraphDef)
		assert(buildQueryGraph([copiedAfter], logger).branchGraphs[0].branches.length === 0, 'a copy of a built definition does not build')
	})

	await check('a bot published with no definition', async () => {
		const parsed = await BranchDefs.parseAndValidate(logger, JSON.stringify(mainBot), false, 'MAINBOT')
		const query = buildQueryGraph([publishBranchmap('MAINBOT', parsed.config, null)], logger)
		assert(query.branchGraphs[0].branches.length === 0, 'has no nodes')
		assert(query.graph.branchGraphAliases.has('MAINALIAS'), 'but its names still resolve, as in the bot process')
	})

	await check('a bot that will not build here leaves the others', async () => {
		const {published} = await botProcessBuild(logger, [['MAINBOT', mainBot], ['OTHERBOT', otherBot]])
		published[0].definition!.branches[0].flowsTo!.push('Nowhere')
		const query = buildQueryGraph(published, logger)
		assert(query.branchGraphs[0].branches.length === 0, 'the bot that does not build has no nodes')
		assert(query.graph.branchGraphAliases.has('MAINALIAS'), 'but its names still resolve')
		assert(query.branchGraphs[1].branches.length === 2 && !!query.graph.getNode('OTHERBOT:side' as any), 'the other bot is all there')
	})

	await check('caller activity from both processes', () => {
		const row = (user: string, requests: number, p4Ms: number) => ({channel: 'mcp', user, agent: 'claude', lastSeen: 5,
			totals: {requests, requestMs: 1, requestFailures: 0, p4Commands: 1, p4Ms, p4Failures: 0},
			ops: {trackChange: {requests, requestMs: 1, requestFailures: 0, p4Commands: 1, p4Ms, p4Failures: 0}},
			commands: {}, opCommands: {}})
		const merged = mergeViews([
			{since: 100, now: 900, rows: [row('fred', 1, 10)]},
			{since: 300, now: 950, rows: [row('fred', 2, 20), row('jim', 1, 50)]}
		])
		assert(merged.since === 100 && merged.now === 950, 'covers both windows')
		assert(merged.rows.length === 2, 'one row per caller')
		assert(merged.rows[0].user === 'jim', 'busiest first')
		const fred = merged.rows[1]
		assert(fred.totals.requests === 3 && fred.totals.p4Ms === 30 && fred.ops.trackChange.requests === 3, 'a caller in both is added up')
	})

	await check('admin settings from the bot process', () => {
		const level = ContextualLogger.getLogLevel()
		// a deployed pool size, which the test args don't have
		const args = RoboArgs.args as any
		const deployedPoolSize = args.p4ConnectionPoolSize
		const deployedParallel = args.p4ParallelCommands
		args.p4ConnectionPoolSize = 3
		args.p4ParallelCommands = 10
		try {
			applyQuerySettings({p4ConnectionPoolSize: 7, p4ParallelCommands: 50, logVerbosity: 'debug'}, logger)
			assert(RoboArgs.p4ConnectionPoolSize === 7 && RoboArgs.isOverridden('p4ConnectionPoolSize'), 'the pool size an admin set')
			assert(RoboArgs.p4ParallelCommands === 50 && RoboArgs.isOverridden('p4ParallelCommands'), 'the commands at once an admin set')
			assert(ContextualLogger.getLogLevel() === 'debug', 'the log level an admin set')
			applyQuerySettings({p4ConnectionPoolSize: 3, p4ParallelCommands: 10, logVerbosity: ContextualLogger.initLogLevel}, logger)
			assert(!RoboArgs.isOverridden('p4ConnectionPoolSize'), 'back to the deployed pool size')
			assert(!RoboArgs.isOverridden('p4ParallelCommands'), 'back to the deployed commands at once')
			assert(ContextualLogger.getLogLevel() === ContextualLogger.initLogLevel, 'back to the deployed log level')
		}
		finally {
			RoboArgs.clearOverride('p4ConnectionPoolSize')
			RoboArgs.clearOverride('p4ParallelCommands')
			args.p4ConnectionPoolSize = deployedPoolSize
			args.p4ParallelCommands = deployedParallel
			ContextualLogger.setLogLevel(level, logger)
		}
	})

	await check('the query process\'s running commands, for P4 Tasks', () => {
		const sent: QueryProcessCommand = {cmd: 'p4 describe 1', start: '2026-01-02T03:04:05.000Z', fields: {}}
		const command = fromQueryProcess(JSON.parse(JSON.stringify(sent)))
		assert(command.cmd === 'p4 describe 1' && command.start.getTime() === Date.parse(sent.start), 'command and start time survive IPC')
		assert(!command.logger.fields.bot && !command.logger.unstored, 'with its logger fields, so P4 Tasks filters it as before')
		assert(Array.isArray(runningQueryProcessCommands()), 'this process lists its own')
	})

	logger.info(`Query process tests: ${assertions - fails} of ${assertions} passed`)
	return fails
}
