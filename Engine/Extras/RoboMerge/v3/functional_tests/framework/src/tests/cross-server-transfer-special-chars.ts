// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import * as Path from 'path'
import { FunctionalTest, P4Client, P4Util, RobomergeBranchSpec, Stream, WORKSPACES_ROOT } from '../framework'
import * as System from '../system'
import { Perforce } from '../test-perforce'

const SOURCE_DEPOT = 'CSTSpecialA'
const TARGET_DEPOT = 'CSTSpecialB'

// Local filename and its depot (encoded) form. transfer() must not encode these twice
// when it opens them for add on the target (p4 add -f turned %40 into %2540).
const FILES = [
	{ local: 'at@sign.txt',      depot: 'at%40sign.txt' },
	{ local: 'hash#sign.txt',    depot: 'hash%23sign.txt' },
	{ local: 'star*sign.txt',    depot: 'star%2Asign.txt' },
	{ local: 'percent%sign.txt', depot: 'percent%25sign.txt' },
]
const EDITED = FILES[0]
const DELETED = FILES[1]

export class CrossServerTransferSpecialChars extends FunctionalTest {

	private sourceClient: P4Client
	private targetClient: P4Client

	private readonly sourceStream: Stream = {
		name: 'Main', streamType: 'mainline', depotName: SOURCE_DEPOT
	}
	private readonly targetStream: Stream = {
		name: 'Main', streamType: 'mainline', depotName: TARGET_DEPOT
	}

	constructor(p4: Perforce, private readonly p4b: Perforce) {
		super(p4)

		this.sourceClient = this.p4Client('testuser1', 'Main', SOURCE_DEPOT)

		const targetWorkspaceName = this.workspaceName('testuser1', 'Main_B')
		this.targetClient = new P4Client(this.p4b, 'testuser1',
			targetWorkspaceName,
			WORKSPACES_ROOT + targetWorkspaceName,
			this.getStreamPath('Main', TARGET_DEPOT), 'Main')
	}

	async setup() {
		await this.p4.depot('stream', this.depotSpec(SOURCE_DEPOT))
		await this.p4.stream(this.streamSpec(this.sourceStream))
		await this.sourceClient.create(P4Util.specForClient(this.sourceClient))
		await P4Util.addFileAndSubmit(this.sourceClient, 'placeholder.txt', 'Stream placeholder')

		await this.p4b.depot('stream', this.depotSpec(TARGET_DEPOT))
		await this.p4b.stream(this.streamSpec(this.targetStream))
		await this.targetClient.create(P4Util.specForClient(this.targetClient))
		await P4Util.addFileAndSubmit(this.targetClient, 'placeholder.txt', 'Stream placeholder')
	}

	async run() {
		for (const f of FILES) {
			await System.writeFile(Path.join(this.sourceClient.root, f.local), `content of ${f.local}`)
			await this.sourceClient.add(f.local, false, true)
		}
		await P4Util.submit(this.sourceClient, 'Add files with @ # * % in their names')

		// edit and delete take the encoded name; the file on disk has the literal one
		await this.sourceClient.edit(EDITED.depot)
		await System.writeFile(Path.join(this.sourceClient.root, EDITED.local), 'edited content')
		await this.sourceClient.delete(DELETED.depot)
		await P4Util.submit(this.sourceClient, 'Edit and delete files with special characters')
	}

	getBranches(): RobomergeBranchSpec[] {
		return [{
			streamDepot: SOURCE_DEPOT,
			name: SOURCE_DEPOT + 'Main',
			streamName: 'Main',
			flowsTo: [TARGET_DEPOT + 'Main'],
			forceAll: true
		}, {
			streamDepot: TARGET_DEPOT,
			name: TARGET_DEPOT + 'Main',
			streamName: 'Main',
			streamServer: 'serverB',
			flowsTo: []
		}]
	}

	async verify() {
		const streamPath = this.getStreamPath('Main', TARGET_DEPOT)
		for (const f of FILES) {
			const depotPath = `${streamPath}/${f.depot}`
			const stat = await this.p4b.fstat(depotPath)
			const rev = parseInt(stat.split(' ')[2])
			const expectedRev = (f === EDITED || f === DELETED) ? 2 : 1
			if (rev !== expectedRev) {
				throw new Error(`${depotPath}: expected rev ${expectedRev}, got ${rev}`)
			}
			if (f === DELETED) {
				continue
			}
			const content = await this.p4b.printDepot(depotPath)
			const expected = f === EDITED ? 'edited content' : `content of ${f.local}`
			if (!content.includes(expected)) {
				throw new Error(`${depotPath}: expected content '${expected}', got '${content}'`)
			}
		}

		// the doubly-encoded name must not exist
		const wrong = await this.p4b.printDepot(`${streamPath}/at%2540sign.txt`).catch(() => '')
		if (wrong) {
			throw new Error(`${streamPath}/at%2540sign.txt was created on B`)
		}
	}
}
