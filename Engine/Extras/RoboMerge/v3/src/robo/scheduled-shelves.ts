// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger } from '../common/logger'
import { OperationResult } from './branch-interfaces'
import { resolvedByName } from './shelf-submit'
import { Context } from './settings'
import { isSourceTagLine } from './source-tags'
import { DescriptionParser } from './targets'
import { ScheduledShelfStatus } from './status-types'

// schedule_shelves: a privileged caller (ART) prepares the merges of a batch of changes an edge hasn't
// reached yet and shelves each. When the edge reaches a scheduled change it takes the shelf as its merge,
// as it takes a resolver's submit_shelf, instead of integrating the change. A change with no shelf
// merges as usual.

const SCHEDULED_SHELVES_KEY = 'scheduledShelves'

// What the caller says about one change: the change, the shelf holding its merge, and what the caller
// did to it (conflict: resolved a conflict; fixed: fixed what broke; acceptPartial as for submit_shelf).
// descriptionLines: lines the merge's description adds after the change's own text.
export type ScheduledShelfRequest = { cl: number, shelfCl: number, conflict?: boolean, fixed?: boolean, acceptPartial?: boolean,
	descriptionLines?: string[] }

// One scheduled shelf, as persisted. resolvedBy is credited in the description; owner, when set, owns the
// merge (a caller who named no resolvedBy). refusal: why the edge last blocked on it.
export type ScheduledShelf = ScheduledShelfRequest & { resolvedBy: string, requestedBy: string, owner?: string, refusal?: string }

export type ScheduledShelfOutcome = { cl: number, shelfCl: number, scheduled: boolean, replaced?: boolean, message?: string }

// entries: each requested entry's outcome, in the order asked
export type ScheduleShelvesResult = OperationResult & { entries?: ScheduledShelfOutcome[] }

const MAX_CL = 2147483647
const ENTRY_KEYS = new Set(['cl', 'shelfCl', 'conflict', 'fixed', 'acceptPartial', 'descriptionLines'])

const isCl = (value: unknown): value is number => Number.isSafeInteger(value) && (value as number) >= 1 && (value as number) <= MAX_CL

// A line further merges keep as it is: the description parser takes nothing from it (no command or tag,
// nor a near miss of one), rewrites nothing in it (review tags), and it marks no null merge or backout
function isPlainTextLine(line: string) {
	const parser = new DescriptionParser(true, '', 0, [], {})
	parser.parse(line)
	return parser.descFinal.length === 1 && parser.descFinal[0] === line.trim() && parser.errors.length === 0
		&& parser.arguments.length === 0 && parser.otherBotArguments.length === 0 && !parser.hasDefaultBotDirective
		&& !parser.propagatingNullMerge && !parser.isBackout && !isSourceTagLine(line)
}

/** schedule_shelves' shelves argument (JSON): the entries, or why it can't be read */
export function parseScheduledShelves(json: string | undefined): ScheduledShelfRequest[] | string {
	let parsed: unknown
	try {
		parsed = JSON.parse(json || '')
	}
	catch {
		return 'shelves must be a JSON list of {cl, shelfCl}'
	}
	if (!Array.isArray(parsed) || parsed.length === 0) {
		return 'shelves must be a non-empty list of {cl, shelfCl}'
	}
	const entries: ScheduledShelfRequest[] = []
	const cls = new Set<number>()
	const shelfCls = new Set<number>()
	for (const [index, item] of parsed.entries()) {
		if (!item || typeof item !== 'object' || Array.isArray(item)) {
			return `shelves[${index}] must be an object`
		}
		const unknown = Object.keys(item).find(key => !ENTRY_KEYS.has(key))
		if (unknown) {
			return `shelves[${index}] has an unknown field "${unknown}"`
		}
		if (!isCl(item.cl) || !isCl(item.shelfCl)) {
			return `shelves[${index}] needs cl and shelfCl as changelist numbers`
		}
		for (const flag of ['conflict', 'fixed', 'acceptPartial']) {
			if (item[flag] !== undefined && typeof item[flag] !== 'boolean') {
				return `shelves[${index}].${flag} must be true or false`
			}
		}
		const lines = item.descriptionLines
		if (lines !== undefined) {
			if (!Array.isArray(lines) || lines.some(line => typeof line !== 'string' || !line.trim() || /[\r\n]/.test(line))) {
				return `shelves[${index}].descriptionLines must be a list of single, non-empty lines`
			}
			const notText = lines.find(line => !isPlainTextLine(line))
			if (notText) {
				return `shelves[${index}].descriptionLines must be plain text, not "${notText}": no RoboMerge command or tag, ` +
					`tag RoboMerge rewrites (#codereview, #fyi, #rn, ...), backout or null merge marker, or another tool's source tag`
			}
		}
		if (cls.has(item.cl)) {
			return `CL ${item.cl} is listed more than once`
		}
		if (shelfCls.has(item.shelfCl)) {
			return `Shelf CL ${item.shelfCl} is listed more than once`
		}
		cls.add(item.cl)
		shelfCls.add(item.shelfCl)
		entries.push({ cl: item.cl, shelfCl: item.shelfCl,
			...(item.conflict ? { conflict: true } : {}), ...(item.fixed ? { fixed: true } : {}), ...(item.acceptPartial ? { acceptPartial: true } : {}),
			...(lines && lines.length > 0 ? { descriptionLines: lines } : {}) })
	}
	return entries
}

/** unschedule_shelves' cls argument: comma-separated changelist numbers, or why not */
export function parseClList(text: string | undefined): number[] | string {
	const parts = (text || '').split(',').map(part => part.trim())
	if (parts.some(part => !/^\d+$/.test(part) || !isCl(parseInt(part)))) {
		return `Invalid cls parameter: ${text}`
	}
	return parts.map(part => parseInt(part))
}

/** The lines a merge from a scheduled shelf adds to its description, one for each thing the caller did.
 * A clean resolve still says who scheduled it: the content is the caller's, not an integrate's. */
export function scheduledShelfLines(resolvedBy: string, what: { conflict?: boolean, fixed?: boolean }) {
	const name = resolvedByName(resolvedBy)
	if (!what.conflict && !what.fixed) {
		return `#ROBOMERGE-CONFLICT scheduled by ${name}\n`
	}
	return (what.conflict ? `#ROBOMERGE-CONFLICT resolved by ${name}\n` : '') + (what.fixed ? `#ROBOMERGE-FIXED by ${name}\n` : '')
}

/** An edge's scheduled shelves, by source CL, persisted with the edge's state. An entry goes once its
 * merge lands, the change is skipped, or the edge's last CL passes it. */
export class ScheduledShelves {
	private readonly entries = new Map<number, ScheduledShelf>()

	constructor(private readonly persistence: Context, lastCl: number, private readonly logger: ContextualLogger) {
		const saved = persistence.get(SCHEDULED_SHELVES_KEY)
		for (const entry of Array.isArray(saved) ? saved as ScheduledShelf[] : []) {
			this.entries.set(entry.cl, entry)
		}
		this.dropThrough(lastCl)
	}

	get(cl: number) {
		return this.entries.get(cl)
	}

	get size() {
		return this.entries.size
	}

	/** Schedules each entry ahead of lastCl, replacing a shelf already scheduled for its change */
	schedule(entries: ScheduledShelf[], lastCl: number): ScheduledShelfOutcome[] {
		const outcomes = entries.map(entry => {
			if (entry.cl <= lastCl) {
				return { cl: entry.cl, shelfCl: entry.shelfCl, scheduled: false, message: `CL ${entry.cl} is not ahead of the edge's last CL ${lastCl}` }
			}
			const replaced = this.entries.has(entry.cl)
			this.entries.set(entry.cl, entry)
			return { cl: entry.cl, shelfCl: entry.shelfCl, scheduled: true, ...(replaced ? { replaced: true } : {}) }
		})
		this.persist()
		return outcomes
	}

	/** Drops the entries for cls, or all of them; returns the CLs dropped */
	unschedule(cls?: number[]): number[] {
		const dropped = (cls || [...this.entries.keys()]).filter(cl => this.entries.delete(cl))
		this.persist()
		return dropped
	}

	/** The edge blocked on cl's shelf: say why in its status until it is replaced or lands. shelfCl is the
	 * shelf the edge took: one scheduled in its place meanwhile is left alone. */
	refuse(cl: number, shelfCl: number, reason: string) {
		const entry = this.entries.get(cl)
		if (entry && entry.shelfCl === shelfCl) {
			entry.refusal = reason
			this.persist()
		}
	}

	/** cl's shelf, shelfCl, is now its merge */
	consume(cl: number, shelfCl: number) {
		const entry = this.entries.get(cl)
		if (entry && entry.shelfCl === shelfCl) {
			this.entries.delete(cl)
			this.persist()
		}
	}

	/** The edge's last CL moved to lastCl: changes at or before it won't be merged by this edge */
	dropThrough(lastCl: number) {
		const passed = [...this.entries.values()].filter(entry => entry.cl <= lastCl)
		for (const entry of passed) {
			this.entries.delete(entry.cl)
			this.logger.info(`Dropped shelf ${entry.shelfCl} scheduled for CL ${entry.cl}: the edge's last CL is now ${lastCl}`)
		}
		if (passed.length > 0) {
			this.persist()
		}
	}

	status(): ScheduledShelfStatus[] {
		return [...this.entries.values()].sort((a, b) => a.cl - b.cl).map(entry => ({
			cl: entry.cl, shelfCl: entry.shelfCl, resolvedBy: entry.resolvedBy, requestedBy: entry.requestedBy,
			...(entry.conflict ? { conflict: true } : {}), ...(entry.fixed ? { fixed: true } : {}), ...(entry.acceptPartial ? { acceptPartial: true } : {}),
			...(entry.descriptionLines ? { descriptionLines: entry.descriptionLines } : {}),
			...(entry.refusal ? { state: 'refused' as const, reason: entry.refusal } : { state: 'scheduled' as const })
		}))
	}

	private persist() {
		this.persistence.set(SCHEDULED_SHELVES_KEY, [...this.entries.values()])
	}
}
