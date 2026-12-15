// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Client, P4Util, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev-Perkin', streamType: 'development', parent: 'Main'},
	{name: 'Dev-Posie', streamType: 'development', parent: 'Main'},
	{name: 'Dev-Pootle', streamType: 'development', parent: 'Main'}
]

// A requester who isn't a Perforce user (an agent's gateway identity, here a #ROBOMERGE-OWNER tag)
// and names no workspace gets no shelf, on a commit-pinned target and on an edge-pinned one, and
// the bot carries on merging (2026-11: handing the shelf to such a name crashed the node).
export class ShelfOwnerNotAUser extends FunctionalTest {
	getEdgePinnedStreams() { return ['Dev-Posie'] }

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		this.mainClient = this.getClient('Main')
		await P4Util.addFileAndSubmit(this.mainClient, 'perkin.txt', 'Initial content')
		await P4Util.addFileAndSubmit(this.mainClient, 'posie.txt', 'Initial content')

		await this.populateStreams(streams.slice(1))
	}

	async run() {
		const ownerTag = 'Edited by an agent\n#ROBOMERGE-OWNER: notap4user'
		await P4Util.editFileAndSubmit(this.mainClient, 'perkin.txt', 'Main edit', `~${this.fullBranchName('Dev-Perkin')}`, ownerTag)
		await P4Util.editFileAndSubmit(this.mainClient, 'posie.txt', 'Main edit', `~${this.fullBranchName('Dev-Posie')}`, ownerTag)
	}

	async verify() {
		await this.waitForRobomergeIdle()

		// no shelf anywhere on either target: not the author's, and none left behind by robomerge
		for (const stream of ['Dev-Perkin', 'Dev-Posie']) {
			const pending = await this.getClient(stream).changes(1, true)
			if (pending.length !== 0) {
				throw new Error(`Expected no shelf on ${stream}, but CL ${pending[0].change} is ${pending[0].user}'s in ${pending[0].client}`)
			}
		}

		// both changes merged everywhere else, so the bot didn't fall over
		await Promise.all([
			this.checkHeadRevision('Dev-Perkin', 'perkin.txt', 1),
			this.checkHeadRevision('Dev-Perkin', 'posie.txt', 2),
			this.checkHeadRevision('Dev-Posie', 'perkin.txt', 2),
			this.checkHeadRevision('Dev-Posie', 'posie.txt', 1),
			this.checkHeadRevision('Dev-Pootle', 'perkin.txt', 2),
			this.checkHeadRevision('Dev-Pootle', 'posie.txt', 2)
		])
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-Perkin', 'Dev-Posie', 'Dev-Pootle']),
			this.makeForceAllBranchDef('Dev-Perkin', []),
			this.makeForceAllBranchDef('Dev-Posie', []),
			this.makeForceAllBranchDef('Dev-Pootle', [])
		]
	}

	private mainClient!: P4Client
}
