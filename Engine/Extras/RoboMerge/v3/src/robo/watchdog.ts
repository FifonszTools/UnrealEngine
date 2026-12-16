// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as Sentry from '@sentry/node';
import { ChildProcess, fork, ForkOptions, spawn } from 'child_process';
import * as fs from 'fs';
import * as os from 'os';
import { Analytics } from '../common/analytics';
import { Arg, readProcessArgs } from '../common/args';
import { Caller } from '../common/caller';
import { mergeViews } from '../common/caller-stats';
import { closeSentry } from '../common/helper';
import { ContextualLogger } from '../common/logger';
import { initializePerforce } from '../common/perforce';
import { VersionReader } from '../common/version';
import { configDirIsDepotPath } from './config-loader';
import { OperationReturnType } from './ipc';
import { ADMIN_TAG, answerLogQueriesFrom } from './log-access';
import { PublishedBranchmap } from './query-graph';
import { BotStatusSnapshot, QueryProcessCommand, QuerySettings } from './query-ipc';
import { branchesRequests, RoboServer } from './roboserver';
import { Session } from './session';
import { Vault } from './vault';

const tlsKeyFilename = 'rm-2022-05.key'

// Begin by intializing our logger and version reader
const watchdogStartupLogger = new ContextualLogger('Watchdog Startup')
VersionReader.init(watchdogStartupLogger)

const ENTRY_POINT = 'dist/robo/robo.js'
// answers the messages in QUERY_MESSAGES, so they can't slow the bots
const QUERY_ENTRY_POINT = 'dist/robo/query-process.js'
const QUERY_MESSAGES: ReadonlySet<string> = new Set(['trackChange', 'traceRoute'])
// P4 Tasks lists the bots' commands without the query process's rather than wait on a busy one
const RUNNING_COMMANDS_TIMEOUT_MS = 5000
const RESPAWN_DELAY = 30
const AUTO_RESPAWN = false
const MEM_USAGE_INTERVAL_SECONDS = 5 * 60

const COMMAND_LINE_ARGS: {[param: string]: (Arg<any>)} = {
	hostInfo: {
		match: /^-hostInfo=(.+)$/,
		env: 'ROBO_HOST_INFO',
		dflt: os.hostname()
	},

	externalUrl: {
		match: /^-externalUrl=(.+)$/,
		env: 'ROBO_EXTERNAL_URL',
		dflt: 'https://127.0.0.1'
	},

	// Sentry environment designation -- use 'PROD' to enable Sentry bug tracking
	epicEnv: {
		match: /^(-epicEnv)$/,
		env: 'EPIC_ENV',
		parse: (str: string) => {
			return str.toLowerCase()
		},
		dflt: 'dev'
	},
	nodeEnv: {
		match: /^(-nodeEnv)$/,
		env: 'NODE_ENV',
		parse: (str: string) => {
			return str.toLowerCase()
		},
		dflt: 'development'
	},
	epicDeployment: {
		match: /^(-epicDeployment)$/,
		env: 'EPIC_DEPLOYMENT',
		parse: (str: string) => {
			return str.toLowerCase()
		},
		dflt: 'unknown'
	},
	noTLS: {
		match: /^(-noTLS)$/,
		parse: _str => true,
		env: 'ROBO_NO_TLS',
		dflt: false
	},
	watchdogPort: {
		match: /^-watchdogPort=(\d+)$/,
		env: 'ROBO_WATCHDOG_PORT',
		parse: (str: string) => {
			const val = parseInt(str)
			return isNaN(val) ? 4433 : val
		},
		dflt: 4433
	},
	sentryDsn: {
		match: /^-sentryDsn=(.+)$/,
		env: 'SENTRY_DSN',
		dflt: 'https://f68a5bce117743a595d871f3ddac26bf@sentry.io/1432517' // Robomerge sentry project: https://sentry.io/organizations/to/issues/?project=1432517
	},
	behindLoadBalancer: {
		match: /^(-behindLoadBalancer)$/,
		parse: str => str === 'false' ? false : true,
		env: 'ROBO_BEHIND_LOADBALANCER',
		dflt: false
	}
}

const maybeNullArgs = readProcessArgs(COMMAND_LINE_ARGS, watchdogStartupLogger)
if (!maybeNullArgs) {
	process.exit(1)
}
const args = maybeNullArgs

const env = args.epicEnv || (args.nodeEnv === "production" ? "prod" : "dev")
const sentryEnv = `${env}-${args.epicDeployment}`
// Only run Sentry for the main module
if (env === 'prod' 
	&& args.sentryDsn) {
	watchdogStartupLogger.verbose(`(Watchdog) Sentry enabled for environment ${sentryEnv}. Uploading error/event reports to ${args.sentryDsn}`)
	Sentry.init({
		dsn: args.sentryDsn,
		release: VersionReader.getShortVersion(),
		environment: sentryEnv,
		serverName: args.hostInfo,
		integrations: [...Sentry.getDefaultIntegrations({}), Sentry.onUnhandledRejectionIntegration(), Sentry.onUncaughtExceptionIntegration() ]
	});
}

class Watchdog {
	child: ChildProcess | null = null
	statusServer: RoboServer

	shutdown = false
	paused = false
	lastSpawnStart = -1

	lastCrash: string | null = null

	cbMap = new Map<number, Function>()
	nextCbId = 1
	lastError = ""

	queryChild: ChildProcess | null = null
	queryCbMap = new Map<number, Function>()
	// the last the bot process sent, for a query process that starts after it
	branchmaps: PublishedBranchmap[] | null = null
	querySettings: QuerySettings | null = null
	// each bot's latest, by bot name
	botStatuses = new Map<string, BotStatusSnapshot>()
	// query process exits the bot process couldn't post yet: how many, and the last one's reason
	undeliveredExits: {count: number, why: string} | null = null

	private readonly watchdogLogger = new ContextualLogger('Watchdog')

	constructor() {
		// expose a webserver that can be used to check status
		this.statusServer = new RoboServer(args.externalUrl,
			answerLogQueriesFrom(ContextualLogger.store, (name: string, args?: any[], caller?: Caller) => this.sendMessage(name, args, caller)),
			() => this.watchdogLogger.getLogTail(), () => this.getLastCrash(), () => this.stopBot(), () => this.startBot(), args.behindLoadBalancer
		)

		setImmediate(() => this.spawnEntryPoint())
		setImmediate(() => this.spawnQueryProcess())
		this.respawnTimer = null
		this.memUsageTimer = setInterval(() => {
			if (this.analytics) {
				this.reportSrcDiskUsage()
				this.analytics.reportMemoryUsage('watchdog', process.memoryUsage().heapUsed)
				this.analytics.reportBranchesRequests(branchesRequests)
			}
		}, MEM_USAGE_INTERVAL_SECONDS * 1000)
	}

	/** Report disk usage for /src, where the Perforce workspaces live.
	 *  Uses df rather than du, which would have to walk every file in every workspace.
	 */
	private reportSrcDiskUsage() {
		// -k forces 1024-byte blocks so the numbers don't depend on the environment
		const df = spawn('df', ['-Pk', '/src'])

		let output = ''
		df.stdout.on('data', data => { output += data.toString() })

		df.on('error', err =>
			this.watchdogLogger.printException(err, 'Failed to run df for /src disk usage')
		)

		df.on('close', () => {
			// Columns are: filesystem, blocks, used, available, capacity, mountpoint. Indexed from
			// the right, since a filesystem name can contain spaces but the trailing columns can't.
			const line = output.split('\n').find(l => l.trimEnd().endsWith(' /src'))
			const cols = line ? line.trim().split(/\s+/) : []
			if (cols.length < 6) {
				this.watchdogLogger.warn(`Could not parse df output for /src: ${output}`)
				return
			}

			const usedKib = parseInt(cols[cols.length - 4])
			const availableKib = parseInt(cols[cols.length - 3])
			if (isNaN(usedKib) || isNaN(availableKib)) {
				this.watchdogLogger.warn(`Could not parse df sizes for /src: ${output}`)
				return
			}

			this.analytics.reportDiskUsage('src', usedKib * 1024)
			this.analytics.reportDiskFree('src', availableKib * 1024)
		})
	}

	getLastCrash() {
		return this.lastCrash
	}

	async sendMessage(name: string, args?: any[], caller?: Caller) {
		if (QUERY_MESSAGES.has(name)) {
			return this.send(this.queryChild, this.queryCbMap, name, args, caller)
		}
		const bots = this.paused ? null : this.child
		if (name === 'getCallerStats') {
			const results = await Promise.all([
				this.send(bots, this.cbMap, name, args, caller),
				this.send(this.queryChild, this.queryCbMap, name, args, caller)
			]) as (OperationReturnType | null)[]
			// what either process has, while the other is down
			const answered = results.filter(result => result && result.statusCode === 200) as OperationReturnType[]
			return answered.length === 0 ? results[0] : {...answered[0], data: mergeViews(answered.map(result => result.data))}
		}
		if (name === 'getp4tasks') {
			// the bot process lists and redacts the query process's commands with its own
			const running = await Promise.race([
				this.send(this.queryChild, this.queryCbMap, 'getRunningCommands'),
				new Promise<null>(done => setTimeout(() => done(null), RUNNING_COMMANDS_TIMEOUT_MS))
			]) as OperationReturnType | null
			const queryProcessCommands: QueryProcessCommand[] = running && running.statusCode === 200 ? running.data : []
			const fromBots = await this.send(bots, this.cbMap, name, [...(args || []), queryProcessCommands], caller)
			if (!fromBots && queryProcessCommands.length > 0 && Watchdog.isAdmin(args && args[0])) {
				// with the bots stopped Track Change still runs: an admin, never redacted, sees its commands
				return {statusCode: 200, message: 'OK', data: queryProcessCommands
					.filter(command => !command.unstored)
					.map(command => ({cmd: command.cmd, start: command.start}))
					.sort((a, b) => Date.parse(a.start) - Date.parse(b.start))}
			}
			return fromBots
		}
		return this.send(bots, this.cbMap, name, args, caller)
	}

	private static isAdmin(query: any) {
		return !!query && typeof query.tags === 'string' && query.tags.split(',').includes(ADMIN_TAG)
	}

	private send(child: ChildProcess | null, cbMap: Map<number, Function>, name: string, args?: any[], caller?: Caller) {
		return new Promise<Object | null>((done, _fail) => {
			if (child && child.connected) {
				let cbid = this.nextCbId++
				cbMap.set(cbid, done)
				child.send({cbid, name, args, caller})
			}
			else {
				done(null)
			}
		})
	}

	stopBot() {
		if (!this.paused) {
			this.watchdogLogger.info("Pausing bot")
			this.paused = true
		}

		// cancel any timers
		if (this.respawnTimer) {
			clearTimeout(this.respawnTimer)
			this.respawnTimer = null
		}

		// tell the child to shutdown
		if (this.child !== null) {
			this.child.kill('SIGINT')
		}
	}

	startBot() {
		if (this.paused) {
			this.watchdogLogger.info("Unpausing bot")
			this.paused = false
		}

		// cancel any timers
		if (this.respawnTimer) {
			clearTimeout(this.respawnTimer)
			this.respawnTimer = null
		}

		// respawn now
		if (this.child === null) {
			this.respawn(true)
		}
	}

	startServer() {
		// for now, require HTTPS vault settings - eventually have a proper dev
		// setting that can allow local testing without
		
		const protocol = args.noTLS ? 'http' : 'https'
		if (!args.noTLS) {
			try {
				this.watchdogLogger.info('Checking for files in ' + Session.VAULT_PATH)
				fs.readdirSync(Session.VAULT_PATH)
			}
			catch (err) {
				console.log(err)
				this.statusServer.open(args.watchdogPort, 'http').then(() => 
					this.watchdogLogger.warn(`HTTP web server opened on port ${args.watchdogPort}`)
				)
				return
			}
		} 
		else {
			this.statusServer.open(args.watchdogPort, 'http').then(() => 
				this.watchdogLogger.warn(`HTTP web server opened on port ${args.watchdogPort}`)
			)
			return
		}

		const certFiles = {
			key: args.noTLS ? "" : fs.readFileSync(`${Session.VAULT_PATH}/${tlsKeyFilename}`, 'ascii'),
			cert: args.noTLS ? "" : fs.readFileSync('./certs/robomerge.pem', 'ascii')
		}
		// Removed ca: [fs.readFileSync('./certs/thwate.cer')] - JR 10/4

		this.statusServer.open(args.watchdogPort, protocol, certFiles).then(() => 
			this.watchdogLogger.info(`Web server opened on port ${args.watchdogPort}`)
		)
	}

	private childExited() {
		if (!this.child) {
			return
		}
		this.child = null

		// the bots' last status can't say they stopped when the whole process went
		for (const [botname, botStatus] of this.botStatuses) {
			const stopped = {...botStatus, running: false}
			this.botStatuses.set(botname, stopped)
			this.sendToQueryChild({botStatus: stopped})
		}

		// capture crash logs
		this.lastCrash = this.watchdogLogger.getLogTail()

		Watchdog.cancelCallbacks(this.cbMap)
	}

	private static cancelCallbacks(cbMap: Map<number, Function>) {
		for (const cb of cbMap.values()) {
			setTimeout(() => cb(null), 0)
		}
		cbMap.clear()
	}

	private static childOptions(): ForkOptions {
		// prevent passing same debugger port under VSCode (FIXME: shouldn't be necessary due to autoAttachChildProcesses)
		let opts = [...process.execArgv];
		for (let i=0;i<opts.length;++i) {
			if (opts[i].startsWith("--inspect-brk="))
				opts[i] = "--inspect";
		}
		return { stdio: ['pipe', 'pipe', 'pipe', 'ipc'], execArgv: opts }
	}

	// Sentry reports, log lines and replies, from either child
	private onChildMessage(msg: any, cbMap: Map<number, Function>, entryPoint: string) {
		// Capture Sentry information from child process. Should only recieve such a message before it dies
		if (msg.sentry && msg.error) {
			const childErr = new Error(msg.error.message)
			childErr.stack = msg.error.stack
			childErr.name = msg.error.name

			this.watchdogLogger.error(`Watchdog: ${entryPoint} sent error message for Sentry: ${msg.error.message}`)
			Sentry.withScope((scope) => {
				scope.setTag('handled', 'no')
				Sentry.captureException(childErr)
			})

			return
		}

		// Capture log events from child process.
		if (msg.logmsg) {
			this.watchdogLogger.addToTail(msg.logmsg)
			return
		}
		if (msg.logentry) {
			ContextualLogger.store.add(msg.logentry)
			return
		}

		let callback = cbMap.get(msg.cbid)
		if (callback !== undefined) {
			cbMap.delete(msg.cbid)
			if (msg.error)
				this.watchdogLogger.error(msg.error)
			callback(msg.args)
		}
	}

	// spawn the main app
	private spawnEntryPoint() {
		this.lastSpawnStart = process.hrtime()[0]
		this.respawnTimer = null
		if (this.child !== null)
			throw new Error('child is not null')
		const args = process.argv.slice(2);
		this.watchdogLogger.info(`Spawning ${ENTRY_POINT} with args ${args}`)

		// fork the child
		this.child = fork(ENTRY_POINT, args, Watchdog.childOptions())
		this.child.once('close', (code, signal) => {
			this.childExited()
			if (code !== null) {
				this.watchdogLogger.warn(`Child process exited with code=${code}\n${this.lastError}`);
				if (code !== 0) {
					this.respawn()
				}
			}
			else {
				this.watchdogLogger.warn(`Child process exited with signal=${signal}`)
				this.respawn()
			}
		})
		this.child.once('error', err => {
			this.watchdogLogger.printException(err, `Error from ${ENTRY_POINT}`)
			this.childExited()
			this.respawn()
		})
		this.child.on('message', (msg: any) => {
			if (this.child === null)
				return

			if (msg.branchmaps) {
				this.branchmaps = msg.branchmaps
				// a bot that is gone sends no more
				const botnames = new Set(msg.branchmaps.map((branchmap: PublishedBranchmap) => branchmap.botname))
				for (const botname of [...this.botStatuses.keys()]) {
					if (!botnames.has(botname)) {
						this.botStatuses.delete(botname)
					}
				}
				this.sendToQueryChild({branchmaps: msg.branchmaps})
				this.reportUndeliveredExits()
				return
			}
			if (msg.querySettings) {
				this.querySettings = msg.querySettings
				this.sendToQueryChild({querySettings: msg.querySettings})
				return
			}
			if (msg.botStatus) {
				this.botStatuses.set(msg.botStatus.botname, msg.botStatus)
				this.sendToQueryChild({botStatus: msg.botStatus})
				return
			}
			this.onChildMessage(msg, this.cbMap, ENTRY_POINT)
		})
		this.child.stderr!.on('data', (chunk) => {
			this.lastError = chunk.toString();
			process.stderr.write(chunk)
		})
		this.child.stdout!.on('data', (chunk) => {
			process.stdout.write(chunk)
		})
	}

	// The bot process posts it to the alerts channel. While it can't (stopped, starting, crashed), the exits are
	// counted and reported together once it sends its branchmaps, which it does when it's ready.
	private async reportQueryProcessExit(why: string) {
		if (!await this.postAlert(`Track Change process ${why}; restarting it in ${RESPAWN_DELAY} seconds`)) {
			this.undeliveredExits = {count: (this.undeliveredExits ? this.undeliveredExits.count : 0) + 1, why}
		}
	}

	private async reportUndeliveredExits() {
		const undelivered = this.undeliveredExits
		if (!undelivered) {
			return
		}
		this.undeliveredExits = null
		const times = undelivered.count === 1 ? 'once' : `${undelivered.count} times`
		if (!await this.postAlert(`Track Change process exited ${times} while the bots weren't running to report it; the last time it ${undelivered.why}`)) {
			const since = this.undeliveredExits as {count: number, why: string} | null
			this.undeliveredExits = {count: undelivered.count + (since ? since.count : 0), why: since ? since.why : undelivered.why}
		}
	}

	private async postAlert(text: string) {
		const result = await this.sendMessage('queryProcessExited', [text]) as OperationReturnType | null
		return !!result && result.statusCode === 200
	}

	// Runs whether or not the bots do, and comes back by itself: it changes nothing, so there's nothing to check first
	private spawnQueryProcess() {
		this.queryRespawnTimer = null
		const respawnLater = (why: string) => {
			if (!this.shutdown) {
				this.watchdogLogger.warn(`${QUERY_ENTRY_POINT} ${why}; respawning in ${RESPAWN_DELAY} seconds`)
				this.queryRespawnTimer = setTimeout(() => this.spawnQueryProcess(), RESPAWN_DELAY * 1000)
				this.reportQueryProcessExit(why)
			}
		}

		this.watchdogLogger.info(`Spawning ${QUERY_ENTRY_POINT}`)
		let child: ChildProcess
		try {
			child = fork(QUERY_ENTRY_POINT, process.argv.slice(2), Watchdog.childOptions())
			if (!child.stdout || !child.stderr || !child.connected) {
				// what fork gives when the system is out of file handles: no process started, so nothing to kill.
				// The catch reports it, so drop its later spawn error.
				child.on('error', () => {})
				throw new Error('no pipes to the child process')
			}
		}
		catch (err) {
			// thrown here, it would take down the watchdog and the bots with it
			this.watchdogLogger.printException(err, `Could not start ${QUERY_ENTRY_POINT}`)
			respawnLater('did not start')
			return
		}
		this.queryChild = child

		let exited = false
		const onExit = (why: string) => {
			if (exited) {
				return
			}
			exited = true
			this.queryChild = null
			Watchdog.cancelCallbacks(this.queryCbMap)
			respawnLater(why)
		}
		child.once('close', (code, signal) => onExit(code !== null ? `exited with code=${code}` : `exited with signal=${signal}`))
		// a send to a process that has gone can fail more than once
		child.on('error', err => {
			this.watchdogLogger.printException(err, `Error from ${QUERY_ENTRY_POINT}`)
			onExit('failed')
		})
		child.on('message', (msg: any) => {
			if (this.queryChild === child) {
				this.onChildMessage(msg, this.queryCbMap, QUERY_ENTRY_POINT)
			}
		})
		child.stderr.on('data', chunk => process.stderr.write(chunk))
		child.stdout.on('data', chunk => process.stdout.write(chunk))

		if (this.branchmaps) {
			this.sendToQueryChild({branchmaps: this.branchmaps})
		}
		if (this.querySettings) {
			this.sendToQueryChild({querySettings: this.querySettings})
		}
		for (const botStatus of this.botStatuses.values()) {
			this.sendToQueryChild({botStatus})
		}
	}

	private sendToQueryChild(msg: object) {
		if (this.queryChild && this.queryChild.connected) {
			this.queryChild.send(msg)
		}
	}

	respawn(now?: boolean) {
		if (this.shutdown || this.paused) {
			return // shutting down or paused
		}
		if (this.respawnTimer) {
			return // already queued
		}
		if (!AUTO_RESPAWN && !now)
		{
			this.watchdogLogger.info("Not configured to auto respawn")
			return
		}

		// log respawn
		this.watchdogLogger.info('---------------------------------------------------------------------')
		let delay = now ? 0 : RESPAWN_DELAY
		this.watchdogLogger.info(`Respawning in ${delay} seconds`)
		this.respawnTimer = setTimeout(() => this.spawnEntryPoint(), delay * 1000);
	}

	shutDownProcess(sig: NodeJS.Signals) {
		this.watchdogLogger.info(`Watchdog caught ${sig} (will not reboot)`)
		if (this.shutdown) {
			this.watchdogLogger.info("Immediate exit")
			process.exit()
		}

		this.shutdown = true
		this.stopBot()

		if (this.queryRespawnTimer) {
			clearTimeout(this.queryRespawnTimer)
			this.queryRespawnTimer = null
		}
		if (this.queryChild) {
			this.queryChild.kill('SIGINT')
		}

		// close the status server
		if (this.statusServer) {
			this.watchdogLogger.info('Closing Web Status server')
			this.statusServer.close().then(() =>
				this.watchdogLogger.info('Web server closed.')
			)
		}

		if (this.analytics) {
			this.analytics.stop()
		}

		clearTimeout(this.memUsageTimer)

		setTimeout(() => {
			const dump = (x: any) => (x.constructor ? x.constructor.name : x);

			const proc = process as any
			const handles = proc._getActiveHandles()
			if (handles.length !== 0) {
				this.watchdogLogger.info('Active handles: ' + handles.map(dump))
			}

			const requests = proc._getActiveRequests()
			if (requests.length !== 0) {
				this.watchdogLogger.info('Active requests: ' + requests.map(dump))
			}
		}, 3000);
	}

	private analytics!: Analytics

	private respawnTimer: ReturnType<typeof setTimeout> | null = null
	private queryRespawnTimer: ReturnType<typeof setTimeout> | null = null
	private memUsageTimer: ReturnType<typeof setTimeout>
}

const watchdog = new Watchdog
async function onSignal(sig: NodeJS.Signals) {
	const signalLogger = new ContextualLogger('Watchdog Signal')
	await closeSentry(signalLogger)
	watchdog.shutDownProcess(sig)
}

process.on('SIGINT', onSignal)
process.on('SIGTERM', onSignal) // docker stop sends SIGTERM

async function bootstrapWatchdog() {
	try {
		if (configDirIsDepotPath()) {
			const vault = new Vault(Session.VAULT_PATH, watchdogStartupLogger)
			await initializePerforce(watchdogStartupLogger, vault, false)
		}
		await Session.ensureLdapConfig(watchdogStartupLogger)
	}
	catch (err) {
		watchdogStartupLogger.printException(err, 'Failed to load auth config at startup; will retry on first login')
	}
	watchdog.startServer()
}
bootstrapWatchdog()
