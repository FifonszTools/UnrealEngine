// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { promises as fs } from 'fs'
import * as os from 'os'
import * as Path from 'path'
import { ContextualLogger } from '../common/logger'
import { parseZTag, ResolveResult } from '../common/perforce'
import { checkMergedJson, decode, jsonDefects, mergedJsonFiles, newDefects } from './json-merge-check'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('JsonMergeCheck')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}

	const entry = (name: string, extra = '') => `\t\t{\r\n\t\t\t"Name": "${name}",\r\n\t\t\t"Enabled": true${extra}\r\n\t\t}`
	const descriptor = (plugins: string[], tail = '') => `{\r\n\t"FileVersion": 3,\r\n\t"Plugins": [\r\n${plugins.join(',\r\n')}\r\n\t]${tail}\r\n}`
	const defects = (text: string) => { const found = jsonDefects(text, true); return found.invalid ? [found.invalid] : found.defects }

	// what UE's reader takes
	{
		assert(defects(descriptor([entry('A'), entry('B')])).length === 0, 'a plain descriptor')
		assert(defects('\uFEFF' + descriptor([entry('A')])).length === 0, 'a byte order mark')
		assert(defects(descriptor([entry('A'), entry('B')]).replace(/\t\t\}\r\n\t\]/, '\t\t},\r\n\t]')).length === 0, 'a comma before ]')
		assert(defects(descriptor([entry('A')], ',\r\n\t"EditorOnly": true')).length === 0, 'more keys')
		assert(defects('{"a": [1, -2.5e3, true, false, null, "x\\"y"]}').length === 0, 'every kind of literal')
	}

	// what it doesn't
	{
		const invalid = (text: string, why: string) => {
			const found = jsonDefects(text, true)
			assert(!!found.invalid, `${why} is invalid (got ${JSON.stringify(found)})`)
		}
		invalid(descriptor([entry('A'), entry('B')]).replace(/},\r\n/, '}\r\n'), 'a missing comma')
		invalid(descriptor([entry('A')]).replace('"Enabled": true', '"Enabled": true,'), 'a comma before }')
		invalid(descriptor([entry('A')]).replace('"FileVersion": 3,', '"FileVersion": 3, // three'), 'a comment')
		invalid(descriptor([entry('A')]).replace('\t"Plugins"', '>>>> ORIGINAL\r\n\t"Plugins"'), 'conflict markers')
		invalid(descriptor([entry('A')]) + '}', 'text after the end')
		invalid(descriptor([entry('A')]).slice(0, -3), 'a cut-off file')
		invalid('{"a": "line\nbreak"}', 'a line break in a string')
		const found = jsonDefects(descriptor([entry('A'), entry('B')]).replace(/},\r\n/, '}\r\n'), true)
		assert(/^is not valid JSON \(line 8: /.test(found.invalid || ''), `the line it fails on (got ${found.invalid})`)
	}

	// defects a valid descriptor can have
	{
		const twice = defects(descriptor([entry('A'), entry('B'), entry('A')]))
		assert(twice.join('|') === 'lists "A" in Plugins more than once', `a plugin twice (got ${twice})`)
		const thrice = defects(descriptor([entry('A'), entry('A'), entry('A')]))
		assert(thrice.length === 2, `a plugin three times is two defects (got ${thrice})`)
		const noName = defects(descriptor([entry('A'), '\t\t{\r\n\t\t\t"Enabled": true\r\n\t\t}']))
		assert(noName.join('|') === 'has an entry in Plugins with no Name', `an entry with no Name (got ${noName})`)
		const twoNames = defects(descriptor([entry('A', ',\r\n\t\t\t"Name": "C"')]))
		assert(twoNames.join('|') === 'repeats the key Plugins["A"].Name', `an entry with two Names (got ${twoNames})`)
		const key = defects(descriptor([entry('A')], ',\r\n\t"EditorOnly": true,\r\n\t"EditorOnly": true'))
		assert(key.join('|') === 'repeats the key EditorOnly', `a repeated top-level key (got ${key})`)
		const modules = defects('{"Modules": [{"Name": "M", "Type": "Runtime"}, {"Name": "M", "Type": "Editor"}]}')
		assert(modules.join('|') === 'lists "M" in Modules more than once', `a module twice (got ${modules})`)
		const cased = defects(descriptor([entry('Foo'), entry('B'), entry('foo')]))
		assert(cased.join('|') === 'lists "Foo" in Plugins more than once', `names match ignoring case, as in UE (got ${cased})`)
		const other = defects('{"LocalizationTargets": [{"Name": "L"}, {"Name": "L"}], "Other": [{"x": 1}]}')
		assert(other.length === 0, `only Plugins and Modules entries are known by Name (got ${other})`)

		// any other JSON file: whether it parses, and repeated keys
		const plain = jsonDefects(descriptor([entry('A'), entry('B'), entry('A'), '\t\t{\r\n\t\t\t"Enabled": true\r\n\t\t}']), false)
		assert(!plain.invalid && plain.defects.length === 0, `Plugins in a plain JSON file is just a list (got ${JSON.stringify(plain)})`)
		const repeated = jsonDefects('{"a": {"b": 1, "b": 2}, "c": [{"d": 1, "d": 1}]}', false)
		assert(repeated.defects.join('|') === 'repeats the key a.b|repeats the key c[].d', `repeated keys in a plain JSON file (got ${JSON.stringify(repeated)})`)
		assert(!!jsonDefects('{"a": 1 "b": 2}', false).invalid, 'a plain JSON file that doesn\'t parse')
		const rootArray = jsonDefects('[{"d": 1, "d": 1}, {"Name": "A", "e": 1, "e": 1}]', false)
		assert(rootArray.defects.join('|') === 'repeats the key [].d|repeats the key [].e', `repeated keys under a top-level array (got ${JSON.stringify(rootArray)})`)
		// only a descriptor's entries are known by Name: here renaming an entry doesn't make its repeated key new
		const renamed = (name: string) => `{"x": [{"Name": "${name}", "k": 1, "k": 1}]}`
		assert(newDefects(renamed('B'), renamed('A'), '{"x": []}', false).length === 0, 'a renamed entry in a plain JSON file')
	}

	// only what the merge brought in counts
	{
		const added = (merged: string, yours: string, theirs: string) => newDefects(merged, yours, theirs, true)
		const base = descriptor([entry('A'), entry('B')])
		const yours = descriptor([entry('A'), entry('X'), entry('B')])
		const theirs = descriptor([entry('A'), entry('B'), entry('X')])
		const merged = descriptor([entry('A'), entry('X'), entry('B'), entry('X')])
		assert(added(merged, yours, theirs).join('|') === 'lists "X" in Plugins more than once', 'both sides added the same plugin')
		assert(added(yours, yours, theirs).length === 0, 'a good merge')
		const had = descriptor([entry('A'), entry('A'), entry('B')])
		assert(added(descriptor([entry('A'), entry('A'), entry('B'), entry('C')]), had, base).length === 0, 'a defect yours had')
		assert(added(descriptor([entry('C'), entry('A'), entry('A'), entry('B')]), base, had).length === 0, 'a defect theirs had')
		assert(added(descriptor([entry('A'), entry('A'), entry('A'), entry('B')]), had, base).length === 1, 'one more of a defect yours had')
		const broken = base.replace(/},\r\n/, '}\r\n')
		assert(/^is not valid JSON/.test(added(broken, yours, theirs).join('|')), 'a merge that breaks the file')
		assert(added(broken, broken, theirs).length === 0, 'yours already broken')
		assert(added(merged, yours, broken).length === 0, 'theirs broken: what it had can\'t be told')
		const keyed = (extra: string) => descriptor([entry('B'), entry('A', extra)])
		assert(added(descriptor([entry('A', ',\r\n\t\t\t"Optional": true,\r\n\t\t\t"Optional": true'), entry('B')]),
			keyed(',\r\n\t\t\t"Optional": true,\r\n\t\t\t"Optional": true'), base).length === 0, 'a repeated key in an entry that moved')
	}

	// the merges resolve -am -ztag reports, as p4 prints them
	{
		const file = (name: string, how: string, startFromRev = '1', endFromRev = '2') => [
			`... clientFile /ws/robo/${name}`, `... fromFile //S/Main/${name}`, `... startFromRev ${startFromRev}`, `... endFromRev ${endFromRev}`,
			'... resolveType content', '... resolveFlag c', '... contentResolveType 3waytext', '',
			'Diff chunks: 1 yours + 1 theirs + 0 both + 0 conflicting', `... toFile //robo/${name}`, `... how ${how}`, `... fromFile //S/Main/${name}`, '',
		].join('\n')
		const output = parseZTag([
			file('G.uproject', 'merge from'),
			file('P.uplugin', 'copy from'),
			file('c.txt', 'merge from'),
			file('Q.UPLUGIN', 'merge from', 'none', '5'),
			file('d.json', 'merge from'),
			file('e.json', 'copy from'),
		].join('\n'))
		const merged = mergedJsonFiles(output)
		assert(merged.map(m => m.toFile).join(' ') === '//robo/G.uproject //robo/Q.UPLUGIN //robo/d.json', `only merged JSON files (got ${JSON.stringify(merged)})`)
		assert(merged[1].startFromRev === 1 && merged[1].endFromRev === 5, 'a range from the first revision')
		assert(merged[0].clientFile === '/ws/robo/G.uproject' && merged[0].fromFile === '//S/Main/G.uproject', 'paths')
		assert(mergedJsonFiles(null).length === 0, 'nothing resolved')

		// a file the resolve skipped prints no how, so its fields run into the next file's
		const skipped = [`... clientFile /ws/robo/a.ini`, '... fromFile //S/Main/a.ini', '... startFromRev 1', '... endFromRev 2',
			'... resolveType content', '... resolveFlag c', '... contentResolveType 3waytext', '', 'Diff chunks: 0 yours + 0 theirs + 0 both + 1 conflicting', ''].join('\n')
		const afterSkip = mergedJsonFiles(parseZTag(skipped + '\n' + file('G.uplugin', 'merge from')))
		assert(afterSkip.length === 1 && afterSkip[0].clientFile === '/ws/robo/G.uplugin' && afterSkip[0].fromFile === '//S/Main/G.uplugin',
			`a merge after a skipped file (got ${JSON.stringify(afterSkip)})`)
	}

	// reading the merge from the workspace
	{
		const dir = await fs.mkdtemp(Path.join(os.tmpdir(), 'json-merge-check-'))
		try {
			const yours = descriptor([entry('A'), entry('X'), entry('B')])
			const theirs = descriptor([entry('A'), entry('B'), entry('X')])
			const write = async (name: string, content: string) => { await fs.writeFile(Path.join(dir, name), content); return Path.join(dir, name) }
			const at = async (name: string, content: string) => ({
				clientFile: await write(name, content), toFile: `//robo/${name}`, fromFile: `//S/Main/${name}`, startFromRev: 1, endFromRev: 2
			})
			const printed: string[] = []
			const print = async (path: string) => { printed.push(path); return path.endsWith('#head') ? yours : theirs }
			const warnings: string[] = []
			const warn = (message: string) => { warnings.push(message) }
			const dontAccept = "DON'T ACCEPT PERFORCE'S MERGE OF THIS FILE, merge it by hand; Perforce merges it the same way each time. "

			const good = await checkMergedJson([await at('Good.uplugin', yours)], print, warn)
			assert(good === null && printed.length === 0, 'a merge with no defect prints nothing')

			const found = await checkMergedJson([
				await at('Good.uplugin', yours),
				await at('Bad.uproject', descriptor([entry('A'), entry('X'), entry('B'), entry('X')])),
			], print, warn)
			assert(printed.join(' ') === '//robo/Bad.uproject#head //S/Main/Bad.uproject#2', `yours and theirs printed (got ${printed})`)
			assert(!!found && found.conflicts.length === 1 && found.conflicts[0].fromFile === '//S/Main/Bad.uproject'
				&& found.conflicts[0].resolveType === 'content', `the bad merge is a conflict (got ${JSON.stringify(found)})`)
			assert(!!found && found.explanation.startsWith(`Bad.uproject: ${dontAccept}Perforce merged it without a conflict, but the result lists "X" in Plugins more than once`),
				`why (got ${found && found.explanation})`)

			printed.length = 0
			const inherited = await checkMergedJson([await at('Had.uplugin', descriptor([entry('A'), entry('A')]))],
				async (path: string) => { printed.push(path); return descriptor([entry('A'), entry('A')]) }, warn)
			assert(inherited === null && printed.length === 2, 'a defect a side had is not a conflict')

			// a print that fails, or a merge that isn't on disk, lets the merge go in unchecked
			const failed = await checkMergedJson([await at('Fail.uplugin', descriptor([entry('A'), entry('A')]))],
				async () => { throw new Error('p4 is down') }, warn)
			const missing = await checkMergedJson([{ ...await at('Gone.uplugin', yours), clientFile: Path.join(dir, 'nothing-here') }], print, warn)
			assert(failed === null && missing === null, 'nothing blocked when the check cannot be made')
			assert(warnings.length === 2 && warnings[0].includes('//robo/Fail.uplugin') && warnings[0].includes('p4 is down'), `warned (got ${warnings})`)

			// one file that can't be checked doesn't stop the next
			const bad = descriptor([entry('A'), entry('X'), entry('B'), entry('X')])
			const next = await checkMergedJson([{ ...await at('Gone2.uplugin', yours), clientFile: Path.join(dir, 'nothing-here') },
				await at('Bad2.uplugin', bad)], print, warn)
			assert(!!next && next.conflicts.length === 1, 'the next file is still checked')

			// UTF-16, as UE saves a descriptor with characters outside ANSI
			const utf16 = Buffer.concat([Buffer.from([0xFF, 0xFE]), Buffer.from(yours, 'utf16le')])
			assert(decode(utf16) === yours && decode(Buffer.from(yours)) === yours, 'UTF-16 and UTF-8 read')
			const be = Buffer.concat([Buffer.from([0xFE, 0xFF]), Buffer.from(yours, 'utf16le').swap16()])
			assert(decode(be) === yours, 'big-endian UTF-16 read')
			printed.length = 0
			const wide = await checkMergedJson([{ ...await at('Wide.uplugin', yours), clientFile: await write('Wide.uplugin', utf16 as any) }], print, warn)
			assert(wide === null && printed.length === 0, 'a good UTF-16 merge prints nothing')

			// a plain JSON file: a merge that doesn't parse blocks, a name listed twice doesn't
			printed.length = 0
			const sides = async (path: string) => { printed.push(path); return path.endsWith('#head') ? '{"a": [1, 2],\n"b": 1}' : '{"a": [1],\n"b": 2}' }
			const broken = await checkMergedJson([await at('data.json', '{"a": [1, 2]\n"b": 2}')], sides, warn)
			assert(!!broken && broken.conflicts.length === 1 && broken.explanation.startsWith(`data.json: ${dontAccept}Perforce merged it without a conflict, but the result is not valid JSON`),
				`a JSON merge that doesn't parse (got ${JSON.stringify(broken)})`)
			printed.length = 0
			const listed = await checkMergedJson([await at('list.json', descriptor([entry('A'), entry('X'), entry('B'), entry('X')]))], print, warn)
			assert(listed === null && printed.length === 0, `a JSON file listing a name twice prints nothing (got ${JSON.stringify(listed)}, ${printed})`)
			const key = await checkMergedJson([await at('key.json', '{"a": 1, "b": 2, "b": 2}')], async () => '{"a": 1, "b": 2}', warn)
			assert(!!key && key.explanation.includes('repeats the key b'), `a key both sides added (got ${JSON.stringify(key)})`)

			// comments on both sides: neither parses, so the merge goes in unchecked and without a warning
			const warned = warnings.length
			const commented = await checkMergedJson([await at('tsconfig.json', '{\n// x\n"a": 1\n"b": 2}')], async () => '{\n// x\n"a": 1}', warn)
			assert(commented === null && warnings.length === warned, 'a JSON file with comments')

			// the explanation goes with the conflicts, for a shelf's description as well as the blockage
			const resolved = new ResolveResult(null, ['success'], logger)
			resolved.addConflicts(found!.conflicts, found!.explanation)
			assert(resolved.hasConflict() && resolved.getConflictsText().startsWith(`Bad.uproject: ${dontAccept}`) && resolved.getExplanations() === found!.explanation,
				`conflicts text (got ${resolved.getConflictsText()})`)
			const plain = new ResolveResult(null, ['success'], logger)
			plain.addConflicts(found!.conflicts)
			assert(!plain.getConflictsText().includes(dontAccept), 'no explanation, none in the text')
		}
		finally {
			await fs.rm(dir, { recursive: true, force: true })
		}
	}

	if (fails === 0) {
		logger.info(`JSON merge check tests passed (${assertions} assertions)`)
	}
	return fails
}
