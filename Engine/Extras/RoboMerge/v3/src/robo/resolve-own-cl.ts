// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { promises as fs } from 'fs'
import * as Path from 'path'
import { ContextualLogger, sanitizeError } from '../common/logger'
import { coercePerforceWorkspace, PerforceContext, ResolveResult, RoboWorkspace, Workspace } from '../common/perforce'

const STRAY_FILE = /^(.+?) - can't overwrite existing file\.\r?$/gm

// Errors from p4 itself; anything else is RoboMerge's own and still thrown
const PERFORCE_REFUSAL = /^P4 Error:/

// The files a resolve error says p4 won't write over, or none unless all are under the workspace root
export function strayFilesInResolveError(error: string, root: string): string[] {
	const files = [...new Set([...error.matchAll(STRAY_FILE)].map(match => match[1]))]
	return files.every(file => isUnder(file, root)) ? files : []
}

function isUnder(file: string, root: string) {
	return Path.resolve(file).startsWith(Path.resolve(root) + Path.sep)
}

// Resolves a changelist in RoboMerge's own workspace. Files p4 won't write over because they're on disk
// but aren't Perforce's (left by an earlier failure) are deleted and the resolve run once more.
// Returns why Perforce refused the resolve otherwise, for the edge to block on rather than the bot stopping.
export async function resolveOwnCl(p4: PerforceContext, logger: ContextualLogger, roboWorkspace: RoboWorkspace, cl: number,
	resolution: string, edgeServerAddress?: string): Promise<ResolveResult | string> {
	const workspace = coercePerforceWorkspace(roboWorkspace)!
	let error = ''
	for (let attempt = 0; attempt < 2; ++attempt) {
		try {
			return await p4.resolve(workspace, cl, resolution, false, edgeServerAddress)
		}
		catch (err) {
			if (!(err instanceof Error) || !PERFORCE_REFUSAL.test(err.message)) {
				throw err
			}
			error = `${err}`
		}
		// the check that a file isn't Perforce's runs on the commit server
		if (attempt > 0 || edgeServerAddress || !await deleteStrayFiles(p4, logger, workspace, cl, error)) {
			break
		}
	}
	logger.warn(sanitizeError(`Could not resolve CL ${cl}: ${error}`))
	// not the CL's number: it's a new one each retry, and the blockage would look changed every time
	const stderr = error.match(/STDERR:([^]*?)STDOUT:/)
	return "Perforce could not resolve the merge in RoboMerge's workspace"
		+ (stderr ? `:\n${stderr[1].trim()}` : ' (see the RoboMerge log)')
}

// Whether every file the error names was deleted. One Perforce has in the workspace, synced or open, is not,
// nor one reached through a link out of the workspace. Names p4 would read as revisions or wildcards aren't checked.
async function deleteStrayFiles(p4: PerforceContext, logger: ContextualLogger, workspace: Workspace, cl: number, error: string) {
	const files = strayFilesInResolveError(error, workspace.directory)
	if (files.length === 0 || files.some(file => /[@#%*]/.test(file))) {
		return false
	}
	try {
		const root = await fs.realpath(workspace.directory)
		for (const file of files) {
			if (!isUnder(Path.join(await fs.realpath(Path.dirname(file)), Path.basename(file)), root)) {
				return false
			}
		}
		const known = (await p4.fstat(workspace, files, {quiet: true, skipMissing: true}) as any[])
			.filter(file => file.haveRev !== undefined || file.action !== undefined)
		if (known.length > 0) {
			return false
		}
		for (const file of files) {
			await fs.rm(file, {force: true})
		}
	}
	catch (err) {
		logger.warn(sanitizeError(`Could not delete the files in the way of resolving CL ${cl}: ${err}`))
		return false
	}
	logger.warn(sanitizeError(`Deleted files in the way of resolving CL ${cl}, which aren't Perforce's: ${files.join(', ')}`))
	return true
}
