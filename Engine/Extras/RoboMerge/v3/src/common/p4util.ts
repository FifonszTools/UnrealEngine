// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { matchPrefix, _setTimeout } from './helper';
import { ContextualLogger } from './logger';
import { Change, ClientSpec, PerforceContext, Workspace } from './perforce';


export function makeRegexFromPerforcePath(path: string) {
	path = path.replace('%%1', '*')
	path = path.replace(/[/\-\\^$*+?.()|[\]{}]/g, '\\$&') // re.escape
	path = path.replace('\\*', '[^\/]*')
	path = path.replace('\\.\\.\\.', '.*')
	return new RegExp(`^${path}$`)
}

// Undo Perforce's encoding of @ # * % in a depot path. Needed for commands that take
// literal filenames (p4 add -f), which would otherwise encode the % again.
const P4_ENCODED_CHARS: {[code: string]: string} = { '%40': '@', '%23': '#', '%2A': '*', '%25': '%' }
export function decodeP4Path(path: string) {
	return path.replace(/%(40|23|2A|25)/g, code => P4_ENCODED_CHARS[code])
}

// Split a list of file arguments so a single p4 invocation never overflows the
// command line. Chunking by character length (not file count) is required
// because depot paths vary wildly in length -- a fixed count overflows the
// Windows ~32KB limit for long paths (the ENAMETOOLONG case). Windows keeps well
// under 32KB to leave room for the p4 command prefix; Linux allows 2MB of
// arguments, and fewer, larger commands are faster.
export const MAX_ARG_CHARS = process.platform === 'win32' ? 16000 : 120000

// The chunks are about the same length: as many as filling each to the limit takes, but with the arguments
// spread evenly, so chunks run at once finish together rather than one waiting on a full chunk.
export function chunkByArgLength(args: string[]): string[][] {
	const filled = fillChunks(args, MAX_ARG_CHARS)
	if (filled.length < 2) {
		return filled
	}
	const total = args.reduce((sum, a) => sum + a.length + 1, 0)
	const even = fillChunks(args, MAX_ARG_CHARS, Math.ceil(total / filled.length))
	// arguments too long to spread evenly under the limit keep the filled chunks
	return even.length <= filled.length ? even : filled
}

// Chunks no longer than max characters; with a target, each closes once it reaches the target
function fillChunks(args: string[], max: number, target = max) {
	const out: string[][] = []
	let cur: string[] = []
	let curLen = 0
	for (const a of args) {
		const len = a.length + 1 // + separating space
		if (cur.length > 0 && (curLen >= target || curLen + len > max)) {
			out.push(cur)
			cur = []
			curLen = 0
		}
		cur.push(a)
		curLen += len
	}
	if (cur.length > 0) {
		out.push(cur)
	}
	return out
}

const USER_WORKSPACE_EXCLUDE_PATTERNS: (RegExp | string)[] = [
	'horde-p4bridge-',
	'swarm-'
]

type WorkspaceID = string
function getWorkspaceID(serverAddress: string | undefined, workspaceName: string) {
	return JSON.stringify({serverAddress, workspaceName})
}
// true has been cleaned, false is being cleaned, undefined needs cleaning
let cleanedWorkspaces: Map<WorkspaceID, boolean> = new Map()
let workspacesByBot: Map<string, Set<WorkspaceID>> = new Map()

export async function clearCleanedWorkspaces(botName: string) {
	for (const workspaceID of (workspacesByBot.get(botName) || [])) {
		cleanedWorkspaces.delete(workspaceID)
	}
	workspacesByBot.delete(botName)
}

export async function cleanWorkspace(logger: ContextualLogger, p4: PerforceContext, botName: string, workspace: Workspace, workspaceRoot: string, edgeServerAddress?: string) {
	
	const workspaceID: WorkspaceID = getWorkspaceID(p4.serverAddress, workspace.name)

	// if the workspace is being cleaned, wait for it to finish
	let workspaceCleaned = cleanedWorkspaces.get(workspaceID)
	while (workspaceCleaned === false) {
		logger.info(`Waiting on ${workspace.name} being cleaned`)
		await _setTimeout(1000)
		workspaceCleaned = cleanedWorkspaces.get(workspaceID)
	}

	if (workspaceCleaned) {
		return
	}

	logger.info(`Cleaning ${workspace.name}`)
	cleanedWorkspaces.set(workspaceID, false)
	workspacesByBot.set(botName, (workspacesByBot.get(botName) || new Set<string>()).add(workspaceID))
	try {
		await cleanPendingChangesAndReset(logger, p4, workspace, workspaceRoot, edgeServerAddress)
	}
	catch (err) {
		// otherwise every later caller waits on this workspace for ever
		cleanedWorkspaces.delete(workspaceID)
		throw err
	}
	cleanedWorkspaces.set(workspaceID, true)
}

async function cleanPendingChangesAndReset(logger: ContextualLogger, p4: PerforceContext, workspace: Workspace, workspaceRoot: string, edgeServerAddress?: string) {
	const changes = await p4.get_pending_changes(workspace.name, edgeServerAddress) as Change[]

	// Diagnostic: a client booting with leftover pending changelists is the fingerprint
	// of a stranded-CL wedge that outlived the previous process. Log which ones up front.
	if (changes.length > 0) {
		logger.warn(`Cleaning ${changes.length} leftover pending changelist(s) on ${workspace.name} (CLs: ${changes.map(c => c.change).join(', ')})`)
	}

	// revert any pending changes left over from previous runs
	for (const change of changes) {
		const changeStr = `CL ${change.change}`
		if (change.shelved !== undefined) {
			logger.info(`Attempting to delete shelved files in ${changeStr}`)
			try {
				await p4.delete_shelved(workspace, change.change, edgeServerAddress)
			}
			catch (err) {
				// the delete below then fails and says so
				logger.error(`Delete shelved failed. Will try revert anyway: ${err}`)
			}
		}
		logger.info(`Attempting to revert ${changeStr}`)
		try {
			await p4.revert(workspace, change.change, [], edgeServerAddress)
		}
		catch (err) {
			// the delete below then fails if files are still open, and says so
			logger.error(`Revert failed. Will try delete anyway: ${err}`)
		}

		try {
			await p4.deleteCl(workspace, change.change, edgeServerAddress)
		}
		catch (err) {
			// Don't let one stuck CL abort cleanup of the rest (and the reset to #0).
			logger.error(`Delete of pending CL ${change.change} failed; leaving it for a later cleanup: ${err}`)
		}
	}

	// RoboMerge never leaves files in a default changelist, but a merge integrates into it before making its own
	// and a crash in between could
	await p4.revertDefault(workspace, edgeServerAddress)

	logger.info(`Resetting workspace ${workspace.name} to revision 0`)
	await p4.sync(workspace, workspaceRoot + '#0', {edgeServerAddress})
}

// A name Perforce could have as a user: no Slack mention or group, no '...' wildcard
export function isValidUserName(name: string) {
	return /^(?!.*\.\.)[A-Za-z0-9][\w.-]{0,63}$/.test(name)
}

/**
 * Whether a name is a Perforce user who can own a changelist. An agent's gateway identity (such as
 * ai-robomerge-art-p) or a Slack group isn't: handing a changelist to one fails ("User ... doesn't
 * exist"). When Perforce can't say (an error other than no such user), this answers yes, so a hiccup
 * doesn't move a shelf away from the person who asked for it.
 * Kept small and on its own on purpose: a registry of identities that aren't real users may take it over.
 */
export async function isPerforceUser(p4: PerforceContext, name: string): Promise<boolean> {
	if (!isValidUserName(name)) {
		return false
	}
	try {
		const record = await p4.getUserStrict(name)
		return !!record && typeof record.User === 'string' && record.User.toLowerCase() === name.toLowerCase()
	}
	catch {
		return true
	}
}

// One workspace by its exact name (edge servers included; the same case first), or null when there's
// none. A name with wildcards matches nothing: it may come from a caller.
export async function getWorkspaceByName(p4: PerforceContext, name: string): Promise<ClientSpec | null> {
	if (!name || /[*%@#]|\.\.\./.test(name)) {
		return null
	}
	const found: ClientSpec[] = await p4.find_workspace_by_name(name)
	return found.find(ws => ws.client === name)
		|| found.find(ws => typeof ws.client === 'string' && ws.client.toLowerCase() === name.toLowerCase())
		|| null
}

export async function getWorkspacesForUser(p4: PerforceContext, user: string) {
	return (await p4.find_workspaces(user))
		.filter(ws => !USER_WORKSPACE_EXCLUDE_PATTERNS.some(entry => ws.client.match(entry)))
}

export async function chooseBestWorkspaceForUser(p4: PerforceContext, user: string, stream?: string) {
	const workspaces: ClientSpec[] = await getWorkspacesForUser(p4,user)

	if (workspaces.length > 0) {
		workspaces.sort((a,b) => b.Access - a.Access)
		let targetWorkspace: ClientSpec | undefined

		// if this is a stream branch, do some better match-up
		if (stream) {
			const branch_stream = stream.toLowerCase()
			// find the stream with the closest match
			let target_match = 0
			for (let def of workspaces) {
				const defStream = def.Stream ? def.Stream.toLowerCase() : ''
				const matchlen = def.Stream ? matchPrefix(defStream, branch_stream) : 0
				if (matchlen == branch_stream.length && matchlen == defStream.length) {
					if (await p4.getWorkspaceEdgeServer(def.client) !== false) {
						return def
					}
				}
				else if (matchlen > target_match || !targetWorkspace) {
					// better prefix match, or no reachable default found yet
					if (await p4.getWorkspaceEdgeServer(def.client) !== false) {
						if (matchlen > target_match) {
							target_match = matchlen
						}
						targetWorkspace = def
					}
				}
			}
		}
		else {
			for (const def of workspaces) {
				if (await p4.getWorkspaceEdgeServer(def.client) !== false) {
					return def
				}
			}
		}
		return targetWorkspace
	}

	return undefined
}