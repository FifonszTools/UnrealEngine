// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as fs from 'fs'
import * as os from 'os'
import * as path from 'path'
import { ContextualLogger } from './logger'
import { callerStats } from './caller-stats'
import { isReadOnly, P4ConnectionPool, PooledResult, PoolRequest, PoolServer } from './p4-connection-pool'
import { isExecP4Error, p4ConnectionPool, P4PathError, PerforceContext } from './perforce'

// Stands in for p4-connection-helper: answers by command name, echoing the request it was sent. --slow-start: says
// it's ready after 3 seconds.
const FAKE_HELPER = `
const readline = require('readline')
const ready = () => process.stdout.write(JSON.stringify({ready: true}) + '\\n')
if (process.argv.includes('--slow-start')) setTimeout(ready, 3000)
else ready()
readline.createInterface({input: process.stdin}).on('line', line => {
	const [id, mode, prog, version, client, cwd, command, ...args] = line.split('\\x1f')
	const reply = message => process.stdout.write(JSON.stringify({id: Number(id), ...message}) + '\\n')
	if (command === 'garbage') process.stdout.write('not a reply\\n')
	else if (command === 'die') process.exit(3)
	else if (command === 'hang') {}
	else if (command === 'unmappable') reply({fallback: 'binary output'})
	else {
		const answer = () => reply({exit: command === 'fail' ? 1 : 0, stderr: command === 'warn' ? 'a warning\\n' : '',
			stdout: JSON.stringify({pid: process.pid, prog, mode, version, client, cwd, command, args}) + '\\n'})
		if (command === 'slow') setTimeout(answer, 2000)
		else answer()
	}
})
`

export async function runTests(parentLogger: ContextualLogger) {
	const logger = parentLogger.createChild('P4ConnectionPool')

	let fails = 0
	let assertions = 0
	const expect = (name: string, cond: boolean, got: unknown) => {
		if (!cond) {
			logger.error(`${name} failed: ${JSON.stringify(got)}`)
			++fails
		}
		++assertions
	}

	// isReadOnly: what the pool may run
	const reads: string[][] = [
		['changes', '-m1', '//Depot/...'], ['fstat', '-Ol', 'a'], ['print', '-q', '-o', '/tmp/x', '//Depot/a'], ['change', '-o', '5'],
		['stream', '-ov', '//Depot/Main'], ['client', '-o', 'ws'], ['resolve', '-N', '-c5'], ['resolve', '-n'], ['resolve', '-N', '-c', '5'],
		['integrate', '-n', '-S', '//Depot/Dev', '//Depot/Dev/a'], ['diff', '-sr', '//Depot/...'], ['users', '-a', 'u'], ['groups', '-v', 'g'],
	]
	const writes: string[][] = [
		['edit', '-c', '5', 'a'], ['change', '-i'], ['change', '-d', '5'], ['change', '-o', '-d', '5'], ['client', '-d', 'ws'], ['submit', '-c', '5'],
		['resolve', '-am', '-c5'], ['resolve', '-N', '-am'], ['resolve'], ['integrate', '-S', '//Depot/Dev'], ['diff', 'a'], ['diff', '-sr', '-f', 'a'],
		['revert', 'a'], ['sync', 'a'], ['shelve', '-c', '5'], ['stream', '-i'],
	]
	for (const args of reads) {
		expect(`${args.join(' ')} only reads`, isReadOnly(args), args)
	}
	for (const args of writes) {
		expect(`${args.join(' ')} is not taken as a read`, !isReadOnly(args), args)
	}

	// pooledCommand: which commands may use a pooled connection, and with what
	const core = ['-zprog=robomerge', '-zversion=v1']
	let pooled = PerforceContext.pooledCommand(null, [...core, '-u', 'robomerge', '-ztag', '-Mj', 'changes', '-m1', '//Depot/Main/...'], {})
	expect('a -ztag -Mj read is pooled in JSON mode, under its program and user', pooled?.request.mode === 'j' && pooled.request.prog === 'robomerge'
		&& pooled.server.user === 'robomerge' && pooled.request.version === 'v1' && pooled.request.args.join(' ') === 'changes -m1 //Depot/Main/...', pooled)

	const ws = {name: 'ws', directory: '/src/ws'}
	pooled = PerforceContext.pooledCommand(ws, ['-p', 'edge:1666', '-c', 'ws', ...core, '-u', 'robomerge', '-ztag', 'resolve', '-N', '-c5'], {serverAddress: 'edge:1666'})
	expect('a -ztag read is pooled in -ztag mode with its server, client and directory', pooled?.request.mode === 'z' && pooled.server.address === 'edge:1666'
		&& pooled.request.client === 'ws' && pooled.request.cwd === path.resolve('/src/ws'), pooled)
	pooled = PerforceContext.pooledCommand(ws, ['-c', 'ws', ...core, 'change', '-o', '5'], {noCwd: true})
	expect('a plain read is pooled in text mode; noCwd leaves the directory out', pooled?.request.mode === 't' && pooled.request.cwd === undefined, pooled)

	pooled = PerforceContext.pooledCommand(null, ['-zprog=robomerge-mcp', '-zversion=v1;op=track_change;user=someone', '-ztag', '-Mj', 'describe', '-s', '5'], {})
	expect('a caller\'s command is pooled under the caller\'s program and version', pooled?.request.prog === 'robomerge-mcp'
		&& pooled.request.version === 'v1;op=track_change;user=someone', pooled)

	pooled = PerforceContext.pooledCommand(null, [...core, '-ztag', '-Mj', '-vnet.maxwait=30', '-r3', 'changes', '-m1', '//Depot/Main/...'], {})
	expect('net.maxwait becomes the time limit and -r is allowed', pooled?.timeoutMs === 30000, pooled)
	pooled = PerforceContext.pooledCommand(null, [...core, '-ztag', '-Mj', 'users', 'u'], {timeoutMs: 10000})
	expect('timeoutMs becomes the time limit', pooled?.timeoutMs === 10000, pooled)
	pooled = PerforceContext.pooledCommand(null, [...core, '-ztag', '-Mj', '-vnet.maxwait=30', 'users', 'u'], {timeoutMs: 10000})
	expect('the shorter of the two limits wins', pooled?.timeoutMs === 10000, pooled)

	const notPooled: [string, string[], object, (typeof ws | null)?][] = [
		['a command with no -zprog', ['-ztag', '-Mj', 'changes'], {}],
		['a command with stdin', [...core, '-ztag', '-Mj', 'changes'], {stdin: 'x'}],
		['a write', [...core, '-ztag', '-Mj', 'edit', '-c', '5', 'a'], {}],
		['-Mj without -ztag', [...core, '-Mj', 'changes'], {}],
		['another global option', [...core, '-x', 'args.txt', '-ztag', '-Mj', 'changes'], {}],
		['a net.maxwait that is not a number of seconds', [...core, '-ztag', '-Mj', '-vnet.maxwait=x', 'changes'], {}],
		['an argument the request line can\'t carry', [...core, '-ztag', '-Mj', 'files', '//Depot/a\nb'], {}],
		['an argument with a NUL', [...core, '-ztag', '-Mj', 'files', '//Depot/a\0b'], {}],
		['a client other than the workspace', ['-p', 'edge:1666', '-c', 'other', ...core, '-ztag', '-Mj', 'changes'], {serverAddress: 'edge:1666'}, ws],
		['a server other than serverAddress', ['-p', 'other:1666', '-c', 'ws', ...core, '-ztag', '-Mj', 'changes'], {serverAddress: 'edge:1666'}, ws],
	]
	for (const [name, args, opts, workspace] of notPooled) {
		pooled = PerforceContext.pooledCommand(workspace || null, args, opts)
		expect(`${name} is not pooled`, pooled === null, pooled)
	}

	// _execP4 with the pool replaced by canned results, which go through the same handling as execFile's
	let asked: {server: PoolServer, request: PoolRequest, timeoutMs?: number} | null = null
	const withPool = async <T>(result: PooledResult, run: () => Promise<T>): Promise<{value?: T, err?: any}> => {
		p4ConnectionPool.run = async (_logger, server, request, timeoutMs) => {
			asked = {server, request, timeoutMs}
			return result
		}
		try {
			return {value: await run()}
		}
		catch (err) {
			return {err}
		}
		finally {
			delete (p4ConnectionPool as any).run
		}
	}
	const found = '{"depotFile":"//Depot/Main/a.txt"}\n'
	const warning = '{"data":"//Depot/Main/b.txt - no such file(s).\\n","generic":17,"severity":2}\n'
	const error = '{"data":"//nodepot/x - must refer to client \'ws\' or a depot.\\n","generic":2,"severity":3}\n'
	const parseWith = (result: PooledResult, skipWarnings: boolean) => withPool(result, () =>
		PerforceContext.execAndParse(logger, null, ['-u', 'robomerge', 'fstat', 'a', 'b'], {quiet: true, serverAddress: 'commit:1666'}, {skipWarnings}))

	const pooledCount = () => callerStats.view(null).rows.find(r => r.channel === 'core')?.commands['fstat (pooled)']?.p4Commands || 0
	const pooledBefore = pooledCount()
	let parsed = await parseWith({stdout: found + warning, stderr: '', exitCode: 0}, true)
	expect('a pooled query keeps the records of the paths that matched', parsed.value?.length === 1 && parsed.value[0].depotFile === '//Depot/Main/a.txt', parsed)
	expect('the pool is asked in JSON mode, on its server, as robomerge', (asked as any)?.request.mode === 'j' && (asked as any).request.args.join(' ') === 'fstat a b'
		&& (asked as any).server.address === 'commit:1666' && (asked as any).request.prog === 'robomerge' && (asked as any).server.user === 'robomerge', asked)
	expect('a pooled command is counted as pooled', pooledCount() === pooledBefore + 1, pooledCount())
	parsed = await parseWith({stdout: found + warning + error, stderr: '', exitCode: 1}, true)
	expect('a pooled error with skipWarnings is a path error', parsed.err?.[0] instanceof P4PathError
		&& parsed.err[1] === "//nodepot/x - must refer to client 'ws' or a depot.\n", parsed.err)
	parsed = await parseWith({stdout: found + error, stderr: '', exitCode: 1}, false)
	expect('a pooled failure is thrown as p4 exiting 1 would be', isExecP4Error(parsed.err) && parsed.err[1] === found + error
		&& parsed.err[0].message.includes('Command failed:') && !parsed.err[0].message.includes('-zprog'), parsed.err)

	const warned = await withPool({stdout: '', stderr: 'No file(s) to resolve.\n', exitCode: 0}, () =>
		PerforceContext._execP4(logger, 'ws', ['-u', 'robomerge', '-ztag', 'resolve', '-N'], {quiet: true}))
	expect('stderr from a pooled -ztag command rejects as the CLI\'s does', (asked as any)?.request.mode === 'z' && isExecP4Error(warned.err)
		&& warned.err[1] === 'No file(s) to resolve.\n' && warned.err[0].message.includes('STDERR:'), warned)
	const form = '# A Perforce Change Specification.\n\nChange:\t5\n'
	const text = await withPool({stdout: form, stderr: '', exitCode: 0}, () => PerforceContext._execP4(logger, null, ['-u', 'robomerge', 'change', '-o', '5'], {quiet: true}))
	expect('a pooled text command returns the text', (asked as any)?.request.mode === 't' && text.value === form, text)
	expect('the pool is left as it was', p4ConnectionPool.run === P4ConnectionPool.prototype.run, null)

	// the pool against a stand-in helper process
	// .cjs: a package.json above the temp directory may make .js an ES module
	const fakePath = path.join(os.tmpdir(), `p4-connection-helper-fake-${process.pid}.cjs`)
	fs.writeFileSync(fakePath, FAKE_HELPER)
	// starts but never says it's ready; exits when its input closes, as the helper does
	const silentPath = path.join(os.tmpdir(), `p4-connection-helper-silent-${process.pid}.cjs`)
	fs.writeFileSync(silentPath, 'process.stdin.resume()\nprocess.stdin.on(\'end\', () => process.exit(0))\n')
	try {
		let size = 1
		const pool = new P4ConnectionPool(() => size, [process.execPath, fakePath], 3)
		const helpers = () => [...(pool as any).sets.values()].flatMap((set: any) => set.helpers)
		const untilReady = async (count = 1) => {
			for (let tries = 0; tries < 300 && helpers().filter((h: any) => h.ready).length < count; ++tries) {
				await new Promise(resolve => setTimeout(resolve, 10))
			}
		}
		const server = {address: 'commit:1666', user: 'robomerge'}
		const request = (args: string[], prog = 'robomerge') => pool.run(logger, server, {mode: 'z', prog, version: 'v1;op=x', args, client: 'ws', cwd: '/src/ws'})
		const timed = (args: string[], timeoutMs: number) => pool.run(logger, server, {mode: 'j', prog: 'robomerge', version: 'v1', args}, timeoutMs)
		const sent = (result: PooledResult | null) => result && JSON.parse(result.stdout)

		let result = await request(['changes', '-m1', '//Depot/Main/...'])
		expect('the first command waits for the helper it starts', result !== null && helpers().length === 1, [result, helpers().length])
		expect('a helper is sent the mode, version, client, directory and command, under its program',
			sent(result)?.prog === 'robomerge' && sent(result).mode === 'z' && sent(result).version === 'v1;op=x' && sent(result).client === 'ws'
				&& sent(result).cwd === '/src/ws' && sent(result).command === 'changes' && sent(result).args.join(' ') === '-m1 //Depot/Main/...', result)
		result = await request(['fail'])
		expect('the exit status is passed on', result?.exitCode === 1, result)
		const retiring = helpers()[0]
		result = await request(['warn'])
		expect('stderr is passed on', result?.stderr === 'a warning\n' && result.exitCode === 0, result)
		expect('a helper retires after its commands, and with no other free it is replaced at once',
			helpers().length === 1 && helpers()[0] !== retiring, helpers().length)
		await untilReady()

		// slow commands, so the burst's second helper starts before any command finishes
		size = 2
		const burst = await Promise.all([1, 2, 3, 4].map(() => request(['slow'])))
		const pooledPids = new Set(burst.filter(r => r !== null).map(r => sent(r)?.pid))
		expect('a burst runs pooled up to the size, starting a helper while there is room, and the rest with the CLI',
			burst.filter(r => r === null).length === 2 && pooledPids.size === 2 && helpers().length === 2, [burst.map(r => sent(r)?.pid), helpers().length])
		const first = sent(await request(['changes']))?.pid, second = sent(await request(['changes']))?.pid
		expect('commands go to the least recently used helper', first && second && first !== second, [first, second])
		// each helper has run 2 commands: the next retires the least recently used while the other is free
		const mcp = sent(await request(['describe'], 'robomerge-mcp'))
		expect('a caller\'s command shares the helpers and keeps its program', mcp?.prog === 'robomerge-mcp' && mcp.pid === first, [mcp, first])
		expect('a retiring helper is not replaced while another is free, so the pool shrinks', helpers().length === 1, helpers().length)
		pool.retireAll()
		expect('retireAll closes the idle helpers', helpers().length === 0, helpers().length)

		await request(['changes'])
		expect('output the helper can\'t pass on runs with the CLI', await request(['unmappable']) === null, null)
		expect('a line that isn\'t a reply runs with the CLI', await request(['garbage']) === null, null)
		await new Promise(resolve => setTimeout(resolve, 100))
		expect('and stops that helper', helpers().length === 0, helpers().length)
		await request(['changes'])
		const started = Date.now()
		expect('a command with no answer in its time limit runs with the CLI', await timed(['hang'], 200) === null && Date.now() - started < 5000, Date.now() - started)
		await new Promise(resolve => setTimeout(resolve, 100))
		expect('and stops that helper', helpers().length === 0, helpers().length)
		expect('a helper that dies mid-command runs it with the CLI', await request(['die']) === null, null)
		await new Promise(resolve => setTimeout(resolve, 100))
		expect('and is gone', helpers().length === 0, helpers().length)
		const afterDeath = await request(['changes'])
		expect('the next command runs on a new helper', afterDeath !== null && helpers().length === 1, [afterDeath, helpers().length])
		const poolSet = [...(pool as any).sets.values()][0]
		poolSet.failedAtSize = size
		expect('after a helper couldn\'t start, the free ones still run commands', await request(['changes']) !== null, null)
		poolSet.failedAtSize = null

		size = 0
		expect('size 0 runs nothing', await request(['changes']) === null, null)
		expect('size 0 closes the idle helpers', helpers().length === 0, helpers().length)

		const changes = {mode: 'j' as const, prog: 'robomerge', version: 'v', args: ['changes']}
		const setsOf = (p: P4ConnectionPool) => [...(p as any).sets.values()]
		const helpersOf = (p: P4ConnectionPool) => setsOf(p).flatMap((set: any) => set.helpers)

		let slowStartSize = 2
		const slowStart = new P4ConnectionPool(() => slowStartSize, [process.execPath, fakePath, '--slow-start'])
		const firstPid = sent(await slowStart.run(logger, server, changes))?.pid
		const handOffStarted = Date.now()
		const [ran, waited] = await Promise.all([slowStart.run(logger, server, changes), slowStart.run(logger, server, changes)])
		expect('a waiting command takes a helper that finishes its command before its own starts',
			firstPid && sent(ran)?.pid === firstPid && sent(waited)?.pid === firstPid && Date.now() - handOffStarted < 2000,
			[firstPid, sent(ran)?.pid, sent(waited)?.pid, Date.now() - handOffStarted])
		slowStartSize = 0
		await slowStart.run(logger, server, changes)

		let busySize = 2
		const busyPool = new P4ConnectionPool(() => busySize, [process.execPath, fakePath], 2)
		const slow = {...changes, args: ['slow']}
		await Promise.all([busyPool.run(logger, server, slow), busyPool.run(logger, server, slow)])
		const beforeRetiring = helpersOf(busyPool)
		await Promise.all([busyPool.run(logger, server, slow), busyPool.run(logger, server, slow)])
		const afterRetiring = helpersOf(busyPool)
		expect('a helper retiring while every other is busy is replaced, but not again while the replacement starts',
			beforeRetiring.length === 2 && afterRetiring.length === 1 && !beforeRetiring.includes(afterRetiring[0]), [beforeRetiring.length, afterRetiring.length])
		busySize = 0
		await busyPool.run(logger, server, changes)

		// at 40, 5% keeps 2 helpers open
		let idleSize = 40
		const idlePool = new P4ConnectionPool(() => idleSize, [process.execPath, fakePath], 50, 1000)
		await Promise.all([1, 2, 3].map(() => idlePool.run(logger, server, slow)))
		await new Promise(resolve => setTimeout(resolve, 400))
		const idleAgain = sent(await idlePool.run(logger, server, changes))?.pid
		await new Promise(resolve => setTimeout(resolve, 700))
		const afterIdle = helpersOf(idlePool).map(helper => helper.child.pid)
		expect('a helper left unused for its idle time closes, but not one used again before its time is up',
			afterIdle.length === 2 && afterIdle.includes(idleAgain), [idleAgain, afterIdle])
		await new Promise(resolve => setTimeout(resolve, 800))
		expect('idle helpers stay open at 5% of the size', helpersOf(idlePool).length === 2, helpersOf(idlePool).length)
		idleSize = 10
		await idlePool.run(logger, server, changes)
		await new Promise(resolve => setTimeout(resolve, 1200))
		expect('5% of a small size keeps one helper open', helpersOf(idlePool).length === 1, helpersOf(idlePool).length)
		idleSize = 2
		await Promise.all([idlePool.run(logger, server, slow), idlePool.run(logger, server, slow)])
		const beforeLowering = helpersOf(idlePool).length
		idleSize = 1
		const afterLowering = await idlePool.run(logger, server, changes)
		expect('lowering the size closes the free helpers over it', beforeLowering === 2 && afterLowering !== null && helpersOf(idlePool).length === 1,
			[beforeLowering, helpersOf(idlePool).length])
		idleSize = 2
		const running = Promise.all([idlePool.run(logger, server, slow), idlePool.run(logger, server, slow)])
		idleSize = 1
		await running
		expect('lowering the size while helpers are busy closes those over it when their commands finish', helpersOf(idlePool).length === 1,
			helpersOf(idlePool).length)
		idleSize = 0
		await idlePool.run(logger, server, changes)

		const silent = new P4ConnectionPool(() => 1, [process.execPath, silentPath])
		const waitStarted = Date.now()
		const timedOut = await silent.run(logger, server, changes, 200)
		const waitedMs = Date.now() - waitStarted
		expect('a command waiting for a helper that doesn\'t start runs with the CLI at its time limit',
			timedOut === null && waitedMs >= 150 && waitedMs < 5000 && helpersOf(silent).length === 1 && !helpersOf(silent)[0].ready, waitedMs)
		let silentSize = 1
		const switchable = new P4ConnectionPool(() => silentSize, [process.execPath, silentPath])
		const waiting = switchable.run(logger, server, changes)
		silentSize = 0
		await switchable.run(logger, server, changes)
		expect('turning the pool off sends the waiting commands to the CLI', await waiting === null, null)
		for (const helper of helpersOf(silent)) {
			helper.child.kill()
		}

		let missingSize = 3
		const missing = new P4ConnectionPool(() => missingSize, [path.join(os.tmpdir(), 'no-such-p4-connection-helper')])
		const missed = await Promise.all([1, 2, 3].map(() => missing.run(logger, server, changes)))
		expect('a helper that can\'t start sends every waiting command to the CLI', missed.every(r => r === null), missed)
		await new Promise(resolve => setTimeout(resolve, 200))
		expect('and no more are started at that size', setsOf(missing)[0]?.failedAtSize === 3 && helpersOf(missing).length === 0, setsOf(missing)[0])
		expect('so a command runs with the CLI without starting one', await missing.run(logger, server, changes) === null && helpersOf(missing).length === 0, null)
		missingSize = 2
		const retried = missing.run(logger, server, changes)
		const startedAgain = helpersOf(missing).length === 1
		expect('a change of size lets helpers start again', await retried === null && startedAgain && setsOf(missing)[0].failedAtSize === 2, startedAgain)
		await new Promise(resolve => setTimeout(resolve, 200))
		missingSize = 0
		await missing.run(logger, server, changes)
		missingSize = 2
		const afterOff = missing.run(logger, server, changes)
		const startedAfterOff = helpersOf(missing).length === 1
		expect('so does turning the pool off and on at the same size', await afterOff === null && startedAfterOff, startedAfterOff)
	}
	finally {
		fs.unlinkSync(fakePath)
		fs.unlinkSync(silentPath)
	}

	if (fails === 0) {
		logger.info(`P4ConnectionPool tests passed (${assertions} assertions)`)
	}
	else {
		logger.error(`P4ConnectionPool tests: ${fails} failure(s) across ${assertions} assertions`)
	}
	return fails
}
