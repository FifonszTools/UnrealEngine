// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ChildProcess, spawn } from 'child_process'
import * as path from 'path'
import { createInterface } from 'readline'
import { ContextualLogger } from './logger'

// Long-lived p4 connections, each held by a helper process (p4-connection-helper.cc, built on the P4 C++ API).
// A command spawning p4 pays for connecting and logging in every time (~45 ms in AWS); a held connection doesn't.
// The helper gives the stdout, stderr and exit status the p4 CLI would, so callers handle the result as usual.
// Only read-only commands come here: when the pool can't run one (every helper busy at its size, a helper that won't
// start, output it can't pass on, a dropped connection) the caller runs the p4 CLI instead, and running a read twice
// is harmless.
//
// The pool grows to what's asked of it, up to its size: a command finding no helper free starts one if there's room
// and takes the first to come free or start. It shrinks by retiring each helper after RETIRE_AFTER_COMMANDS commands
// (commands go to the least recently used helper, so every one gets there) and by closing one left unused for
// IDLE_CLOSE_MS, down to IDLE_FLOOR_FRACTION of its size. A retiring helper is replaced only when every other is busy.

const READ_COMMANDS = new Set([
	'branches', 'changes', 'clients', 'depots', 'describe', 'dirs', 'files', 'filelog', 'fstat', 'groups', 'integrated',
	'opened', 'print', 'protects', 'sizes', 'streams', 'users', 'where'
])
// spec commands, which only read with -o (stream takes it as -ov)
const SPEC_COMMANDS = new Set(['branch', 'change', 'client', 'depot', 'group', 'server', 'stream'])

// Whether a command (and its arguments, without global options) only reads, so the pool may run it
export function isReadOnly(args: string[]): boolean {
	const [command, ...rest] = args
	const flags = rest.filter(arg => arg.startsWith('-'))
	if (READ_COMMANDS.has(command)) {
		return true
	}
	if (SPEC_COMMANDS.has(command)) {
		return flags.some(flag => /^-o[a-z]*$/.test(flag)) && !flags.some(flag => flag === '-i' || flag === '-d')
	}
	switch (command) {
	case 'resolve':
		// -n previews, -N lists what's left: nothing else (-a*, -t, ...) may come with them
		return flags.some(flag => flag === '-n' || flag === '-N') && flags.every(flag => /^(-n|-N|-c\d*)$/.test(flag))
	case 'integrate':
		return flags.includes('-n')
	case 'diff':
		// -s* only lists files; plain diff prints the diffs through a callback the helper doesn't take
		return flags.length > 0 && flags.every(flag => /^-s[a-z]$/.test(flag))
	}
	return false
}

// Separates a request's fields: no request may contain it, a line break, or a NUL (the helper reads C strings)
export const REQUEST_SEPARATOR = '\x1f'
export const unsendable = (text: string) => /[\0\x1f\r\n]/.test(text)

export type OutputMode = 'j' | 'z' | 't' // -ztag -Mj, -ztag, plain

export interface PooledResult {
	stdout: string
	stderr: string
	exitCode: number
}

export interface PoolServer {
	address?: string // as for p4 -p; none for P4PORT
	user?: string
}

export interface PoolRequest {
	mode: OutputMode
	prog: string     // -zprog and -zversion: sent with each command, which the server records
	version: string
	args: string[]   // the command and its arguments, no global options
	client?: string
	cwd?: string
}

type HelperReply = {exit: number, stdout: string, stderr: string} | {fallback: string}

interface Helper {
	child: ChildProcess
	ready: boolean
	busy: boolean
	commands: number
	retire: boolean   // close once its command finishes
	nextId: number
	pending: Map<number, (reply: HelperReply) => void>
	stopReason: string | null // why the pool stopped it, if it did
	idleTimer: NodeJS.Timeout | null // closes it if still unused
}

interface ConnectionSet {
	server: PoolServer
	helpers: Helper[] // least recently used first
	waiting: ((helper: Helper | null) => void)[] // commands waiting for a helper, oldest first; null: run with the CLI
	failedAtSize: number | null // a helper that couldn't start stops more starting until the size changes
}

const poolLogger = new ContextualLogger('P4ConnectionPool')
const RETIRE_AFTER_COMMANDS = 50
const IDLE_CLOSE_MS = 10 * 60 * 1000
const IDLE_FLOOR_FRACTION = 0.05
const STDERR_KEPT = 4000

export class P4ConnectionPool {
	// size: most helpers per server and user, 0 for none; a change of size, or turning it off and on, lets helpers
	// start again after one couldn't. helper: the program and leading arguments that start a helper (tests run a
	// stand-in).
	constructor(private readonly size: () => number, private readonly helper: string[] = [HELPER],
		private readonly retireAfter = RETIRE_AFTER_COMMANDS, private readonly idleCloseMs = IDLE_CLOSE_MS) {
	}

	isOn() {
		return this.size() > 0
	}

	// Null when the caller should run the p4 CLI instead. timeoutMs: give up on a command with no answer by then.
	async run(logger: ContextualLogger, server: PoolServer, request: PoolRequest, timeoutMs?: number): Promise<PooledResult | null> {
		const size = this.size()
		if (size <= 0) {
			this.closeIdle()
			return null
		}
		const set = this.setFor(server)
		this.closeIdleOver(set, size)
		let helper: Helper | null = this.freeHelper(set) || null
		if (helper) {
			this.take(helper)
		}
		else {
			if (set.failedAtSize === size || set.helpers.length >= size) {
				return null
			}
			const started = Date.now()
			helper = await this.waitForHelper(set, size, timeoutMs)
			if (!helper) {
				return null
			}
			if (timeoutMs) {
				timeoutMs -= Date.now() - started
				if (timeoutMs <= 0) {
					// no time left to run it: the helper goes to the next command, unless it's to retire or over the size
					helper.busy = false
					if (helper.retire || set.helpers.length > this.size()) {
						this.close(set, helper)
					}
					else {
						this.release(set, helper)
					}
					return null
				}
			}
		}

		let reply: HelperReply
		try {
			reply = await this.send(helper, request, timeoutMs)
		}
		finally {
			helper.busy = false
			const index = set.helpers.indexOf(helper)
			if (index < 0 || helper.stopReason) {
				// it stopped, or is stopping: nothing more goes to it
				this.close(set, helper)
			}
			else if (++helper.commands >= this.retireAfter || helper.retire || set.helpers.length > this.size()) {
				this.close(set, helper)
				// replaced only when every other is busy: one still starting will soon be free
				const size = this.size()
				if (size > 0 && set.failedAtSize !== size && set.helpers.length < size && set.helpers.every(h => h.busy)) {
					this.startHelper(set, size)
				}
			}
			else {
				// to the back of the queue: commands go to the least recently used
				set.helpers.splice(index, 1)
				set.helpers.push(helper)
				this.release(set, helper)
			}
		}

		if ('fallback' in reply) {
			logger.info(`p4 ${request.args[0]} ran with the p4 CLI: the pooled connection reported ${reply.fallback}`)
			return null
		}
		return {stdout: reply.stdout, stderr: reply.stderr, exitCode: reply.exit}
	}

	// Every helper retires (now, or when its command finishes): e.g. once the login ticket is renewed. One still
	// starting stays: it connects on its first command, so with the new ticket.
	retireAll() {
		for (const set of this.sets.values()) {
			for (const helper of [...set.helpers]) {
				if (helper.busy) {
					helper.retire = true
				}
				else if (helper.ready) {
					this.close(set, helper)
				}
			}
		}
	}

	private setFor(server: PoolServer) {
		const key = `${server.address || ''}\n${server.user || ''}`
		let set = this.sets.get(key)
		if (!set) {
			set = {server, helpers: [], waiting: [], failedAtSize: null}
			this.sets.set(key, set)
		}
		return set
	}

	private freeHelper(set: ConnectionSet) {
		return set.helpers.find(h => h.ready && !h.busy && !h.stopReason && !h.retire)
	}

	// Starts a helper and gives the command the first one to come free or start: null if none starts, none does
	// by timeoutMs, or the pool is turned off
	private waitForHelper(set: ConnectionSet, size: number, timeoutMs?: number) {
		return new Promise<Helper | null>(resolve => {
			const timer = timeoutMs ? setTimeout(() => {
				const index = set.waiting.indexOf(waiter)
				if (index >= 0) {
					set.waiting.splice(index, 1)
				}
				resolve(null)
			}, timeoutMs) : null
			const waiter = (helper: Helper | null) => {
				if (timer) {
					clearTimeout(timer)
				}
				resolve(helper)
			}
			set.waiting.push(waiter)
			this.startHelper(set, size)
		})
	}

	private take(helper: Helper) {
		helper.busy = true
		if (helper.idleTimer) {
			clearTimeout(helper.idleTimer)
			helper.idleTimer = null
		}
	}

	// A helper that has started or finished a command goes to the command waiting longest; with none waiting, it
	// closes if still unused after idleCloseMs
	private release(set: ConnectionSet, helper: Helper) {
		const waiter = set.waiting.shift()
		if (waiter) {
			this.take(helper)
			waiter(helper)
			return
		}
		this.closeWhenIdle(set, helper)
	}

	// The set keeps IDLE_FLOOR_FRACTION of the size open for the next burst: a helper held for that checks again
	// after another idleCloseMs, in case the size has gone down
	private closeWhenIdle(set: ConnectionSet, helper: Helper) {
		helper.idleTimer = setTimeout(() => {
			helper.idleTimer = null
			if (helper.busy) {
				return
			}
			if (set.helpers.length > Math.ceil(this.size() * IDLE_FLOOR_FRACTION)) {
				this.close(set, helper)
			}
			else {
				this.closeWhenIdle(set, helper)
			}
		}, this.idleCloseMs)
		helper.idleTimer.unref()
	}

	// Lowering the size closes the free helpers over it; busy ones close when their command finishes
	private closeIdleOver(set: ConnectionSet, size: number) {
		for (const helper of [...set.helpers]) {
			if (set.helpers.length <= size) {
				return
			}
			if (helper.ready && !helper.busy) {
				this.close(set, helper)
			}
		}
	}

	// No helper starts at this size: the waiting commands run with the CLI
	private failWaiting(set: ConnectionSet, size: number) {
		set.failedAtSize = size
		for (const waiter of set.waiting.splice(0)) {
			waiter(null)
		}
	}

	private startHelper(set: ConnectionSet, size: number) {
		const args = this.helper.slice(1)
		if (set.server.address) {
			args.push('--port', set.server.address)
		}
		if (set.server.user) {
			args.push('--user', set.server.user)
		}
		let child: ChildProcess
		try {
			child = spawn(this.helper[0], args, {stdio: ['pipe', 'pipe', 'pipe']})
		}
		catch (err) {
			this.failWaiting(set, size)
			poolLogger.warn(`p4 connection helper for ${set.server.address || 'P4PORT'} didn't start (${err}), so p4 commands run with the p4 CLI`)
			return
		}
		const helper: Helper = {child, ready: false, busy: false, commands: 0, retire: false, nextId: 0, pending: new Map, stopReason: null,
			idleTimer: null}
		set.helpers.push(helper)

		let stderr = ''
		const exited = (reason: string) => {
			if (helper.idleTimer) {
				clearTimeout(helper.idleTimer)
				helper.idleTimer = null
			}
			const index = set.helpers.indexOf(helper)
			if (index < 0) {
				// closed by the pool: still answer anything sent to it
				for (const resolve of helper.pending.values()) {
					resolve({fallback: `the helper stopped (${helper.stopReason || reason})`})
				}
				helper.pending.clear()
				return
			}
			set.helpers.splice(index, 1)
			// in case it's still running (e.g. 'error' for a kill that failed)
			helper.child.stdin?.end()
			reason = helper.stopReason || reason
			if (!helper.ready) {
				this.failWaiting(set, size)
				poolLogger.warn(`p4 connection helper for ${set.server.address || 'P4PORT'} didn't start (${reason}), so p4 commands run with the p4 CLI` +
					(stderr ? `:\n${stderr}` : ''))
			}
			else if (helper.pending.size > 0) {
				poolLogger.warn(`p4 connection helper for ${set.server.address || 'P4PORT'} stopped (${reason}) while running a command` +
					(stderr ? `:\n${stderr}` : ''))
			}
			for (const resolve of helper.pending.values()) {
				resolve({fallback: `the helper stopped (${reason})`})
			}
			helper.pending.clear()
		}
		// listen before anything else: when spawn fails (e.g. EMFILE) the pipes are null and only 'error' follows
		child.on('error', err => exited(err.message))
		child.on('exit', (code, signal) => exited(signal ? `signal ${signal}` : `exit code ${code}`))
		if (!child.stdin || !child.stdout || !child.stderr) {
			return
		}

		child.stderr.on('data', (data: Buffer) => {
			stderr = (stderr + data.toString()).slice(-STDERR_KEPT)
		})
		child.stdin.on('error', () => {
			// the helper has gone: 'exit' tidies up
		})
		createInterface({input: child.stdout}).on('line', line => {
			let message: any = null
			try {
				message = JSON.parse(line)
			}
			catch {
			}
			if (message && message.ready === true) {
				helper.ready = true
				// not one closed while starting
				if (set.helpers.includes(helper) && !helper.stopReason) {
					this.release(set, helper)
				}
				return
			}
			const isReply = message && (typeof message.fallback === 'string' ||
				(typeof message.stdout === 'string' && typeof message.stderr === 'string' && typeof message.exit === 'number'))
			const resolve = isReply && helper.pending.get(message.id)
			if (!resolve) {
				// something else wrote to its stdout, so a reply may have been lost: stopping it answers the command.
				// Only the length: the line could be a caller's output that the logs mustn't show.
				helper.stopReason = `it printed a ${line.length}-character line that isn't a reply`
				helper.child.kill()
				return
			}
			helper.pending.delete(message.id)
			resolve(message)
		})
	}

	// A command given timeoutMs that hasn't answered by then gets a fallback, and its helper is killed
	private send(helper: Helper, request: PoolRequest, timeoutMs?: number) {
		return new Promise<HelperReply>(resolve => {
			const id = ++helper.nextId
			const timer = timeoutMs ? setTimeout(() => {
				helper.stopReason = `no answer in ${timeoutMs / 1000} s`
				const pending = helper.pending.get(id)
				helper.pending.delete(id)
				if (pending) {
					pending({fallback: helper.stopReason})
				}
				helper.child.kill('SIGKILL')
			}, timeoutMs) : null
			helper.pending.set(id, reply => {
				if (timer) {
					clearTimeout(timer)
				}
				resolve(reply)
			})
			const fields = [String(id), request.mode, request.prog, request.version, request.client || '', request.cwd || '', ...request.args]
			helper.child.stdin?.write(fields.join(REQUEST_SEPARATOR) + '\n')
		})
	}

	// Turning the pool off closes the idle helpers, and ones still starting, so the waiting commands run with the CLI.
	// Turned on again, helpers may start even where one couldn't.
	private closeIdle() {
		for (const set of this.sets.values()) {
			set.failedAtSize = null
			for (const waiter of set.waiting.splice(0)) {
				waiter(null)
			}
			for (const helper of [...set.helpers]) {
				if (!helper.busy) {
					this.close(set, helper)
				}
			}
		}
	}

	private close(set: ConnectionSet, helper: Helper) {
		if (helper.idleTimer) {
			clearTimeout(helper.idleTimer)
			helper.idleTimer = null
		}
		const index = set.helpers.indexOf(helper)
		if (index >= 0) {
			set.helpers.splice(index, 1)
		}
		helper.child.stdin?.end()
	}

	private sets = new Map<string, ConnectionSet>()
}

// built by the Dockerfile; not built for Windows, where a helper fails to start and commands run with the p4 CLI
const HELPER = path.resolve(__dirname, '../../bin/p4-connection-helper')
