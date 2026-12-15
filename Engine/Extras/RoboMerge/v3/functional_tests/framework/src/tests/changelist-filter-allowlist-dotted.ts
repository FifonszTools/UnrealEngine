// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { EdgeProperties, FunctionalTest, P4Util, RobomergeBranchSpec, Stream } from '../framework'


const streams: Stream[] = [
	{ name: 'Main', streamType: 'mainline' },
	{ name: 'Dev-Pootle', streamType: 'development', parent: 'Main' },
	{ name: 'Dev-Perkin', streamType: 'development', parent: 'Main' }
]

// Dotted section names. ini.parse nests them (config['Rel-1']['9']), and the allowlist filter
// used to look them up as config['Rel-1.9'], so branchmap validation failed and the bot did
// not start.
const ALLOWLIST_INI = [
	'[Rel-1.8]',
	'allowlist=testuser1',
	'',
	'[Rel-1.9]',
	'allowlist=testuser2',
	''
].join('\n')

// testuser2 submits to Main. Main->Dev-Pootle filters on [Rel-1.9] (testuser2 allowed),
// so the change integrates. Main->Dev-Perkin filters on [Rel-1.8] (testuser1 only), so it
// blocks: a sibling section with the same dotted prefix must not be read instead.
export class ChangelistFilterAllowlistDottedSection extends FunctionalTest {

	private get allowlistPath() {
		return `${this.getStreamPath('Main')}/allowlist.ini`
	}

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])

		const mainClient = this.getClient('Main')
		await P4Util.addFile(mainClient, 'allowlist.ini', ALLOWLIST_INI)
		await P4Util.addFile(mainClient, 'test.txt', 'Initial content')
		await P4Util.submit(mainClient, 'Initial files')

		const desc = 'Initial branch of files from Main'
		await Promise.all([
			this.p4.populate(this.getStreamPath('Dev-Pootle'), desc),
			this.p4.populate(this.getStreamPath('Dev-Perkin'), desc)
		])
		await this.getClient('Main', 'testuser2').sync()
	}

	async run() {
		await P4Util.editFileAndSubmit(this.getClient('Main', 'testuser2'), 'test.txt', 'Initial content\nSome more!')
	}

	async verify() {
		this.info('Ensuring a dotted allowlist section lets testuser2 into Dev-Pootle and the sibling section blocks Dev-Perkin')

		return Promise.all([
			this.checkHeadRevision('Main', 'test.txt', 2),
			this.checkHeadRevision('Dev-Pootle', 'test.txt', 2),
			this.checkHeadRevision('Dev-Perkin', 'test.txt', 1),
			this.ensureNotBlocked('Main', 'Dev-Pootle'),
			this.ensureBlocked('Main', 'Dev-Perkin')
		])
	}

	getBranches(): RobomergeBranchSpec[] {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-Pootle', 'Dev-Perkin']),
			this.makeForceAllBranchDef('Dev-Pootle', []),
			this.makeForceAllBranchDef('Dev-Perkin', [])
		]
	}

	getEdges(): EdgeProperties[] {
		const filterOn = (target: string, section: string): EdgeProperties => ({
			from: this.fullBranchName('Main'),
			to: this.fullBranchName(target),
			changelistFilter: {
				name: 'allowlist',
				mode: 'AllowOrBlock',
				parameters: [this.allowlistPath, section]
			}
		})
		return [filterOn('Dev-Pootle', 'Rel-1.9'), filterOn('Dev-Perkin', 'Rel-1.8')]
	}
}
