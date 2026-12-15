// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as fs from 'fs'
import { makeCaller } from '../common/caller'
import { EDGE_OP_REQUIRES, NODE_OP_REQUIRES } from './mcp-tools'

// The write actions an independent agent (a caller in any ldap.cfg.json agent group) may
// take, per user, set from the admin page. A user with no entry gets the default actions; anything else is refused,
// over MCP and the REST routes alike. Everyone else is never affected.
export interface AgentAllowlistEntry {
	user: string
	actions: string[]
	by: string
	at: string
}

export interface AgentAction {
	action: string
	group: string
	description: string
	// allowed to every agent whose user has no entry
	byDefault?: boolean
	// also needs the privileged tag, which the allowlist does not give
	privileged?: boolean
}

// Light writes every agent may make unless an admin says otherwise
const DEFAULT_OPS = ['pause', 'unpause', 'retry', 'acknowledge', 'unacknowledge']

const op = (prefix: string, group: string, ops: string[]) =>
	ops.map(name => ({action: `${prefix}:${name}`, group, description: name, ...(DEFAULT_OPS.includes(name) ? {byDefault: true} : {})}))

export const AGENT_ACTIONS: AgentAction[] = [
	...op('node_op', 'Node operations', Object.keys(NODE_OP_REQUIRES)),
	...op('edge_op', 'Edge operations', [...Object.keys(EDGE_OP_REQUIRES), 'bypassgatewindow']),
	{action: 'execute_stomp', group: 'Conflicts', description: 'stomp a conflict'},
	{action: 'execute_unlock', group: 'Conflicts', description: 'unlock exclusive checkouts'},
	{action: 'create_shelf', group: 'Conflicts', description: 'shelve a conflict', byDefault: true},
	{action: 'approve', group: 'Conflicts', description: 'approve and submit'},
	{action: 'submit_shelf', group: 'Shelves', description: 'submit a shelf for a blockage'},
	{action: 'submit_shelf_as', group: 'Shelves', description: 'submit a shelf as another user', privileged: true},
	{action: 'schedule_shelves', group: 'Shelves', description: 'schedule shelves', privileged: true},
	{action: 'unschedule_shelves', group: 'Shelves', description: 'unschedule shelves', privileged: true},
	{action: 'execute_backout', group: 'Backout', description: 'back out a changelist'},
	{action: 'start_bots', group: 'Control', description: 'start the bot process after an emergency stop'},
	{action: 'stop_bots', group: 'Control', description: 'emergency stop of the bot process'},
	{action: 'restart_bot', group: 'Control', description: 'restart one bot'},
	{action: 'set_verbose', group: 'Control', description: 'turn verbose logging on or off'}
]

const KNOWN_ACTIONS = new Set(AGENT_ACTIONS.map(a => a.action))

export const DEFAULT_ACTIONS = AGENT_ACTIONS.filter(a => a.byDefault).map(a => a.action)

// Node and edge operations that only read
const READ_OPS = new Set(['verifystomp', 'verifyunlock', 'approveinfo'])

// Operations whose action is named after them, wherever they are called
const NAMED_OPS: {[op: string]: string} = {
	stompchanges: 'execute_stomp',
	unlockchanges: 'execute_unlock',
	create_shelf: 'create_shelf',
	submit_shelf: 'submit_shelf',
	approve: 'approve',
	schedule_shelves: 'schedule_shelves',
	unschedule_shelves: 'unschedule_shelves'
}

// The action a node or edge operation needs, or null for one that only reads. An operation not in the catalog
// gets a name that can never be allowed.
export function actionForOperation(operation: string, onEdge: boolean): string | null {
	if (READ_OPS.has(operation)) {
		return null
	}
	return Object.prototype.hasOwnProperty.call(NAMED_OPS, operation) ? NAMED_OPS[operation] : `${onEdge ? 'edge_op' : 'node_op'}:${operation}`
}

// The action an MCP write tool call needs
export function actionForTool(tool: string, operation: unknown): string {
	return tool === 'node_op' || tool === 'edge_op' ? `${tool}:${operation}` : tool
}

export function isKnownAction(action: string) {
	return KNOWN_ACTIONS.has(action)
}

export function notAllowedMessage(user: string, action: string) {
	return isKnownAction(action)
		? `"${action}" is not allowlisted for ${user}'s agents. A RoboMerge admin can allowlist it on the admin page.`
		: `"${action}" is not an action agents can be allowed.`
}

// Cleaned as a caller's name is, so it matches the name a request carries
function cleanUser(user: unknown) {
	return typeof user === 'string' && user.trim() ? makeCaller({channel: 'api', user: user.trim()})!.user || '' : ''
}

const sameUser = (a: string, b: string) => a.toLowerCase() === b.toLowerCase()

// The actions allowed to this user's agents: their entry's, else the defaults
export function allowedActions(entries: AgentAllowlistEntry[], user: string): Set<string> {
	const name = cleanUser(user)
	const entry = name ? entries.find(e => sameUser(e.user, name)) : undefined
	return new Set(entry ? entry.actions : DEFAULT_ACTIONS)
}

export interface AllowlistError {
	statusCode: number
	message: string
}

export interface AgentAllowlistBackend {
	load(): Promise<AgentAllowlistEntry[]>
	save(entries: AgentAllowlistEntry[]): Promise<void>
}

// Mongo when RoboMerge has it, else a file in the persistence directory
export function mongoBackend(): AgentAllowlistBackend {
	const AgentAllowlistModel = require('./models/agentallowlist')
	return {
		load: async () => {
			const record = await AgentAllowlistModel.findOne({name: 'all'}).lean()
			return record ? record.entries : []
		},
		save: async entries => {
			await AgentAllowlistModel.updateOne({name: 'all'}, {entries}, {upsert: true})
		}
	}
}

export function fileBackend(path: string): AgentAllowlistBackend {
	return {
		load: async () => fs.existsSync(path) ? JSON.parse(await fs.promises.readFile(path, 'utf8')) : [],
		save: async entries => {
			await fs.promises.writeFile(path + '.save', JSON.stringify(entries, null, '\t'))
			await fs.promises.rename(path + '.save', path)
		}
	}
}

export class AgentAllowlist {
	private entries: AgentAllowlistEntry[] = []
	private backend: AgentAllowlistBackend | null = null
	// saves run one at a time, in the order they were asked for
	private saving: Promise<unknown> = Promise.resolve()

	get loaded() {
		return this.backend !== null
	}

	async load(backend: AgentAllowlistBackend) {
		const loaded = await backend.load()
		if (!Array.isArray(loaded)) {
			throw new Error(`the saved agent allowlist is not a list but ${loaded === null ? 'null' : typeof loaded}`)
		}
		this.entries = loaded
		this.backend = backend
	}

	list() {
		return this.entries
	}

	// Replaces the user's actions; null removes the entry, so they get the defaults again. An empty list allows
	// nothing. Returns the entry set (null when removed), or why not.
	async set(user: unknown, actions: unknown, by: string, now = Date.now()): Promise<AgentAllowlistEntry | null | AllowlistError> {
		const name = cleanUser(user)
		if (!name) {
			return {statusCode: 400, message: 'A user is needed'}
		}
		if (actions === null) {
			return await this.change(current => current.filter(other => !sameUser(other.user, name)))
		}
		if (!Array.isArray(actions) || !actions.every(a => typeof a === 'string')) {
			return {statusCode: 400, message: 'actions must be a list of action names'}
		}
		const unknown = actions.filter(a => !isKnownAction(a))
		if (unknown.length > 0) {
			return {statusCode: 400, message: `Unknown action${unknown.length === 1 ? '' : 's'}: ${unknown.join(', ')}`}
		}
		const entry: AgentAllowlistEntry = {user: name, actions: AGENT_ACTIONS.map(a => a.action).filter(a => actions.includes(a)),
			by, at: new Date(now).toISOString()}
		const error = await this.change(current => [...current.filter(other => !sameUser(other.user, name)), entry])
		return error || entry
	}

	// Changes run one after another, each on the list the one before saved. The list only changes once it is
	// saved, so a failed save leaves it as it was.
	private change(update: (current: AgentAllowlistEntry[]) => AgentAllowlistEntry[]): Promise<AllowlistError | null> {
		const backend = this.backend
		if (!backend) {
			return Promise.resolve({statusCode: 503, message: 'The agent allowlist has not loaded yet'})
		}
		const changed = this.saving.then(async () => {
			const entries = update(this.entries)
			await backend.save(entries)
			this.entries = entries
			return null
		})
		this.saving = changed.catch(() => {})
		return changed.catch(err => ({statusCode: 500, message: `Could not save the agent allowlist: ${err}`}))
	}
}

export const agentAllowlist = new AgentAllowlist
