// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { promises as fs } from 'fs'
import * as os from 'os'
import * as Path from 'path'
import { ContextualLogger } from '../common/logger'
import { ConflictedResolveNFile } from '../common/perforce'
import { mergeConflictsByStructure, structuredMerge, StructuredMergeOps } from './structured-merge'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('StructuredMerge')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}
	const merged = (path: string, base: string, theirs: string, yours: string) => {
		const result = structuredMerge(path, base, theirs, yours)
		return 'merged' in result ? result.merged : null
	}
	const declines = (path: string, base: string, theirs: string, yours: string, why: string) => {
		const result = structuredMerge(path, base, theirs, yours)
		assert('decline' in result, `${why} declines (got ${JSON.stringify(result)})`)
	}

	// .ini: by section and key
	{
		const ini = (...lines: string[]) => lines.join('\n') + '\n'
		const base = ini('[S]', 'A=1', 'B=2')
		assert(merged('Config/Game.ini', base, ini('[S]', 'A=1', 'T=1', 'B=2'), ini('[S]', 'A=1', 'Y=1', 'B=2')) === ini('[S]', 'A=1', 'T=1', 'Y=1', 'B=2'),
			'keys both sides added at one place')
		assert(merged('Config/Game.ini', base, ini('[S]', 'A=5', 'B=2'), ini('[S]', 'A=1', 'B=6')) === ini('[S]', 'A=5', 'B=6'), 'neighbouring keys each side changed')
		assert(merged('Config/Game.ini', ini('[S]', '+X=1', '+X=2'), ini('[S]', '+X=1', '+X=2', '+X=3'), ini('[S]', '+X=1', '+X=2', '+X=4')) === ini('[S]', '+X=1', '+X=2', '+X=3', '+X=4'),
			'array lines both sides added')
		assert(merged('Config/Game.ini', base, ini('[S]', 'A=1', 'B=2', '[T]', 'C=1'), ini('[S]', 'A=1', 'B=2', 'Y=1')) === ini('[S]', 'A=1', 'B=2', 'Y=1', '[T]', 'C=1'),
			'a section theirs added')
		declines('Config/Game.ini', base, ini('[S]', 'A=5', 'B=2'), ini('[S]', 'A=6', 'B=2'), 'a key both sides changed')
		declines('Config/Game.ini', base, ini('[S]', 'A=1', 'K=1', 'B=2'), ini('[S]', 'A=1', 'B=2', 'K=2'), 'a key both sides added with different values')
		declines('Config/Game.ini', ini('[S]', 'A=1', '[T]', 'C=1', 'D=1'), ini('[S]', 'A=1'), ini('[S]', 'A=1', 'Y=1', '[T]', 'C=1', 'D=2'),
			'a section theirs removed and yours changed')
		const crlf = merged('Config/Game.ini', base, ini('[S]', 'A=1', 'T=1', 'B=2'), ini('[S]', 'A=1', 'Y=1', 'B=2').replace(/\n/g, '\r\n'))
		assert(crlf === ini('[S]', 'A=1', 'T=1', 'Y=1', 'B=2').replace(/\n/g, '\r\n'), `yours' line endings (got ${JSON.stringify(crlf)})`)
		const bom = '\uFEFF'
		assert(merged('Config/Game.ini', base, ini('[S]', 'A=1', 'T=1', 'B=2'), bom + ini('[S]', 'A=1', 'Y=1', 'B=2')) === bom + ini('[S]', 'A=1', 'T=1', 'Y=1', 'B=2'), 'yours\' byte order mark')
		assert(merged('Config/Game.ini', '[S]\nA=1\nB=2', '[S]\nA=1\nT=1\nB=2', '[S]\nA=1\nY=1\nB=2') === '[S]\nA=1\nT=1\nY=1\nB=2', 'no final newline')
	}

	// a descriptor: by key, and by Name in Plugins and Modules
	{
		const entry = (name: string, extra = '') => `\t\t{\n\t\t\t"Name": "${name}",\n\t\t\t"Enabled": true${extra}\n\t\t}`
		const descriptor = (...plugins: string[]) => `{\n\t"FileVersion": 3,\n\t"Plugins": [\n${plugins.join(',\n')}\n\t]\n}\n`
		const [a, b] = [entry('A'), entry('B')]
		const base = descriptor(a, b)
		assert(merged('Game.uproject', base, descriptor(a, b, entry('T')), descriptor(a, b, entry('Y'))) === descriptor(a, b, entry('T'), entry('Y')),
			'plugins both sides added at the end')
		assert(merged('P.uplugin', base, descriptor(a, b, entry('X')), descriptor(a, entry('X'), b)) === descriptor(a, entry('X'), b),
			'a plugin both sides added in different places is listed once')
		assert(merged('Game.uproject', base, descriptor(entry('A', ',\n\t\t\t"Optional": true'), b), descriptor(a, b, entry('Y'))) === descriptor(entry('A', ',\n\t\t\t"Optional": true'), b, entry('Y')),
			'a plugin theirs changed and one yours added')
		declines('Game.uproject', base, descriptor(a, b, entry('X')), descriptor(a, entry('X', ',\n\t\t\t"Optional": true'), b), 'a plugin both sides added differently')
		declines('Game.uproject', base, descriptor(entry('A', ',\n\t\t\t"Optional": true'), b), descriptor(entry('A', ',\n\t\t\t"Optional": false'), b), 'a plugin both sides changed')
		declines('Game.uproject', base, descriptor(a, b, entry('T')), descriptor(a, b, entry('Y')).replace('"FileVersion": 3,', '"FileVersion": 3, // three'), 'a comment')
		declines('Game.uproject', base, descriptor(a, b, entry('T')), descriptor(a, b, entry('Y')).slice(0, -3), 'yours not valid JSON')
		const noName = '\t\t{\n\t\t\t"Enabled": true\n\t\t}'
		declines('Game.uproject', base, descriptor(a, b, entry('T')), descriptor(a, b, noName), 'an entry with no Name')
	}

	declines('Source/Foo.cpp', 'a\n', 'b\n', 'c\n', 'a file that is not .ini or a descriptor')
	declines('Config/Game.json', '{}', '{"a": 1}', '{"b": 1}', 'a plain JSON file')

	// the whole pass: every conflict merged, or nothing changed
	{
		const dir = await fs.mkdtemp(Path.join(os.tmpdir(), 'structured-merge-'))
		try {
			const ini = (...lines: string[]) => lines.join('\n') + '\n'
			const sides: { [path: string]: Buffer } = {}
			// yours is the file on disk; base and theirs are printed
			const conflict = async (name: string, base: string, theirs: string, yours: string | Buffer) => {
				const clientFile = Path.join(dir, name)
				await fs.writeFile(clientFile, yours)
				sides[`//S/Base/${name}#1`] = Buffer.from(base)
				sides[`//S/Main/${name}#2`] = Buffer.from(theirs)
				return { clientFile, fromFile: `//S/Main/${name}`, startFromRev: 1, endFromRev: 2, resolveType: 'content', resolveFlag: 'c', contentResolveType: '3waytext' } as ConflictedResolveNFile
			}
			const calls: string[] = []
			const ops = (overrides: Partial<StructuredMergeOps> = {}): StructuredMergeOps => ({
				bases: async files => new Map(files.map(file => [file, `//S/Base/${Path.basename(file)}#1`])),
				types: async files => new Map(files.map(file => [file, { headType: file.endsWith('Wide.ini') ? 'utf16' : 'text', type: file.endsWith('Wide.ini') ? 'utf16' : 'text', depotFile: `//S/Dev/${Path.basename(file)}` }])),
				print: async path => { if (!(path in sides)) throw new Error(`no ${path}`); return sides[path] },
				acceptMerged: async files => { calls.push(`resolve -af ${files.length}`) },
				edit: async files => { calls.push(`edit ${files.length}`) },
				...overrides
			})
			const base = ini('[S]', 'A=1', 'B=2')
			const good = await conflict('Game.ini', base, ini('[S]', 'A=1', 'T=1', 'B=2'), ini('[S]', 'A=1', 'Y=1', 'B=2'))
			const other = await conflict('Engine.ini', base, ini('[S]', 'A=5', 'B=2'), ini('[S]', 'A=1', 'B=6'))

			const done = await mergeConflictsByStructure([good, other], ops())
			assert(done.outcome === 'merged' && done.depotFiles.join(' ') === '//S/Dev/Game.ini //S/Dev/Engine.ini', `both merged (got ${JSON.stringify(done)})`)
			assert(calls.join(', ') === 'resolve -af 2, edit 2', `resolve -af, then edit (got ${calls})`)
			assert(await fs.readFile(good.clientFile, 'utf8') === ini('[S]', 'A=1', 'T=1', 'Y=1', 'B=2'), 'the merge is written')

			// nothing changed unless every file merges
			calls.length = 0
			const clash = await conflict('Clash.ini', base, ini('[S]', 'A=5', 'B=2'), ini('[S]', 'A=6', 'B=2'))
			const binary = { ...good, contentResolveType: '2wayraw' }
			const cpp = await conflict('Foo.cpp', 'a\n', 'b\n', 'c\n')
			const wide = await conflict('Wide.ini', base, ini('[S]', 'A=1', 'T=1', 'B=2'), ini('[S]', 'A=1', 'Y=1', 'B=2'))
			for (const [name, conflicts] of [['a file that declines', [other, clash]], ['a binary conflict', [binary]], ['a file of another kind', [other, cpp]],
				['a UTF-16 file', [wide]], ['no conflicts', []]] as [string, ConflictedResolveNFile[]][]) {
				const outcome = await mergeConflictsByStructure(conflicts, ops())
				assert(outcome.outcome === 'declined' && calls.length === 0, `${name}: declined, nothing changed (got ${JSON.stringify(outcome)}, ${calls})`)
			}
			assert(await fs.readFile(clash.clientFile, 'utf8') === ini('[S]', 'A=6', 'B=2'), 'a declined file is left as it was')
			const unread = await mergeConflictsByStructure([other], ops({ print: async () => { throw new Error('p4 is down') } }))
			const noBase = await mergeConflictsByStructure([other], ops({ bases: async () => new Map() }))
			const typeChange = await mergeConflictsByStructure([other], ops({ types: async files => new Map(files.map(file => [file, { headType: 'text', type: 'text+x', depotFile: '//S/Dev/x' }])) }))
			assert(unread.outcome === 'declined' && noBase.outcome === 'declined' && typeChange.outcome === 'declined' && calls.length === 0,
				'a failed read, no base, or a type change: declined')
			// bytes that aren't UTF-8 couldn't be written back as they were
			const latin1 = await conflict('Latin.ini', base, ini('[S]', 'A=1', 'T=1', 'B=2'), Buffer.from(ini('[S]', 'A=1', 'Y=caf\xe9', 'B=2'), 'latin1'))
			const notUtf8 = await mergeConflictsByStructure([latin1], ops())
			assert(notUtf8.outcome === 'declined' && calls.length === 0, `not UTF-8: declined (got ${JSON.stringify(notUtf8)})`)

			// the workspace's line endings, as on disk and as printed through it
			const crlf = (text: string) => text.replace(/\n/g, '\r\n')
			const windows = await conflict('Windows.ini', crlf(base), crlf(ini('[S]', 'A=1', 'T=1', 'B=2')), crlf(ini('[S]', 'A=1', 'Y=1', 'B=2')))
			const kept = await mergeConflictsByStructure([windows], ops())
			assert(kept.outcome === 'merged' && await fs.readFile(windows.clientFile, 'utf8') === crlf(ini('[S]', 'A=1', 'T=1', 'Y=1', 'B=2')),
				`CRLF kept (got ${JSON.stringify(kept)})`)
			calls.length = 0

			// a failure once the changelist is being changed
			const refused = await conflict('Refused.ini', base, ini('[S]', 'A=5', 'B=2'), ini('[S]', 'A=1', 'B=6'))
			const failed = await mergeConflictsByStructure([refused], ops({ edit: async () => { throw new Error('edit refused') } }))
			assert(failed.outcome === 'failed' && String((failed as any).error).includes('edit refused'), `failed part way (got ${JSON.stringify(failed)})`)
		}
		finally {
			await fs.rm(dir, { recursive: true, force: true })
		}
	}

	if (fails === 0) {
		logger.info(`Structured merge tests passed (${assertions} assertions)`)
	}
	return fails
}
