// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { Branch, BranchArg, BranchGraphInterface, OperationResult, ShelfSubmitResult, StompVerification, UnlockVerification } from "./branch-interfaces";
import { BlockagePauseInfoMinimal, BranchStatus } from "./status-types"
import { TickJournal } from "./tick-journal";
import { Membership } from "./targets";
import { Caller } from "../common/caller";
import { ScheduledShelfRequest, ScheduleShelvesResult } from "./scheduled-shelves";


export interface Bot {
	start(): Promise<void>;
	tick(): Promise<boolean>;

	fullName: string;
	fullNameForLogging: string

	isRunning: boolean;
	isActive: boolean;

	lastCl: number

	tickCount: number

	tickJournal?: TickJournal;
}

export interface NodeBotIPC extends BotIPC {
	reconsider(instigator: string, changeCl: number, additionalArgs?: Partial<ReconsiderArgs>): void

	checkSkip(changeCl: number, targetBranchName: string): OperationResult
	createShelf(owner: string, workspace: string, changeCl: number, targetBranchName: string, skipAfterShelf?: boolean, ownerEmail?: string): Promise<OperationResult>

	verifyStomp(changeCl: number, targetBranchName: string): Promise<StompVerification>
	stompChanges(owner: string, changeCl: number, targetBranchName: string, ownerEmail?: string): Promise<OperationResult>

	verifyUnlock(changeCl: number, targetBranchName: string): Promise<UnlockVerification>
	unlockChanges(owner: string, changeCl: number, targetBranchName: string): Promise<OperationResult>

	approveAndSubmit(owner: string, changeCl: number, targetBranchName: string, ownerEmail?: string, userTags?: string[]): Promise<OperationResult>
	getApprovalInfo(who: string, targetBranchName: string, ownerEmail?: string, userTags?: string[]): Promise<{ membership: Membership, description: string } | null>

	submitShelf(who: string, changeCl: number, targetBranchName: string, shelfCl: number, whoEmail?: string, userTags?: string[], resolvedBy?: string, acceptPartial?: boolean): Promise<ShelfSubmitResult>
	canSubmitShelf(targetBranchName: string, userTags?: string[]): boolean

	scheduleShelves(who: string, targetBranchName: string, requests: ScheduledShelfRequest[], whoEmail?: string, resolvedBy?: string): Promise<ScheduleShelvesResult>
	unscheduleShelves(who: string, targetBranchName: string, cls?: number[]): OperationResult & { cls?: number[] }
}



export interface BotIPC extends Bot, IPCControls {
}

export interface IPCControls {
	block(info: BlockagePauseInfoMinimal): void
	unblock(reason: string): void

	// silent: no Slack post (for automated callers); the change is logged as usual
	pause(message: string, owner: string, silent?: boolean): void
	unpause(requester: string, silent?: boolean): void

	reconsider(instigator: string, changeCl: number, additionalArgs?: Partial<ReconsiderArgs>): void

	acknowledge(acknowledger: string, changeCl: number) : OperationResult
	unacknowledge(changeCl: number) : OperationResult
	
	forceSetLastClWithContext(value: number, culprit: string, reason: string, unblock?: boolean, isSkip?: boolean, skipReasonCode?: string, silent?: boolean): number
	setGateCl(value: number, culprit: string, reason: string): Promise<number | null>

	setTemporaryGate(value: number, culprit: string, reason: string, silent?: boolean): Promise<number | null>
	clearTemporaryGate(culprit: string, reason: string, silent?: boolean): void
}

export interface EdgeBotInterface {
	getIPCControls(): IPCControls

	bypassGateWindow(sense: boolean): void
	// workspace has been checked: its owner's or a privileged caller's, on the target stream
	moveShelf(shelfCl: number, from: string, workspace: string, privileged: boolean): Promise<{statusCode: number, message: string}>
}

export interface NodeBotInterface extends NodeBotIPC {
	branch: Branch
	lastCl: number

	readonly branchGraph: BranchGraphInterface
	//readonly edges: Map<string, EdgeBot>
	hasEdge(branchName: BranchArg): boolean
	getEdgeIPCControls(branchName: BranchArg): IPCControls | null
	getImmediateEdge(branchName: BranchArg): EdgeBotInterface | null

	getNumConflicts(): number
	reparseOutstandingSyntaxErrorsForRetry(): Promise<number>
	// withSlackLinks: look up each conflict's Slack threads
	applyStatus(status: BranchStatus, withSlackLinks?: boolean): Promise<void>

}

// queued change vs reconsider:

//  reconsider is the name of user facing 'queue change' operation, but also the top level call to add to the queue,
//  used by stomp etc.

// slightly sneaky that since NodeBot.reconsider's additional args are optional, it fulfils both of these, i.e.
// implements the base bot reconsider function, and it also the 'queue change' function.

// ReconsiderArgs are the additional args used by stomp etc. I'm adding commandOverride to them, even though that's a
// slightly different pattern (unless it breaks something)

export type ReconsiderArgs = {
	additionalFlags: string[]
	workspace: string
	targetBranchName: string
	description: string
	commandOverride: string
	shelfCl: number // submit_shelf: the resolver's shelf
	resolvedBy: string // submit_shelf: an automated resolver's name for the description
	resolverDescription: string // submit_shelf: the shelf's description when queued, the merge's text in place of the source change's
	acceptPartial: boolean // submit_shelf: the shelf is the whole resolution, even if it leaves files of the CL out
}

export type QueuedChange = Partial<ReconsiderArgs> & {
	cl: number
	who: string
	timestamp: number
	caller?: Caller // the request that queued it, so its merge's p4 commands are put down to that caller
}
