// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import winston = require('winston');
import { ContextualLogger, sanitizeError } from '../common/logger';
import { buildViewMapper, P4ViewMapper } from '../common/p4-view-mapper';
import { Change, PerforceContext } from '../common/perforce';
import { Branch } from './branch-interfaces';
import { EdgeOptions } from './branchdefs';
import { BotName, Graph, GraphAPI, makeTargetName, Node } from './graph';
import { buildMergeDescription, implicitCommandsDescription, mergeDescriptionEdge } from './merge-description';
import { BotStatusSnapshot } from './query-ipc';
import { Status } from './status';
import { BranchStatus } from './status-types';
import { projectBranchStatus, StatusViewer } from './status-views';
import { changeAuthor, changelistFilters, ChangeTargetsContext, loadChangelistFilter, parseChangeTargets } from './targets';
import { isUnderPrefix, mapPathToRoot } from './trackchange';

// Track Change's forward projection: from each node a change has reached, the targets the node's bots would merge it
// to, worked out as they would, and what each of those merges waits on in the bots' latest status.

export type ProjectionMode = 'none' | 'next' | 'full'
export const PROJECTION_MODES: readonly ProjectionMode[] = ['none', 'next', 'full']

export type PendingState = 'waiting-node' | 'bot-stopped' | 'blocked' | 'behind-blockage' | 'paused' | 'gate' | 'queued'
	| 'passed' | 'manual' | 'syntax-error' | 'no-state' | 'after' | 'decided-at-submit'

export interface GateInfo {
	message: string
	lastGoodCL?: number
	nextWindowOpenTime?: string
}

export interface WaitingReason {
	state: PendingState
	reason: string
	since?: string
	blockage?: any
	gate?: GateInfo
	after?: string
}

export type PendingHop = WaitingReason & {
	target: string			// the target's stream; the source's for a syntax error or a source that failed
	targetNode: string		// BOT:Branch
	// the node the merge comes from, and the change's CL there unless that node is predicted too
	// reached: the source is a change the trace found
	from: {node: string, stream: string, cl?: number, reached?: true}
	route: string[]			// nodes from the one the change reached
	predicted: true
	// the projection couldn't work this out, and went no further from here
	failed?: true
}

export interface BotRunState {
	running: boolean
	crashed: boolean
}

/** The bots' latest status, as one viewer may see it */
export class LiveStatus {
	private readonly nodes = new Map<string, BranchStatus>()

	constructor(branches: BranchStatus[], private readonly takenAt: Map<string, number>,
		private readonly botStates = new Map<string, BotRunState>()) {
		for (const branch of branches) {
			this.nodes.set(LiveStatus.key(branch.bot, branch.def.name), branch)
		}
	}

	private static key(botname: string, branchName: string) {
		return `${botname.toUpperCase()}:${branchName.toUpperCase()}`
	}

	node(botname: string, branchName: string) {
		return this.nodes.get(LiveStatus.key(botname, branchName))
	}

	snapshotTime(botname: string) {
		return this.takenAt.get(botname.toUpperCase())
	}

	botState(botname: string) {
		return this.botStates.get(botname.toUpperCase())
	}
}

function snapshotTimes(snapshots: BotStatusSnapshot[]) {
	const takenAt = new Map<string, number>()
	const botStates = new Map<string, BotRunState>()
	for (const snapshot of snapshots) {
		takenAt.set(snapshot.botname.toUpperCase(), snapshot.takenAt)
		botStates.set(snapshot.botname.toUpperCase(), {running: snapshot.running, crashed: snapshot.crashed})
	}
	return {takenAt, botStates}
}

/** What the branches page shows this viewer of the bots' status: the branches they may see, in the ux view */
export async function viewerLiveStatus(snapshots: BotStatusSnapshot[], userTags: Set<string>, viewer: StatusViewer, logger: ContextualLogger) {
	const branches: BranchStatus[] = []
	for (const snapshot of snapshots) {
		for (const branch of snapshot.branches) {
			if (Status.includeBranch(branch.def.visibility, userTags, logger)) {
				branches.push(await projectBranchStatus(branch, 'ux', viewer))
			}
		}
	}
	const {takenAt, botStates} = snapshotTimes(snapshots)
	return new LiveStatus(branches, takenAt, botStates)
}

/** All of the bots' status, unredacted, for working out targets the way the bots do */
export function fullLiveStatus(snapshots: BotStatusSnapshot[]) {
	const branches: BranchStatus[] = []
	for (const snapshot of snapshots) {
		branches.push(...snapshot.branches)
	}
	const {takenAt, botStates} = snapshotTimes(snapshots)
	return new LiveStatus(branches, takenAt, botStates)
}

function isoTime(value: any) {
	const date = value ? new Date(value) : null
	return date && !isNaN(date.getTime()) ? date.toISOString() : undefined
}

function blockageKind(blockage: any) {
	return typeof blockage.message === 'string' ? blockage.message.split('\n')[0].replace(/:$/, '') : 'Blocked'
}

// a Slack mention shows by its label; one with no label has no name to show
function ownerText(owner: any) {
	if (typeof owner !== 'string' || !owner) {
		return ''
	}
	const mention = owner.match(/^<(?:!subteam\^|@)\w+(?:\|([^>]+))?>$/)
	const name = mention ? mention[1] : owner
	return name ? ` (${name})` : ''
}

// a node or edge blocked on the change itself, or on one before it
function blockageReason(cl: number, blockage: any, prefix: string): WaitingReason | null {
	const since = isoTime(blockage.startedAt)
	if (blockage.change === cl) {
		return {state: 'blocked', reason: `${prefix}${blockageKind(blockage)}${ownerText(blockage.owner)}`, since, blockage}
	}
	if (typeof blockage.change !== 'number' || blockage.change < cl) {
		const on = typeof blockage.change === 'number' ? ` on CL ${blockage.change}` : ''
		return {state: 'behind-blockage', reason: `${prefix}behind blockage${on}${ownerText(blockage.owner)}`, since, blockage}
	}
	return null
}

function pauseReason(pause: any, prefix: string): WaitingReason {
	const message = pause.message ? `: ${pause.message}` : ''
	return {state: 'paused', reason: `${prefix}paused by ${pause.owner || 'unknown'}${message}`, since: isoTime(pause.startedAt)}
}

/**
 * Why the edge from `sourceName` hasn't merged CL `cl` (the change's CL in the edge's source), from the source node's
 * status and its edge to the target. The first rule that matches wins.
 */
export function waitingReason(cl: number, botname: string, sourceName: string, targetName: string,
		node: BranchStatus | undefined, edgeKey: string, botState?: BotRunState): WaitingReason {
	if (!node || typeof node.last_cl !== 'number') {
		return {state: 'no-state', reason: `no live state for ${botname}`}
	}

	// a merge still waiting waits on a stopped bot first; one blocked on the change or passed it does not
	const stopped: WaitingReason | null = botState && botState.crashed ? {state: 'bot-stopped', reason: `${botname} has crashed`}
		: botState && !botState.running ? {state: 'bot-stopped', reason: `${botname} is stopped`} : null

	if (node.last_cl < cl) {
		const nodeReason = node.blockage ? blockageReason(cl, node.blockage, `${sourceName} is blocked: `) : null
		if (nodeReason && nodeReason.state === 'blocked') {
			return nodeReason
		}
		return stopped || nodeReason
			|| (node.manual_pause && pauseReason(node.manual_pause, `${sourceName} is `))
			|| {state: 'waiting-node', reason: `waiting for ${sourceName}`}
	}

	const edge: any = node.edges && node.edges[edgeKey]
	if (!edge || typeof edge.last_cl !== 'number') {
		return {state: 'no-state', reason: `no live state for ${sourceName} -> ${targetName}`}
	}

	const edgeReason = edge.blockage ? blockageReason(cl, edge.blockage, '') : null
	if (edgeReason && edgeReason.state === 'blocked') {
		return edgeReason
	}

	if (edge.last_cl >= cl) {
		return {state: 'passed', reason: 'edge has moved past it (merged since the trace, or skipped)'}
	}

	if (stopped) {
		return stopped
	}

	if (edgeReason) {
		return edgeReason
	}

	if (edge.manual_pause) {
		return pauseReason(edge.manual_pause, '')
	}

	if (edge.gateClosedMessage) {
		const gate: GateInfo = {message: edge.gateClosedMessage}
		const details: string[] = []
		if (typeof edge.lastGoodCL === 'number') {
			gate.lastGoodCL = edge.lastGoodCL
			details.push(`last good CL ${edge.lastGoodCL}`)
		}
		const opens = isoTime(edge.nextWindowOpenTime)
		if (opens) {
			gate.nextWindowOpenTime = opens
			details.push(`opens ${opens}`)
		}
		return {state: 'gate', reason: `${edge.gateClosedMessage}${details.length > 0 ? ` (${details.join(', ')})` : ''}`, gate}
	}

	return {state: 'queued', reason: 'queued'}
}

/** A CL the change reached, in a node of the graph */
export interface ReachedChange {
	cl: number
	node: Node
	description: string
	user: string
	// the change's files, and whether there were more than these
	files: string[]
	filesTruncated: boolean
	// not submitted yet: worked out as it would be once submitted, when it gets a new CL number
	notSubmitted?: true
}

export interface ProjectionArgs {
	graph: Graph
	mode: 'next' | 'full'
	reached: ReachedChange[]
	// the status the viewer may see, for what each merge waits on
	live: LiveStatus
	// all of it, for the default bot checks, so the targets don't depend on who's looking
	fullLive: LiveStatus
	// whether the viewer may see a branch: a merge out of or into one they can't is neither listed nor followed
	visible: (branch: Branch) => boolean
	// whether Track Change's filters list a merge; one they don't is still followed
	listed: (source: Branch, target: Branch, targetStream: string) => boolean
	// stop with what has been found so far
	deadlineReached?: () => boolean
	// go on past a merge shelved for someone to finish, as the change does once they submit it
	followManual?: boolean
	// a branchspec's View lines; by default from the server, through the cache below
	branchView?: (serverId: string | undefined, name: string, logger: ContextualLogger) => Promise<string[]>
	logger: ContextualLogger
}

export interface ProjectionResult {
	pending: PendingHop[]
	// the deadline stopped it part way
	partial: boolean
}

// The target code logs as a bot would (deferrals, excluded authors, filter results): none of that is for this log
const QUIET_LOGGER = new ContextualLogger('Projection', winston.createLogger({silent: true}), {unstored: true})

function allBranches(graph: Graph) {
	const branches: Branch[] = []
	for (const branchGraph of new Set(graph.branchGraphAliases.values())) {
		branches.push(...branchGraph.branches)
	}
	return branches
}

function nodeOfBranch(graph: Graph, branch: Branch) {
	return graph.getNode(makeTargetName(branch.parent.botname as BotName, branch.name))
}

// The stream a node merges into: a uniqueBranch node is named for its branch, not its stream
export function streamOfNode(graph: Graph, node: Node) {
	const branch = allBranches(graph).find(branch => nodeOfBranch(graph, branch) === node)
	return branch ? branchStream(branch) : node.stream
}

// The nodebots that see a change in a stream: every one whose root path is the stream, a uniqueBranch node's included
export function branchesAt(graph: Graph, node: Node, stream: string) {
	return allBranches(graph).filter(branch => branch.bot
		&& (nodeOfBranch(graph, branch) === node || branchStream(branch).toLowerCase() === stream.toLowerCase()))
}

function nodeName(branch: Branch) {
	return `${branch.parent.botname}:${branch.name}`
}

type Step = {
	node: Node
	cl: number
	description: string
	user: string
	route: string[]
	// the pending merge this step is after, for a predicted node
	after?: string
	// the bots' status says nothing about a change not submitted yet
	notSubmitted?: true
	stream: string
	// the change's files as they are at this node; unknown when the list was cut short or couldn't be mapped
	files: string[]
	filesUnknown: boolean
}

type ViewFetch = (serverId: string | undefined, name: string, logger: ContextualLogger) => Promise<string[]>

// Branchspec views by server and name, kept across requests, and the bots using each, to drop on a reload
const branchViews = new Map<string, Promise<P4ViewMapper>>()
const branchViewBots = new Map<string, Set<string>>()

/** Drops the views these bots use: their branchmaps have arrived again */
export function forgetBranchViews(botnames: Iterable<string>) {
	const reloaded = new Set([...botnames].map(name => name.toUpperCase()))
	for (const [key, bots] of branchViewBots) {
		if ([...bots].some(bot => reloaded.has(bot))) {
			branchViews.delete(key)
			branchViewBots.delete(key)
		}
	}
}

function branchViewMapper(botname: string, serverId: string | undefined, name: string, fetch: ViewFetch, logger: ContextualLogger) {
	const key = `${serverId || ''}|${name}`
	let bots = branchViewBots.get(key)
	if (!bots) {
		bots = new Set
		branchViewBots.set(key, bots)
	}
	bots.add(botname.toUpperCase())
	let mapper = branchViews.get(key)
	if (!mapper) {
		// matched as p4 does on a case-insensitive server, which these servers are assumed to be
		const fetched = fetch(serverId, name, logger).then(lines => buildViewMapper(lines, {caseInsensitive: true}))
		branchViews.set(key, fetched)
		// a failure is not kept: the next request asks again
		fetched.catch(() => {
			if (branchViews.get(key) === fetched) {
				branchViews.delete(key)
			}
		})
		mapper = fetched
	}
	return mapper
}

// The stream (and subpath) a branch merges into, as its node's stream is unless it is a uniqueBranch, named for the branch
export function branchStream(branch: Branch) {
	return branch.rootPath.replace(/\/\.\.\.$/, '')
}

// The change's files after a merge along source -> target, or unknown when they can't be worked out
export async function mapFiles(source: Branch, target: Branch, files: string[], fetch: ViewFetch) {
	// stream views (isolate and exclude Paths) are not applied
	const branchspec = source.branchspec.get(target.upperName)
	let mapped: string[]
	if (branchspec && !branchspec.reverse) {
		// on the target's server, as a cross-server transfer reads it; the same server otherwise. Its p4 command is
		// logged under the bot.
		const logger = new ContextualLogger('Track Change projection', undefined, {bot: source.parent.botname, node: source.name})
		const mapper = await branchViewMapper(source.parent.botname, target.config.streamServer, branchspec.name, fetch, logger)
		mapped = files.flatMap(file => {
			const result = mapper.map(file)
			return result.included ? [result.targetPath!] : []
		})
	}
	else {
		// as the integrate maps them: stream to stream within a depot or across servers, otherwise root path to root path
		const viaStreams = !!source.stream && !!target.stream
			&& (source.depot === target.depot || source.config.streamServer !== target.config.streamServer)
		const from = viaStreams ? source.stream! : branchStream(source)
		const to = viaStreams ? target.stream! : branchStream(target)
		mapped = files.flatMap(file => mapPathToRoot(file, from, to) || [])
	}
	// the integrate only takes what lands under the target's root path
	const targetRoot = branchStream(target)
	// a reverse branchspec maps only the other way round, so take it that it maps
	return {files: mapped.filter(file => isUnderPrefix(file, targetRoot)), unknown: !!branchspec && branchspec.reverse}
}

/** The merges still to come from the nodes the change has reached, and, for 'full', from the nodes those make */
export async function projectPending(args: ProjectionArgs): Promise<ProjectionResult> {
	const ubergraph = new GraphAPI(args.graph)
	const fetchView: ViewFetch = args.branchView || ((serverId, name, logger) =>
		PerforceContext.getServerContext(logger, serverId).branchView(name))
	// streams, not nodes: a uniqueBranch node has a node of its own in a stream the change may be in already
	const reachedStreams = new Set(args.reached.map(change => streamOfNode(args.graph, change.node).toLowerCase()))
	// each target stream gets one merge: the first route to it
	const targeted = new Set<string>()
	const pending: PendingHop[] = []

	const steps: Step[] = args.reached.map(change => ({node: change.node, cl: change.cl, description: change.description,
		user: change.user, route: [], stream: streamOfNode(args.graph, change.node), files: change.files, filesUnknown: change.filesTruncated,
		...(change.notSubmitted ? {notSubmitted: true as const} : {})}))
	for (let index = 0; index < steps.length; ++index) {
		if (args.deadlineReached && args.deadlineReached()) {
			return {pending, partial: true}
		}
		const step = steps[index]
		for (const source of branchesAt(args.graph, step.node, step.stream)) {
			if (!args.visible(source)) {
				continue
			}
			const botname = source.parent.botname
			const sourceRoute = step.route.length > 0 ? step.route : [nodeName(source)]
			// for a syntax error, or a source the projection couldn't work out
			const sourceEntry = (waiting: WaitingReason) => {
				if (args.listed(source, source, step.stream)) {
					pending.push({...waiting, target: step.stream, targetNode: nodeName(source),
						from: {node: nodeName(source), stream: step.stream, ...(step.after ? {} : {cl: step.cl, reached: true})},
						route: sourceRoute, predicted: true, failed: true})
				}
			}

			try {
				for (const options of source.edgeProperties.values()) {
					if (options.changelistFilter) {
						await loadChangelistFilter(options.changelistFilter.name)
					}
				}

				// a predicted merge, or a change not submitted yet, has no CL for a default bot to have processed
				const ctx: ChangeTargetsContext = {branch: source, ubergraph, logger: QUIET_LOGGER,
					defaultBotLastCl: defaultBotBranch => step.after || step.notSubmitted ? undefined : args.fullLive.node(defaultBotBranch.parent.botname, defaultBotBranch.name)?.last_cl}
				const change: Change = {change: step.cl, client: '', user: step.user, desc: step.description}
				change.user = await changeAuthor(source, change, QUIET_LOGGER)
				let info = await parseChangeTargets(ctx, {...change})
				const deferred = !!info.defer
				if (deferred) {
					// the targets it will have once the default bot has processed the change
					info = await parseChangeTargets({...ctx, defaultBotLastCl: () => undefined}, {...change})
				}

				if (info.errors) {
					// a reached node shows it only until it moves past the change (a skip, or a reconsider)
					const node = step.after || step.notSubmitted ? undefined : args.live.node(botname, source.name)
					const movedPast = !!node && typeof node.last_cl === 'number' && node.last_cl >= step.cl
						&& !(node.blockage && node.blockage.change === step.cl)
					if (!movedPast) {
						sourceEntry({state: 'syntax-error', reason: `syntax error at ${source.displayName}`})
					}
					continue
				}

				for (const action of info.targets || []) {
					const target = action.branch
					const targetNode = ubergraph.getNode(makeTargetName(botname as BotName, target.name))
					const targetStream = branchStream(target)
					if (!targetNode || reachedStreams.has(targetStream.toLowerCase()) || targeted.has(targetStream.toLowerCase())) {
						continue
					}

					const options: EdgeOptions = source.edgeProperties.get(target.upperName) || {}
					const route = [...sourceRoute, nodeName(target)]
					const hopFrom = {node: nodeName(source), stream: step.stream, ...(step.after ? {} : {cl: step.cl, reached: true as const})}

					let mapped: {files: string[], unknown: boolean}
					try {
						mapped = await mapFiles(source, target, step.files, fetchView)
					}
					catch (err) {
						targeted.add(targetStream.toLowerCase())
						if (args.visible(target) && args.listed(source, target, targetStream)) {
							pending.push({state: 'no-state', reason: `could not read the branchspec for ${source.displayName} -> ${target.displayName}`,
								target: targetStream, targetNode: nodeName(target), from: hopFrom, route, predicted: true, failed: true})
						}
						continue
					}
					// none of the files merge, so the edge makes no change; with only some of the files known, it may
					if (mapped.files.length === 0 && !step.filesUnknown && !mapped.unknown) {
						continue
					}
					targeted.add(targetStream.toLowerCase())

					if (!args.visible(target)) {
						continue
					}

					const hopName = `${source.displayName} -> ${target.displayName}`
					const manual = action.mergeMode === 'manual'
					let waiting: WaitingReason
					if (step.after) {
						waiting = {state: 'after', reason: `after ${step.after}`, after: step.after}
					}
					else if (step.notSubmitted) {
						// what the edge itself does still shows; the status can't say anything of the change yet
						const filter = options.changelistFilter && changelistFilters.get(options.changelistFilter.name)
						waiting = manual ? {state: 'manual', reason: 'shelved for a manual merge once submitted'}
							: filter && filter.submitPhase ? {state: 'decided-at-submit', reason: `${options.changelistFilter!.name} filter decides at submit, once submitted`}
							: {state: 'after', reason: 'after it is submitted'}
					}
					else if (deferred) {
						waiting = {state: 'waiting-node', reason: `waiting for the default bot at ${source.displayName}`}
					}
					else {
						waiting = waitingReason(step.cl, botname, source.displayName, target.displayName,
							// status keys edges by flowsTo, which the branch graph has already made upper-case names, aliases resolved
							args.live.node(botname, source.name), target.upperName, args.live.botState(botname))
						const filter = options.changelistFilter && changelistFilters.get(options.changelistFilter.name)
						if (manual && waiting.state === 'passed') {
							waiting = {state: 'manual', reason: 'shelved for a manual merge'}
						}
						else if (filter && filter.submitPhase && (waiting.state === 'queued' || waiting.state === 'passed')) {
							waiting = {state: 'decided-at-submit', reason: `${options.changelistFilter!.name} filter decides at submit; ${waiting.reason}`}
						}
					}

					if (args.listed(source, target, targetStream)) {
						pending.push({...waiting, target: targetStream, targetNode: nodeName(target), from: hopFrom, route, predicted: true})
					}

					// a manual merge is shelved for someone to finish, so where it goes after that is up to them
					if (args.mode === 'full' && (!manual || args.followManual)) {
						// the merge as the edge would write it, read again at the target
						const description = buildMergeDescription(info, action, mergeDescriptionEdge(source, target, options),
							implicitCommandsDescription(options.implicitCommands || []))
						steps.push({node: targetNode, cl: step.cl, description, user: 'robomerge', route, after: hopName, stream: targetStream,
							files: mapped.files, filesUnknown: step.filesUnknown || mapped.unknown})
					}
				}
			}
			catch (err) {
				// filed under the source's bot, so only those who can see it read it
				new ContextualLogger('Track Change projection', undefined, {bot: botname, node: source.name})
					.warn(sanitizeError(`Could not work out the targets from ${nodeName(source)} (${err instanceof Error ? err.name : typeof err})`))
				sourceEntry({state: 'no-state', reason: `could not work out the merges from ${source.displayName}`})
			}
		}
	}
	return {pending, partial: false}
}
