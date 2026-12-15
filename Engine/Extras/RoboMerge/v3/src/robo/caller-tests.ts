// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { Analytics } from '../common/analytics'
import { currentCaller, currentScope, makeCaller, p4ProgramArgs, runAsCaller, runAsRoboMerge } from '../common/caller'
import { CallerStats, callerStats, p4CommandName, SHARED_WEB_USER } from '../common/caller-stats'
import { ContextualLogger } from '../common/logger'
import { withoutProgramArgs } from '../common/perforce'
import { GraphBot } from './graphbot'
import { IPC } from './ipc'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('Caller')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}
	const same = (a: any, b: any) => JSON.stringify(a) === JSON.stringify(b)

	// p4 -zprog / -zversion
	assert(same(p4ProgramArgs('v1'), ['-zprog=robomerge', '-zversion=v1']), 'RoboMerge\'s own work keeps the plain values')
	const fred = makeCaller({channel: 'mcp', user: 'fred.bloggs', agent: 'claude-code', op: 'trackChange'})!
	runAsCaller(fred, () => {
		assert(same(p4ProgramArgs('v1'), ['-zprog=robomerge-mcp', '-zversion=v1;op=trackChange;user=fred.bloggs;agent=claude-code']),
			'a request names its channel in -zprog, and op, user and agent in -zversion')
	})
	runAsCaller(makeCaller({channel: 'web', user: 'fred'}), () => {
		assert(same(p4ProgramArgs('v1'), ['-zprog=robomerge-web', '-zversion=v1;user=fred']), 'missing fields are left out')
	})

	// The longest values RoboMerge can send. Tested in Docker (p4d 2022.1 and 2025.1, p4 2022.1 and 2026.1):
	// the p4d log, p4 monitor and the structured log keep -zprog/-zversion whole up to the Linux limit for one
	// argument (131,072 bytes, about 131,060 characters of value), so these are far inside it.
	{
		const longest = makeCaller({channel: 'slack', op: 'o'.repeat(100), user: 'u'.repeat(100), agent: 'a'.repeat(100)})
		runAsCaller(longest, () => {
			const [prog, version] = p4ProgramArgs('v' + 'f'.repeat(40))
			assert(prog.length === 22 && version.length === 260, `longest -zprog/-zversion: ${prog.length} and ${version.length} characters`)
		})
	}

	// makeCaller
	assert(makeCaller({channel: 'core'}) === undefined && makeCaller({}) === undefined, 'only the four channels make a caller')
	assert(makeCaller({channel: 'api', agent: 'x;user=admin y'})!.agent === 'x_user_admin_y',
		'characters that would break -zversion or an Influx tag are replaced')
	assert(makeCaller({channel: 'api', user: 'a'.repeat(100)})!.user!.length === 64, 'fields are cut to 64 characters')
	assert(!('agent' in makeCaller({channel: 'api', agent: ''})!), 'an empty field is left out')

	// the caller follows the request's async work, and only that
	{
		const seen: string[] = []
		await runAsCaller(fred, async () => {
			await new Promise(done => setTimeout(done, 1))
			seen.push(currentCaller() ? 'caller' : 'none')
			await runAsRoboMerge(async () => {
				await new Promise(done => setImmediate(done))
				seen.push(currentCaller() ? 'caller' : 'none')
			})
			seen.push(currentCaller() ? 'caller' : 'none')
		})
		seen.push(currentCaller() ? 'caller' : 'none')
		assert(same(seen, ['caller', 'none', 'caller', 'none']),
			'kept across awaits and timers, cleared by runAsRoboMerge, gone once the request is done: ' + seen.join(','))
	}

	// error text leaves out the caller
	assert(withoutProgramArgs('P4 Error: p4 -zprog=robomerge-mcp -zversion=v1;op=x;user=fred;agent=a -p p:1 -u robo describe 1\n' +
		'Error: Command failed: /usr/bin/p4 -zprog=robomerge-mcp -zversion=v1;op=x;user=fred;agent=a -p p:1 -u robo describe 1') ===
		'P4 Error: p4 -p p:1 -u robo describe 1\nError: Command failed: /usr/bin/p4 -p p:1 -u robo describe 1',
		'-zprog and -zversion are taken out of p4 error text, including Node\'s own copy of the command')

	// p4CommandName
	assert(p4CommandName(['-u', 'robo', '-ztag', '-Mj', 'describe', '-s', '123']) === 'describe', 'skips global options and their values')
	assert(p4CommandName(['-ztag', '-F', '%depotFile%', 'files', '//a/...']) === 'files', 'skips -F and its format')
	assert(p4CommandName(['-u', 'robo']) === 'unknown', 'no command')

	// CallerStats
	{
		let now = 1_000_000_000_000
		const stats = new CallerStats(() => now)
		stats.recordRequest(fred, 100, false, true)
		stats.recordP4(fred, 'describe', 40, false)
		stats.recordP4(fred, 'integrated', 60, true)
		stats.recordP4(undefined, 'changes', 500, false)

		const hour = stats.view(60 * 60 * 1000)
		assert(hour.rows.length === 2 && hour.rows[0].channel === 'core' && hour.rows[1].user === 'fred.bloggs',
			'one row per caller plus core, most p4 time first')
		const row = hour.rows[1]
		assert(row.totals.requests === 1 && row.totals.requestMs === 100 && row.totals.p4Commands === 2 && row.totals.p4Ms === 100
			&& row.totals.p4Failures === 1, 'totals add up')
		assert(row.ops.trackChange.requests === 1 && row.ops.trackChange.p4Commands === 2, 'the op gets the request and its p4 commands')
		assert(row.commands.describe.p4Commands === 1 && row.commands.integrated.p4Failures === 1, 'p4 commands are counted by name')
		assert(row.opCommands.trackChange.describe.p4Commands === 1 && row.opCommands.trackChange.integrated.p4Failures === 1
			&& Object.keys(row.opCommands).length === 1, 'and by the op that ran them')
		assert(hour.rows[0].opCommands[''].changes.p4Ms === 500, 'a command run under no op is listed under \'\'')

		now += 2 * 60 * 60 * 1000
		stats.recordP4(fred, 'describe', 10, false)
		const later = stats.view(60 * 60 * 1000)
		assert(later.rows.length === 1 && later.rows[0].totals.p4Ms === 10, 'the hour window drops what is older')
		assert(stats.view(24 * 60 * 60 * 1000).rows.length === 2 && stats.view(null).rows.length === 2, 'longer windows keep it')
		assert(stats.view(24 * 60 * 60 * 1000).rows.find(r => r.user === 'fred.bloggs')!.opCommands.trackChange.describe.p4Commands === 2,
			'a window over several buckets adds up the per-op commands')
		now += 25 * 60 * 60 * 1000
		stats.recordP4(undefined, 'changes', 1, false)
		const day = stats.view(24 * 60 * 60 * 1000)
		assert(day.rows.length === 1 && day.rows[0].channel === 'core' && (stats as any).buckets.length === 1,
			'nothing older than 24 hours is kept in the buckets')
		assert(day.since === now - now % (5 * 60 * 1000), 'the window starts where its first bucket does')
		assert(stats.view(null).rows.find(r => r.user === 'fred.bloggs')!.totals.p4Commands === 3, 'since start keeps everything')

		const unreported = stats.takeUnreported()
		assert(unreported.length === 2 && stats.takeUnreported().length === 0, 'the export takes what it has not reported yet, once')

		const analytics = new Analytics('__TEST__', 'test', logger)
		analytics.stop()
		const lines = analytics.callerLines(unreported)

		const logged: string[] = []
		const quiet = new Analytics('__TEST__', 'test', {info: (s: string) => logged.push(s), printException: () => {}} as any)
		quiet.stop()
		callerStats.recordP4(fred, 'describe', 1, false)
		quiet.flush()
		assert(!logged.some(s => s.includes('fred.bloggs') || s.includes('event=caller')),
			'an instance that does not post logs its batch, but never the caller lines: ' + logged.join(' | '))
		const totals = lines.find(l => l.includes('event=caller ') && l.includes('user=fred.bloggs'))
		assert(!!totals && totals.includes(',proc=main,channel=mcp,user=fred.bloggs,agent=claude-code,')
			&& totals.endsWith(' requests=1,request_ms=100,request_failures=0,p4_commands=3,p4_ms=110,p4_failures=1'),
			'Influx line for a caller\'s totals: ' + totals)
		assert(lines.some(l => l.includes('channel=core,user=none,agent=none,event=caller ')), 'core is exported with none for user and agent')
		assert(lines.some(l => l.includes('event=caller_op,op=trackChange ')) && lines.some(l => l.includes('event=caller_p4,command=describe ')),
			'per op and per p4 command lines')
		assert(!lines.some(l => /error/i.test(l)), 'no routine line says "error" (Horde fails a step on it)')

		stats.recordRequest(makeCaller({channel: 'api', op: '__proto__'})!, 1, false, false)
		stats.recordP4(makeCaller({channel: 'api', op: 'constructor'}), '__proto__', 1, false)
		assert(({} as any).requests === undefined && ({} as any).p4Commands === undefined, 'an op or command name cannot reach Object.prototype')
		assert(stats.view(null).rows.find(r => r.channel === 'api')!.ops['__proto__'].requests === 1, 'and is counted like any other')
		assert(stats.view(null).rows.find(r => r.channel === 'api')!.opCommands['constructor']['__proto__'].p4Commands === 1,
			'also per op')
	}

	// web requests that ran no p4 (dashboard polling) share one row; p4 is always the user's
	{
		const stats = new CallerStats
		for (const user of ['ann', 'bob', 'cat']) {
			stats.recordRequest(makeCaller({channel: 'web', user, op: 'getBranches'})!, 5, false, false)
		}
		const bobTrack = makeCaller({channel: 'web', user: 'bob', op: 'trackChange'})!
		stats.recordRequest(bobTrack, 900, false, true)
		stats.recordP4(bobTrack, 'describe', 700, false)
		stats.recordRequest(makeCaller({channel: 'mcp', user: 'ann', agent: 'claude-code', op: 'getBranches'})!, 5, false, false)
		stats.recordRequest(makeCaller({channel: 'web', user: 'dan', op: 'pause', write: true})!, 5, false, false)
		stats.recordRequest(makeCaller({channel: 'web', op: 'preview'})!, 50, false, true)
		stats.recordRequest(makeCaller({channel: 'web', op: 'preview'})!, 5, false, false)
		const rows = stats.view(null).rows
		const shared = rows.find(r => r.channel === 'web' && r.user === SHARED_WEB_USER)!
		assert(!!shared && shared.totals.requests === 3 && shared.ops.getBranches.requests === 3 && Object.keys(shared.ops).length === 1,
			'reads from every signed-in web user that ran no p4 land in the one shared row, and nothing else does')
		const bob = rows.find(r => r.channel === 'web' && r.user === 'bob')!
		assert(bob.totals.requests === 1 && bob.totals.p4Commands === 1 && !bob.ops.getBranches, 'a web request that ran p4 is the user\'s own')
		assert(!rows.some(r => r.channel === 'web' && (r.user === 'ann' || r.user === 'cat')), 'users who only polled have no row')
		assert(rows.find(r => r.channel === 'web' && r.user === 'dan')!.ops.pause.requests === 1, 'an action is the user\'s own even with no p4')
		assert(rows.find(r => r.channel === 'web' && r.user === '')!.totals.requests === 2, 'requests from people not signed in have their own row')
		assert(rows.some(r => r.channel === 'mcp' && r.user === 'ann' && r.totals.requests === 1), 'other channels keep every request per caller')
		assert(makeCaller({channel: 'web', user: '*'})!.user !== SHARED_WEB_USER, 'no real user can be the shared row')
	}

	// GraphBot: a queued request's merge runs as whoever queued it; the bots and tick loop start as RoboMerge
	{
		const seen: any[] = []
		const node = {
			queuedRequests: [] as any[],
			hasQueuedUnblocks: false,
			async processQueuedChange() { seen.push(currentCaller()); return {} },
			removeQueuedRequest(r: any) { this.queuedRequests.splice(this.queuedRequests.indexOf(r), 1) },
			persistQueuedChanges() {}
		}
		node.queuedRequests.push({cl: 1, who: 'fred.bloggs', timestamp: 1, caller: fred}, {cl: 2, who: 'old', timestamp: 2})
		const graphBot = Object.assign(Object.create(GraphBot.prototype), {
			_runningBots: true, _shutdownCb: null, branchGraph: {botname: 'TEST', branches: [{bot: node}]},
			dispatchedRequests: new Set, requestsByUser: new Map, runningRequests: new Set
		})
		const started: Map<any, Promise<any>> = runAsCaller(makeCaller({channel: 'web', user: 'someone.else'}), () => graphBot.dispatchQueuedRequests())
		await Promise.all([...started.values()])
		assert(seen.length === 2 && same(seen[0], fred) && seen[1] === undefined,
			'the requester\'s caller, or none for a request saved before callers were (not the dispatcher\'s)')

		const atStart: any[] = []
		const starting = Object.assign(Object.create(GraphBot.prototype), {
			waitTime: 1, shuttingDown: false, tickLoopRunning: false, autoUpdater: null, botLogger: {debug() {}},
			botlist: [{isRunning: false, fullNameForLogging: 'TEST', start() { atStart.push(currentCaller()) }}],
			dispatchQueuedRequests() { atStart.push(currentCaller()) },
			async runTickLoop() { atStart.push(currentCaller()) }
		})
		await runAsCaller(fred, () => starting.startBotsAsync())
		assert(atStart.length === 3 && atStart.every(c => c === undefined), 'a Restart request does not make the bots run as its caller')
	}

	// IPC.handle runs each message as its caller and counts it
	{
		const ipc = new IPC({graphBots: new Map(), VERSION_STRING: 'test', getBranchGraph: () => null} as any)
		const before = callerStats.view(null).rows.find(r => r.channel === 'api' && r.user === 'ipc.tester')
		const seenInside: any[] = []
		const original = (ipc as any).dispatch.bind(ipc)
		;(ipc as any).dispatch = (msg: any) => {
			seenInside.push(currentCaller())
			return original(msg)
		}
		await ipc.handle({name: 'getBackoutRestoreLog', caller: {channel: 'api', user: 'ipc.tester', agent: 'curl'}})
		await ipc.handle({name: 'doNodeOp', args: ['NOBOT', 'NONODE', 'reconsider', {who: 'ipc.tester'}], caller: {channel: 'slack'}})
		await ipc.handle({name: 'getBackoutRestoreLog'})
		assert(same(seenInside[0], {channel: 'api', user: 'ipc.tester', agent: 'curl', op: 'getBackoutRestoreLog'}), 'the message\'s caller and op')
		assert(same(seenInside[1], {channel: 'slack', user: 'ipc.tester', op: 'reconsider'}),
			'a node op is named by its operation; a Slack action\'s user comes from the query')
		assert(seenInside[2] === undefined, 'a message with no caller runs as RoboMerge')
		const after = callerStats.view(null).rows.find(r => r.channel === 'api' && r.user === 'ipc.tester')!
		assert(after.totals.requests === (before ? before.totals.requests : 0) + 1, 'the request is counted')
		const slack = callerStats.view(null).rows.find(r => r.channel === 'slack' && r.user === 'ipc.tester')!
		assert(slack.totals.requestFailures >= 1, 'a failed request is counted as a failure')

		await ipc.handle({name: 'doEdgeOp', args: ['NOBOT', 'NONODE', 'NOEDGE', 'made_up_op', {}], caller: {channel: 'web', user: 'ipc.tester'}})
		assert(seenInside[3].op === 'unknown', 'an operation doOperation does not run is counted as unknown')

		await ipc.handle({name: 'getBackoutRestoreLog', caller: {channel: 'mcp', user: 'ipc.tester', op: 'get_branches'}})
		await ipc.handle({name: 'doNodeOp', args: ['NOBOT', 'NONODE', 'pause', {}], caller: {channel: 'mcp', user: 'ipc.tester', op: 'node_op'}})
		assert(seenInside[4].op === 'get_branches', 'an MCP tool names the op')
		assert(seenInside[5].op === 'node_op.pause', 'a node op under a tool is named by both')
		assert(!callerStats.view(null).rows.some(r => r.channel === 'web' && r.user === 'ipc.tester'),
			'a web request that ran no p4 goes in the shared web row')

		// as if the request had run a p4 command (_execP4 counts them on the scope)
		;(ipc as any).dispatch = (msg: any) => {
			++currentScope()!.p4Commands
			return original(msg)
		}
		await ipc.handle({name: 'getBackoutRestoreLog', caller: {channel: 'web', user: 'ipc.tester'}})
		assert(callerStats.view(null).rows.find(r => r.channel === 'web' && r.user === 'ipc.tester')!.totals.requests === 1,
			'a web request that ran p4 is counted as the user\'s')
		;(ipc as any).dispatch = original

		assert((await ipc.handle({name: 'getCallerStats', args: ['bogus']})).statusCode === 400, 'an unknown window is refused')
		assert((await ipc.handle({name: 'getCallerStats', args: ['constructor']})).statusCode === 400, 'including an Object property name')
		const day = await ipc.handle({name: 'getCallerStats', args: ['24h']})
		assert(day.statusCode === 200 && Array.isArray(day.data.rows), 'a known window')
	}

	logger.info(`Caller: ${assertions - fails}/${assertions} passed`)
	return fails
}
