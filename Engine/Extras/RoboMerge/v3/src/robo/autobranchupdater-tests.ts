// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as fs from 'fs'
import * as os from 'os'
import * as path from 'path'
import { ContextualLogger } from '../common/logger'
import { PerforceContext } from '../common/perforce'
import { SharedAnswer } from '../common/shared-answer'
import { AutoBranchUpdater, branchmapHeads } from './autobranchupdater'
import { GraphBot } from './graphbot'
import { RoboArgs } from './roboargs'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('AutoBranchUpdater')

	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, name: string, got: unknown) => {
		if (!cond) {
			logger.error(`"${name}" failed: ${colors.error(JSON.stringify(got))}`)
			++fails
		}
		++assertions
	}

	// ---------------- SharedAnswer ----------------
	{
		let now = 0
		let queries = 0
		let value = 100
		const shared = new SharedAnswer(async () => { ++queries; return value }, () => now)
		assert(shared.latest === null, 'no latest before the first answer', shared.latest)

		const [a, b] = await Promise.all([shared.get(30000), shared.get(30000)])
		assert(a === 100 && b === 100 && queries === 1 && shared.latest === 100, 'callers asking at once share one query', {a, b, queries})

		now = 29999
		value = 101
		assert(await shared.get(30000) === 100 && queries === 1, 'an answer younger than maxAgeMs is reused', queries)

		now = 30000
		assert(await shared.get(30000) === 101 && queries === 2, 'an older answer is asked for again', queries)

		const failing = new SharedAnswer<number>(async () => { ++queries; throw new Error('p4 down') }, () => now)
		const first = await failing.get(30000).then(() => 'resolved', () => 'rejected')
		const second = await failing.get(30000).then(() => 'resolved', () => 'rejected')
		assert(first === 'rejected' && second === 'rejected' && queries === 4, 'a failed query is not reused', {first, second, queries})
	}

	// ---------------- branchmapHeads ----------------
	{
		let asked = ''
		const p4 = {
			async fstat(_ws: any, path: string) {
				asked = path
				return [
					{ depotFile: '//bs/A.branchmap.json', headChange: '105', headAction: 'edit' },
					{ depotFile: '//bs/gone.branchmap.json', headChange: '90', headAction: 'delete' },
					{ depotFile: '//bs/moved.branchmap.json', headChange: '91', headAction: 'move/delete' },
				]
			}
		} as any as PerforceContext
		const heads = await branchmapHeads(p4, '//bs')
		assert(asked === '//bs/*.branchmap.json' && heads.get('a.branchmap.json') === 105 && heads.size === 1,
			'one fstat gives every branchmap head by lower-case name, leaving out deleted ones', {asked, heads: [...heads]})
	}

	// ---------------- each bot syncs its own file only when its head is newer ----------------
	{
		const heads = new Map([['a.branchmap.json', 100], ['b.branchmap.json', 90]])
		let headQueries = 0
		let now = 0
		const reloads: string[] = []
		const syncs: string[] = []

		const savedConfig = AutoBranchUpdater.config
		AutoBranchUpdater.config = { rootPath: '//bs', workspace: { directory: '.', name: 'test' }, devMode: false }
		AutoBranchUpdater.branchmapHeads = new SharedAnswer(async () => { ++headQueries; return new Map(heads) }, () => now)

		// what a sync of the file at head gets: a CL, or nothing when we already had head
		const syncResults = new Map<string, () => Promise<any[]>>()
		const haveCls = new Map<string, number>()
		const makeUpdater = (filename: string, lastCl: number) => {
			const updater: any = Object.create(AutoBranchUpdater.prototype)
			updater.filePath = `//bs/${filename}`
			updater.workspace = { directory: '.', name: 'test' }
			updater.graphBot = { filename, branchGraph: { config: { checkIntervalSecs: 30 } } }
			updater.lastCl = lastCl
			updater.prevLastCl = lastCl
			updater.abuLogger = logger
			updater.p4 = {
				async sync(_ws: any, path: string) {
					syncs.push(path)
					return syncResults.get(filename)!()
				},
				async latestChange(path: string, workspace?: any) {
					// a have revision only means something in the branchmap workspace
					if (!workspace || workspace.name !== 'test') {
						throw new Error(`P4 Error: no have list for ${path} without the branchmap workspace`)
					}
					return { change: haveCls.get(path)! }
				},
			}
			updater._tryReloadBranchDefs = async () => { reloads.push(filename) }
			return updater as AutoBranchUpdater
		}
		const a = makeUpdater('A.branchmap.json', 100)
		const b = makeUpdater('b.branchmap.json', 100)
		const tickBoth = async () => {
			await b.tick()
			await a.tick()
		}

		await tickBoth()
		assert(headQueries === 1 && syncs.length === 0 && a.pendingCl === null, 'unchanged heads cost one query for all bots and no syncs',
			{headQueries, syncs, pending: a.pendingCl})

		// e.g. dev mode with the file open for add: not in the depot, so nothing to sync
		const notInDepot = makeUpdater('new.branchmap.json', 100)
		const notInDepotTick = await notInDepot.tick()
		assert(notInDepotTick === true && syncs.length === 0 && notInDepot.pendingCl === null, 'a branchmap missing from the heads is left alone',
			{notInDepotTick, syncs})

		// a's branchmap is submitted; another lands before a syncs, so a records the CL it synced
		heads.set('a.branchmap.json', 105)
		syncResults.set('A.branchmap.json', async () => [{ depotFile: '//bs/A.branchmap.json', change: '106' }])
		now = 31000
		await b.tick()
		assert(a.pendingCl === 105 && b.pendingCl === null, 'the heads another bot fetched show a pending branchmap', {a: a.pendingCl, b: b.pendingCl})
		await a.tick()
		assert(headQueries === 2 && syncs.join() === '//bs/A.branchmap.json' && a.lastCl === 106 && b.lastCl === 100
			&& reloads.join() === 'A.branchmap.json' && a.pendingCl === null,
			'a newer head syncs the file at head and records the CL synced', {headQueries, syncs, a: a.lastCl, reloads, pending: a.pendingCl})

		now = 62000
		await tickBoth()
		assert(syncs.length === 1, 'once loaded, a file is not synced again', syncs)

		// a reload to retry lowers lastCl: we already have head, so the have revision's CL is recorded
		a.lastCl = 100
		syncResults.set('A.branchmap.json', async () => { throw new Error('P4 Error: //bs/A.branchmap.json - file(s) up-to-date.') })
		haveCls.set('//bs/A.branchmap.json#have', 106)
		await a.tick()
		assert(syncs.length === 2 && a.lastCl === 106 && reloads.length === 2, 'a retry with head already synced reloads at the have CL',
			{syncs, a: a.lastCl, reloads})

		// p4 can also report up-to-date as no records
		a.lastCl = 100
		syncResults.set('A.branchmap.json', async () => [])
		await a.tick()
		assert(syncs.length === 3 && a.lastCl === 106 && reloads.length === 3, 'a sync with no records reloads at the have CL',
			{syncs, a: a.lastCl, reloads})
		syncResults.set('A.branchmap.json', async () => { throw new Error('P4 Error: //bs/A.branchmap.json - file(s) up-to-date.') })

		a.forceUpdate()
		assert(a.pendingCl === 105, 'forceUpdate shows as pending', a.pendingCl)
		await a.tick()
		assert(syncs.length === 4 && a.lastCl === 106 && reloads.length === 4, 'forceUpdate reloads', {syncs, a: a.lastCl, reloads})

		// syncing fails: the tick fails, lastCl stays, and the next tick tries again
		heads.set('b.branchmap.json', 110)
		now = 93000
		syncResults.set('b.branchmap.json', async () => { throw new Error('P4 Error: connect failed') })
		const failedTick = await b.tick()
		assert(failedTick === false && b.lastCl === 100 && b.pendingCl === 110, 'a failed sync leaves the branchmap pending', {failedTick, b: b.lastCl})
		syncResults.set('b.branchmap.json', async () => [{ depotFile: '//bs/b.branchmap.json', change: '110' }])
		await b.tick()
		assert(b.lastCl === 110 && reloads.join().endsWith('b.branchmap.json'), 'the next tick syncs it', {b: b.lastCl, reloads})

		// the heads query fails: the tick fails without syncing
		now = 124000
		AutoBranchUpdater.branchmapHeads = new SharedAnswer<Map<string, number>>(async () => { throw new Error('p4 down') }, () => now)
		const syncsBefore = syncs.length
		const headsFailedTick = await a.tick()
		assert(headsFailedTick === false && syncs.length === syncsBefore, 'a failed heads query fails the tick without a sync', {headsFailedTick, syncs})

		AutoBranchUpdater.branchmapHeads = null
		AutoBranchUpdater.config = savedConfig
	}

	// ---------------- a branchmap whose graph won't build ----------------
	{
		const botname = 'loopbot'
		const loopText = JSON.stringify({
			slackChannel: 'C1',
			branches: [
				{ name: 'A', rootPath: '//Test/A/...', flowsTo: ['B'], forceFlowTo: ['B'] },
				{ name: 'B', rootPath: '//Test/B/...', flowsTo: ['A'], forceFlowTo: ['A'] },
			]
		})
		const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'robo-abu-'))
		const savedConfig = AutoBranchUpdater.config
		const savedArgs = RoboArgs.args
		const savedDataDirectory = GraphBot.dataDirectory
		const hadDefaultServer = PerforceContext.servers.has('default')
		try {
			fs.writeFileSync(path.join(dir, `${botname}.branchmap.json`), loopText)
			RoboArgs.Init({vault: '/nonexistent-vault-for-tests', devMode: true} as any)   // devMode keeps alerts off Slack
			AutoBranchUpdater.config = { rootPath: '', workspace: { directory: dir, name: 'test' }, devMode: true }

			// reload: refused before the bot is stopped
			let stops = 0
			const graphBot = {
				filename: `${botname}.branchmap.json`,
				branchGraph: { botname },
				getSlackMessages: () => null,
				ensureStopping: () => { ++stops; return true },
				pendingMigrationsIn: async () => ({ refuse: [], retry: [] }),
			}
			const errors: string[] = []
			const updater: any = Object.create(AutoBranchUpdater.prototype)
			Object.assign(updater, { graphBot, workspace: { directory: dir },
				abuLogger: Object.assign(Object.create(logger), { error: (msg: string) => { errors.push(msg) } }),
				lastCl: 2, prevLastCl: 1, filePath: `//x/${botname}.branchmap.json` })
			await updater._tryReloadBranchDefs()
			assert(stops === 0 && errors.some(msg => msg.indexOf('forced flow loop') >= 0),
				'a reload whose graph would not build is refused before the bot stops', {stops, errors})

			// a failed sync once the bot is stopping: the old bots run again and the change is retried
			const okText = JSON.stringify({ slackChannel: 'C1', branches: [{ name: 'A', rootPath: '//Test/A/...' }] })
			fs.writeFileSync(path.join(dir, `${botname}.branchmap.json`), okText)
			let cancels = 0
			let reinits = 0
			Object.assign(graphBot, {
				ensureStopping: () => { ++stops; return false },
				cancelReload: async () => { ++cancels },
				reinitFromBranchGraphsObject: async () => { ++reinits },
			})
			updater.p4 = { sync: async () => { throw new Error('P4 Error: connect failed') } }
			Object.assign(updater, { lastCl: 3, prevLastCl: 2 })
			await updater._tryReloadBranchDefs()
			for (let wait = 0; wait < 5 && cancels === 0; ++wait) {
				await new Promise(resolve => setImmediate(resolve))
			}
			assert(stops === 1 && cancels === 1 && reinits === 0 && updater.lastCl === 2,
				'a reload whose sync fails restarts the old bots and is retried', {stops, cancels, reinits, lastCl: updater.lastCl})

			// cancelReload clears the reload, so Restart and later reloads are accepted again
			for (const state of [{ lastError: 'crashed' }, { shuttingDown: true }]) {
				const stopped: any = Object.create(GraphBot.prototype)
				Object.assign(stopped, { reloadPending: true, tickLoopDone: Promise.resolve(), botLogger: logger,
					waitForQueuedRequests: async () => {}, branchGraph: { botname, branches: [], config: { checkIntervalSecs: 30 } }, ...state })
				await stopped.cancelReload()
				assert(stopped.reloadPending === false && !stopped.isRunningBots() && stopped.ensureStopping() === false,
					'cancelReload clears the reload and starts no bots that should stay stopped', state)
			}

			// startup: halts, as a branchmap that fails validation does
			fs.writeFileSync(path.join(dir, `${botname}.branchmap.json`), loopText)
			GraphBot.dataDirectory = dir
			if (!hadDefaultServer) {
				PerforceContext.servers.set('default', {} as any)
			}
			const startup = await GraphBot.CreateAsync(botname, {} as any, '').then(() => 'started', (err: Error) => String(err))
			assert(startup.indexOf('forced flow loop') >= 0, 'a branchmap whose graph would not build halts startup', startup)
		}
		finally {
			if (!hadDefaultServer) {
				PerforceContext.servers.delete('default')
			}
			GraphBot.dataDirectory = savedDataDirectory
			if (savedArgs) {
				RoboArgs.Init(savedArgs)
			}
			AutoBranchUpdater.config = savedConfig
			fs.rmSync(dir, { recursive: true, force: true })
		}
	}

	if (fails > 0) {
		logger.error(`AutoBranchUpdater: ${fails} failure(s) of ${assertions} assertion(s)`)
	}
	else {
		logger.info(`AutoBranchUpdater: ${assertions} assertion(s) passed`)
	}
	return fails
}
