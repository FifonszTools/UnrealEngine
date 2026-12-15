// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as fs from 'fs'
import { makeCaller } from '../common/caller'

// An admin's timeout on an agent: RoboServer refuses its Bearer-token requests (api and mcp) with a 429 until it runs
// out. The browser UI is never refused. agent '' covers any agent of the user, since an agent picks its own name;
// user '' covers that agent whoever runs it. Both are patterns for the whole name, ignoring case: * is any run of
// characters, ? any one, like the caller activity table's filters. Other characters are cleaned the way a caller's
// are, so they match what the table shows. A timeout never covers every agent of every user.
export interface CallerTimeout {
	user: string
	agent: string
	until: string | null // ISO time; null is permanent
	reason: string
	by: string
	at: string
}

export interface CallerTimeoutRequest {
	user: string
	agent: string
	minutes: number | null // null is permanent
	reason: string
}

const sameName = (a: string, b: string) => a.toLowerCase() === b.toLowerCase()
const sameTarget = (a: {user: string, agent: string}, b: {user: string, agent: string}) => sameName(a.user, b.user) && sameName(a.agent, b.agent)

function cleanNames(user: unknown, agent: unknown) {
	const caller = makeCaller({channel: 'api', user, agent})!
	return {user: caller.user || '', agent: caller.agent || ''}
}

// As makeCaller cleans a name, keeping * and ?. One spelling per pattern, so the same target is never stored
// twice: runs of * become one, and a lone * is '' (any name).
function cleanPattern(value: unknown) {
	if (typeof value !== 'string') {
		return ''
	}
	const pattern = value.trim().replace(/[^A-Za-z0-9._@*?-]/g, '_').replace(/\*+/g, '*').slice(0, 64)
	return pattern === '*' ? '' : pattern
}

function cleanPatterns(user: unknown, agent: unknown) {
	return {user: cleanPattern(user), agent: cleanPattern(agent)}
}

// A blank, or only * and ? with a * among them (?* is every name that isn't blank)
const coversEveryName = (pattern: string) => pattern === '' || (/^[*?]+$/.test(pattern) && pattern.includes('*'))

// '' matches any name. Walks both strings once, going back only to the last *, so no pattern can make it slow.
// Case is ignored.
export function patternMatches(pattern: string, name: string) {
	if (!pattern) {
		return true
	}
	const p = pattern.toLowerCase(), n = name.toLowerCase()
	let pi = 0, ni = 0, star = -1, starNi = 0
	while (ni < n.length) {
		if (pi < p.length && (p[pi] === '?' || p[pi] === n[ni])) {
			++pi
			++ni
		}
		else if (pi < p.length && p[pi] === '*') {
			star = pi++
			starNi = ni
		}
		else if (star >= 0) {
			pi = star + 1
			ni = ++starNi
		}
		else {
			return false
		}
	}
	while (pi < p.length && p[pi] === '*') {
		++pi
	}
	return pi === p.length
}

// Why a change was refused, with the HTTP status to send
export interface TimeoutError {
	statusCode: number
	message: string
}

// forSlack puts the names in code spans, so a * in a pattern is not read as bold
export function describeTarget(target: {user: string, agent: string}, forSlack = false) {
	const name = (value: string) => forSlack ? '`' + value + '`' : value
	return !target.user ? `agent ${name(target.agent)} (any user)`
		: target.agent ? `${name(target.user)} (agent ${name(target.agent)})` : `${name(target.user)} (any agent)`
}

const isActive = (timeout: CallerTimeout, now: number) => timeout.until === null || Date.parse(timeout.until) > now

// The timeout that refuses this request, if any: the permanent one, else the one that runs longest
export function activeTimeout(timeouts: CallerTimeout[], user: string | undefined, agent: string | undefined, now: number) {
	const names = cleanNames(user, agent)
	if (!names.user) {
		return undefined
	}
	let found: CallerTimeout | undefined
	for (const timeout of timeouts) {
		if (isActive(timeout, now) && patternMatches(timeout.user, names.user) && patternMatches(timeout.agent, names.agent)) {
			if (!found || timeout.until === null || (found.until !== null && Date.parse(timeout.until) > Date.parse(found.until))) {
				found = timeout
			}
		}
	}
	return found
}

export interface CallerTimeoutBackend {
	load(): Promise<CallerTimeout[]>
	save(timeouts: CallerTimeout[]): Promise<void>
}

// Mongo when RoboMerge has it, else a file in the persistence directory
export function mongoBackend(): CallerTimeoutBackend {
	const CallerTimeoutsModel = require('./models/callertimeouts')
	return {
		load: async () => {
			const record = await CallerTimeoutsModel.findOne({name: 'all'}).lean()
			return record ? record.timeouts : []
		},
		save: async timeouts => {
			await CallerTimeoutsModel.updateOne({name: 'all'}, {timeouts}, {upsert: true})
		}
	}
}

export function fileBackend(path: string): CallerTimeoutBackend {
	return {
		load: async () => fs.existsSync(path) ? JSON.parse(await fs.promises.readFile(path, 'utf8')) : [],
		save: async timeouts => {
			await fs.promises.writeFile(path + '.save', JSON.stringify(timeouts, null, '\t'))
			await fs.promises.rename(path + '.save', path)
		}
	}
}

export class CallerTimeouts {
	private timeouts: CallerTimeout[] = []
	private backend: CallerTimeoutBackend | null = null
	// saves run one at a time, in the order they were asked for
	private saving: Promise<unknown> = Promise.resolve()

	get loaded() {
		return this.backend !== null
	}

	async load(backend: CallerTimeoutBackend) {
		const now = Date.now()
		const loaded = await backend.load()
		if (!Array.isArray(loaded)) {
			throw new Error(`the saved timeouts are not a list but ${loaded === null ? 'null' : typeof loaded}`)
		}
		this.timeouts = loaded.filter(timeout => isActive(timeout, now))
		this.backend = backend
	}

	list(now = Date.now()) {
		return this.timeouts.filter(timeout => isActive(timeout, now))
	}

	find(user: string, agent: string, now = Date.now()) {
		const names = cleanPatterns(user, agent)
		return this.list(now).find(timeout => sameTarget(timeout, names))
	}

	// Replaces any timeout on the same user and agent. Returns the timeout set, or why not.
	async set(request: CallerTimeoutRequest, by: string, now = Date.now()): Promise<CallerTimeout | TimeoutError> {
		const names = cleanPatterns(request.user, request.agent)
		if (coversEveryName(names.user) && coversEveryName(names.agent)) {
			return {statusCode: 400, message: 'A user or an agent is needed: a timeout cannot cover every agent of every user'}
		}
		const minutes = request.minutes
		if (minutes !== null && !(typeof minutes === 'number' && minutes > 0 && isFinite(new Date(now + minutes * 60 * 1000).getTime()))) {
			return {statusCode: 400, message: 'The duration must be a number of minutes above 0 that ends at a real date, or permanent'}
		}
		const timeout: CallerTimeout = {
			...names,
			until: minutes === null ? null : new Date(now + minutes * 60 * 1000).toISOString(),
			reason: typeof request.reason === 'string' ? request.reason.trim() : '',
			by,
			at: new Date(now).toISOString()
		}
		return await this.change(current => [...current.filter(other => !sameTarget(other, timeout)), timeout], now) || timeout
	}

	// Returns the timeout lifted, or why not
	async lift(user: string, agent: string, now = Date.now()): Promise<CallerTimeout | TimeoutError> {
		const names = cleanPatterns(user, agent)
		let lifted: CallerTimeout | undefined
		const error = await this.change(current => {
			lifted = current.find(other => sameTarget(other, names))
			return lifted ? current.filter(other => other !== lifted) : {statusCode: 404, message: 'No such timeout'}
		}, now)
		return error || lifted!
	}

	// Changes run one after another, each on the list the one before saved. The list only changes once it is
	// saved, so a failed save leaves it as it was.
	private change(update: (current: CallerTimeout[]) => CallerTimeout[] | TimeoutError, now: number): Promise<TimeoutError | null> {
		const backend = this.backend
		if (!backend) {
			return Promise.resolve({statusCode: 503, message: 'Timeouts have not loaded yet'})
		}
		const changed = this.saving.then(async () => {
			const timeouts = update(this.list(now))
			if (!Array.isArray(timeouts)) {
				return timeouts
			}
			await backend.save(timeouts)
			this.timeouts = timeouts
			return null
		})
		this.saving = changed.catch(() => {})
		return changed.catch(err => ({statusCode: 500, message: `Could not save the timeouts: ${err}`}))
	}
}

export const callerTimeouts = new CallerTimeouts
