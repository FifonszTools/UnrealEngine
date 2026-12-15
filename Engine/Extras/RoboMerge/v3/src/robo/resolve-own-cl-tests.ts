// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { promises as fs } from 'fs'
import * as os from 'os'
import * as Path from 'path'
import { ContextualLogger } from '../common/logger'
import { PerforceContext } from '../common/perforce'
import { resolveOwnCl, strayFilesInResolveError } from './resolve-own-cl'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('ResolveOwnCl')

	let fails = 0
	let assertions = 0
	const expect = (name: string, cond: boolean, got: unknown) => {
		if (!cond) {
			logger.error(`${name} failed: ${colors.error(JSON.stringify(got))}`)
			++fails
		}
		++assertions
	}

	const base = await fs.mkdtemp(Path.join(os.tmpdir(), 'resolve-own-cl-'))
	const root = Path.join(base, 'ws')
	const workspace = {name: 'ws', directory: root}
	const stray = Path.join(root, 'Tests', 'n.txt')
	const p4Error = (file: string) => new Error(`P4 Error: p4 -c ws -ztag resolve -am -c5\nSTDERR:\n${file} - can't overwrite existing file.\n\nSTDOUT:\n... clientFile ${file}\n`)
	const LOG_ONLY = "Perforce could not resolve the merge in RoboMerge's workspace (see the RoboMerge log)"

	const named = (error: string) => strayFilesInResolveError(error, root)
	expect('the file p4 won\'t write over is named, once', JSON.stringify(named(`${p4Error(stray)}\n${p4Error(stray)}`)) === JSON.stringify([stray]),
		named(`${p4Error(stray)}\n${p4Error(stray)}`))
	expect('a file outside the workspace root names none', named(`${p4Error(stray)}\n${p4Error('/elsewhere/n.txt')}`).length === 0, null)
	expect('a workspace whose name starts with this one\'s is outside it', named(`${p4Error(root + '2/n.txt')}`).length === 0, null)
	expect('a path climbing out of the root is outside it', named(`${p4Error(Path.join(root, 'Tests') + '/../../n.txt')}`).length === 0, null)
	expect('another error names none', named('P4 Error: resolve skipped').length === 0, null)

	// a fake p4: resolve fails with each error given in turn, then succeeds; fstat answers with the records given
	const resolved = { resolved: true }
	const fakeP4 = (errors: Error[], fstat: object[] | Error = []) => {
		const calls = { resolve: 0, fstat: 0, fstatOpts: undefined as any }
		const p4 = {
			resolve: async () => {
				const err = errors[calls.resolve++]
				if (err) {
					throw err
				}
				return resolved
			},
			fstat: async (_ws: unknown, _files: string[], opts: unknown) => {
				++calls.fstat
				calls.fstatOpts = opts
				if (fstat instanceof Error) {
					throw fstat
				}
				return fstat
			}
		} as unknown as PerforceContext
		return { p4, calls }
	}
	const writeFile = async (file: string) => {
		await fs.mkdir(Path.dirname(file), {recursive: true})
		await fs.writeFile(file, 'left by an earlier failure')
	}
	const exists = (file: string) => fs.access(file).then(() => true, () => false)

	try {
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray)])
			const result = await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('a file in the way that isn\'t Perforce\'s is deleted and the resolve run again', result === resolved as any && calls.resolve === 2, {result, calls})
			expect('the file in the way is gone', !await exists(stray), stray)
			expect('a path p4 doesn\'t know isn\'t an error', calls.fstatOpts && calls.fstatOpts.skipMissing === true, calls.fstatOpts)
		}
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray)], [{ depotFile: '//Target/Tests/n.txt', headRev: '1' }])
			await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('a depot file the workspace doesn\'t have is deleted', !await exists(stray) && calls.resolve === 2, calls)
		}
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray)], [{ clientFile: stray, haveRev: '1' }])
			const result = await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('a file Perforce has is not deleted', await exists(stray) && calls.resolve === 1, calls)
			expect('the refusal has p4\'s error', typeof result === 'string' && result.includes(`${stray} - can't overwrite existing file.`) && !result.includes('clientFile'), result)
			expect('the refusal doesn\'t name the merge\'s changelist', typeof result === 'string' && !result.includes('CL 5'), result)
		}
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray)], [{ clientFile: stray, action: 'add' }])
			await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('a file open in the workspace is not deleted', await exists(stray) && calls.resolve === 1, calls)
		}
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray)], new Error('P4 Error: fstat refused'))
			const result = await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('nothing is deleted when fstat fails', await exists(stray) && calls.resolve === 1 && typeof result === 'string', {result, calls})
		}
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray)])
			const result = await resolveOwnCl(p4, logger, workspace, 5, 'normal', 'edge:1666')
			expect('nothing is deleted in a workspace on an edge server', await exists(stray) && calls.fstat === 0 && typeof result === 'string', {result, calls})
		}
		{
			const odd = Path.join(root, 'Tests', 'a%40b.txt')
			await writeFile(odd)
			const { p4, calls } = fakeP4([p4Error(odd)])
			await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('a name p4 reads differently is not deleted', await exists(odd) && calls.fstat === 0, calls)
		}
		{
			const outside = Path.join(base, 'outside', 'n.txt')
			await writeFile(outside)
			// a junction on Windows needs no privilege
			await fs.symlink(Path.dirname(outside), Path.join(root, 'link'), process.platform === 'win32' ? 'junction' : 'dir')
			const { p4, calls } = fakeP4([p4Error(Path.join(root, 'link', 'n.txt'))])
			await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('a file reached through a link out of the workspace is not deleted', await exists(outside) && calls.resolve === 1, calls)
		}
		{
			await writeFile(stray)
			const { p4, calls } = fakeP4([p4Error(stray), new Error('P4 Error: then this'), p4Error(stray)])
			const result = await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('the resolve is run again only once, and its error reported', result === LOG_ONLY && calls.resolve === 2, {result, calls})
		}
		{
			const { p4, calls } = fakeP4([new Error('P4 Error: something else')])
			const result = await resolveOwnCl(p4, logger, workspace, 5, 'normal')
			expect('any other p4 error is returned without deleting anything', result === LOG_ONLY && calls.resolve === 1 && calls.fstat === 0, {result, calls})
		}
		{
			const { p4 } = fakeP4([new TypeError('a bug')])
			const thrown = await resolveOwnCl(p4, logger, workspace, 5, 'normal').then(() => null, err => err)
			expect('an error of RoboMerge\'s own is still thrown', thrown instanceof TypeError, `${thrown}`)
		}
	}
	finally {
		await fs.rm(base, {recursive: true, force: true})
	}

	if (fails === 0) {
		logger.info(`ResolveOwnCl tests passed (${assertions} assertions)`)
	}
	else {
		logger.error(`ResolveOwnCl tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
