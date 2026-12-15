// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util, Stream } from '../framework'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev-A', streamType: 'development', parent: 'Main'},
	{name: 'Dev-B', streamType: 'development', parent: 'Dev-A'}
]

// A CL flagged #ROBOMERGE-TRACK-IGNORE drops out of Track Change for every other CL: tracking
// the Main change stops before its Dev-A merge, and tracking the Dev-B merge does not walk back
// through it. Tracking the flagged CL itself still works, with a warning.
export class TrackChangeIgnoreTag extends FunctionalTest {

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		await P4Util.addFileAndSubmit(this.getClient('Main'), 'test.txt', 'Initial content')
		await this.p4.populate(this.getStreamPath('Dev-A'), 'Initial branch of files from Main')
		await this.p4.populate(this.getStreamPath('Dev-B'), 'Initial branch of files from Dev-A')
	}

	async run() {
		await P4Util.editFileAndSubmit(this.getClient('Main'), 'test.txt', 'Initial content\nMore')
	}

	async verify() {
		await this.checkHeadRevision('Dev-B', 'test.txt', 2)

		const headCL = async (stream: string) => (await this.getClient(stream).changes(1))[0]!.change
		const mainCL = await headCL('Main')
		const devACL = await headCL('Dev-A')
		const devBCL = await headCL('Dev-B')
		await this.p4.appendToDescription(devACL, '#ROBOMERGE-TRACK-IGNORE')

		const fromMain = await this.trackChange(mainCL)
		this.expectCLs('Main', fromMain, [mainCL], [devACL, devBCL])
		if (fromMain.unreliableMessage) {
			throw new Error(`Tracking Main CL ${mainCL} warned: ${fromMain.unreliableMessage}`)
		}

		const fromDevB = await this.trackChange(devBCL)
		this.expectCLs('Dev-B', fromDevB, [devBCL], [mainCL, devACL])
		if (fromDevB.changes[devBCL].sourceCL) {
			throw new Error(`Dev-B CL ${devBCL} still names source CL ${fromDevB.changes[devBCL].sourceCL}`)
		}

		const fromDevA = await this.trackChange(devACL)
		this.expectCLs('Dev-A', fromDevA, [mainCL, devACL, devBCL], [])
		if (!fromDevA.unreliableMessage) {
			throw new Error(`Tracking flagged Dev-A CL ${devACL} gave no warning`)
		}
	}

	private expectCLs(tracked: string, result: any, present: number[], absent: number[]) {
		const found = Object.keys(result.changes)
		for (const cl of present) {
			if (!found.includes(String(cl))) {
				throw new Error(`Tracking from ${tracked} is missing CL ${cl}. Found: ${found.join(', ')}`)
			}
		}
		for (const cl of absent) {
			if (found.includes(String(cl))) {
				throw new Error(`Tracking from ${tracked} includes CL ${cl}. Found: ${found.join(', ')}`)
			}
		}
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev-A']),
			this.makeForceAllBranchDef('Dev-A', ['Dev-B']),
			this.makeForceAllBranchDef('Dev-B', [])
		]
	}
}
