// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as Sentry from '@sentry/node';
import * as fs from 'fs';
import * as path from 'path';
import { Analytics } from '../common/analytics';
import { readProcessArgs } from '../common/args';
import { Caller } from '../common/caller';
import { _setTimeout } from '../common/helper';
import { ContextualLogger } from '../common/logger';
import { Mailer } from '../common/mailer';
import { initializePerforce, PerforceContext } from '../common/perforce';
import { BuildVersion, VersionReader } from '../common/version';
import { CertFiles } from '../common/webserver';
import { migrateBetweenBots, MigrationBot } from './bot-migration';
import { addBranchGraph, Graph, GraphAPI } from './graph';
import { AutoBranchUpdater } from './autobranchupdater';
import { Branch } from './branch-interfaces';
import { callerTimeouts, fileBackend, mongoBackend } from './caller-timeouts';
import * as allowlistStore from './agent-allowlist';
import { Gate } from './gate';
import { GraphBot } from './graphbot';
import { IPC, Message } from './ipc';
import { answerLogQueriesFrom } from './log-access';
import { NodeBot } from './nodebot';
import { roboAnalytics, setGlobalAnalytics } from './roboanalytics';
import { BOT_PROCESS_ARGS } from './bot-process-args';
import { RoboServer } from './roboserver';
import { SlackSocket } from './slack-socket';
import { PublishedBranchmap } from './query-graph';
import { publishQuerySettings } from './query-ipc';
import { botMacrosOf, findCrossBotMacroCycles } from './targets';
import { notificationsInit, postToRobomergeAlerts } from './notifications'
import { setProcessAlertCallback } from '../common/helper'
import { RoboArgs } from './roboargs'
import { settingsInit } from './settings'
import { doDBPersistedMessagesHousekeeping } from './persistedmessages';

/*************************
 * RoboMerge main process
 *************************/

// Begin by intializing our logger and version reader
const roboStartupLogger = new ContextualLogger('Robo Startup')
const slackSocketLogger = new ContextualLogger('Slack Socket')
VersionReader.init(roboStartupLogger)

const maybeNullArgs = readProcessArgs(BOT_PROCESS_ARGS, roboStartupLogger);
if (!maybeNullArgs) {
	process.exit(1)
}
const args = maybeNullArgs!
RoboArgs.Init(args)

notificationsInit()
settingsInit()

setProcessAlertCallback((msg) => postToRobomergeAlerts(msg))

/**
 * Connect to MongoDB.
 */
if (RoboArgs.useMongo) {
	var mongoose = require('mongoose')
	mongoose.connect(args.mongoDB_URI)
	mongoose.connection.on('connected', () => {
		roboStartupLogger.info(`MongoDB Connected`)
		doDBPersistedMessagesHousekeeping()
	})
	mongoose.connection.on('error', (err: any) => {
		roboStartupLogger.error(`MongoDB Connection Error: ${err}`)
		process.exit(1);
	})
}

const env = args.epicEnv || (args.nodeEnv === "production" ? "prod" : "dev")
const sentryEnv = `${env}-${args.epicDeployment}`
if (env === 'prod' 
	&& args.sentryDsn) {
		roboStartupLogger.verbose(`(Robo) Sentry enabled for environment ${sentryEnv}. Uploading error/event reports to ${args.sentryDsn}`)
	Sentry.init({
		dsn: args.sentryDsn,
		release: VersionReader.getShortVersion(),
		environment: sentryEnv,
		serverName: args.hostInfo,
		integrations: [...Sentry.getDefaultIntegrations({}), Sentry.onUnhandledRejectionIntegration(), Sentry.onUncaughtExceptionIntegration() ]
	})
}

GraphBot.dataDirectory = args.branchSpecsDirectory;

export class RoboMerge {
	readonly roboMergeLogger = new ContextualLogger('RoboMerge')
	readonly graphBots = new Map<string, GraphBot>()
	graph!: GraphAPI
	mailer!: Mailer
	
	static VERSION : BuildVersion = VersionReader.getBuildVersionObj();

	readonly VERSION_STRING = VersionReader.toString();

	getAllBranches() : Branch[] {
		const branches: Branch[] = [];
		for (const graphBot of robo.graphBots.values()) {
			branches.push(...graphBot.branchGraph.branches);
		}
		return branches;
	}

	getBranchGraph(name: string) {
		const graphBot = this.graphBots.get(name.toUpperCase())
		return graphBot ? graphBot.branchGraph : null
	}

	dumpSettingsForBot(name: string) {
		const graphBot = this.graphBots.get(name.toUpperCase())
		return graphBot && graphBot.settings.object
	}

	stop() {
		roboAnalytics!.stop()
	}
}

// should be called after data directory has been synced, to get latest email template
function _initMailer(logger: ContextualLogger) {
	robo.mailer = new Mailer(roboAnalytics!, logger, args.noMail);
}

function _checkForAutoPauseBots(branches: Branch[], logger: ContextualLogger) {
	if (!args.runbots) {
		let paused = 0
		for (const branch of branches) {
			if (branch.bot) {
				// branch.bot.pause('Paused due to command line arguments or environment variables', 'robomerge')
				// ++paused

				// This should always be true
				if (branch.bot instanceof NodeBot) {
					paused += branch.bot.pauseAllEdges('Paused due to command line arguments or environment variables', 'robomerge')
				}
				else {
					logger.warn(`Encountered non-NodeBot when attempting to pause edges: ${branch.bot.fullNameForLogging}`)
				}
			}
		}

		if (paused !== 0) {
			logger.info(`Auto-pause: ${paused} branch bot${paused > 1 ? 's' : ''} paused`)
		}
	}
}

let specReloadEntryCount = 0
async function _onBranchSpecReloaded(graphBot: GraphBot, logger: ContextualLogger) {
	try {
		++specReloadEntryCount
	}
	finally {
		--specReloadEntryCount
	}

	graphBot.initBots(robo.graph, args.previewOnly)

	if (specReloadEntryCount === 0) {
		// regenerate ubergraph (last update to finish does regen if multiple in flight)
		const graph = new Graph

		// race condition when two or more branches get reloaded at the same time!
		//	- multiple bots await above, at which time new branch objects have no bots
		try {
			for (const graphBot of robo.graphBots.values()) {
				addBranchGraph(graph, graphBot.branchGraph)
			}
			robo.graph.reset(graph)
			publishBranchmaps()
		}
		catch (err) {
			// not the reloaded bot's logger: the error can name other bots
			roboStartupLogger.printException(err, 'Caught error regenerating ubergraph')
		}
	}

	logger.info(`Restarting monitoring ${graphBot.branchGraph.botname} branches after reloading branch definitions`)
	graphBot.runbots()
}

async function init(logger: ContextualLogger) {

	let p4 = PerforceContext.getServerContext(logger)

	let waitForRootPath = async function(rootPath: string): Promise<void> {

		while (true) {
			try {
				const stream = await p4.getStreamName(rootPath);
				if (typeof stream !== 'string') {
					// classic depot that exists
					return
				}
				if (await p4.stream(stream)) {
					return
				}
			}
			catch (err) {
			}

			const timeout = 5.0;
			logger.info(`Will look up ${rootPath} again in ${timeout} sec...`);
			await _setTimeout(timeout*1000);
		}
	}

	if (args.branchSpecsRootPath) {
		const branchSpecsAbsPath = fs.realpathSync(args.branchSpecsDirectory)
		const autoUpdaterConfig = {
			rootPath: args.branchSpecsRootPath,
			workspace: {directory: branchSpecsAbsPath, name: args.branchSpecsWorkspace},
			devMode: args.devMode
		}

		// Ensure we have a workspace for branch specs and that it points to the correct root path
		const workspace = await p4.find_workspace_by_name(args.branchSpecsWorkspace, {includeUnloaded: true})
		if (workspace.length === 1) {
			if (!args.devMode) {
				await p4.deleteWorkspace(args.branchSpecsWorkspace)
			}
		}
		if (!args.devMode || workspace.length === 0) {
			await waitForRootPath(args.branchSpecsRootPath)
			await p4.newBranchSpecWorkspace(autoUpdaterConfig.workspace, args.branchSpecsRootPath)
		}

		// make sure we've got the latest branch specs
		logger.info('Syncing latest branch specs')
		await AutoBranchUpdater.init(p4, autoUpdaterConfig, robo.roboMergeLogger)

	} else {
		logger.warn('Auto brancher updater not configured!')
	}

	if (args.gateUpdateWorkspacePrefix && args.gateUpdatesDirectory) {
		Gate.init(args.gateUpdateWorkspacePrefix, args.gateUpdatesDirectory, logger)
	} else {
		logger.warn('Gate Update Workspace Prefix or Directory not specified. Gate updating via webpage may not work correctly.')
	}

	if (args.persistenceBackupFrequency > 0 && !args.previewOnly) {
		const workspace = await p4.find_workspace_by_name(args.persistenceBackupWorkspace, {includeUnloaded: true})
		if (workspace.length === 0) {
			logger.info(`Cannot find workspace ${args.persistenceBackupWorkspace}, creating a new one.`)

			const directory = fs.realpathSync(args.persistenceDir)
			await waitForRootPath(args.persistenceBackupPath)
			let roots: string | string[] = '/app/data' // default linux path
			if (directory !== roots) {
				roots = [roots, directory] // specified directory
			}
			await p4.newWorkspaceForPath(args.persistenceBackupWorkspace, args.persistenceBackupPath, { AltRoots: roots })
		}
		else if (workspace[0].IsUnloaded) {
			await p4.reloadWorkspace(args.persistenceBackupWorkspace)
		}
	} else {
		logger.warn('Persistence backup not configured!')
	}

	_initMailer(logger)
	await _initGraphBots(logger)

	// Macro loops between bots need every bot's macros, so validation can't see them. Halts
	// startup like a branchmap validation error.
	const macroCycles = findCrossBotMacroCycles([...robo.graphBots.values()].map(graphBot => {
		const branchGraph = graphBot.branchGraph
		return botMacrosOf(branchGraph.botname, branchGraph.config.aliases, branchGraph.config.macros, branchGraph.branches)
	}))
	if (macroCycles.length > 0) {
		const details = macroCycles.join('\n')
		await postToRobomergeAlerts('@here Bots\' macros pass changes back and forth for ever.\nHalting service startup.',
			[{content: details, channels: RoboArgs.slackAlertChannel, filename: 'branchspecerrors.txt'}])
		throw new Error(details)
	}

	// Cross-bot state moves, declared by previousBot. Has to run after every bot's
	// settings are loaded and before initBots creates any NodeBot (so no live Context is
	// holding a record we are about to change). Startup only - see bot-migration.ts.
	await _runBotMigrations(logger)

	const graph = new Graph
	robo.graph = new GraphAPI(graph)
	for (const graphBot of robo.graphBots.values()) {
		graphBot.initBots(robo.graph, args.previewOnly)
		addBranchGraph(graph, graphBot.branchGraph)
	}
	publishBranchmaps()
}

// The query process builds the same graph from what the bots' graph was built from
function publishBranchmaps() {
	if (!args.noIPC) {
		const branchmaps: PublishedBranchmap[] = [...robo.graphBots.values()].map(graphBot => graphBot.published)
		process.send!({branchmaps})
	}
}

async function _runBotMigrations(logger: ContextualLogger) {
	// branchmap reloads dry-run the same moves against every bot's live state
	GraphBot.allBots = () => [...robo.graphBots.values()]

	// migrateBetweenBots handles its own failures, pausing what it could not move
	const bots: MigrationBot[] = [...robo.graphBots.values()].map(graphBot => graphBot.asMigrationBot())
	await migrateBetweenBots(bots, logger)
}

function startBots(logger: ContextualLogger) {

	// start them up
	logger.info("Starting branch bots...");
	for (let graphBot of robo.graphBots.values()) {
		if (AutoBranchUpdater.config) {
			graphBot.autoUpdater = new AutoBranchUpdater(graphBot, logger, args.previewOnly)
		}
		graphBot.runbots()
	}

	if (!args.runbots) {
		_checkForAutoPauseBots(robo.getAllBranches(), logger)
	}
}

if (!args.noIPC) {
	roboStartupLogger.setCallback((message: string) => {
		process.send!({
			logmsg: message
		})
	})
	// The watchdog keeps the log store, so the viewer also has the watchdog's own lines (web, sign-in).
	ContextualLogger.setStoreSink(entry => process.send!({ logentry: entry }))
	process.on('message', async (msg: Message) => {
		let result: any | null = null
		try {
			if (!ipc) {
				roboStartupLogger.warn(`"${msg.name}" message received, but the IPC isn't ready yet. Sending 503.`)
				result = { statusCode: 503, message: 'Robomerge still starting up' }
			} else {
				result = await ipc.handle(msg)
			}
		}
		catch (err) {
			roboStartupLogger.printException(err, `IPC error processing message ${msg.name}`)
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
	});
	process.on('uncaughtException', (err) => {
		// Send watchdog process the error information since we're about to die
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
}
else {
	const sendMessage = answerLogQueriesFrom(ContextualLogger.store,
		(name: string, args?: any[], caller?: Caller) => ipc.handle({name, args, caller}).catch(err => roboStartupLogger.error(`IPC error! ${err.toString()}\n${err.stack}`)));

	const ws = new RoboServer(args.externalUrl, sendMessage, () => roboStartupLogger.getLogTail(),
		() => roboStartupLogger.info('Received: getLastCrash'),
		() => roboStartupLogger.info('Received: stopBot'),
		() => roboStartupLogger.info('Received: startBot'),
		args.behindLoadBalancer);

	if (args.noTLS) {
		roboStartupLogger.info(`Server will start in self-non-secure mode...`)
	} else {
		roboStartupLogger.info(`Server will start in self-secure mode...`)
	}

	// TODO: Please make this better
	const certFiles = {
		key: args.noTLS ? "" : fs.readFileSync(`${args.vault}/cert.key`, 'ascii'),
		cert: args.noTLS ? "" : fs.readFileSync('./certs/cert.pem', 'ascii')
	}

	const protocol = args.noTLS ? 'http' : 'https'
	const port = args.webserverPort != -1 ? args.webserverPort : args.noTLS ? 8877 : 4433
	ws.open(port, protocol, certFiles as CertFiles).then(() =>
		roboStartupLogger.info(`Running in-process web server (${protocol}) on port ${port}`)
	);
}

// bind to shutdown
let is_shutting_down = false;
function shutdown(exitCode: number, logger: ContextualLogger) {
	Sentry.close()
	if (is_shutting_down) return;
	is_shutting_down = true;
	logger.info("Shutting down...");

	// record the exit code
	let finalExitCode = exitCode || 0;

	if (robo) {
		robo.stop()
	}

	// figure out how many stop callbacks to wait for
	let callCount = 1;
	let callback = () => {
		if (--callCount === 0) {
			logger.info("... shutdown complete.");

			// force exit so we don't wait for anything else (like the webserver)
			process.exit(finalExitCode);
		}
		else if (callCount < 0) {
			throw new Error("shutdown weirdness");
		}
	}

	// stop all the branch bots
	if (robo) {
		for (let graphBot of robo.graphBots.values()) {
			++callCount;
			graphBot.stop(callback);
		}
	}

	// make sure this gets called at least once (matches starting callCount at 1)
	callback();
}

process.once('SIGINT', () => { roboStartupLogger.error("Caught SIGINT"); shutdown(2, roboStartupLogger); });
process.once('SIGTERM', () => { roboStartupLogger.error("Caught SIGTERM"); shutdown(0, roboStartupLogger); });

async function _initGraphBots(logger: ContextualLogger) {
	for (const botname of args.botname)	{
		logger.info(`Initializing bot ${botname}`)
		const graphBot = await GraphBot.CreateAsync(botname, robo.mailer, args.externalUrl)
		robo.graphBots.set(graphBot.branchGraph.botname, graphBot)

		graphBot.reloadAsyncListeners.add(_onBranchSpecReloaded)
	}
}

// Tried again every minute until it works, since until then no timeout is enforced
async function loadCallerTimeouts(logger: ContextualLogger) {
	try {
		await callerTimeouts.load(RoboArgs.useMongo ? mongoBackend() : fileBackend(path.join(args.persistenceDir, 'caller-timeouts.json')))
	}
	catch (err) {
		logger.printException(err, 'Could not load the caller timeouts, so none are enforced and none can be set; trying again in a minute')
		setTimeout(() => loadCallerTimeouts(logger), 60 * 1000)
	}
}

// Tried again every minute until it works; until then agents' writes are refused
async function loadAgentAllowlist(logger: ContextualLogger) {
	try {
		await allowlistStore.agentAllowlist.load(RoboArgs.useMongo ? allowlistStore.mongoBackend()
			: allowlistStore.fileBackend(path.join(args.persistenceDir, 'agent-allowlist.json')))
	}
	catch (err) {
		logger.printException(err, 'Could not load the agent allowlist, so agents can make no writes; trying again in a minute')
		setTimeout(() => loadAgentAllowlist(logger), 60 * 1000)
	}
}

async function main(logger: ContextualLogger) {
	while (true) {
		try {
			await initializePerforce(logger, RoboArgs.vault, args.devMode);
			break;
		}
		catch (err) {
			logger.printException(err, 'P4 is not configured yet');

			const timeout = 15.0;
			logger.info(`Will check again in ${timeout} sec...`);
			await _setTimeout(timeout*1000);
		}
	}

	setGlobalAnalytics(new Analytics(args.hostInfo!, args.epicDeployment))
	robo = new RoboMerge;
	ipc = new IPC(robo);
	publishQuerySettings()

	await loadCallerTimeouts(logger)
	await loadAgentAllowlist(logger)

	await init(logger);

	startBots(logger);

	const sendMessage = (name: string, args?: any[]) => ipc.handle({name, args, caller: {channel: 'slack'}}).catch((err: any) => logger.error(`IPC error! ${err.toString()}\n${err.stack}`))
	if (RoboArgs.hasSocketMode) {
		logger.info(`Starting Slack Socket Mode (externalUrl='${args.externalUrl}', botToken=${RoboArgs.vault.slackTokens?.bot ? 'present' : 'MISSING'})`)
		const socket = new SlackSocket(RoboArgs.vault.slackAppToken!, args.externalUrl, {
			sendMessage,
			botToken: RoboArgs.vault.slackTokens?.bot,
			slackDomain: args.slackDomain,
			logger: slackSocketLogger
		})
		socket.start()
	}
	else {
		logger.info('Slack Socket Mode disabled (slackAppToken not present in vault)')
	}
}

let robo: RoboMerge
let ipc : IPC
main(roboStartupLogger);

