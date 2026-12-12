// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { ContextualLogger } from '../common/logger'
import { IntegratedRecord } from '../common/perforce'
import { PersistentConflict } from './conflict-interfaces'
import { conflictedFiles, findResolvingChange, ResolvingChangeP4, submittedByOf } from './resolving-change'

export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('ResolvingChange')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}

	const conflict = (kind: string, detailsSnapshot?: string[]) => ({ blockedBranchName: 'MAIN', targetBranchName: 'DEV', cl: 100, sourceCl: 100,
		author: 'a', owner: 'a', kind, time: new Date, nagCount: 0, ugsIssue: -1, ...(detailsSnapshot ? { detailsSnapshot } : {}) }) as PersistentConflict

	// takes the source file's revisions after startToRev up to endToRev; as from p4, the change is a string
	const record = (file: string, target: string, change: number, startToRev: string, endToRev: string): IntegratedRecord =>
		({ toFile: file, fromFile: target, startToRev, endToRev, startFromRev: '#none', endFromRev: '#1', how: 'copy into', change: `${change}` as any })

	const entry = (depotFile: string, rev: number, action = 'edit') => ({ depotFile, action, rev, type: 'text' })
	// The blocked change's files, in describe order
	const smallChange = [
		entry('//Src/Main/z.cpp', 1),
		entry('//Src/Main/a.cpp', 3),
		entry('//Src/Main/b.cpp', 5),
		entry('//Src/Main/c.cpp', 2),
		entry('//Src/Main/d.cpp', 4),
		entry('//Src/Main/m.cpp', 2, 'move/delete'),
	]
	// Integrations out of the source files from the blocked change on
	const records = [
		record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 3000, '#2', '#4'),
		record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1001, '#2', '#3'),
		record('//Src/Main/a.cpp', '//Src/Other/a.cpp', 900, '#2', '#3'),	// another stream
		record('//Src/Main/b.cpp', '//Src/Dev/b.cpp', 1002, '#4', '#5'),
		record('//Src/Main/b.cpp', '//Src/Other/b.cpp', 950, '#4', '#5'),	// another stream
		record('//Src/Main/c.cpp', '//Src/Dev/c.cpp', 5000, '#none', '#2'),
		record('//Src/Main/d.cpp', '//Src/Other/d.cpp', 6000, '#3', '#4'),	// another stream
		record('//Src/Main/m.cpp', '//Src/Dev/m.cpp', 800, '#1', '#2'),	// a move's old name
		record('//Src/Main/Engine/e0.cpp', '//Src/Dev/Engine/e0.cpp', 9000, '#none', '#1'),
		record('//Src/Main/Engine/e1.cpp', '//Src/Dev/Engine/e1.cpp', 8000, '#1', '#2'),	// older revisions only
		record('//Src/Main/z.cpp', '//Src/Dev/z.cpp', 700, '#1', '#2'),	// older revisions only
	]

	const fakeP4 = (targetChanges: {[cl: number]: {user: string, description: string}},
		opts?: {files?: typeof smallChange, path?: string, records?: IntegratedRecord[]}) => {
		const files = opts?.files || smallChange
		const integrations = opts?.records || records
		const calls = { integrated: [] as string[][], integratedOpts: [] as any[], describeOpts: [] as any[], files: [] as string[], filesMax: [] as (number | undefined)[],
			dirs: [] as string[], fstat: [] as string[][], fstatOpts: [] as any[] }
		const p4 = {
			describe: async (cl: number, describeOpts?: any) => {
				if (cl === 100) {
					calls.describeOpts.push(describeOpts || {})
					const max = describeOpts?.maxFiles
					return { user: 'a', status: 'submitted', description: 'd', path: opts?.path || '//Src/Main/...',
						entries: max ? files.slice(0, max) : files, date: null }
				}
				const change = targetChanges[cl]
				if (!change) {
					throw new Error(`no such changelist ${cl}`)
				}
				return { ...change, status: 'submitted', path: '', entries: [], date: null }
			},
			files: async (path: string, max?: number) => {
				calls.files.push(path)
				calls.filesMax.push(max)
				const m = /^(.*?)(\*|\/\.\.\.)?@=100$/.exec(path)
				if (!m) {
					return []
				}
				const under = (file: string) => m[2] === '*' ? file.startsWith(m[1]) && !file.slice(m[1].length).includes('/')
					: m[2] ? file.startsWith(m[1] + '/') : file === m[1]
				// as from p4: untyped fields are strings
				const found = files.filter(file => under(file.depotFile)).map(file => ({ ...file, rev: `${file.rev}` }))
				return max ? found.slice(0, max) : found
			},
			dirs: async (path: string) => {
				calls.dirs.push(path)
				const root = path.replace(/\*@=100$/, '')
				return [...new Set(files.map(file => file.depotFile).filter(file => file.startsWith(root) && file.slice(root.length).includes('/'))
					.map(file => root + file.slice(root.length).split('/')[0]))]
			},
			integrated: async (_ws: null, paths: string | string[], integratedOpts: any) => {
				const asked = typeof paths === 'string' ? [paths] : paths
				calls.integrated.push(asked)
				calls.integratedOpts.push(integratedOpts)
				// the server matches paths without regard to case
				const lower = asked.map(path => path.toLowerCase())
				return integrations.filter(r => lower.includes(r.toFile.toLowerCase()))
			},
			fstat: async (_ws: null, paths: string | string[], fstatOpts: any) => {
				const asked = typeof paths === 'string' ? [paths] : paths
				calls.fstat.push(asked)
				calls.fstatOpts.push(fstatOpts)
				// a file not in the change is skipped, as with skipMissing
				return asked.map(path => files.find(file => `${file.depotFile}@=100` === path)).filter(file => !!file)
					.map(file => ({ depotFile: file!.depotFile, headRev: `${file!.rev}`, headChange: '100', headAction: file!.action }))
			}
		} as unknown as ResolvingChangeP4
		return { p4, calls }
	}

	const merge = conflict('Merge conflict', ['//Src/Main/a.cpp (merge conflict)', '//Src/Main/b.cpp (branch conflict)', '',
		'Main/b.cpp - can\'t integrate: refused'])
	assert(conflictedFiles(merge).join() === '//Src/Main/a.cpp,//Src/Main/b.cpp', 'conflicted files are read from the conflict\'s details')
	assert(conflictedFiles(conflict('Exclusive check-out', ['bob://Src/Main/a.cpp'])).length === 0, 'only a merge conflict lists conflicted files')
	const mergeOn = (...files: string[]) => conflict('Merge conflict', files.map(file => `${file} (merge conflict)`))
	const limited = (calls: {describeOpts: any[]}) => calls.describeOpts.length > 0 && calls.describeOpts.every(o => o.maxFiles && o.maxFiles <= 100)
	const readsNoChange = (calls: {describeOpts: any[], files: string[], dirs: string[]}) =>
		calls.describeOpts.length === 0 && calls.files.length === 0 && calls.dirs.length === 0

	{
		const { p4, calls } = fakeP4({ 1001: { user: 'jane.doe', description: 'Hand merge' } })
		const found = await findResolvingChange(p4, merge, '//Src/Dev/...', logger)
		assert(!!found && found.cl === 1001 && found.author === 'jane.doe' && !found.resolvedBy,
			`the lowest change into the target is credited to its user, not a later one or one into another stream: ${found && found.cl}`)
		assert(calls.integrated.length === 1 && calls.integrated[0].join() === '//Src/Main/a.cpp', 'a hit on the first conflicted file asks nothing wider')
		assert(calls.fstat.length === 1 && calls.fstat[0].join() === '//Src/Main/a.cpp@=100', `the probe's revision is read from the blocked change: ${JSON.stringify(calls.fstat)}`)
		assert(calls.fstatOpts.every(o => o.skipMissing === true && o.quiet === true), 'a file missing from the change does not fail the others')
		const opts = calls.integratedOpts[0]
		assert(opts.intoOnly === true && opts.startCL === 100, 'integrations out of the source files from the blocked change on are asked for')
		assert(readsNoChange(calls), 'conflicted files are looked up by their paths, without describing the change or listing its files')
	}

	{
		// a busy edge: after the blocked change, RoboMerge took an older revision in a lower change than the one that took the blocked change
		const busy = [
			record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1001, '#1', '#2'),
			record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1050, '#2', '#3'),
		]
		const { p4 } = fakeP4({ 1001: { user: 'robomerge', description: 'Merge' }, 1050: { user: 'jane.doe', description: 'Hand merge' } }, { records: busy })
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/a.cpp'), '//Src/Dev/...', logger)
		assert(!!found && found.cl === 1050 && found.author === 'jane.doe',
			`a lower change that took only an older revision is not credited: ${found && found.cl}`)
	}

	{
		// for a#3: a record starting at #3 takes only later revisions, one ending at #2 only earlier ones
		const edges = [
			record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1001, '#3', '#4'),
			record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1002, '#1', '#2'),
			record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1003, '#none', '#3'),
			record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 10010, '#2', '#5'),	// higher, though lower as a string
		]
		const { p4 } = fakeP4({ 1003: { user: 'jane.doe', description: 'Hand merge' } }, { records: edges })
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/a.cpp'), '//Src/Dev/...', logger)
		assert(!!found && found.cl === 1003, `a record's range is after its start up to and including its end: ${found && found.cl}`)
	}

	{
		const { p4 } = fakeP4({ 1001: { user: 'jane.doe', description: 'Hand merge' } }, { records: [record('//src/main/A.cpp', '//Src/Dev/a.cpp', 1001, '#2', '#3')] })
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/a.cpp'), '//Src/Dev/...', logger)
		assert(!!found && found.cl === 1001, 'a record is matched to its file without regard to case')
	}

	{
		const { p4 } = fakeP4({}, { records: [record('//Src/Main/a.cpp', '//Src/Dev/a.cpp', 1001, '#1', '#2')] })
		assert(await findResolvingChange(p4, mergeOn('//Src/Main/a.cpp'), '//Src/Dev/...', logger) === null,
			'only older revisions taken: nothing found')
	}

	{
		const { p4, calls } = fakeP4({ 1002: { user: 'jane.doe', description: 'Hand merge' } })
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/d.cpp', '//Src/Main/c.cpp', '//Src/Main/b.cpp'), '//Src/Dev/...', logger)
		assert(calls.integrated.map(paths => paths.join()).join(';') === '//Src/Main/d.cpp;//Src/Main/c.cpp,//Src/Main/b.cpp',
			`a miss widens to the other conflicted files in one go: ${JSON.stringify(calls.integrated)}`)
		assert(calls.fstat.map(paths => paths.join()).join(';') === '//Src/Main/d.cpp@=100;//Src/Main/c.cpp@=100,//Src/Main/b.cpp@=100',
			`their revisions are read in one go too: ${JSON.stringify(calls.fstat)}`)
		assert(!!found && found.cl === 1002, `the lowest change into the target among them is found: ${found && found.cl}`)
		assert(readsNoChange(calls), 'conflicted files are not sampled from the change')
	}

	{
		const many = [...Array(499).keys()].map(i => `//Src/Main/Dir/f${i}.cpp`)
		const { p4, calls } = fakeP4({}, { files: many.map(file => entry(file, 1)) })
		const found = await findResolvingChange(p4, mergeOn(...many), '//Src/Dev/...', logger)
		assert(found === null && calls.integrated.length === 2 && calls.integrated[1].length === 498
			&& calls.fstat.length === 2 && calls.fstat[1].length === 498 && readsNoChange(calls),
			`a miss over many conflicted files is one lookup of them, with no command per file: ${calls.integrated.length} lookups, ${calls.fstat.length} fstats`)
	}

	{
		const { p4 } = fakeP4({ 1002: { user: 'robomerge', description: 'Update\n#ROBOMERGE-SUBMITTED-BY: ART\n' } })
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/b.cpp'), '//Src/Dev/...', logger)
		assert(!!found && found.cl === 1002 && found.author === 'ART' && found.resolvedBy === 'ART', 'the resolver named in its description is credited')
	}

	{
		// no conflicted files: probe the described file, then Track Change's sample of the change
		const tree = [entry('//Src/Main/z.cpp', 3), entry('//Src/Main/Engine/e0.cpp', 1), entry('//Src/Main/Engine/e1.cpp', 3),
			entry('//Src/Main/Game/g0.cpp', 1)]
		const { p4, calls } = fakeP4({ 9000: { user: 'jane.doe', description: 'Hand merge' } }, { files: tree })
		const found = await findResolvingChange(p4, conflict('Exclusive check-out'), '//Src/Dev/...', logger)
		assert(calls.describeOpts.length > 0 && calls.describeOpts[0].maxFiles === 1, 'the blocked change is described one file deep')
		assert(calls.integrated[0].join() === '//Src/Main/z.cpp', 'the probe is the change\'s first file')
		assert(calls.dirs.join() === '//Src/Main/*@=100', `a miss samples the change's directories: ${calls.dirs.join()}`)
		assert(calls.integrated.length === 2 && calls.integrated[1].join() === '//Src/Main/Engine/e0.cpp,//Src/Main/Engine/e1.cpp,//Src/Main/Game/g0.cpp',
			`the sample is looked up in one go, without the probed file: ${JSON.stringify(calls.integrated)}`)
		assert(!!found && found.cl === 9000, `the sample's change is found, not a lower one of older revisions: ${found && found.cl}`)
		assert(calls.fstat.length === 0, `the change's files come with their revisions: no fstat`)
	}

	{
		const { p4, calls } = fakeP4({ 5000: { user: 'jane.doe', description: 'Hand merge' } }, { files: [entry('//Src/Main/c.cpp', 2)], path: '//Src/Main/c.cpp' })
		const found = await findResolvingChange(p4, conflict('Exclusive check-out'), '//Src/Dev/...', logger)
		assert(!!found && found.cl === 5000 && calls.integrated.length === 1 && calls.fstat.length === 0, 'a one-file change is found by its probe')
	}

	{
		// a change not at the root: a miss describes a block of it
		const { p4, calls } = fakeP4({ 9000: { user: 'jane.doe', description: 'Hand merge' } },
			{ files: [entry('//Src/Main/z.cpp', 1), entry('//Src/Main/m.cpp', 2, 'move/delete'), entry('//Src/Main/Engine/e0.cpp', 1)], path: '//Src/Main/z.cpp' })
		const found = await findResolvingChange(p4, conflict('Exclusive check-out'), '//Src/Dev/...', logger)
		assert(calls.describeOpts.map(o => o.maxFiles).join() === '1,100' && calls.integrated.length === 2
			&& calls.integrated[1].join() === '//Src/Main/Engine/e0.cpp', `the block is looked up without the probed file or a move's old name: ${JSON.stringify(calls.integrated)}`)
		assert(!!found && found.cl === 9000, `the block's change is found: ${found && found.cl}`)
	}

	{
		const { p4 } = fakeP4({ 5000: { user: 'jane.doe', description: 'Hand merge' } })
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/c.cpp'), '//src/dev/...', logger)
		assert(!!found && found.cl === 5000, 'the target root is matched without regard to case')
	}

	{
		const { p4, calls } = fakeP4({}, { files: [entry('//Src/Main/m.cpp', 2, 'move/delete'), entry('//Src/Main/Sub/c.cpp', 2)] })
		const found = await findResolvingChange(p4, conflict('Exclusive check-out'), '//Src/Dev/...', logger)
		assert(calls.integrated.length === 1 && calls.integrated[0].join() === '//Src/Main/Sub/c.cpp',
			`a move's old name is neither probed nor sampled: ${JSON.stringify(calls.integrated)}`)
		assert(found === null, 'nothing found among the change\'s files: no change')
	}

	{
		const { p4, calls } = fakeP4({})
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/d.cpp', '//Src/Main/z.cpp'), '//Src/Dev/...', logger)
		assert(found === null && calls.integrated.length === 2 && readsNoChange(calls),
			'conflicted files whose revisions were not taken find nothing, without sampling the change')
	}

	{
		const { p4, calls } = fakeP4({})
		const found = await findResolvingChange(p4, mergeOn('//Src/Main/gone.cpp'), '//Src/Dev/...', logger)
		assert(found === null && calls.fstat.length === 1 && calls.integrated.length === 0 && readsNoChange(calls),
			'a conflicted file not in the change finds nothing')
	}

	{
		const big = [...Array(20000).keys()].map(i => entry(`//Src/Main/Dir${i % 50}/f${i}.cpp`, 1))
		const { p4, calls } = fakeP4({}, { files: big })
		const found = await findResolvingChange(p4, conflict('Exclusive check-out'), '//Src/Dev/...', logger)
		const looked = calls.integrated.reduce((n, paths) => n + paths.length, 0)
		assert(found === null, 'nothing taken from a big change: no change')
		assert(limited(calls), 'a big change is never described in full')
		assert(calls.filesMax.every(max => max !== undefined && max <= 5), `a big change's files are listed a few at a time: ${calls.filesMax.join()}`)
		assert(looked < 100, `a big change's integration records are read for a sample of it: ${looked} files`)
	}

	{
		const { p4 } = fakeP4({})
		assert(await findResolvingChange(p4, merge, '//Src/Elsewhere/...', logger) === null, 'no change into the target: nothing found')
		const found = await findResolvingChange(p4, merge, '//Src/Dev/...', logger)
		assert(!!found && found.cl === 1001 && found.author === '', 'a change that can\'t be described is still named')
	}

	assert(submittedByOf('x\n#ROBOMERGE-SUBMITTED-BY: <@U012345|Robomerge ART>\n') === '<@U012345|Robomerge ART>', 'a Slack mention is taken')
	assert(submittedByOf('x\n#ROBOMERGE-SUBMITTED-BY: *bold* <!here>') === undefined, 'a name RoboMerge would not credit is not')
	assert(submittedByOf('no tag') === undefined, 'no tag, no name')

	logger.info(`ResolvingChange: ${assertions - fails}/${assertions} passed`)
	return fails
}
