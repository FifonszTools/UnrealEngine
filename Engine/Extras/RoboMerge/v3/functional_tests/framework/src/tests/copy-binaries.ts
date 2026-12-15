// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { BranchSpecDefinition, EdgeProperties, FunctionalTest, P4Util, RobomergeBranchSpec, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev', streamType: 'development', parent: 'Main'}
]

const TEXT_BASE = 'one\ntwo\nthree\nfour\nfive\n'

abstract class CopyBinariesTestBase extends FunctionalTest {
	getBranches(): RobomergeBranchSpec[] {
		return [{
			streamDepot: this.testName,
			name: this.fullBranchName('Main'),
			streamName: 'Main',
			flowsTo: [this.fullBranchName('Dev')],
			forceAll: true
		}, {
			streamDepot: this.testName,
			name: this.fullBranchName('Dev'),
			streamName: 'Dev',
			flowsTo: []
		}]
	}

	protected async populate(files: [string, string, boolean][], devEdits: [string, string][]) {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)
		const main = this.getClient('Main')
		await Promise.all(files.map(([name, content, binary]) => P4Util.addFile(main, name, content, binary)))
		await main.submit('Adding initial files')
		await this.p4.populate(this.getStreamPath('Dev'), 'Initial branch of files from Main')

		const dev = this.getClient('Dev')
		await dev.sync()
		if (devEdits.length > 0) {
			await Promise.all(devEdits.map(([name, content]) => P4Util.editFile(dev, name, content)))
			await dev.submit('Edits in Dev')
		}
	}

	protected async checkContent(file: string, expected: string) {
		const content = (await this.p4.printDepot(`${this.getStreamPath('Dev')}/${file}`)).replace(/\r\n/g, '\n')
		if (content !== expected) {
			throw new Error(`${file} in Dev is ${JSON.stringify(content)}, expected ${JSON.stringify(expected)}`)
		}
	}

	// A binary conflict is listed by the merge itself, naming the file in Dev, when the binaries are left out of it
	protected async checkLeftOut(file: string) {
		const message = (await this.getEdgeState('Main', 'Dev')).getBlockageMessage() || ''
		if (!message.includes(`${this.getStreamPath('Dev')}/${file}`)) {
			throw new Error(`Expected the blockage to list ${file} in Dev as left out of the merge: ${message}`)
		}
	}

	// Actions of the files in Dev's latest change
	protected async lastDevActions() {
		const change = await this.p4.latestChange(this.getStreamPath('Dev'))
		const entries = await this.p4.describe(change.change) as any[]
		return new Map(entries.map(entry => [entry.depotFile.split('/').pop() as string, entry.action as string]))
	}
}

// A clean binary in one change with a text merge, an add, a delete, a move and a binary both sides changed the
// same way: the clean binary is copied and the rest integrates
export class CopyBinariesMixedChange extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['clean.uasset', 'clean base', true],
			['same.uasset', 'same base', true],
			['deleted.uasset', 'deleted base', true],
			['moved.uasset', 'moved base', true],
			['merged.txt', TEXT_BASE, false],
		], [
			['same.uasset', 'same change'],
			['merged.txt', TEXT_BASE.replace('one', 'one in Dev')],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'clean.uasset', 'clean in Main'),
			P4Util.editFile(main, 'same.uasset', 'same change'),
			P4Util.editFile(main, 'merged.txt', TEXT_BASE.replace('five', 'five in Main')),
			P4Util.addFile(main, 'added.uasset', 'added in Main', true),
			main.delete('deleted.uasset'),
		])
		await main.edit('moved.uasset')
		await main.move('moved.uasset', 'moved2.uasset')
		await main.submit('Binaries, text, add, delete and move')
	}

	async verify() {
		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([
			this.checkContent('clean.uasset', 'clean in Main'),
			this.checkContent('same.uasset', 'same change'),
			this.checkContent('added.uasset', 'added in Main'),
			this.checkContent('moved2.uasset', 'moved base'),
			this.checkContent('merged.txt', TEXT_BASE.replace('one', 'one in Dev').replace('five', 'five in Main')),
			this.checkHeadRevision('Dev', 'clean.uasset', 2),
		])
		const actions = await this.lastDevActions()
		const expected: [string, string][] = [['clean.uasset', 'integrate'], ['same.uasset', 'integrate'], ['merged.txt', 'integrate'],
			['added.uasset', 'branch'], ['deleted.uasset', 'delete'], ['moved.uasset', 'move/delete'], ['moved2.uasset', 'move/add']]
		for (const [file, action] of expected) {
			if (actions.get(file) !== action) {
				throw new Error(`${file}: expected ${action} in Dev's merge, got ${actions.get(file)} (${JSON.stringify([...actions])})`)
			}
		}
	}
}

// A conflicting binary blocks with its content in Dev untouched, beside a clean binary and a clean text merge.
// The stomp then takes Main's content for it.
export class CopyBinariesConflictStomp extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
			['clean.uasset', 'clean base', true],
			['merged.txt', TEXT_BASE, false],
		], [
			['conflict.uasset', 'conflict in Dev'],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'clean.uasset', 'clean in Main'),
			P4Util.editFile(main, 'merged.txt', TEXT_BASE.replace('five', 'five in Main')),
		])
		await main.submit('Conflicting binary, clean binary and text')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		await Promise.all([
			this.checkLeftOut('conflict.uasset'),
			this.checkContent('conflict.uasset', 'conflict in Dev'),
			this.checkHeadRevision('Dev', 'conflict.uasset', 2),
			this.checkHeadRevision('Dev', 'clean.uasset', 1),
		])

		// a retry blocks on the same conflict
		const blocked = (await this.getEdgeState('Main', 'Dev')).conflict!.change
		await this.edgeOp('Main', 'Dev', 'retry')
		await this.waitForRobomergeIdle()
		await this.ensureBlocked('Main', 'Dev')
		const retried = await this.getEdgeState('Main', 'Dev')
		if (retried.conflict!.change !== blocked || retried.getBlockageKind() !== 'Merge conflict') {
			throw new Error(`Expected the retry to block on CL ${blocked} again: ${JSON.stringify(retried.conflict)} ${retried.getBlockageMessage()}`)
		}
		await this.checkLeftOut('conflict.uasset')

		const result = await this.verifyAndPerformStomp('Main', 'Dev')
		const files = result.verify.files as {targetFileName: string, resolved: boolean}[]
		const resolved = new Map(files.map(file => [file.targetFileName.split('/').pop(), file.resolved]))
		if (resolved.get('conflict.uasset') !== false || resolved.get('clean.uasset') !== true || resolved.get('merged.txt') !== true) {
			throw new Error(`Stomp verify returned unexpected files: ${JSON.stringify(files)}`)
		}

		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([
			this.checkContent('conflict.uasset', 'conflict in Main'),
			this.checkContent('clean.uasset', 'clean in Main'),
			this.checkContent('merged.txt', TEXT_BASE.replace('five', 'five in Main')),
		])
	}
}

// A change of binaries only, one conflicting: nothing is opened until the stomp copies both
export class CopyBinariesOnlyBinaries extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
			['clean.uasset', 'clean base', true],
		], [
			['conflict.uasset', 'conflict in Dev'],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'clean.uasset', 'clean in Main'),
		])
		await main.submit('Conflicting binary and clean binary')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		await Promise.all([
			this.checkLeftOut('conflict.uasset'),
			this.checkContent('conflict.uasset', 'conflict in Dev'),
			this.checkHeadRevision('Dev', 'clean.uasset', 1),
		])

		const result = await this.verifyAndPerformStomp('Main', 'Dev')
		const files = result.verify.files as {targetFileName: string, resolved: boolean}[]
		const resolved = new Map(files.map(file => [file.targetFileName.split('/').pop(), file.resolved]))
		if (resolved.get('conflict.uasset') !== false || resolved.get('clean.uasset') !== true) {
			throw new Error(`Stomp verify returned unexpected files: ${JSON.stringify(files)}`)
		}

		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([
			this.checkContent('conflict.uasset', 'conflict in Main'),
			this.checkContent('clean.uasset', 'clean in Main'),
		])
	}
}

// A shelf asked for on a binary conflict holds the target's content
export class CopyBinariesConflictShelf extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
		], [
			['conflict.uasset', 'conflict in Dev'],
		])
	}

	async run() {
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'conflict.uasset', 'conflict in Main')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const shelfCl = await this.createShelf('Main', 'Dev')
		const shelved = await this.p4.printDepot(`${this.getStreamPath('Dev')}/conflict.uasset@=${shelfCl}`)
		if (shelved !== 'conflict in Dev') {
			throw new Error(`Shelf ${shelfCl} holds ${JSON.stringify(shelved)} for the conflicting binary, expected Dev's content`)
		}
		await this.checkContent('conflict.uasset', 'conflict in Dev')
	}
}

// A source revision made before RoboMerge watched the branch was never merged, and Dev got the same bytes by hand.
// The next change copies: copy credits the skipped revision too, where integrate credits only the change.
export class CopyBinariesCredit extends CopyBinariesTestBase {
	async setup() {
		await this.populate([['credit.uasset', 'credit base', true]], [['credit.uasset', 'credit skipped']])
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'credit.uasset', 'credit skipped')
	}

	async run() {
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'credit.uasset', 'credit in Main')
	}

	async verify() {
		await this.ensureNotBlocked('Main', 'Dev')
		await this.checkContent('credit.uasset', 'credit in Main')
		const records = await this.p4.integrated(`${this.getStreamPath('Dev')}/credit.uasset`)
		const merge = records.find(rec => rec.how === 'copy from' && rec.endFromRev === '#3')
		if (!merge || merge.startFromRev !== '#1') {
			throw new Error(`Expected the merge to be copied, crediting Main #2 and #3: ${JSON.stringify(records)}`)
		}
	}
}

// On an edge needing approval the copied binary is shelved with nothing in the workspace, then approved and submitted
export class CopyBinariesApproval extends CopyBinariesTestBase {
	async setup() {
		await this.populate([['clean.uasset', 'clean base', true]], [])
	}

	async run() {
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'clean.uasset', 'clean in Main')
	}

	getEdges(): EdgeProperties[] {
		return [{ from: this.fullBranchName('Main'), to: this.fullBranchName('Dev'),
			approval: { description: 'needs approval', channelId: 'abc123', block: true, approverFilter: { name: 'usertags', parameters: ['fte'] } } }]
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const kind = (await this.getEdgeState('Main', 'Dev')).getBlockageKind()
		if (kind !== 'Approval required') {
			throw new Error(`Expected the merge to be shelved for approval, blocked with: ${kind}`)
		}
		await this.checkHeadRevision('Dev', 'clean.uasset', 1)

		await this.verifyAndPerformApprove('Main', 'Dev')
		await this.ensureNotBlocked('Main', 'Dev')
		await this.checkContent('clean.uasset', 'clean in Main')
	}
}

// Two changes to a binary waiting on a paused edge: each merge copies the source as of its own change, not head
export class CopyBinariesLaterSourceRevision extends CopyBinariesTestBase {
	async setup() {
		await this.populate([['later.uasset', 'later base', true]], [])
	}

	async run() {
		await this.pauseEdge('Main', 'Dev', 'holding two changes')
		const main = this.getClient('Main')
		await P4Util.editFileAndSubmit(main, 'later.uasset', 'later first')
		await P4Util.editFileAndSubmit(main, 'later.uasset', 'later second')
		await this.unpauseEdge('Main', 'Dev')
	}

	async verify() {
		await this.ensureNotBlocked('Main', 'Dev')
		const dev = `${this.getStreamPath('Dev')}/later.uasset`
		const [first, second] = await Promise.all([this.p4.printDepot(`${dev}#2`), this.p4.printDepot(`${dev}#3`)])
		if (first !== 'later first' || second !== 'later second') {
			throw new Error(`Expected Dev #2 and #3 to be each change's content, got ${JSON.stringify([first, second])}`)
		}
		const copies = (await this.p4.integrated(dev)).filter(rec => rec.how === 'copy from').map(rec => rec.endFromRev)
		if (!copies.includes('#2') || !copies.includes('#3')) {
			throw new Error(`Expected both merges to be copied, got copies of ${JSON.stringify(copies)}`)
		}
	}
}

// A binary merged against a branchspec's direction (copy -b with -r) is copied: the credit covers the skipped revision
export class CopyBinariesReverseBranchspec extends CopyBinariesTestBase {
	private get specName() {
		return this.testName + '_Main_to_Dev'
	}

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)
		await this.p4.branch(this.branchSpec(this.specName, `${this.getStreamPath('Main')}/... ${this.getStreamPath('Dev')}/...`))
		const main = this.getClient('Main')
		await P4Util.addFileAndSubmit(main, 'reverse.uasset', 'reverse base', true)
		await this.p4.populate(this.getStreamPath('Dev'), 'Initial branch of files from Main')

		// never merged: made before RoboMerge watched the branch, and Main given the same bytes by hand
		const dev = this.getClient('Dev')
		await dev.sync()
		await P4Util.editFileAndSubmit(dev, 'reverse.uasset', 'reverse skipped')
		await P4Util.editFileAndSubmit(main, 'reverse.uasset', 'reverse skipped')
	}

	async run() {
		await P4Util.editFileAndSubmit(this.getClient('Dev'), 'reverse.uasset', 'reverse in Dev')
	}

	getBranches(): RobomergeBranchSpec[] {
		return [{
			streamDepot: this.testName,
			name: this.fullBranchName('Main'),
			streamName: 'Main',
			flowsTo: []
		}, {
			streamDepot: this.testName,
			name: this.fullBranchName('Dev'),
			streamName: 'Dev',
			flowsTo: [this.fullBranchName('Main')],
			forceAll: true
		}]
	}

	getBranchspecs(): BranchSpecDefinition[] {
		return [{ name: this.specName, from: this.fullBranchName('Main'), to: this.fullBranchName('Dev') }]
	}

	async verify() {
		await this.ensureNotBlocked('Dev', 'Main')
		const target = `${this.getStreamPath('Main')}/reverse.uasset`
		const content = await this.p4.printDepot(target)
		if (content !== 'reverse in Dev') {
			throw new Error(`Main has ${JSON.stringify(content)}, expected Dev's content`)
		}
		const records = await this.p4.integrated(target)
		const merge = records.find(rec => rec.how === 'copy from' && rec.endFromRev === '#3')
		if (!merge || merge.startFromRev !== '#1') {
			throw new Error(`Expected the merge to be copied, crediting Dev #2 and #3: ${JSON.stringify(records)}`)
		}
	}
}

// A binary conflict beside a move, an add and a delete: those integrate, and the stomp copies the binary in with them
export class CopyBinariesConflictMove extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
			['moved.txt', TEXT_BASE, false],
			['deleted.txt', TEXT_BASE, false],
		], [
			['conflict.uasset', 'conflict in Dev'],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.addFile(main, 'added.txt', TEXT_BASE),
			main.delete('deleted.txt'),
		])
		await main.edit('moved.txt')
		await main.move('moved.txt', 'moved2.txt')
		await main.submit('Conflicting binary, move, add and delete')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		await Promise.all([
			this.checkLeftOut('conflict.uasset'),
			this.checkContent('conflict.uasset', 'conflict in Dev'),
			this.checkHeadRevision('Dev', 'moved.txt', 1),
		])

		await this.verifyAndPerformStomp('Main', 'Dev')
		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([
			this.checkContent('conflict.uasset', 'conflict in Main'),
			this.checkContent('moved2.txt', TEXT_BASE),
			this.checkContent('added.txt', TEXT_BASE),
		])
		const actions = await this.lastDevActions()
		const expected: [string, string][] = [['conflict.uasset', 'integrate'], ['added.txt', 'branch'], ['deleted.txt', 'delete'],
			['moved.txt', 'move/delete'], ['moved2.txt', 'move/add']]
		for (const [file, action] of expected) {
			if (actions.get(file) !== action) {
				throw new Error(`${file}: expected ${action} in Dev's merge, got ${actions.get(file)} (${JSON.stringify([...actions])})`)
			}
		}
	}
}

// A binary conflict beside a text conflict: both are listed, and the text conflict can't be stomped
export class CopyBinariesConflictTextConflict extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
			['conflict.txt', TEXT_BASE, false],
		], [
			['conflict.uasset', 'conflict in Dev'],
			['conflict.txt', TEXT_BASE.replace('three', 'three in Dev')],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'conflict.txt', TEXT_BASE.replace('three', 'three in Main')),
		])
		await main.submit('Conflicting binary and text')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		await this.checkLeftOut('conflict.uasset')
		const message = (await this.getEdgeState('Main', 'Dev')).getBlockageMessage() || ''
		if (!message.includes('conflict.txt')) {
			throw new Error(`Expected the blockage to list the text conflict too: ${message}`)
		}

		const verify = await this.verifyStompRequest('Main', 'Dev', await this.getEdgeState('Main', 'Dev'))
		if (verify.requestResult === 'Valid' || verify.remainingAllBinary !== false) {
			throw new Error(`Expected stomp verify to refuse the text conflict: ${JSON.stringify(verify)}`)
		}
	}
}

// A conflicting binary opened exclusively in Dev blocks as an exclusive check-out, as integrating it does
export class CopyBinariesConflictLocked extends CopyBinariesTestBase {
	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])
		const main = this.getClient('Main')
		await P4Util.addFile(main, 'conflict.uasset', 'conflict base', true)
		await P4Util.addFile(main, 'merged.txt', TEXT_BASE)
		await main.submit('Adding initial files')
		await this.p4.populate(this.getStreamPath('Dev'), 'Initial branch of files from Main')

		const dev = this.getClient('Dev', 'testuser2')
		await dev.sync()
		await P4Util.editFileAndSubmit(dev, 'conflict.uasset', 'conflict in Dev')
		await dev.edit('conflict.uasset')
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'merged.txt', TEXT_BASE.replace('five', 'five in Main')),
		])
		await main.submit('Conflicting binary and text')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const kind = (await this.getEdgeState('Main', 'Dev')).getBlockageKind()
		if (kind !== 'Exclusive check-out') {
			throw new Error(`Expected an exclusive check-out blockage, got: ${kind}`)
		}
		await this.checkHeadRevision('Dev', 'merged.txt', 1)
	}
}

// With the all-or-nothing filter, a merge leaving out a conflicting binary isn't taken for a partial one,
// and the stomp submits it whole
export class CopyBinariesConflictAllOrNothing extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
			['merged.txt', TEXT_BASE, false],
		], [
			['conflict.uasset', 'conflict in Dev'],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'merged.txt', TEXT_BASE.replace('five', 'five in Main')),
		])
		await main.submit('Conflicting binary and text')
	}

	getEdges(): EdgeProperties[] {
		return [{ from: this.fullBranchName('Main'), to: this.fullBranchName('Dev'),
			changelistFilter: { name: 'allornothing', mode: 'AllowOrBlock', parameters: [] } }]
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		await this.checkLeftOut('conflict.uasset')
		const edge = await this.getEdgeState('Main', 'Dev')
		if (edge.getBlockageKind() !== 'Merge conflict' || (edge.getBlockageMessage() || '').includes('Partial merge')) {
			throw new Error(`Expected a merge conflict, not a partial merge: ${edge.getBlockageMessage()}`)
		}

		await this.verifyAndPerformStomp('Main', 'Dev')
		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([
			this.checkContent('conflict.uasset', 'conflict in Main'),
			this.checkContent('merged.txt', TEXT_BASE.replace('five', 'five in Main')),
		])
	}
}

// A binary that integrates beside a conflict, opened exclusively in Dev: p4 refuses it, so the change integrates
// as a whole and blocks as an exclusive check-out
export class CopyBinariesConflictLockedOther extends CopyBinariesTestBase {
	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])
		const main = this.getClient('Main')
		await P4Util.addFile(main, 'conflict.uasset', 'conflict base', true)
		await P4Util.addFile(main, 'same.uasset', 'same base', true)
		await main.submit('Adding initial files')
		await this.p4.populate(this.getStreamPath('Dev'), 'Initial branch of files from Main')

		const dev = this.getClient('Dev', 'testuser2')
		await dev.sync()
		await P4Util.editFile(dev, 'conflict.uasset', 'conflict in Dev')
		await P4Util.editFile(dev, 'same.uasset', 'same change')
		await dev.submit('Edits in Dev')
		await dev.edit('same.uasset')
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'same.uasset', 'same change'),
		])
		await main.submit('Conflicting binary and a binary both changed the same way')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const kind = (await this.getEdgeState('Main', 'Dev')).getBlockageKind()
		if (kind !== 'Exclusive check-out') {
			throw new Error(`Expected an exclusive check-out blockage, got: ${kind}`)
		}
		await this.checkContent('conflict.uasset', 'conflict in Dev')
	}
}

// A stomp on an edge needing approval shelves the merge for approval, with the binaries it copied
export class CopyBinariesConflictStompApproval extends CopyBinariesTestBase {
	async setup() {
		await this.populate([
			['conflict.uasset', 'conflict base', true],
			['merged.txt', TEXT_BASE, false],
		], [
			['conflict.uasset', 'conflict in Dev'],
		])
	}

	async run() {
		const main = this.getClient('Main')
		await Promise.all([
			P4Util.editFile(main, 'conflict.uasset', 'conflict in Main'),
			P4Util.editFile(main, 'merged.txt', TEXT_BASE.replace('five', 'five in Main')),
		])
		await main.submit('Conflicting binary and text')
	}

	getEdges(): EdgeProperties[] {
		return [{ from: this.fullBranchName('Main'), to: this.fullBranchName('Dev'),
			approval: { description: 'needs approval', channelId: 'abc123', block: true, approverFilter: { name: 'usertags', parameters: ['fte'] } } }]
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		await this.checkLeftOut('conflict.uasset')
		await this.verifyAndPerformStomp('Main', 'Dev')

		const shelves = await this.p4.shelvedChanges(this.getStreamPath('Dev'))
		if (shelves.length !== 1) {
			throw new Error(`Expected the stomp to shelve the merge for approval, found shelves ${JSON.stringify(shelves)}`)
		}
		const dev = this.getStreamPath('Dev')
		const [binary, text] = await Promise.all([
			this.p4.printDepot(`${dev}/conflict.uasset@=${shelves[0]}`),
			this.p4.printDepot(`${dev}/merged.txt@=${shelves[0]}`),
		])
		if (binary !== 'conflict in Main' || text.replace(/\r\n/g, '\n') !== TEXT_BASE.replace('five', 'five in Main')) {
			throw new Error(`Shelf ${shelves[0]} holds ${JSON.stringify([binary, text])}, expected Main's binary and the merged text`)
		}
		await this.checkContent('conflict.uasset', 'conflict in Dev')
	}
}
