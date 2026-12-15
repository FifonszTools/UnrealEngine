// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as fs from 'fs'
import * as os from 'os'
import * as path from 'path'
import { ContextualLogger } from '../common/logger'
import { activeTimeout, CallerTimeout, CallerTimeoutBackend, CallerTimeouts, callerTimeouts, fileBackend } from './caller-timeouts'
import { IPC } from './ipc'
import { RoboArgs } from './roboargs'
import { __forgetCallerTimeoutsForTest, __secureAppForTest } from './roboserver'
import { Session } from './session'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('CallerTimeouts')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}

	const lifted = (result: object) => !('statusCode' in result)
	const now = Date.parse('2026-11-10T12:00:00Z')
	const later = (minutes: number) => new Date(now + minutes * 60 * 1000).toISOString()
	const timeout = (user: string, agent: string, until: string | null): CallerTimeout => ({user, agent, until, reason: '', by: 'admin', at: later(0)})

	// which requests a timeout refuses
	{
		const list = [timeout('fred.bloggs', 'claude-code', later(30))]
		assert(activeTimeout(list, 'Fred.Bloggs', 'Claude-Code', now) === list[0], 'user and agent match whatever their case')
		assert(!activeTimeout(list, 'fred.bloggs', 'other-agent', now), 'another agent of the same user is not refused')
		assert(!activeTimeout(list, 'fred.bloggs', undefined, now), 'nor is the user with no agent name')
		assert(!activeTimeout(list, 'jane', 'claude-code', now), 'nor is another user\'s agent of the same name')
		assert(!activeTimeout(list, 'fred.bloggs', 'claude-code', now + 31 * 60 * 1000), 'a timeout that has run out refuses nothing')
		assert(!activeTimeout(list, undefined, 'claude-code', now), 'a request with no user is never refused')

		const anyUser = [timeout('', 'crawler', later(30))]
		assert(!!activeTimeout(anyUser, 'fred', 'Crawler', now) && !!activeTimeout(anyUser, 'jane', 'crawler', now),
			'with no user, the agent is refused whoever runs it')
		assert(!activeTimeout(anyUser, 'fred', 'claude-code', now) && !activeTimeout(anyUser, 'fred', undefined, now),
			'and other agents are not')

		const anyAgent = [timeout('fred.bloggs', '', later(30))]
		assert(!!activeTimeout(anyAgent, 'fred.bloggs', 'renamed-agent', now) && !!activeTimeout(anyAgent, 'fred.bloggs', undefined, now),
			'with no agent, every agent of the user is refused, named or not')

		assert(!!activeTimeout([timeout('fred_bloggs', 'my_agent', later(5))], 'fred bloggs', 'my agent', now),
			'names are cleaned the way the caller activity table shows them')

		const patterns = [timeout('', 'claude*', later(30))]
		assert(!!activeTimeout(patterns, 'fred', 'claude-code', now) && !!activeTimeout(patterns, 'jane', 'Claude-Desktop', now) &&
			!!activeTimeout(patterns, 'fred', 'claude', now), '* in an agent pattern is any run of characters, case ignored')
		assert(!activeTimeout(patterns, 'fred', 'myclaude-code', now), 'a pattern covers the whole name, not part of it')
		assert(!!activeTimeout([timeout('*.contractor', 'bot?', later(5))], 'ann.contractor', 'bot7', now) &&
			!activeTimeout([timeout('*.contractor', 'bot?', later(5))], 'ann.contractor', 'bot77', now), 'user patterns work too, and ? is one character')
		assert(!activeTimeout([timeout('a.b', '', later(5))], 'axb', 'x', now), 'a dot is only a dot')
		const started = Date.now()
		assert(!activeTimeout([timeout('', '*a*a*a*a*a*a*a*a*a*a*b', later(5))], 'fred', 'a'.repeat(64), now) && Date.now() - started < 100,
			'a pattern with many * still matches quickly against a long near miss')

		const several = [timeout('fred', 'a', later(5)), timeout('fred', '', later(60)), timeout('fred', 'a', later(10))]
		assert(activeTimeout(several, 'fred', 'a', now) === several[1], 'the timeout that runs longest is the one reported')
		const farOff = [timeout('fred', 'a', new Date(Date.UTC(10000, 0)).toISOString()), timeout('fred', '', later(60))]
		assert(activeTimeout(farOff, 'fred', 'a', now) === farOff[0], 'times are compared as times, past the year 9999 too')
		several.push(timeout('fred', 'a', null))
		assert(activeTimeout(several, 'fred', 'a', now) === several[3], 'a permanent timeout beats any other')
	}

	// setting, replacing and lifting, and how they are saved
	{
		let saved: CallerTimeout[] | null = null
		let failSaves = false
		const memory = (initial: CallerTimeout[]): CallerTimeoutBackend => ({
			load: async () => initial,
			save: async list => {
				await new Promise(done => setTimeout(done, 1))
				if (failSaves) {
					throw new Error('disk full')
				}
				saved = list
			}
		})

		const store = new CallerTimeouts
		const notLoaded = await store.set({user: 'fred', agent: '', minutes: 5, reason: ''}, 'admin', now)
		assert('statusCode' in notLoaded && notLoaded.statusCode === 503 && !store.loaded, 'nothing can be set before the timeouts load')

		let loadError = ''
		await store.load({load: async () => null as any, save: async () => {}}).catch(err => loadError = String(err))
		assert(/not a list/.test(loadError) && !store.loaded, 'saved timeouts that are not a list fail the load')
		await store.load(memory([timeout('gone', '', '2000-01-01T00:00:00.000Z'), timeout('kept', '', null)]))
		assert(store.list(Date.parse('1999-01-01')).map(t => t.user).join() === 'kept', 'timeouts that ran out while RoboMerge was down are dropped on load')

		for (const [minutes, why] of [[0, 'zero'], [-5, 'negative'], [NaN, 'not a number'], ['10' as any, 'a string'], [1e12, 'past the last date there is']] as [number, string][]) {
			const refused = await store.set({user: 'fred', agent: '', minutes, reason: ''}, 'admin', now)
			assert('statusCode' in refused && refused.statusCode === 400, `a duration that is ${why} is refused`)
		}
		const nobody = await store.set({user: '  ', agent: ' ', minutes: 5, reason: ''}, 'admin', now)
		assert('statusCode' in nobody && nobody.statusCode === 400, 'a timeout needs a user or an agent')
		for (const [user, agent] of [['*', '**'], ['?*', ''], ['*?', '*'], ['', '?*']]) {
			const everyone = await store.set({user, agent, minutes: 5, reason: ''}, 'admin', now)
			assert('statusCode' in everyone && everyone.statusCode === 400, `nor can patterns that cover every agent of every user: "${user}" "${agent}"`)
		}
		assert(saved === null, 'nothing is saved for a refused change')
		const kept = await store.set({user: '', agent: ' claude* ', minutes: 5, reason: ''}, 'admin', now)
		assert(!('statusCode' in kept) && kept.agent === 'claude*' && lifted(await store.lift('', 'Claude**', now)),
			'a pattern is kept trimmed, and lifted by the same pattern, however its * are written')

		const set = await store.set({user: 'Fred', agent: 'bot', minutes: 90, reason: ' hammering trackChange '}, 'the.admin', now)
		assert(!('statusCode' in set) && set.until === later(90) && set.reason === 'hammering trackChange' && set.by === 'the.admin',
			`a timeout runs for its minutes, with its reason trimmed and who set it: ${JSON.stringify(set)}`)
		assert(saved!.map(t => t.user).sort().join() === 'Fred,kept', `what is saved is the whole list: ${JSON.stringify(saved)}`)

		await store.set({user: 'fred', agent: 'BOT', minutes: null, reason: ''}, 'admin', now)
		assert(store.list(now).filter(t => t.user.toLowerCase() === 'fred').length === 1 && store.find('fred', 'bot', now)!.until === null,
			'setting the same user and agent again replaces the timeout, here with a permanent one')

		// two changes at once both land, in order
		await Promise.all([
			store.set({user: 'ann', agent: '', minutes: 5, reason: ''}, 'admin', now),
			store.set({user: 'bob', agent: '', minutes: 5, reason: ''}, 'admin', now)
		])
		assert(['ann', 'bob'].every(user => saved!.some(t => t.user === user)), `changes made together are all saved: ${JSON.stringify(saved)}`)

		await store.set({user: '*', agent: 'bot', minutes: 5, reason: ''}, 'admin', now)
		await store.set({user: '', agent: 'bot', minutes: 10, reason: ''}, 'admin', now)
		assert(store.list(now).filter(t => t.agent === 'bot').length === 1 && store.find('**', 'bot', now)!.user === '',
			'* and a blank are the same target, so the second replaces the first')
		assert(lifted(await store.lift('', 'bot', now)), 'and one lift clears it')

		const cleaned = await store.set({user: 'fred bloggs', agent: 'x'.repeat(70) + '*', minutes: 5, reason: ''}, 'admin', now)
		assert(!('statusCode' in cleaned) && cleaned.user === 'fred_bloggs' && cleaned.agent === 'x'.repeat(64) &&
			!!activeTimeout([cleaned], 'fred bloggs', 'x'.repeat(70), now),
			`patterns are cleaned and cut to 64 like request names, so they still match them: ${JSON.stringify(cleaned)}`)
		assert(lifted(await store.lift('fred bloggs', 'x'.repeat(70) + '*', now)), 'and lifted with the name as typed')
		const padded = await store.set({user: 'fred', agent: 'claude' + '*'.repeat(70) + '-bot', minutes: 5, reason: ''}, 'admin', now)
		assert(!('statusCode' in padded) && padded.agent === 'claude*-bot', `runs of * are merged before the cut, so the end of a pattern is kept: ${JSON.stringify(padded)}`)

		const agentOnly = await store.set({user: '', agent: 'crawler', minutes: 5, reason: ''}, 'admin', now)
		assert(!('statusCode' in agentOnly) && agentOnly.user === '' && store.find('', 'crawler', now) === agentOnly,
			'an agent can be timed out for every user')
		assert(lifted(await store.lift('', 'crawler', now)), 'and lifted again')

		const missing = await store.lift('nobody', '', now)
		assert('statusCode' in missing && missing.statusCode === 404, 'lifting a timeout that is not there says so')
		const ann = await store.lift('ANN', '', now)
		assert(!('statusCode' in ann) && ann.user === 'ann' && !store.find('ann', '', now), 'a lifted timeout is gone, and lift says which it was')
		assert(!saved!.some(t => t.user === 'ann'), 'and gone from what is saved')

		failSaves = true
		const before = JSON.stringify(store.list(now))
		const failed = await store.lift('bob', '', now)
		assert('statusCode' in failed && failed.statusCode === 500 && /disk full/.test(failed.message), 'a save that fails is reported')
		assert(JSON.stringify(store.list(now)) === before, 'and the list is left as it was')
		failSaves = false
		assert(lifted(await store.lift('bob', '', now)), 'a later change still goes through')
	}

	// the file a RoboMerge without Mongo keeps them in
	{
		const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'caller-timeouts-'))
		const file = path.join(dir, 'caller-timeouts.json')
		try {
			const first = new CallerTimeouts
			await first.load(fileBackend(file))
			assert(first.list().length === 0, 'no file is no timeouts')
			await first.set({user: 'fred', agent: 'bot', minutes: null, reason: 'loops'}, 'admin')
			const second = new CallerTimeouts
			await second.load(fileBackend(file))
			assert(second.find('fred', 'bot')?.reason === 'loops', 'a timeout survives a restart')
			assert(!fs.existsSync(file + '.save'), 'no temporary file is left behind')
		}
		finally {
			fs.rmSync(dir, {recursive: true, force: true})
		}
	}

	// the bot process's side: what the admin routes send
	{
		const savedArgs = RoboArgs.args
		RoboArgs.Init({vault: '/nonexistent-vault-for-tests'} as any)
		const ipc = new IPC({graphBots: new Map(), VERSION_STRING: 'test'} as any)
		const notLoaded = await ipc.handle({name: 'getCallerTimeouts'})
		assert(callerTimeouts.loaded || notLoaded.statusCode === 503, 'until they load, the web process is told to ask again')

		await callerTimeouts.load({load: async () => [], save: async () => {}})
		const set = await ipc.handle({name: 'setCallerTimeout', args: [{user: 'fred', agent: '', minutes: 10, reason: ''}, 'the.admin']})
		assert(set.statusCode === 200 && set.data.length === 1 && set.data[0].by === 'the.admin', `setting returns the new list: ${JSON.stringify(set)}`)
		const bad = await ipc.handle({name: 'setCallerTimeout', args: [{user: '', agent: '', minutes: 10, reason: ''}, 'the.admin']})
		assert(bad.statusCode === 400, 'a bad timeout is a 400')
		const lifted = await ipc.handle({name: 'liftCallerTimeout', args: ['fred', '', 'the.admin']})
		assert(lifted.statusCode === 200 && lifted.data.length === 0, 'lifting returns the new list')
		const missing = await ipc.handle({name: 'liftCallerTimeout', args: ['fred', '', 'the.admin']})
		assert(missing.statusCode === 404, 'lifting one that is not there is a 404')
		if (savedArgs) {
			RoboArgs.Init(savedArgs)
		}
	}

	// the web process's side: which requests are refused
	{
		const cookie = `auth=${Session.authDataToToken({user: 'fred', displayName: 'Fred', tags: new Set(['fte', 'admin'])}, 'okta')}`
		let timeouts: CallerTimeout[] = [timeout('fred', 'looper', new Date(Date.now() + 10 * 60 * 1000).toISOString())]
		const sent: {msg: string, args?: any[]}[] = []
		const stub = (msg: string, args?: any[]) => {
			sent.push({msg, args})
			if (msg === 'getCallerTimeouts') {
				return {statusCode: 200, message: 'OK', data: timeouts}
			}
			if (msg === 'liftCallerTimeout') {
				timeouts = []
				return {statusCode: 200, message: 'OK', data: timeouts}
			}
			// as when the bot process isn't running, which getBranches answers by itself
			return msg === 'getBranches' ? null : {statusCode: 200, message: 'OK', data: {}}
		}
		const looper = {'x-robomerge-agent': 'looper'}
		__forgetCallerTimeoutsForTest()

		const refused = await __secureAppForTest(cookie, stub, undefined, '', looper).asAgent().getBranches()
		const retryAfter = refused.headers && refused.headers.find((h: [string, string]) => h[0] === 'Retry-After')
		assert(refused.statusCode === 429 && !!retryAfter && Number(retryAfter[1]) > 590 && Number(retryAfter[1]) <= 600,
			`a timed-out agent gets a 429 saying when to come back: ${JSON.stringify(refused)}`)
		assert(/fred \(agent looper\)/.test(refused.message) && /browser still work/.test(refused.message), `the 429 says who and why: ${refused.message}`)
		assert(!sent.some(s => s.msg === 'getBranches'), 'the refused request never reaches the bot process')

		const fetches = () => sent.filter(s => s.msg === 'getCallerTimeouts').length
		await __secureAppForTest(cookie, stub, undefined, '', looper).asAgent().getBranches()
		assert(fetches() === 1, 'the timeouts are fetched once, not per request')

		const browser = await __secureAppForTest(cookie, stub, undefined, '', looper).getBranches()
		assert(!browser || browser.statusCode !== 429, 'the same user in a browser is not refused')
		const otherAgent = await __secureAppForTest(cookie, stub, undefined, '', {'x-robomerge-agent': 'helper'}).asAgent().getBranches()
		assert(!otherAgent || otherAgent.statusCode !== 429, 'nor is another of their agents')

		await __secureAppForTest(cookie, stub, 'https://robomerge.test/api/admin/caller-timeouts/lift?user=fred&agent=looper').liftCallerTimeout()
		const afterLift = await __secureAppForTest(cookie, stub, undefined, '', looper).asAgent().getBranches()
		assert(!afterLift || afterLift.statusCode !== 429, 'once lifted, the agent gets through straight away')
		assert(fetches() === 1, 'the lift\'s answer replaced the cached list')

		const fromAgent = await __secureAppForTest(cookie, stub, 'https://robomerge.test/api/admin/caller-timeouts/lift?user=fred&agent=x').asAgent().liftCallerTimeout()
		const setFromAgent = await __secureAppForTest(cookie, stub, 'https://robomerge.test/api/admin/caller-timeouts?user=bob&minutes=5').asAgent().setCallerTimeout()
		assert(fromAgent.statusCode === 403 && setFromAgent.statusCode === 403, "an agent, even an admin's, cannot change timeouts")

		sent.length = 0
		await __secureAppForTest(cookie, stub,
			'https://robomerge.test/api/admin/caller-timeouts?user=fred&agent=&permanent=true&minutes=5&reason=why').setCallerTimeout()
		const setArgs = sent.find(s => s.msg === 'setCallerTimeout')!.args!
		assert(JSON.stringify(setArgs) === '[{"user":"fred","agent":"","minutes":null,"reason":"why"},"fred"]',
			`the set route sends the request and who made it: ${JSON.stringify(setArgs)}`)

		// while the bot process can't answer, nothing is refused and it asks again next time
		__forgetCallerTimeoutsForTest()
		const down = (msg: string) => msg === 'getCallerTimeouts' ? null : stub(msg)
		const whileDown = await __secureAppForTest(cookie, down, undefined, '', looper).asAgent().getBranches()
		assert(!whileDown || whileDown.statusCode !== 429, 'with no answer from the bot process, the request goes ahead')
		const throws = (msg: string) => { if (msg === 'getCallerTimeouts') throw new Error('no IPC yet'); return stub(msg) }
		const whileThrowing = await __secureAppForTest(cookie, throws, undefined, '', looper).asAgent().getBranches()
		assert(!whileThrowing || whileThrowing.statusCode !== 429, 'nor when asking it throws')
		timeouts = [{...timeout('fred', '', null), reason: 'scraping'}]
		const back = await __secureAppForTest(cookie, stub, undefined, '', looper).asAgent().getBranches()
		assert(back.statusCode === 429, 'once the bot process answers, the timeouts it has are enforced')
		assert(!back.headers.some((h: [string, string]) => h[0] === 'Retry-After') && /until further notice: scraping\./.test(back.message),
			`a permanent timeout gives no Retry-After, and says why: ${JSON.stringify(back)}`)
		__forgetCallerTimeoutsForTest()
	}

	logger.info(`Caller timeout tests: ${assertions - fails}/${assertions} passed`)
	return fails
}
