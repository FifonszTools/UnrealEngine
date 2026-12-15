// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger } from './logger'
import { chunkByArgLength, cleanWorkspace, clearCleanedWorkspaces, MAX_ARG_CHARS, decodeP4Path, getWorkspaceByName, isPerforceUser } from './p4util'
import { checkTaggedResult, isExecP4Error, P4PathError, parseZTag, PerforceContext, ResolveResult, serverBusyRetryDelayMs } from './perforce'
import { currentCoreOp, p4ProgramArgs, runAsCoreOp, runAsRoboMerge } from './caller'
import { CallerStats } from './caller-stats'
import { RoboArgs } from '../robo/roboargs'

const colors = require('colors')
colors.enable()
colors.setTheme(require('colors/themes/generic-logging.js'))

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('P4Util')

	let fails = 0
	let assertions = 0
	const check = (input: string, expected: string) => {
		const actual = decodeP4Path(input)
		if (actual !== expected) {
			logger.error(`decodeP4Path("${input}") failed: ${colors.error(`expected "${expected}", got "${actual}"`)}`)
			++fails
		}
		++assertions
	}

	check('//Depot/Main/plain/file.txt', '//Depot/Main/plain/file.txt')
	check('//Depot/Main/external/%40vscode/l10n/browser.js', '//Depot/Main/external/@vscode/l10n/browser.js')
	check('//Depot/Main/a%23b%2Ac%25d.txt', '//Depot/Main/a#b*c%d.txt')
	// a literal % followed by 40 is stored as %2540 and must decode to %40, not @
	check('//Depot/Main/%2540.txt', '//Depot/Main/%40.txt')
	check('//Depot/Main/%40%40.txt', '//Depot/Main/@@.txt')

	// -ztag -Mj output of a query over several paths: p4 reports a path with no match as a
	// warning (severity 2) among the other paths' records
	const expect = (name: string, cond: boolean, got: unknown) => {
		if (!cond) {
			logger.error(`checkTaggedResult: ${name} failed: ${colors.error(JSON.stringify(got))}`)
			++fails
		}
		++assertions
	}
	const found = { depotFile: '//Depot/Main/a.txt', headRev: '3' }
	const missing = { data: '//Depot/Main/b.txt - no such file(s).\n', generic: 17, severity: 2 }
	const failure = { data: '//nodepot/x - must refer to client or a depot.\n', generic: 2, severity: 3 }

	let got = checkTaggedResult([found, missing], false)
	expect('a warning fails the command by default', got.error === missing.data && got.records.length === 0, got)
	got = checkTaggedResult([found, missing], true)
	expect('skipWarnings keeps the records of the paths that matched', got.error === null && got.records.length === 1 && got.records[0] === found, got)
	got = checkTaggedResult([found, missing, failure], true)
	expect('an error still fails with skipWarnings', got.error === failure.data, got)
	got = checkTaggedResult([found, { data: "can't add existing file\n", level: 0 }], true)
	expect('an untagged level 0 line fails', got.error !== null, got)
	got = checkTaggedResult([found, { data: '... also opened by someone\n', level: 1 }], false)
	expect('a continuation line neither fails nor is returned', got.error === null && got.records.length === 1, got)

	// p4 exits 1 if any path gets an error, and its output then still holds the other paths'
	// records and warnings. execAndParse runs here with p4 replaced by a canned outcome.
	const realExec = PerforceContext._execP4
	const runWith = async (outcome: Promise<string>, skipWarnings: boolean): Promise<{ records?: any[], err?: any }> => {
		PerforceContext._execP4 = () => outcome
		try {
			return { records: await PerforceContext.execAndParse(logger, null, ['fstat', 'a', 'b', 'c'], {}, {skipWarnings}) }
		}
		catch (err) {
			return { err }
		}
		finally {
			PerforceContext._execP4 = realExec
		}
	}
	const tagged = (records: any[]) => records.map(r => JSON.stringify(r)).join('\n') + '\n'
	let ran = await runWith(Promise.reject([new Error('exit 1'), tagged([found, missing, failure])]), true)
	expect('after exit 1, an error p4 reported for a path is a P4PathError with only the errors',
		isExecP4Error(ran.err) && ran.err[0] instanceof P4PathError && ran.err[1] === failure.data, ran)
	ran = await runWith(Promise.reject([new Error('exit 1'), 'Perforce client error:\n\tConnect to server failed\n']), true)
	expect('a failed connection is not a path error', isExecP4Error(ran.err) && !(ran.err[0] instanceof P4PathError), ran)
	ran = await runWith(Promise.reject([new Error('killed'), '']), true)
	expect('a command that failed without output is not read as no records', isExecP4Error(ran.err) && !(ran.err[0] instanceof P4PathError), ran)
	ran = await runWith(Promise.reject([new Error('killed'), tagged([found])]), true)
	expect('a command that failed with records but no message is not read as complete', isExecP4Error(ran.err) && !(ran.err[0] instanceof P4PathError), ran)
	ran = await runWith(Promise.reject([new Error('exit 1'), tagged([found, missing])]), true)
	expect('after exit 1 with only warnings, skipWarnings keeps the records of the paths that matched', ran.records?.length === 1, ran)
	ran = await runWith(Promise.resolve(tagged([found, missing])), true)
	expect('after exit 0, skipWarnings keeps the records of the paths that matched', ran.records?.length === 1, ran)
	ran = await runWith(Promise.reject([new Error('exit 1'), tagged([found, missing, failure])]), false)
	expect('without skipWarnings a failed command is passed on as before',
		isExecP4Error(ran.err) && !(ran.err[0] instanceof P4PathError) && ran.err[1] === tagged([found, missing, failure]), ran)

	// RoboMerge's own work names what it is doing, so the core row shows which work ran its p4 commands
	const innermost = runAsCoreOp('nodeTick', () => runAsCoreOp('nodePoll', currentCoreOp))
	expect('the innermost core op wins', innermost === 'nodePoll', innermost)
	expect('no core op outside one', currentCoreOp() === undefined, currentCoreOp())
	const afterAwait = await runAsCoreOp('nodePoll', async () => {
		await new Promise(resolve => setTimeout(resolve, 1))
		return currentCoreOp()
	})
	expect('a core op lasts across an await', afterAwait === 'nodePoll', afterAwait)
	const cleared = runAsCoreOp('branchmaps', () => runAsRoboMerge(currentCoreOp))
	expect('runAsRoboMerge clears the core op', cleared === undefined, cleared)
	const programArgs = runAsCoreOp('nodePoll', () => p4ProgramArgs('v1'))
	expect('a core op never reaches p4', programArgs[0] === '-zprog=robomerge' && programArgs[1] === '-zversion=v1', programArgs)
	const stats = new CallerStats(() => 1000)
	stats.recordP4(undefined, 'changes', 10, false, 'nodePoll')
	stats.recordP4(undefined, 'print', 5, false)
	stats.recordP4({channel: 'mcp', user: 'u', op: 'trackChange'}, 'changes', 7, false, 'nodePoll')
	const rows = stats.view(null).rows
	const core = rows.find(r => r.channel === 'core')!
	const mcp = rows.find(r => r.channel === 'mcp')!
	expect('a core command is put down to its core op', core.ops.nodePoll?.p4Commands === 1 && core.ops.nodePoll.p4Ms === 10
		&& Object.keys(core.ops).length === 1 && core.totals.p4Commands === 2, core)
	expect('a caller command is put down to the caller op, not the core op', mcp.ops.trackChange?.p4Commands === 1 && !mcp.ops.nodePoll, mcp)

	// deleteClRevertingIfOpen: one command for an empty changelist, revert and delete only when p4 refuses
	const deleteWith = async (outcomes: (() => Promise<string>)[]) => {
		const commands: string[] = []
		const p4: any = Object.create(PerforceContext.prototype)
		p4._execP4 = (_ws: any, args: string[]) => {
			commands.push(args.slice(0, 2).join(' '))
			return outcomes.shift()!()
		}
		try {
			await p4.deleteClRevertingIfOpen('ws', 5)
			return {commands}
		}
		catch (err) {
			return {commands, err}
		}
	}
	let deleted = await deleteWith([async () => 'Change 5 deleted.\n'])
	expect('an empty changelist is deleted with one command', deleted.commands.join() === 'change -d' && !deleted.err, deleted)
	deleted = await deleteWith([
		async () => "Change 5 has 1 open file(s) associated with it and can't be deleted.\n",
		async () => '//ws/a - was edit, reverted\n',
		async () => 'Change 5 deleted.\n'
	])
	expect('open files are reverted, then the changelist deleted', deleted.commands.join() === 'change -d,revert -c,change -d' && !deleted.err, deleted)
	deleted = await deleteWith([async () => { throw [new Error('P4 Error'), 'Change 5 unknown.\n'] }])
	expect('a changelist already gone is not an error', deleted.commands.length === 1 && !deleted.err, deleted)
	deleted = await deleteWith([async () => { throw [new Error('P4 Error: connect failed'), 'connect failed\n'] }])
	expect('any other failure is passed on', !!deleted.err, deleted)
	const shelvedRefusal = "Change 5 has shelved files associated with it and can't be deleted.\n"
	deleted = await deleteWith([
		async () => "Change 5 has 1 open file(s) associated with it and can't be deleted.\n",
		async () => '//ws/a - was edit, reverted\n',
		async () => shelvedRefusal
	])
	expect('a changelist p4 still refuses to delete after the revert is an error', isExecP4Error(deleted.err) && deleted.err[1] === shelvedRefusal, deleted)

	// p4 change -d exits 0 when it refuses, so deleteCl reads what it said
	const plainDelete = async (outcome: () => Promise<string>, call = 'deleteCl') => {
		const p4: any = Object.create(PerforceContext.prototype)
		p4._execP4 = (_ws: any, args: string[]) => args[0] === 'revert' ? Promise.resolve('') : outcome()
		try {
			await p4[call]('ws', 5)
			return {}
		}
		catch (err) {
			return {err}
		}
	}
	let plain = await plainDelete(async () => 'Change 5 deleted.\n')
	expect('deleteCl succeeds when p4 deletes the changelist', !plain.err, plain)
	plain = await plainDelete(async () => { throw [new Error('P4 Error'), 'Change 5 unknown.\n'] })
	expect('deleteCl treats a changelist already gone as deleted', !plain.err, plain)
	plain = await plainDelete(async () => "Change 5 has 1 open file(s) associated with it and can't be deleted.\n")
	expect('deleteCl fails when p4 refuses because files are open', isExecP4Error(plain.err), plain)
	plain = await plainDelete(async () => shelvedRefusal)
	expect('deleteCl fails when p4 refuses because files are shelved', isExecP4Error(plain.err), plain)
	plain = await plainDelete(async () => shelvedRefusal, 'revertAndDelete')
	expect('revertAndDelete passes on a refused delete', isExecP4Error(plain.err), plain)

	// revertDefault: only the workspace's default changelist, and nothing open there is not an error
	{
		const commands: string[][] = []
		const p4: any = Object.create(PerforceContext.prototype)
		p4._execP4 = async (_ws: any, args: string[]) => {
			commands.push(args)
			throw [new Error('P4 Error'), '//ws/... - file(s) not opened on this client.\n']
		}
		let threw = false
		await p4.revertDefault({name: 'ws', directory: '.'}).catch(() => { threw = true })
		expect('revertDefault reverts the default changelist of the workspace, and nothing open is fine',
			!threw && commands.length === 1 && commands[0].join(' ') === 'revert -c default //ws/...', commands)
	}

	// cleaning an edge workspace: its pending changelists and shelves live on the edge server
	{
		const addresses: {[command: string]: unknown} = {}
		const record = (command: string, address: unknown) => { addresses[command] = address }
		const p4: any = {
			serverAddress: 'commit:1666',
			get_pending_changes: async (_ws: string, address?: string) => { record('changes', address); return [{change: 7, shelved: ''}] },
			delete_shelved: async (_ws: any, _cl: number, address?: string) => record('shelve -d', address),
			revert: async (_ws: any, _cl: number, _opts: string[], address?: string) => record('revert', address),
			deleteCl: async (_ws: any, _cl: number, address?: string) => record('change -d', address),
			revertDefault: async (_ws: any, address?: string) => record('revert default', address),
			sync: async (_ws: any, _path: string, opts?: {edgeServerAddress?: string}) => record('sync', opts?.edgeServerAddress)
		}
		await cleanWorkspace(logger, p4, 'P4UTILTESTBOT', {name: 'ws', directory: '.'}, '//ws/...', 'edge:1666')
		await clearCleanedWorkspaces('P4UTILTESTBOT')
		const commands = ['changes', 'shelve -d', 'revert', 'change -d', 'revert default', 'sync']
		expect('cleaning an edge workspace runs every command on the edge server',
			commands.every(c => addresses[c] === 'edge:1666'), addresses)
	}

	// about three chunks of these ~105-character paths at this platform's limit
	const pathCount = Math.ceil(2.5 * MAX_ARG_CHARS / 100)
	const chunks = chunkByArgLength(Array.from({length: pathCount}, (_, i) => `//Depot/Main/${'x'.repeat(90)}/${i}`))
	expect('chunkByArgLength keeps every path, in order, under the limit',
		chunks.flat().every((p, i) => p.endsWith(`/${i}`)) && chunks.flat().length === pathCount && chunks.length > 1
			&& chunks.every(c => c.join(' ').length < MAX_ARG_CHARS), chunks.map(c => c.length))
	expect('Windows keeps the 16000-character limit', process.platform !== 'win32' || MAX_ARG_CHARS === 16000, MAX_ARG_CHARS)
	{
		// one path more than fills a chunk: two even chunks, not a full one and a one-path one
		const path = (i: number) => `//Depot/Main/${'x'.repeat(90)}/${String(i).padStart(6, '0')}`
		const perChunk = Math.floor(MAX_ARG_CHARS / (path(0).length + 1))
		const evenSplit = chunkByArgLength(Array.from({length: perChunk + 1}, (_, i) => path(i)))
		expect('chunkByArgLength spreads a list over its chunks evenly',
			evenSplit.length === 2 && Math.abs(evenSplit[0].length - evenSplit[1].length) <= 1, evenSplit.map(c => c.length))
		const longOne = [`//Depot/${'y'.repeat(MAX_ARG_CHARS - 20)}`, ...Array.from({length: 10}, (_, i) => path(i))]
		const uneven = chunkByArgLength(longOne)
		expect('a path too long to spread evenly keeps the filled chunks', uneven.length === 2 && uneven.flat().length === 11
			&& uneven.every(c => c.join(' ').length < MAX_ARG_CHARS), uneven.map(c => c.length))
	}

	// changes and integrated split a long list of paths across commands and return every record in path order
	{
		const commands: string[][] = []
		const p4: any = Object.create(PerforceContext.prototype)
		p4.execAndParse = async (_ws: any, args: string[]) => {
			commands.push(args)
			return args.filter(a => a.startsWith('//')).map(a => ({change: 1, toFile: a.split('@')[0]}))
		}
		const paths = Array.from({length: pathCount}, (_, i) => `//Depot/Main/${'x'.repeat(90)}/${i}`)
		const inOrder = (records: any[]) => records.length === paths.length && records.every((r, i) => r.toFile === paths[i])
		const pathsUnderLimit = () => commands.length > 1 && commands.every(c => c.filter(a => a.startsWith('//')).join(' ').length < MAX_ARG_CHARS)
		const changes = await p4.changes(paths, {since: 5, limit: 2})
		expect('changes splits the paths, keeps its flags on every command and returns all records in order',
			inOrder(changes) && pathsUnderLimit() && commands.every(c => c[0] === 'changes' && c.includes('-m2') && c.filter(a => a.startsWith('//')).every(a => a.endsWith('@5,now'))), commands.map(c => c.length))
		commands.length = 0
		const integrated = await p4.integrated(null, paths, {intoOnly: true, skipMissing: true})
		expect('integrated splits the paths, keeps its flags on every command and returns all records in order',
			inOrder(integrated) && pathsUnderLimit() && commands.every(c => c[0] === 'integrated' && c[1] === '--into-only'), commands.map(c => c.length))
		commands.length = 0
		const whereRecords = await p4.where('ws', paths)
		expect('where splits the paths and returns all records in order',
			inOrder(whereRecords) && pathsUnderLimit() && commands.every(c => c[0] === 'where'), commands.map(c => c.length))
		commands.length = 0
		const fstatRecords = await p4.fstat('ws', paths, {includeDigest: true, skipMissing: true})
		expect('fstat splits the paths, keeps its flags on every command and returns all records in order',
			inOrder(fstatRecords) && pathsUnderLimit() && commands.every(c => c[0] === 'fstat' && c[1] === '-Ol'), commands.map(c => c.length))
		commands.length = 0
		const filelogRecords = await p4.filelogMany(null, paths, true, false)
		expect('filelogMany splits the paths, keeps its flags on every command and returns all records in order',
			inOrder(filelogRecords) && pathsUnderLimit() && commands.every(c => c[0] === 'filelog' && c[1] === '-l'), commands.map(c => c.length))

		// a failed command waits for the others: callers may hold the client lock until the last one stops
		let running = 0
		let runningWhenRejected = -1
		p4.execAndParse = async (_ws: any, args: string[]) => {
			const first = args.includes(paths[0])
			++running
			await new Promise(resolve => setTimeout(resolve, first ? 0 : 20))
			--running
			if (first) {
				throw [new Error('P4 Error'), 'connect failed\n']
			}
			return []
		}
		await p4.fstat('ws', paths).catch(() => { runningWhenRejected = running })
		expect('a failed command is passed on only once the others have stopped', runningWhenRejected === 0, runningWhenRejected)

		// a list long enough for many chunks runs only so many at once, and still returns every record in order
		const parallel = 4
		RoboArgs.setOverride('p4ParallelCommands', parallel)
		const manyPaths = Array.from({length: Math.ceil((parallel * 3) * MAX_ARG_CHARS / 100)}, (_, i) => `//Depot/Main/${'x'.repeat(90)}/${i}`)
		let mostRunning = 0
		running = 0
		commands.length = 0
		p4.execAndParse = async (_ws: any, args: string[]) => {
			commands.push(args)
			mostRunning = Math.max(mostRunning, ++running)
			await new Promise(resolve => setTimeout(resolve, 5))
			--running
			return args.filter(a => a.startsWith('//')).map(a => ({toFile: a}))
		}
		const many = await p4.fstat('ws', manyPaths).finally(() => RoboArgs.clearOverride('p4ParallelCommands'))
		expect('fstat runs at most p4ParallelCommands chunks at once',
			commands.length > parallel && mostRunning === parallel && many.length === manyPaths.length
				&& many.every((r: any, i: number) => r.toFile === manyPaths[i]), [commands.length, mostRunning, many.length])
	}

	// describe always asks without diffs
	{
		const asked: string[][] = []
		const p4: any = Object.create(PerforceContext.prototype)
		p4.execAndParseArray = async (_ws: any, args: string[]) => {
			asked.push(args)
			return [{change: 7, user: 'u', status: 'submitted', desc: 'd', entries: []}]
		}
		await p4.describe(7)
		await p4.describe(7, {maxFiles: 5, includeShelved: true})
		await p4.describe(7, {originalNumber: true})
		expect('describe always passes -s, beside its other flags',
			asked.map(a => a.join(' ')).join(';') === 'describe -s 7;describe -s -m 5 -S 7;describe -s -O 7', asked)
	}

	// isPerforceUser: Slack names never ask p4; only an exact user record is a yes; p4 not answering is a yes
	{
		const asked: string[] = []
		let reply: () => Promise<any[]> = async () => []
		const p4: any = Object.create(PerforceContext.prototype)
		p4.execAndParse = async (_ws: any, args: string[]) => {
			asked.push(args[args.length - 1])
			return reply()
		}
		for (const name of ['', '<@U1|someone>', '@some-group', 'a...b']) {
			expect(`isPerforceUser('${name}') is no without asking p4`, !await isPerforceUser(p4, name) && asked.length === 0, asked)
		}
		reply = async () => [{User: 'some.user'}]
		expect('a user record with the same name is a yes', await isPerforceUser(p4, 'Some.User'), asked)
		reply = async () => [{User: 'other.user'}]
		expect('a user record with another name is a no', !await isPerforceUser(p4, 'some.user'), asked)
		reply = async () => { throw [new Error('P4 Error'), 'agent-id - no such user(s).\n'] }
		expect('no such user is a no', !await isPerforceUser(p4, 'agent-id'), asked)
		reply = async () => { throw [new Error('P4 Error'), 'Connect to server failed\n'] }
		expect('p4 failing to answer is a yes', await isPerforceUser(p4, 'some.user'), asked)
	}

	// getWorkspaceByName: wildcards never reach p4; the match is exact, whatever the case
	{
		const asked: string[][] = []
		const p4: any = Object.create(PerforceContext.prototype)
		p4.execAndParse = async (_ws: any, args: string[]) => {
			asked.push(args)
			return [{client: 'Some_WS_Longer', Owner: 'x'}, {client: 'Some_WS', Owner: 'some.user', Stream: '//S/Main'}]
		}
		for (const name of ['', 'ws*', 'ws...', 'ws@1', 'ws#1', 'ws%%1']) {
			expect(`getWorkspaceByName('${name}') is null without asking p4`, await getWorkspaceByName(p4, name) === null && asked.length === 0, asked)
		}
		const found = await getWorkspaceByName(p4, 'some_ws')
		expect('getWorkspaceByName finds the exact name whatever its case, with its owner',
			found !== null && found.client === 'Some_WS' && found.Owner === 'some.user' && asked[0].includes('-a'), found)
		expect('getWorkspaceByName is null when only longer names match', await getWorkspaceByName(p4, 'some') === null, null)
	}

	// resolve -N output for a move into a file the target deleted, then a content conflict. The
	// 'Filename resolve:' lines run straight into the next file's fields
	{
		const dashN = [
			'... clientFile /ws/Rel/a.txt', '... fromFile //D/Main/a2.txt', '... startFromRev none', '... endFromRev 1',
			'... resolveType branch', '... resolveFlag b', '', 'Branch resolve:', 'at: branch', 'ay: ignore',
			'... clientFile /ws/Rel/a.txt', '... fromFile //D/Rel/a2.txt', '... startFromRev none', '... endFromRev 1',
			'... contentTheirs //D/Main/a2.txt', '... resolveType move', '... resolveFlag m', '', 'Filename resolve:',
			'at: //D/Rel/a2.txt', 'ay: //D/Rel/a.txt',
			'... clientFile /ws/Rel/d.txt', '... fromFile //D/Main/d.txt', '... startFromRev 1', '... endFromRev 2',
			'... resolveType delete', '... resolveFlag d', '', 'Delete resolve:', 'at: delete', 'ay: ignore',
			'... clientFile /ws/Rel/c.txt', '... fromFile //D/Main/c.txt', '... startFromRev 1', '... endFromRev 2',
			'... resolveType content', '... resolveFlag c', '... contentResolveType 3waytext', '', ''
		].join('\n')
		const refusal = "//ws/Rel/a.txt - can't move (open for delete); must accept other resolve(s) or ignore"
		const result = new ResolveResult(null, parseZTag(dashN, {resolve: true}), logger, refusal)
		const conflicts = result.getConflicts()
		expect('resolve -N lists each file, whatever resolve block follows it',
			result.successfullyParsedConflicts() && conflicts.map(c => `${c.resolveType}:${c.fromFile}`).join(' ')
				=== 'branch://D/Main/a2.txt move://D/Rel/a2.txt delete://D/Main/d.txt content://D/Main/c.txt', conflicts)
		expect('the refusal leads the conflicts text', result.hasConflict() && !result.getHasUnknownConflicts()
			&& result.getConflictsText().startsWith(refusal + '\n') && result.getRefusals() === refusal, result.getConflictsText())

		const nothingLeft = new ResolveResult(null, ['success'], logger, refusal)
		expect('a refused resolve with nothing left to list is still a conflict, with p4\'s reason',
			nothingLeft.hasConflict() && nothingLeft.getConflictsText() === refusal && nothingLeft.getParsingError() === refusal, nothingLeft.getConflictsText())

		// options of any kind of resolve between files
		const otherOptions = dashN.replace('Filename resolve:\nat: //D/Rel/a2.txt', 'Filetype resolve:\nam: merge\nat: //D/Rel/a2.txt')
		expect('resolve -N options of any kind are left out', new ResolveResult(null, parseZTag(otherOptions, {resolve: true}), logger)
			.getConflicts().map(c => c.resolveType).join(' ') === 'branch move delete content', otherOptions)

		// resolve(): a refused merge still lists what is left; a clobber goes on to accept theirs
		const p4: any = Object.create(PerforceContext.prototype)
		p4.logger = logger
		let asked: string[] = []
		let helperReplies: any[] = []
		p4.resolveHelper = async (_ws: any, flag: string) => { asked.push(flag); return helperReplies.shift() }
		p4._execP4Ztag = async (_ws: any, args: string[]) => { asked.push(args.join(' ')); return parseZTag(dashN, {resolve: true}) }
		const ws = {name: 'ws', directory: '/ws'}

		// as p4 prints it: one line per file, ending in a newline
		helperReplies = [`${refusal}\n${refusal}\n`]
		const normal: ResolveResult = await p4.resolve(ws, 5, 'normal')
		expect('a refused merge runs resolve -N and keeps the refusal', asked.join(',') === '-am,resolve -N -c5'
			&& normal.getConflicts().length === 4 && normal.getRefusals() === `${refusal}\n${refusal}`, asked)
		expect('the conflicts text is one paragraph', !normal.getConflictsText().includes('\n\n'), normal.getConflictsText())

		asked = []
		helperReplies = [refusal, 'No file(s) to resolve.']
		const clobber: ResolveResult = await p4.resolve(ws, 5, 'clobber')
		expect('a clobber accepts theirs after a refused merge', asked.join(',') === '-am,-at' && !clobber.hasConflict(), asked)

		asked = []
		helperReplies = [refusal, refusal]
		const refusedClobber: ResolveResult = await p4.resolve(ws, 5, 'clobber')
		expect('a clobber p4 refused lists what is left', asked.join(',') === '-am,-at,resolve -N -c5'
			&& refusedClobber.hasConflict() && refusedClobber.getRefusals() === refusal, asked)
	}

	// transfer(): print failures in flight together can pass the cap; the transfer must still fail
	{
		const p4: any = Object.create(PerforceContext.prototype)
		p4.logger = {warn: () => {}, info: () => {}}
		const names = ['a1', 'a2', 'a3', 'a4']
		p4.files = async () => names.map(n => ({depotFile: `//S/Main/${n}.txt`, action: 'add', type: 'text'}))
		const printed: string[] = []
		p4.print = async (depotPath: string) => {
			await new Promise(resolve => setTimeout(resolve, 0))
			if (!depotPath.includes('a1')) {
				throw [new Error('P4 Error: print refused'), 'Request refused\n']
			}
			printed.push(depotPath)
		}
		const targetP4: any = {
			streamView: async () => [],
			add: async (_ws: any, _cl: number, paths: string[]) =>
				paths.map(p => ({depotFile: p, clientFile: p.replace('//T/Main', '/ws')}))
		}
		const failures: string[] = await p4.transfer(targetP4, {name: 'ws', directory: '/ws'},
			{path_from: '//S/Main/...', changelist: 10, stream: '//S/Main'}, 20,
			{stream: '//T/Main', path_to: '//T/Main/...'}, false)
		expect('a transfer with files left unprinted reports the print failure',
			failures.some(f => f.startsWith('p4 print failed')) && printed.length === 1, {failures, printed})
	}

	// submit(): a refusal it doesn't recognise is thrown as the Error; anything not a p4 error is rethrown unchanged
	{
		const submitWith = async (reject: () => Promise<string>) => {
			const p4: any = Object.create(PerforceContext.prototype)
			p4.logger = {info: () => {}, warn: () => {}}
			p4._execP4 = reject
			try {
				await p4.submit({name: 'ws', directory: '/ws'}, 5)
				return undefined
			}
			catch (err) {
				return err
			}
		}
		const refused = await submitWith(async () => { throw [new Error('P4 Error: submit'), 'open for read: /ws/a: No such file or directory\n'] })
		expect('an unrecognised submit refusal is thrown as the Error', refused instanceof Error && refused.message === 'P4 Error: submit', refused)
		const plainError = new Error('mkdir failed')
		const other = await submitWith(async () => { throw plainError })
		expect('a non-p4 failure in submit is passed on unchanged', other === plainError, other)
	}

	{
		const busy = 'Request refused: this server is configured to run a maximum of 3500 simultaneous commands. Please try again later when the load is lower.\n'
		const middle = () => 0.5
		const doubling = [0, 1, 2, 3, 4, 5].map(attempt => serverBusyRetryDelayMs(busy, attempt, 0, undefined, middle))
		expect('a command refused at the server\'s command limit runs again after 5s, doubling to a minute',
			doubling.join() === '5000,10000,20000,40000,60000,60000', doubling)
		const spread = [serverBusyRetryDelayMs(busy, 0, 0, undefined, () => 0), serverBusyRetryDelayMs(busy, 0, 0, undefined, () => 0.999)]
		expect('the wait is spread by up to half either way', spread[0] === 2500 && spread[1]! > 7490 && spread[1]! < 7500, spread)
		const lastWait = serverBusyRetryDelayMs(busy, 5, 10 * 60 * 1000 - 1000, undefined, middle)
		expect('the wait stops at the end of the hold', lastWait === 1000, lastWait)
		expect('a command held for 10 minutes fails', serverBusyRetryDelayMs(busy, 5, 10 * 60 * 1000, undefined, middle) === null, null)
		const shortLimit = [serverBusyRetryDelayMs(busy, 1, 8000, 10000, middle), serverBusyRetryDelayMs(busy, 2, 10000, 10000, middle)]
		expect('a command\'s shorter time limit ends the hold', shortLimit[0] === 2000 && shortLimit[1] === null, shortLimit)
		expect('other errors don\'t wait', serverBusyRetryDelayMs('socket: Connection reset by peer\n', 0, 0, undefined, middle) === null, null)
	}

	// getOpenedDetails asks in batches: exclusive check-outs, then any open for the rest; a refused batch goes one path at a time
	{
		const p4: any = Object.create(PerforceContext.prototype)
		p4.logger = logger
		const calls: [string[], boolean][] = []
		const exclusiveHolders: Record<string, string> = {'//D/a': 'wsA'}
		const anyHolders: Record<string, string> = {'//D/b': 'wsB', '//D/bad': 'wsBad'}
		p4.opened = async (_ws: any, arg: string | string[], exclusive?: boolean) => {
			const paths = typeof arg === 'string' ? [arg] : arg
			calls.push([paths, !!exclusive])
			if (!exclusive && paths.length > 1 && paths.includes('//D/bad')) {
				throw [new Error('P4 Error: opened'), 'bad path']
			}
			const holders = exclusive ? exclusiveHolders : anyHolders
			// as a case-insensitive server, which answers in its own case
			const onServer = (p: string) => Object.keys(holders).find(k => k.toLowerCase() === p.toLowerCase())
			return paths.map(onServer).filter(p => p).map(p => ({depotFile: p, user: 'u', client: holders[p!]}))
		}
		const details = await p4.getOpenedDetails(['//D/A', '//D/b', '//D/bad', '//D/none'].map(depotPath => ({depotPath, name: depotPath})))
		const clients = Object.fromEntries(details.map((d: any) => [d.depotPath, d.client]))
		expect('getOpenedDetails finds exclusive and other check-outs in batches whatever the case, one at a time only after a refused batch',
			clients['//D/A'] === 'wsA' && clients['//D/b'] === 'wsB' && clients['//D/bad'] === 'wsBad' && clients['//D/none'] === ''
				&& calls[0][0].length === 4 && calls[0][1] && calls[1][0].length === 3 && !calls[1][1] && calls.length === 2 + 3, calls)
	}

	// run puts many files in each command, at most p4ParallelCommands at once
	{
		const p4: any = Object.create(PerforceContext.prototype)
		const commands: string[][] = []
		let running = 0, mostRunning = 0
		p4._execP4 = async (_ws: any, args: string[]) => {
			commands.push(args)
			mostRunning = Math.max(mostRunning, ++running)
			await new Promise(resolve => setTimeout(resolve, 5))
			--running
			return ''
		}
		RoboArgs.setOverride('p4ParallelCommands', 2)
		const files = Array.from({length: Math.ceil(6 * MAX_ARG_CHARS / 100)}, (_, i) => `//Depot/Main/${'x'.repeat(90)}/${i}`)
		await p4.run('ws', 'reopen', 5, files, ['-t', 'binary+l']).finally(() => RoboArgs.clearOverride('p4ParallelCommands'))
		const sent = commands.flatMap(c => c.filter(a => a.startsWith('//')))
		expect('run puts many files in each command, at most p4ParallelCommands at once',
			commands.length > 2 && commands.length < files.length && mostRunning === 2 && sent.length === files.length
				&& commands.every(c => c.slice(0, 5).join(' ') === 'reopen -t binary+l -c 5'), [commands.length, mostRunning])
	}

	// edit and revert split a long list into chunks, one after another in the one workspace
	{
		const p4: any = Object.create(PerforceContext.prototype)
		const commands: string[][] = []
		let running = 0, mostRunning = 0
		p4._execP4 = async (_ws: any, args: string[]) => {
			commands.push(args)
			mostRunning = Math.max(mostRunning, ++running)
			await new Promise(resolve => setTimeout(resolve, 5))
			--running
			return ''
		}
		p4.execAndParse = async (ws: any, args: string[]) => { await p4._execP4(ws, args); return [] }
		const files = Array.from({length: Math.ceil(3 * MAX_ARG_CHARS / 100)}, (_, i) => `//Depot/Main/${'x'.repeat(90)}/${i}`)
		await p4.edit('ws', 5, files, [], true)
		const edits = commands.splice(0)
		await p4.revertFile('ws', files, ['-k'])
		const reverts = commands.splice(0)
		await p4.edit('ws', 5, [], [], true)
		const sent = (cs: string[][]) => cs.flatMap(c => c.filter(a => a.startsWith('//'))).length
		expect('edit and revert split a long list into chunks run one after another, and an empty list runs nothing',
			edits.length > 1 && reverts.length > 1 && mostRunning === 1 && sent(edits) === files.length && sent(reverts) === files.length
				&& edits.every(c => c.slice(0, 3).join(' ') === 'edit -c 5') && reverts.every(c => c.slice(0, 2).join(' ') === 'revert -k')
				&& commands.length === 0, [edits.length, reverts.length, mostRunning])
	}

	if (fails === 0) {
		logger.info(`P4Util tests passed (${assertions} assertions)`)
	}
	else {
		logger.error(`P4Util tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
