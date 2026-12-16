// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The route a change takes from the branch it is in to another branch, worked out as Track Change projects pending
// merges: every nodebot reached works out its targets as it would, using today's branchmaps.

import { ContextualLogger, sanitizeError } from '../common/logger'
import { DescribeResult, isExecP4Error, PerforceContext } from '../common/perforce'
import { Branch } from './branch-interfaces'
import { BotName, Graph, makeTargetName } from './graph'
import { OperationReturnType } from './ipc'
import { branchStream, fullLiveStatus, LiveStatus, projectPending, ProjectionArgs } from './projection'
import { BotStatusSnapshot } from './query-ipc'
import { roboAnalytics } from './roboanalytics'
import { Status } from './status'
import { isUnderPrefix, notSubmittedFiles } from './trackchange'

/** A branch the change merges out of on the way */
export interface TraceHop {
	name: string
	stream: string
	lastCl?: number
}

export interface TraceRouteArgs {
	graph: Graph
	cl: number
	// a branch name, bot:branch, or stream path
	from: string
	to: string
	// the viewer's tags; without them every branch is visible
	userTags?: Set<string>
	liveStatus: () => Promise<BotStatusSnapshot[]>
	// by default from the source branch's server
	describe?: (serverId: string | undefined, cl: number, maxFiles: number) => Promise<DescribeResult>
	// a change not submitted yet's opened and shelved files; by default as Track Change reads them
	notSubmittedFiles?: (serverId: string | undefined, cl: number, desc: DescribeResult, maxFiles: number) => Promise<string[]>
	// by default once the request has run for TRACE_DEADLINE_MS
	deadlineReached?: () => boolean
	// a branchspec's View lines; by default from the server
	branchView?: ProjectionArgs['branchView']
	logger: ContextualLogger
}

// as Track Change reads them
const TRACE_MAX_FILES = 1000

// under the typical 60s upstream proxy timeout, as Track Change is
const TRACE_DEADLINE_MS = 45_000

function allBranches(graph: Graph) {
	return [...new Set(graph.branchGraphAliases.values())].flatMap(branchGraph => branchGraph.branches)
}

// The branches a name, bot:branch or stream path names, in bots and branches the viewer may see
function branchesNamed(graph: Graph, name: string, visible: (branch: Branch) => boolean) {
	const trimmed = name.trim()
	const isStream = trimmed.startsWith('//')
	const colon = isStream ? -1 : trimmed.indexOf(':')
	const botGraph = colon >= 0 ? graph.branchGraphAliases.get(trimmed.slice(0, colon).toUpperCase()) : undefined
	if (colon >= 0 && !botGraph) {
		return []
	}
	const branchName = trimmed.slice(colon + 1)
	const stream = trimmed.replace(/\/(\.\.\.)?$/, '').toLowerCase()

	const found: Branch[] = []
	for (const branchGraph of botGraph ? [botGraph] : new Set(graph.branchGraphAliases.values())) {
		if (isStream) {
			found.push(...branchGraph.branches.filter(branch => branchStream(branch).toLowerCase() === stream))
		}
		else {
			const branch = branchGraph.getBranch(branchName)
			if (branch) {
				found.push(branch)
			}
		}
	}
	return found.filter(visible)
}

// Whether any visible branch on `fromStream` flows, by any number of steps, to `toStream`
function mayFlowTo(graph: Graph, fromStream: string, toStream: string, visible: (branch: Branch) => boolean) {
	const branches = allBranches(graph).filter(visible)
	const seen = new Set([fromStream])
	const queue = [fromStream]
	while (queue.length > 0) {
		const stream = queue.shift()!
		for (const branch of branches.filter(branch => branchStream(branch).toLowerCase() === stream)) {
			for (const name of branch.flowsTo) {
				const target = branch.parent.getBranch(name)
				const targetStream = target && visible(target) && branchStream(target).toLowerCase()
				if (targetStream === toStream) {
					return true
				}
				if (targetStream && !seen.has(targetStream)) {
					seen.add(targetStream)
					queue.push(targetStream)
				}
			}
		}
	}
	return false
}

/** The branches the change merges out of from `from` until it reaches `to`, or why it doesn't */
export async function traceRoute(args: TraceRouteArgs): Promise<TraceHop[] | string> {
	const start = Date.now()
	const deadlineReached = args.deadlineReached || (() => Date.now() - start > TRACE_DEADLINE_MS)
	const {graph, userTags, logger} = args
	const visible = (branch: Branch) => !userTags
		|| (Status.includeBranch(branch.visibility, userTags, logger) && Status.includeBranch(branch.parent.config.visibility, userTags, logger))

	const fromBranches = branchesNamed(graph, args.from, visible)
	const toBranches = branchesNamed(graph, args.to, visible)
	const fromStreams = new Set(fromBranches.map(branch => branchStream(branch).toLowerCase()))
	const toStreams = new Set(toBranches.map(branch => branchStream(branch).toLowerCase()))
	if (fromStreams.size === 0) {
		return 'UNKNOWN_SOURCE_BRANCH'
	}
	if (fromStreams.size > 1) {
		return 'AMBIGUOUS_SOURCE_BRANCH'
	}
	if (toStreams.size === 0) {
		return 'UNKNOWN_TARGET_BRANCH'
	}
	if (toStreams.size > 1) {
		return 'AMBIGUOUS_TARGET_BRANCH'
	}
	const [fromStream] = fromStreams
	const [toStream] = toStreams
	if (fromStream === toStream) {
		return 'SOURCE_AND_TARGET_THE_SAME'
	}

	// the projection runs every nodebot on the stream; any node there will do to start it
	const fromBranch = fromBranches.find(branch => !branch.uniqueBranch) || fromBranches[0]
	const fromNode = graph.getNode(makeTargetName(fromBranch.parent.botname as BotName, fromBranch.name))
	if (!fromNode) {
		return 'UNKNOWN_SOURCE_BRANCH'
	}

	const serverId = fromBranch.config.streamServer
	const describe = args.describe || ((serverId: string | undefined, cl: number, maxFiles: number) =>
		PerforceContext.getServerContext(logger, serverId).describe(cl, {maxFiles}))
	const readNotSubmitted = args.notSubmittedFiles || ((serverId: string | undefined, cl: number, desc: DescribeResult, maxFiles: number) =>
		notSubmittedFiles(PerforceContext.getServerContext(logger, serverId), cl, desc, maxFiles, logger))
	let change: DescribeResult | undefined
	let files: string[] = []
	try {
		// one more than kept, to tell a list that was cut short
		change = await describe(serverId, args.cl, TRACE_MAX_FILES + 1)
		files = change.status && change.status !== 'submitted'
			? await readNotSubmitted(serverId, args.cl, change, TRACE_MAX_FILES + 1)
			: (change.entries || []).map(entry => entry.depotFile)
	}
	catch (err) {
		if (!(isExecP4Error(err) && err[1].includes('no such changelist'))) {
			logger.warn(sanitizeError(`trace_route could not describe CL ${args.cl} (${err instanceof Error ? err.name : typeof err})`))
			return 'PERFORCE_ERROR'
		}
	}
	// describe finds no record for a CL that doesn't exist
	if (!change || !change.status) {
		return 'CHANGELIST_NOT_FOUND'
	}
	if (files.length === 0) {
		return 'CHANGELIST_HAS_NO_FILES'
	}
	if (!files.some(file => isUnderPrefix(file, fromStream))) {
		return 'CHANGELIST_NOT_IN_SOURCE_BRANCH'
	}

	const fullLive = fullLiveStatus(await args.liveStatus())
	const {pending, partial} = await projectPending({graph, mode: 'full', logger, followManual: true,
		reached: [{cl: args.cl, node: fromNode, description: change.description, user: change.user,
			files: files.slice(0, TRACE_MAX_FILES), filesTruncated: files.length > TRACE_MAX_FILES,
			...(change.status !== 'submitted' ? {notSubmitted: true as const} : {})}],
		// no status for what merges wait on, so a syntax error shows even where the node has moved past it
		live: new LiveStatus([], new Map), fullLive,
		visible, listed: () => true, deadlineReached, branchView: args.branchView})

	const arrival = pending.find(hop => !hop.failed && hop.target.toLowerCase() === toStream)
	if (!arrival) {
		if (partial) {
			logger.warn(`trace_route deadline exceeded for CL ${args.cl}`)
			return 'TRACE_TIMED_OUT'
		}
		// only a failure where the change could go on to the target accounts for not reaching it: the source's stream
		// for a node that failed, the target's for a merge that did
		const failures = pending.filter(hop => hop.failed && (hop.target.toLowerCase() === toStream
			|| mayFlowTo(graph, hop.target.toLowerCase(), toStream, visible)))
		if (failures.some(hop => hop.state === 'syntax-error')) {
			return 'INVALID_CHANGELIST_DESCRIPTION'
		}
		if (failures.length > 0) {
			return 'COULD_NOT_WORK_OUT_ROUTE'
		}
		return 'CHANGE_WILL_NOT_REACH_TARGET'
	}

	// back from the target, the merge into each stream merged out of (one per stream), so each hop names the nodebot
	// that merges it, which on a stream several watch need not be the one the route names
	const chain = [arrival]
	while (chain[0].from.stream.toLowerCase() !== fromStream) {
		const into = chain[0].from.stream.toLowerCase()
		chain.unshift(pending.find(hop => !hop.failed && hop.target.toLowerCase() === into)!)
	}
	return chain.map(hop => {
		const colon = hop.from.node.indexOf(':')
		const status = fullLive.node(hop.from.node.slice(0, colon), hop.from.node.slice(colon + 1))
		return {name: hop.from.node, stream: hop.from.stream, lastCl: status?.last_cl}
	})
}

// What trace_route reads of the bots: their graph and their latest status
export interface TraceSource {
	graph: Graph
	liveStatus: () => Promise<BotStatusSnapshot[]>
}

/** A trace_route request from the web API or the MCP tool; no source while the bots' graph isn't built yet */
export async function traceRouteRequest(source: TraceSource | null, logger: ContextualLogger, query: any, tagsObj?: any): Promise<OperationReturnType> {
	const cl = parseInt(query.cl)
	if (isNaN(cl)) {
		return {statusCode: 400, message: 'Invalid CL parameter: ' + query.cl}
	}
	if (!source) {
		return {statusCode: 503, message: 'Service is not ready to process request'}
	}

	let userTags: Set<string> | undefined
	if (tagsObj) {
		userTags = new Set(Object.keys(tagsObj))
	}

	let success = false
	try {
		const routeOrError = await traceRoute({graph: source.graph, cl, from: String(query.from || ''), to: String(query.to || ''),
			userTags, liveStatus: source.liveStatus, logger})
		if (typeof routeOrError === 'string') {
			return {statusCode: 400, message: routeOrError}
		}
		success = true
		return {statusCode: 200, message: 'OK', data: routeOrError}
	}
	catch (err) {
		logger.warn(sanitizeError(`trace_route failed for CL ${cl} (${err instanceof Error ? err.name : typeof err})`))
		return {statusCode: 400, message: 'COULD_NOT_WORK_OUT_ROUTE'}
	}
	finally {
		if (roboAnalytics) {
			roboAnalytics.updateActivityCounters(success ? {traces: 1} : {failedTraces: 1})
		}
	}
}
