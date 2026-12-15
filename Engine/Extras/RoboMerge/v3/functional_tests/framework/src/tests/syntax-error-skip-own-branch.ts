// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import { P4Util } from '../framework'
import { SimpleMainAndReleaseTestBase, streams } from '../SimpleMainAndReleaseTestBase'

const TEXT_FILENAME = 'test.txt'

// A skip of the branch the change is submitted to blocks it, rather than letting it merge on.
export class SyntaxErrorSkipOwnBranch extends SimpleMainAndReleaseTestBase {
	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		await P4Util.addFileAndSubmit(this.getClient('Main'), TEXT_FILENAME, 'Initial content')

		await this.initialPopulate()
	}

	async run() {
		const releaseClient = this.getClient('Release')
		await releaseClient.sync()
		await P4Util.editFile(releaseClient, TEXT_FILENAME, 'change')
		await P4Util.submit(releaseClient, `Edit skipping its own branch\n#robomerge -${this.fullBranchName('Release')}`)
	}

	verify() {
		return Promise.all([
			this.ensureBlocked('Release'),
			this.checkHeadRevision('Main', TEXT_FILENAME, 1)
		])
	}

	allowSyntaxErrors() {
		return true
	}
}
