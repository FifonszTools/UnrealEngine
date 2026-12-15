// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { AsyncLocalStorage } from 'async_hooks'

// How a request reached RoboMerge: 'web' is the signed-in UI (auth cookie), 'api' a REST route called with an
// Okta Bearer token, 'mcp' a tool call on POST /mcp, 'slack' a Slack button or form.
export type CallerChannel = 'web' | 'api' | 'mcp' | 'slack'

// Who RoboMerge is doing work for. user is the signed-in user; agent is the name a programmatic client gives
// itself, not checked, so only for attribution; op is what was asked for.
export interface Caller {
	channel: CallerChannel
	user?: string
	agent?: string
	op?: string
	write?: boolean // the web route changes something (not a GET)
}

const CHANNELS: ReadonlySet<string> = new Set<CallerChannel>(['web', 'api', 'mcp', 'slack'])
const MAX_FIELD_LENGTH = 64

// Caller fields go into p4 -zversion and Influx tags: keep them to characters neither has to escape
function cleanField(value: unknown): string | undefined {
	if (typeof value !== 'string') {
		return undefined
	}
	const cleaned = value.replace(/[^A-Za-z0-9._@-]/g, '_').slice(0, MAX_FIELD_LENGTH)
	return cleaned || undefined
}

// Also checks a caller that crossed IPC
export function makeCaller(fields: {channel?: unknown, user?: unknown, agent?: unknown, op?: unknown, write?: unknown}): Caller | undefined {
	if (typeof fields.channel !== 'string' || !CHANNELS.has(fields.channel)) {
		return undefined
	}
	const caller: Caller = {channel: fields.channel as CallerChannel}
	const user = cleanField(fields.user)
	const agent = cleanField(fields.agent)
	const op = cleanField(fields.op)
	if (user) {
		caller.user = user
	}
	if (agent) {
		caller.agent = agent
	}
	if (op) {
		caller.op = op
	}
	if (fields.write === true) {
		caller.write = true
	}
	return caller
}

// The caller of the request the running code is serving, or none for RoboMerge's own work. Only these set it:
// IPC.handle for each message (clearing it for a message with no caller), GraphBot.dispatchQueuedRequests for a
// queued request's merge, and the places that clear it so RoboMerge's own work never runs as a caller:
// GraphBot.startBotsAsync (bots and their tick loop) and Settings._writeSettingsFile (the P4 backup).
// Work a request starts carries its caller, timers included, and some lazy setup it triggers is charged to it,
// e.g. the shared `p4 users` listing or an edge workspace's first use after a restart.
const scopeStorage = new AsyncLocalStorage<CallerScope | undefined>()

// The work done for one caller: PerforceContext._execP4 counts the p4 commands it starts
export class CallerScope {
	p4Commands = 0
	constructor(readonly caller: Caller) {}
}

export function currentScope(): CallerScope | undefined {
	return scopeStorage.getStore()
}

export function currentCaller(): Caller | undefined {
	const scope = scopeStorage.getStore()
	return scope && scope.caller
}

export function runInScope<T>(scope: CallerScope, fn: () => T): T {
	return scopeStorage.run(scope, fn)
}

export function runAsCaller<T>(caller: Caller | undefined, fn: () => T): T {
	return scopeStorage.run(caller && new CallerScope(caller), fn)
}

export function runAsRoboMerge<T>(fn: () => T): T {
	return scopeStorage.run(undefined, () => coreOpStorage.run(undefined, fn))
}

// What RoboMerge's own work is doing (e.g. 'nodePoll'), so analytics can put its p4 commands down to it. The
// innermost name wins, and work started under a name keeps it, except where runAsRoboMerge clears it (e.g. the
// bots a branchmap reload restarts). For analytics only: it never reaches p4, and a caller's work ignores it.
const coreOpStorage = new AsyncLocalStorage<string | undefined>()

export function runAsCoreOp<T>(op: string, fn: () => T): T {
	return coreOpStorage.run(op, fn)
}

export function currentCoreOp(): string | undefined {
	return coreOpStorage.getStore()
}

// -zprog and -zversion for a p4 command. RoboMerge's own work keeps the plain values it always sent.
export function p4ProgramArgs(version: string): string[] {
	const caller = currentCaller()
	if (!caller) {
		return ['-zprog=robomerge', '-zversion=' + version]
	}
	const fields = [version]
	for (const key of ['op', 'user', 'agent'] as const) {
		if (caller[key]) {
			fields.push(`${key}=${caller[key]}`)
		}
	}
	return ['-zprog=robomerge-' + caller.channel, '-zversion=' + fields.join(';')]
}
