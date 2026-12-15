// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, retryWithBackoff, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev-Pootle', streamType: 'development', parent: 'Main'}
]

// A reconsider of a populate (here a PainlessPopulate part) is refused: nothing merges,
// the edge isn't blocked, and the requester is told why.
export class ReconsiderPopulateRefused extends FunctionalTest {
	private populateCl = -1

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		const mainClient = this.getClient('Main', 'testuser1')
		await P4Util.addFileAndSubmit(mainClient, 'test.txt', 'Initial content')
		await this.p4.populate(this.getStreamPath('Dev-Pootle'), 'Initial branch of files from Main')

		// submitted before RoboMerge picks up the bot, so only the reconsider could merge it
		await P4Util.editFile(mainClient, 'test.txt', 'Initial content\nMore')
		this.populateCl = await P4Util.submit(mainClient, 'Populate Main from Dev-Pootle at CL 1 (part 2/3)')
	}

	async run() {
		await this.reconsider('Main', this.populateCl)
	}

	async verify() {
		await Promise.all([
			this.checkHeadRevision('Dev-Pootle', 'test.txt', 1),
			this.ensureNotBlocked('Main', 'Dev-Pootle')
		])
		await retryWithBackoff(`no populate refusal DM to testuser1 about CL ${this.populateCl}`, async () => {
			const dms = await this.getSlackThreadMessages(this.populateCl, 'Main', 'testuser1@robomerge')
			return dms.some(dm => dm.indexOf('populates can') >= 0) || null
		})
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-Pootle']),
			this.makeForceAllBranchDef('Dev-Pootle', [])
		]
	}
}
