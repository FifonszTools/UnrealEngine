// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

export interface MCPToolSchema {
	type: 'object'
	properties: {[key: string]: any}
	required?: string[]
	additionalProperties: false
}

export interface MCPToolAnnotations {
	readOnlyHint: boolean
	destructiveHint?: boolean
}

export interface MCPTool {
	name: string
	description: string
	inputSchema: MCPToolSchema
	annotations: MCPToolAnnotations
}

const READ: MCPToolAnnotations = {readOnlyHint: true}
const WRITE: MCPToolAnnotations = {readOnlyHint: false, destructiveHint: false}
const DESTRUCTIVE: MCPToolAnnotations = {readOnlyHint: false, destructiveHint: true}

const MIN_CL = 1
const MAX_CL = 2147483647
const MAX_TEXT = 1024

const clArg = {type: 'integer', minimum: MIN_CL, maximum: MAX_CL, description: 'Changelist number.'}
const botArg = {type: 'string', description: "Bot name."}
const nodeArg = {type: 'string', description: "Branch/node name within the bot."}
const targetArg = {
	type: 'string',
	description: 'Target branch the merge is blocked on, as named in the conflict. This is the edge target, not a depot path.'
}

// Which arguments each operation needs on top of the schema's own `required`. The
// operation enums below are derived from these, so an operation cannot be offered
// without stating its requirements, and mcp-dispatch enforces the same table.
export const NODE_OP_REQUIRES: {[op: string]: string[]} = {
	pause: ['msg'],
	unpause: [],
	retry: [],
	reconsider: ['cl'],
	acknowledge: ['cl'],
	unacknowledge: ['cl']
}

// Operations whose Slack post a privileged caller (an agent moving an edge often) may leave
// out with silent: true. They are logged as usual.
export const SILENT_EDGE_OPS = ['pause', 'unpause', 'set_last_cl', 'set_temp_gate', 'remove_temp_gate']
export const SILENT_NODE_OPS = SILENT_EDGE_OPS.filter(op => op in NODE_OP_REQUIRES)
function silentArg(ops: string[]) {
	return {type: 'boolean', description: `Optional, privileged callers only. For ${ops.join(', ')}: true to make no Slack post about it (the operation is logged as usual).`}
}

export const EDGE_OP_REQUIRES: {[op: string]: string[]} = {
	pause: ['msg'],
	unpause: [],
	retry: [],
	reconsider: ['cl'],
	acknowledge: ['cl'],
	unacknowledge: ['cl'],
	skip: ['cl', 'reason'],
	set_last_cl: ['cl', 'reason'],
	set_gate_cl: ['cl', 'reason'],
	set_temp_gate: ['cl', 'reason'],
	remove_temp_gate: ['reason']
}

const STATUS_VIEW_TEXT = "By default a blockage's additionalInfo holds counts only (fileCount, conflictCount, hasUnknownConflicts, exclusiveFileCount), lockHolders (the Perforce users holding the locked files) and roboMergeHoldsLocks (true when any of them is open in a workspace RoboMerge itself merges in: it releases those itself, so wait for its retry rather than execute_unlock; left out when some holders could not be looked up and none of the others is RoboMerge's); its message is the failure kind. A Commit failure also has commitError, the submit trigger's error (as posted to the blockage's Slack thread). A refused shelfSubmit's message goes only to the one who asked for it."
const viewArg = {type: 'string', enum: ['ux', 'detail', 'full'], description: "Optional. ux (the default): as above. detail: also each blockage's file-level detail (the merge's description and file list, the conflicted files, every locked file and its holder), lists capped at 100 with how many were left out, and RoboMerge's notes in the message (such as a partial merge, or no retry). It is given only if the caller's Perforce account could read the change (admins always); otherwise the default. Workspace names and p4's own output (the resolve text, the integrate errors; commitError aside) are for admins only. full: the whole stored status, uncapped, for admins only."}

export const MCP_TOOLS: MCPTool[] = [
	{
		name: 'get_branches',
		description: 'List all RoboMerge bots and their monitored branches with status. Returns each branch\'s active state, pause state, conflicts, and edges. Results are filtered to the branches the calling user is permitted to see. ' + STATUS_VIEW_TEXT,
		inputSchema: {type: 'object', properties: {view: viewArg}, additionalProperties: false},
		annotations: READ
	},
	{
		name: 'get_branch',
		description: 'Get detailed status for a specific branch including conflicts, edges, queue, and pause state. Pass edge to get only that edge and its conflicts, without the branch definition: a much smaller answer for a caller watching one edge. ' + STATUS_VIEW_TEXT,
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				branch: {type: 'string', description: "Branch/node name within the bot (e.g. 'Main')."},
				edge: {type: 'string', description: "Optional target branch name (e.g. 'Dev-AI-Experiments'): return only this edge and the conflicts that target it."},
				view: viewArg,
				brief: {type: 'boolean', description: 'No longer needed: counts only is now the default. Accepted and ignored.'}
			},
			required: ['bot', 'branch'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'trace_route',
		description: 'Trace the route the bots would merge a changelist along, from the branch it was submitted in (or, for a pending or shelved changelist, the branch it would be submitted in) to another branch, worked out as track_change projects pending merges, with the current branchmaps. Lists each branch the change merges out of on the way, with its stream and last processed CL. A merge shelved for someone to finish by hand (~) is followed on, as the change goes once it is submitted. Merges into or out of branches you cannot see are not followed, so a change that only gets there through one is reported as not reaching the target.',
		inputSchema: {
			type: 'object',
			properties: {
				cl: clArg,
				from: {type: 'string', description: 'The branch the changelist was (or would be) submitted in: a branch name, bot:branch, or stream path.'},
				to: {type: 'string', description: 'The branch to trace to: a branch name, bot:branch, or stream path.'}
			},
			required: ['cl', 'from', 'to'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'track_change',
		description: 'Track a changelist through the RoboMerge merge graph: changes, the CLs it has been merged as; pending, the merges still to come as the bots would work them out, each with a state and a reason (what it waits on); statusAsOf, how old the bot status behind them is. A pending or shelved changelist has no history: changes lists only it (in each stream its files are in), notSubmittedMessage says so, and pending shows where it would merge once submitted. One with no files RoboMerge can see, or none in a branch it monitors, is refused with the reason.',
		inputSchema: {
			type: 'object',
			properties: {
				cl: clArg,
				projection: {type: 'string', enum: ['none', 'next', 'full'], description: 'Optional. next (the default): the merges out of the nodes the change has reached. full: also the merges after those, each with state after. none: no pending.'}
			},
			required: ['cl'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'preview',
		description: 'Preview what merge operations RoboMerge would perform for a given changelist, without performing them. Shows which targets would receive the change.',
		inputSchema: {
			type: 'object',
			properties: {
				cl: clArg,
				bot: {type: 'string', description: 'Optional: restrict the preview to a single bot.'}
			},
			required: ['cl'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'is_running',
		description: 'Check whether a specific RoboMerge bot is currently running. Returns true or false.',
		inputSchema: {
			type: 'object',
			properties: {bot: botArg},
			required: ['bot'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'whoami',
		description: 'Return the calling user\'s RoboMerge identity: username, display name, the RoboMerge tags their Okta groups resolved to, and (admins only) the group keys RoboMerge knows about. Use this to diagnose why a branch or operation is not visible.',
		inputSchema: {type: 'object', properties: {}, additionalProperties: false},
		annotations: READ
	},
	{
		name: 'list_log_sources',
		description: 'List the RoboMerge logs the calling user may read: each visible bot with its nodes and the edges leaving each node, plus whether the server log (lines not tied to any bot) is readable. Use these names with get_logs.',
		inputSchema: {type: 'object', properties: {}, additionalProperties: false},
		annotations: READ
	},
	{
		name: 'get_logs',
		description: 'Read RoboMerge log lines: every bot the caller can see together (the default), one bot (optionally narrowed to a node, or one of its edges), or the server log alone. Only logs the caller may read are returned, and paths the caller has no Perforce access to are masked. Without since, returns the newest lines, and more=true means older lines were left out. Pass the returned nextSince and epoch back as since and epoch to read only what was logged after that; then more=true means more lines are waiting after nextSince, and gap=true means some lines after your cursor were dropped from the buffer before you read them.',
		inputSchema: {
			type: 'object',
			properties: {
				bot: {type: 'string', description: 'Bot name, from list_log_sources. Omit to read all visible bots together.'},
				server: {type: 'boolean', description: 'Read only the server log (lines not tied to any bot). Only when list_log_sources says server is true.'},
				node: {type: 'string', description: 'Only lines for this node and the edges leaving it.'},
				edge: {type: 'string', description: 'Only lines for this edge. Needs node.'},
				minLevel: {type: 'string', enum: ['error', 'warn', 'info', 'troubleshoot', 'verbose', 'debug', 'silly'], description: 'Least severe level to include. Default: everything.'},
				since: {type: 'integer', minimum: 0, description: 'The nextSince from a previous call.'},
				epoch: {type: 'integer', minimum: 0, description: 'The epoch from a previous call, so a server restart is noticed.'},
				limit: {type: 'integer', minimum: 1, maximum: 500, description: 'Most lines to return (default 200).'}
			},
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'get_p4_tasks',
		description: 'List the Perforce commands RoboMerge is running right now, oldest first, each with its start time and the bot, node and edge it is for when known. Only commands the caller could read in the logs are listed, and paths the caller has no Perforce access to are masked. A snapshot: finished commands are gone. The start time includes waiting for a Perforce connection and any retries.',
		inputSchema: {type: 'object', properties: {}, additionalProperties: false},
		annotations: READ
	},
	{
		name: 'get_workspaces',
		description: 'List the calling user\'s Perforce workspaces on a given server. The serverId identifies the PERFORCE SERVER to enumerate, not a user — the user is taken from the authenticated session.',
		inputSchema: {
			type: 'object',
			properties: {
				serverId: {type: 'string', description: 'Perforce server ID to enumerate workspaces on.'}
			},
			required: ['serverId'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'verify_backout',
		description: 'Check whether a changelist can be backed out, without changing anything. Returns the file count and aggregated warnings. File paths, the changelist description, and the per-file list are deliberately not returned. Run this before execute_backout.',
		inputSchema: {
			type: 'object',
			properties: {
				cl: clArg,
				serverId: {type: 'string', description: 'Optional: Perforce server ID the CL lives on.'}
			},
			required: ['cl'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'verify_stomp',
		description: 'Check whether a blocked merge can be resolved by stomping the target files, without changing anything. Returns the files that would be overwritten, whether every remaining conflict is binary, and a Swarm URL when one applies. Stomping is only permitted when the remaining conflicts are all binary — read remainingAllBinary before calling execute_stomp. On a large changelist the result may come back in limited mode, without per-revision detail.',
		inputSchema: {
			type: 'object',
			properties: {bot: botArg, node: nodeArg, cl: clArg, target: targetArg},
			required: ['bot', 'node', 'cl', 'target'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'verify_unlock',
		description: 'Check whether the exclusive file locks blocking a merge can be released, without changing anything. Returns the locked files with the user and workspace holding each, and whether the request is valid. Run this before execute_unlock.',
		inputSchema: {
			type: 'object',
			properties: {bot: botArg, node: nodeArg, cl: clArg, target: targetArg},
			required: ['bot', 'node', 'cl', 'target'],
			additionalProperties: false
		},
		annotations: READ
	},
	{
		name: 'node_op',
		description: `Execute an operation on a RoboMerge branch (node). Available operations:

- **pause**: Manually pause merges on a branch. Requires 'msg' (reason).
- **unpause**: Resume a manually paused branch.
- **retry**: Retry a blocked merge. Unblocks the branch and re-attempts the failed merge.
- **reconsider**: Queue a changelist for re-evaluation for all of its targets from this branch. Requires 'cl'. Use edge_op reconsider for one edge, or to name the workspace a conflict shelf goes in.
- **acknowledge**: Acknowledge a blockage of the branch itself, such as a syntax error (marks it as seen, does not resolve). Requires 'cl'. A merge conflict blocks an edge, not the branch: acknowledge it with edge_op.
- **unacknowledge**: Remove acknowledgement from a blockage of the branch itself. Requires 'cl'.

GOVERNANCE: These operations affect merge pipelines across the organization. Pause/unpause affect all developers merging through the branch. Use with care.`,
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				node: {type: 'string', description: "Branch/node name within the bot (e.g. 'Main')."},
				operation: {
					type: 'string',
					description: 'Operation to execute.',
					enum: Object.keys(NODE_OP_REQUIRES)
				},
				cl: {type: 'integer', minimum: MIN_CL, maximum: MAX_CL, description: 'Changelist number. Required for reconsider, acknowledge, unacknowledge.'},
				msg: {type: 'string', maxLength: MAX_TEXT, description: 'Reason. Required for pause.'},
				silent: silentArg(SILENT_NODE_OPS)
			},
			required: ['bot', 'node', 'operation'],
			additionalProperties: false
		},
		annotations: WRITE
	},
	{
		name: 'edge_op',
		description: `Execute an operation on a RoboMerge edge (the merge path between two branches). Available operations:

- **pause**: Manually pause merges on this edge. Requires 'msg' (reason).
- **unpause**: Resume a manually paused edge.
- **retry**: Retry a blocked edge merge.
- **reconsider**: Queue a changelist for re-evaluation on this edge only. Requires 'cl'. Optional 'workspace': where the shelf goes if the merge conflicts, a workspace on the edge's target stream, which must be the caller's own unless the caller is privileged; its owner owns the shelf. A privileged agent whose gateway identity owns no workspace passes one its service account owns (from its own configuration: get_workspaces lists only the caller's). Without it RoboMerge picks one of the requester's workspaces; a requester who isn't a Perforce user gets no shelf. This returns once queued; on a conflict the shelf is a pending changelist whose description holds '#ROBOMERGE-CONFLICT from-shelf', in that workspace (p4 changes -s pending -c <workspace>, on the workspace's server), or, if it couldn't be moved there, still on that server, owned by the workspace's owner (p4 changes -s pending -u <owner>).
- **acknowledge**: Acknowledge a conflict blocking this edge (marks it as seen, does not resolve). Requires 'cl', the blocked changelist. Other edges blocked by the same changelist are not affected.
- **unacknowledge**: Remove acknowledgement from a conflict blocking this edge. Requires 'cl'.
- **skip**: Skip the changelist blocking this edge, so it is never merged to the target, and clear the blockage (a manual pause stays). Requires 'cl' (the blocked changelist) and 'reason'; 'skipReasonCode' is optional. Refused unless this edge is blocked at that changelist, allows skipping, and the changelist has not already been merged to the target (by a stomp, approve, submitted shelf or the like) while the edge waits to pick it up.
- **set_last_cl**: Force the last processed CL on an edge. Requires 'cl' and 'reason'. WARNING: This skips changelists — changes between the old and new CL will NOT be merged. To skip a blocked changelist use skip.
- **set_gate_cl**: Set the gate CL for an edge. Requires 'cl' and 'reason'.
- **set_temp_gate**: Hold this edge at a CL temporarily, without changing the configured gate. Requires 'cl' and 'reason'.
- **remove_temp_gate**: Lift a temporary gate so merges resume from the configured gate. Requires 'reason'.

GOVERNANCE: set_last_cl is particularly dangerous as it can cause changelists to be silently skipped. Only use when you understand the implications.`,
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				node: {type: 'string', description: 'Source branch/node name.'},
				edge: {type: 'string', description: 'Target edge name (the branch being merged to).'},
				operation: {
					type: 'string',
					description: 'Operation to execute.',
					enum: Object.keys(EDGE_OP_REQUIRES)
				},
				cl: {type: 'integer', minimum: MIN_CL, maximum: MAX_CL, description: 'Changelist number. Required for every operation except pause, unpause, retry and remove_temp_gate.'},
				msg: {type: 'string', maxLength: MAX_TEXT, description: 'Reason. Required for pause.'},
				reason: {type: 'string', maxLength: MAX_TEXT, description: 'Reason. Required for skip, set_last_cl, set_gate_cl, set_temp_gate and remove_temp_gate.'},
				workspace: {type: 'string', minLength: 1, maxLength: 255, description: "For reconsider: the workspace a conflict shelf goes in, on the edge's target stream; the caller's own unless privileged. Its owner owns the shelf."},
				skipReasonCode: {
					type: 'string',
					enum: ['willredo', 'notrelevant'],
					description: "For skip: 'willredo' if the change will be redone by hand in the target, 'notrelevant' if the target does not need it."
				},
				acknowledgeAs: {
					type: 'string',
					maxLength: 120,
					description: "For acknowledge: record this Slack user mention (<@U012345|Name>) as the acknowledger instead of your user, so nags reach that Slack user: for an automated resolver whose Slack bot isn't its Perforce user's email."
				},
				silent: silentArg(SILENT_EDGE_OPS)
			},
			required: ['bot', 'node', 'edge', 'operation'],
			additionalProperties: false
		},
		annotations: DESTRUCTIVE
	},
	{
		name: 'execute_backout',
		description: 'Back out a changelist. This submits a revert through RoboMerge\'s Perforce connection and changes the depot. You MUST run verify_backout first and read its warnings. A blocking warning cannot be overridden and this will refuse. A non-blocking warning must be acknowledged: decide whether it is acceptable, then repeat the request passing those warning kinds in acknowledge. If you do not, this refuses and tells you which kinds are outstanding. Backout may also be refused because you are not permitted or because bot or node policy disables it; the refusal does not say which.',
		inputSchema: {
			type: 'object',
			properties: {
				cl: clArg,
				serverId: {type: 'string', description: 'Optional: Perforce server ID the CL lives on.'},
				acknowledge: {type: 'string', description: 'Comma-separated warning kinds from verify_backout that you have read and accept, e.g. "not-original,version-file". Required when verify_backout reported non-blocking warnings. Only acknowledge a kind you have actually considered.'}
			},
			required: ['cl'],
			additionalProperties: false
		},
		annotations: DESTRUCTIVE
	},
	{
		name: 'execute_stomp',
		description: 'Resolve a blocked merge by overwriting the target files with the source revisions, then submit. This discards work committed to the target branch and cannot be undone through RoboMerge. Run verify_stomp first: this refuses unless every remaining conflict is binary, and the authors of the overwritten changes are notified. Only the target files listed by verify_stomp are affected.',
		inputSchema: {
			type: 'object',
			properties: {bot: botArg, node: nodeArg, cl: clArg, target: targetArg},
			required: ['bot', 'node', 'cl', 'target'],
			additionalProperties: false
		},
		annotations: DESTRUCTIVE
	},
	{
		name: 'execute_unlock',
		description: 'Release the exclusive file locks blocking a merge. This revokes locks held by other users on their own workspaces, so their in-progress edits can no longer be submitted against those files. Run verify_unlock first to see who holds them.',
		inputSchema: {
			type: 'object',
			properties: {bot: botArg, node: nodeArg, cl: clArg, target: targetArg},
			required: ['bot', 'node', 'cl', 'target'],
			additionalProperties: false
		},
		annotations: DESTRUCTIVE
	},
	{
		name: 'create_shelf',
		description: 'Shelve a blocked merge into one of the caller\'s own Perforce workspaces so the conflict can be resolved by hand. The workspace must belong to the caller (a privileged caller may name anyone\'s; its owner owns the shelf) and should match the target stream: read serverID from get_branch, pass it to get_workspaces, and choose from those. Fails when the node has no conflicts.',
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				node: nodeArg,
				cl: clArg,
				target: targetArg,
				workspace: {type: 'string', minLength: 1, maxLength: 255, description: "One of the caller's own workspaces, from get_workspaces."},
				skipAfterShelf: {
					type: 'boolean',
					description: 'Also skip the changelist on this edge once the shelf is created. This leaves the change unmerged, so the shelf is the only remaining record of it.'
				}
			},
			required: ['bot', 'node', 'cl', 'target', 'workspace'],
			additionalProperties: false
		},
		annotations: WRITE
	},
	{
		name: 'submit_shelf',
		description: `Submit a shelf that resolves a blockage. The caller integrates the blocked changelist into the target stream in its own workspace, resolves it, and shelves the result in a pending changelist. RoboMerge takes the shelf as the merge: it unshelves it into its own changelist and submits it with the usual attribution, so the blockage clears. Only for an edge blocked on this changelist by a merge conflict, a commit failure (e.g. a submit trigger rejected the merge: fix its files or the shelf's description), a stomp backout restore, an integration error (where the caller's own integrate gets through, or the caller makes by hand what p4 won't integrate, such as a move out of the target's view), or an exclusive check-out (often a conflicted merge whose retry found its exclusive files open in the resolver's own workspace; if they are still locked when RoboMerge submits, the submit is refused), and only for callers who may act on the blockage (who can see the bot with write access, as for acknowledge or skip). Never on an edge with disallowShelfSubmit. A conflict's ops.submitShelf in get_branch or get_branches says whether this caller may submit a shelf for it. The shelf must integrate every file of the changelist (null merge any the resolution drops: for a file the target doesn't have, accept yours on its branch resolve, integrating with -Rb if p4 would branch it instead; a move p4 won't integrate is taken as the caller shelved it), unless acceptPartial is given, when files it leaves out are not merged by this request (a later reconsider of the changelist, or a RoboMerge restart before the edge moves past it, merges them). It must have nothing left to resolve, keep to the target stream, and be shelved against the target's current revisions; it may also edit other target files. The merge's description is the shelf's (any #ROBOMERGE lines in it are dropped), with RoboMerge's tags added as for any merge; a shelf with no description of its own gets the changelist's. The description is read when the request is made: edit it before calling, not after. The merge is attributed to the changelist's author; the caller becomes its owner unless resolvedBy is given. A request that isn't allowed (disallowShelfSubmit, approval-gated or cross-server, caller not permitted, not blocked on this changelist by one of those, shelf missing, empty or outside the target stream) is refused at once; otherwise this returns as soon as the shelf is queued. The outcome is then recorded on the conflict as shelfSubmit (state queued, submitted with submittedCl, or refused with the reason; a refused shelf leaves the edge blocked, and a request is also refused if RoboMerge restarts before running it): poll get_branch. Once RoboMerge picks up the submitted merge the conflict, and its status, go away: if the last status seen was queued or submitted, that means submitted (unless someone else skipped or stomped the changelist meanwhile). RoboMerge then tries to delete the shelf. A failure is also sent to the caller by DM or email.`,
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				node: {type: 'string', description: 'Source branch/node name.'},
				edge: {type: 'string', description: 'Target edge name (the branch being merged to), as named in the conflict.'},
				cl: {...clArg, description: 'The blocked changelist, as named in the conflict.'},
				shelfCl: {...clArg, description: 'The pending changelist holding the resolved shelf.'},
				resolvedBy: {type: 'string', maxLength: 120, description: 'For an automated resolver: its name (letters, digits, spaces and . _ - ( ) only), or its Slack user mention (<@U012345|Name>, the same link as an edge\'s resolver) so RoboMerge\'s Slack posts credit it with a link. Recorded as "#ROBOMERGE-CONFLICT resolved by <name>" (a mention\'s name). When given, the caller does not become the owner of the merge and needs no Perforce user.'},
				acceptPartial: {type: 'boolean', description: 'The shelf is the whole resolution even though it leaves files of the changelist out: this request does not merge those files, and the blockage clears once the shelf is submitted (a later reconsider of the changelist, or a RoboMerge restart before the edge moves past it, merges them). Without it, a shelf that leaves any file out is refused.'}
			},
			required: ['bot', 'node', 'edge', 'cl', 'shelfCl'],
			additionalProperties: false
		},
		annotations: WRITE
	},
	{
		name: 'submit_shelf_as',
		description: `Submit any shelf to the stream it is in, such as a build fix, with no blockage behind it. RoboMerge unshelves it into its own changelist, submits it and makes the named Perforce user its owner, then tries to delete the shelf. Only for privileged callers (agents such as ART), and only if every shelved file is in one stream that a RoboMerge branch the caller can see manages. Not for resolving a blocked merge: use submit_shelf, as a shelf whose description has #ROBOMERGE-SOURCE is refused. The shelf must have nothing left to resolve, be shelved against the stream's current revisions, and not be restricted. The description is the shelf's, without any #ROBOMERGE- tags (including #ROBOMERGE-OWNER) or source lines such as Merge-CL, plus "#ROBOMERGE-AUTHOR: <user>" and "#ROBOMERGE-SUBMITTED-BY: <caller>"; #ROBOMERGE: commands in it are honoured as the change merges on, and a shelf whose commands RoboMerge can't parse is refused. Answers once the shelf is submitted (with submittedCl and a message, which says if the owner could not be changed) or refused with the reason.`,
		inputSchema: {
			type: 'object',
			properties: {
				shelfCl: {...clArg, description: 'The pending changelist holding the shelf.'},
				user: {type: 'string', maxLength: 64, description: 'Perforce user who will own the submitted changelist. Must exist.'},
				serverId: {type: 'string', description: 'Optional: Perforce server ID the shelf lives on.'}
			},
			required: ['shelfCl', 'user'],
			additionalProperties: false
		},
		annotations: WRITE
	},
	{
		name: 'schedule_shelves',
		description: `Schedule shelves holding merges you prepared for changes an edge hasn't reached yet, one per change. Only for privileged callers (agents such as ART). When the edge reaches a scheduled change it takes the shelf as its merge of that change instead of integrating it, and doesn't block on a conflict: it unshelves it into its own changelist, merges any file shelved against an older revision than head up to head (resolve -am: the batch's earlier changes have landed by then), checks the shelf integrates every file of the change as submit_shelf does (unless acceptPartial), and submits it with the usual attribution. Its last CL then moves past the change as for any merge, and RoboMerge tries to delete the shelf. The description is the change's, with RoboMerge's tags as for any merge, plus "#ROBOMERGE-CONFLICT resolved by <resolvedBy>" if conflict is set and "#ROBOMERGE-FIXED by <resolvedBy>" if fixed is set, or "#ROBOMERGE-CONFLICT scheduled by <resolvedBy>" if neither is. The shelf's own description isn't used: lines the merge needs that the change doesn't have (such as another #okforgithub for files the shelf adds) go in descriptionLines, after the change's text. Changes with no shelf merge as usual. The edge stops where it always does: at a temporary gate, or a blockage. If a shelf can't be taken (conflicts left after the merge to head, Perforce refuses the submit, it doesn't integrate the whole change), the edge blocks on that change with the reason, and nothing after it lands until the blockage is dealt with: schedule a new shelf for the change and retry, unschedule it and retry so the change merges as usual, or skip, stomp or submit_shelf as for any blockage. Scheduling a change already scheduled replaces its shelf; scheduling adds to what is scheduled. Refused at once if the edge doesn't take shelves (disallowShelfSubmit, approval-gated or cross-server); each entry is refused if its change isn't ahead of the edge's last CL, or its shelf is missing, empty or outside the target stream. Answers with each entry's outcome. get_branch shows an edge's scheduledShelves: each is scheduled, or refused with the reason (the reason only to who scheduled it, and admins). An entry is gone once its shelf lands, its change is skipped, or the edge's last CL passes it. Scheduled shelves survive a restart.`,
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				node: {type: 'string', description: 'Source branch/node name.'},
				edge: {type: 'string', description: 'Target edge name (the branch being merged to).'},
				shelves: {
					type: 'array',
					minItems: 1,
					description: 'One entry per change to schedule.',
					items: {
						type: 'object',
						properties: {
							cl: {...clArg, description: 'A change in the source branch, ahead of the edge\'s last CL.'},
							shelfCl: {...clArg, description: 'The pending changelist holding its merge to the target.'},
							conflict: {type: 'boolean', description: 'The shelf resolves a merge conflict: adds "#ROBOMERGE-CONFLICT resolved by <resolvedBy>".'},
							fixed: {type: 'boolean', description: 'The shelf fixes what the merge broke: adds "#ROBOMERGE-FIXED by <resolvedBy>".'},
							acceptPartial: {type: 'boolean', description: 'As for submit_shelf: the shelf is the whole merge even though it leaves files of the change out.'},
							descriptionLines: {type: 'array', items: {type: 'string', pattern: '^[^\\r\\n]*\\S[^\\r\\n]*$'}, description: 'Lines added to the merge\'s description after the change\'s own text. RoboMerge writes @ as [at], as in the change\'s text. Each must be one line of plain text. Refused: a #ROBOMERGE command or tag (or a misspelling of one), a tag RoboMerge rewrites (#codereview, #fyi, #rn, ...), [NULL MERGE], a backout marker, or a source tag such as Merge-CL:. Shown in get_branch only to who scheduled it, and admins.'}
						},
						required: ['cl', 'shelfCl'],
						additionalProperties: false
					}
				},
				resolvedBy: {type: 'string', maxLength: 120, description: 'As for submit_shelf: your name (letters, digits, spaces and . _ - ( ) only) or Slack user mention, credited in the description. When given, you don\'t become the owner of the merges and need no Perforce user.'}
			},
			required: ['bot', 'node', 'edge', 'shelves'],
			additionalProperties: false
		},
		annotations: WRITE
	},
	{
		name: 'unschedule_shelves',
		description: 'Drop shelves scheduled with schedule_shelves, so their changes merge as usual. Only for privileged callers. Pass cls, or all: true for every shelf scheduled on the edge. Answers with the CLs dropped. A blockage on a change whose shelf was refused stays until retried.',
		inputSchema: {
			type: 'object',
			properties: {
				bot: botArg,
				node: {type: 'string', description: 'Source branch/node name.'},
				edge: {type: 'string', description: 'Target edge name (the branch being merged to).'},
				cls: {type: 'array', minItems: 1, items: clArg, description: 'The changes whose shelves to drop.'},
				all: {type: 'boolean', description: 'true to drop every shelf scheduled on the edge.'}
			},
			required: ['bot', 'node', 'edge'],
			additionalProperties: false
		},
		annotations: DESTRUCTIVE
	}
]

export function findTool(name: string): MCPTool | undefined {
	return MCP_TOOLS.find(t => t.name === name)
}
