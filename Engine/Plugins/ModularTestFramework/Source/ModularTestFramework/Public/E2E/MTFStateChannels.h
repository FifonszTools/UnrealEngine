// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreGlobals.h"
#include "CoreTypes.h"
#include "E2E/MTFWireMessages.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#include <atomic>

class UScriptStruct;

// State channels: a worker fills a registered struct each frame and pushes it to the controller, so the controller reads worker state from a cache instead of a blocking op per read.
// Snapshots also ride in every op reply, so state read after an op already reflects it; an op can skip them (SkipReplySnapshot) or attach the older payloads only (ReplyOlderSnapshotsOnly).
// Controller side: UMTFServerRole/UMTFClientRole::DrainStatePushes.
//
// Contract
// - A snapshot is always the whole struct, never a delta. Keep everything a test step judges together in one channel; all channels pushed in one worker frame share one message and WorkerFrame.
//   A channel with FillOlder can put several snapshots in that message (and in an op reply), in sequence order, its Fill snapshot last when the Fill is present (DropReplyFill and ReplyOlderSnapshotsOnly leave it out of a reply).
// - When a channel pushes: MaxPushHz and MTF.E2E.StatePushMaxHz cap the rate; bPushOnlyWhenDirty pushes only after MarkDirty (MarkDirtyFromAnyThread off the game thread); MarkDirty(true) is important
//   and pushes inside the interval; ShouldSend replaces these rules per channel. The first snapshot and keep-alives are always sent; an op reply carries snapshots unless the op calls SkipReplySnapshot or ReplyOlderSnapshotsOnly.
// - Keep-alive: per role push stream, not per channel. A stream silent for MTF.E2E.StateKeepAliveSeconds sends a message without states that names the last MessageSequence. It flows only while the role has a channel.
// - MultiProcess: every message of a worker's push stream carries a MessageSequence. A lost message is fetched from the worker's history as a whole (the channels of one frame stay together); what is still lost is skipped and counted.
// - An op reply names AfterMessageSequence (the last push message sent before its snapshot); the controller holds the reply states until that message has arrived. A deferred reply is sent after the frame's push, so it names that push.
// - InProcess: no wire. Channels set inside a role's ops fill the role's own buffers: a snapshot with every op reply, and a frame push at the end of each editor frame and after each staged tick inside a wait
//   (one per GFrameCounter value). Nothing is lost, so no repair.
// - Reading: DrainStatePushes, GetStatePushSequence, GetSecondsSinceStatePush, GetStatePushWorkerFrame (frame of the newest state; does not move while a dirty-only channel is clean), and UMTFEnv::WaitForStatePush.

// What a channel's ShouldSend callback sees. Plain values the worker already has; computing them costs nothing.
struct FMTFStateChannelSendContext
{
	bool bDirty = false;

	// MarkDirty(true) was called since the last send.
	bool bImportantDirty = false;

	// The frame push schedule of the channel (MaxPushHz and MTF.E2E.StatePushMaxHz) allows a push now.
	bool bIntervalDue = false;

	// Since the channel was last snapshotted (frame push or op reply).
	double SecondsSinceLastSend = 0.0;
	int32 FramesSinceLastSend = 0;

	int64 WorkerFrame = 0;
};

enum class EMTFStateChannelSendDecision : uint8
{
	// Send nothing this frame; the dirty marks stay.
	Skip,

	// Send the whole struct, unless MTF.E2E.StatePushMaxHz holds it back.
	Send,

	// Send the whole struct even inside the MaxPushHz interval and above the MTF.E2E.StatePushMaxHz floor (the schedule is unchanged).
	SendImportant
};

struct FMTFStateChannelSettings
{
	// Most frame pushes per second; 0 pushes every worker frame. MTF.E2E.StatePushMaxHz lowers it for every channel. Pushes follow a fixed schedule, so a hitch causes no burst.
	double MaxPushHz = 0.0;

	// Also snapshot the channel into every op reply to the subscribing controller. A reply snapshot clears the dirty mark.
	bool bAttachToReplies = true;

	// Frame pushes only after FMTFStateChannelHandle::MarkDirty (the first snapshot is always sent). While the channel is clean the worker still sends keep-alives
	// (MTF.E2E.StateKeepAliveSeconds), so readers do not see a stall. MTF.E2E.StatePushDirtyOnly 0 ignores this and pushes as if always dirty.
	bool bPushOnlyWhenDirty = false;

	// Optional, like a movement component deciding whether a move can be combined: called on the game thread once per frame per channel, after the first snapshot,
	// and replaces the dirty and MaxPushHz rules of that channel. Must be cheap: read flags and counters only (no world queries, no allocation); heavy work belongs in Fill.
	// Always sent regardless: the first snapshot and the stream keep-alive (op reply snapshots too, unless the op skips them). Unset: the built-in rules.
	TFunction<EMTFStateChannelSendDecision(const FMTFStateChannelSendContext& Context)> ShouldSend;

	// Optional, for a worker that kept states it did not push (e.g. to replay them on request): called on the game thread before Fill whenever the channel
	// is snapshotted (frame push or op reply), again until it returns false. Each true sends OutState (a default-constructed struct) as one more snapshot, before
	// the Fill snapshot and with the same WorkerFrame; put the state's own frame or time in the struct. Returns false without touching OutState. It changes no
	// push decision: mark the channel important to get the visit. Must be cheap when it returns false.
	// One visit takes at most 256 older snapshots per channel (a guard against a FillOlder that never returns false, logged as a Warning); the channel is marked dirty and important again, so the rest follows on the next frame push visit.
	TFunction<bool(void* OutState)> FillOlder;
};

namespace UE::MTF
{
	// Shared by a channel and its handles; starts dirty so the first snapshot is sent.
	struct FMTFStateChannelDirtyFlag
	{
		bool bDirty = true;
		bool bImportant = false;

		// Set by FMTFStateChannelHandle::MarkDirtyFromAnyThread; the worker's end-of-frame decision moves it into bDirty. Kept apart so the game-thread MarkDirty stays a plain flag set.
		std::atomic<bool> bDirtyFromAnyThread{false};
	};

	namespace Private
	{
		struct FStateChannelHandleAccess;
	}
}

// Filled by the SetStateChannel overloads that take a handle.
struct FMTFStateChannelHandle
{
	// Game thread. Call where the owner changes the state of a channel with bPushOnlyWhenDirty (set a flag where it changes, do not compare values).
	// The channel is pushed at the end of the frame once its MaxPushHz interval has elapsed; bImportant pushes at the end of this frame even inside the interval
	// (the interval schedule is unchanged). A no-op once the channel is cleared, replaced or reset. The handle may be copied, kept or destroyed on any thread, also after the channel is gone.
	void MarkDirty(bool bImportant = false) const
	{
		checkSlow(IsInGameThread());
		if (const TSharedPtr<UE::MTF::FMTFStateChannelDirtyFlag, ESPMode::ThreadSafe> Flag = DirtyFlag.Pin())
		{
			Flag->bDirty = true;
			Flag->bImportant = Flag->bImportant || bImportant;
		}
	}

	// Any thread, for state recorded off the game thread (e.g. metrics). Like MarkDirty(false), taken up at the end of the next game frame. A no-op once the channel is cleared, replaced or reset.
	void MarkDirtyFromAnyThread() const
	{
		if (const TSharedPtr<UE::MTF::FMTFStateChannelDirtyFlag, ESPMode::ThreadSafe> Flag = DirtyFlag.Pin())
		{
			Flag->bDirtyFromAnyThread.store(true, std::memory_order_release);
		}
	}

	// False before the channel is set and after it is cleared or replaced.
	bool IsValid() const
	{
		return DirtyFlag.IsValid();
	}

private:
	friend struct UE::MTF::Private::FStateChannelHandleAccess;

	// Thread safe reference counts: a handle held by a UObject can be destroyed by the garbage collector off the game thread while the game thread clears the channel.
	TWeakPtr<UE::MTF::FMTFStateChannelDirtyFlag, ESPMode::ThreadSafe> DirtyFlag;
};

// When a channel's frame push is due. Public so the rate and dirty rules can be tested without a worker (like FMTFStatePushBuffer).
struct FMTFStateChannelPushClock
{
	// Seconds between pushes for a channel's MaxPushHz and the global floor (MTF.E2E.StatePushMaxHz): the lower rate wins; 0 when neither is set.
	MODULARTESTFRAMEWORK_API static double GetIntervalSeconds(double ChannelMaxPushHz, double FloorMaxPushHz);

	// bDirtyTracked channels push only while bDirty. A push is due when IntervalSeconds is 0 or has elapsed; bImportant makes a dirty channel due inside the interval, dirty-tracked or not.
	MODULARTESTFRAMEWORK_API bool IsPushDue(bool bDirtyTracked, bool bDirty, bool bImportant, double IntervalSeconds, double NowSeconds) const;

	// A frame push was sent. Schedules the next one IntervalSeconds after the last due time, or after Now when more than one interval behind (no catch-up burst).
	// A push inside the interval (important) leaves the schedule unchanged.
	MODULARTESTFRAMEWORK_API void NoteFramePush(double IntervalSeconds, double NowSeconds);

private:
	double NextDueSeconds = 0.0;
};

// One worker push stream (all channels that push to one controller): when it last sent anything. A keep-alive is due after KeepAliveSeconds of silence.
struct FMTFStatePushStreamClock
{
	bool IsKeepAliveDue(double KeepAliveSeconds, double NowSeconds) const
	{
		return (KeepAliveSeconds > 0.0) && ((NowSeconds - LastSentSeconds) >= KeepAliveSeconds);
	}

	// A frame push, reply snapshot or keep-alive was sent.
	void NoteSent(double NowSeconds)
	{
		LastSentSeconds = NowSeconds;
	}

private:
	double LastSentSeconds = 0.0;
};

// Controller side: the received snapshots of one channel of one worker, in sequence order. Not thread safe; the wire session guards it. Public so the ordering rules can be tested without a worker.
// Lost messages are found by FMTFStatePushStreamTracker, not here; the per-channel Sequence only orders states and drops replays.
struct FMTFStatePushBuffer
{
	// Inserts State in sequence order and returns true. Returns false for a sequence already drained or already pending. NowSeconds must be above 0.
	MODULARTESTFRAMEWORK_API bool Add(FMTFStatePushPayload&& State, double NowSeconds);

	// Moves every pending state into OutStates, in sequence order, and returns how many.
	MODULARTESTFRAMEWORK_API int32 Drain(TArray<FMTFStatePushPayload>& OutStates);

	// The worker's push stream sent something (states or a keep-alive): refreshes the age, so a clean channel is not read as stalled.
	MODULARTESTFRAMEWORK_API void NoteRolePush(double NowSeconds);

	// Seconds since a state arrived or the worker's push stream last sent anything. TNumericLimits<double>::Max() before the first received state.
	MODULARTESTFRAMEWORK_API double GetSecondsSinceReceive(double NowSeconds) const;

	// Test end: drops every state and the age, like a new buffer, but keeps the highest sequence seen (drained or not) as drained, so a late push of the old test is still dropped.
	MODULARTESTFRAMEWORK_API void ClearKeepSequenceFloor();

	// 0 before the first drain.
	int64 GetLastDrainedSequence() const { return LastDrainedSequence; }

	// 0 before the first received state.
	int64 GetLatestSequence() const { return LatestSequence; }

	// WorkerFrame of the state with GetLatestSequence (drained or not); 0 before the first received state.
	int64 GetLatestWorkerFrame() const { return LatestWorkerFrame; }

	int32 GetPendingCount() const { return Pending.Num(); }

private:
	// Ascending by Sequence, all above LastDrainedSequence.
	TArray<FMTFStatePushPayload> Pending;
	int64 LastDrainedSequence = 0;
	int64 LatestSequence = 0;
	int64 LatestWorkerFrame = 0;
	double LastReceiveSeconds = 0.0;
	double LastRolePushSeconds = 0.0;
};

// Controller side: which push messages of one worker stream arrived. A hole in the MessageSequence is a lost message the worker still has in its history.
// Not thread safe; the wire session guards it. Public so the loss rules can be tested without a worker. A worker numbers its messages to one controller
// from 1 for its whole process life (per-test clears and worker resets keep counting), so the tracker of a recycled warm worker stays valid; the wire session removes it only for a killed worker.
struct FMTFStatePushStreamTracker
{
	// A reliable message that is only reordered arrives well within this; a longer gap needs the worker's history.
	static constexpr double GapRepairSeconds = 0.1;

	// Messages a worker keeps per stream for repair. A missing message this far behind the newest known one is given up at once (SkipGap reports it).
	static constexpr int64 WorkerHistorySize = 64;

	enum class EGap : uint8
	{
		// Nothing known is missing.
		None,

		// Something is missing for less than GapRepairSeconds. Hold every channel of the worker, so they stay frame-consistent.
		Waiting,

		// Missing for longer: fetch the messages after GetLastContiguousSequence from the worker, then SkipGap what is still missing.
		Stale
	};

	// A message with States arrived. Returns false for a replay (already received, or settled by ForgetKnownMessages): the caller drops its states.
	MODULARTESTFRAMEWORK_API bool NoteMessage(int64 MessageSequence);

	// A keep-alive names the last message the worker sent; one that did not arrive is a gap.
	MODULARTESTFRAMEWORK_API void NoteKeepAlive(int64 MessageSequence);

	// NowSeconds must be above 0.
	MODULARTESTFRAMEWORK_API EGap CheckGap(double NowSeconds);

	// Gives up on the messages still missing and returns how many there were, with those already given up for being older than the worker's history.
	MODULARTESTFRAMEWORK_API int64 SkipGap();

	// Reply snapshots taken after push message AfterMessageSequence. Returns true when that message has not arrived: the states move into the tracker (and the message counts as known, so
	// a lost one is found like a keep-alive finds it). Returns false, states untouched, when the caller can add them now.
	MODULARTESTFRAMEWORK_API bool HoldReplyStates(int64 AfterMessageSequence, TArray<FMTFStatePushPayload>& InOutStates);

	// Moves the held reply states whose message has arrived or been skipped to OutStates, oldest first. Call after NoteMessage and SkipGap.
	MODULARTESTFRAMEWORK_API void ReleaseReplyStates(TArray<FMTFStatePushPayload>& OutStates);

	// Test end: everything known so far is settled and a replay of it is dropped; held reply states are dropped. The worker keeps counting.
	void ForgetKnownMessages()
	{
		SkipGap();
		HeldReplies.Reset();
	}

	// The newest message such that it and every one before it arrived; 0 before the first.
	int64 GetLastContiguousSequence() const { return LastContiguousSequence; }

private:
	void SkipMessagesOutOfWorkerHistory();

	int64 LastContiguousSequence = 0;
	int64 KnownLatestSequence = 0;

	// Missing messages given up for being older than WorkerHistorySize, not yet returned by SkipGap.
	int64 OutOfHistoryMissingCount = 0;

	// Received messages above LastContiguousSequence + 1, ascending.
	TArray<int64, TInlineAllocator<4>> ReceivedAhead;

	// When a check first saw the current gap; 0 when there is none.
	double GapSinceSeconds = 0.0;

	struct FHeldReply
	{
		int64 AfterMessageSequence = 0;
		TArray<FMTFStatePushPayload> States;
	};

	TArray<FHeldReply> HeldReplies;
};

namespace UE::MTF
{
	// Worker side, game thread. Call from inside a remote op: pushes go to the controller that sent the op. On an InProcess role, call from inside any op of that role
	// (handler stub, RunInline, Invoke, InvokeOpByName): the states go to the role's own buffers, read with the role's DrainStatePushes. Struct must be a native USTRUCT.
	// Fill writes the current state into a default-constructed struct. Replaces an existing channel of the same name. Fill must not set or clear channels.
	// Returns false when MTF.E2E.StatePush is 0 (on InProcess also MTF.InProcess.StatePush) or when not called from inside an op, so callers stay on polling.
	MODULARTESTFRAMEWORK_API bool SetStateChannel(FName Channel, const UScriptStruct* Struct, TFunction<void(void* OutState)> Fill, const FMTFStateChannelSettings& Settings = FMTFStateChannelSettings());

	// Also fills OutHandle for MarkDirty (reset when this returns false). A later SetStateChannel or ClearStateChannel of the same name makes the handle a no-op.
	MODULARTESTFRAMEWORK_API bool SetStateChannel(FName Channel, const UScriptStruct* Struct, TFunction<void(void* OutState)> Fill, const FMTFStateChannelSettings& Settings, FMTFStateChannelHandle& OutHandle);

	template <typename TState>
	bool SetStateChannel(FName Channel, TFunction<void(TState& OutState)> Fill, const FMTFStateChannelSettings& Settings = FMTFStateChannelSettings())
	{
		if (!Fill)
		{
			return false;
		}

		return SetStateChannel(Channel, TState::StaticStruct(), [Fill = MoveTemp(Fill)](void* OutState)
		{
			Fill(*static_cast<TState*>(OutState));
		}, Settings);
	}

	template <typename TState>
	bool SetStateChannel(FName Channel, TFunction<void(TState& OutState)> Fill, const FMTFStateChannelSettings& Settings, FMTFStateChannelHandle& OutHandle)
	{
		if (!Fill)
		{
			OutHandle = FMTFStateChannelHandle();
			return false;
		}

		return SetStateChannel(Channel, TState::StaticStruct(), [Fill = MoveTemp(Fill)](void* OutState)
		{
			Fill(*static_cast<TState*>(OutState));
		}, Settings, OutHandle);
	}

	// Worker side: anywhere. InProcess role: inside an op of that role.
	MODULARTESTFRAMEWORK_API void ClearStateChannel(FName Channel);

	// Kill switch MTF.E2E.StatePush (default on).
	MODULARTESTFRAMEWORK_API bool IsStatePushEnabled();

	// Game thread. The seconds of the last end-of-frame push visit (decisions, fills, snapshot serialize and send of every channel, InProcess roles included) and its number
	// (1 for the first, 0 before one); an InProcess wait tick's push counts as a visit too. A reader adds a visit once by its number. For stats only: it changes no push.
	MODULARTESTFRAMEWORK_API double GetLastEndFramePushSeconds(uint64& OutVisitIndex);

	// Game thread. True while a channel's Fill runs for an op reply's snapshot, false for the end-of-frame push. A Fill that reuses a state
	// made earlier in the frame fills fresh here: the op ran after it.
	MODULARTESTFRAMEWORK_API bool IsTakingReplySnapshot();

	// Game thread, inside an op body: this op's reply attaches no state channel snapshot (the end-of-frame push and its dirty marks are unchanged).
	// It belongs to this op only: a deferred reply applies it when it completes; InProcess, an op this op calls on another role keeps its own reply. Outside an op (also in a Fill): ignored with a warning.
	MODULARTESTFRAMEWORK_API void SkipReplySnapshot();

	// Game thread, inside a channel's Fill that runs for an op reply (IsTakingReplySnapshot), before it returns: this reply attaches no Fill snapshot for the channel, no sequence
	// number is used, and the channel's dirty marks stay for the end-of-frame push. Ignored outside a reply Fill. The Fill owner keeps what it would have consumed.
	// FillOlder snapshots run before the Fill and stay in the reply: they are kept states, not the current one.
	MODULARTESTFRAMEWORK_API void DropReplyFill();

	// Game thread, inside an op body: this op's reply attaches the older payloads only (what the channels' FillOlder add), no fresh snapshot of the channel's
	// state, and the channel's dirty flag stays set. It applies to the whole reply: every channel attached to it, not one channel. For an op that answers served kept states.
	// It belongs to this op only, like SkipReplySnapshot.
	MODULARTESTFRAMEWORK_API void ReplyOlderSnapshotsOnly();

	// Controller side, game thread (UObject paths resolve through FObjectAndNameAsStringProxyArchive).
	// bUnversioned must match how Payload was written; for pushed snapshots use the FMTFStatePushPayload overload.
	MODULARTESTFRAMEWORK_API bool UnmarshalStatePayload(const UScriptStruct* Struct, const TArray<uint8>& Payload, void* OutState, bool bUnversioned = false);

	// Also returns false, with a warning once per struct and received hash, for an unversioned snapshot whose SchemaHash differs from Struct's.
	MODULARTESTFRAMEWORK_API bool UnmarshalStatePayload(const UScriptStruct* Struct, const FMTFStatePushPayload& Snapshot, void* OutState);

	template <typename TState>
	bool UnmarshalStatePayload(const TArray<uint8>& Payload, TState& OutState, bool bUnversioned = false)
	{
		return UnmarshalStatePayload(TState::StaticStruct(), Payload, &OutState, bUnversioned);
	}

	template <typename TState>
	bool UnmarshalStatePayload(const FMTFStatePushPayload& Snapshot, TState& OutState)
	{
		return UnmarshalStatePayload(TState::StaticStruct(), Snapshot, &OutState);
	}

	// Game thread, cached per struct. Hash of the property names, types and order, recursing into nested structs, containers and enums.
	// The same in every process of one build; unlike UStruct::GetSchemaHash it also exists without editor-only data (cooked clients). Names count in lower case.
	MODULARTESTFRAMEWORK_API uint32 GetStateSchemaHash(const UScriptStruct* Struct);

#if !UE_BUILD_SHIPPING
	// Test seam, worker side: the next Count state push messages are numbered and kept in the history but not sent, like lost messages.
	MODULARTESTFRAMEWORK_API void DropNextStatePushMessagesForTest(int32 Count);

	// Test seam, worker side: what a worker reset does to the state channels (drops every channel, numbering keeps counting).
	MODULARTESTFRAMEWORK_API void ResetWorkerStateChannelsForTest();

	// Test seams, controller side, counting since process start: push messages fetched from a worker's history after a loss, and reply states dropped because their op was no longer pending (or the worker was rejected).
	MODULARTESTFRAMEWORK_API int32 GetRepairedStatePushMessageCountForTest();
	MODULARTESTFRAMEWORK_API int32 GetIgnoredReplyStateCountForTest();

	// Test seam, controller side: handles a reply of a pending op from a rejected (killed) worker address that carries one state and says the worker has state channels.
	// Returns false when no wire session is active. bOutChannelPushNoted tells whether the reply told the controller to reset worker channels (it must not).
	MODULARTESTFRAMEWORK_API bool InjectRejectedSenderOpReplyForTest(bool& bOutChannelPushNoted);

	// Test seams: the hash of one name, the schema hash without the top struct's own name (so two structs can differ by property order only), and a reset of the once-per-mismatch warning memory.
	MODULARTESTFRAMEWORK_API uint32 GetStateSchemaNameHashForTest(const FString& Name);
	MODULARTESTFRAMEWORK_API uint32 GetStateSchemaHashIgnoringStructNameForTest(const UScriptStruct* Struct);
	MODULARTESTFRAMEWORK_API void ResetStateSchemaWarningsForTest();
#endif
}
