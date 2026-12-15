// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { EdgeProperties, FunctionalTest, P4Util, retryWithBackoff, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev-Pootle', streamType: 'development', parent: 'Main'}
]

// Main->Dev-Pootle has an allowlist filter naming one user (testuser1 unless a test says otherwise).
// testuser2 authors the change under test; testuser1 is the dev-mode user who requests reconsiders.
abstract class ChangelistFilterRequesterBase extends FunctionalTest {
	protected authorCl = -1

	protected get allowlisted() {
		return 'testuser1'
	}

	protected get filterMode() {
		return 'AllowOrBlock'
	}

	private get allowlistPath() {
		return `${this.getStreamPath('Main')}/allowlist.ini`
	}

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])

		const mainClient = this.getClient('Main')
		await P4Util.addFile(mainClient, 'allowlist.ini', `[allowed]\nallowlist=${this.allowlisted}`)
		await P4Util.addFile(mainClient, 'test.txt', 'Initial content')
		await P4Util.submit(mainClient, 'Initial files')

		await this.p4.populate(this.getStreamPath('Dev-Pootle'), 'Initial branch of files from Main')
		await this.getClient('Main', 'testuser2').sync()
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-Pootle']),
			this.makeForceAllBranchDef('Dev-Pootle', [])
		]
	}

	getEdges(): EdgeProperties[] {
		return [{
			from: this.fullBranchName('Main'),
			to: this.fullBranchName('Dev-Pootle'),
			changelistFilter: {
				name: 'allowlist',
				mode: this.filterMode,
				parameters: [this.allowlistPath, 'allowed']
			}
		}]
	}
}

// Submitted before RoboMerge picks up the bot, so only the reconsider integrates it.
abstract class ReconsiderBase extends ChangelistFilterRequesterBase {
	async setup() {
		await super.setup()
		this.authorCl = await P4Util.editFileAndSubmit(this.getClient('Main', 'testuser2'), 'test.txt', 'Initial content\nBy testuser2')
	}
}

abstract class ReconsiderByMemberBase extends ReconsiderBase {
	async verify() {
		return Promise.all([
			this.checkHeadRevision('Dev-Pootle', 'test.txt', 2),
			this.ensureNotBlocked('Main', 'Dev-Pootle')
		])
	}
}

// A non-member's change reconsidered from the node by a member passes the filter.
export class ChangelistFilterNodeReconsiderByMember extends ReconsiderByMemberBase {
	async run() {
		await this.reconsider('Main', this.authorCl)
	}
}

// Same, reconsidered from the edge.
export class ChangelistFilterEdgeReconsiderByMember extends ReconsiderByMemberBase {
	async run() {
		await this.reconsider('Main', this.authorCl, 'Dev-Pootle')
	}
}

// Normal flow checks the author: a #ROBOMERGE-OWNER tag naming a member (as an earlier
// hop can leave) doesn't let a non-member's change through.
export class ChangelistFilterOwnerTagIgnored extends ChangelistFilterRequesterBase {
	async run() {
		const client = this.getClient('Main', 'testuser2')
		await P4Util.editFile(client, 'test.txt', 'Initial content\nBy testuser2')
		await P4Util.submit(client, 'Change by a non-member\n#ROBOMERGE-OWNER: testuser1')
	}

	async verify() {
		return Promise.all([
			this.checkHeadRevision('Dev-Pootle', 'test.txt', 1),
			this.ensureBlocked('Main', 'Dev-Pootle')
		])
	}
}

// The requester, not the author, is checked: a non-member's reconsider of a member's change doesn't
// merge. A refused reconsider is shelved for the requester rather than blocking the edge.
export class ChangelistFilterReconsiderByNonMember extends ReconsiderBase {
	protected get allowlisted() {
		return 'testuser2'
	}

	async run() {
		await this.reconsider('Main', this.authorCl)
	}

	async verify() {
		return Promise.all([
			this.checkHeadRevision('Dev-Pootle', 'test.txt', 1),
			this.ensureNotBlocked('Main', 'Dev-Pootle')
		])
	}
}

// AllowOrSkip drops a refused reconsider's target; the requester is told the filter refused it.
export class ChangelistFilterRefusedReconsiderMessage extends ReconsiderBase {
	protected get allowlisted() {
		return 'testuser2'
	}

	protected get filterMode() {
		return 'AllowOrSkip'
	}

	async run() {
		await this.reconsider('Main', this.authorCl, 'Dev-Pootle')
	}

	async verify() {
		await Promise.all([
			this.checkHeadRevision('Dev-Pootle', 'test.txt', 1),
			this.ensureNotBlocked('Main', 'Dev-Pootle')
		])
		const reason = `${this.fullBranchName('Dev-Pootle')}: testuser1 not in allowlist of [allowed]`
		// a DM is a thread in the user's DM channel (their email) for the source node and CL
		await retryWithBackoff(`no DM to testuser1 about CL ${this.authorCl} with "${reason}"`, async () => {
			const dms = await this.getSlackThreadMessages(this.authorCl, 'Main', 'testuser1@robomerge')
			return dms.some(dm => dm.indexOf(reason) >= 0) || null
		})
	}
}
