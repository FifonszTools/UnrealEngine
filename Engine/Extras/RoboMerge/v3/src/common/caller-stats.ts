// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { Caller } from './caller'

// What each caller costs the service: the bot-process requests it made and the p4 commands they ran.
// RoboMerge's own work is counted too, as channel 'core', so a caller's share of the p4 load can be read off.

// Can't be a real user: makeCaller replaces '*'
export const SHARED_WEB_USER = '*'

const BUCKET_MS = 5 * 60 * 1000
const KEEP_MS = 24 * 60 * 60 * 1000

export interface Counts {
	requests: number
	requestMs: number
	requestFailures: number
	p4Commands: number
	p4Ms: number
	p4Failures: number
}

export interface CallerRow {
	channel: string
	user: string
	agent: string
	totals: Counts
	ops: {[op: string]: Counts}
	commands: {[command: string]: Counts}
	// the p4 commands each op ran; '' holds those run under no op
	opCommands: {[op: string]: {[command: string]: Counts}}
	lastSeen: number
}

type Rows = Map<string, CallerRow>

function newCounts(): Counts {
	return {requests: 0, requestMs: 0, requestFailures: 0, p4Commands: 0, p4Ms: 0, p4Failures: 0}
}

function addCounts(into: Counts, from: Counts) {
	into.requests += from.requests
	into.requestMs += from.requestMs
	into.requestFailures += from.requestFailures
	into.p4Commands += from.p4Commands
	into.p4Ms += from.p4Ms
	into.p4Failures += from.p4Failures
}

function newRow(channel: string, user: string, agent: string): CallerRow {
	// no prototype: op and command names come from outside (e.g. "__proto__")
	return {channel, user, agent, totals: newCounts(), ops: Object.create(null), commands: Object.create(null),
		opCommands: Object.create(null), lastSeen: 0}
}

const keyOf = (channel: string, user: string, agent: string) => `${channel}\n${user}\n${agent}`

function rowFor(rows: Rows, caller: Caller | undefined): CallerRow {
	const channel = caller ? caller.channel : 'core'
	const user = (caller && caller.user) || ''
	const agent = (caller && caller.agent) || ''
	const key = keyOf(channel, user, agent)
	let row = rows.get(key)
	if (!row) {
		row = newRow(channel, user, agent)
		rows.set(key, row)
	}
	return row
}

function entryFor(entries: {[name: string]: Counts}, name: string) {
	return entries[name] || (entries[name] = newCounts())
}

function opCommandsFor(row: CallerRow, op: string) {
	return row.opCommands[op] || (row.opCommands[op] = Object.create(null) as {[command: string]: Counts})
}

function mergeRows(into: Rows, from: Rows) {
	for (const [key, row] of from) {
		let target = into.get(key)
		if (!target) {
			target = newRow(row.channel, row.user, row.agent)
			into.set(key, target)
		}
		addCounts(target.totals, row.totals)
		for (const op in row.ops) {
			addCounts(entryFor(target.ops, op), row.ops[op])
		}
		for (const command in row.commands) {
			addCounts(entryFor(target.commands, command), row.commands[command])
		}
		for (const op in row.opCommands) {
			const commands = row.opCommands[op]
			for (const command in commands) {
				addCounts(entryFor(opCommandsFor(target, op), command), commands[command])
			}
		}
		target.lastSeen = Math.max(target.lastSeen, row.lastSeen)
	}
}

export interface CallerView {
	since: number
	now: number
	rows: CallerRow[]
}

// Busiest first
function sortedRows(rows: Rows) {
	return [...rows.values()].sort((a, b) => b.totals.p4Ms - a.totals.p4Ms || b.totals.requests - a.totals.requests)
}

// One view of what several processes recorded over the same window
export function mergeViews(views: CallerView[]): CallerView {
	const rows: Rows = new Map
	for (const view of views) {
		mergeRows(rows, new Map(view.rows.map(row => [keyOf(row.channel, row.user, row.agent), row])))
	}
	return {since: Math.min(...views.map(view => view.since)), now: Math.max(...views.map(view => view.now)), rows: sortedRows(rows)}
}

export class CallerStats {
	readonly startTime: number

	constructor(private now: () => number = Date.now) {
		this.startTime = now()
	}

	// A signed-in user's web read that ran no p4 commands, e.g. the dashboard polling, is counted in one row for
	// all users (user SHARED_WEB_USER), so what is kept doesn't grow with how many people have RoboMerge open.
	// Actions (non-GET routes) and reads that ran p4 stay the user's own.
	recordRequest(caller: Caller, ms: number, failed: boolean, ranP4: boolean) {
		const delta = newCounts()
		delta.requests = 1
		delta.requestMs = ms
		delta.requestFailures = failed ? 1 : 0
		const shared = caller.channel === 'web' && caller.user && !caller.write && !ranP4
		this.add(shared ? {channel: 'web', user: SHARED_WEB_USER} : caller, delta, null, caller.op)
	}

	// coreOp: what RoboMerge's own work was doing, for a command no caller ran
	recordP4(caller: Caller | undefined, command: string, ms: number, failed: boolean, coreOp?: string) {
		const delta = newCounts()
		delta.p4Commands = 1
		delta.p4Ms = ms
		delta.p4Failures = failed ? 1 : 0
		this.add(caller, delta, command, caller ? caller.op : coreOp)
	}

	// Rows for the last windowMs, widened to whole 5-minute buckets, or since the process started
	view(windowMs: number | null): CallerView {
		const now = this.now()
		let rows: Rows
		let since = this.startTime
		if (windowMs === null) {
			rows = this.sinceStart
		}
		else {
			rows = new Map
			const included = this.buckets.filter(bucket => bucket.start + BUCKET_MS > now - windowMs)
			for (const bucket of included) {
				mergeRows(rows, bucket.rows)
			}
			since = Math.max(since, included.length > 0 ? included[0].start : now - windowMs)
		}
		const sorted = [...rows.values()].sort((a, b) => b.totals.p4Ms - a.totals.p4Ms || b.totals.requests - a.totals.requests)
		return {since, now, rows: sorted}
	}

	// What was recorded since the last call, for the Influx export
	takeUnreported(): CallerRow[] {
		const rows = [...this.unreported.values()]
		this.unreported = new Map
		return rows
	}

	private add(caller: Caller | undefined, delta: Counts, command: string | null, op: string | undefined) {
		const now = this.now()
		for (const rows of [this.currentBucket(now), this.sinceStart, this.unreported]) {
			const row = rowFor(rows, caller)
			addCounts(row.totals, delta)
			if (op) {
				addCounts(entryFor(row.ops, op), delta)
			}
			if (command) {
				addCounts(entryFor(row.commands, command), delta)
				addCounts(entryFor(opCommandsFor(row, op || ''), command), delta)
			}
			row.lastSeen = now
		}
	}

	private currentBucket(now: number): Rows {
		const start = now - now % BUCKET_MS
		const last = this.buckets[this.buckets.length - 1]
		if (last && last.start === start) {
			return last.rows
		}
		const bucket = {start, rows: new Map as Rows}
		this.buckets.push(bucket)
		while (this.buckets.length > 0 && this.buckets[0].start + BUCKET_MS <= now - KEEP_MS) {
			this.buckets.shift()
		}
		return bucket.rows
	}

	private buckets: {start: number, rows: Rows}[] = []
	private sinceStart: Rows = new Map
	private unreported: Rows = new Map
}

export const callerStats = new CallerStats

// The p4 command a p4 argument list runs, skipping the global options in front of it
const GLOBAL_OPTIONS_WITH_VALUE = new Set(['-c', '-C', '-d', '-H', '-L', '-p', '-P', '-Q', '-r', '-u', '-x', '-F'])
export function p4CommandName(args: string[]): string {
	for (let index = 0; index < args.length; ++index) {
		const arg = args[index]
		if (GLOBAL_OPTIONS_WITH_VALUE.has(arg)) {
			++index
		}
		else if (!arg.startsWith('-')) {
			return arg
		}
	}
	return 'unknown'
}
