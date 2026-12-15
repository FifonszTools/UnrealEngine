// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { FunctionalTest, P4Util } from '../framework'
import { SimpleMainAndReleaseTestBase, streams } from '../SimpleMainAndReleaseTestBase'

// The source moves a file the target deleted. p4 refuses to resolve the move, yet the blockage
// lists the files left to resolve, gives p4's reason, and can be stomped.
export class StompMoveOfTargetDelete extends SimpleMainAndReleaseTestBase {

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)
		await P4Util.addFileAndSubmit(this.getClient('Main'), 'fake.uasset', 'Initial content', true)
		await this.initialPopulate()
		await P4Util.deleteFileAndSubmit(this.getClient('Main'), 'fake.uasset')
	}

	async run() {
		await this.getClient('Release').sync()
		await P4Util.moveFileAndSubmit(this.getClient('Release'), 'fake.uasset', 'moved.uasset')
		await this.waitForRobomergeIdle()
		await this.ensureBlocked('Release', 'Main')

		const branch = await FunctionalTest.getBranchState(this.botName, this.fullBranchName('Release'))
		const blockage = branch.edges[this.fullBranchName('Main').toUpperCase()].blockage
		const info = blockage.additionalInfo || {}
		this.info(`Ensuring the blockage lists the move's resolves (conflictCount ${info.conflictCount})`)
		if (info.conflictCount !== 2 || info.hasUnknownConflicts) {
			throw new Error(`Expected the branch and move resolves of fake.uasset, got ${JSON.stringify(info)}`)
		}
		if (!String(blockage.message).includes("can't move (open for delete)")) {
			throw new Error(`Expected p4's refusal in the blockage message, got: ${blockage.message}`)
		}

		const { verify } = await this.verifyAndPerformStomp('Release', 'Main')
		const file = (verify.files || []).find((f: any) => f.targetFileName.endsWith('/fake.uasset'))
		this.info('Ensuring the stomp check skips the moved file\'s stomped revisions')
		if (!file || !file.stompedRevisionsSkipped || file.stompedRevisionsCalculationIssues) {
			throw new Error(`Expected fake.uasset's stomped revisions to be skipped, got ${JSON.stringify(verify)}`)
		}
	}

	async verify() {
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkHeadRevision('Main', 'moved.uasset', 1)
	}
}
