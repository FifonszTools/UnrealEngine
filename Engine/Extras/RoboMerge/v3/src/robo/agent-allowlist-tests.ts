// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger } from '../common/logger'
import { actionForOperation, actionForTool, AGENT_ACTIONS, DEFAULT_ACTIONS, AgentAllowlist, AgentAllowlistBackend, AgentAllowlistEntry, allowedActions } from './agent-allowlist'
import { MCPContext } from './mcp-dispatch'
import { handleJsonRpc } from './mcp-jsonrpc'
import { EDGE_OP_REQUIRES, MCP_TOOLS, NODE_OP_REQUIRES } from './mcp-tools'
import { __forgetCallerTimeoutsForTest, __secureAppForTest, __setAgentAllowlistEnabledForTest } from './roboserver'
import { Session } from './session'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('AgentAllowlist')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}

	// every write tool and operation has an action an admin can tick
	{
		const known = new Set(AGENT_ACTIONS.map(a => a.action))
		for (const tool of MCP_TOOLS.filter(t => !t.annotations.readOnlyHint)) {
			const ops = tool.inputSchema.properties.operation ? tool.inputSchema.properties.operation.enum as string[] : [undefined]
			for (const op of ops) {
				assert(known.has(actionForTool(tool.name, op)), `the admin page offers ${actionForTool(tool.name, op)}`)
			}
		}
		assert(known.size === AGENT_ACTIONS.length, 'no action is listed twice')
	}

	// which action a REST node or edge operation needs
	{
		assert(actionForOperation('pause', true) === 'edge_op:pause' && actionForOperation('pause', false) === 'node_op:pause',
			'pausing an edge and pausing a node are different actions')
		assert(actionForOperation('stompchanges', false) === 'execute_stomp' && actionForOperation('unlockchanges', true) === 'execute_unlock',
			'stomp and unlock need the same action as their MCP tools')
		assert(actionForOperation('verifystomp', false) === null && actionForOperation('verifyunlock', false) === null
			&& actionForOperation('approveinfo', true) === null, 'the operations that only read need nothing')
		assert(actionForOperation('skip', false) === 'node_op:skip' && !AGENT_ACTIONS.some(a => a.action === 'node_op:skip'),
			'an edge operation called on a node needs an action no one can be given')
		for (const op of Object.keys(EDGE_OP_REQUIRES)) {
			assert(actionForOperation(op, true) === actionForTool('edge_op', op), `edge_op ${op} needs the same action over REST and MCP`)
		}
		for (const op of Object.keys(NODE_OP_REQUIRES)) {
			assert(actionForOperation(op, false) === actionForTool('node_op', op), `node_op ${op} needs the same action over REST and MCP`)
		}
	}

	// the store
	{
		const saves: AgentAllowlistEntry[][] = []
		const backend: AgentAllowlistBackend = {load: async () => [], save: async entries => { saves.push(entries) }}
		const store = new AgentAllowlist
		const early = await store.set('fred', ['edge_op:pause'], 'admin')
		assert(!!early && 'statusCode' in early && early.statusCode === 503, 'nothing can be set before the allowlist loads')
		await store.load(backend)

		const set = await store.set('Fred.Bloggs', ['submit_shelf', 'edge_op:pause'], 'admin', Date.parse('2026-12-01T00:00:00Z'))
		assert(!!set && !('statusCode' in set) && set.actions.join() === 'edge_op:pause,submit_shelf' && set.by === 'admin',
			`actions are kept in catalog order: ${JSON.stringify(set)}`)
		assert(saves.length === 1 && saves[0].length === 1, 'a change is saved')
		assert([...allowedActions(store.list(), 'fred.bloggs')].join() === 'edge_op:pause,submit_shelf', 'the user matches whatever its case')
		assert([...allowedActions(store.list(), 'jane')].sort().join() === DEFAULT_ACTIONS.slice().sort().join(), 'a user with no entry gets the defaults')
		assert(DEFAULT_ACTIONS.slice().sort().join() === ['create_shelf', ...['node_op', 'edge_op'].flatMap(p =>
			['pause', 'unpause', 'retry', 'acknowledge', 'unacknowledge'].map(o => `${p}:${o}`))].sort().join(),
			`the defaults are the light writes: ${DEFAULT_ACTIONS.join()}`)

		const bad = await store.set('fred.bloggs', ['edge_op:pause', 'drop_tables'], 'admin')
		assert(!!bad && 'statusCode' in bad && bad.statusCode === 400 && /drop_tables/.test(bad.message), 'an unknown action is refused')
		const noUser = await store.set(' ', ['edge_op:pause'], 'admin')
		assert(!!noUser && 'statusCode' in noUser && noUser.statusCode === 400, 'a user is needed')

		await store.set('FRED.BLOGGS', ['execute_backout'], 'admin')
		assert(store.list().length === 1 && store.list()[0].actions.join() === 'execute_backout', 'setting a user again replaces their actions')
		const none = await store.set('fred.bloggs', [], 'admin')
		assert(!!none && !('statusCode' in none) && allowedActions(store.list(), 'fred.bloggs').size === 0,
			'an empty list allows nothing, not even the defaults')
		const reset = await store.set('fred.bloggs', null, 'admin')
		assert(reset === null && store.list().length === 0 && allowedActions(store.list(), 'fred.bloggs').has('edge_op:pause'),
			'resetting removes the entry, so the user gets the defaults again')

		const failing = new AgentAllowlist
		await failing.load({load: async () => [], save: async () => { throw new Error('disk full') }})
		const failed = await failing.set('fred', ['edge_op:pause'], 'admin')
		assert(!!failed && 'statusCode' in failed && failed.statusCode === 500 && failing.list().length === 0, 'a failed save changes nothing')
	}

	// MCP: what an allowlisted agent is listed and what it may call
	{
		const sent: string[] = []
		const ctx = (allowed?: string[]): MCPContext => ({
			user: 'ann', displayName: 'Ann', tags: new Set(['fte']),
			allowedActions: allowed && new Set(allowed),
			sendMessage: (msg: string) => { sent.push(msg); return {statusCode: 200, message: 'OK', data: {}} }
		})
		const rpc = async (c: MCPContext, method: string, params: any) =>
			JSON.parse((await handleJsonRpc(JSON.stringify({jsonrpc: '2.0', id: 1, method, params}), c, 'full')).body).result

		const list = (await rpc(ctx(['edge_op:pause', 'edge_op:unpause', 'submit_shelf']), 'tools/list', {})).tools
		const tool = (name: string) => list.find((t: any) => t.name === name)
		assert(JSON.stringify(tool('edge_op').inputSchema.properties.operation.enum) === '["pause","unpause"]'
			&& /ALLOWLISTED OPERATIONS for ann's agents: pause, unpause/.test(tool('edge_op').description),
			'edge_op offers only the allowed operations, and says so')
		assert(/^NOT ALLOWLISTED/.test(tool('node_op').description) && tool('node_op').inputSchema.properties.operation.enum.length > 0,
			'node_op with nothing allowed is still listed, marked as not allowed')
		assert(/^NOT ALLOWLISTED/.test(tool('execute_backout').description), 'a tool not allowed is marked')
		assert(!/ALLOWLISTED/.test(tool('submit_shelf').description), 'an allowed tool is listed as it is')
		assert(!/ALLOWLISTED/.test(tool('get_branches').description), 'read tools are never marked')
		assert(JSON.stringify(MCP_TOOLS.find(t => t.name === 'edge_op')!.inputSchema.properties.operation.enum) === JSON.stringify(Object.keys(EDGE_OP_REQUIRES)),
			'the shared tool definitions are left as they were')

		const unlimited = (await rpc(ctx(), 'tools/list', {})).tools
		assert(unlimited.every((t: any) => !/ALLOWLISTED/.test(t.description)), 'a caller who is not limited sees every tool as it is')

		sent.length = 0
		const refused = await rpc(ctx(['edge_op:pause']), 'tools/call', {name: 'edge_op', arguments: {bot: 'b', node: 'n', edge: 'e', operation: 'skip', cl: 5, reason: 'r'}})
		assert(refused.isError === true && /"edge_op:skip" is not allowlisted for ann's agents/.test(refused.content[0].text) && sent.length === 0,
			`a write not allowed is refused before IPC, naming the action: ${JSON.stringify(refused)}`)
		await rpc(ctx(['edge_op:pause']), 'tools/call', {name: 'edge_op', arguments: {bot: 'b', node: 'n', edge: 'e', operation: 'pause', msg: 'm'}})
		assert(sent.join() === 'doEdgeOp', 'an allowed operation goes through')
		sent.length = 0
		const backout = await rpc(ctx([]), 'tools/call', {name: 'execute_backout', arguments: {cl: 5}})
		assert(backout.isError === true && /"execute_backout"/.test(backout.content[0].text) && sent.length === 0, 'so is a whole tool')
		await rpc(ctx([]), 'tools/call', {name: 'get_branches', arguments: {}})
		assert(sent.includes('getBranches'), 'reads are never limited')
		sent.length = 0
		await rpc(ctx(), 'tools/call', {name: 'execute_backout', arguments: {cl: 5}})
		assert(sent.join() === 'executeBackout', 'a caller who is not limited may write')

		const who = JSON.parse((await rpc(ctx(['edge_op:pause']), 'tools/call', {name: 'whoami', arguments: {}})).content[0].text)
		assert(JSON.stringify(who.allowedWriteActions) === '["edge_op:pause"]', 'whoami lists the allowed actions')
		const whoUnlimited = JSON.parse((await rpc(ctx(), 'tools/call', {name: 'whoami', arguments: {}})).content[0].text)
		assert(whoUnlimited.allowedWriteActions === undefined, 'and leaves them out for a caller who is not limited')
	}

	// the web routes
	{
		Session.__setLdapConfigForTest({'server-config': {}, 'bot-groups': [
			{group: 'GAgent', tags: ['fte'], agent: true},
			{group: 'GPriv', tags: ['privileged'], agent: true},
			{group: 'GFte', tags: ['fte']},
			{group: 'GAgentRead', tags: ['fte'], readOnly: true, agent: true},
			{group: 'GReadAdmin', tags: ['admin'], readOnly: true}]}, logger)
		const cookieFor = (user: string, groups: string[], tags = ['fte']) =>
			`auth=${Session.authDataToToken({user, displayName: user, tags: new Set(tags), p4Groups: groups}, 'okta')}`
		const ann = cookieFor('ann', ['GAgent', 'GPriv', 'GAgentRead'], ['fte', 'privileged'])
		const bob = cookieFor('bob', ['GAgent'])
		const person = cookieFor('ann', ['GFte', 'GAgent'])
		const fte = cookieFor('ann', ['GFte'])
		const noGroups = `auth=${Session.authDataToToken({user: 'ann', displayName: 'ann', tags: new Set(['fte'])}, 'okta')}`
		const admin = `auth=${Session.authDataToToken({user: 'boss', displayName: 'boss', tags: new Set(['fte', 'admin'])}, 'okta')}`
		let entries: AgentAllowlistEntry[] = [{user: 'ann', actions: ['edge_op:pause', 'set_verbose'], by: 'boss', at: '2026-12-01T00:00:00Z'}]
		const sent: {msg: string, args?: any[]}[] = []
		const stub = (msg: string, args?: any[]) => {
			sent.push({msg, args})
			if (msg === 'getCallerTimeouts') return {statusCode: 200, message: 'OK', data: []}
			if (msg === 'getAgentAllowlist') return {statusCode: 200, message: 'OK', data: {entries, actions: AGENT_ACTIONS}}
			if (msg === 'setAgentAllowlist') {
				entries = args![1] === null ? [] : [{user: args![0], actions: args![1], by: args![2], at: '2026-12-02T00:00:00Z'}]
				return {statusCode: 200, message: 'OK', data: {entries, actions: AGENT_ACTIONS}}
			}
			if (msg === 'getMcpMode') return {statusCode: 200, data: 'full'}
			return {statusCode: 200, message: 'OK', data: {}}
		}
		const reached = (msg: string) => sent.some(s => s.msg === msg)
		__forgetCallerTimeoutsForTest()

		assert(Session.isIndependentAgent(['GAgent', 'GPriv', 'GAgentRead']) && Session.isIndependentAgent(['GAgent'])
			&& Session.isIndependentAgent(['GAgentRead']) && Session.isIndependentAgent(['GFte', 'GAgent']),
			'any agent group makes an independent agent, whatever other groups it is in')
		assert(!Session.isIndependentAgent(['GFte']) && !Session.isIndependentAgent([]) && !Session.isIndependentAgent(['NotAGroup']),
			'no agent group, no groups, or unconfigured groups is not')
		assert(!Session.isReadOnly(['GAgentRead', 'GAgent']) && Session.isReadOnly(['GAgentRead']),
			'an agent with the read and write groups can write; with only the read group it cannot')

		__setAgentAllowlistEnabledForTest(false)
		const whileOff = await __secureAppForTest(ann, stub).asAgent().edgeOp('skip')
		assert(whileOff.statusCode === 200 && reached('doEdgeOp') && !reached('getAgentAllowlist'), 'with the allowlist turned off, no one is limited')
		sent.length = 0
		__setAgentAllowlistEnabledForTest(true)

		const allowed = await __secureAppForTest(ann, stub).asAgent().edgeOp('pause')
		assert(allowed.statusCode === 200 && reached('doEdgeOp'), 'an agent may make an allowed edge operation')
		sent.length = 0
		const skip = await __secureAppForTest(ann, stub).asAgent().edgeOp('skip')
		assert(skip.statusCode === 403 && /"edge_op:skip" is not allowlisted/.test(skip.message) && !reached('doEdgeOp'),
			`an agent is refused one that is not allowed, before IPC: ${JSON.stringify(skip)}`)
		const cookieSkip = await __secureAppForTest(ann, stub).edgeOp('skip')
		assert(cookieSkip.statusCode === 403 && !reached('doEdgeOp'), 'an agent is limited however it signs in')
		const nodePause = await __secureAppForTest(ann, stub).asAgent().nodeOpNamed('pause')
		assert(nodePause.statusCode === 403 && !reached('doNodeOp'), 'pausing the node needs its own action')
		await __secureAppForTest(ann, stub).asAgent().nodeOpNamed('verifystomp')
		assert(reached('doNodeOp'), 'an operation that only reads is never refused')
		sent.length = 0
		const verbose = await __secureAppForTest(ann, stub).asAgent().setVerbose()
		assert(verbose.statusCode === 200 && reached('setVerbose'), 'a control route is allowed by its action')

		sent.length = 0
		const bobPause = await __secureAppForTest(bob, stub).asAgent().nodeOpNamed('pause')
		assert(bobPause.statusCode === 200 && reached('doNodeOp'), 'an agent with no entry may make a default action')
		const bobSkip = await __secureAppForTest(bob, stub).asAgent().edgeOp('skip')
		assert(bobSkip.statusCode === 403, 'but nothing else')
		const bobBypass = await __secureAppForTest(bob, stub).asAgent().edgeOp('bypassgatewindow')
		assert(bobBypass.statusCode === 403 && /"edge_op:bypassgatewindow" is not allowlisted/.test(bobBypass.message),
			'bypassing a gate window is an edge operation an admin can allow')

		sent.length = 0
		const personSkip = await __secureAppForTest(person, stub).asAgent().edgeOp('skip')
		assert(personSkip.statusCode === 403 && !reached('doEdgeOp'), 'someone in an agent group is limited even with another writable group')
		sent.length = 0
		const fteSkip = await __secureAppForTest(fte, stub).asAgent().edgeOp('skip')
		assert(fteSkip.statusCode === 200 && reached('doEdgeOp'), 'someone in no agent group is not limited, even over a token')
		sent.length = 0
		const noGroupSkip = await __secureAppForTest(noGroups, stub).asAgent().edgeOp('skip')
		assert(noGroupSkip.statusCode === 200 && reached('doEdgeOp'), 'nor is a caller with no configured groups')
		sent.length = 0
		const adminAgent = await __secureAppForTest(admin, stub).asAgent().edgeOp('skip')
		assert(adminAgent.statusCode === 200 && reached('doEdgeOp'), 'nor an admin')
		assert(!sent.some(s => s.msg === 'getAgentAllowlist'), 'and the allowlist is not even fetched for them')

		const fromAgent = await __secureAppForTest(admin, stub, 'https://robomerge.test/api/admin/agent-allowlist?user=ann&actions=edge_op:skip').asAgent().setAgentAllowlist()
		assert(fromAgent.statusCode === 403, 'an admin\'s token cannot change the allowlist')
		sent.length = 0
		await __secureAppForTest(admin, stub, 'https://robomerge.test/api/admin/agent-allowlist?user=ann&actions=edge_op:skip,%20edge_op:retry').setAgentAllowlist()
		const setArgs = sent.find(s => s.msg === 'setAgentAllowlist')!.args!
		assert(JSON.stringify(setArgs) === '["ann",["edge_op:skip","edge_op:retry"],"boss"]', `the set route sends the user, actions and who: ${JSON.stringify(setArgs)}`)
		sent.length = 0
		const afterChange = await __secureAppForTest(ann, stub).asAgent().edgeOp('pause')
		assert(afterChange.statusCode === 403 && !sent.some(s => s.msg === 'getAgentAllowlist'), 'the change\'s answer replaced the cached allowlist')
		sent.length = 0
		await __secureAppForTest(admin, stub, 'https://robomerge.test/api/admin/agent-allowlist?user=ann&reset=true').setAgentAllowlist()
		const resetArgs = sent.find(s => s.msg === 'setAgentAllowlist')!.args!
		assert(JSON.stringify(resetArgs) === '["ann",null,"boss"]', `reset sends no actions: ${JSON.stringify(resetArgs)}`)
		assert((await __secureAppForTest(ann, stub).asAgent().edgeOp('pause')).statusCode === 200, 'and the user is back to the defaults')

		// while the bot process can't answer, agents can make no writes
		__forgetCallerTimeoutsForTest()
		entries = [{user: 'ann', actions: ['edge_op:pause'], by: 'boss', at: '2026-12-01T00:00:00Z'}]
		const down = (msg: string, args?: any[]) => msg === 'getAgentAllowlist' ? null : stub(msg, args)
		const whileDown = await __secureAppForTest(ann, down).asAgent().edgeOp('pause')
		assert(whileDown.statusCode === 403, 'with no answer from the bot process, an agent\'s write is refused')
		const throws = (msg: string, args?: any[]) => { if (msg === 'getAgentAllowlist') throw new Error('no IPC yet'); return stub(msg, args) }
		const whileThrowing = await __secureAppForTest(ann, throws).asAgent().edgeOp('pause')
		assert(whileThrowing.statusCode === 403, 'and when asking it throws')
		const back = await __secureAppForTest(ann, stub).asAgent().edgeOp('pause')
		assert(back.statusCode === 200, 'once the bot process answers, its allowlist is used')

		// over POST /mcp, the route works out who is limited
		const mcpCall = async (cookie: string, params: any) => {
			const route = await __secureAppForTest(cookie, stub, 'https://robomerge.test/mcp', JSON.stringify({jsonrpc: '2.0', id: 1, method: 'tools/call', params})).asAgent().mcp()
			return JSON.parse(route.message).result
		}
		const skipCall = {name: 'edge_op', arguments: {bot: 'b', node: 'n', edge: 'e', operation: 'skip', cl: 5, reason: 'r'}}
		assert((await mcpCall(ann, skipCall)).isError === true, 'POST /mcp refuses an agent a write not allowed')
		assert((await mcpCall(person, skipCall)).isError === true, 'including someone who also has another writable group')
		assert((await mcpCall(fte, skipCall)).isError !== true, 'but not someone in no agent group')
		assert((await mcpCall(admin, skipCall)).isError !== true, 'nor an admin')

		// admin only from a readOnly group is not admin for writes, over REST and MCP alike
		const readAdmin = cookieFor('ann', ['GReadAdmin', 'GAgent'], ['fte', 'admin'])
		assert((await __secureAppForTest(readAdmin, stub).asAgent().edgeOp('skip')).statusCode === 403, 'a readOnly group\'s admin tag does not exempt an agent over REST')
		assert((await mcpCall(readAdmin, skipCall)).isError === true, 'nor over MCP')

		assert(/is not an action agents can be allowed/.test((await __secureAppForTest(ann, stub).asAgent().nodeOpNamed('skip')).message),
			'an operation no one can be allowed says so')
		Session.__setLdapConfigForTest({'server-config': {}, 'bot-groups': [{group: 'GA', tags: ['fte'], p4Protections: {default: {user: 'acctA'}}}]}, logger)
		__forgetCallerTimeoutsForTest()
		__setAgentAllowlistEnabledForTest(false)
	}

	logger.info(`Agent allowlist tests: ${assertions - fails}/${assertions} passed`)
	return fails
}
