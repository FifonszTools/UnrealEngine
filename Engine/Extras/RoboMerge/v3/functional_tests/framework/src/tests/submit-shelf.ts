// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import * as Path from 'path'
import { EdgeProperties, P4Util, retryWithBackoff } from '../framework'
import { SimpleMainAndReleaseTestBase, streams } from '../SimpleMainAndReleaseTestBase'
import * as System from '../system'

const MERGED = 'Initial content\n\nedited in Main\n\nedited in Release\n'

const SPLIT = 'Unrelated content\n\nsplit out of the Release change\n'

// How the resolver treats other.txt, which merges cleanly: merge it, null merge it (drop the
// change), leave it out of the shelf, or merge it and then write this content
type OtherFile = 'merge' | 'null' | 'omit' | { content: string }

// submit_shelf: an automated resolver (testuser2's own workspace and user) resolves the blocked
// Release -> Main merge and shelves it; the functional-test op user (testuser1) then asks
// RoboMerge to submit the shelf. The Release change edits test.txt, which conflicts with Main,
// and other.txt, which merges cleanly.
abstract class SubmitShelfTestBase extends SimpleMainAndReleaseTestBase {
	protected conflictCl = 0

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])
		const main = this.getClient('Main')
		await P4Util.addFileAndSubmit(main, 'test.txt', 'Initial content\n')
		await P4Util.addFileAndSubmit(main, 'other.txt', 'Other content\n')
		await P4Util.addFileAndSubmit(main, 'unrelated.txt', 'Unrelated content\n')
		await this.initialPopulate()
		await P4Util.editFileAndSubmit(main, 'test.txt', 'Initial content\n\nedited in Main\n')
	}

	async run() {
		const release = this.getClient('Release')
		await release.sync()
		await P4Util.editFile(release, 'test.txt', 'Initial content\n\nedited in Release\n')
		await P4Util.editFile(release, 'other.txt', 'Other content\n\nedited in Release\n')
		await P4Util.submit(release, 'Edited test.txt and other.txt')
	}

	// Whether the blockage offers Submit Shelf to the caller
	protected async checkSubmitShelfOffered(expected: boolean) {
		const offered = !!(await this.getBranchState('Release')).getConflictOps(this.fullBranchName('Main')).submitShelf
		if (offered !== expected) {
			throw new Error(`Submit Shelf ${expected ? 'should' : 'should not'} be offered for the Release -> Main blockage`)
		}
	}

	protected async blockedCl() {
		await this.ensureBlocked('Release', 'Main')
		const edgeState = await this.getEdgeState('Release', 'Main')
		if (!edgeState.conflict || !edgeState.conflict.change) {
			throw new Error('no conflict cl in edge state')
		}
		return edgeState.conflict.change
	}

	// What the resolver does: integrate the blocked CL into Main in its own workspace, resolve
	// it (test.txt by hand), optionally move part of the change into another file, shelve, revert.
	protected async createResolverShelf(cl: number, other: OtherFile = 'merge', split = false) {
		const resolver = this.getClient('Main', 'testuser2')
		await resolver.sync()
		const shelfCl = await resolver.newChange(`Resolve merge of CL ${cl}`)
		const integrate = (file: string) => resolver.integrate(`${this.getStreamPath('Release')}/${file}@=${cl}`,
			`${this.getStreamPath('Main')}/${file}`, ['-c', shelfCl.toString()])

		if (other !== 'omit') {
			await integrate('other.txt')
			await resolver.resolve(other === 'null' ? 'ay' : 'am', shelfCl)
			if (typeof other === 'object') {
				await resolver.edit('other.txt', ['-c', shelfCl.toString()])
				await System.writeFile(Path.join(resolver.root, 'other.txt'), other.content)
			}
		}
		await integrate('test.txt')
		await resolver.resolve('ay', shelfCl)
		await resolver.edit('test.txt', ['-c', shelfCl.toString()])
		await System.writeFile(Path.join(resolver.root, 'test.txt'), MERGED)
		if (split) {
			await resolver.edit('unrelated.txt', ['-c', shelfCl.toString()])
			await System.writeFile(Path.join(resolver.root, 'unrelated.txt'), SPLIT)
		}
		await resolver.shelve(shelfCl)
		await resolver.revert(shelfCl)
		return shelfCl
	}

	// Read on the commit server, so it holds when the workspaces are on an edge server
	protected async checkContent(expected: [string, string][]) {
		for (const [file, content] of expected) {
			const actual = (await this.p4.printDepot(`${this.getStreamPath('Main')}/${file}`)).replace(/\r\n/g, '\n')
			if (actual !== content) {
				throw new Error(`${file} should be:\n${content}\nbut is:\n${actual}`)
			}
		}
	}

	// The latest Main change's description must have every one of `present` and none of `absent`
	protected async checkDescription(submittedCl: number, present: string[], absent: string[] = []) {
		const latest = await this.p4.latestChange(this.getStreamPath('Main'))
		if (latest.change !== submittedCl) {
			throw new Error(`Latest change in Main is ${latest.change}, submit_shelf returned ${submittedCl}`)
		}
		for (const tag of present) {
			if (latest.description.indexOf(tag) < 0) {
				throw new Error(`Submitted description is missing "${tag}":\n${latest.description}`)
			}
		}
		for (const tag of absent) {
			if (latest.description.indexOf(tag) >= 0) {
				throw new Error(`Submitted description should not have "${tag}":\n${latest.description}`)
			}
		}
	}

	protected async expectQueued(cl: number, shelfCl: number, resolvedBy?: string, acceptPartial?: boolean) {
		const result = await this.performSubmitShelfRequest('Release', 'Main', cl, shelfCl, resolvedBy, acceptPartial)
		if (result.statusCode !== 200 || !/queued/.test(result.message)) {
			throw new Error(`submit_shelf returned ${result.statusCode} "${result.message}", expected it to be queued`)
		}
	}

	// Queued; once Robomerge is idle the merge is in Main and the edge is clear. Returns the merge CL.
	protected async expectSubmitted(cl: number, shelfCl: number, resolvedBy?: string, acceptPartial?: boolean) {
		await this.expectQueued(cl, shelfCl, resolvedBy, acceptPartial)
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		return (await this.p4.latestChange(this.getStreamPath('Main'))).change
	}

	// Refused straight away, before anything is queued
	protected async expectRefused(cl: number, shelfCl: number, statusCode: number, messagePattern: RegExp) {
		const result = await this.performSubmitShelfRequest('Release', 'Main', cl, shelfCl)
		if (result.statusCode !== statusCode || !messagePattern.test(result.message)) {
			throw new Error(`submit_shelf returned ${result.statusCode} "${result.message}", expected ${statusCode} matching ${messagePattern}`)
		}
		await this.waitForRobomergeIdle()
		await this.checkUnchanged(shelfCl, 2)
	}

	// Queued, then refused once Robomerge tried the shelf: the conflict's status carries the reason
	protected async expectRefusedLater(cl: number, shelfCl: number, messagePattern: RegExp, testRev = 2) {
		await this.expectQueued(cl, shelfCl)
		const status = await retryWithBackoff('no shelf submit outcome', async () => {
			const current = (await this.getBranchState('Release')).getShelfSubmitStatus(this.fullBranchName('Main'))
			return current && current.state !== 'queued' ? current : null
		})
		if (status.state !== 'refused' || !messagePattern.test(status.message || '')) {
			throw new Error(`Shelf submit status is ${JSON.stringify(status)}, expected refused matching ${messagePattern}`)
		}
		await this.waitForRobomergeIdle()
		await this.checkUnchanged(shelfCl, testRev)
	}

	// A refusal leaves the edge blocked, Main untouched and the shelf in place
	private async checkUnchanged(shelfCl: number, testRev: number) {
		await Promise.all([
			this.ensureBlocked('Release', 'Main'),
			this.checkHeadRevision('Main', 'test.txt', testRev),
			this.checkHeadRevision('Main', 'other.txt', 1)
		])
		if ((await this.p4.shelvedFiles(shelfCl)).length === 0) {
			throw new Error(`A refused submit_shelf must leave shelf ${shelfCl} alone`)
		}
	}
}

export class SubmitShelf extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		await this.checkSubmitShelfOffered(true)
		const shelfCl = await this.createResolverShelf(cl)
		const submittedCl = await this.expectSubmitted(cl, shelfCl)

		await Promise.all([
			this.checkHeadRevision('Main', 'test.txt', 3),
			this.checkHeadRevision('Main', 'other.txt', 2)
		])

		await this.checkContent([['test.txt', MERGED], ['other.txt', 'Other content\n\nedited in Release\n']])

		// a person submitting a shelf owns the merge
		await this.checkDescription(submittedCl, ['#ROBOMERGE-CONFLICT resolved by testuser1', '#ROBOMERGE-OWNER: testuser1', '#ROBOMERGE-SOURCE:'])

		if ((await this.p4.shelvedFiles(shelfCl)).length !== 0) {
			throw new Error(`Shelf ${shelfCl} should be deleted after the submit`)
		}

		const reply = `resolved by testuser1 (shelf ${shelfCl}), submitted as CL ${submittedCl}`
		await retryWithBackoff(`no "${reply}" thread reply`, async () => {
			const messages = await this.getSlackThreadMessages(cl, 'Main')
			return messages.some(message => message.indexOf(reply) >= 0) || null
		})
	}
}

// An automated resolver's resolution that reshapes the change: other.txt's change is dropped with
// a null merge and part of the change is moved into unrelated.txt, a file the Release change
// never touched. Named with resolvedBy, the resolver doesn't become the merge's owner.
export class SubmitShelfReshaped extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl, 'null', true)
		const submittedCl = await this.expectSubmitted(cl, shelfCl, 'ART')
		await this.checkDescription(submittedCl, ['#ROBOMERGE-CONFLICT resolved by ART'], ['#ROBOMERGE-OWNER'])
		await Promise.all([
			this.checkHeadRevision('Main', 'test.txt', 3),
			this.checkHeadRevision('Main', 'other.txt', 2),
			this.checkHeadRevision('Main', 'unrelated.txt', 2)
		])
		await this.checkContent([['test.txt', MERGED], ['other.txt', 'Other content\n'], ['unrelated.txt', SPLIT]])
	}
}

// Leaving a file of the change out of the shelf would leave it unmerged: it needs at least a null merge
export class SubmitShelfNotFullyIntegrated extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl, 'omit')
		await this.expectRefusedLater(cl, shelfCl, new RegExp(`does not integrate all of CL ${cl}.*/Main/other\\.txt`))
	}
}

export class SubmitShelfWrongCl extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl)
		await this.expectRefused(cl - 1, shelfCl, 400, /does not match blockage change CL/)
	}
}

// disallowShelfSubmit on the source node reaches its edges, like disallowSkip
export class SubmitShelfDisallowedOnNode extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		await this.checkSubmitShelfOffered(false)
		const shelfCl = await this.createResolverShelf(cl)
		await this.expectRefused(cl, shelfCl, 400, /not allowed on/)
	}

	getBranches() {
		const [main, release] = super.getBranches()
		return [main, { ...release, disallowShelfSubmit: true }]
	}
}

export class SubmitShelfDisallowed extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		await this.checkSubmitShelfOffered(false)
		const shelfCl = await this.createResolverShelf(cl)
		await this.expectRefused(cl, shelfCl, 400, /not allowed on/)
	}

	getEdges(): EdgeProperties[] {
		return [{ from: this.fullBranchName('Release'), to: this.fullBranchName('Main'), disallowShelfSubmit: true }]
	}
}

// Main changes after the resolver shelved: submitting the shelf would overwrite that change
export class SubmitShelfTargetMoved extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl)

		// testuser1's Main workspace made the last change there, so it is already at head
		const main = this.getClient('Main')
		await P4Util.editFileAndSubmit(main, 'test.txt', 'Initial content\n\nedited in Main\n\nedited in Main again\n')

		await this.expectRefusedLater(cl, shelfCl, /out of date.*test\.txt \(shelved at #2, target at #3\)/i, 3)
	}
}

// The resolver also edits other.txt after its clean merge: that content is what gets submitted
export class SubmitShelfEditsCleanMerge extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const content = 'Other content\n\nedited in Release\n\nand by the resolver\n'
		const shelfCl = await this.createResolverShelf(cl, { content })
		await this.expectSubmitted(cl, shelfCl)
		await this.checkHeadRevision('Main', 'other.txt', 2)
		await this.checkContent([['test.txt', MERGED], ['other.txt', content]])
	}
}

// The same flows with Main's user workspaces, the resolver's included, on an edge server: the
// shelf is made on the edge and promoted, and RoboMerge takes it from the commit server

export class SubmitShelfFromEdge extends SubmitShelf {
	getEdgePinnedStreams() { return ['Main'] }
}

export class SubmitShelfReshapedFromEdge extends SubmitShelfReshaped {
	getEdgePinnedStreams() { return ['Main'] }
}

export class SubmitShelfTargetMovedFromEdge extends SubmitShelfTargetMoved {
	getEdgePinnedStreams() { return ['Main'] }
}

const FIXED = 'Initial content\n\nfixed\n'

// submit_shelf_as: testuser2 (say, an agent fixing the build) edits Main in its own workspace and
// shelves it, with no blockage behind it; the functional-test op user (testuser1) has RoboMerge
// submit it to Main owned by testuser2. Main flows to Release, so the change must merge on.
abstract class SubmitShelfAsTestBase extends SimpleMainAndReleaseTestBase {
	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])
		await P4Util.addFileAndSubmit(this.getClient('Main'), 'test.txt', 'Initial content\n')
		await this.initialPopulate()
	}

	async run() {
	}

	getBranches() {
		const branch = (stream: string, to: string[]) => ({
			streamDepot: this.constructor.name,
			name: this.fullBranchName(stream),
			streamName: stream,
			flowsTo: to.map(str => this.fullBranchName(str)),
			forceAll: true
		})
		return [branch('Main', ['Release']), branch('Release', [])]
	}

	protected async createFixShelf(description: string) {
		const fixer = this.getClient('Main', 'testuser2')
		// a second shelf finds the workspace already up to date, which p4 reports as an error
		await fixer.sync().catch(err => {
			if (!/up-to-date/.test(String(err))) {
				throw err
			}
		})
		const shelfCl = await fixer.newChange(description)
		await fixer.edit('test.txt', ['-c', shelfCl.toString()])
		await System.writeFile(Path.join(fixer.root, 'test.txt'), FIXED)
		await fixer.shelve(shelfCl)
		await fixer.revert(shelfCl)
		return shelfCl
	}

	protected async expectRefused(shelfCl: number, user: string, statusCode: number, messagePattern: RegExp) {
		const result = await this.performSubmitShelfAsRequest(shelfCl, user)
		if (result.statusCode !== statusCode || !messagePattern.test(result.message)) {
			throw new Error(`submit_shelf_as returned ${result.statusCode} "${result.message}", expected ${statusCode} matching ${messagePattern}`)
		}
		if ((await this.p4.shelvedFiles(shelfCl)).length === 0) {
			throw new Error(`A refused submit_shelf_as must leave shelf ${shelfCl} alone`)
		}
	}
}

export class SubmitShelfAs extends SubmitShelfAsTestBase {
	async verify() {
		const shelfCl = await this.createFixShelf('Fix the build\n#ROBOMERGE-OWNER: someone.else\n')
		const result = await this.performSubmitShelfAsRequest(shelfCl, 'testuser2')
		if (result.statusCode !== 200 || !result.submittedCl) {
			throw new Error(`submit_shelf_as returned ${result.statusCode} "${result.message}", expected a submitted CL`)
		}

		const owner = await this.p4.changeOwner(result.submittedCl)
		if (owner !== 'testuser2') {
			throw new Error(`CL ${result.submittedCl} should be owned by testuser2, not ${owner}`)
		}
		const latest = await this.p4.latestChange(this.getStreamPath('Main'))
		if (latest.change !== result.submittedCl) {
			throw new Error(`Latest change in Main is ${latest.change}, submit_shelf_as returned ${result.submittedCl}`)
		}
		for (const tag of ['Fix the build', '#ROBOMERGE-AUTHOR: testuser2', '#ROBOMERGE-SUBMITTED-BY: testuser1']) {
			if (latest.description.indexOf(tag) < 0) {
				throw new Error(`Submitted description is missing "${tag}":\n${latest.description}`)
			}
		}
		if (latest.description.indexOf('someone.else') >= 0) {
			throw new Error(`The shelf's #ROBOMERGE-OWNER should be dropped:\n${latest.description}`)
		}
		if ((await this.p4.shelvedFiles(shelfCl)).length !== 0) {
			throw new Error(`Shelf ${shelfCl} should be deleted after the submit`)
		}

		const content = (await this.p4.printDepot(`${this.getStreamPath('Main')}/test.txt`)).replace(/\r\n/g, '\n')
		if (content !== FIXED) {
			throw new Error(`Main test.txt should be the shelf's content, but is:\n${content}`)
		}

		// the new tags parse, so the change merges on rather than blocking Main with a syntax error
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Main', 'Release')
		await this.checkHeadRevision('Release', 'test.txt', 2)
		const merged = await this.p4.latestChange(this.getStreamPath('Release'))
		if (merged.description.indexOf('#ROBOMERGE-AUTHOR: testuser2') < 0 || merged.description.indexOf('SUBMITTED-BY') >= 0) {
			throw new Error(`The merge to Release should credit testuser2 and drop SUBMITTED-BY:\n${merged.description}`)
		}
	}
}

export class SubmitShelfAsRefused extends SubmitShelfAsTestBase {
	async verify() {
		await this.expectRefused(await this.createFixShelf('Fix\n#ROBOMERGE-SOURCE: CL 1 in //Other/Main\n'), 'testuser2', 400, /use submit_shelf/)
		await this.expectRefused(await this.createFixShelf('Fix\n#ROBOMERG-OWNER: someone\n'), 'testuser2', 400, /would block/)
		await this.expectRefused(await this.createFixShelf(`Fix\n#robomerge -${this.fullBranchName('Main')}\n`), 'testuser2', 400,
			/would block.*the branch this change is in/)

		const missing = await this.performSubmitShelfAsRequest(999999, 'testuser2')
		if (missing.statusCode !== 400 || !/does not exist/.test(missing.message)) {
			throw new Error(`submit_shelf_as of a missing shelf returned ${missing.statusCode} "${missing.message}"`)
		}

		const shelfCl = await this.createFixShelf('Fix the build\n')
		await this.expectRefused(shelfCl, 'no.such.user', 400, /no Perforce user no\.such\.user/)

		// Main changes after the shelf was made: submitting it would overwrite that change
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'test.txt', 'Initial content\n\nedited in Main\n')
		await this.expectRefused(shelfCl, 'testuser2', 400, /out of date.*test\.txt \(shelved at #1, target at #2\)/i)
		await this.checkHeadRevision('Main', 'test.txt', 2)
	}
}

// The shelf is made on an edge server and promoted; RoboMerge deletes it there
export class SubmitShelfAsFromEdge extends SubmitShelfAs {
	getEdgePinnedStreams() { return ['Main'] }
}

// An integration error: the Release change only moves test.txt into a path Release isolates, so p4
// won't integrate the move/delete without its move/add, for RoboMerge or the resolver. The
// resolver deletes test.txt from Main by hand and shelves that. A later move of other.txt still blocks.
export class SubmitShelfIntegrationError extends SubmitShelfTestBase {
	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces([streams[0], { ...streams[1], paths: ['isolate Isolated/...'] }], undefined, ['testuser1', 'testuser2'])
		const main = this.getClient('Main')
		await P4Util.addFileAndSubmit(main, 'test.txt', 'Initial content\n')
		await P4Util.addFileAndSubmit(main, 'other.txt', 'Other content\n')
		await this.initialPopulate()
	}

	async run() {
		const release = this.getClient('Release')
		await release.sync()
		await P4Util.moveFileAndSubmit(release, 'test.txt', 'Isolated/test.txt', 'Moved test.txt out of the merge')
	}

	async verify() {
		const cl = await this.blockedCl()
		const kind = (await this.getEdgeState('Release', 'Main')).getBlockageKind()
		if (kind !== 'Integration error') {
			throw new Error(`Release -> Main should be blocked by an integration error, not ${kind}`)
		}
		await this.checkSubmitShelfOffered(true)

		const resolver = this.getClient('Main', 'testuser2')
		await resolver.sync()
		const shelfCl = await resolver.newChange(`Resolve merge of CL ${cl}`)
		await resolver.delete('test.txt', ['-c', shelfCl.toString()])
		await resolver.shelve(shelfCl)
		await resolver.revert(shelfCl)

		const submittedCl = await this.expectSubmitted(cl, shelfCl)
		await this.checkDescription(submittedCl, ['#ROBOMERGE-CONFLICT resolved by testuser1'])
		await this.checkHeadRevision('Main', 'test.txt', 2)
		if ((await this.p4.shelvedFiles(shelfCl)).length !== 0) {
			throw new Error(`Shelf ${shelfCl} should be deleted after the submit`)
		}

		// Skipping the merged CL is only for that CL: the next move blocks as before
		await P4Util.moveFileAndSubmit(this.getClient('Release'), 'other.txt', 'Isolated/other.txt', 'Moved other.txt out of the merge')
		const next = await retryWithBackoff('Release -> Main not blocked on the later move', async () => {
			const edgeState = await this.getEdgeState('Release', 'Main')
			return edgeState.isBlocked() && edgeState.conflict && edgeState.conflict.change > cl ? edgeState : null
		})
		if (next.getBlockageKind() !== 'Integration error') {
			throw new Error(`Release -> Main should be blocked on the later move by an integration error, not ${next.getBlockageKind()}`)
		}
	}
}

// With acceptPartial the same shelf is the whole resolution: other.txt is never merged, and the edge moves past the change
export class SubmitShelfAcceptPartial extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl, 'omit')
		await this.expectSubmitted(cl, shelfCl, 'ART', true)
		await Promise.all([
			this.checkHeadRevision('Main', 'test.txt', 3),
			this.checkHeadRevision('Main', 'other.txt', 1)
		])
		await this.checkContent([['test.txt', MERGED], ['other.txt', 'Other content\n']])
	}
}

// With a long check interval, the edge unblocks and integrates the next Release change as soon as
// the merge lands, rather than after the ticks that pick up the merge in Main
export class SubmitShelfUnblocksAtOnce extends SubmitShelfTestBase {
	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl)

		const release = this.getClient('Release')
		await P4Util.editFile(release, 'unrelated.txt', 'Unrelated content\n\nedited in Release\n')
		const nextCl = await P4Util.submit(release, 'Edited unrelated.txt')

		const start = Date.now()
		await this.expectQueued(cl, shelfCl, 'ART')
		await retryWithBackoff('Release -> Main did not integrate the next change', async () => {
			const edgeState = await this.getEdgeState('Release', 'Main')
			return !edgeState.isBlocked() && edgeState.getLastCL() >= nextCl || null
		})
		const seconds = (Date.now() - start) / 1000
		if (seconds > 20) {
			throw new Error(`Release -> Main took ${seconds}s to integrate the next change after the shelf was submitted`)
		}
		await this.checkHeadRevision('Main', 'unrelated.txt', 2)
	}

	getBotSettings() {
		return { checkIntervalSecs: 60 }
	}
}

// An automated resolver (resolvedBy) is not a requester, so the edge's changelistFilter checks the
// author. testuser2, the only allowlist member, authors the Release change; testuser1 sends the
// request and is not a member.
export class SubmitShelfResolvedByChecksAuthor extends SubmitShelfTestBase {
	async setup() {
		await super.setup()
		await P4Util.addFileAndSubmit(this.getClient('Main'), 'allowlist.ini', '[allowed]\nallowlist=testuser2')
	}

	// the base run(), but testuser2 authors the Release change
	async run() {
		const release = this.getClient('Release', 'testuser2')
		await release.sync()
		await P4Util.editFile(release, 'test.txt', 'Initial content\n\nedited in Release\n')
		await P4Util.editFile(release, 'other.txt', 'Other content\n\nedited in Release\n')
		await P4Util.submit(release, 'Edited test.txt and other.txt')
	}

	async verify() {
		const cl = await this.blockedCl()
		const shelfCl = await this.createResolverShelf(cl)
		await this.expectSubmitted(cl, shelfCl, 'ART')
		await this.checkHeadRevision('Main', 'test.txt', 3)
	}

	getEdges(): EdgeProperties[] {
		return [{
			from: this.fullBranchName('Release'),
			to: this.fullBranchName('Main'),
			changelistFilter: {
				name: 'allowlist',
				mode: 'AllowOrBlock',
				parameters: [`${this.getStreamPath('Main')}/allowlist.ini`, 'allowed']
			}
		}]
	}
}

// A file of seven numbered lines, with some of them replaced
const lines = (edits: {[line: number]: string} = {}) => [1, 2, 3, 4, 5, 6, 7].map(n => edits[n] || String(n)).join('\n') + '\n'

type ScheduleEntry = {cl: number, shelfCl: number, conflict?: boolean, fixed?: boolean, acceptPartial?: boolean, descriptionLines?: string[]}

// schedule_shelves: ART (testuser2's Main workspace) prepares the merges of a batch of Release changes while
// the Release -> Main edge is paused and schedules them; once unpaused the edge takes each as its merge.
abstract class ScheduledShelvesTestBase extends SimpleMainAndReleaseTestBase {
	protected abstract readonly files: string[]

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])
		const main = this.getClient('Main')
		for (const file of this.files) {
			await P4Util.addFileAndSubmit(main, file, lines(), file.endsWith('.uasset'))
		}
		await this.initialPopulate()
	}

	// Holds the edge while the batch is made, so it reaches the changes only once they are scheduled
	protected async startBatch() {
		await this.pauseEdge('Release', 'Main', 'ART is preparing a batch')
		await this.getClient('Release').sync()
	}

	protected submitToRelease(file: string, content: string, description: string) {
		return P4Util.editFileAndSubmit(this.getClient('Release'), file, content, undefined, description)
	}

	// What ART does: integrate the change's file into Main in its own workspace, merge it, write
	// content over it if given (what ART built on top), shelve, revert
	protected async prepareShelf(cl: number, file: string, content?: string) {
		const art = this.getClient('Main', 'testuser2')
		// a second shelf finds the workspace already up to date, which p4 reports as an error
		await art.sync().catch(err => {
			if (!/up-to-date/.test(String(err))) {
				throw err
			}
		})
		const shelfCl = await art.newChange(`ART's merge of CL ${cl}`)
		await art.integrate(`${this.getStreamPath('Release')}/${file}@=${cl}`, `${this.getStreamPath('Main')}/${file}`, ['-c', shelfCl.toString()])
		await art.resolve('am', shelfCl)
		if (content !== undefined) {
			await art.edit(file, ['-c', shelfCl.toString()])
			await System.writeFile(Path.join(art.root, file), content)
		}
		await art.shelve(shelfCl)
		await art.revert(shelfCl)
		return shelfCl
	}

	// resolvedBy null: the caller names none
	protected async expectScheduled(shelves: ScheduleEntry[], resolvedBy: string | null = 'ART') {
		const result = await this.performScheduleShelvesRequest('Release', 'Main', shelves, resolvedBy || undefined)
		if (result.statusCode !== 200 || !result.entries || result.entries.some(entry => !entry.scheduled)) {
			throw new Error(`schedule_shelves returned ${result.statusCode} "${result.message}" ${JSON.stringify(result.entries)}, expected every entry scheduled`)
		}
		return result.entries
	}

	protected async checkScheduled(expected: string) {
		const scheduled = (await this.getEdgeState('Release', 'Main')).getScheduledShelves().map(entry => `${entry.cl}:${entry.state}`).join(',')
		if (scheduled !== expected) {
			throw new Error(`Scheduled shelves should be "${expected}", are "${scheduled}"`)
		}
	}

	protected async checkContent(expected: [string, string][]) {
		for (const [file, content] of expected) {
			const actual = (await this.p4.printDepot(`${this.getStreamPath('Main')}/${file}`)).replace(/\r\n/g, '\n')
			if (actual !== content) {
				throw new Error(`${file} should be:\n${content}\nbut is:\n${actual}`)
			}
		}
	}

	// Opening a gate starts a catch-up the idle signal can't predict (it reports idle while still at the
	// gate), so poll for the revision, as test-temporary-gate.ts does
	protected async waitForHeadRevision(stream: string, filename: string, expectedRev: number) {
		for (let attempt = 0; ; attempt++) {
			await this.waitForRobomergeIdle()
			try {
				await this.checkHeadRevision(stream, filename, expectedRev)
				return
			}
			catch (err) {
				if (attempt >= 9) {
					throw err
				}
				await System.sleep(3)
			}
		}
	}

	protected async checkShelf(shelfCl: number, present: boolean) {
		if (((await this.p4.shelvedFiles(shelfCl)).length > 0) !== present) {
			throw new Error(`Shelf ${shelfCl} should ${present ? 'still be there' : 'be deleted'}`)
		}
	}
}

// A batch of four: A and B both edit a.txt and are scheduled; U (a text file) and X (an asset) aren't.
// B's shelf is made against Main as it was before A, but holds A's edit too. ART schedules A naming
// itself; B is scheduled in a second call by the op user (testuser1), who then owns its merge. Main
// then edits a.txt itself, so both shelves have to be merged to head, keeping Main's edit.
export class ScheduledShelves extends ScheduledShelvesTestBase {
	protected readonly files = ['a.txt', 'u.txt', 'x.uasset']
	private cls: number[] = []
	private shelves: number[] = []

	async run() {
		await this.startBatch()
		this.cls = [
			await this.submitToRelease('a.txt', lines({1: '1A'}), 'Change A'),
			await this.submitToRelease('u.txt', lines({3: '3U'}), 'Change U'),
			await this.submitToRelease('x.uasset', lines({2: 'asset'}), 'Change X'),
			await this.submitToRelease('a.txt', lines({1: '1A', 5: '5B'}), 'Change B')
		]
		this.shelves = [
			await this.prepareShelf(this.cls[0], 'a.txt'),
			await this.prepareShelf(this.cls[3], 'a.txt', lines({1: '1A', 5: '5B'}))
		]
		await this.expectScheduled([{cl: this.cls[0], shelfCl: this.shelves[0], conflict: true, descriptionLines: ['#okforgithub sony', 'Approved by testuser2']}])
		await this.expectScheduled([{cl: this.cls[3], shelfCl: this.shelves[1], fixed: true}], null)
		await this.checkScheduled(`${this.cls[0]}:scheduled,${this.cls[3]}:scheduled`)
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'a.txt', lines({3: '3M'}), undefined, 'Main edits a.txt too')
		await this.unpauseEdge('Release', 'Main')
	}

	async verify() {
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkContent([['a.txt', lines({1: '1A', 3: '3M', 5: '5B'})], ['u.txt', lines({3: '3U'})]])
		await this.checkHeadRevision('Main', 'x.uasset', 2)

		// one merge per change, in order
		const descriptions = (await this.getClient('Main').changes(4)).reverse().map(merge => merge.description)
		this.cls.forEach((cl, index) => {
			if (!descriptions[index] || descriptions[index].indexOf(`#ROBOMERGE-SOURCE: CL ${cl} in`) < 0) {
				throw new Error(`Merge ${index + 1} in Main should be of CL ${cl}:\n${descriptions[index]}`)
			}
		})
		const check = (description: string, present: string[], absent: string[]) => {
			for (const text of present) {
				if (description.indexOf(text) < 0) {
					throw new Error(`Merge description is missing "${text}":\n${description}`)
				}
			}
			for (const text of absent) {
				if (description.indexOf(text) >= 0) {
					throw new Error(`Merge description should not have "${text}":\n${description}`)
				}
			}
		}
		const usual = ['#ROBOMERGE-AUTHOR: testuser1', '#ROBOMERGE-BOT:']
		const neverOnAMerge = ['#ROBOMERGE-SUBMITTED-BY', '#ROBOMERGE-OWNER']
		// A's added lines follow its own text, ahead of RoboMerge's tags
		check(descriptions[0], ['Change A\n#okforgithub sony\nApproved by testuser2\n', '#ROBOMERGE-CONFLICT resolved by ART', ...usual],
			['#ROBOMERGE-FIXED', ...neverOnAMerge])
		if (descriptions[0].indexOf('Approved by testuser2') > descriptions[0].indexOf('#ROBOMERGE-SOURCE')) {
			throw new Error(`The added lines should come before RoboMerge's tags:\n${descriptions[0]}`)
		}
		check(descriptions[1], ['Change U', ...usual], ['#ROBOMERGE-CONFLICT', '#ROBOMERGE-FIXED', '#okforgithub', ...neverOnAMerge])
		check(descriptions[2], ['Change X', ...usual], ['#ROBOMERGE-CONFLICT', '#ROBOMERGE-FIXED', ...neverOnAMerge])
		// a caller who names no resolvedBy is credited and owns the merge, as with submit_shelf
		check(descriptions[3], ['Change B', '#ROBOMERGE-FIXED by testuser1', '#ROBOMERGE-OWNER: testuser1', ...usual],
			['#ROBOMERGE-CONFLICT', '#ROBOMERGE-SUBMITTED-BY', '#okforgithub'])

		const edge = await this.getEdgeState('Release', 'Main')
		if (edge.getLastCL() !== this.cls[3]) {
			throw new Error(`The edge's last CL should be ${this.cls[3]}, is ${edge.getLastCL()}`)
		}
		await this.checkScheduled('')
		await this.checkShelf(this.shelves[0], false)
		await this.checkShelf(this.shelves[1], false)
	}
}

// C1's shelf carries a fix to the line Main then edits itself, so it conflicts at head: the edge
// blocks on C1 and C2 doesn't land. ART replaces the shelf with one made against head and retries.
export class ScheduledShelfConflictsAtHead extends ScheduledShelvesTestBase {
	protected readonly files = ['b.txt', 'c.txt']
	private cls: number[] = []
	private shelfCl = 0

	async run() {
		await this.startBatch()
		this.cls = [
			await this.submitToRelease('b.txt', lines({1: '1C'}), 'Change C1'),
			await this.submitToRelease('c.txt', lines({2: '2C'}), 'Change C2')
		]
		this.shelfCl = await this.prepareShelf(this.cls[0], 'b.txt', lines({1: '1C', 7: '7F'}))
		await this.expectScheduled([{cl: this.cls[0], shelfCl: this.shelfCl, fixed: true}])
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'b.txt', lines({7: '7M'}), undefined, 'Main edits the line the fix does')
		await this.unpauseEdge('Release', 'Main')
	}

	async verify() {
		await this.waitForRobomergeIdle()
		await this.ensureBlocked('Release', 'Main')
		const edge = await this.getEdgeState('Release', 'Main')
		const message = edge.getBlockageMessage() || ''
		if (!edge.conflict || edge.conflict.change !== this.cls[0] || edge.getBlockageKind() !== 'Merge conflict'
			|| message.indexOf(`Shelf ${this.shelfCl} scheduled by ART for this change was refused`) < 0
			|| message.indexOf(`p4 unshelve -s ${this.shelfCl}`) < 0) {
			throw new Error(`The edge should be blocked on CL ${this.cls[0]} by its refused shelf, is: ${JSON.stringify(edge.conflict)} ${message}`)
		}
		const entry = edge.getScheduledShelves()[0]
		if (!entry || entry.state !== 'refused' || !/Still conflicts/.test(entry.reason || '')) {
			throw new Error(`The scheduled shelf should be refused with the reason, is ${JSON.stringify(entry)}`)
		}
		await Promise.all([
			this.checkHeadRevision('Main', 'b.txt', 2),
			this.checkHeadRevision('Main', 'c.txt', 1),
			this.checkShelf(this.shelfCl, true)
		])
		if (edge.getLastCL() >= this.cls[0]) {
			throw new Error(`The edge's last CL should still be before CL ${this.cls[0]}, is ${edge.getLastCL()}`)
		}

		const replacement = await this.prepareShelf(this.cls[0], 'b.txt')
		const entries = await this.expectScheduled([{cl: this.cls[0], shelfCl: replacement, fixed: true}])
		if (!entries[0].replaced) {
			throw new Error(`Scheduling CL ${this.cls[0]} again should replace its shelf: ${JSON.stringify(entries)}`)
		}
		await this.edgeOp('Release', 'Main', 'retry')
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkContent([['b.txt', lines({1: '1C', 7: '7M'})], ['c.txt', lines({2: '2C'})]])
		await this.checkScheduled('')
		await this.checkShelf(replacement, false)
		// the merge of C1 is the replacement shelf, not a plain integrate
		const c1Merge = (await this.getClient('Main').changes(2)).find(change => change.description.indexOf(`#ROBOMERGE-SOURCE: CL ${this.cls[0]} in`) >= 0)
		if (!c1Merge || c1Merge.description.indexOf('#ROBOMERGE-FIXED by ART') < 0) {
			throw new Error(`The merge of CL ${this.cls[0]} should be from the replacement shelf: ${c1Merge && c1Merge.description}`)
		}
	}
}

// A temporary gate at G2 holds G3 and G4 scheduled. G3 is unscheduled and merges as usual once the gate
// goes. G4's shelf leaves out one of its files, so the edge blocks on it; skipping G4 drops its shelf.
// Entries that can't be scheduled are refused at once.
export class ScheduledShelfGateAndSkip extends ScheduledShelvesTestBase {
	protected readonly files = ['g1.txt', 'g2.txt', 'g3.txt', 'g4.txt', 'g5.txt']
	private cls: number[] = []
	private shelves: number[] = []

	async run() {
		await this.startBatch()
		const release = this.getClient('Release')
		for (const n of [1, 2, 3]) {
			this.cls.push(await this.submitToRelease(`g${n}.txt`, lines({[n]: 'G'}), `Change G${n}`))
		}
		await P4Util.editFile(release, 'g4.txt', lines({4: 'G'}))
		await P4Util.editFile(release, 'g5.txt', lines({5: 'G'}))
		this.cls.push(await P4Util.submit(release, 'Change G4'))
		for (const n of [1, 2, 3, 4]) {
			this.shelves.push(await this.prepareShelf(this.cls[n - 1], `g${n}.txt`))
		}

		await this.expectRefusals()
		await this.expectScheduled(this.cls.map((cl, index) => ({cl, shelfCl: this.shelves[index]})))
		await this.edgeOp('Release', 'Main', 'set_temp_gate', `?cl=${this.cls[1]}&reason=batch`)
		await this.unpauseEdge('Release', 'Main')
	}

	private async expectRefusals() {
		const art = this.getClient('Main', 'testuser2')
		const empty = await art.newChange('Nothing shelved')
		const release = this.getClient('Release')
		const outside = await release.newChange('Shelved in Release')
		await release.edit('g1.txt', ['-c', outside.toString()])
		await release.shelve(outside)
		await release.revert(outside)

		const lastCl = (await this.getEdgeState('Release', 'Main')).getLastCL()
		const result = await this.performScheduleShelvesRequest('Release', 'Main', [
			{cl: lastCl, shelfCl: this.shelves[0]},
			{cl: this.cls[0], shelfCl: 99999999},
			{cl: this.cls[1], shelfCl: empty},
			{cl: this.cls[2], shelfCl: outside},
			{cl: this.cls[3], shelfCl: this.shelves[3]}
		], 'ART')
		// each entry stands on its own: the last one is scheduled
		const expected = [/not ahead/, /does not exist/, /no shelved files/, /outside/, null]
		if (result.statusCode !== 200 || !result.entries || result.entries.some((entry, index) =>
			expected[index] ? entry.scheduled || !expected[index]!.test(entry.message || '') : !entry.scheduled)) {
			throw new Error(`schedule_shelves should refuse the first four entries and schedule the last: ${result.statusCode} ${JSON.stringify(result.entries)}`)
		}
		await this.checkScheduled(`${this.cls[3]}:scheduled`)

		const noEdge = await this.performScheduleShelvesRequest('Release', 'Nowhere', [{cl: this.cls[0], shelfCl: this.shelves[0]}], 'ART')
		if (noEdge.statusCode !== 400) {
			throw new Error(`schedule_shelves to an edge that doesn't exist should be refused, got ${noEdge.statusCode} "${noEdge.message}"`)
		}
	}

	async verify() {
		const [g3, g4] = this.cls.slice(2)
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		await Promise.all([
			this.checkHeadRevision('Main', 'g1.txt', 2),
			this.checkHeadRevision('Main', 'g2.txt', 2),
			this.checkHeadRevision('Main', 'g3.txt', 1)
		])
		await this.checkScheduled(`${g3}:scheduled,${g4}:scheduled`)
		// G1 and G2 merged from their shelves, and the last CL moved to the gate
		await this.checkShelf(this.shelves[0], false)
		await this.checkShelf(this.shelves[1], false)
		// a clean scheduled shelf still says who scheduled it
		const g1Merge = (await this.getClient('Main').changes(2)).find(change => change.description.indexOf(`#ROBOMERGE-SOURCE: CL ${this.cls[0]} in`) >= 0)
		if (!g1Merge || g1Merge.description.indexOf('#ROBOMERGE-CONFLICT scheduled by ART') < 0) {
			throw new Error(`G1's merge should say it was scheduled by ART: ${g1Merge && g1Merge.description}`)
		}
		const atGate = (await this.getEdgeState('Release', 'Main')).getLastCL()
		if (atGate !== this.cls[1]) {
			throw new Error(`The edge's last CL should be ${this.cls[1]} at the gate, is ${atGate}`)
		}

		const unscheduled = await this.performUnscheduleShelvesRequest('Release', 'Main', [g3])
		if (unscheduled.statusCode !== 200 || JSON.stringify(unscheduled.cls) !== JSON.stringify([g3])) {
			throw new Error(`unschedule_shelves should drop CL ${g3}: ${unscheduled.statusCode} "${unscheduled.message}"`)
		}
		await this.checkScheduled(`${g4}:scheduled`)

		await this.edgeOp('Release', 'Main', 'remove_temp_gate', '?reason=batch')
		// the gate opens on the edge's next tick: G3 merges, then G4 blocks
		await this.waitForHeadRevision('Main', 'g3.txt', 2)
		await this.waitForRobomergeIdle()
		await this.ensureBlocked('Release', 'Main')
		const edge = await this.getEdgeState('Release', 'Main')
		if (!edge.conflict || edge.conflict.change !== g4 || edge.getBlockageKind() !== 'Integration error'
			|| !/does not integrate all of CL/.test(edge.getBlockageMessage() || '')) {
			throw new Error(`The edge should be blocked on CL ${g4}, whose shelf leaves out g5.txt: ${JSON.stringify(edge.conflict)} ${edge.getBlockageMessage()}`)
		}
		await this.checkScheduled(`${g4}:refused`)
		// G3 merged as usual, not from its shelf
		await this.checkShelf(this.shelves[2], true)

		await this.skip('Release', 'Main', 'notrelevant')
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkScheduled('')
		await this.checkHeadRevision('Main', 'g4.txt', 1)
	}
}

// testuser1 holds x.uasset locked in Main when the edge reaches L, whose scheduled shelf edits it: the edge
// blocks on an exclusive check-out as for any merge, and the shelf isn't marked refused
export class ScheduledShelfLockedFile extends ScheduledShelvesTestBase {
	protected readonly files = ['x.uasset']
	protected cl = 0
	protected shelfCl = 0

	async run() {
		await this.startBatch()
		this.cl = await this.submitToRelease('x.uasset', lines({1: 'L'}), 'Change L')
		this.shelfCl = await this.prepareShelf(this.cl, 'x.uasset')
		await this.expectScheduled([{cl: this.cl, shelfCl: this.shelfCl}])
		await this.getClient('Main').edit('x.uasset')
		await this.unpauseEdge('Release', 'Main')
	}

	async verify() {
		await this.waitForRobomergeIdle()
		await this.ensureBlocked('Release', 'Main')
		const edge = await this.getEdgeState('Release', 'Main')
		if (!edge.conflict || edge.conflict.change !== this.cl || edge.getBlockageKind() !== 'Exclusive check-out') {
			throw new Error(`The edge should be blocked on CL ${this.cl} by an exclusive check-out: ${JSON.stringify(edge.conflict)} ${edge.getBlockageMessage()}`)
		}
		await this.checkScheduled(`${this.cl}:scheduled`)
		await this.checkHeadRevision('Main', 'x.uasset', 1)
		await this.checkShelf(this.shelfCl, true)
	}
}

// With autoUnlockExclusiveCheckouts on, RoboMerge breaks the lock and takes the shelf in the same tick
export class ScheduledShelfLockedFileAutoUnlock extends ScheduledShelfLockedFile {
	async verify() {
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkHeadRevision('Main', 'x.uasset', 2)
		await this.checkScheduled('')
		await this.checkShelf(this.shelfCl, false)
		await retryWithBackoff(`no unlock reply in the CL ${this.cl} blockage thread`, async () => {
			const messages = await this.getSlackThreadMessages(this.cl, 'Main')
			return messages.some(message => message.indexOf('RoboMerge has unlocked the following files') >= 0) || null
		})
	}

	getBranches() {
		const [main, release] = super.getBranches()
		return [main, Object.assign(release, {autoUnlockExclusiveCheckouts: true})]
	}
}

// ART deletes V's shelf after scheduling it: the edge drops the entry and merges V as usual
export class ScheduledShelfGone extends ScheduledShelvesTestBase {
	protected readonly files = ['v.txt']
	private cl = 0

	async run() {
		await this.startBatch()
		this.cl = await this.submitToRelease('v.txt', lines({1: 'V'}), 'Change V')
		const shelfCl = await this.prepareShelf(this.cl, 'v.txt')
		await this.expectScheduled([{cl: this.cl, shelfCl, fixed: true}])
		await this.getClient('Main', 'testuser2').deleteShelved(shelfCl)
		await this.unpauseEdge('Release', 'Main')
	}

	async verify() {
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkContent([['v.txt', lines({1: 'V'})]])
		await this.checkScheduled('')
		const merge = (await this.p4.latestChange(this.getStreamPath('Main'))).description
		if (merge.indexOf(`#ROBOMERGE-SOURCE: CL ${this.cl} in`) < 0 || merge.indexOf('#ROBOMERGE-FIXED') >= 0) {
			throw new Error(`CL ${this.cl} should have merged as usual, without its shelf:\n${merge}`)
		}
	}
}

// M edits m.txt and moves it to n.txt. ART's shelf has the move as a plain delete and add, so the edge
// refuses it, after unshelving wrote n.txt to RoboMerge's workspace. Unscheduled and retried, M merges
// as usual: the refusal's revert removed n.txt, which the resolve of the move writes.
export class ScheduledShelfSplitMove extends ScheduledShelvesTestBase {
	protected readonly files = ['m.txt']
	private cl = 0

	async run() {
		await this.startBatch()
		const release = this.getClient('Release')
		await release.edit('m.txt')
		await System.writeFile(Path.join(release.root, 'm.txt'), lines({1: 'M'}))
		await release.move('m.txt', 'n.txt')
		this.cl = await P4Util.submit(release, 'Change M')

		const art = this.getClient('Main', 'testuser2')
		await art.sync()
		await art.delete('m.txt')
		await System.writeFile(Path.join(art.root, 'n.txt'), lines({1: 'M'}))
		await art.add('n.txt')
		const shelfCl = await art.newChange(`ART's merge of CL ${this.cl}`)
		await art.shelve(shelfCl)
		await art.revert(shelfCl)

		await this.expectScheduled([{cl: this.cl, shelfCl, fixed: true}])
		await this.unpauseEdge('Release', 'Main')
	}

	async verify() {
		await this.waitForRobomergeIdle()
		await this.ensureBlocked('Release', 'Main')
		const edge = await this.getEdgeState('Release', 'Main')
		if (!edge.conflict || edge.conflict.change !== this.cl || edge.getBlockageKind() !== 'Integration error') {
			throw new Error(`The edge should be blocked on CL ${this.cl} by its refused shelf: ${JSON.stringify(edge.conflict)} ${edge.getBlockageMessage()}`)
		}
		await this.checkScheduled(`${this.cl}:refused`)

		await this.performUnscheduleShelvesRequest('Release', 'Main', [this.cl])
		await this.edgeOp('Release', 'Main', 'retry')
		await this.waitForRobomergeIdle()
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkContent([['n.txt', lines({1: 'M'})]])
		await this.checkHeadRevision('Main', 'm.txt', 2)
		await this.checkScheduled('')
		const merge = (await this.p4.latestChange(this.getStreamPath('Main'))).description
		if (merge.indexOf(`#ROBOMERGE-SOURCE: CL ${this.cl} in`) < 0 || merge.indexOf('#ROBOMERGE-FIXED') >= 0) {
			throw new Error(`CL ${this.cl} should have merged as usual, without its shelf:\n${merge}`)
		}
	}
}
