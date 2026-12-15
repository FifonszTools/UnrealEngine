// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Which target change took a blocked change in when it was brought in outside RoboMerge
// (a hand integrate, a script, an agent's own submit), so the resolved post can name it.

import { ContextualLogger } from '../common/logger'
import { PerforceContext } from '../common/perforce'
import { PersistentConflict } from './conflict-interfaces'
import { ResolvingChange } from './conflicts'
import { checkResolvedBy, resolvedByName } from './shelf-submit'
import { getMoreDescEntries } from './trackchange'

export type ResolvingChangeP4 = Pick<PerforceContext, 'describe' | 'integrated' | 'fstat' | 'files' | 'dirs'>

// A source file and its revision in the blocked change
type FileRev = { depotFile: string, rev: number }

// A revision of an integration record as a number: '#none' is before the first
const revNumber = (rev: string) => rev === '#none' ? 0 : parseInt(rev.slice(1))

// A merge conflict's detail lines name the source files it conflicted on
const CONFLICT_LINE = /^(\/\/.+) \((?:merge|branch|delete|move|unknown) conflict\)$/

export function conflictedFiles(conflict: PersistentConflict): string[] {
	if (conflict.kind !== 'Merge conflict' || !conflict.detailsSnapshot) {
		return []
	}
	const files: string[] = []
	for (const line of conflict.detailsSnapshot) {
		const m = CONFLICT_LINE.exec(line)
		if (m) {
			files.push(m[1])
		}
	}
	return files
}

/** The name a description's #ROBOMERGE-SUBMITTED-BY gives, if it is one RoboMerge would credit */
export function submittedByOf(description: string): string | undefined {
	const m = /^[ \t]*#ROBOMERGE-SUBMITTED-BY[: \t]+(.*?)[ \t]*$/im.exec(description || '')
	return m && m[1] && !checkResolvedBy(m[1]) ? m[1] : undefined
}

/**
 * A target change that integrated the blocked change, from the source's integration records.
 * Probes the way Track Change does: one file (the first conflicted file, else the change's first file), then,
 * if that finds none, the other conflicted files, else Track Change's sampling of the change.
 * A target change is found when its integration record of a probed file takes that file's revision in the
 * blocked change (records from the blocked change on also hold later changes that took only older revisions).
 * Of those, the lowest is the first to take the blocked change in.
 * Only for a target on the source's server: a change from another server leaves no records.
 */
export async function findResolvingChange(p4: ResolvingChangeP4, conflict: PersistentConflict,
	targetRootPath: string, logger: ContextualLogger): Promise<ResolvingChange | null> {

	const cl = conflict.cl
	const conflicted = conflictedFiles(conflict)
	const targetPrefix = targetRootPath.replace(/\.\.\.$/, '').toLowerCase()

	// The lowest target change whose integration of one of these files takes its revision in the blocked change
	const takenBy = async (files: FileRev[]) => {
		if (files.length === 0) {
			return 0
		}
		const revs = new Map(files.map(file => [file.depotFile.toLowerCase(), file.rev]))
		const records = await p4.integrated(null, files.map(file => file.depotFile), {intoOnly: true, startCL: cl, skipMissing: true, quiet: true})
		let lowest = 0
		for (const record of records) {
			// the queried file is toFile; the target took its revisions after startToRev up to endToRev
			const rev = revs.get(record.toFile.toLowerCase())
			const change = Number(record.change)
			if (rev !== undefined && record.fromFile.toLowerCase().startsWith(targetPrefix)
				&& revNumber(record.startToRev) < rev && rev <= revNumber(record.endToRev) && (!lowest || change < lowest)) {
				lowest = change
			}
		}
		return lowest
	}

	// Conflicted files carry no revisions: read them from the blocked change
	const revisionsOf = async (files: string[]): Promise<FileRev[]> => {
		if (files.length === 0) {
			return []
		}
		const stats = await p4.fstat(null, files.map(file => `${file}@=${cl}`), {skipMissing: true, quiet: true})
		return stats.filter(stat => stat.depotFile && stat.headRev).map(stat => ({depotFile: stat.depotFile, rev: Number(stat.headRev)}))
	}

	// a file listed by p4 files has its revision as a string
	const fileRev = (entry: {depotFile: string, rev: number | string}): FileRev => ({depotFile: entry.depotFile, rev: Number(entry.rev)})

	let found = 0
	if (conflicted.length > 0) {
		found = await takenBy(await revisionsOf(conflicted.slice(0, 1))) || await takenBy(await revisionsOf(conflicted.slice(1)))
	}
	else {
		const desc = await p4.describe(cl, {maxFiles: 1})
		const probe = desc.entries.slice(0, 1).filter(entry => entry.action !== 'move/delete').map(fileRev)
		found = await takenBy(probe)
		if (!found && desc.entries.length === 1) {
			await getMoreDescEntries(p4, cl, desc)
			// the root's files can repeat the probed one
			const seen = new Set(probe.map(file => file.depotFile.toLowerCase()))
			const sample = desc.entries.filter(entry => entry.action !== 'move/delete' && !seen.has(entry.depotFile.toLowerCase())
				&& !!seen.add(entry.depotFile.toLowerCase())).map(fileRev)
			found = await takenBy(sample)
		}
	}
	if (!found) {
		return null
	}

	try {
		const change = await p4.describe(found, {maxFiles: 1})
		const submittedBy = submittedByOf(change.description)
		return submittedBy ? {cl: found, author: resolvedByName(submittedBy), resolvedBy: submittedBy} : {cl: found, author: change.user}
	}
	catch (err) {
		// still worth naming the change without its submitter
		logger.printException(err, `Could not describe CL ${found}, which resolved CL ${conflict.cl}`)
		return {cl: found, author: ''}
	}
}
