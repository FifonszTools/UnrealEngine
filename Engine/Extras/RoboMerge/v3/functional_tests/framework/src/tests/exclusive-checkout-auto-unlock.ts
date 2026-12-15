// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { EdgeProperties, FunctionalTest, P4Util, retryWithBackoff, Stream } from '../framework'

const UNLOCK_REPLY = 'RoboMerge has unlocked the following files'

// With autoUnlockExclusiveCheckouts on, a merge blocked by an exclusive checkout still posts
// its blockage thread, then RoboMerge reverts the lock and merges the change in the same tick.
// Set on the source node; the global default stays off.
export class ExclusiveCheckoutAutoUnlock extends FunctionalTest {
	releaseCl = 0

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces([
			{name: 'Main', streamType: 'mainline'},
			{name: 'Release', streamType: 'release', parent: 'Main'}
		], undefined, ['testuser1', 'testuser2'])

		const mainClient = this.getClient('Main', 'testuser1')
		await P4Util.addFileAndSubmit(mainClient, 'test.uasset', 'Dummy content', true)

		const releaseClient = this.getClient('Release', 'testuser2')
		await Promise.all([
			mainClient.edit('test.uasset'),
			this.p4.populate(this.getStreamPath('Release'), 'Initial branch of files from Main')
				.then(() => releaseClient.sync())
		])
	}

	async run() {
		this.releaseCl = await P4Util.editFileAndSubmit(this.getClient('Release', 'testuser2'), 'test.uasset', 'New content')
	}

	async verify() {
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkHeadRevision('Main', 'test.uasset', 2)
		await this.ensureUnlockReply(this.releaseCl, 'Main')
	}

	async ensureUnlockReply(cl: number, target: string) {
		await retryWithBackoff(`no "${UNLOCK_REPLY}" reply in the CL ${cl} -> ${target} blockage thread`, async () => {
			const messages = await this.getSlackThreadMessages(cl, target)
			return messages.some(message => message.indexOf(UNLOCK_REPLY) >= 0) || null
		})
	}

	getBranches() {
		const releaseDef = this.makeForceAllBranchDef('Release', ['Main'])
		releaseDef.autoUnlockExclusiveCheckouts = true
		return [
			this.makeForceAllBranchDef('Main', []),
			releaseDef
		]
	}
}

// A failed merge that counts as slow (no automatic retry) is still unlocked and merged straight away.
export class ExclusiveCheckoutAutoUnlockSlowMerge extends ExclusiveCheckoutAutoUnlock {
	getBranches() {
		const branches = super.getBranches()
		branches[1].slowMergeNoRetrySeconds = 0.001
		return branches
	}
}

// Auto-unlock on for the whole bot. testuser1 holds every file locked in both Dev streams while
// testuser2 edits them all in Main.
abstract class AutoUnlockTwoTargets extends FunctionalTest {
	abstract readonly fileNames: string[]

	async setup() {
		const streams: Stream[] = [
			{name: 'Main', streamType: 'mainline'},
			{name: 'Dev-Pootle', streamType: 'development', parent: 'Main'},
			{name: 'Dev-Perkin', streamType: 'development', parent: 'Main'}
		]
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])

		const mainClient = this.getClient('Main', 'testuser2')
		for (const fileName of this.fileNames) {
			await P4Util.addFile(mainClient, fileName, 'Dummy content', true)
		}
		await P4Util.submit(mainClient, 'Adding files')

		await Promise.all(['Dev-Pootle', 'Dev-Perkin'].map(async branchName => {
			await this.p4.populate(this.getStreamPath(branchName), 'Initial branch of files from Main')
			const client = this.getClient(branchName, 'testuser1')
			await client.sync()
			for (const fileName of this.fileNames) {
				await client.edit(fileName)
			}
		}))
	}

	async run() {
		const mainClient = this.getClient('Main', 'testuser2')
		for (const fileName of this.fileNames) {
			await P4Util.editFile(mainClient, fileName, 'New content')
		}
		await P4Util.submit(mainClient, 'Editing files')
	}

	async verifyMergedAndBlocked(merged: string, blocked: string) {
		await this.ensureNotBlocked('Main', merged)
		await this.ensureBlocked('Main', blocked)
		for (const fileName of this.fileNames) {
			await this.checkHeadRevision(merged, fileName, 2)
			await this.checkHeadRevision(blocked, fileName, 1)
		}
	}

	getBotSettings(): {[key: string]: any} {
		return { autoUnlockExclusiveCheckouts: true }
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-Pootle', 'Dev-Perkin']),
			this.makeForceAllBranchDef('Dev-Pootle', []),
			this.makeForceAllBranchDef('Dev-Perkin', [])
		]
	}
}

// Off on one edge: Dev-Pootle is unlocked and merged, Dev-Perkin stays blocked.
export class ExclusiveCheckoutAutoUnlockEdgeOptOut extends AutoUnlockTwoTargets {
	readonly fileNames = ['test.uasset']

	verify() {
		return this.verifyMergedAndBlocked('Dev-Pootle', 'Dev-Perkin')
	}

	getEdges(): EdgeProperties[] {
		return [{
			from: this.fullBranchName('Main'),
			to: this.fullBranchName('Dev-Perkin'),
			autoUnlockExclusiveCheckouts: false
		}]
	}
}

// Two locked files against a cap of one on the Main node: Dev-Pootle is left for a human.
// The Dev-Perkin edge lifts the cap with 0, so it is unlocked and merged.
export class ExclusiveCheckoutAutoUnlockMaxFiles extends AutoUnlockTwoTargets {
	readonly fileNames = ['test.uasset', 'test2.uasset']

	verify() {
		return this.verifyMergedAndBlocked('Dev-Perkin', 'Dev-Pootle')
	}

	getBranches() {
		const branches = super.getBranches()
		branches[0].autoUnlockMaxFiles = 1
		return branches
	}

	getEdges(): EdgeProperties[] {
		return [{
			from: this.fullBranchName('Main'),
			to: this.fullBranchName('Dev-Perkin'),
			autoUnlockMaxFiles: 0
		}]
	}
}
