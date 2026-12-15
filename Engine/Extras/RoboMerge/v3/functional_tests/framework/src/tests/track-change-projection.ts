// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, retryWithBackoff, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev-A', streamType: 'development', parent: 'Main'},
	{name: 'Dev-B', streamType: 'development', parent: 'Dev-A'},
	{name: 'Dev-C', streamType: 'development', parent: 'Main'}
]

// A Main change blocked merging to Dev-A: Track Change shows the merge to Dev-A as pending and blocked, naming the
// blockage's owner, and with the full route, the merge on to Dev-B as after it. Dev-C's branchspec maps none of the
// change's files, so no merge to Dev-C is shown.
export class TrackChangeProjection extends FunctionalTest {

	private get devCBranchspec() {
		return `${this.testName}-Main-To-DevC`
	}

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		await P4Util.addFileAndSubmit(this.getClient('Main'), 'test.uasset', 'Initial content', true)
		await this.p4.populate(this.getStreamPath('Dev-A'), 'Initial branch of files from Main')
		await this.p4.populate(this.getStreamPath('Dev-B'), 'Initial branch of files from Dev-A')
		await this.p4.populate(this.getStreamPath('Dev-C'), 'Initial branch of files from Main')
		await this.p4.branch(this.branchSpec(this.devCBranchspec, `${this.getStreamPath('Main')}/Other_* ${this.getStreamPath('Dev-C')}/Other_*`))
	}

	async run() {
		const devAClient = this.getClient('Dev-A')
		await devAClient.sync()
		await P4Util.editFileAndSubmit(devAClient, 'test.uasset', 'Dev-A content')

		await P4Util.editFileAndSubmit(this.getClient('Main'), 'test.uasset', 'Main content')
	}

	async verify() {
		await this.ensureBlocked('Main', 'Dev-A')
		const owner = (await this.getEdgeState('Main', 'Dev-A')).conflict!.owner
		const mainCL = (await this.getClient('Main').changes(1))[0]!.change
		const devA = this.getStreamPath('Dev-A').toLowerCase()
		const devB = this.getStreamPath('Dev-B').toLowerCase()
		const devC = this.getStreamPath('Dev-C').toLowerCase()
		const hopTo = (result: any, stream: string) => (result.pending || []).find((hop: any) => hop.target.toLowerCase() === stream)

		// the bots send their status at the end of each tick
		const next = await retryWithBackoff('pending merge to Dev-A shown as blocked', async () => {
			const result = await this.trackChange(mainCL, 'next')
			const hop = hopTo(result, devA)
			return hop && hop.state === 'blocked' ? result : null
		})
		const blocked = hopTo(next, devA)
		if (!blocked.blockage || blocked.blockage.owner !== owner || !blocked.reason.includes(owner)) {
			throw new Error(`Pending merge to Dev-A does not name the blockage owner ${owner}: ${JSON.stringify(blocked)}`)
		}
		if (blocked.from.cl !== mainCL) {
			throw new Error(`Pending merge to Dev-A is not from CL ${mainCL}: ${JSON.stringify(blocked)}`)
		}
		if (hopTo(next, devB)) {
			throw new Error(`Next hop only, but found a merge to Dev-B: ${JSON.stringify(next.pending)}`)
		}

		const full = await this.trackChange(mainCL, 'full')
		const after = hopTo(full, devB)
		if (!after || after.state !== 'after' || !after.after || !after.after.includes(this.fullBranchName('Dev-A'))) {
			throw new Error(`Full route has no merge to Dev-B after Dev-A: ${JSON.stringify(full.pending)}`)
		}

		if (hopTo(next, devC) || hopTo(full, devC)) {
			throw new Error(`Dev-C's branchspec maps none of the change's files, but a merge to Dev-C is shown: ${JSON.stringify(full.pending)}`)
		}

		const none = await this.trackChange(mainCL, 'none')
		if (none.pending) {
			throw new Error(`No projection asked for, but got ${JSON.stringify(none.pending)}`)
		}
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-A', 'Dev-C']),
			this.makeForceAllBranchDef('Dev-A', ['Dev-B']),
			this.makeForceAllBranchDef('Dev-B', []),
			this.makeForceAllBranchDef('Dev-C', [])
		]
	}

	getEdges() {
		return [{
			from: this.fullBranchName('Main'),
			to: this.fullBranchName('Dev-C'),
			branchspec: this.devCBranchspec
		}]
	}
}
