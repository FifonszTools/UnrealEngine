// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { ContextualLogger } from '../common/logger'
import { Branch } from './branch-interfaces'
import { BotConfig } from './branchdefs'
import { PersistentConflict, Resolution } from './conflict-interfaces'
import { Conflicts, normalizeForFingerprint } from './conflicts'
import { BotEventTriggers } from './events'
import { Context } from './settings'

// A cl blocked on several edges of a node has one conflict per edge. Acknowledging or skipping it
// on one edge must leave the others alone.
export async function runTests(parentLogger: ContextualLogger): Promise<number> {
	const logger = parentLogger.createChild('Conflicts')
	let fails = 0
	let assertions = 0
	const assert = (cond: boolean, msg: string) => {
		++assertions
		if (!cond) {
			logger.error(`FAILED: ${msg}`)
			++fails
		}
	}

	const NODE = 'NODE_A'
	const branch = (name: string) => ({ name, upperName: name.toUpperCase() } as Branch)
	const alpha = branch('Dev-Alpha')
	const beta = branch('Dev-Beta')

	const conflict = (cl: number, target?: string): PersistentConflict => ({
		blockedBranchName: NODE, cl, sourceCl: cl, author: 'a', owner: 'a', kind: target ? 'Merge conflict' : 'Syntax error',
		time: new Date, nagCount: 0, ugsIssue: -1, ...(target ? { targetBranchName: target.toUpperCase() } : {})
	} as PersistentConflict)

	let unblocked: PersistentConflict[] = []
	let credited: PersistentConflict[] = []
	let saves = 0
	const make = () => {
		const persisted = [conflict(100, 'Dev-Alpha'), conflict(100, 'Dev-Beta'), conflict(200), conflict(200, 'Dev-Beta')]
		const persistence = { get: () => persisted, set: () => { ++saves } } as unknown as Context
		const triggers = new BotEventTriggers('TEST', {} as BotConfig)
		unblocked = []
		credited = []
		triggers.onBranchUnblocked(c => unblocked.push(c))
		triggers.onResolvingChangeFound(c => credited.push(c))
		return new Conflicts(NODE, triggers, persistence, '', false, logger)
	}
	const find = (conflicts: Conflicts, cl: number, target?: string) => conflicts.getConflicts()
		.find(c => c.cl === cl && c.targetBranchName === (target && target.toUpperCase()))

	{
		const conflicts = make()
		assert(conflicts.acknowledgeConflict('fred', 100, alpha), 'edge acknowledge finds its conflict')
		assert(find(conflicts, 100, 'Dev-Alpha')!.acknowledger === 'fred', 'the edge\'s conflict is acknowledged')
		assert(!find(conflicts, 100, 'Dev-Beta')!.acknowledger, 'the other edge blocked by the same cl is not')

		conflicts.acknowledgeConflict('wilma', 100, beta)
		assert(conflicts.unacknowledgeConflict(100, alpha), 'edge unacknowledge finds its conflict')
		assert(!find(conflicts, 100, 'Dev-Alpha')!.acknowledger, 'the edge\'s conflict is unacknowledged')
		assert(find(conflicts, 100, 'Dev-Beta')!.acknowledger === 'wilma', 'the other edge keeps its acknowledgement')
	}

	{
		const conflicts = make()
		assert(!conflicts.acknowledgeConflict('fred', 100), 'a node acknowledge does not reach edge conflicts')
		assert(conflicts.acknowledgeConflict('fred', 200), 'a node acknowledge finds the node\'s own blockage')
		assert(find(conflicts, 200)!.acknowledger === 'fred' && !find(conflicts, 200, 'Dev-Beta')!.acknowledger,
			'and only that')
	}

	const force = (target: string, forcedCl: number) => ({ nodeOrEdgeName: target, sourceBranchUpperName: NODE,
		targetBranchUpperName: target.toUpperCase(), forcedCl, previousCl: forcedCl - 1, culprit: 'fred', reason: 'r', isSkip: true,
		skipReasonCode: 'willredo' })

	{
		const conflicts = make()
		conflicts.onForcedLastCl(force('Dev-Alpha', 100))
		assert(!find(conflicts, 100, 'Dev-Alpha'), 'skipping on an edge removes its conflict')
		assert(unblocked.length === 1 && unblocked[0].targetBranchName === 'DEV-ALPHA'
			&& unblocked[0].resolution === Resolution.SKIPPED && unblocked[0].resolvingReasonCode === 'willredo',
			'only that conflict is reported, as skipped with its reason code')
		assert(!!find(conflicts, 100, 'Dev-Beta'), 'the other edge blocked by the same cl keeps its conflict')
	}

	{
		const conflicts = make()
		conflicts.onForcedLastCl(force(NODE, 200))
		assert(!find(conflicts, 200), 'forcing the node to its blockage removes it')
		assert(unblocked.length === 1 && !unblocked[0].targetBranchName && unblocked[0].resolution === Resolution.SKIPPED,
			'only the node\'s blockage is reported, as skipped')
		assert(!!find(conflicts, 200, 'Dev-Beta'), 'an edge blocked by the same cl keeps its conflict')
	}

	{
		const own = 'P4 Error: p4 -zprog=robomerge -zversion=v3f9c2a1 -p edge:1666 -u robo integrate //a/... //b/...'
		const requested = 'P4 Error: p4 -zprog=robomerge-mcp -zversion=v77aa01;op=reconsider;user=fred;agent=claude-code -p edge:1666 -u robo integrate //a/... //b/...'
		const now = 'P4 Error: p4 -p edge:1666 -u robo integrate //a/... //b/...'
		assert(normalizeForFingerprint(own) === normalizeForFingerprint(requested) && normalizeForFingerprint(own) === normalizeForFingerprint(now),
			'the same failure has the same fingerprint whoever asked for the merge, across a redeploy, and with or without -zprog/-zversion')

		const refused = (shelf: number) => `Shelf ${shelf} scheduled by ART was refused: unshelve it (p4 unshelve -s ${shelf}) and resubmit.\n\nShelf CL ${shelf} has files still to resolve: //b/x.cpp`
		assert(normalizeForFingerprint(refused(41)) === normalizeForFingerprint(refused(42)),
			'a scheduled shelf refused again under a new number has the same fingerprint')
		assert(normalizeForFingerprint(refused(41)) !== normalizeForFingerprint(refused(41).replace('x.cpp', 'y.cpp')),
			'a different file to resolve is a different fingerprint')

		// a snapshot saved before error text dropped -zprog/-zversion is not a change of circumstances
		const saved = {...conflict(300, 'Dev-Alpha'), kind: 'Integration error',
			detailsSnapshot: ['P4 Error: p4 -zprog=robomerge -zversion=<VER> -p edge:1666 -u robo integrate //a/... //b/...']} as PersistentConflict
		const persistence = { get: () => [saved], set: () => {} } as unknown as Context
		const triggers = new BotEventTriggers('TEST', {} as BotConfig)
		let changed = 0
		triggers.onBlockageStatusChanged(() => ++changed)
		const conflicts = new Conflicts(NODE, triggers, persistence, '', false, logger)
		const blockage = (description: string) => ({ action: { branch: alpha }, change: { branch: { upperName: NODE }, cl: 300, source_cl: 300 },
			failure: { kind: 'Integration error', description }, owner: 'a', time: new Date }) as any
		conflicts.updateBlockage(blockage(now))
		assert(changed === 0, 'an old-style saved snapshot matches the same error today')
		conflicts.updateBlockage(blockage('P4 Error: p4 -p edge:1666 -u robo integrate //a/... //c/...'))
		assert(changed === 1, 'a real change is still reported')
	}

	// A target change that says it resolves a blockage is recorded as its resolving change
	{
		const conflicts = make()
		const tagged = (cl: number, resolvesCls: number[], submittedBy?: string) => ({ branch: alpha, cl, source_cl: cl, author: 'robomerge',
			resolvesCls, ...(submittedBy ? { submittedBy } : {}) }) as any
		conflicts.onGlobalChange(tagged(900, [100], 'ART'))
		const c = find(conflicts, 100, 'Dev-Alpha')!
		assert(c.resolvingCl === 900 && c.resolvingAuthor === 'ART' && c.resolvedBy === 'ART', 'the tagged change and its submitter are recorded')
		assert(!find(conflicts, 100, 'Dev-Beta')!.resolvingCl, 'a blockage on another target is left alone')
		conflicts.onGlobalChange(tagged(850, [100], 'ART'))
		assert(c.resolvingCl === 900, 'a lower part of a split update does not replace a higher one')
		conflicts.onGlobalChange(tagged(950, [100], '<b>not a name</b>'))
		assert(c.resolvingCl === 950 && c.resolvingAuthor === 'robomerge' && !c.resolvedBy,
			'a higher part replaces it, and a submitter name RoboMerge would not credit falls back to the change\'s user')

		const other = find(conflicts, 200, 'Dev-Beta')!
		other.sourceCl = 150
		const taggedInto = (cl: number, resolvesCls: number[]) => ({ branch: beta, cl, source_cl: cl, author: 'robomerge', resolvesCls }) as any
		conflicts.onGlobalChange(taggedInto(960, [150]))
		assert(!other.resolvingCl, 'the tag names the blocked change, not the change it came from')
		conflicts.onGlobalChange(taggedInto(970, [200]))
		assert(other.resolvingCl === 970, 'the blocked change named in the tag is matched')
	}

	// Resolved by a change made outside RoboMerge: the resolved post goes out at once, and is credited once the change is found
	{
		const edges = new Map([['DEV-ALPHA', { lastCl: 100 }], ['DEV-BETA', { lastCl: 50 }]]) as any
		const integrated = (target: any, reason?: 'already_integrated') => ({ change: { source_cl: 100 }, action: { branch: target }, reason }) as any

		let finish: (found: any) => void = () => {}
		let asked = 0
		const conflicts = make()
		const looking = conflicts.onAlreadyIntegrated(integrated(alpha, 'already_integrated'), () => { ++asked; return new Promise(done => finish = done) })
		conflicts.checkForResolvedConflicts(150, edges)
		assert(unblocked.length === 1 && unblocked[0].resolution === Resolution.RESOLVED && !unblocked[0].resolvingCl,
			'the resolved post goes out without waiting for the look-up')
		assert(!find(conflicts, 100, 'Dev-Alpha') && !!find(conflicts, 100, 'Dev-Beta'), 'and the conflict is gone')
		assert(asked === 1 && credited.length === 0, 'the look-up is started and nothing is credited yet')
		finish({ cl: 901, author: 'jane.doe' })
		await looking
		assert(credited.length === 1 && credited[0] === unblocked[0] && credited[0].resolvingCl === 901
			&& credited[0].resolvingAuthor === 'jane.doe', 'the change found is reported for the resolved post to be edited')

		const early = make()
		const lookingEarly = early.onAlreadyIntegrated(integrated(alpha, 'already_integrated'), () => Promise.resolve({ cl: 902, author: 'ART', resolvedBy: 'ART' }))
		saves = 0
		await lookingEarly
		assert(credited.length === 0 && saves === 1, 'a change found before the post goes out is saved, not reported separately')
		early.checkForResolvedConflicts(150, edges)
		assert(unblocked.length === 1 && unblocked[0].resolvingCl === 902 && unblocked[0].resolvedBy === 'ART', 'it is in the resolved post')

		let finishLate: (found: any) => void = () => {}
		const tagged = make()
		const lookingLate = tagged.onAlreadyIntegrated(integrated(alpha, 'already_integrated'), () => new Promise(done => finishLate = done))
		tagged.onGlobalChange({ branch: alpha, cl: 910, source_cl: 910, author: 'robomerge', resolvesCls: [100], submittedBy: 'ART' } as any)
		tagged.checkForResolvedConflicts(150, edges)
		assert(unblocked.length === 1 && unblocked[0].resolvingCl === 910 && unblocked[0].resolvedBy === 'ART',
			'a tagged change seen during the look-up is in the resolved post')
		finishLate({ cl: 905, author: 'jane.doe' })
		await lookingLate
		assert(unblocked[0].resolvingCl === 910 && credited.length === 0, 'and the look-up ending later neither replaces it nor edits the post')

		const skipped = make()
		let finishSkipped: (found: any) => void = () => {}
		const lookingSkipped = skipped.onAlreadyIntegrated(integrated(alpha, 'already_integrated'), () => new Promise(done => finishSkipped = done))
		skipped.onForcedLastCl(force('Dev-Alpha', 100))
		finishSkipped({ cl: 906, author: 'jane.doe' })
		await lookingSkipped
		assert(unblocked.length === 1 && unblocked[0].resolution === Resolution.SKIPPED && credited.length === 0
			&& !unblocked[0].resolvingCl && unblocked[0].resolvingAuthor === 'fred',
			'a blockage skipped before the look-up ends is not credited, and keeps who skipped it')

		const reblocked = make()
		let finishReblocked: (found: any) => void = () => {}
		const lookingReblocked = reblocked.onAlreadyIntegrated(integrated(alpha, 'already_integrated'), () => new Promise(done => finishReblocked = done))
		reblocked.checkForResolvedConflicts(150, edges)
		await reblocked.onBlockage({ action: { branch: alpha }, change: { branch: { upperName: NODE }, cl: 100, source_cl: 100 },
			failure: { kind: 'Merge conflict', description: 'again' }, owner: 'a', time: new Date } as any)
		finishReblocked({ cl: 907, author: 'jane.doe' })
		await lookingReblocked
		assert(unblocked.length === 1 && !!find(reblocked, 100, 'Dev-Alpha') && credited.length === 0,
			'a blockage blocked again before the look-up ends is not credited, so its new post is left alone')
	}

	{
		const edges = new Map([['DEV-ALPHA', { lastCl: 100 }], ['DEV-BETA', { lastCl: 50 }]]) as any
		const integrated = (reason?: 'already_integrated' | 'no_files') => ({ change: { source_cl: 100 }, action: { branch: alpha }, reason }) as any

		const failing = make()
		let failed = failing.onAlreadyIntegrated(integrated('already_integrated'), () => Promise.reject(new Error('p4 down')))
		failing.checkForResolvedConflicts(150, edges)
		await failed
		assert(unblocked.length === 1 && !unblocked[0].resolvingCl && unblocked[0].resolution === Resolution.RESOLVED && credited.length === 0,
			'a failed look-up leaves the resolved post as it was')

		const throwing = make()
		failed = throwing.onAlreadyIntegrated(integrated('already_integrated'), () => { throw new Error('unknown server') })
		throwing.checkForResolvedConflicts(150, edges)
		await failed
		assert(unblocked.length === 1 && !unblocked[0].resolvingCl && credited.length === 0, 'so does a look-up that throws at once')

		const none = make()
		failed = none.onAlreadyIntegrated(integrated('already_integrated'), () => Promise.resolve(null))
		none.checkForResolvedConflicts(150, edges)
		await failed
		assert(unblocked.length === 1 && !unblocked[0].resolvingCl && credited.length === 0, 'and one that finds nothing')

		let asked = 0
		const lookup = () => { ++asked; return Promise.resolve(null) }
		const unreasoned = make()
		const noFiles = make()
		const known = make()
		known.onGlobalChange({ branch: alpha, cl: 700, source_cl: 100, author: 'fred' } as any)
		const started = [unreasoned.onAlreadyIntegrated(integrated(), lookup), noFiles.onAlreadyIntegrated(integrated('no_files'), lookup),
			known.onAlreadyIntegrated(integrated('already_integrated'), lookup)]
		assert(asked === 0 && started.every(s => !s), 'no look-up for a skip that is not an integrate finding nothing to do, nor once the resolving change is known')
		known.checkForResolvedConflicts(150, edges)
		assert(unblocked.length === 1 && unblocked[0].resolvingCl === 700 && unblocked[0].resolvingAuthor === 'fred',
			'the known resolving change is reported')
	}

	logger.info(`Conflicts: ${assertions - fails}/${assertions} passed`)
	return fails
}
