// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { CallerScope, makeCaller, runAsRoboMerge, runInScope } from '../common/caller';
import { callerStats } from '../common/caller-stats';
import { Message, OperationReturnType } from './ipc';

// The operations doOperation runs. The operation comes from the request URL, so anything else is counted as 'unknown'.
export const OPERATIONS: ReadonlySet<string> = new Set(['pause', 'unpause', 'retry', 'skip', 'set_last_cl', 'set_gate_cl',
	'set_temp_gate', 'remove_temp_gate', 'reconsider', 'acknowledge', 'unacknowledge', 'create_shelf', 'verifystomp',
	'stompchanges', 'verifyunlock', 'unlockchanges', 'approve', 'submit_shelf', 'approveinfo', 'bypassgatewindow',
	'schedule_shelves', 'unschedule_shelves', 'move_shelf'])

// op is the caller's own when it names one (an MCP tool), else the message's name; a node or edge operation
// replaces the message's name or follows the tool's ("node_op.pause"). A Slack action names its user only in its arguments.
function callerFor(msg: Message) {
	const args = msg.args || []
	const operation = msg.name === 'doNodeOp' ? args[2] : msg.name === 'doEdgeOp' ? args[3] : undefined
	const query: {[key: string]: string} | undefined = msg.name === 'doNodeOp' ? args[3] : msg.name === 'doEdgeOp' ? args[4] : undefined
	const known = operation === undefined ? undefined : OPERATIONS.has(operation) ? operation : 'unknown'
	const tool = msg.caller!.op
	const op = tool ? (known ? `${tool}.${known}` : tool) : (known || msg.name)
	const who = msg.name === 'getWorkspaces' ? args[0] : query && query.who
	return makeCaller({...msg.caller, op, user: msg.caller!.user || who})
}

const CALLER_STATS_WINDOWS = new Map<string, number | null>([
	['1h', 60 * 60 * 1000],
	['24h', 24 * 60 * 60 * 1000],
	['all', null]
])

// This process's share of the caller activity table
export function getCallerStats(window?: string): OperationReturnType {
	const windowMs = CALLER_STATS_WINDOWS.get(window || '1h')
	if (windowMs === undefined) {
		return {statusCode: 400, message: `Unknown window "${window}": use ${[...CALLER_STATS_WINDOWS.keys()].join(', ')}`}
	}
	return {statusCode: 200, message: 'OK', data: callerStats.view(windowMs)}
}

// Every p4 command the message runs is put down to its caller (see common/caller.ts)
export async function handleAsCaller(msg: Message, dispatch: () => Promise<OperationReturnType>): Promise<OperationReturnType> {
	const caller = msg.caller && callerFor(msg)
	if (!caller) {
		return runAsRoboMerge(dispatch)
	}
	const start = Date.now()
	const scope = new CallerScope(caller)
	let result: OperationReturnType | undefined
	try {
		result = await runInScope(scope, dispatch)
		return result
	}
	finally {
		callerStats.recordRequest(caller, Date.now() - start, !result || result.statusCode >= 400, scope.p4Commands > 0)
	}
}
