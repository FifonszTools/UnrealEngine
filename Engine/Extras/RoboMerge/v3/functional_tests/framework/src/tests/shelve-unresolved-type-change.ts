// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import * as fs from 'fs'
import * as Path from 'path'
import { P4Client } from '../framework'
import { SimpleMainAndReleaseTestBase, streams } from '../SimpleMainAndReleaseTestBase'

const FILE = 'loc.archive'

// ~Main on a delete of a utf16 file that Main has since converted to utf8: the unresolved
// integrate is opened as utf16 over utf8 content on disk, which p4 can't shelve as is.
export class ShelveUnresolvedTypeChange extends SimpleMainAndReleaseTestBase {
	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams)

		this.mainClient = this.getClient('Main')
		const utf16 = Buffer.concat([Buffer.from([0xff, 0xfe]), Buffer.from('hello\nworld\n', 'utf16le')])
		fs.writeFileSync(Path.join(this.mainClient.root, FILE), utf16)
		await this.mainClient.add(FILE)
		await this.mainClient.submit('Adding file')
		await this.mainClient.edit(FILE, ['-t', 'utf16'])
		await this.mainClient.submit('Made utf16')

		await this.initialPopulate()
	}

	async run() {
		await this.mainClient.edit(FILE, ['-t', 'utf8'])
		// p4 syncs utf8 with a 3-byte BOM: an odd byte count on disk, which isn't valid utf16
		fs.writeFileSync(Path.join(this.mainClient.root, FILE), 'changed in Main!')
		await this.mainClient.submit('Made utf8')

		const releaseClient = this.getClient('Release')
		await releaseClient.sync()
		await releaseClient.delete(FILE)
		await releaseClient.submit(`Deleted ${FILE}\n#robomerge ~${this.fullBranchName('Main')}`)

		await this.waitForRobomergeIdle()
	}

	async verify() {
		await this.ensureNotBlocked('Release', 'Main')
		await this.checkHeadRevision('Main', FILE, 3)
		const shelves = await this.p4.shelvedChanges(this.getStreamPath('Main'))
		if (shelves.length !== 1) {
			throw new Error(`Expected one shelf on Main, found ${shelves.length}`)
		}
		const files = await this.p4.shelvedFiles(shelves[0])
		if (!files.some(f => f.endsWith('/' + FILE))) {
			throw new Error(`Shelf ${shelves[0]} doesn't hold ${FILE}: ${files.join(', ')}`)
		}
	}

	private mainClient!: P4Client
}
