// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, RobomergeBranchSpec, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev', streamType: 'development', parent: 'Main'}
]

const entry = (name: string) => `\t\t{\n\t\t\t"Name": "${name}",\n\t\t\t"Enabled": true\n\t\t}`
const keys = (...names: string[]) => `{\n${names.map(name => `\t"${name}": 1`).join(',\n')}\n}\n`
const descriptor = (...plugins: string[]) => `{\n\t"FileVersion": 3,\n\t"Plugins": [\n${plugins.map(entry).join(',\n')}\n\t]\n}\n`

abstract class JsonMergeCheckTestBase extends FunctionalTest {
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

	// base in Main, branched to Dev, then Dev's edit
	protected fileName = 'Game.uproject'

	protected async populate(base: string, dev: string) {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)
		const main = this.getClient('Main')
		await Promise.all([P4Util.addFile(main, this.fileName, base), P4Util.addFile(main, 'notes.txt', 'one\n')])
		await main.submit('Adding initial files')
		await this.p4.populate(this.getStreamPath('Dev'), 'Initial branch of files from Main')
		const devClient = this.getClient('Dev')
		await devClient.sync()
		await P4Util.editFile(devClient, this.fileName, dev)
		await devClient.submit('Edit in Dev')
	}

	protected async mainEdit(content: string) {
		const main = this.getClient('Main')
		await Promise.all([P4Util.editFile(main, this.fileName, content), P4Util.editFile(main, 'notes.txt', 'one\ntwo\n')])
		await main.submit('Edit in Main')
	}

	protected async checkDevContent(expected: string) {
		const content = (await this.p4.printDepot(`${this.getStreamPath('Dev')}/${this.fileName}`)).replace(/\r\n/g, '\n')
		if (content !== expected) {
			throw new Error(`${this.fileName} in Dev is ${JSON.stringify(content)}, expected ${JSON.stringify(expected)}`)
		}
	}
}

// Both sides add the same plugin in different places: Perforce merges it cleanly, listing it twice, and the
// merge blocks as a conflict instead
export class DescriptorMergeCheckDuplicate extends JsonMergeCheckTestBase {
	async setup() {
		await this.populate(descriptor('A', 'B', 'C', 'D', 'E'), descriptor('A', 'X', 'B', 'C', 'D', 'E'))
	}

	async run() {
		await this.mainEdit(descriptor('A', 'B', 'C', 'D', 'X', 'E'))
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const state = await this.getEdgeState('Main', 'Dev')
		const message = state.getBlockageMessage() || ''
		if (state.getBlockageKind() !== 'Merge conflict' || !message.includes(`${this.getStreamPath('Main')}/Game.uproject`)) {
			throw new Error(`Expected a merge conflict in Game.uproject, got: ${message}`)
		}
		await Promise.all([
			this.checkDevContent(descriptor('A', 'X', 'B', 'C', 'D', 'E')),
			this.checkHeadRevision('Dev', 'Game.uproject', 2),
			this.checkHeadRevision('Dev', 'notes.txt', 1),
		])
	}
}

// Each side adds a different plugin: the merge is good and goes in
export class DescriptorMergeCheckGoodMerge extends JsonMergeCheckTestBase {
	async setup() {
		await this.populate(descriptor('A', 'B', 'C', 'D', 'E'), descriptor('A', 'X', 'B', 'C', 'D', 'E'))
	}

	async run() {
		await this.mainEdit(descriptor('A', 'B', 'C', 'D', 'Y', 'E'))
	}

	async verify() {
		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([
			this.checkDevContent(descriptor('A', 'X', 'B', 'C', 'D', 'Y', 'E')),
			this.checkHeadRevision('Dev', 'notes.txt', 2),
		])
	}
}

// Dev already lists a plugin twice: a merge that keeps it is not blocked for it
export class DescriptorMergeCheckInherited extends JsonMergeCheckTestBase {
	async setup() {
		await this.populate(descriptor('A', 'B', 'C', 'D', 'E'), descriptor('A', 'A', 'B', 'C', 'D', 'E'))
	}

	async run() {
		await this.mainEdit(descriptor('A', 'B', 'C', 'D', 'Y', 'E'))
	}

	async verify() {
		await this.ensureNotBlocked('Main', 'Dev')
		await this.checkDevContent(descriptor('A', 'A', 'B', 'C', 'D', 'Y', 'E'))
	}
}

// Any JSON file: both sides add the same key in different places, so Perforce merges it cleanly with the key twice
export class JsonMergeCheckRepeatedKey extends JsonMergeCheckTestBase {
	protected fileName = 'Data.json'
	private readonly dev = keys('z', 'a', 'b', 'c')

	async setup() {
		await this.populate(keys('a', 'b', 'c'), this.dev)
	}

	async run() {
		await this.mainEdit(keys('a', 'b', 'z', 'c'))
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const state = await this.getEdgeState('Main', 'Dev')
		const message = state.getBlockageMessage() || ''
		if (state.getBlockageKind() !== 'Merge conflict' || !message.includes(`${this.getStreamPath('Main')}/Data.json`)) {
			throw new Error(`Expected a merge conflict in Data.json, got: ${message}`)
		}
		await Promise.all([this.checkDevContent(this.dev), this.checkHeadRevision('Dev', 'notes.txt', 1)])
	}
}
