// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
import bent = require('bent')
import { EDGE_OPERATION_URL_TEMPLATE, FunctionalTest, P4Client, P4Util, Stream, WORKSPACES_ROOT } from '../framework'
import { Perforce } from '../test-perforce'

const streams: Stream[] = [
	{name: 'Main', streamType: 'mainline'},
	{name: 'Dev', streamType: 'development', parent: 'Main'}
]

// testuser1 has two workspaces on Dev. A reconsider that conflicts shelves into one of them; move_shelf
// moves it to the other. Subclasses say which server the second workspace is on.
abstract class MoveShelfBase extends FunctionalTest {
	willConflictCl = -1
	second!: P4Client

	abstract secondOnEdge(): boolean

	async setup() {
		await this.p4.depot('stream', this.depotSpec())
		await this.createStreamsAndWorkspaces(streams, undefined, ['testuser1', 'testuser2'])

		const name = `testuser1_${this.testName}_Dev_second`
		const onEdge = this.secondOnEdge()
		if (onEdge) {
			await FunctionalTest.p4edge!.waitForStream(this.getStreamPath('Dev'))
		}
		this.second = new P4Client(onEdge ? FunctionalTest.p4edge! : this.p4, 'testuser1', name, WORKSPACES_ROOT + name,
			this.getStreamPath('Dev'), 'Dev', onEdge ? FunctionalTest.EDGE_SERVER_ID : undefined)
		await this.second.create(P4Util.specForClient(this.second))

		const mainClient = this.getClient('Main')
		await P4Util.addFileAndSubmit(mainClient, 'test.txt', 'Initial content')
		await this.p4.populate(this.getStreamPath('Dev'), 'Initial branch of files from Main')

		// reconsidering only the second edit conflicts: its base isn't what Dev has
		await P4Util.editFileAndSubmit(mainClient, 'test.txt', 'Initial content\n\nFirst addition')
		this.willConflictCl = await P4Util.editFileAndSubmit(mainClient, 'test.txt', 'Will conflict')
	}

	run() {
		return this.reconsider('Main', this.willConflictCl, 'Dev')
	}

	serverFor(workspace: string) {
		return workspace === this.second.workspace && this.secondOnEdge() ? FunctionalTest.p4edge! : this.p4
	}

	// The shelf RoboMerge made, and the workspace it put it in
	async findShelf() {
		const first = this.getClient('Dev').workspace
		const found: {cl: number, workspace: string}[] = []
		for (const workspace of [first, this.second.workspace]) {
			for (const change of await this.serverFor(workspace).changes(workspace, this.getStreamPath('Dev'), 10, true)) {
				if (change.client === workspace) {
					found.push({cl: change.change, workspace})
				}
			}
		}
		if (found.length !== 1) {
			throw new Error(`Expected one shelf in testuser1's Dev workspaces, found ${JSON.stringify(found)}`)
		}
		return found[0]
	}

	other(workspace: string) {
		return workspace === this.second.workspace ? this.getClient('Dev').workspace : this.second.workspace
	}

	async moveShelf(cl: number, from: string, workspace: string) {
		const url = EDGE_OPERATION_URL_TEMPLATE
			.replace('<bot>', this.botName)
			.replace('<node>', this.fullBranchName('Main'))
			.replace('<edge>', this.fullBranchName('Dev'))
			.replace('<op>', 'move_shelf') + `?cl=${cl}&from=${encodeURIComponent(from)}&workspace=${encodeURIComponent(workspace)}`
		try {
			return await bent('POST', 'string', 200)(url) as string
		}
		catch (err: any) {
			throw new Error(`move_shelf error: ${await err.responseBody}`)
		}
	}

	async isGone(p4: Perforce, cl: number) {
		return p4.shelf(cl).then(() => false, (err: unknown) => {
			if (!/unknown|no such changelist/i.test(String(err))) {
				throw err
			}
			return true
		})
	}

	async checkShelf(p4: Perforce, cl: number, workspace: string) {
		const shelf = await p4.shelf(cl)
		if (shelf.client !== workspace || shelf.user !== 'testuser1') {
			throw new Error(`CL ${cl} is in ${shelf.client} owned by ${shelf.user}, expected ${workspace} owned by testuser1`)
		}
		if (!shelf.files.some(file => file.endsWith('/test.txt'))) {
			throw new Error(`CL ${cl} has no shelved test.txt: ${shelf.files.join(', ')}`)
		}
	}

	getBranches() {
		return [
			this.makeForceAllBranchDef('Main', ['Dev']),
			this.makeForceAllBranchDef('Dev', [])
		]
	}
}

// Both workspaces on the commit server: the changelist keeps its number and only its workspace changes
export class MoveShelfSameServer extends MoveShelfBase {
	secondOnEdge() { return false }

	async verify() {
		const {cl, workspace} = await this.findShelf()
		const target = this.other(workspace)
		const message = await this.moveShelf(cl, workspace, target)
		if (!message.includes(`Moved shelf CL ${cl} to ${target}`)) {
			throw new Error(`Unexpected move_shelf answer: ${message}`)
		}
		await this.checkShelf(this.p4, cl, target)

		// the shelf isn't in that workspace any more, so naming it as where the shelf is is refused
		const refused = await this.moveShelf(cl, workspace, target).then(() => null, (err: Error) => err.message)
		if (!refused || !refused.includes(`isn't a pending changelist of testuser1 in ${workspace}`)) {
			throw new Error(`Expected a refusal for a shelf that has moved, got: ${refused}`)
		}

		// someone else's shelf can't be moved into your workspace
		const other = this.getClient('Dev', 'testuser2')
		await this.p4.sync('testuser2', other.workspace)
		const theirs = await this.p4.newChange('testuser2', other.workspace, 'testuser2 shelf')
		await this.p4.edit('testuser2', other.workspace, other.root + '/test.txt', ['-c', theirs.toString()])
		await this.p4.shelve('testuser2', other.workspace, theirs)
		await this.p4.revert('testuser2', other.workspace, theirs)
		const notTheirs = await this.moveShelf(theirs, other.workspace, workspace).then(() => null, (err: Error) => err.message)
		if (!notTheirs || !notTheirs.includes(`isn't a pending changelist of testuser1`)) {
			throw new Error(`Expected a refusal for testuser2's shelf, got: ${notTheirs}`)
		}
	}
}

// One workspace on the commit server, one on the edge: the shelf is copied to a new changelist on the other
// server and the old one deleted. Moved there and back, so both directions are covered.
export class MoveShelfAcrossServers extends MoveShelfBase {
	secondOnEdge() { return true }

	async moveAcross(cl: number, from: string) {
		const target = this.other(from)
		const before = await this.serverFor(from).shelf(cl)
		if (!before.actions.includes('integrate')) {
			throw new Error(`CL ${cl} should be an unresolved merge, has actions ${before.actions.join()}`)
		}
		const message = await this.moveShelf(cl, from, target)
		const match = message.match(new RegExp(`Moved shelf CL ${cl} to ${target} as CL (\\d+)$`))
		if (!match) {
			throw new Error(`Unexpected move_shelf answer: ${message}`)
		}
		const newCl = parseInt(match[1])
		await this.checkShelf(this.serverFor(target), newCl, target)
		// still the unresolved merge, not just its content
		const after = await this.serverFor(target).shelf(newCl)
		if (after.actions.join() !== before.actions.join()) {
			throw new Error(`CL ${newCl} has actions ${after.actions.join()}, CL ${cl} had ${before.actions.join()}`)
		}
		// an edge server's shelf is promoted to the commit server: that copy goes too
		for (const server of new Set([this.serverFor(from), this.p4])) {
			if (!await this.isGone(server, cl)) {
				throw new Error(`CL ${cl} still exists after its shelf moved to CL ${newCl}`)
			}
		}
		return {cl: newCl, workspace: target}
	}

	async verify() {
		const found = await this.findShelf()
		const moved = await this.moveAcross(found.cl, found.workspace)
		const back = await this.moveAcross(moved.cl, moved.workspace)

		// the owner can unshelve it and still has the merge to resolve
		const client = back.workspace === this.second.workspace ? this.second : this.getClient('Dev')
		await client.unshelve(back.cl)
		const resolved = await client.resolve('at', back.cl)
		if (!resolved.includes('test.txt')) {
			throw new Error(`Unshelving CL ${back.cl} left nothing to resolve: ${resolved}`)
		}
	}
}
