// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev-Reconsidered', streamType: 'development', parent: 'Main'},
	{name: 'Dev-Untouched', streamType: 'development', parent: 'Main'}
]

// A reconsider on one edge merges a #robomerge ignore change to that edge only
export class ReconsiderOverridesIgnore extends FunctionalTest {
	ignoredCl = -1

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		const mainClient = this.getClient('Main', 'testuser1')
		await P4Util.addFileAndSubmit(mainClient, 'test.txt', 'Initial content')

		const desc = 'Initial branch of files from Main'
		await Promise.all([
			this.p4.populate(this.getStreamPath('Dev-Reconsidered'), desc),
			this.p4.populate(this.getStreamPath('Dev-Untouched'), desc)
		])

		// submitted before RoboMerge starts, so only the reconsider processes it
		this.ignoredCl = await P4Util.editFileAndSubmit(mainClient, 'test.txt', 'Initial content\n\nIgnored addition', 'ignore')
	}

	run() {
		return this.reconsider('Main', this.ignoredCl, 'Dev-Reconsidered')
	}

	verify() {
		return Promise.all([
			this.ensureNotBlocked('Main'),
			this.checkHeadRevision('Dev-Reconsidered', 'test.txt', 2),
			this.checkHeadRevision('Dev-Untouched', 'test.txt', 1)
		])
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-Reconsidered', 'Dev-Untouched']),
			this.makeForceAllBranchDef('Dev-Reconsidered', []),
			this.makeForceAllBranchDef('Dev-Untouched', [])
		]
	}
}
