// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as Sentry from '@sentry/node';
import { Analytics } from '../common/analytics';
import { readProcessArgs } from '../common/args';
import { _setTimeout } from '../common/helper';
import { ContextualLogger } from '../common/logger';
import { initializePerforce } from '../common/perforce';
import { VersionReader } from '../common/version';
import { BOT_PROCESS_ARGS } from './bot-process-args';
import { Message, OperationReturnType } from './ipc';
import { getCallerStats, handleAsCaller } from './ipc-caller';
import { buildQueryGraph, PublishedBranchmap, QueryGraph } from './query-graph';
import { applyQuerySettings, BotStatusSnapshot, QuerySettings, runningQueryProcessCommands } from './query-ipc';
import { setGlobalAnalytics } from './roboanalytics';
import { RoboArgs } from './roboargs';
import { traceRouteRequest } from './trace-route';
import { trackChangeRequest } from './trackchange';
import { forgetBranchViews } from './projection';

/*************************
 * RoboMerge query process
 *
 * Answers Track Change, which can run many p4 commands and parse their output, away from the bots: its own
 * thread, heap and p4 connections. The watchdog sends it the requests, and the graph, admin settings and per-tick
 * bot status the bot process holds.
 *************************/

const MEM_USAGE_INTERVAL_SECONDS = 5 * 60

const queryLogger = new ContextualLogger('Query')
const trackChangeLogger = new ContextualLogger('Track Change')
const traceRouteLogger = new ContextualLogger('Trace Route')
VersionReader.init(queryLogger)

// the bot process's settings, so p4 runs the same way here
const maybeNullArgs = readProcessArgs(BOT_PROCESS_ARGS, queryLogger)
if (!maybeNullArgs) {
	process.exit(1)
}
const args = maybeNullArgs
RoboArgs.Init(args)

const env = args.epicEnv || (args.nodeEnv === "production" ? "prod" : "dev")
if (env === 'prod' && args.sentryDsn) {
	Sentry.init({
		dsn: args.sentryDsn,
		release: VersionReader.getShortVersion(),
		environment: `${env}-${args.epicDeployment}`,
		serverName: args.hostInfo,
		integrations: [...Sentry.getDefaultIntegrations({}), Sentry.onUnhandledRejectionIntegration(), Sentry.onUncaughtExceptionIntegration() ]
	})
}

let perforceReady = false
let queryGraph: QueryGraph | null = null
// each bot's status at the end of its latest tick, by bot name
const botStatuses = new Map<string, BotStatusSnapshot>()

function receiveBranchmaps(branchmaps: PublishedBranchmap[]) {
	const botnames = new Set(branchmaps.map(branchmap => branchmap.botname))
	// an edited branchspec is read again
	forgetBranchViews(botnames)
	for (const botname of [...botStatuses.keys()]) {
		if (!botnames.has(botname)) {
			botStatuses.delete(botname)
		}
	}
	try {
		queryGraph = buildQueryGraph(branchmaps, queryLogger)
	}
	catch (err) {
		// the bot process keeps its last graph when it can't build a new one
		queryLogger.printException(err, 'Could not build the graph from the bot process\'s branchmaps; keeping the last one')
	}
}

async function dispatch(msg: Message): Promise<OperationReturnType> {
	switch (msg.name) {
		case 'trackChange': {
			const graph = queryGraph
			const source = perforceReady && graph ? {graph: graph.graph, branchGraphs: graph.branchGraphs,
				liveStatus: async () => [...botStatuses.values()]} : null
			return trackChangeRequest(source, trackChangeLogger, msg.args![0], msg.args![1])
		}
		case 'traceRoute': {
			const graph = queryGraph
			const source = perforceReady && graph ? {graph: graph.graph, liveStatus: async () => [...botStatuses.values()]} : null
			return traceRouteRequest(source, traceRouteLogger, msg.args![0], msg.args![1])
		}
		case 'getCallerStats': return getCallerStats(msg.args![0] as string | undefined)
		case 'getRunningCommands': return {statusCode: 200, message: 'OK', data: runningQueryProcessCommands()}
		default:
			return {statusCode: 500, message: `Did not understand msg "${msg.name}"`}
	}
}

// the watchdog keeps the log tail and the log store
queryLogger.setCallback((message: string) => { process.send!({logmsg: message}) })
ContextualLogger.setStoreSink(entry => process.send!({logentry: entry}))

process.on('message', async (msg: Message & {branchmaps?: PublishedBranchmap[], querySettings?: QuerySettings, botStatus?: BotStatusSnapshot}) => {
	if (msg.branchmaps) {
		receiveBranchmaps(msg.branchmaps)
		return
	}
	if (msg.botStatus) {
		botStatuses.set(msg.botStatus.botname, msg.botStatus)
		return
	}
	if (msg.querySettings) {
		applyQuerySettings(msg.querySettings, queryLogger)
		return
	}
	let result: any
	try {
		result = await handleAsCaller(msg, () => dispatch(msg))
	}
	catch (err) {
		queryLogger.printException(err, `Error processing message ${msg.name}`)
		result = {
			statusCode: 500,
			message: 'Internal server error',
			error: {
				name: (err as Error).name,
				message: (err as Error).message,
				stack: (err as Error).stack
			}
		}
	}
	process.send!({cbid: msg.cbid, args: result})
})

process.on('uncaughtException', (err) => {
	// for the watchdog to report, since this process is about to die
	process.send!({
		sentry: true,
		error: {
			name: err.name,
			message: err.message,
			stack: err.stack
		}
	})
	throw err
})

process.once('SIGINT', () => process.exit(0))
process.once('SIGTERM', () => process.exit(0))
// the watchdog has gone without stopping this process
process.once('disconnect', () => process.exit(0))

async function main() {
	while (true) {
		try {
			await initializePerforce(queryLogger, RoboArgs.vault, args.devMode)
			break
		}
		catch (err) {
			queryLogger.printException(err, 'P4 is not configured yet')
			const timeout = 15.0
			queryLogger.info(`Will check again in ${timeout} sec...`)
			await _setTimeout(timeout*1000)
		}
	}
	perforceReady = true

	// this process's caller lines and p4 retries, and its memory as event=mem proc=query
	const analytics = new Analytics(args.hostInfo, args.epicDeployment, undefined, 'query')
	setGlobalAnalytics(analytics)
	setInterval(() => analytics.reportMemoryUsage('query', process.memoryUsage().heapUsed), MEM_USAGE_INTERVAL_SECONDS * 1000)
}

main()
