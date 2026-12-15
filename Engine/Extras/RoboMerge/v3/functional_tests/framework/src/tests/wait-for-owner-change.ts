// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, retryWithBackoff } from '../framework'

// Listed in ROBO_WAIT_FOR_OWNER_CHANGE_USERS (run-tests.sh, docker-build*.sh)
const SERVICE_USER = 'ownerchangesvc'

// A CL submitted by an account that later reassigns it is held, with every CL after it,
// until its owner changes. Then it merges as the new owner. The node status shows the hold,
// and a reconsider of the held CL is refused.
export class WaitForOwnerChange extends FunctionalTest {
	private serviceCl = 0

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces([
			{name: 'Main', streamType: 'mainline'},
			{name: 'Dev-A', streamType: 'development', parent: 'Main'}
		], undefined, ['testuser1', SERVICE_USER])

		await P4Util.addFileAndSubmit(this.getClient('Main'), 'test.txt', 'Initial content')
		await P4Util.addFileAndSubmit(this.getClient('Main'), 'later.txt', 'Initial content')
		await this.p4.populate(this.getStreamPath('Dev-A'), 'Initial branch of files from Main')
	}

	async run() {
		const serviceClient = this.getClient('Main', SERVICE_USER)
		await serviceClient.sync()
		this.serviceCl = await P4Util.editFileAndSubmit(serviceClient, 'test.txt', 'Initial content\nMirrored')
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'later.txt', 'Initial content\nLater')

		await this.waitTwoTicks()
		await this.ensureHeld()

		// Shown in the node status once it has lasted a while, with the time it started
		const hold = await retryWithBackoff(`no owner_change_hold on Main for CL ${this.serviceCl}`, async () =>
			(await this.mainStatus()).owner_change_hold || null)
		if (hold.cl !== this.serviceCl || hold.user !== SERVICE_USER) {
			throw new Error(`Unexpected owner_change_hold: ${JSON.stringify(hold)}`)
		}

		// A reconsider of the held CL is refused and merges nothing
		await this.reconsider('Main', this.serviceCl)
		await retryWithBackoff(`no owner change refusal DM to testuser1 about CL ${this.serviceCl}`, async () => {
			const dms = await this.getSlackThreadMessages(this.serviceCl, 'Main', 'testuser1@robomerge')
			return dms.some(dm => dm.includes('process it as usual once the owner has changed')) || null
		})

		await this.waitTwoTicks()
		await this.ensureHeld()
		const laterHold = (await this.mainStatus()).owner_change_hold
		if (!laterHold || laterHold.since !== hold.since) {
			throw new Error(`owner_change_hold changed while CL ${this.serviceCl} stayed held: ${JSON.stringify(laterHold)}`)
		}

		await this.p4.reassignChange(this.serviceCl, 'testuser2')
	}

	// Two more ticks: at least one started after anything done before
	private async waitTwoTicks() {
		const startTicks = (await this.getBranchState('Main')).getTickCount()
		await retryWithBackoff(`Main did not tick after CL ${this.serviceCl}`, async () =>
			(await this.getBranchState('Main')).getTickCount() >= startTicks + 2)
	}

	private async ensureHeld() {
		if ((await this.getBranchState('Main')).getLastCL() >= this.serviceCl) {
			throw new Error(`Main processed CL ${this.serviceCl} while ${SERVICE_USER} owned it`)
		}
		await this.checkHeadRevision('Dev-A', 'test.txt', 1)
		await this.checkHeadRevision('Dev-A', 'later.txt', 1)
	}

	private mainStatus() {
		return FunctionalTest.getBranchState(this.botName, this.fullBranchName('Main'))
	}

	async verify() {
		await this.checkHeadRevision('Dev-A', 'test.txt', 2)
		await this.checkHeadRevision('Dev-A', 'later.txt', 2)

		const merged = (await this.getClient('Dev-A').changes(2)).find(change => change.description.includes(`CL ${this.serviceCl} `))
		if (!merged) {
			throw new Error(`No merge of CL ${this.serviceCl} in Dev-A`)
		}
		const owner = await this.p4.changeOwner(merged.change)
		if (owner !== 'testuser2') {
			throw new Error(`Expected the merge of CL ${this.serviceCl} to be owned by testuser2, got '${owner}'`)
		}
		if (!merged.description.includes('#ROBOMERGE-AUTHOR: testuser2') || merged.description.includes(SERVICE_USER)) {
			throw new Error(`Merge of CL ${this.serviceCl} does not credit testuser2 alone:\n${merged.description}`)
		}

		const hold = (await this.mainStatus()).owner_change_hold
		if (hold) {
			throw new Error(`owner_change_hold still set after CL ${this.serviceCl} merged: ${JSON.stringify(hold)}`)
		}
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-A']),
			this.makeForceAllBranchDef('Dev-A', [])
		]
	}
}
