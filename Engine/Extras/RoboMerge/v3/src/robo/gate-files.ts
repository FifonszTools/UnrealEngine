// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { runAsCoreOp } from '../common/caller'
import { ContextualLogger, sanitizeError } from '../common/logger'
import { chunkByArgLength } from '../common/p4util'
import { P4PathError, PerforceContext } from '../common/perforce'
import { SharedAnswer } from '../common/shared-answer'
import { GateInfo } from './branch-interfaces'

type Heads = {asked: Set<string>, revs: Map<string, number>, failed: Map<string, unknown>}

// What a gate file says. 'unreadable': what the gate is isn't known; alert is true for the first reader since the
// file became unreadable, for a problem with the file itself rather than with Perforce as a whole. A p4 error on
// the file alerts only once it has lasted PATH_ERROR_ALERT_AFTER_MS, as an overloaded server errors on some paths.
export type GateFileRead =
	| {kind: 'gate', gate: GateInfo}
	| {kind: 'none'}
	| {kind: 'unreadable', reason: string, alert: boolean}

type Parsed = {kind: 'gate', gate: GateInfo} | {kind: 'none'} | {kind: 'bad', reason: string}

export const PATH_ERROR_ALERT_AFTER_MS = 10 * 60 * 1000

// The gate files (lastGoodCLPath) of every edge on one p4 server, wherever they are, read together: one fstat of
// all of them says which changed, and a changed file is printed, parsed and its CL described once for every edge
// using it, in any bot. Paths are keyed in lower case, as our servers are case-insensitive and branchmaps don't
// agree on case.
export class GateFiles {
	private static perServer = new Map<string, GateFiles>()

	static forServer(p4: PerforceContext) {
		const key = p4.serverAddress || ''
		let files = GateFiles.perServer.get(key)
		if (!files) {
			files = new GateFiles(p4)
			GateFiles.perServer.set(key, files)
		}
		return files
	}

	// every path asked for, by key: a path is in each fstat from its first read on
	private readonly paths = new Map<string, string>()
	// who reads each file, for the alert, and the file each reader reads
	private readonly readers = new Map<string, Set<string>>()
	private readonly readerFile = new Map<string, string>()
	private readonly heads: SharedAnswer<Heads>
	private readonly parsed = new Map<string, {rev: number, result: Promise<Parsed>}>()
	// files that are unreadable now, why and since when, and whether that has been alerted
	private readonly unreadable = new Map<string, {reason: string, since: number, alerted: boolean}>()

	constructor(private readonly p4: PerforceContext, private readonly now: () => number = Date.now) {
		this.heads = new SharedAnswer(() => this.queryHeads(), now)
	}

	// The gate file as of the head revision seen less than maxAgeMs ago. claimAlert false: a read that won't
	// alert, so leaves the alert to a reader that will.
	async read(path: string, maxAgeMs: number, reader: string, logger: ContextualLogger, claimAlert = true): Promise<GateFileRead> {
		// the head revision is what is read, so a revision in the path is dropped
		const depotPath = path.replace(/[#@].*$/, '')
		const key = depotPath.toLowerCase()
		this.paths.set(key, depotPath)
		this.addReader(reader, key)

		let heads: Heads
		try {
			heads = await this.heads.get(maxAgeMs)
			// a query that started before this path was first asked for doesn't know it
			while (!heads.asked.has(key)) {
				heads = await this.heads.get(0)
			}
		}
		catch (err) {
			return this.unreadableNow(key, depotPath, 'Perforce did not answer', null, logger, claimAlert, err)
		}
		if (heads.failed.has(key)) {
			return this.unreadableNow(key, depotPath, 'Perforce reported an error for it', PATH_ERROR_ALERT_AFTER_MS, logger, claimAlert, heads.failed.get(key))
		}
		const rev = heads.revs.get(key)
		const parsed = rev === undefined ? {kind: 'none'} as Parsed : await this.parsedAt(key, depotPath, rev, logger)
		if ('printFailed' in parsed) {
			return this.unreadableNow(key, depotPath, 'it could not be printed', null, logger, claimAlert, parsed.printFailed)
		}
		if (parsed.kind === 'bad') {
			return this.unreadableNow(key, depotPath, parsed.reason, 0, logger, claimAlert)
		}
		this.unreadable.delete(key)
		return parsed
	}

	readersOf(path: string) {
		return [...(this.readers.get(path.replace(/[#@].*$/, '').toLowerCase()) || [])]
	}

	private addReader(reader: string, key: string) {
		const before = this.readerFile.get(reader)
		if (before !== key) {
			if (before) {
				this.readers.get(before)?.delete(reader)
			}
			this.readerFile.set(reader, key)
		}
		let readers = this.readers.get(key)
		if (!readers) {
			readers = new Set
			this.readers.set(key, readers)
		}
		readers.add(reader)
	}

	// alertAfterMs: how long it must stay unreadable for this reason before it alerts; null never alerts
	private unreadableNow(key: string, path: string, reason: string, alertAfterMs: number | null, logger: ContextualLogger, claimAlert: boolean, err?: unknown): GateFileRead {
		let state = this.unreadable.get(key)
		if (!state || state.reason !== reason) {
			logger.warn(sanitizeError(`Gate file ${path} unreadable: ${reason}${err ? `: ${err}` : ''}`))
			state = {reason, since: this.now(), alerted: state ? state.alerted : false}
			this.unreadable.set(key, state)
		}
		const alert = alertAfterMs !== null && this.now() - state.since >= alertAfterMs && claimAlert && !state.alerted
		if (alert) {
			state.alerted = true
		}
		return {kind: 'unreadable', reason, alert}
	}

	// The file at rev, parsed; a failed print is printed again next time
	private async parsedAt(key: string, path: string, rev: number, logger: ContextualLogger): Promise<Parsed | {printFailed: unknown}> {
		let entry = this.parsed.get(key)
		if (!entry || entry.rev !== rev) {
			const previous = entry && entry.result
			entry = {rev, result: this.parse(path, rev, logger, previous)}
			this.parsed.set(key, entry)
		}
		const current = entry
		return current.result.catch(err => {
			if (this.parsed.get(key) === current) {
				this.parsed.delete(key)
			}
			return {printFailed: err}
		})
	}

	private async parse(path: string, rev: number, logger: ContextualLogger, previous?: Promise<Parsed>): Promise<Parsed> {
		const text = await runAsCoreOp('gateCheck', () => this.p4.print(`${path}#${rev}`))
		let info: any
		try {
			info = JSON.parse(text)
		}
		catch {
			return {kind: 'bad', reason: 'it is not valid JSON'}
		}
		const cl = info && (typeof(info.Change) === 'string' ? parseInt(info.Change) : info.Change)
		if (cl === 0) {
			// no gate
			return {kind: 'none'}
		}
		if (!Number.isInteger(cl) || cl < 0) {
			return {kind: 'bad', reason: 'it has no valid Change'}
		}

		const gate: GateInfo = {cl}
		if (info.Url) {
			gate.link = info.Url
		}
		const before = previous && await previous.catch(() => null)
		if (before && before.kind === 'gate' && before.gate.cl === cl && before.gate.timestamp !== undefined) {
			gate.timestamp = before.gate.timestamp
		}
		else {
			try {
				const description = await this.p4.describe(cl)
				if (description.date) {
					gate.timestamp = description.date.getTime()
				}
			}
			catch (err) {
				logger.warn(sanitizeError(`Could not describe gate CL ${cl}: ${err}`))
			}
		}
		if (info.integrationWindow) {
			gate.integrationWindow = info.integrationWindow
			if (info.invertIntegrationWindow) {
				gate.invertIntegrationWindow = true
			}
		}
		return {kind: 'gate', gate}
	}

	private async queryHeads(): Promise<Heads> {
		const asked = new Set(this.paths.keys())
		const revs = new Map<string, number>()
		const failed = new Map<string, unknown>()
		const fstat = (paths: string | string[]) => runAsCoreOp('gateCheck', () => this.p4.fstat(null, paths, {quiet: true, skipMissing: true})) as Promise<any[]>
		// split so no command line is too long, however many gates there are
		for (const chunk of chunkByArgLength([...this.paths.values()])) {
			let records: any[]
			try {
				records = await fstat(chunk)
			}
			catch (err) {
				if (!(err instanceof P4PathError)) {
					throw err
				}
				// p4 errored on a path, which fails them all: ask one at a time, so the error is that path's alone
				records = []
				const chunkFailed = new Map<string, unknown>()
				for (const path of chunk) {
					try {
						records.push(...await fstat(path))
					}
					catch (pathErr) {
						if (!(pathErr instanceof P4PathError)) {
							throw pathErr
						}
						chunkFailed.set(path.toLowerCase(), pathErr)
					}
				}
				// several paths all failing is Perforce failing (e.g. the login expired), not the files
				if (chunk.length > 1 && chunkFailed.size === chunk.length) {
					throw err
				}
				chunkFailed.forEach((pathErr, key) => failed.set(key, pathErr))
			}
			for (const record of records) {
				const rev = parseInt(String(record.headRev), 10)
				if (record.depotFile && !isNaN(rev) && !String(record.headAction || '').includes('delete')) {
					revs.set(String(record.depotFile).toLowerCase(), rev)
				}
			}
		}
		return {asked, revs, failed}
	}
}
