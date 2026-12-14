// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "E2E/MTFWorkerEndpoint.h"

#include "Async/Async.h"
#include "E2E/MTFDeferredReply.h"
#include "E2E/MTFE2ELog.h"
#include "E2E/MTFOpStats.h"
#include "E2E/MTFWireMessages.h"
#include "E2E/MTFWorkerDeferredOpsInternal.h"
#include "E2E/MTFWorkerEndpointTestHook.h"
#include "E2E/MTFWorkerStateChannels.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "MTFTimeoutTypes.h"
#include "Templates/UnrealTemplate.h"

namespace UE::MTF::Private
{
	// Body for FMTFDeferredOpQueue::Schedule. Goes through RunOrDeferOp so a late op keeps the PostLoad guard and its place behind the deferred ops.
	static TFunction<void()> MakeScheduledOpBody(TFunction<void()> RunOp, bool bAcked)
	{
		return [RunOp = MoveTemp(RunOp), bAcked]() mutable
		{
			RunOrDeferOp([RunOp = MoveTemp(RunOp), bAcked]() mutable
			{
				TGuardValue<bool> AckedGuard(bRunningAckedOp, bAcked);
				RunOp();
			});
		};
	}
}

#if !UE_BUILD_SHIPPING
namespace UE::MTF
{
	void RunOrDeferOpForTest(TFunction<void()> RunOp)
	{
		Private::RunOrDeferOp(MoveTemp(RunOp));
	}

	TFunction<void()> MakeScheduledOpBodyForTest(TFunction<void()> RunOp, bool bAcked)
	{
		return Private::MakeScheduledOpBody(MoveTemp(RunOp), bAcked);
	}

	bool IsRunningAckedOpForTest()
	{
		return Private::bRunningAckedOp;
	}

	void DrainDeferredOpsForTest()
	{
		Private::DrainDeferredOps();
	}
}
#endif

namespace UE::MTF::Private
{
	// Game thread only. One worker endpoint per process.
	static FMTFDeferredOpQueue WorkerDeferQueue;
	static TWeakPtr<FMTFWorkerEndpoint, ESPMode::ThreadSafe> DeferOwner;
	static FDelegateHandle DeferBeginFrameHandle;
	static bool bWarnedDeferredRepliesOff = false;

	// Replies whose wait finished this frame, snapshots already attached; sent by the SendDeferredReplies step after the state push.
	struct FFinishedReply
	{
		FMessageAddress Sender;
		FMTFOpReply Reply;
	};
	static TArray<FFinishedReply> FinishedReplies;

	static void UnbindDeferredFrameHooks()
	{
		if (DeferBeginFrameHandle.IsValid())
		{
			FCoreDelegates::OnBeginFrame.Remove(DeferBeginFrameHandle);
			DeferBeginFrameHandle.Reset();
		}
		SetWorkerEndFrameStep(EMTFWorkerEndFrameStep::DeferredReplies, nullptr);
	}

	static double GetDeferAckSeconds(double TimeoutSeconds, int64 TimeoutFrames);

	static void SendOpDeferredAck(const TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe>& LocalEndpoint, const FMessageAddress& Sender, const FGuid& SessionGuid, int32 CorrelationId, double TimeoutSeconds)
	{
		FMTFOpDeferred* Ack = FMessageEndpoint::MakeMessage<FMTFOpDeferred>();
		Ack->SessionGuid = SessionGuid;
		Ack->CorrelationId = CorrelationId;
		Ack->TimeoutSeconds = TimeoutSeconds;
		// Reliable: a lost ack leaves the controller on its normal cap and its resend is dropped as in flight.
		LocalEndpoint->Send(Ack, EMessageFlags::Reliable, nullptr, TArray<FMessageAddress>{Sender}, FTimespan::Zero(), FDateTime::MaxValue());
	}
}

bool FMTFWorkerEndpoint::TryParkDeferredReply(const TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe>& LocalEndpoint, const FMessageAddress& Sender, UE::MTF::Private::FMTFOpDeferScope& DeferScope, FMTFOpReply& ReplyValue, FName OpName, int32 ArgBytes, double ReceiveSeconds, double RunStartSeconds)
{
	if (DeferScope.HasError())
	{
		ReplyValue.bSucceeded = false;
		ReplyValue.ErrorText = DeferScope.GetErrorText();
		return false;
	}

	if (!DeferScope.IsDeferred() || !ReplyValue.bSucceeded)
	{
		return false;
	}

	const UE::MTF::FMTFDeferOptions Options = DeferScope.GetOptions();
	const double NowSeconds = FPlatformTime::Seconds();
	const double TimeoutSeconds = UE::MTF::Private::ResolveDeferTimeoutSeconds(Options.TimeoutSeconds, Options.TimeoutFrames, DeferScope.GetDeadlineSeconds(), NowSeconds - ReceiveSeconds);

	UE::MTF::Private::FMTFPendingReply Entry;
	Entry.CorrelationId = ReplyValue.CorrelationId;
	Entry.Sender = Sender;
	Entry.Reply = MoveTemp(ReplyValue);
	Entry.Label = Options.Label;
	Entry.StartFrame = static_cast<int64>(GFrameCounter);
	Entry.StartSeconds = NowSeconds;
	Entry.TimeoutSeconds = UE::MTF::AreTimeoutsSuppressed() ? 0.0 : TimeoutSeconds;
	Entry.TimeoutFrames = Options.TimeoutFrames;
	Entry.bLastEvalFailuresOnly = Options.bLastEvalFailuresOnly;
	Entry.OpName = OpName;
	Entry.ArgBytes = ArgBytes;
	Entry.ReceiveSeconds = ReceiveSeconds;
	Entry.RunStartSeconds = RunStartSeconds;
	Entry.BodySeconds = NowSeconds - RunStartSeconds;
	// The op scope ends before the reply completes: its reply flags go with the reply. Predicate runs get their own scope, so they set none.
	if (const UE::MTF::Private::FMTFStatePushOpScope* OpScope = UE::MTF::Private::GetCurrentStatePushOpScope())
	{
		Entry.bSkipReplySnapshot = OpScope->bSkipReplySnapshot;
		Entry.bReplyOlderOnly = OpScope->bReplyOlderOnly;
	}

	const FGuid CapturedSessionGuid = SessionGuid;
	const FName CapturedRoleTag = RoleTag;
	Entry.Predicate = [UserPredicate = DeferScope.TakePredicate(), LocalEndpoint, Sender, CapturedSessionGuid, CapturedRoleTag]() -> bool
	{
		UE::MTF::Private::FMTFStatePushOpScope StatePushScope(LocalEndpoint, Sender, CapturedSessionGuid, CapturedRoleTag);
		return UserPredicate();
	};

	const int32 CorrelationId = Entry.CorrelationId;
	UE::MTF::Private::WorkerDeferQueue.AddPending(MoveTemp(Entry));
	UE::MTF::Private::DeferOwner = AsWeak();
	EnsureDeferredFrameHooks();

	UE::MTF::Private::SendOpDeferredAck(LocalEndpoint, Sender, SessionGuid, CorrelationId, UE::MTF::Private::GetDeferAckSeconds(TimeoutSeconds, Options.TimeoutFrames));

	UE_LOGF(LogMTFE2EProc, Log, "Worker: op reply deferred correlation=%d label=%ls timeout=%.1fs frames=%d", CorrelationId, *Options.Label, TimeoutSeconds, Options.TimeoutFrames);
	return true;
}

void FMTFWorkerEndpoint::RunOpOnGameThreadMaybeScheduled(TFunction<void()> RunOp, int64 RunAtFrame, int32 RunAfterFrames, int32 CorrelationId, const FMessageAddress& Sender)
{
	if ((RunAtFrame <= 0) && (RunAfterFrames <= 0))
	{
		UE::MTF::Private::RunOpOnGameThread(MoveTemp(RunOp));
		return;
	}

	TWeakPtr<FMTFWorkerEndpoint, ESPMode::ThreadSafe> WeakSelf = AsWeak();
	AsyncTask(ENamedThreads::GameThread, [WeakSelf, RunOp = MoveTemp(RunOp), RunAtFrame, RunAfterFrames, CorrelationId, Sender]() mutable
	{
		TSharedPtr<FMTFWorkerEndpoint, ESPMode::ThreadSafe> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		if (!UE::MTF::Private::AreDeferredRepliesEnabled())
		{
			if (!UE::MTF::Private::bWarnedDeferredRepliesOff)
			{
				UE::MTF::Private::bWarnedDeferredRepliesOff = true;
				UE_LOGF(LogMTFE2EProc, Warning, "Worker: MTF.E2E.DeferredReplies is off; ops run on arrival and ignore their frame schedule");
			}
			UE::MTF::Private::RunOpOnGameThread(MoveTemp(RunOp));
			return;
		}

		const int64 ArrivalFrame = static_cast<int64>(GFrameCounter);
		const int64 TargetFrame = UE::MTF::Private::FMTFDeferredOpQueue::ResolveTargetFrame(RunAtFrame, RunAfterFrames, ArrivalFrame);
		const int32 LateBefore = UE::MTF::Private::WorkerDeferQueue.GetLateScheduledCount();
		const bool bRanNow = UE::MTF::Private::WorkerDeferQueue.Schedule(TargetFrame, CorrelationId, UE::MTF::Private::MakeScheduledOpBody(MoveTemp(RunOp), /*bAcked=*/TargetFrame > ArrivalFrame), ArrivalFrame);
		const bool bLate = UE::MTF::Private::WorkerDeferQueue.GetLateScheduledCount() > LateBefore;
		UE::MTF::Private::GetWorkerOpStats().AddScheduled(bLate);
		if (bRanNow)
		{
			return;
		}

		UE::MTF::Private::DeferOwner = Self;
		Self->EnsureDeferredFrameHooks();

		TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> LocalEndpoint = Self->Endpoint;
		if (LocalEndpoint.IsValid())
		{
			UE::MTF::Private::SendOpDeferredAck(LocalEndpoint, Sender, Self->SessionGuid, CorrelationId, UE::MTF::Private::GetDeferAckSeconds(0.0, TargetFrame - ArrivalFrame));
		}
	});
}

void FMTFWorkerEndpoint::EnsureDeferredFrameHooks()
{
	if (!UE::MTF::Private::DeferBeginFrameHandle.IsValid())
	{
		UE::MTF::Private::DeferBeginFrameHandle = FCoreDelegates::OnBeginFrame.AddStatic(&FMTFWorkerEndpoint::HandleBeginFrameForSchedule);
	}
	UE::MTF::Private::SetWorkerEndFrameStep(UE::MTF::Private::EMTFWorkerEndFrameStep::DeferredReplies, &FMTFWorkerEndpoint::HandleEndFrameForDeferredReplies);
}

void FMTFWorkerEndpoint::HandleBeginFrameForSchedule()
{
	UE::MTF::Private::WorkerDeferQueue.RunScheduled(static_cast<int64>(GFrameCounter));
}

void FMTFWorkerEndpoint::HandleEndFrameForDeferredReplies()
{
	TSharedPtr<FMTFWorkerEndpoint, ESPMode::ThreadSafe> Self = UE::MTF::Private::DeferOwner.Pin();
	if (!Self.IsValid())
	{
		UE::MTF::Private::WorkerDeferQueue.DropAll([](int32) {});
		UE::MTF::Private::UnbindDeferredFrameHooks();
		return;
	}

	TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> LocalEndpoint = Self->Endpoint;
	UE::MTF::Private::WorkerDeferQueue.TickPending(static_cast<int64>(GFrameCounter), FPlatformTime::Seconds(),
		[&Self, &LocalEndpoint](UE::MTF::Private::FMTFPendingReply&& Done)
		{
			if (!LocalEndpoint.IsValid())
			{
				FScopeLock DedupLock(&Self->OpDedupLock);
				Self->InFlightOpCorrelations.Remove(Done.CorrelationId);
				return;
			}

			{
				UE::MTF::Private::FMTFStatePushOpScope StatePushScope(LocalEndpoint, Done.Sender, Self->SessionGuid, Self->RoleTag);
				StatePushScope.bSkipReplySnapshot = Done.bSkipReplySnapshot;
				StatePushScope.bReplyOlderOnly = Done.bReplyOlderOnly;
				UE::MTF::Private::FillStateChannelsForReply(Done.Sender, Done.Reply.States, Done.Reply.AfterMessageSequence);
			}

			UE::MTF::Private::FMTFOpStats& OpStats = UE::MTF::Private::GetWorkerOpStats();
			OpStats.AddDeferredReply(Done.Reply.RepliedAtFrame - Done.Reply.RanAtFrame, Done.Reply.bDeferTimedOut);
			OpStats.Record(Done.OpName, Done.ArgBytes, Done.Reply.MarshalledReturn.Num(), Done.BodySeconds, Done.RunStartSeconds - Done.ReceiveSeconds);

			UE::MTF::Private::FFinishedReply& Finished = UE::MTF::Private::FinishedReplies.AddDefaulted_GetRef();
			Finished.Sender = Done.Sender;
			Finished.Reply = MoveTemp(Done.Reply);
			UE::MTF::Private::SetWorkerEndFrameStep(UE::MTF::Private::EMTFWorkerEndFrameStep::SendDeferredReplies, &FMTFWorkerEndpoint::HandleEndFrameSendDeferredReplies);
		});

	if (!UE::MTF::Private::WorkerDeferQueue.HasWork())
	{
		UE::MTF::Private::UnbindDeferredFrameHooks();
	}
}

void FMTFWorkerEndpoint::DropDeferredOps()
{
	for (const UE::MTF::Private::FFinishedReply& Finished : UE::MTF::Private::FinishedReplies)
	{
		FScopeLock DedupLock(&OpDedupLock);
		InFlightOpCorrelations.Remove(Finished.Reply.CorrelationId);
	}
	UE::MTF::Private::FinishedReplies.Reset();
	UE::MTF::Private::SetWorkerEndFrameStep(UE::MTF::Private::EMTFWorkerEndFrameStep::SendDeferredReplies, nullptr);
	UE::MTF::Private::WorkerDeferQueue.DropAll([this](int32 CorrelationId)
	{
		FScopeLock DedupLock(&OpDedupLock);
		InFlightOpCorrelations.Remove(CorrelationId);
	});
	UE::MTF::Private::UnbindDeferredFrameHooks();
}

namespace UE::MTF::Private
{
	static double GetDeferAckSeconds(double TimeoutSeconds, int64 TimeoutFrames)
	{
		// The ack tells the controller how long to wait: a frame-only wait is estimated at the current frame time, floored at 60 fps.
		if ((TimeoutSeconds > 0.0) || (TimeoutFrames <= 0))
		{
			return TimeoutSeconds;
		}
		return static_cast<double>(TimeoutFrames) * FMath::Max(FApp::GetDeltaTime(), 1.0 / 60.0);
	}
}

#if !UE_BUILD_SHIPPING
namespace UE::MTF
{
	double GetDeferAckSecondsForTest(double TimeoutSeconds, int64 TimeoutFrames)
	{
		return Private::GetDeferAckSeconds(TimeoutSeconds, TimeoutFrames);
	}
}
#endif

void FMTFWorkerEndpoint::HandleEndFrameSendDeferredReplies()
{
	UE::MTF::Private::SetWorkerEndFrameStep(UE::MTF::Private::EMTFWorkerEndFrameStep::SendDeferredReplies, nullptr);

	TArray<UE::MTF::Private::FFinishedReply> Replies = MoveTemp(UE::MTF::Private::FinishedReplies);

	TSharedPtr<FMTFWorkerEndpoint, ESPMode::ThreadSafe> Self = UE::MTF::Private::DeferOwner.Pin();
	if (!Self.IsValid())
	{
		return;
	}

	TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> LocalEndpoint = Self->Endpoint;
	if (!LocalEndpoint.IsValid())
	{
		return;
	}

	for (UE::MTF::Private::FFinishedReply& Finished : Replies)
	{
		// The reply snapshot was taken before this frame's push; naming the push message makes the controller hold the snapshot until it arrives, so it never lands behind a newer pushed state.
		if (!Finished.Reply.States.IsEmpty())
		{
			Finished.Reply.AfterMessageSequence = UE::MTF::Private::GetLastStatePushMessageSequence(Finished.Sender);
		}
		Self->CacheAndSendOpReply(LocalEndpoint, Finished.Sender, MoveTemp(Finished.Reply), /*bReliable=*/true);
	}
}
