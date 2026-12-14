// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "IMessageContext.h"
#include "Misc/Guid.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FMessageEndpoint;
struct FMTFStatePushPayload;
struct FMTFWorkerStatePush;

namespace UE::MTF::Private
{
	struct FMTFLocalStateChannels;
}

// Worker-side state channel registry hooks for FMTFWorkerEndpoint. Game thread only.
namespace UE::MTF::Private
{
	// Set around each remote op's execution: SetStateChannel calls inside the op push to this controller.
	class FMTFStatePushOpScope
	{
	public:
		FMTFStatePushOpScope(const TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe>& InEndpoint, const FMessageAddress& InSender, const FGuid& InSessionGuid, FName InRoleTag);
		~FMTFStatePushOpScope();

		FMTFStatePushOpScope(const FMTFStatePushOpScope&) = delete;
		FMTFStatePushOpScope& operator=(const FMTFStatePushOpScope&) = delete;

		TWeakPtr<FMessageEndpoint, ESPMode::ThreadSafe> Endpoint;
		FMessageAddress Sender;
		FGuid SessionGuid;
		FName RoleTag;
		// SkipReplySnapshot / ReplyOlderSnapshotsOnly called inside this op: they apply to this op's reply only (a parked reply carries them in FMTFPendingReply).
		bool bSkipReplySnapshot = false;
		bool bReplyOlderOnly = false;

	private:
		FMTFStatePushOpScope* PreviousScope = nullptr;
	};

	// The innermost remote op scope, or null outside a remote op.
	FMTFStatePushOpScope* GetCurrentStatePushOpScope();

	enum class EMTFOpReplyFlag : uint8
	{
		SkipSnapshot,
		OlderOnly
	};

	// Game thread. Sets Flag on the op whose reply comes next: the remote op scope on a worker, else the InProcess role's outermost running op.
	// Outside an op (no scope, a wait tick, a frame push Fill) it is ignored with a warning: no other op's reply may take it.
	void SetCurrentOpReplyFlag(EMTFOpReplyFlag Flag);

	// Snapshots every channel that attaches to replies and targets Sender, as the reply flags of the current op scope ask. OutAfterMessageSequence is set to the last push message sent to Sender, also when OutStates got none (the controller then treats it like a keep-alive).
	void FillStateChannelsForReply(const FMessageAddress& Sender, TArray<FMTFStatePushPayload>& OutStates, int64& OutAfterMessageSequence);

	// The last push message sent to Sender (0 before the first). A deferred reply names it when it is sent, after the frame's push.
	int64 GetLastStatePushMessageSequence(const FMessageAddress& Sender);

	// Push messages kept for gap repair, sent to the controller whose op is running, with a MessageSequence after AfterMessageSequence, oldest first. Empty outside a remote op.
	TArray<FMTFWorkerStatePush> GetStatePushMessagesSince(int64 AfterMessageSequence);

	// The worker's end-of-frame work, in the order it runs. One OnEndFrame binding runs the steps that are set, so the order never depends on which step was set first.
	// Deferred replies come first: a reply snapshot is taken before the frame's push, like the after-op snapshot of an InProcess op (which runs inside the frame). Both carry the same WorkerFrame
	// (GFrameCounter, which is bumped after OnEndFrame), and the push of that frame already sees the state the completed wait left.
	// The finished replies are sent last, after the push, so each names the frame's push message and the controller holds the reply states until that message has arrived.
	enum class EMTFWorkerEndFrameStep : uint8
	{
		DeferredReplies,
		StatePush,
		SendDeferredReplies,
		Count
	};

	using FMTFWorkerEndFrameStepFn = void (*)();

	// Game thread. Sets (or with nullptr clears) a step. The binding exists only while a step is set. A step may clear itself while it runs.
	void SetWorkerEndFrameStep(EMTFWorkerEndFrameStep Step, FMTFWorkerEndFrameStepFn Callback);

	// Drops every channel and the push history (worker reset or shutdown). Sequences, per channel and per push stream, keep counting up.
	void ResetWorkerStateChannels();

	// The worker has a channel the test-end reset (ClearWorkerStateChannelsKeepMetrics) must clear. Every op reply carries it (FMTFOpReply::bWorkerHasStateChannels).
	bool HasWorkerStateChannelsOtherThanMetrics();

	// Test end (ResetMetrics op): drops every channel except the metrics channel, so a test never inherits the previous test's channels. Sequences keep counting up.
	void ClearWorkerStateChannelsKeepMetrics();

	// InProcess roles: the channels of one role and the states it received, with no wire. A null Local (the role never ran an op) acts like a role without channels. Game thread.

	// MTF.E2E.StatePush and MTF.InProcess.StatePush are both on.
	bool IsInProcessStatePushEnabled();

	TSharedPtr<FMTFLocalStateChannels> MakeLocalStateChannels();

	// Test end or role teardown: drops the channels and the undrained states. Sequences keep counting up, like ClearWorkerStateChannelsKeepMetrics.
	void ClearLocalStateChannels(FMTFLocalStateChannels& Local);

	int32 DrainLocalStatePushes(FMTFLocalStateChannels* Local, FName Channel, TArray<FMTFStatePushPayload>& OutStates);
	int64 GetLocalStatePushSequence(const FMTFLocalStateChannels* Local, FName Channel);
	int64 GetLocalStatePushWorkerFrame(const FMTFLocalStateChannels* Local, FName Channel);
	double GetSecondsSinceLocalStatePush(const FMTFLocalStateChannels* Local, FName Channel);

	// InProcess waits tick the worlds without OnEndFrame, so the backend calls this after each staged-world tick, before it bumps GFrameCounter: the push of a wait tick is stamped like an end-of-frame push.
	// Skipped while a Fill runs, and when this frame already pushed. Costs a bool and an array check when no role has channels. Game thread.
	void RunLocalStatePushFrameEnd();

	// InProcess: around a DeferReplyUntil or op schedule wait, which ticks the worlds inside the op. While it waits, no op runs: an op the ticks call (tick handler, OnPostWorldsTicked)
	// is an outermost op with its own reply snapshot, and SetStateChannel outside an op returns false, as on a worker. RunAsWaitingOp runs the wait's predicate as the waiting op.
	// Limit: only the waiting role is suspended. In an A op -> B op that waits, A keeps its depth, so an A op a tick calls inside the wait takes no own reply snapshot (A's outer op does).
	class FMTFLocalWaitScope
	{
	public:
		FMTFLocalWaitScope();
		~FMTFLocalWaitScope();

		FMTFLocalWaitScope(const FMTFLocalWaitScope&) = delete;
		FMTFLocalWaitScope& operator=(const FMTFLocalWaitScope&) = delete;

		bool RunAsWaitingOp(TFunctionRef<bool()> Predicate) const;

	private:
		FMTFLocalStateChannels* Owner = nullptr;
		int32 OwnerOpDepth = 0;
	};
}
