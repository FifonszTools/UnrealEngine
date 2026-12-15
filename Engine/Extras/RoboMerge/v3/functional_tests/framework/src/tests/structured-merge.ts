// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, RobomergeBranchSpec, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev', streamType: 'development', parent: 'Main'}
]

const ini = (...lines: string[]) => lines.join('\n') + '\n'
const entry = (name: string) => `\t\t{\n\t\t\t"Name": "${name}",\n\t\t\t"Enabled": true\n\t\t}`
const descriptor = (...plugins: string[]) => `{\n\t"FileVersion": 3,\n\t"Plugins": [\n${plugins.map(entry).join(',\n')}\n\t]\n}\n`

abstract class StructuredMergeTestBase extends FunctionalTest {
	protected abstract fileName: string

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

	// merged and submitted, with the file named in the description
	protected async checkMerged(expected: string) {
		await this.ensureNotBlocked('Main', 'Dev')
		await Promise.all([this.checkDevContent(expected), this.checkHeadRevision('Dev', 'notes.txt', 2)])
		const [merge] = await this.getClient('Dev').changes(1)
		if (!merge || !merge.description.includes(`#ROBOMERGE-CONFLICT merged by key: ${this.fileName}`)) {
			throw new Error(`Expected the merge's description to name ${this.fileName}, got: ${merge && merge.description}`)
		}
	}
}

// Both sides add a key at one place: Perforce conflicts, the keys merge
export class StructuredMergeIni extends StructuredMergeTestBase {
	protected fileName = 'Game.ini'

	async setup() {
		await this.populate(ini('[S]', 'A=1', 'B=2'), ini('[S]', 'A=1', 'Y=1', 'B=2'))
	}

	async run() {
		await this.mainEdit(ini('[S]', 'A=1', 'T=1', 'B=2'))
	}

	async verify() {
		await this.checkMerged(ini('[S]', 'A=1', 'T=1', 'Y=1', 'B=2'))
	}
}

// Both sides add a plugin at the end of the list: Perforce conflicts, the plugins merge
export class StructuredMergeDescriptor extends StructuredMergeTestBase {
	protected fileName = 'Game.uproject'

	async setup() {
		await this.populate(descriptor('A', 'B'), descriptor('A', 'B', 'Y'))
	}

	async run() {
		await this.mainEdit(descriptor('A', 'B', 'T'))
	}

	async verify() {
		await this.checkMerged(descriptor('A', 'B', 'T', 'Y'))
	}
}

// Both sides change one key: blocked as before
export class StructuredMergeSameKey extends StructuredMergeTestBase {
	protected fileName = 'Game.ini'

	async setup() {
		await this.populate(ini('[S]', 'A=1', 'B=2'), ini('[S]', 'A=6', 'B=2'))
	}

	async run() {
		await this.mainEdit(ini('[S]', 'A=5', 'B=2'))
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev')
		const state = await this.getEdgeState('Main', 'Dev')
		if (state.getBlockageKind() !== 'Merge conflict') {
			throw new Error(`Expected a merge conflict, got: ${state.getBlockageKind()}`)
		}
		await Promise.all([this.checkDevContent(ini('[S]', 'A=6', 'B=2')), this.checkHeadRevision('Dev', 'notes.txt', 1)])
	}
}
