// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// What branch status shows each caller. Status is built from live bot state, which carries far more
// than anyone reads: a blockage holds RoboMerge's whole describe and resolve output (the change's
// description, every file, the raw resolve text, workspace names), def the whole branch config.
//
//   ux     (default) only what the web page and normal tool callers read, built field by field.
//          A Commit failure's commitError is the one piece of p4 output in it: the submit
//          trigger's error, which RoboMerge also posts to the blockage's Slack thread.
//   detail a blockage's file-level detail as well, capped. A change's description and files go
//          only to an admin, or to a viewer whose Perforce account could read the change;
//          workspaces and p4's own output only to admins.
//   full   the whole object, for admins only (enforced by the caller).

import { isOwnWorkspace } from './own-workspaces'
import { BranchStatus } from './status-types'

export type StatusView = 'ux' | 'detail' | 'full'
export const STATUS_VIEWS: readonly StatusView[] = ['ux', 'detail', 'full']

export interface StatusViewer {
	who: string
	isAdmin: boolean
	// Whether the viewer's Perforce account has any access under the path. Only asked for the
	// detail view, at most once per blockage.
	canSee?: (serverID: string | undefined, path: string) => Promise<boolean>
}

const MAX_LIST = 100
const MAX_CONFLICTS_TEXT = 10000

const NODE_KEYS = ['bot', 'display_name', 'last_cl', 'headCL', 'serverID', 'swarmURL',
	'is_active', 'is_available', 'is_blocked', 'is_paused', 'status_msg', 'status_since',
	'lastBlockage', 'retry_cl', 'deferred_cl', 'deferred_visible', 'owner_change_hold', 'queue', 'tick_count']

const EDGE_KEYS = ['name', 'display_name', 'target', 'targetStream', 'rootPath', 'last_cl', 'headCL',
	'serverID', 'swarmURL', 'is_active', 'is_available', 'is_blocked', 'is_paused', 'status_msg',
	'status_since', 'lastBlockage', 'retry_cl', 'deferred_cl', 'deferred_visible',
	'num_changes_remaining', 'num_changes_remaining_bound', 'lastGoodCL', 'lastGoodCLPath',
	'lastGoodCLJobLink', 'lastGoodCLDate', 'waitingForCISLink', 'temporaryGateCL', 'temporaryGateDate',
	'temporaryGateReason', 'gateClosedMessage', 'gateUnreadable', 'nextWindowOpenTime', 'windowBypass', 'disallowSkip', 'resolver']

// visibility stays: the web process filters on it again
const DEF_KEYS = ['name', 'upperName', 'displayName', 'rootPath', 'stream', 'visibility', 'aliases', 'isMonitored',
	'uniqueBranch', 'flowsTo', 'forceFlowTo', 'blockAssetTargets', 'graphFilteredTargets']

const BLOCKAGE_KEYS = ['type', 'change', 'sourceCl', 'owner', 'author', 'acknowledger', 'acknowledgedAt',
	'startedAt', 'endsAt', 'targetBranchName', 'targetStream', 'ops', 'retryDisabledReason', 'commitError']

const MANUAL_PAUSE_KEYS = ['type', 'owner', 'message', 'startedAt']

const CONFLICT_KEYS = ['cl', 'sourceCl', 'target', 'targetStream', 'kind', 'author', 'owner', 'ops',
	'nagCount', 'slackLinks', 'disableStompReason']

const SHELF_SUBMIT_KEYS = ['shelfCl', 'by', 'requestedBy', 'state', 'submittedCl']
const SCHEDULED_SHELF_KEYS = ['cl', 'shelfCl', 'resolvedBy', 'requestedBy', 'conflict', 'fixed', 'acceptPartial', 'state']

function pick(obj: any, keys: string[]): any {
	const out: any = {}
	for (const key of keys) {
		if (obj[key] !== undefined) {
			out[key] = obj[key]
		}
	}
	return out
}

function sameUser(a: any, b: string) {
	return typeof a === 'string' && a.toLowerCase() === b.toLowerCase()
}

function capped(holder: any, key: string, list: any[]) {
	holder[key] = list.slice(0, MAX_LIST)
	if (list.length > MAX_LIST) {
		holder[`${key}Omitted`] = list.length - MAX_LIST
	}
}

function makeDef(def: any) {
	const out = pick(def, DEF_KEYS)
	// the graph reads config.graphNodeColor, and edgeProperties for every flow, without checking either is there
	out.config = def.config && def.config.graphNodeColor ? { graphNodeColor: def.config.graphNodeColor } : {}
	// makeBranchDef spreads the Map into [target, EdgeOptions] pairs
	if (Array.isArray(def.edgeProperties)) {
		out.edgeProperties = def.edgeProperties
			.filter((entry: any) => Array.isArray(entry))
			.map(([target, props]: [string, any]) => [target, props && props.lastGoodCLPath ? { lastGoodCLPath: props.lastGoodCLPath } : {}])
	}
	return out
}

function filesOf(info: any): string[] {
	const fromDescribe = info.describeResult && Array.isArray(info.describeResult.entries)
		? info.describeResult.entries.map((e: any) => e.depotFile) : []
	const fromResolve = info.resolveResult && Array.isArray(info.resolveResult.remainingConflicts)
		? info.resolveResult.remainingConflicts.map((c: any) => c.targetDepotFile || c.fromFile) : []
	const exclusive = Array.isArray(info.exclusiveFiles) ? info.exclusiveFiles.map((f: any) => f.depotPath) : []
	return [...fromDescribe, ...fromResolve, ...exclusive].filter(f => typeof f === 'string' && f.startsWith('//'))
}

/** The deepest folder holding every file, or the root when the files share less than a depot folder. */
export function changeFolder(files: string[], rootPath: string | undefined): string | null {
	const root = rootPath ? rootPath.replace(/\/(\.\.\.)?$/, '') : null
	if (files.length === 0) {
		return root
	}
	let common = files[0].split('/').slice(0, -1)
	for (const file of files.slice(1)) {
		const parts = file.split('/')
		let n = 0
		while (n < common.length && n < parts.length - 1 && common[n] === parts[n]) {
			++n
		}
		common = common.slice(0, n)
	}
	// ['', '', 'Depot', 'Folder'] is //Depot/Folder
	return common.length >= 4 ? common.join('/') : root
}

// Counts, and who holds the locked files
function summaryInfo(info: any) {
	const out: any = {}
	const describe = info.describeResult
	const resolve = info.resolveResult
	if (describe && Array.isArray(describe.entries)) {
		out.fileCount = describe.entries.length
	}
	if (resolve && Array.isArray(resolve.remainingConflicts)) {
		out.conflictCount = resolve.remainingConflicts.length
	}
	if (resolve && resolve.hasUnknownConflicts) {
		out.hasUnknownConflicts = true
	}
	if (Array.isArray(info.exclusiveFiles)) {
		out.exclusiveFileCount = info.exclusiveFiles.length
		const holders = new Set<string>(info.exclusiveFiles
			.map((f: any) => typeof f.user === 'string' ? f.user.toLowerCase() : '').filter(Boolean))
		if (holders.size > 0) {
			out.lockHolders = [...holders]
		}
		// Whether RoboMerge itself holds some, and will release them (so wait rather than unlock).
		// Left out when it can't be known: some holders weren't looked up and none of the rest is RoboMerge.
		const clients = info.exclusiveFiles.map((f: any) => typeof f.client === 'string' ? f.client : '')
		if (clients.some((c: string) => c !== '' && isOwnWorkspace(c))) {
			out.roboMergeHoldsLocks = true
		}
		else if (!clients.includes('')) {
			out.roboMergeHoldsLocks = false
		}
	}
	if (info.limitedInfoMode) {
		out.limitedInfoMode = true
	}
	return out
}

// Admins get the lists and text as stored, capped
function adminDetail(info: any) {
	const out: any = {...summaryInfo(info), ...info}
	if (Array.isArray(info.exclusiveFiles)) {
		capped(out, 'exclusiveFiles', info.exclusiveFiles)
	}
	if (info.describeResult && typeof info.describeResult === 'object') {
		out.describeResult = {...info.describeResult}
		if (Array.isArray(info.describeResult.entries)) {
			capped(out.describeResult, 'entries', info.describeResult.entries)
		}
	}
	if (info.resolveResult && typeof info.resolveResult === 'object') {
		const r: any = {...info.resolveResult}
		if (Array.isArray(r.remainingConflicts)) {
			capped(r, 'remainingConflicts', r.remainingConflicts)
		}
		if (typeof r.conflictsText === 'string' && r.conflictsText.length > MAX_CONFLICTS_TEXT) {
			r.conflictsText = r.conflictsText.slice(0, MAX_CONFLICTS_TEXT)
			r.conflictsTextTruncated = true
		}
		out.resolveResult = r
	}
	return out
}

// A viewer who could read the change: its description and files, but no workspaces and none of
// the raw resolve output
function viewerDetail(info: any) {
	const out = summaryInfo(info)
	const describe = info.describeResult
	if (describe && typeof describe === 'object') {
		out.describeResult = pick(describe, ['user', 'status', 'description', 'path', 'date', 'changeType'])
		if (Array.isArray(describe.entries)) {
			capped(out.describeResult, 'entries', describe.entries.map((e: any) => pick(e, ['depotFile', 'action', 'rev', 'type'])))
		}
	}
	const resolve = info.resolveResult
	if (resolve && typeof resolve === 'object') {
		out.resolveResult = pick(resolve, ['hasUnknownConflicts', 'successfullyParsedConflicts'])
		if (Array.isArray(resolve.remainingConflicts)) {
			capped(out.resolveResult, 'remainingConflicts', resolve.remainingConflicts.map((c: any) =>
				pick(c, ['targetDepotFile', 'fromFile', 'startFromRev', 'endFromRev', 'resolveType', 'resolveFlag', 'contentResolveType'])))
		}
	}
	if (Array.isArray(info.exclusiveFiles)) {
		capped(out, 'exclusiveFiles', info.exclusiveFiles.map((f: any) => pick(f, ['depotPath', 'user'])))
	}
	if (info.disableStompReason) {
		out.disableStompReason = info.disableStompReason
	}
	return out
}

function nonEmpty(obj: any) {
	return Object.keys(obj).length > 0 ? obj : undefined
}

// A blockage message is `${kind}:\n${description}`, where the description is RoboMerge's own notes
// (a partial merge, no retry), each followed by a blank line, then p4's output, which names
// workspaces and local paths. Only admins get p4's output.
export function shownMessage(message: string, withNotes: boolean) {
	const lines = message.split('\n')
	const kind = lines[0].replace(/:$/, '')
	const notes = withNotes ? lines.slice(1).join('\n').split('\n\n').slice(0, -1) : []
	// with notes, keep the `kind:\n` form, which callers split at the first ':'
	return notes.length > 0 ? `${kind}:\n${notes.join('\n\n')}` : kind
}

async function makeBlockage(blockage: any, view: StatusView, viewer: StatusViewer, serverID: string | undefined, rootPath: string | undefined) {
	const out = pick(blockage, BLOCKAGE_KEYS)
	const message = typeof blockage.message === 'string' ? blockage.message : undefined
	const info = blockage.additionalInfo && typeof blockage.additionalInfo === 'object' ? blockage.additionalInfo : null

	let detailed = false
	if (view === 'detail') {
		if (viewer.isAdmin) {
			detailed = true
		}
		else if (viewer.canSee) {
			const folder = changeFolder(info ? filesOf(info) : [], rootPath)
			detailed = !!folder && await viewer.canSee(serverID, `${folder}/...`)
		}
	}

	if (message !== undefined) {
		out.message = viewer.isAdmin && detailed ? message : shownMessage(message, detailed)
	}
	if (info) {
		const shown = !detailed ? summaryInfo(info) : viewer.isAdmin ? adminDetail(info) : viewerDetail(info)
		if (nonEmpty(shown)) {
			out.additionalInfo = shown
		}
	}
	return out
}

function makeConflict(conflict: any, viewer: StatusViewer) {
	const out = pick(conflict, CONFLICT_KEYS)
	const submit = conflict.shelfSubmit
	if (submit) {
		out.shelfSubmit = pick(submit, SHELF_SUBMIT_KEYS)
		// a refusal can name files: only the one who asked sees why
		if (submit.message && (viewer.isAdmin || sameUser(submit.requestedBy || submit.by, viewer.who))) {
			out.shelfSubmit.message = submit.message
		}
	}
	return out
}

function makeScheduledShelf(entry: any, viewer: StatusViewer) {
	const out = pick(entry, SCHEDULED_SHELF_KEYS)
	// as for a refused shelfSubmit: the reason can name files, and the lines a merge adds are its description's
	if (viewer.isAdmin || sameUser(entry.requestedBy, viewer.who)) {
		if (entry.reason) {
			out.reason = entry.reason
		}
		if (entry.descriptionLines) {
			out.descriptionLines = entry.descriptionLines
		}
	}
	return out
}

async function makePauseFields(out: any, holder: any, view: StatusView, viewer: StatusViewer, rootPath: string | undefined) {
	if (holder.blockage) {
		out.blockage = await makeBlockage(holder.blockage, view, viewer, holder.serverID, rootPath)
	}
	if (holder.manual_pause) {
		out.manual_pause = pick(holder.manual_pause, MANUAL_PAUSE_KEYS)
	}
}

/** A branch status as the ux or detail view shows it to this viewer. Leaves the input untouched. */
export async function projectBranchStatus(branch: BranchStatus, view: 'ux' | 'detail', viewer: StatusViewer): Promise<BranchStatus> {
	const src: any = branch
	const out = pick(src, NODE_KEYS)
	if (src.def) {
		out.def = makeDef(src.def)
	}
	await makePauseFields(out, src, view, viewer, src.def && src.def.rootPath)
	if (Array.isArray(src.conflicts)) {
		out.conflicts = src.conflicts.map((c: any) => makeConflict(c, viewer))
	}
	if (src.edges && typeof src.edges === 'object') {
		out.edges = {}
		for (const key of Object.keys(src.edges)) {
			const edge = src.edges[key]
			const edgeOut = pick(edge, EDGE_KEYS)
			if (Array.isArray(edge.scheduledShelves)) {
				edgeOut.scheduledShelves = edge.scheduledShelves.map((entry: any) => makeScheduledShelf(entry, viewer))
			}
			await makePauseFields(edgeOut, edge, view, viewer, edge.rootPath)
			out.edges[key] = edgeOut
		}
	}
	return out
}
