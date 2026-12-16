// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger, sanitizeError } from '../common/logger';
import { DescribeEntry, DescribeResult, IntegratedRecord, isExecP4Error, PerforceContext } from '../common/perforce';
import { Graph, Node } from './graph';
import { NodeBotInterface } from './bot-interfaces';
import { Branch, BranchGraphInterface } from './branch-interfaces';
import { backoutDisabledReason } from './backout-policy';
import { OperationReturnType } from './ipc';
import { isMergeOf, sourceChainCLs } from './source-tags';
import { Status } from './status';
import { ADMIN_TAG } from './log-access';
import { branchesAt, branchStream, streamOfNode, PendingHop, PROJECTION_MODES, ProjectionArgs, ProjectionMode, fullLiveStatus, projectPending, ReachedChange, viewerLiveStatus } from './projection';
import { BotStatusSnapshot } from './query-ipc';
import { StatusViewer } from './status-views';

// What Track Change reads of the bots: their graph, their branchmaps' settings, and their latest status
export interface TrackSource {
    graph: Graph
    branchGraphs: Iterable<BranchGraphInterface>
    liveStatus?: () => Promise<BotStatusSnapshot[]>
}

// How far to project where the change goes next, for whom
interface ProjectionRequest {
    mode: ProjectionMode
    viewer: StatusViewer
}

const RobomergeMethodStrings = ['initialSubmit','merge_with_conflict','automerge','transfer'] as const;
type RobomergeMethods = typeof RobomergeMethodStrings[number];
type MergeMethod = RobomergeMethods|'populate'|'art_bulk_merge'|'manual_merge'

interface TrackFilters {
    streams?: string
    bots?: string
    depots?: string
}

interface TrackedCL {
    cl: number
    serverId?: string
}

function compareTrackedCL(a: TrackedCL, b: TrackedCL) {
    return a.cl == b.cl && PerforceContext.sameServerID(a.serverId, b.serverId)
}

interface TrackedChange {
    desc: DescribeResult
    mergeMethod: MergeMethod
    node?: Node
    sourceCL?: TrackedCL
    destCLs: TrackedCL[]
}

export interface TrackChangeResults {
    originalCL: TrackedCL,
    swarmURL?: string,
    changes: any,
    // Set when the deadline tripped before the trace finished. Presence implies
    // the trace is incomplete; the UI uses it as both flag and user-facing copy.
    partialMessage?: string
    // Set when the tracked CL itself carries #ROBOMERGE-TRACK-IGNORE.
    unreliableMessage?: string
    // Set when the tracked CL is not submitted yet: there is no history, only where it would go
    notSubmittedMessage?: string
    // Merges still to come (see projection.ts), and when each bot's status they come from was taken
    pending?: PendingHop[]
    statusAsOf?: {bot: string, takenAt: string, ageSeconds: number}[]
    // Set when pending merges were asked for but are missing or incomplete, and why
    projectionMessage?: string
}

// A change the trace found, without its files yet
type TracedChange = Omit<ReachedChange, 'files' | 'filesTruncated'> & {serverId?: string
    // already read, for a change not submitted yet: its opened and shelved files
    files?: string[]
}

type PendingMergesArgs = Omit<ProjectionArgs, 'live' | 'fullLive' | 'reached'> & {
    reached: TracedChange[]
    liveStatus: () => Promise<BotStatusSnapshot[]>
    userTags: Set<string>
    viewer: StatusViewer
    // up to the first maxFiles of a change's files; by default from its server
    describeFiles?: (cl: number, serverId: string | undefined, maxFiles: number) => Promise<string[]>
}

// Files read of each change the trace found, to tell which merges carry any of them on
const PROJECTION_MAX_FILES = 1000

/** Adds the merges still to come. A failure costs only those, never the trace. */
export async function addPendingMerges(data: TrackChangeResults, args: PendingMergesArgs) {
    try {
        if (args.deadlineReached && args.deadlineReached()) {
            data.pending = []
            data.projectionMessage = 'Ran out of time working out pending merges: showing those found so far.'
            return
        }
        const describeFiles = args.describeFiles || (async (cl: number, serverId: string | undefined, maxFiles: number) =>
            ((await PerforceContext.getServerContext(args.logger, serverId).describe(cl, {maxFiles})).entries || [])
                .map(entry => entry.depotFile))
        // one more than kept, to tell a list that was cut short
        const reached: ReachedChange[] = await Promise.all(args.reached.map(async change => {
            const files = change.files || await describeFiles(change.cl, change.serverId, PROJECTION_MAX_FILES + 1)
            return {...change, files: files.slice(0, PROJECTION_MAX_FILES), filesTruncated: files.length > PROJECTION_MAX_FILES}
        }))
        const snapshots = await args.liveStatus()
        const live = await viewerLiveStatus(snapshots, args.userTags, args.viewer, args.logger)
        const result = await projectPending({...args, reached, live, fullLive: fullLiveStatus(snapshots)})
        // merges from a CL the trace's filters leave out of the results are left out too, and so is what comes after them
        const filteredSources = new Set(result.pending
            .filter(hop => hop.from.cl !== undefined && !data.changes[`${hop.from.cl}`])
            .map(hop => hop.route[0]))
        const now = Date.now()
        data.pending = result.pending.filter(hop => !filteredSources.has(hop.route[0]))
        // a change not submitted yet has no status behind its merges
        const notSubmittedCls = new Set(args.reached.filter(change => change.notSubmitted).map(change => change.cl))
        data.statusAsOf = [...new Set(data.pending.filter(hop => hop.from.cl !== undefined && !notSubmittedCls.has(hop.from.cl))
            .map(hop => hop.from.node.split(':')[0]))].flatMap(bot => {
            const takenAt = live.snapshotTime(bot)
            return takenAt === undefined ? [] : [{bot, takenAt: new Date(takenAt).toISOString(), ageSeconds: Math.round((now - takenAt) / 1000)}]
        })
        if (result.partial) {
            data.projectionMessage = 'Ran out of time working out pending merges: showing those found so far.'
        }
    }
    catch (err) {
        args.logger.warn(sanitizeError(`Track Change projection failed (${err instanceof Error ? err.name : typeof err})`))
        delete data.pending
        delete data.statusAsOf
        data.projectionMessage = 'Could not work out pending merges: showing the trace only.'
    }
}

/**
 * A change not submitted yet: its opened files, read from the server its workspace is on, and its shelved files.
 * Up to maxFiles of each.
 */
export async function notSubmittedFiles(p4: PerforceContext, cl: number, desc: DescribeResult, maxFiles: number, logger: ContextualLogger) {
    let opened: DescribeResult | null = null
    try {
        const edge = desc.client ? await p4.getWorkspaceEdgeServer(desc.client) : null
        if (edge !== false) {
            opened = await p4.describe(cl, {maxFiles, ...(edge ? {serverAddress: edge.address} : {})})
        }
    }
    catch (err) {
        logger.warn(sanitizeError(`Could not read the opened files of CL ${cl}; using its shelved files (${err instanceof Error ? err.name : typeof err})`))
    }
    const shelved = await p4.describe(cl, {maxFiles, includeShelved: true})
    return [...new Set([...(opened && opened.entries || []), ...(shelved.entries || [])].map(entry => entry.depotFile))]
}

type NotSubmittedArgs = {
    graph: Graph
    cl: TrackedCL
    desc: DescribeResult
    // its opened and shelved files
    files: string[]
    swarmURL?: string
    visible: (branch: Branch) => boolean
    listed: (source: Branch, target: Branch, targetStream: string) => boolean
    userTags: Set<string>
    logger: ContextualLogger
    projection?: {mode: 'next' | 'full', viewer: StatusViewer, liveStatus: () => Promise<BotStatusSnapshot[]>, deadlineReached: () => boolean}
}

/**
 * A change not submitted yet has no history to trace: lists it, and where it would merge once submitted from each stream
 * its files are in. Returns why there is nothing to show, if there isn't.
 */
export async function addNotSubmittedChange(data: TrackChangeResults, args: NotSubmittedArgs): Promise<string | undefined> {
    const {graph, cl, desc, files} = args
    if (files.length === 0) {
        return `CL# ${cl.cl} is not submitted, and RoboMerge can't see any files in it: shelve it to see where it would go.`
    }
    // each stream the files are in, by a branch on it the viewer may see and the filters list
    const streams = new Map<string, {node: Node, branch: Branch}>()
    // a branch the viewer may see, but that the filters leave out
    let filteredOut = false
    for (const file of files) {
        const stream = getStreamFromPath(file)
        let node: Node | undefined
        try {
            node = stream ? graph.findNodeForStream(stream, file) : undefined
        }
        catch {
        }
        const seen = node ? branchesAt(graph, node, streamOfNode(graph, node)).filter(args.visible) : []
        const branch = seen.find(branch => args.listed(branch, branch, branchStream(branch)))
        filteredOut = filteredOut || (seen.length > 0 && !branch)
        if (node && branch && !streams.has(branchStream(branch).toLowerCase())) {
            streams.set(branchStream(branch).toLowerCase(), {node, branch})
        }
    }
    if (streams.size === 0) {
        return filteredOut ? `CL# ${cl.cl} is not submitted, and the bots, streams and depots filters leave out every branch its files are in.`
            : `CL# ${cl.cl} is not submitted, and none of its files are in a branch RoboMerge monitors that you can see.`
    }
    const found = [...streams.values()]
    data.notSubmittedMessage = args.projection
        ? `CL# ${cl.cl} is not submitted yet: the merges shown are where it would go once submitted, with the current branchmaps.`
        : `CL# ${cl.cl} is not submitted yet: show pending merges to see where it would go once submitted.`
    data.changes[`${cl.cl}`] = {streamDisplayName: found.map(stream => branchStream(stream.branch)).join(', '),
        swarmLink: args.swarmURL ? `${args.swarmURL}/changes/${cl.cl}` : undefined,
        mergeMethod: 'notSubmitted', backoutDisabledReason: 'A change that is not submitted cannot be backed out.'}
    if (args.projection) {
        await addPendingMerges(data, {graph, mode: args.projection.mode, logger: args.logger, visible: args.visible, listed: args.listed,
            reached: found.map(stream => ({cl: cl.cl, serverId: cl.serverId, node: stream.node, description: desc.description, user: desc.user,
                files, notSubmitted: true as const})),
            liveStatus: args.projection.liveStatus, userTags: args.userTags, viewer: args.projection.viewer,
            deadlineReached: args.projection.deadlineReached})
    }
    return undefined
}

// Wall-clock budget before trackChange returns whatever it has gathered so far.
// Kept under the typical 60s upstream proxy timeout so users get a friendly
// partial response from Robomerge instead of an nginx 504 page.
const TRACKCHANGE_DEADLINE_MS = 45_000

interface GatherOptions {
    parentCL?: TrackedCL,
    lastCL?: TrackedCL,
    initialSubmit?: boolean
    inSourceChain?: boolean
}

// First lines only a populate writes: P4V's Populate Stream default, `p4 populate` without -d,
// and "Populate <target> from <source> at CL <n>" or "... from <source>@<n>" (StreamCreation,
// PainlessPopulate, by hand). Whole formats rather than a word, since nodebot refuses
// reconsiders of a match.
const POPULATE_FIRST_LINES = [
    /^Initial branch of files from /,
    /^Populate -/,
    /^Populate \S+ from \S+?( at CL ?| ?@ ?)\d+/
]

export function isPopulate(description: string) {
    const firstLine = description.trimStart().split(/\r?\n/)[0]
    return POPULATE_FIRST_LINES.some(re => re.test(firstLine))
}

// the line ART ends its bulk merges with
const ART_BULK_MERGE_LINE = /^[^\S\n]*Bulk merge by ART\b/m

export function isArtBulkMerge(description: string) {
    return ART_BULK_MERGE_LINE.test(description)
}

// A CL flagged as unreliable for tracking: when tracking any other change it is treated as if
// it did not exist. Matched the way targets.ts reads a tag (line trimmed, case-insensitive,
// ':' optional).
const TRACK_IGNORE_TAG = /^[^\S\n]*#ROBOMERGE-TRACK-IGNORE(?![-\w[\]])/im

export function isTrackIgnored(description: string) {
    return TRACK_IGNORE_TAG.test(description)
}

export function getStreamFromPath(path: string) {
    const match = path.match(/\/\/[^\/]*\/[^\/]*/)
    return (match ? match[0] : null)
}

// getStreamFromPath only ever returns two path components, which is wrong for deeper stream
// depots and for nodes defined by rootPath. Ask the node instead: mergeRoot is the prefix a
// merge maps by for a plain stream pair and for transfer(). It is still wrong for a
// branchspec edge, and for a cross-depot pair where p4 integrates rootPath to rootPath.
export function nodeMergeRoot(node?: Node) {
    return node && node.mergeRoot.startsWith('//') ? node.mergeRoot : null
}

export function isUnderPrefix(path: string, prefix: string) {
    return path.toLowerCase().startsWith(prefix.toLowerCase() + '/')
}

export function mapPathToRoot(path: string, prefix: string, targetRoot: string) {
    return isUnderPrefix(path, prefix) ? targetRoot + path.slice(prefix.length) : null
}

export function isSameRootIntegration(record: {toFile: string, fromFile: string}, root: string | null) {
    return root && isUnderPrefix(record.toFile, root)
        ? isUnderPrefix(record.fromFile, root)
        : sameTwoComponentStream(record.fromFile, record.toFile)
}

function sameTwoComponentStream(a: string, b: string) {
    const sa = getStreamFromPath(a), sb = getStreamFromPath(b)
    return !!sa && !!sb && sa.toLowerCase() === sb.toLowerCase()
}

// Adds more of a change's files to desc.entries, which holds the first one
export async function getMoreDescEntries(p4: Pick<PerforceContext, 'describe' | 'dirs' | 'files'>, cl: number, desc: DescribeResult) {
    // If the path is a root directory try and get a sampling
    // of files, otherwise just get an additional block to evaluate
    if (desc.path.endsWith("/...")) {
        const rootDir = `${desc.path.slice(0,-3)}*@=${cl}`
        const FILES_PER_DIR = 5
        const DIRS_PER_SLICE = 5
        const filesPromises = [p4.files(rootDir, FILES_PER_DIR).catch(() => { return []})]
        const dirs = await p4.dirs(rootDir)
        let fpIndex = 0
        let dirSliceBegin = 0
        while (true) {
            filesPromises.push(...dirs.slice(dirSliceBegin, dirSliceBegin+DIRS_PER_SLICE).map(dir => {
                const files = p4.files(`${dir}/...@=${cl}`, FILES_PER_DIR)
                // The await below still throws the first failure. This only quiets the
                // ones behind it, which nothing awaits once that throw has left the loop.
                files.catch(() => {})
                return files
            }))
            while (fpIndex < filesPromises.length) {
                desc.entries.push(...(await filesPromises[fpIndex]))
                fpIndex++
            }
            desc.entries = desc.entries.filter(e => e.action != 'move/delete')
            dirSliceBegin += DIRS_PER_SLICE
            if (desc.entries.length > 1 || dirSliceBegin >= dirs.length) {
                break
            }
        }
    }
    else {
        desc.entries = (await p4.describe(cl, { maxFiles: 100 })).entries
    }
}

function isBotVisibleToUser(botName: string, graph: Graph, userTags: Set<string>, logger: ContextualLogger) {
    const bg = graph.branchGraphAliases.get(botName.toUpperCase())
    return bg ? Status.includeBranch(bg.config.visibility, userTags, logger) : false
}

function buildReconsiderInfo(node: Node, graph: Graph, userTags: Set<string>, botFilter: string[], logger: ContextualLogger) {
    const byBot = new Map<string, {node: string, targets: {edgeName: string, stream: string}[]}>()
    for (const edge of graph.getEdgesBySource(node)) {
        const nodeBot = edge.sourceAnnotation as NodeBotInterface
        const botName = edge.bot as string
        if (botFilter.length > 0 && !botFilter.includes(botName)) continue

        // Use the authoritative branchGraphAliases registry to check source bot visibility
        if (!isBotVisibleToUser(botName, graph, userTags, logger)) continue

        // Also check the target stream is visible: it must appear as a source in at least
        // one visible bot. If the target has no outgoing edges (leaf node) we allow it
        // through since the source bot visibility check above is sufficient.
        const targetOutEdges = [...graph.getEdgesBySource(edge.target)]
        if (targetOutEdges.length > 0) {
            const targetVisible = targetOutEdges.some(te =>
                isBotVisibleToUser(te.bot as string, graph, userTags, logger))
            if (!targetVisible) continue
        }

        if (!byBot.has(botName)) {
            byBot.set(botName, {node: nodeBot.branch.name, targets: []})
        }
        byBot.get(botName)!.targets.push({
            edgeName: edge.targetName,
            stream: edge.target.stream as string
        })
    }
    if (byBot.size === 0) return undefined
    return [...byBot.entries()].map(([bot, info]) => ({bot, node: info.node, targets: info.targets}))
}

// A Track Change request from the web page or the MCP tool; no source while the bots' graph isn't built yet
export async function trackChangeRequest(source: TrackSource | null, logger: ContextualLogger, queryObj: any, tagsObj: any): Promise<OperationReturnType> {

    const clStr = queryObj.cl
    if (!clStr) {
        return {statusCode: 400, message: 'No CL parameter provided.'}
    }

    const trackedCL = {cl: parseInt(clStr), serverId: queryObj.serverId}
    if (isNaN(trackedCL.cl)) {
        return {statusCode: 400, message: `Invalid CL parameter: ${clStr}`}
    }

    // before the server check: until Perforce is set up there are no servers to check against
    if (!source) {
        return {statusCode: 503, message: 'Service is not ready to process request'}
    }

    if (trackedCL.serverId && !PerforceContext.getServerConfig(trackedCL.serverId)) {
        return {statusCode: 400, message: `Invalid server parameter: ${trackedCL.serverId}`}
    }

    const mode = (queryObj.projection || 'next') as ProjectionMode
    if (!PROJECTION_MODES.includes(mode)) {
        return {statusCode: 400, message: `Unknown projection '${queryObj.projection}'. Try one of: ${PROJECTION_MODES.join(', ')}`}
    }

    logger.info(`${queryObj.who} initiated track changes for CL# ${trackedCL.cl}${trackedCL.serverId ? ` on ${trackedCL.serverId}` : ''}`)

    const userTags = new Set<string>()
    for (const tag in tagsObj) {
        userTags.add(tag)
    }

    let result
    try {
        result = await trackChange(source, logger, trackedCL, userTags, queryObj,
            {mode, viewer: {who: queryObj.who || '', isAdmin: userTags.has(ADMIN_TAG)}})
    }
    catch (reason) {
        result = {
            success: false,
            message: reason instanceof Error ? reason.message : String(reason)
        }
    }

    if (result.success) {
        return {statusCode: 200, message: 'OK', data: result.data}
    }
    else {
        return {statusCode: 400, message: result.message!}
    }
}

export async function trackChange(source: TrackSource, logger: ContextualLogger, initialCL: TrackedCL, userTags: Set<string>, filters: TrackFilters, projection?: ProjectionRequest) {

    const streamFilter = (() => {
        return (filters.streams ? filters.streams.toUpperCase().replace('*','.*').split(',').map(s => new RegExp(s)) : [])
    })() 
    const botFilter = (() => { 
        return (filters.bots ? filters.bots.toUpperCase().split(',') : [])
    })()
    const depotFilter = (() => { 
        return (filters.depots ? filters.depots.toUpperCase().split(',').map(depot => `//${depot}`) : [])
    })()

    const graph = source.graph
    const visible = (branch: Branch) => Status.includeBranch(branch.visibility, userTags, logger)
        && isBotVisibleToUser(branch.parent.botname, graph, userTags, logger)
    const listed = (sourceBranch: Branch, _targetBranch: Branch, targetStream: string) => {
        const upperStream = targetStream.toUpperCase()
        return (botFilter.length == 0 || botFilter.includes(sourceBranch.parent.botname.toUpperCase()))
            && (depotFilter.length == 0 || depotFilter.some(depot => upperStream.startsWith(depot)))
            && (streamFilter.length == 0 || streamFilter.some(re => upperStream.match(re)))
    }
    let data: TrackChangeResults = {originalCL: initialCL, swarmURL: PerforceContext.getServerContext(logger).swarmURL, changes: {}}

    // First error from a parallel considerCL; once set, no new lookups start.
    let traceError: unknown = undefined

    const deadlineStart = Date.now()
    let timedOut = false
    const deadlineReached = () => {
        if (traceError !== undefined) return true
        if (timedOut) return true
        if (Date.now() - deadlineStart > TRACKCHANGE_DEADLINE_MS) {
            timedOut = true
            logger.warn(`trackChange deadline (${TRACKCHANGE_DEADLINE_MS}ms) exceeded for CL# ${initialCL.cl} — returning partial results`)
            return true
        }
        return false
    }

    const getNode = (desc: DescribeResult) => {
        if (desc.path) {
            const stream = getStreamFromPath(desc.path)
            if (stream) {
                try {
                    return graph.findNodeForStream(stream, desc.path)
                }
                catch {
                }
            }
        }
        return undefined
    }

    const getMergeMethod = (desc: string, cl: TrackedCL, opts?: GatherOptions): MergeMethod => {
        if (opts?.parentCL && !PerforceContext.sameServerID(cl.serverId, opts.parentCL.serverId)) {
            return 'transfer'
        } else if (desc.includes("#ROBOMERGE-CONFLICT")) {
            return 'merge_with_conflict'
        } else if (desc.includes("#ROBOMERGE-SOURCE")) {
            return 'automerge'
        } else if (opts?.initialSubmit) {
            return 'initialSubmit'
        } else if (isPopulate(desc)) {
            return 'populate'
        } else if (isArtBulkMerge(desc)) {
            return 'art_bulk_merge'
        } else {
            return 'manual_merge'
        }
    }

    class Changes {
        private changes = new Map<string, TrackedChange>()

        static changeKey(cl: TrackedCL) {
            return JSON.stringify({cl: `${cl.cl}`, serverId: cl.serverId || 'default'})
        }

        public get(cl: TrackedCL) {
            return this.changes.get(Changes.changeKey(cl))
        }

        public set(cl: TrackedCL, tc: TrackedChange) {
            this.changes.set(Changes.changeKey(cl), tc)
            this.cls.set(Changes.changeKey(cl), cl)
        }

        public *entries(): IterableIterator<[TrackedCL, TrackedChange]> {
            for (const [key, tc] of this.changes) {
                yield [this.cls.get(key)!, tc]
            }
        }

        private cls = new Map<string, TrackedCL>()
    }
    const changes = new Changes

    let determineSourceServer = (node: Node) => {
        let edges = graph.getEdgesForNode(node)
        const possibleServers = new Set([...edges].filter(e => e.target.stream === node.stream).map(e => e.source.serverID))
        if (possibleServers.size == 1) {
            return [...possibleServers][0]
        } 
        else {
            // TODO: figure out which one it is
        }
        return undefined
    }

    // CLs carrying #ROBOMERGE-TRACK-IGNORE, so each is described only once
    const excludedCLs = new Set<string>()
    let trackedDesc: DescribeResult | undefined
    let notSubmittedDesc: DescribeResult | undefined

    let sourceChain: TrackedCL[] = []
    // 'excluded': the CL carries #ROBOMERGE-TRACK-IGNORE and must not be used as a source or
    // destination. Never returned for the tracked CL itself.
    let gatherCLInfo = async (cl: TrackedCL, opts?: GatherOptions): Promise<boolean | 'excluded'> => {

        // Always finish the initial submit (we need a starting point or the
        // whole call is meaningless). After that, drop new work past the deadline.
        if (!opts?.initialSubmit && deadlineReached()) {
            return true
        }

        if (cl.serverId === undefined && opts?.lastCL) {
            const lastChange = changes.get(opts.lastCL)
            if (lastChange?.node) {
                cl.serverId = determineSourceServer(lastChange.node)
            }
        }

        const isTrackedCL = compareTrackedCL(cl, initialCL)
        if (!isTrackedCL && excludedCLs.has(Changes.changeKey(cl))) {
            return 'excluded'
        }

        let p4 = PerforceContext.getServerContext(logger, cl.serverId)
        try {
            let desc = await p4.describe(cl.cl, { maxFiles: 1 })
            if (opts?.initialSubmit && desc.status && desc.status !== 'submitted') {
                notSubmittedDesc = desc
                return true
            }
            if (opts?.initialSubmit && desc.status !== 'submitted') {
                const statusDesc = desc.status ? `is ${desc.status}` : `has no status (unexpected describe response)`
                throw new Error(`Cannot trace CL# ${cl.cl}: changelist ${statusDesc}. Only submitted changelists can be traced.`)
            }
            if (isTrackedCL) {
                trackedDesc = desc
            }
            if (isTrackIgnored(desc.description)) {
                if (!isTrackedCL) {
                    excludedCLs.add(Changes.changeKey(cl))
                    return 'excluded'
                }
                data.unreliableMessage = `CL# ${cl.cl} is flagged as unreliable for tracking (#ROBOMERGE-TRACK-IGNORE). It is tracked here because you asked for it directly; tracking any other change ignores it.`
            }
            const clNode = getNode(desc)
            let initialSubmit = false
            if (!opts?.parentCL) {
                // A source tag names the original first and each later hop after it, so
                // reverse to walk back nearest-first.
                const taggedSources = sourceChainCLs(desc.description).reverse()
                if (taggedSources.length > 0) {
                    const newSources: TrackedCL[] = taggedSources.map(sourceCl => { return {cl: sourceCl} })
                    // TODO: this only solves the first step, if the server transfer is 2nd or further back then this will still fail to properly identify it
                    if (clNode) {
                        newSources[0].serverId = determineSourceServer(clNode)
                    }
                    sourceChain.push(...newSources)
                    opts = { ...opts, parentCL: newSources[0] }
                }
                else {
                    const descIsPopulate = isPopulate(desc.description)

                    // Look at one file's integration records and, if any of them describe an
                    // inbound merge into this CL, fstat the source side to discover the parent
                    // CL and record it as the source. Side effect: on success, mutates the
                    // enclosing `opts.parentCL` and pushes to `sourceChain`.
                    const clPrefix = nodeMergeRoot(clNode)
                    const evaluateEntry = async (entry: typeof desc.entries[0], records: IntegratedRecord[]) => {
                        const matches = records.filter(x => x.how.includes('from')
                                && x.toFile == entry.depotFile
                                && x.endToRev == `#${entry.rev}`
                                && !isSameRootIntegration(x, clPrefix))
                        if (matches.length === 0) return false
                        const fstat = await p4.fstat(null, `${matches[0].fromFile}${matches[0].endFromRev}`)
                        opts = { ...opts, parentCL: {cl: fstat[0].headChange, serverId: p4.serverID } }
                        sourceChain.push(opts.parentCL!)
                        return true
                    }

                    // An integration into this CL's revisions is recorded in this CL, so
                    // the file's earlier history can't hold one: read from this CL on.
                    let parentFound = false
                    if (desc.entries.length > 0 && desc.entries[0].action != 'move/delete') {
                        const entry = desc.entries[0]
                        const records = await p4.integrated(null, entry.depotFile, {startCL: cl.cl})
                        parentFound = await evaluateEntry(entry, records)
                    }

                    if (!parentFound) {
                        // If we only have one entry and this isn't a populate, expand to get
                        // more files to check. Populates touch the whole stream — fanning into
                        // hundreds of files isn't going to find a source that entry 0 didn't.
                        if (desc.entries.length == 1 && !descIsPopulate) {
                            await getMoreDescEntries(p4, cl.cl, desc)
                        }

                        const remainingEntries = desc.entries.slice(1)
                            .filter(e => e.action != 'move/delete')

                        if (remainingEntries.length > 0) {
                            const allRecords = await p4.integrated(null, remainingEntries.map(e => e.depotFile), {startCL: cl.cl, skipMissing: true})
                            const recordsByFile = new Map<string, IntegratedRecord[]>()
                            for (const r of allRecords) {
                                const bucket = recordsByFile.get(r.toFile)
                                if (bucket) bucket.push(r)
                                else recordsByFile.set(r.toFile, [r])
                            }

                            for (const entry of remainingEntries) {
                                const fileRecords = recordsByFile.get(entry.depotFile)
                                if (!fileRecords) continue
                                if (await evaluateEntry(entry, fileRecords)) break
                            }
                        }
                    }
                }
                initialSubmit = opts?.parentCL === undefined
            }
            const mergeMethod = getMergeMethod(desc.description, cl, {...opts, initialSubmit} )
            if (clNode || opts?.inSourceChain || (RobomergeMethodStrings as readonly string[]).includes(mergeMethod)) {
                changes.set(cl, {desc, mergeMethod, node: clNode, sourceCL: opts?.parentCL, destCLs: (opts && opts.lastCL ? [opts.lastCL] : []) })
            }
        } 
        catch (reason) {
            if (!isExecP4Error(reason)) {
                throw reason
            }

            let [_, output] = reason
            // try to be resilient to a missing change
            if (output.includes("no such changelist.")) {
                return false
            }
            throw reason
        }
        return true
    }

    // The raw p4 error names the server and service user, so only the log gets it
    const perforceFailure = (err: [Error, string]) => {
        logger.warn(sanitizeError(`trackChange for CL# ${initialCL.cl} failed: ${err[0].message}`))
        return {success: false, message: `Tracking CL# ${initialCL.cl} failed on a Perforce error. Please try again later.`}
    }

    let lastCL = initialCL
    let originCL = initialCL
    try {
        if (!(await gatherCLInfo(initialCL, {initialSubmit: true}))) {
            return {success: false, message: `Unable to lookup CL# ${initialCL.cl}`}
        }
        if (notSubmittedDesc) {
            const p4 = PerforceContext.getServerContext(logger, initialCL.serverId)
            // one more than kept, to tell a list that was cut short
            const files = await notSubmittedFiles(p4, initialCL.cl, notSubmittedDesc, PROJECTION_MAX_FILES + 1, logger)
            const nothing = await addNotSubmittedChange(data, {graph, cl: initialCL, desc: notSubmittedDesc, files, swarmURL: p4.swarmURL,
                visible, listed, logger, userTags, ...(projection && projection.mode !== 'none' && source.liveStatus
                    ? {projection: {mode: projection.mode, viewer: projection.viewer, liveStatus: source.liveStatus,
                        deadlineReached: () => Date.now() - deadlineStart > TRACKCHANGE_DEADLINE_MS}} : {})})
            return nothing ? {success: false, message: nothing} : {success: true, data}
        }

        for (let i=0; i < sourceChain.length; i++) {
            const sourceCL = sourceChain[i]
            const parentCL = sourceChain[i+1]
            const gathered = await gatherCLInfo(sourceCL, {parentCL, lastCL, inSourceChain: true})
            if (gathered === 'excluded') {
                // As if the walk back found no source: nothing at or beyond it is used, and
                // the last CL reached becomes the start of the trace.
                const lastChange = changes.get(lastCL)
                if (lastChange) {
                    lastChange.sourceCL = undefined
                    lastChange.mergeMethod = getMergeMethod(lastChange.desc.description, lastCL, {initialSubmit: true})
                }
                else if (i == 0 && trackedDesc) {
                    // Only the tracked CL can be unrecorded (source-chain CLs always are), and
                    // with no source found gatherCLInfo would have recorded it as an initial submit.
                    changes.set(initialCL, {desc: trackedDesc, node: getNode(trackedDesc), destCLs: [],
                        mergeMethod: getMergeMethod(trackedDesc.description, initialCL, {initialSubmit: true})})
                }
                break
            }
            if (gathered) {
                // Fix up the initial changes merge method and source now that we know it is not
                // the initial submit. gatherCLInfo only records a change with a node, in the
                // source chain, or robomerge-authored, so an unattributed manual merge is absent
                // and has nothing to fix up.
                const initialChange = i == 0 ? changes.get(initialCL) : undefined
                if (initialChange) {
                    initialChange.mergeMethod = getMergeMethod(initialChange.desc.description, initialCL, {parentCL: sourceCL})
                    initialChange.sourceCL = sourceCL
                }
                originCL = sourceCL
            }
            lastCL = sourceCL
        }
    }
    catch (reason) {
        if (isExecP4Error(reason)) {
            return perforceFailure(reason)
        }
        throw reason
    }
    // We've now determined the earliest CL we are going to start tracking from
    data.originalCL = originCL

    const isFTE = userTags.has("fte")

    let changePromises: Promise<void>[] = []
    let clsToConsider: TrackedCL[] = [data.originalCL]

    const considerCL = async (clToConsider: TrackedCL) => {
        if (deadlineReached()) {
            return
        }
        let changeToConsider = changes.get(clToConsider)
        if (!changeToConsider) {
            return
        }

        const externalServerTargets: Node[] = []
        let sameServerTargets: Node[] = []
        let includeInResults = false
        let hasAutomergeTarget = false
        let streamDisplayName = ""
        if (changeToConsider.node) {
            let edges = graph.getEdgesForNode(changeToConsider.node)
            for (let edge of edges) {
                if (!includeInResults) {
                    const bot = edge.sourceAnnotation as NodeBotInterface
                    if (botFilter.length == 0 || botFilter.includes(bot.branchGraph.botname)) {
                        if (Status.includeBranch(bot.branchGraph.config.visibility, userTags, logger)) {
                            streamDisplayName = changeToConsider.node.stream
                            includeInResults = true
                        }
                    }
                }
                if (!hasAutomergeTarget && edge.flags.has('automatic')) {
                    if (typeof changeToConsider.node === 'string') {
                        hasAutomergeTarget = edge.source.stream == changeToConsider.node
                    }
                    else {
                        hasAutomergeTarget = edge.source.stream == changeToConsider.node.stream
                    }
                }
                // getEdgesForNode is bidirectional, so an inbound edge's target is this node
                // itself. On the same server that is never a target: a later CL in the change's
                // own stream is a backout/revert, not a forward merge. Cross-server it can be
                // real, since one path on two servers collapses to a single node.
                if (PerforceContext.sameServerID(clToConsider.serverId, edge.target.serverID)) {
                    if (edge.target !== changeToConsider.node) {
                        sameServerTargets.push(edge.target)
                    }
                }
                else {
                    externalServerTargets.push(edge.target)
                }
            }
        } else if (isFTE) {
            hasAutomergeTarget = true // we can't know this from the graph, but it doesn't hurt (much) to look
            if (botFilter.length == 0) {
                includeInResults = true
                if (changeToConsider.desc.path) {
                    streamDisplayName = getStreamFromPath(changeToConsider.desc.path) || changeToConsider.desc.path
                } else if (changeToConsider.desc.entries.length > 0) {
                    streamDisplayName = getStreamFromPath(changeToConsider.desc.entries[0].depotFile) || streamDisplayName
                }
            }
        }

        if (streamDisplayName.length == 0) {
            streamDisplayName = "//****/****"
        }

        if (includeInResults)
        {
            const upperSteamDisplayName = streamDisplayName.toUpperCase()
            includeInResults = depotFilter.length == 0 || depotFilter.some(depot => upperSteamDisplayName.startsWith(depot))
            includeInResults = includeInResults && (streamFilter.length == 0 || streamFilter.some(re => upperSteamDisplayName.match(re)))
        }

        const p4 = PerforceContext.getServerContext(logger, clToConsider.serverId)

        const srcPrefix = nodeMergeRoot(changeToConsider.node)
        const integratedByFile = new Map<string, IntegratedRecord[]>()
        const batchIntegratedFor = async (entries: DescribeEntry[]) => {
            const filteredEntries = entries.filter(e => e.action != 'move/delete')
            if (filteredEntries.length === 0) return
            const integrated = await p4.integrated(null, filteredEntries.map(e => e.depotFile), {intoOnly: true, startCL: clToConsider.cl, skipMissing: true})
            for (const r of integrated) {
                const bucket = integratedByFile.get(r.toFile)
                if (bucket) {
                    bucket.push(r)
                }
                else {
                     integratedByFile.set(r.toFile, [r])
                }
            }
        }

        await batchIntegratedFor(changeToConsider.desc.entries)

        // A merge to another server comes after its source, so search from a day before it:
        // p4 reads the date in that server's time zone and clocks can differ.
        const sourceDate = changeToConsider.desc.date
        const dayBefore = sourceDate && new Date(sourceDate.getTime() - 24 * 60 * 60 * 1000)
        const externalChangesOpts = dayBefore
            ? {since: dayBefore.toISOString().slice(0, 10).replace(/-/g, '/')} : undefined

        let runIntegrated = true
        for (let i=0; i < changeToConsider.desc.entries.length; i++) {
            if (deadlineReached()) {
                break
            }
            const entry = changeToConsider.desc.entries[i]
            // integrated for move/delete will point at the paired move/add not where it was merged to in another stream, so not useful to evaluate it
            if (entry.action != 'move/delete') {
                // External-target changes() queries hit different P4 servers and still
                // need to run per-entry; fire them in parallel. Splicing happens after
                // results come back, using indices captured at fire time.
                const externalQueries = [] as Promise<{idx: number, ext: Node, changes: Awaited<ReturnType<typeof p4.changes>>}>[]
                for (let i=externalServerTargets.length-1; i>=0; i--) {
                    const externalTarget = externalServerTargets[i]
                    // Distinct nodes can share a merge root, so identity is not enough to keep
                    // this off the change's own files (see the same-server dedup below).
                    const targetRoot = nodeMergeRoot(externalTarget)
                    const targetPath = targetRoot && srcPrefix && targetRoot !== srcPrefix
                        ? mapPathToRoot(entry.depotFile, srcPrefix, targetRoot) : null
                    if (targetPath) {
                        const externalP4 = PerforceContext.getServerContext(logger, externalTarget.serverID)
                        externalQueries.push(externalP4.changes(targetPath, externalChangesOpts).then(changes => ({idx: i, ext: externalTarget, changes})))
                    }
                }
                const externalResults = await Promise.all(externalQueries)

                // Pre-fetched integrated results (one batched call covered every entry).
                const integrated: IntegratedRecord[] = runIntegrated ? (integratedByFile.get(entry.depotFile) || []) : []

                // Process matches in descending idx so splice indices stay valid.
                externalResults.sort((a, b) => b.idx - a.idx)
                for (const {idx, ext, changes: extChanges} of externalResults) {
                    for (let change of extChanges) {
                        if (isMergeOf(change.desc, clToConsider.cl)) {
                            const newChangeToConsider = {cl: change.change, serverId: ext.serverID}
                            if (await gatherCLInfo(newChangeToConsider, {parentCL: clToConsider}) === 'excluded') {
                                continue
                            }
                            changeToConsider.destCLs.push(newChangeToConsider)
                            externalServerTargets.splice(idx, 1)
                            break
                        }
                    }
                }

                if (runIntegrated && integrated.length > 0) {
                    for (let integ of integrated) {
                        if (isSameRootIntegration(integ, srcPrefix)) {
                            continue
                        }
                        const startToRev = integ.startToRev == "#none" ? 0 : parseInt(integ.startToRev.slice(1))
                        const endToRev = parseInt(integ.endToRev.slice(1))
                        if (entry.rev <= endToRev && entry.rev > startToRev)
                        {
                            // p4 gives back a string; isMergeOf below needs a number to match source tags
                            const newChangeToConsider = {cl: Number(integ.change), serverId: clToConsider.serverId}
                            const destChange = changes.get(newChangeToConsider)
                            if (destChange) {
                                const newChangeKey = Changes.changeKey(newChangeToConsider)
                                if (!changeToConsider.destCLs.some(cl => Changes.changeKey(cl) === newChangeKey)) {
                                    changeToConsider.destCLs.push(newChangeToConsider)
                                }
                                destChange.sourceCL = clToConsider
                            } else {
                                // an excluded CL counts as no record at all, so keep looking
                                if (await gatherCLInfo(newChangeToConsider, {parentCL: clToConsider}) === 'excluded') {
                                    continue
                                }
                                changeToConsider.destCLs.push(newChangeToConsider)
                            }
                            runIntegrated = false
                        }
                    }
                }

                if (!runIntegrated && externalServerTargets.length == 0) {
                    break
                }
            }
            if (hasAutomergeTarget && changeToConsider.desc.entries.length == 1 &&
                        (RobomergeMethodStrings as readonly string[]).includes(changeToConsider.mergeMethod)) {
                // Only one entry and the graph predicts more — fetch more files,
                // then batch the integrated lookups for the newly-revealed entries.
                await getMoreDescEntries(p4, clToConsider.cl, changeToConsider.desc)
                await batchIntegratedFor(changeToConsider.desc.entries.slice(1))
            }
        }

        // Fallback for same-server targets not found via p4 integrated (e.g. conflict resolutions
        // where the user converted integrated files to edits, leaving no p4 integration records).
        sameServerTargets = sameServerTargets.filter(target =>
            !changeToConsider.destCLs.some(cl => { const n = changes.get(cl)?.node; return n && typeof n !== 'string' && n.stream === target.stream })
        )
        if (sameServerTargets.length > 0 && !deadlineReached()) {
            const entries = changeToConsider.desc.entries
                .filter(e => e.action != 'move/delete')

            const targetQueries = [] as Promise<{idx: number, cls: Awaited<ReturnType<typeof p4.changes>>}>[]
            for (let i = sameServerTargets.length - 1; i >= 0; i--) {
                const target = sameServerTargets[i]
                const targetRoot = nodeMergeRoot(target)
                // Equal roots would map every path to itself and search the change's own
                // stream, where a later backout or follow-up mentioning the CL reads as a
                // destination. Distinct nodes can share a root, so identity is not enough.
                if (!targetRoot || !srcPrefix || targetRoot === srcPrefix) continue

                const targetPaths: string[] = []
                for (const entry of entries) {
                    // Entries outside the change's own root (a change spanning streams) can't
                    // be mapped, so leave them out rather than search them as-is.
                    const targetPath = mapPathToRoot(entry.depotFile, srcPrefix, targetRoot)
                    if (targetPath) {
                        targetPaths.push(targetPath)
                    }
                }
                if (targetPaths.length === 0) continue

                targetQueries.push(p4.changes(targetPaths, {since: clToConsider.cl}).then(cls => ({idx: i, cls})))
            }

            const targetResults = await Promise.all(targetQueries)
            // Process in descending idx so splice indices stay valid.
            targetResults.sort((a, b) => b.idx - a.idx)
            for (const {idx, cls} of targetResults) {
                // p4 changes returns one record per (CL, path); dedup by CL number.
                const seen = new Set<number>()
                for (const targetCL of cls) {
                    if (seen.has(targetCL.change)) continue
                    seen.add(targetCL.change)
                    if (isMergeOf(targetCL.desc, clToConsider.cl)) {
                        const newCL = {cl: targetCL.change, serverId: clToConsider.serverId}
                        if (!changeToConsider.destCLs.some(cl => compareTrackedCL(cl, newCL))) {
                            const existingChange = changes.get(newCL)
                            if (existingChange) {
                                existingChange.sourceCL = clToConsider
                            }
                            else if (await gatherCLInfo(newCL, {parentCL: clToConsider}) === 'excluded') {
                                continue
                            }
                            changeToConsider.destCLs.push(newCL)
                        }
                        sameServerTargets.splice(idx, 1)
                        break
                    }
                }
            }
        }
        for (const destCL of changeToConsider.destCLs) {
            if (!clsToConsider.find(cl => compareTrackedCL(cl, destCL))) {
                clsToConsider.push(destCL)
                startConsiderCL(destCL)
            }
        }

        if (includeInResults) {
            const swarmLink = p4.swarmURL ? `${p4.swarmURL}/changes/${clToConsider.cl}` : undefined
            const reconsiderInfo = changeToConsider.node ? buildReconsiderInfo(changeToConsider.node, graph, userTags, botFilter, logger) : undefined
            const backoutReason = changeToConsider.node?.stream
                ? backoutDisabledReason(source.branchGraphs, changeToConsider.node.mergeRoot)
                : null
            data.changes[`${clToConsider.cl}`] = {streamDisplayName, swarmLink, mergeMethod: changeToConsider.mergeMethod, sourceCL: changeToConsider.sourceCL?.cl, ...(reconsiderInfo && {reconsiderInfo}), ...(backoutReason && {backoutDisabledReason: backoutReason})}
        }
    }

    // considerCL calls run in parallel and add more as they find destinations, so
    // each catches its own error here: one awaited behind another would otherwise
    // be an unhandled rejection and take down the whole process.
    const startConsiderCL = (cl: TrackedCL) => {
        changePromises.push(considerCL(cl).catch(err => {
            if (traceError === undefined) {
                traceError = err
            }
        }))
    }

    startConsiderCL(clsToConsider[0])
    for (const cp of changePromises) {
        await cp
    }

    if (traceError !== undefined) {
        if (isExecP4Error(traceError)) {
            return perforceFailure(traceError)
        }
        logger.printException(traceError, `trackChange for CL# ${initialCL.cl} failed`)
        throw traceError
    }

    if (projection && projection.mode !== 'none' && source.liveStatus) {
        if (timedOut) {
            data.projectionMessage = 'Pending merges are not shown: the trace did not finish.'
        }
        else {
            const reached: TracedChange[] = []
            for (const [cl, tc] of changes.entries()) {
                if (tc.node) {
                    reached.push({cl: cl.cl, serverId: cl.serverId, node: tc.node, description: tc.desc.description, user: tc.desc.user})
                }
            }
            await addPendingMerges(data, {graph, mode: projection.mode, reached, liveStatus: source.liveStatus,
                userTags, viewer: projection.viewer, logger, visible, listed,
                deadlineReached: () => Date.now() - deadlineStart > TRACKCHANGE_DEADLINE_MS})
        }
    }

    if (timedOut) {
        data.partialMessage = `Trace exceeded ${TRACKCHANGE_DEADLINE_MS / 1000}s — showing partial results. Try narrowing by bots/streams/depots filter, or retry to extend the trace.`
    }

    return {success: true, data}
}