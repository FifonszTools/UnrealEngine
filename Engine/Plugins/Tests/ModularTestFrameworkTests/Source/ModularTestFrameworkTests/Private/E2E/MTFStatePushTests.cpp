// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MTFStatePushTests.h"

#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "E2E/MTFBuiltInOps.h"
#include "E2E/MTFDeferredReply.h"
#include "E2E/MTFEnv.h"
#include "E2E/MTFInProcessRoles.h"
#include "E2E/MTFInvokeArgs.h"
#include "E2E/MTFOpDispatcher.h"
#include "E2E/MTFOpMacros.h"
#include "E2E/MTFOpMarshal.h"
#include "E2E/MTFRoles.h"
#include "E2E/MTFScopedCVar.h"
#include "E2E/MTFStateChannels.h"
#include "E2E/MTFWireMessages.h"
#include "E2E/MTFWorkerEndpointTestHook.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#include "ModularTestSuite.h"
#include "MTFScopedSuspendErrorCapture.h"
#include "MTFTimeoutTypes.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/Class.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MTFStatePushTests)

namespace
{
	// Worker side state the test channel is filled from.
	int32 GStatePushMarker = 0;
	int32 GStatePushFillCount = 0;

	// Handle of the channel BeginTestChannel set last in this worker process.
	FMTFStateChannelHandle GStatePushHandle;

	// A copy of GStatePushHandle kept past the channel's removal.
	FMTFStateChannelHandle GStatePushKeptHandle;

	// Worker frame of the last scheduled mark; 0 until it ran.
	int64 GStatePushMarkedFrame = 0;

	// InProcess world tick delegates of scheduled actions that did not run yet.
	TArray<FDelegateHandle> GStatePushPendingTickActions;

	// The older snapshots ReplyOlderOnlyOp asked for, and how many were sent (Marker 300 + number).
	int32 GStatePushOlderPending = 0;
	int32 GStatePushOlderSent = 0;

	// DropReplyFillOp asked the reply Fill of the DropReplyFill channel to drop its state.
	bool GStatePushDropReplyFill = false;

	// The dropping reply Fill marks the channel dirty itself before it calls DropReplyFill.
	bool GStatePushMarkInDroppedFill = false;

	// Fills the test channels counted, read back by GetStatePushCounter: reply Fills that called DropReplyFill (DropReplyFill channels), and the Fills of
	// BeginTestChannel channels that ran for an op reply or for a frame push.
	int32 GStatePushDropCount = 0;
	int32 GStatePushFillsInReply = 0;
	int32 GStatePushFillsInPush = 0;

	// The next Fill of a DropReplyFill channel that runs for a frame push calls DropReplyFill, which must be ignored there.
	bool GStatePushDropInPushFill = false;

	// MarkNextFrameProbeEndFramePush: the first frame push Fill reads GetLastEndFramePushSeconds one frame later. Result: -1 not read yet, 0 not timed, 1 timed.
	bool GStatePushProbeArmed = false;
	bool GStatePushProbeInProcess = false;
	uint64 GStatePushProbeVisitBefore = 0;
	int32 GStatePushProbeResult = -1;

	// SkipOutsideOpNextFrame: SkipReplySnapshot calls made outside any op.
	int32 GStatePushOutsideSkips = 0;

	// SkipAndCallClientOp (InProcess, one process): the client ops the test stored.
	TWeakObjectPtr<UMTFStatePush_ClientOps> GStatePushClientOps;

	// What GetStatePushCounter reads.
	constexpr int32 StatePushCounterDrops = 0;
	constexpr int32 StatePushCounterReplyFills = 1;
	constexpr int32 StatePushCounterPushFills = 2;
	constexpr int32 StatePushCounterOutsideSkips = 3;

	// MaxOlderSnapshotsPerVisit in MTFStateChannels.cpp (private there).
	constexpr int32 StatePushOlderCap = 256;

	// Every channel begin and end calls it, so an aborted test leaves no older, drop or probe request for the next one.
	void ResetStatePushOlderAndDropState()
	{
		GStatePushOlderPending = 0;
		GStatePushOlderSent = 0;
		GStatePushDropReplyFill = false;
		GStatePushMarkInDroppedFill = false;
		GStatePushDropCount = 0;
		GStatePushFillsInReply = 0;
		GStatePushFillsInPush = 0;
		GStatePushDropInPushFill = false;
		GStatePushProbeArmed = false;
		GStatePushProbeInProcess = false;
		GStatePushProbeVisitBefore = 0;
		GStatePushProbeResult = -1;
		GStatePushOutsideSkips = 0;
	}

	const TCHAR* const KillSwitchCVarName = TEXT("MTF.E2E.StatePush");

	using FSendDecisionFn = TFunction<EMTFStateChannelSendDecision(const FMTFStateChannelSendContext&)>;

	void CancelPendingTickActions();
	void NoteTestChannelFill();

	bool BeginTestChannel(FName Channel, double MaxPushHz, bool bDirtyOnly, FSendDecisionFn ShouldSend = nullptr, bool bAttachToReplies = true, TFunction<bool(void*)> FillOlder = nullptr)
	{
		CancelPendingTickActions();
		ResetStatePushOlderAndDropState();
		GStatePushMarker = 0;
		GStatePushFillCount = 0;

		FMTFStateChannelSettings Settings;
		Settings.MaxPushHz = MaxPushHz;
		Settings.bPushOnlyWhenDirty = bDirtyOnly;
		Settings.ShouldSend = MoveTemp(ShouldSend);
		Settings.bAttachToReplies = bAttachToReplies;
		Settings.FillOlder = MoveTemp(FillOlder);

		TFunction<void(FMTFStatePush_TestState&)> Fill = [](FMTFStatePush_TestState& OutState)
		{
			NoteTestChannelFill();
			OutState.Marker = GStatePushMarker;
			OutState.FillCount = ++GStatePushFillCount;
			OutState.Frame = static_cast<int64>(GFrameCounter);
			OutState.Label = FName(TEXT("StatePushLabel"));
			OutState.Text = TEXT("state push text");
			OutState.Numbers = { 1, 2, 3 };
			OutState.Location = FVector(1.0, 2.0, 3.0);
		};
		return UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, MoveTemp(Fill), Settings, GStatePushHandle);
	}

	// InProcess waits never pump the core ticker, so on InProcess Action runs at the start of the next world tick (also inside a wait).
	void RunNextFrame(TFunction<void()> Action, bool bInProcess)
	{
		if (bInProcess)
		{
			const TSharedRef<FDelegateHandle> Handle = MakeShared<FDelegateHandle>();
			*Handle = FWorldDelegates::OnWorldTickStart.AddLambda([Handle, Action = MoveTemp(Action)](UWorld*, ELevelTick, float)
			{
				// Removing the delegate can destroy this closure, so the action runs from a copy.
				const TFunction<void()> ActionNow = Action;
				FWorldDelegates::OnWorldTickStart.Remove(*Handle);
				GStatePushPendingTickActions.Remove(*Handle);
				ActionNow();
			});
			GStatePushPendingTickActions.Add(*Handle);
			return;
		}

		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Action = MoveTemp(Action)](float)
		{
			Action();
			return false;
		}));
	}

	// An aborted test can leave an InProcess action waiting for a world tick; it must not fire into the next test.
	void CancelPendingTickActions()
	{
		for (const FDelegateHandle& Handle : GStatePushPendingTickActions)
		{
			FWorldDelegates::OnWorldTickStart.Remove(Handle);
		}
		GStatePushPendingTickActions.Reset();
	}

	// Counts the Fill of a BeginTestChannel channel by what ran it. The first frame push Fill after MarkNextFrameProbeEndFramePush reads the visit's seconds one frame later,
	// when its timer is done (the last visit is then the one that ran the Fill).
	void NoteTestChannelFill()
	{
		if (UE::MTF::IsTakingReplySnapshot())
		{
			++GStatePushFillsInReply;
			return;
		}

		++GStatePushFillsInPush;
		if (GStatePushProbeArmed)
		{
			GStatePushProbeArmed = false;
			RunNextFrame([]()
			{
				uint64 VisitIndex = 0;
				const double Seconds = UE::MTF::GetLastEndFramePushSeconds(VisitIndex);
				const bool bTimed = (VisitIndex > GStatePushProbeVisitBefore) && (Seconds > 0.0);
				GStatePushProbeResult = bTimed ? 1 : 0;
			}, GStatePushProbeInProcess);
		}
	}

	// Not marked inside the op: the op reply snapshot would clear the mark. DropMessageCount push messages are lost from that frame on.
	void ScheduleMarkNextFrame(int32 NewMarker, bool bImportant, int32 DropMessageCount, bool bInProcess = false)
	{
		GStatePushMarkedFrame = 0;
		TFunction<void()> Mark = [NewMarker, bImportant, DropMessageCount]()
		{
			GStatePushMarkedFrame = static_cast<int64>(GFrameCounter);
			GStatePushMarker = NewMarker;
			GStatePushHandle.MarkDirty(bImportant);
#if !UE_BUILD_SHIPPING
			if (DropMessageCount > 0)
			{
				UE::MTF::DropNextStatePushMessagesForTest(DropMessageCount);
			}
#endif
		};

		RunNextFrame(MoveTemp(Mark), bInProcess);
	}

	void EndTestChannel(FName Channel)
	{
		ResetStatePushOlderAndDropState();
		UE::MTF::ClearStateChannel(Channel);
	}

	FMTFStatePushPayload MakeSnapshot(FName Channel, int64 Sequence)
	{
		FMTFStatePushPayload Snapshot;
		Snapshot.Channel = Channel;
		Snapshot.Sequence = Sequence;
		Snapshot.WorkerFrame = Sequence;
		Snapshot.WorkerSeconds = static_cast<double>(Sequence) * 0.01;
		Snapshot.Payload.Add(static_cast<uint8>(Sequence));
		return Snapshot;
	}

	FString SequencesToString(const TArray<FMTFStatePushPayload>& States)
	{
		FString Result;
		for (int32 Index = 0; Index < States.Num(); ++Index)
		{
			Result += (Index > 0) ? TEXT(",") : TEXT("");
			Result += LexToString(States[Index].Sequence);
		}
		return Result;
	}

	TArray<FMTFStatePushPayload> DrainBuffer(FMTFStatePushBuffer& Buffer)
	{
		TArray<FMTFStatePushPayload> States;
		Buffer.Drain(States);
		return States;
	}

	bool AddSnapshot(FMTFStatePushBuffer& Buffer, FName Channel, int64 Sequence, double NowSeconds)
	{
		return Buffer.Add(MakeSnapshot(Channel, Sequence), NowSeconds);
	}

	// Same serialization as the worker's snapshot.
	TArray<uint8> SerializeTestState(const FMTFStatePush_TestState& State, bool bUnversioned = false)
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, false);
		FObjectAndNameAsStringProxyArchive Proxy(Writer, false);
		Proxy.SetUseUnversionedPropertySerialization(bUnversioned);
		FMTFStatePush_TestState::StaticStruct()->SerializeItem(Proxy, const_cast<FMTFStatePush_TestState*>(&State), nullptr);
		return Bytes;
	}

	bool UnmarshalState(const FMTFStatePushPayload& Snapshot, FMTFStatePush_TestState& OutState)
	{
		return UE::MTF::UnmarshalStatePayload<FMTFStatePush_TestState>(Snapshot, OutState);
	}

	// Controller buffers persist per worker, so a test first drops what an earlier test left in its channel.
	template <typename TRole>
	void DiscardStatePushes(TRole* Role, FName Channel)
	{
		TArray<FMTFStatePushPayload> Stale;
		Role->DrainStatePushes(Channel, Stale);
	}

	bool TickControllerFor(UMTFEnv* Env, double Seconds)
	{
		const double StartSeconds = FPlatformTime::Seconds();
		return Env->TickUntil(TEXT("controller clock"), [StartSeconds, Seconds]() { return (FPlatformTime::Seconds() - StartSeconds) >= Seconds; }, FMTFWaitOptions{ .MaxSeconds = Seconds + 30.0 });
	}

	// Counts the samples whose push age is below the previous sample's: a keep-alive or an op reply refreshed it. Without them the age only grows,
	// so the count catches a missing refresh whatever the machine load; an upper bound on the age would not.
	struct FPushAgeRefreshCounter
	{
		double PreviousAgeSeconds = TNumericLimits<double>::Max();
		int32 RefreshCount = 0;

		void Sample(double AgeSeconds)
		{
			const bool bHasState = AgeSeconds < TNumericLimits<double>::Max();
			RefreshCount += (bHasState && (AgeSeconds < PreviousAgeSeconds) && (PreviousAgeSeconds < TNumericLimits<double>::Max())) ? 1 : 0;
			PreviousAgeSeconds = AgeSeconds;
		}
	};

	bool CountAgeRefreshesFor(UMTFEnv* Env, UMTFServerRole* Server, FName Channel, double Seconds, int32& OutRefreshCount)
	{
		FPushAgeRefreshCounter Counter;
		const double StartSeconds = FPlatformTime::Seconds();
		const bool bTicked = Env->TickUntil(TEXT("push age samples"), [Server, Channel, StartSeconds, Seconds, &Counter]()
		{
			Counter.Sample(Server->GetSecondsSinceStatePush(Channel));
			return (FPlatformTime::Seconds() - StartSeconds) >= Seconds;
		}, FMTFWaitOptions{ .MaxSeconds = Seconds + 30.0 });
		OutRefreshCount = Counter.RefreshCount;
		return bTicked;
	}

	// Slack for clock reads taken on both sides of the hold.
	constexpr double RepairWaitSlack = 0.9;

	// Longest wait between two drains that returned states. A lost push message holds every channel of the worker for GapRepairSeconds,
	// so a loss that was repaired shows as a wait of at least that long; machine load only makes waits longer.
	struct FDrainWaitTracker
	{
		double LastDrainSeconds = FPlatformTime::Seconds();
		double LongestWaitSeconds = 0.0;

		void Note(int32 DrainedCount)
		{
			if (DrainedCount > 0)
			{
				const double NowSeconds = FPlatformTime::Seconds();
				LongestWaitSeconds = FMath::Max(LongestWaitSeconds, NowSeconds - LastDrainSeconds);
				LastDrainSeconds = NowSeconds;
			}
		}

		bool WasHeldForRepair() const
		{
			return LongestWaitSeconds >= (FMTFStatePushStreamTracker::GapRepairSeconds * RepairWaitSlack);
		}
	};

	// Controller side counters of the test seams (0 in shipping builds, where the tests do not run).
	int32 GetRepairedPushMessageCount()
	{
#if !UE_BUILD_SHIPPING
		return UE::MTF::GetRepairedStatePushMessageCountForTest();
#else
		return 0;
#endif
	}

	int32 GetIgnoredReplyStateCount()
	{
#if !UE_BUILD_SHIPPING
		return UE::MTF::GetIgnoredReplyStateCountForTest();
#else
		return 0;
#endif
	}

	struct FStatePushSeriesCheck
	{
		bool bUnmarshalled = true;
		bool bSequencesContiguous = true;
		bool bWorkerFrameNonDecreasing = true;
		bool bWorkerSecondsNonDecreasing = true;
		bool bFillCountRising = true;
		bool bFieldsRoundTrip = true;
		bool bFrameMatchesPayload = true;
	};

	FStatePushSeriesCheck CheckSeries(const TArray<FMTFStatePushPayload>& States)
	{
		FStatePushSeriesCheck Check;
		FMTFStatePush_TestState Previous;
		for (int32 Index = 0; Index < States.Num(); ++Index)
		{
			FMTFStatePush_TestState Current;
			if (!UnmarshalState(States[Index], Current))
			{
				Check.bUnmarshalled = false;
				continue;
			}

			const bool bFieldsMatch = (Current.Label == FName(TEXT("StatePushLabel")))
				&& (Current.Text == TEXT("state push text"))
				&& (Current.Numbers == TArray<int32>({ 1, 2, 3 }))
				&& (Current.Location == FVector(1.0, 2.0, 3.0));
			Check.bFieldsRoundTrip &= bFieldsMatch;
			Check.bFrameMatchesPayload &= (Current.Frame == States[Index].WorkerFrame);

			if (Index > 0)
			{
				Check.bSequencesContiguous &= (States[Index].Sequence == (States[Index - 1].Sequence + 1));
				Check.bWorkerFrameNonDecreasing &= (States[Index].WorkerFrame >= States[Index - 1].WorkerFrame);
				Check.bWorkerSecondsNonDecreasing &= (States[Index].WorkerSeconds >= States[Index - 1].WorkerSeconds);
				Check.bFillCountRising &= (Current.FillCount == (Previous.FillCount + 1));
			}
			Previous = Current;
		}
		return Check;
	}
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginChannel, FName, Channel, double, MaxPushHz, bool, bDirtyOnly)

bool UMTFStatePush_ServerOps::BeginChannel_Impl(FName Channel, double MaxPushHz, bool bDirtyOnly)
{
	return BeginTestChannel(Channel, MaxPushHz, bDirtyOnly);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, int32, SetMarker, int32, NewMarker)

int32 UMTFStatePush_ServerOps::SetMarker_Impl(int32 NewMarker)
{
	GStatePushMarker = NewMarker;
	return GStatePushMarker;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SetMarkerNextFrame, int32, NewMarker, bool, bImportant)

bool UMTFStatePush_ServerOps::SetMarkerNextFrame_Impl(int32 NewMarker, bool bImportant)
{
	ScheduleMarkNextFrame(NewMarker, bImportant, 0, Cast<UMTFServerRole>(GetOuter()) != nullptr);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, EndChannel, FName, Channel)

bool UMTFStatePush_ServerOps::EndChannel_Impl(FName Channel)
{
	EndTestChannel(Channel);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DropNextPushMessages, int32, Count)

bool UMTFStatePush_ServerOps::DropNextPushMessages_Impl(int32 Count)
{
#if !UE_BUILD_SHIPPING
	UE::MTF::DropNextStatePushMessagesForTest(Count);
	return true;
#else
	return false;
#endif
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SetMarkerNextFrameLosePush, int32, NewMarker)

bool UMTFStatePush_ServerOps::SetMarkerNextFrameLosePush_Impl(int32 NewMarker)
{
	ScheduleMarkNextFrame(NewMarker, false, 1);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, IsLostPushSent)

bool UMTFStatePush_ServerOps::IsLostPushSent_Impl()
{
	return (GStatePushMarkedFrame != 0) && (static_cast<int64>(GFrameCounter) > GStatePushMarkedFrame);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginChannelWithHook, FName, Channel, int32, Mode)

bool UMTFStatePush_ServerOps::BeginChannelWithHook_Impl(FName Channel, int32 Mode)
{
	FSendDecisionFn ShouldSend;
	if (Mode == 0)
	{
		ShouldSend = [](const FMTFStateChannelSendContext&) { return EMTFStateChannelSendDecision::Skip; };
	}
	else if (Mode == 1)
	{
		ShouldSend = [](const FMTFStateChannelSendContext&) { return EMTFStateChannelSendDecision::SendImportant; };
	}
	else if (Mode == 3)
	{
		ShouldSend = [](const FMTFStateChannelSendContext&) { return EMTFStateChannelSendDecision::Send; };
	}

	// Mode 3 also has its own rate: the hook's Send must follow the global floor, not this rate.
	const double MaxPushHz = (Mode == 3) ? 2.0 : 0.0;
	return BeginTestChannel(Channel, MaxPushHz, false, MoveTemp(ShouldSend));
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginChannelWithOlder, FName, Channel, int32, OlderCount)

bool UMTFStatePush_ServerOps::BeginChannelWithOlder_Impl(FName Channel, int32 OlderCount)
{
	const TSharedRef<int32> OlderSent = MakeShared<int32>(0);
	TFunction<bool(void*)> FillOlder = [OlderSent, OlderCount](void* OutState)
	{
		if (*OlderSent >= OlderCount)
		{
			return false;
		}
		++(*OlderSent);
		static_cast<FMTFStatePush_TestState*>(OutState)->Marker = 100 + *OlderSent;
		return true;
	};
	return BeginTestChannel(Channel, 0.0, true, nullptr, true, MoveTemp(FillOlder));
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, KeepHandle)

bool UMTFStatePush_ServerOps::KeepHandle_Impl()
{
	GStatePushKeptHandle = GStatePushHandle;
	return GStatePushKeptHandle.IsValid();
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, MarkKeptHandleNextFrame)

bool UMTFStatePush_ServerOps::MarkKeptHandleNextFrame_Impl()
{
	const bool bValidNow = GStatePushKeptHandle.IsValid();
	RunNextFrame([]()
	{
		GStatePushKeptHandle.MarkDirty(true);

		// The late destruction of a handle whose channel is gone.
		GStatePushKeptHandle = FMTFStateChannelHandle();
	}, Cast<UMTFServerRole>(GetOuter()) != nullptr);
	return bValidNow;
}

MTF_DEFINE_CLIENT_OPERATION(UMTFStatePush_ClientOps, bool, BeginChannel, FName, Channel, double, MaxPushHz, bool, bDirtyOnly)

bool UMTFStatePush_ClientOps::BeginChannel_Impl(FName Channel, double MaxPushHz, bool bDirtyOnly)
{
	return BeginTestChannel(Channel, MaxPushHz, bDirtyOnly);
}

MTF_DEFINE_CLIENT_OPERATION(UMTFStatePush_ClientOps, int32, SetMarker, int32, NewMarker)

int32 UMTFStatePush_ClientOps::SetMarker_Impl(int32 NewMarker)
{
	GStatePushMarker = NewMarker;
	return GStatePushMarker;
}

MTF_DEFINE_CLIENT_OPERATION(UMTFStatePush_ClientOps, bool, EndChannel, FName, Channel)

bool UMTFStatePush_ClientOps::EndChannel_Impl(FName Channel)
{
	EndTestChannel(Channel);
	return true;
}

void UMTFStatePush_Buffer_InOrderDrain::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));
	const double Now = 100.0;

	FMTFStatePushBuffer Buffer;
	TEST_ASSERT_TRUE(TEXT("sequence 3 accepted"), AddSnapshot(Buffer, Channel, 3, Now));
	TEST_ASSERT_TRUE(TEXT("sequence 1 accepted"), AddSnapshot(Buffer, Channel, 1, Now));
	TEST_ASSERT_TRUE(TEXT("sequence 2 accepted"), AddSnapshot(Buffer, Channel, 2, Now));
	TEST_ASSERT_EQUAL_INT(TEXT("three states pending"), Buffer.GetPendingCount(), 3);

	const TArray<FMTFStatePushPayload> Drained = DrainBuffer(Buffer);
	TEST_ASSERT_EQUAL_INT(TEXT("drain count"), Drained.Num(), 3);
	TEST_ASSERT_EQUAL_STRING(TEXT("states drain in sequence order"), SequencesToString(Drained), TEXT("1,2,3"));
	TEST_ASSERT_EQUAL_INT(TEXT("nothing pending after the drain"), Buffer.GetPendingCount(), 0);
	TEST_ASSERT_TRUE(TEXT("last drained sequence"), Buffer.GetLastDrainedSequence() == 3);
	TEST_ASSERT_TRUE(TEXT("latest sequence"), Buffer.GetLatestSequence() == 3);

	const TArray<FMTFStatePushPayload> Empty = DrainBuffer(Buffer);
	TEST_ASSERT_EQUAL_INT(TEXT("a second drain finds nothing"), Empty.Num(), 0);

	// A buffer with no history takes whatever sequence arrives first (the worker's sequences never reset).
	FMTFStatePushBuffer LateBuffer;
	TEST_ASSERT_TRUE(TEXT("sequence 40 accepted"), AddSnapshot(LateBuffer, Channel, 40, Now));
	TEST_ASSERT_TRUE(TEXT("sequence 41 accepted"), AddSnapshot(LateBuffer, Channel, 41, Now));
	const TArray<FMTFStatePushPayload> LateDrained = DrainBuffer(LateBuffer);
	TEST_ASSERT_EQUAL_STRING(TEXT("a fresh buffer drains from its first sequence"), SequencesToString(LateDrained), TEXT("40,41"));
}

void UMTFStatePush_Buffer_DropsDuplicates::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));
	const double Now = 100.0;

	FMTFStatePushBuffer Buffer;
	TEST_ASSERT_TRUE(TEXT("sequence 1 accepted"), AddSnapshot(Buffer, Channel, 1, Now));
	TEST_ASSERT_FALSE(TEXT("a pending duplicate is dropped"), AddSnapshot(Buffer, Channel, 1, Now));
	TEST_ASSERT_TRUE(TEXT("sequence 2 accepted"), AddSnapshot(Buffer, Channel, 2, Now));
	TEST_ASSERT_EQUAL_INT(TEXT("duplicate not queued"), Buffer.GetPendingCount(), 2);

	const TArray<FMTFStatePushPayload> Drained = DrainBuffer(Buffer);
	TEST_ASSERT_EQUAL_STRING(TEXT("each state drains once"), SequencesToString(Drained), TEXT("1,2"));

	TEST_ASSERT_FALSE(TEXT("a drained replay of 1 is dropped"), AddSnapshot(Buffer, Channel, 1, Now));
	TEST_ASSERT_FALSE(TEXT("a drained replay of 2 is dropped"), AddSnapshot(Buffer, Channel, 2, Now));
	TEST_ASSERT_EQUAL_INT(TEXT("replays not queued"), Buffer.GetPendingCount(), 0);

	TEST_ASSERT_TRUE(TEXT("sequence 3 accepted"), AddSnapshot(Buffer, Channel, 3, Now));
	const TArray<FMTFStatePushPayload> Next = DrainBuffer(Buffer);
	TEST_ASSERT_EQUAL_STRING(TEXT("the next sequence still drains"), SequencesToString(Next), TEXT("3"));
}

void UMTFStatePush_Buffer_DroppedWorkerStartsFresh::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));
	const double Now = 100.0;

	// The wire session removes a worker's buffers when it clears the advertised worker; a new buffer is what the next worker with the same tag finds.
	FMTFStatePushBuffer OldBuffer;
	for (int64 Sequence = 1; Sequence <= 10; ++Sequence)
	{
		AddSnapshot(OldBuffer, Channel, Sequence, Now);
	}
	const TArray<FMTFStatePushPayload> OldDrained = DrainBuffer(OldBuffer);
	TEST_ASSERT_EQUAL_INT(TEXT("old worker drained ten states"), OldDrained.Num(), 10);
	TEST_ASSERT_FALSE(TEXT("the old buffer rejects a restarted worker's sequence 1"), AddSnapshot(OldBuffer, Channel, 1, Now));

	FMTFStatePushBuffer NewBuffer;
	TEST_ASSERT_TRUE(TEXT("a new buffer accepts sequence 1"), AddSnapshot(NewBuffer, Channel, 1, Now));
	const TArray<FMTFStatePushPayload> NewDrained = DrainBuffer(NewBuffer);
	TEST_ASSERT_EQUAL_STRING(TEXT("a new buffer drains from sequence 1"), SequencesToString(NewDrained), TEXT("1"));
	TEST_ASSERT_TRUE(TEXT("a new buffer has no history"), FMTFStatePushBuffer().GetLastDrainedSequence() == 0);
}

void UMTFStatePush_Buffer_SecondsSinceReceive::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));

	FMTFStatePushBuffer Buffer;
	TEST_ASSERT_TRUE(TEXT("age is Max before the first state"), Buffer.GetSecondsSinceReceive(100.0) == TNumericLimits<double>::Max());

	TEST_ASSERT_TRUE(TEXT("sequence 1 accepted"), AddSnapshot(Buffer, Channel, 1, 100.0));
	TEST_ASSERT_EQUAL_FLOAT(TEXT("age counts from the last accepted state"), static_cast<float>(Buffer.GetSecondsSinceReceive(100.5)), 0.5f);

	TEST_ASSERT_FALSE(TEXT("a duplicate is rejected"), AddSnapshot(Buffer, Channel, 1, 101.0));
	TEST_ASSERT_EQUAL_FLOAT(TEXT("a rejected duplicate does not refresh the age"), static_cast<float>(Buffer.GetSecondsSinceReceive(101.5)), 1.5f);

	TEST_ASSERT_TRUE(TEXT("sequence 2 accepted"), AddSnapshot(Buffer, Channel, 2, 102.0));
	TEST_ASSERT_EQUAL_FLOAT(TEXT("a new state refreshes the age"), static_cast<float>(Buffer.GetSecondsSinceReceive(102.25)), 0.25f);

	const TArray<FMTFStatePushPayload> Drained = DrainBuffer(Buffer);
	TEST_ASSERT_EQUAL_INT(TEXT("drained two states"), Drained.Num(), 2);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("draining does not refresh the age"), static_cast<float>(Buffer.GetSecondsSinceReceive(103.0)), 1.0f);
}

void UMTFStatePush_Marshal_RoundTrip::RunTest_Implementation(UModularTestSuite* Suite)
{
	FMTFStatePush_TestState Input;
	Input.Marker = 7;
	Input.FillCount = 12;
	Input.Frame = 123456789012LL;
	Input.Label = FName(TEXT("StatePushLabel"));
	Input.Text = TEXT("state push text");
	Input.Numbers = { 1, 2, 3 };
	Input.Location = FVector(1.0, 2.0, 3.0);

	const TArray<uint8> Payload = SerializeTestState(Input);
	TEST_REQUIRE_TRUE(TEXT("payload is not empty"), Payload.Num() > 0);

	FMTFStatePush_TestState Output;
	TEST_REQUIRE_TRUE(TEXT("payload unmarshals"), UE::MTF::UnmarshalStatePayload<FMTFStatePush_TestState>(Payload, Output));
	TEST_ASSERT_EQUAL_INT(TEXT("Marker"), Output.Marker, 7);
	TEST_ASSERT_EQUAL_INT(TEXT("FillCount"), Output.FillCount, 12);
	TEST_ASSERT_TRUE(TEXT("Frame"), Output.Frame == 123456789012LL);
	TEST_ASSERT_EQUAL_NAME(TEXT("Label"), Output.Label, FName(TEXT("StatePushLabel")));
	TEST_ASSERT_EQUAL_STRING(TEXT("Text"), Output.Text, TEXT("state push text"));
	TEST_ASSERT_TRUE(TEXT("Numbers"), Output.Numbers == TArray<int32>({ 1, 2, 3 }));
	TEST_ASSERT_TRUE(TEXT("Location"), Output.Location == FVector(1.0, 2.0, 3.0));

	TArray<uint8> Truncated = Payload;
	Truncated.SetNum(Payload.Num() / 2);
	FMTFStatePush_TestState TruncatedOutput;
	TEST_ASSERT_FALSE(TEXT("a truncated payload is rejected"), UE::MTF::UnmarshalStatePayload<FMTFStatePush_TestState>(Truncated, TruncatedOutput));

	FMTFStatePushPayload Snapshot;
	Snapshot.Payload = SerializeTestState(Input, /*bUnversioned=*/true);
	Snapshot.bUnversioned = true;
	Snapshot.SchemaHash = UE::MTF::GetStateSchemaHash(FMTFStatePush_TestState::StaticStruct());
	TEST_ASSERT_TRUE(TEXT("unversioned payload is smaller than tagged"), Snapshot.Payload.Num() < Payload.Num());
	FMTFStatePush_TestState UnversionedOutput;
	TEST_REQUIRE_TRUE(TEXT("unversioned payload unmarshals"), UE::MTF::UnmarshalStatePayload<FMTFStatePush_TestState>(Snapshot, UnversionedOutput));
	TEST_ASSERT_EQUAL_INT(TEXT("unversioned Marker"), UnversionedOutput.Marker, 7);
	TEST_ASSERT_TRUE(TEXT("unversioned Frame"), UnversionedOutput.Frame == 123456789012LL);
	TEST_ASSERT_EQUAL_NAME(TEXT("unversioned Label"), UnversionedOutput.Label, FName(TEXT("StatePushLabel")));
	TEST_ASSERT_EQUAL_STRING(TEXT("unversioned Text"), UnversionedOutput.Text, TEXT("state push text"));
	TEST_ASSERT_TRUE(TEXT("unversioned Numbers"), UnversionedOutput.Numbers == TArray<int32>({ 1, 2, 3 }));
	TEST_ASSERT_TRUE(TEXT("unversioned Location"), UnversionedOutput.Location == FVector(1.0, 2.0, 3.0));
}

void UMTFStatePush_KillSwitch_Off::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));

	IConsoleVariable* KillSwitch = IConsoleManager::Get().FindConsoleVariable(KillSwitchCVarName);
	TEST_REQUIRE_TRUE(TEXT("kill switch cvar exists"), KillSwitch != nullptr);
	const int32 PriorValue = KillSwitch->GetInt();
	ON_SCOPE_EXIT
	{
		KillSwitch->Set(PriorValue, ECVF_SetByCode);
	};

	KillSwitch->Set(1, ECVF_SetByCode);
	TEST_ASSERT_TRUE(TEXT("push enabled with the switch on"), UE::MTF::IsStatePushEnabled());
	TFunction<void(FMTFStatePush_TestState&)> Fill = [](FMTFStatePush_TestState&) {};
	TEST_ASSERT_FALSE(TEXT("a channel cannot be set outside a remote op"), UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, Fill));

	KillSwitch->Set(0, ECVF_SetByCode);
	TEST_ASSERT_FALSE(TEXT("push disabled with the switch off"), UE::MTF::IsStatePushEnabled());
	TEST_ASSERT_FALSE(TEXT("a channel is refused with the switch off"), UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, Fill));

	UMTFServerRole_InProcess* ServerRole = NewObject<UMTFServerRole_InProcess>(GetTransientPackage());
	UMTFClientRole_InProcess* ClientRole = NewObject<UMTFClientRole_InProcess>(GetTransientPackage());
	TEST_REQUIRE_VALID(TEXT("in process server role"), ServerRole);
	TEST_REQUIRE_VALID(TEXT("in process client role"), ClientRole);

	KillSwitch->Set(1, ECVF_SetByCode);
	TEST_ASSERT_TRUE(TEXT("in process server role supports push with both switches on"), ServerRole->SupportsStatePush());
	TEST_ASSERT_TRUE(TEXT("in process client role supports push with both switches on"), ClientRole->SupportsStatePush());

	TArray<FMTFStatePushPayload> States;
	TEST_ASSERT_EQUAL_INT(TEXT("in process server drains nothing"), ServerRole->DrainStatePushes(Channel, States), 0);
	TEST_ASSERT_EQUAL_INT(TEXT("in process client drains nothing"), ClientRole->DrainStatePushes(Channel, States), 0);
	TEST_ASSERT_TRUE(TEXT("in process server sequence is 0"), ServerRole->GetStatePushSequence(Channel) == 0);
	TEST_ASSERT_TRUE(TEXT("in process client sequence is 0"), ClientRole->GetStatePushSequence(Channel) == 0);
	TEST_ASSERT_TRUE(TEXT("in process server age is Max"), ServerRole->GetSecondsSinceStatePush(Channel) == TNumericLimits<double>::Max());
	TEST_ASSERT_TRUE(TEXT("in process client age is Max"), ClientRole->GetSecondsSinceStatePush(Channel) == TNumericLimits<double>::Max());
}

void UMTFStatePush_E2E_ReplyCarriesPostOpState::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ReplyCarriesPostOpState"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));

	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	FMTFStatePush_TestState Begun;
	TEST_REQUIRE_TRUE(TEXT("subscribe state unmarshals"), UnmarshalState(States.Last(), Begun));
	TEST_ASSERT_EQUAL_INT(TEXT("marker before the change"), Begun.Marker, 0);
	const int64 BeginSequence = States.Last().Sequence;
	const int32 BeginFillCount = Begun.FillCount;

	States.Reset();
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(7), 7);
	TEST_REQUIRE_EQUAL_INT(TEXT("exactly one state rides the change reply"), Server->DrainStatePushes(Channel, States), 1);

	FMTFStatePush_TestState Changed;
	TEST_REQUIRE_TRUE(TEXT("reply state unmarshals"), UnmarshalState(States[0], Changed));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state already has the new marker"), Changed.Marker, 7);
	TEST_ASSERT_TRUE(TEXT("reply state sequence follows the subscribe state"), States[0].Sequence == (BeginSequence + 1));
	TEST_ASSERT_EQUAL_INT(TEXT("the channel was filled once for the reply"), Changed.FillCount, BeginFillCount + 1);
	TEST_ASSERT_TRUE(TEXT("GetStatePushSequence matches the last state"), Server->GetStatePushSequence(Channel) == States[0].Sequence);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_MultiSnapshotOrder::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.MultiSnapshotOrder"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannelWithOlder(Channel, 2));

	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries the two older states and the Fill state"), Server->DrainStatePushes(Channel, States) == 3);
	FMTFStatePush_TestState First;
	FMTFStatePush_TestState Second;
	FMTFStatePush_TestState Third;
	TEST_REQUIRE_TRUE(TEXT("state 1 unmarshals"), UnmarshalState(States[0], First));
	TEST_REQUIRE_TRUE(TEXT("state 2 unmarshals"), UnmarshalState(States[1], Second));
	TEST_REQUIRE_TRUE(TEXT("state 3 unmarshals"), UnmarshalState(States[2], Third));
	TEST_ASSERT_EQUAL_INT(TEXT("the first older state comes first"), First.Marker, 101);
	TEST_ASSERT_EQUAL_INT(TEXT("the second older state follows"), Second.Marker, 102);
	TEST_ASSERT_EQUAL_INT(TEXT("the Fill state comes last"), Third.Marker, 0);
	TEST_ASSERT_EQUAL_INT(TEXT("only the Fill state ran Fill"), Third.FillCount, 1);
	TEST_ASSERT_EQUAL_INT(TEXT("an older state did not run Fill"), First.FillCount, 0);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), (States[1].Sequence == (States[0].Sequence + 1)) && (States[2].Sequence == (States[1].Sequence + 1)));
	TEST_ASSERT_TRUE(TEXT("the states share the worker frame"), (States[0].WorkerFrame == States[2].WorkerFrame) && (States[1].WorkerFrame == States[2].WorkerFrame));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_FrameSequencesRise::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.FrameSequencesRise"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, false));

	TArray<FMTFStatePushPayload> Collected;
	const bool bCollected = Env->TickUntil(TEXT("six pushed states"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 6;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("six states arrive"), bCollected);

	const FStatePushSeriesCheck Check = CheckSeries(Collected);
	TEST_ASSERT_TRUE(TEXT("every state unmarshals"), Check.bUnmarshalled);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), Check.bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("worker frame does not go back"), Check.bWorkerFrameNonDecreasing);
	TEST_ASSERT_TRUE(TEXT("worker seconds do not go back"), Check.bWorkerSecondsNonDecreasing);
	TEST_ASSERT_TRUE(TEXT("fill count rises by one per state"), Check.bFillCountRising);
	TEST_ASSERT_TRUE(TEXT("struct fields round trip"), Check.bFieldsRoundTrip);
	TEST_ASSERT_TRUE(TEXT("state frame equals the payload worker frame"), Check.bFrameMatchesPayload);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ClientChannel::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ClientOps* Ops = RequireClientOps<UMTFStatePush_ClientOps>(Client);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ClientChannel"));
	TEST_REQUIRE_TRUE(TEXT("client supports state push"), Client->SupportsStatePush());
	DiscardStatePushes(Client, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the client worker"), Ops->BeginChannel(Channel, 0.0, false));
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(3), 3);

	TArray<FMTFStatePushPayload> Collected;
	bool bSeenMarker = false;
	const bool bCollected = Env->TickUntil(TEXT("client states with the new marker"), [Client, Channel, &Collected, &bSeenMarker]()
	{
		const int32 FirstNew = Collected.Num();
		Client->DrainStatePushes(Channel, Collected);
		for (int32 Index = FirstNew; Index < Collected.Num(); ++Index)
		{
			FMTFStatePush_TestState State;
			bSeenMarker |= (UnmarshalState(Collected[Index], State) && (State.Marker == 3));
		}
		return bSeenMarker && (Collected.Num() >= 3);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("client states arrive"), bCollected);

	const FStatePushSeriesCheck Check = CheckSeries(Collected);
	TEST_ASSERT_TRUE(TEXT("marker 3 is pushed"), bSeenMarker);
	TEST_ASSERT_TRUE(TEXT("every state unmarshals"), Check.bUnmarshalled);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), Check.bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("worker frame does not go back"), Check.bWorkerFrameNonDecreasing);
	TEST_ASSERT_TRUE(TEXT("struct fields round trip"), Check.bFieldsRoundTrip);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_HistoryRepair::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.HistoryRepair"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, false));
	TArray<FMTFStatePushPayload> Received;
	// The first state comes from the subscribe reply, which is not a pushed message, so five states mean at least four messages.
	const bool bCollected = Env->TickUntil(TEXT("five states"), [Server, Channel, &Received]()
	{
		Server->DrainStatePushes(Channel, Received);
		return Received.Num() >= 5;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("five states arrive"), bCollected);

	const TArray<FMTFWorkerStatePush> History = BuiltInOps->GetStatePushMessagesSince(0);
	TEST_ASSERT_GT_INT(TEXT("the worker kept the pushed messages"), History.Num(), 3);
	TEST_REQUIRE_TRUE(TEXT("the history has messages to page through"), History.Num() >= 4);
	TEST_ASSERT_TRUE(TEXT("the history is at most 64 messages"), History.Num() <= 64);

	int32 MatchedStates = 0;
	for (int32 Index = 0; Index < History.Num(); ++Index)
	{
		TEST_ASSERT_FALSE(TEXT("the history holds pushed messages, not keep-alives"), History[Index].States.IsEmpty());
		if (Index > 0)
		{
			TEST_ASSERT_TRUE(TEXT("message sequences rise by one"), History[Index].MessageSequence == (History[Index - 1].MessageSequence + 1));
		}

		for (const FMTFStatePushPayload& FromHistory : History[Index].States)
		{
			const FMTFStatePushPayload* Original = (FromHistory.Channel == Channel) ? Received.FindByPredicate([&FromHistory](const FMTFStatePushPayload& State)
			{
				return State.Sequence == FromHistory.Sequence;
			}) : nullptr;
			if (Original != nullptr)
			{
				++MatchedStates;
				TEST_ASSERT_TRUE(TEXT("history payload equals the received one"), FromHistory.Payload == Original->Payload);
				TEST_ASSERT_TRUE(TEXT("history worker frame equals the received one"), FromHistory.WorkerFrame == Original->WorkerFrame);
			}
		}
	}
	TEST_ASSERT_TRUE(TEXT("received states are found in the history"), MatchedStates >= 1);

	const int64 AfterSequence = History[1].MessageSequence;
	const TArray<FMTFWorkerStatePush> Later = BuiltInOps->GetStatePushMessagesSince(AfterSequence);
	TEST_REQUIRE_TRUE(TEXT("messages after a sequence are returned"), !Later.IsEmpty());
	TEST_ASSERT_TRUE(TEXT("the first later message follows the given sequence"), Later[0].MessageSequence == (AfterSequence + 1));

	const TArray<FMTFWorkerStatePush> Beyond = BuiltInOps->GetStatePushMessagesSince(History.Last().MessageSequence + 100000);
	TEST_ASSERT_TRUE(TEXT("nothing is newer than a far future sequence"), Beyond.IsEmpty());

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ClearStopsPushes::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ClearStopsPushes"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, false));

	TArray<FMTFStatePushPayload> Collected;
	const bool bCollected = Env->TickUntil(TEXT("three pushed states"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 3;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("three states arrive"), bCollected);

	// A quiet channel keeps the worker's push stream (and its keep-alives) running, whatever other channels exist.
	const FName QuietChannel(TEXT("StatePush.ClearStopsPushes.Quiet"));
	TEST_REQUIRE_TRUE(TEXT("quiet channel registered on the worker"), Ops->BeginChannel(QuietChannel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("EndChannel result"), Ops->EndChannel(Channel));

	// Pushes already in flight arrive in this window.
	TEST_REQUIRE_TRUE(TEXT("controller ticks while pushes settle"), TickControllerFor(Env, 0.5));
	DiscardStatePushes(Server, Channel);
	const int64 SettledSequence = Server->GetStatePushSequence(Channel);

	// The age is per worker push stream: the worker's keep-alives keep it fresh although the channel is gone.
	int32 KeepAliveRefreshes = 0;
	TEST_REQUIRE_TRUE(TEXT("controller ticks without a channel"), CountAgeRefreshesFor(Env, Server, Channel, 0.5, KeepAliveRefreshes));
	TEST_ASSERT_TRUE(TEXT("no push arrives after the channel is cleared"), Server->GetStatePushSequence(Channel) == SettledSequence);
	TEST_ASSERT_GT_INT(TEXT("keep-alives refresh the push age after the channel is cleared"), KeepAliveRefreshes, 0);

	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("channel registered again"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Again;
	TEST_REQUIRE_TRUE(TEXT("the new subscribe reply carries a state"), Server->DrainStatePushes(Channel, Again) >= 1);
	TEST_ASSERT_TRUE(TEXT("sequences continue above the settled one"), Again[0].Sequence > SettledSequence);

	Ops->EndChannel(Channel);
	Ops->EndChannel(QuietChannel);
}

void UMTFStatePush_E2E_KillSwitch::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.KillSwitch"));

	IConsoleVariable* KillSwitch = IConsoleManager::Get().FindConsoleVariable(KillSwitchCVarName);
	TEST_REQUIRE_TRUE(TEXT("kill switch cvar exists on the controller"), KillSwitch != nullptr);
	const int32 PriorValue = KillSwitch->GetInt();
	ON_SCOPE_EXIT
	{
		KillSwitch->Set(PriorValue, ECVF_SetByCode);
	};

	KillSwitch->Set(0, ECVF_SetByCode);
	TEST_ASSERT_FALSE(TEXT("server role refuses push with the switch off"), Server->SupportsStatePush());
	TEST_ASSERT_FALSE(TEXT("client role refuses push with the switch off"), Client->SupportsStatePush());

	KillSwitch->Set(1, ECVF_SetByCode);
	TEST_ASSERT_TRUE(TEXT("server role supports push with the switch on"), Server->SupportsStatePush());
	TEST_ASSERT_TRUE(TEXT("client role supports push with the switch on"), Client->SupportsStatePush());

	{
		TMTFScopedCVar<UMTFBuiltInServerOps> WorkerSwitchOff(BuiltInOps, KillSwitchCVarName, TEXT("0"));
		TEST_ASSERT_FALSE(TEXT("the worker refuses a channel with the switch off"), Ops->BeginChannel(Channel, 0.0, true));
	}

	TEST_ASSERT_TRUE(TEXT("the worker accepts a channel again after the switch is restored"), Ops->BeginChannel(Channel, 0.0, true));
	Ops->EndChannel(Channel);
}

void UMTFStatePush_Marshal_SchemaHash::RunTest_Implementation(UModularTestSuite* Suite)
{
#if !UE_BUILD_SHIPPING
	// The warning memory is process wide: clear it so the expected warning count holds on a rerun.
	UE::MTF::ResetStateSchemaWarningsForTest();
#endif

	const uint32 Hash = UE::MTF::GetStateSchemaHash(FMTFStatePush_TestState::StaticStruct());
	TEST_ASSERT_TRUE(TEXT("schema hash is set"), Hash != 0);
	TEST_ASSERT_TRUE(TEXT("schema hash is stable"), Hash == UE::MTF::GetStateSchemaHash(FMTFStatePush_TestState::StaticStruct()));
#if !UE_BUILD_SHIPPING
	// The two structs have different names, so only the hash without the struct name shows that the property order counts.
	const uint32 OrderHash = UE::MTF::GetStateSchemaHashIgnoringStructNameForTest(FMTFStatePush_TestState::StaticStruct());
	const uint32 ReorderedOrderHash = UE::MTF::GetStateSchemaHashIgnoringStructNameForTest(FMTFStatePush_TestStateReordered::StaticStruct());
	TEST_ASSERT_TRUE(TEXT("reordered properties change the schema hash"), OrderHash != ReorderedOrderHash);
#endif

	FMTFStatePush_TestState Input;
	Input.Marker = 7;
	Input.FillCount = 12;

	FMTFStatePushPayload Snapshot;
	Snapshot.Channel = FName(TEXT("StatePush.Unit"));
	Snapshot.Sequence = 1;
	Snapshot.Payload = SerializeTestState(Input, /*bUnversioned=*/true);
	Snapshot.bUnversioned = true;
	Snapshot.SchemaHash = Hash;

	FMTFStatePush_TestState Output;
	TEST_REQUIRE_TRUE(TEXT("matching schema unmarshals"), UE::MTF::UnmarshalStatePayload(Snapshot, Output));
	TEST_ASSERT_EQUAL_INT(TEXT("Marker"), Output.Marker, 7);
	TEST_ASSERT_EQUAL_INT(TEXT("FillCount"), Output.FillCount, 12);

	// One warning per struct and received hash.
	AddExpectedMessage(TEXT("layout differs from the worker's"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2, /*bIsRegex=*/false);

	FMTFStatePush_TestStateReordered ReorderedOutput;
	TEST_ASSERT_FALSE(TEXT("a reordered struct rejects the unversioned snapshot"), UE::MTF::UnmarshalStatePayload(Snapshot, ReorderedOutput));
	TEST_ASSERT_EQUAL_INT(TEXT("rejected snapshot leaves Marker untouched"), ReorderedOutput.Marker, 0);

	FMTFStatePushPayload Mismatched = Snapshot;
	Mismatched.SchemaHash = Hash + 1;
	FMTFStatePush_TestState MismatchedOutput;
	TEST_ASSERT_FALSE(TEXT("a different schema hash is rejected"), UE::MTF::UnmarshalStatePayload(Mismatched, MismatchedOutput));
	TEST_ASSERT_FALSE(TEXT("the same mismatch is rejected again (warned once)"), UE::MTF::UnmarshalStatePayload(Mismatched, MismatchedOutput));

	FMTFStatePushPayload Tagged;
	Tagged.Payload = SerializeTestState(Input);
	Tagged.SchemaHash = Hash + 1;
	FMTFStatePush_TestStateReordered TaggedOutput;
	TEST_REQUIRE_TRUE(TEXT("tagged snapshots skip the schema check"), UE::MTF::UnmarshalStatePayload(Tagged, TaggedOutput));
	TEST_ASSERT_EQUAL_INT(TEXT("tagged Marker matches by name"), TaggedOutput.Marker, 7);
	TEST_ASSERT_EQUAL_INT(TEXT("tagged FillCount matches by name"), TaggedOutput.FillCount, 12);
}

namespace
{
	// Steps Clock for FrameCount frames at FramesPerSecond from StartSeconds, sending a push whenever one is due. Returns how many were due.
	int32 CountDuePushes(FMTFStateChannelPushClock& Clock, double IntervalSeconds, double StartSeconds, double FramesPerSecond, int32 FrameCount)
	{
		int32 DueCount = 0;
		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			const double NowSeconds = StartSeconds + (static_cast<double>(Frame) / FramesPerSecond);
			if (Clock.IsPushDue(false, false, false, IntervalSeconds, NowSeconds))
			{
				++DueCount;
				Clock.NoteFramePush(IntervalSeconds, NowSeconds);
			}
		}
		return DueCount;
	}

	bool HasStateWithMarker(const TArray<FMTFStatePushPayload>& States, int32 Marker)
	{
		for (const FMTFStatePushPayload& State : States)
		{
			FMTFStatePush_TestState Unmarshalled;
			if (UnmarshalState(State, Unmarshalled) && (Unmarshalled.Marker == Marker))
			{
				return true;
			}
		}
		return false;
	}

	// Ticks the controller for Seconds and collects every state pushed for Channel meanwhile.
	bool CollectStatesFor(UMTFEnv* Env, UMTFServerRole* Server, FName Channel, double Seconds, TArray<FMTFStatePushPayload>& OutStates)
	{
		const double StartSeconds = FPlatformTime::Seconds();
		return Env->TickUntil(TEXT("collect pushed states"), [Server, Channel, StartSeconds, Seconds, &OutStates]()
		{
			Server->DrainStatePushes(Channel, OutStates);
			return (FPlatformTime::Seconds() - StartSeconds) >= Seconds;
		}, FMTFWaitOptions{ .MaxSeconds = Seconds + 30.0 });
	}
}

void UMTFStatePush_Clock_EveryFrameByDefault::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double IntervalSeconds = FMTFStateChannelPushClock::GetIntervalSeconds(0.0, 0.0);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("no rate cap means no interval"), static_cast<float>(IntervalSeconds), 0.0f);

	FMTFStateChannelPushClock Clock;
	const int32 DueCount = CountDuePushes(Clock, IntervalSeconds, 100.0, 60.0, 30);
	TEST_ASSERT_EQUAL_INT(TEXT("a channel without a cap pushes on every frame, dirty or not"), DueCount, 30);
}

void UMTFStatePush_Clock_IntervalCap::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double IntervalSeconds = FMTFStateChannelPushClock::GetIntervalSeconds(20.0, 0.0);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("20 Hz is 0.05 s"), static_cast<float>(IntervalSeconds), 0.05f);

	FMTFStateChannelPushClock Clock;
	const int32 FirstSecond = CountDuePushes(Clock, IntervalSeconds, 100.0, 60.0, 60);
	TEST_ASSERT_TRUE(TEXT("20 Hz at 60 fps pushes 20 times in a second"), FMath::Abs(FirstSecond - 20) <= 1);

	// A hitch: the schedule is far behind. One push now, then the normal cadence, no burst.
	const double AfterHitchSeconds = 101.3;
	TEST_ASSERT_TRUE(TEXT("the first frame after a hitch pushes"), Clock.IsPushDue(false, false, false, IntervalSeconds, AfterHitchSeconds));
	Clock.NoteFramePush(IntervalSeconds, AfterHitchSeconds);
	TEST_ASSERT_FALSE(TEXT("the next frame does not push (no catch-up burst)"), Clock.IsPushDue(false, false, false, IntervalSeconds, AfterHitchSeconds + (1.0 / 60.0)));

	const int32 AfterHitch = CountDuePushes(Clock, IntervalSeconds, AfterHitchSeconds + (1.0 / 60.0), 60.0, 60);
	TEST_ASSERT_TRUE(TEXT("the cadence continues at 20 Hz after the hitch"), FMath::Abs(AfterHitch - 20) <= 1);
}

void UMTFStatePush_Clock_IntervalFloor::RunTest_Implementation(UModularTestSuite* Suite)
{
	TEST_ASSERT_EQUAL_FLOAT(TEXT("no channel cap and no floor"), static_cast<float>(FMTFStateChannelPushClock::GetIntervalSeconds(0.0, 0.0)), 0.0f);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("channel cap only"), static_cast<float>(FMTFStateChannelPushClock::GetIntervalSeconds(30.0, 0.0)), static_cast<float>(1.0 / 30.0));
	TEST_ASSERT_EQUAL_FLOAT(TEXT("floor only"), static_cast<float>(FMTFStateChannelPushClock::GetIntervalSeconds(0.0, 20.0)), 0.05f);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("the floor is lower than the channel cap"), static_cast<float>(FMTFStateChannelPushClock::GetIntervalSeconds(30.0, 20.0)), 0.05f);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("the channel cap is lower than the floor"), static_cast<float>(FMTFStateChannelPushClock::GetIntervalSeconds(10.0, 20.0)), 0.1f);
}

void UMTFStatePush_Clock_DirtyOnly::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double IntervalSeconds = FMTFStateChannelPushClock::GetIntervalSeconds(10.0, 0.0);

	FMTFStateChannelPushClock Clock;
	TEST_ASSERT_FALSE(TEXT("a clean dirty-tracked channel is never due"), Clock.IsPushDue(true, false, false, IntervalSeconds, 100.0));
	TEST_ASSERT_FALSE(TEXT("an important mark does not matter on a clean channel"), Clock.IsPushDue(true, false, true, IntervalSeconds, 100.0));
	TEST_ASSERT_TRUE(TEXT("a channel that is not dirty-tracked ignores the dirty flag"), Clock.IsPushDue(false, false, false, IntervalSeconds, 100.0));
	TEST_ASSERT_TRUE(TEXT("a dirty channel is due before its first push"), Clock.IsPushDue(true, true, false, IntervalSeconds, 100.0));

	Clock.NoteFramePush(IntervalSeconds, 100.0);
	TEST_ASSERT_FALSE(TEXT("a normal mark waits for the interval"), Clock.IsPushDue(true, true, false, IntervalSeconds, 100.05));
	TEST_ASSERT_TRUE(TEXT("an important mark is due inside the interval"), Clock.IsPushDue(true, true, true, IntervalSeconds, 100.05));

	Clock.NoteFramePush(IntervalSeconds, 100.05);
	TEST_ASSERT_FALSE(TEXT("an important push leaves the schedule unchanged: a normal mark still waits"), Clock.IsPushDue(true, true, false, IntervalSeconds, 100.06));
	TEST_ASSERT_TRUE(TEXT("a normal mark is due once the original interval has elapsed"), Clock.IsPushDue(true, true, false, IntervalSeconds, 100.11));
}

void UMTFStatePush_StreamClock_KeepAlive::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double KeepAliveSeconds = 0.1;

	FMTFStatePushStreamClock Clock;
	Clock.NoteSent(100.0);
	TEST_ASSERT_FALSE(TEXT("not due right after a send"), Clock.IsKeepAliveDue(KeepAliveSeconds, 100.05));
	TEST_ASSERT_TRUE(TEXT("due after the keep-alive time of silence"), Clock.IsKeepAliveDue(KeepAliveSeconds, 100.11));

	Clock.NoteSent(100.11);
	TEST_ASSERT_FALSE(TEXT("a send (push, reply or keep-alive) delays the next keep-alive"), Clock.IsKeepAliveDue(KeepAliveSeconds, 100.15));
	TEST_ASSERT_TRUE(TEXT("due again after another silent interval"), Clock.IsKeepAliveDue(KeepAliveSeconds, 100.22));
	TEST_ASSERT_FALSE(TEXT("0 turns keep-alives off"), Clock.IsKeepAliveDue(0.0, 1000.0));
}

void UMTFStatePush_Buffer_KeepAliveAge::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));

	FMTFStatePushBuffer Buffer;
	Buffer.NoteRolePush(100.0);
	TEST_ASSERT_TRUE(TEXT("age is Max before the first state, even after a role push"), Buffer.GetSecondsSinceReceive(100.5) == TNumericLimits<double>::Max());

	TEST_ASSERT_TRUE(TEXT("sequence 1 accepted"), AddSnapshot(Buffer, Channel, 1, 101.0));
	TEST_ASSERT_EQUAL_FLOAT(TEXT("age counts from the state"), static_cast<float>(Buffer.GetSecondsSinceReceive(101.5)), 0.5f);

	Buffer.NoteRolePush(102.0);
	TEST_ASSERT_EQUAL_FLOAT(TEXT("a role push (keep-alive) refreshes the age"), static_cast<float>(Buffer.GetSecondsSinceReceive(102.25)), 0.25f);
	TEST_ASSERT_TRUE(TEXT("a role push does not move the latest sequence"), Buffer.GetLatestSequence() == 1);

	}

void UMTFStatePush_E2E_MaxPushHzCap::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.MaxPushHzCap"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 5.0, false));

	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel pushes"), CollectStatesFor(Env, Server, Channel, 2.0, Collected));

	// At most 5 pushes per second of worker time, plus the subscribe reply; every frame would be far more. The worker-time span keeps a slow machine from tripping the upper bound.
	TEST_REQUIRE_TRUE(TEXT("a few states arrive"), Collected.Num() >= 3);
	const double SpanSeconds = Collected.Last().WorkerSeconds - Collected[0].WorkerSeconds;
	TEST_ASSERT_TRUE(TEXT("a 5 Hz channel does not push every frame"), Collected.Num() <= static_cast<int32>((SpanSeconds * 5.0) + 3.0));
	const FStatePushSeriesCheck Check = CheckSeries(Collected);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), Check.bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("every state unmarshals"), Check.bUnmarshalled);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_DirtyOnlyKeepAlive::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.DirtyOnlyKeepAlive"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, Collected) >= 1);
	const int64 QuietSequence = Server->GetStatePushSequence(Channel);
	FMTFStatePush_TestState Before;
	TEST_REQUIRE_TRUE(TEXT("subscribe state unmarshals"), UnmarshalState(Collected.Last(), Before));

	// Clean channel: no state pushes, but the worker's keep-alives hold the push age down.
	int32 KeepAliveRefreshes = 0;
	TEST_REQUIRE_TRUE(TEXT("controller ticks during the quiet period"), CountAgeRefreshesFor(Env, Server, Channel, 1.0, KeepAliveRefreshes));
	TEST_ASSERT_TRUE(TEXT("no state is pushed while the channel is clean"), Server->GetStatePushSequence(Channel) == QuietSequence);
	TEST_ASSERT_GT_INT(TEXT("keep-alives refresh the push age several times"), KeepAliveRefreshes, 1);

	// A mark pushes the whole struct as of the push frame, not only the field that changed.
	Collected.Reset();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame result"), Ops->SetMarkerNextFrame(5, false));
	const bool bPushed = Env->TickUntil(TEXT("state with the new marker"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return HasStateWithMarker(Collected, 5);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("the marked change is pushed"), bPushed);

	TEST_REQUIRE_TRUE(TEXT("controller ticks after the push"), TickControllerFor(Env, 0.3));
	Server->DrainStatePushes(Channel, Collected);
	// The reply of the op that scheduled the mark carries the clean state; the mark itself causes one push.
	TEST_REQUIRE_EQUAL_INT(TEXT("one op reply state and one push for the mark"), Collected.Num(), 2);
	TEST_ASSERT_TRUE(TEXT("the states follow the last one in sequence"), (Collected[0].Sequence == (QuietSequence + 1)) && (Collected[1].Sequence == (QuietSequence + 2)));

	FMTFStatePush_TestState After;
	TEST_REQUIRE_TRUE(TEXT("pushed state unmarshals"), UnmarshalState(Collected[1], After));
	TEST_ASSERT_EQUAL_INT(TEXT("the push has the new marker"), After.Marker, 5);
	const FStatePushSeriesCheck Check = CheckSeries(Collected);
	TEST_ASSERT_TRUE(TEXT("the other fields are in the same full snapshot"), Check.bFieldsRoundTrip);
	TEST_ASSERT_TRUE(TEXT("the frame field was filled in the push frame"), Check.bFrameMatchesPayload);
	TEST_ASSERT_TRUE(TEXT("the frame field advanced while the channel was clean (not a stale value)"), After.Frame > Before.Frame);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ReplyCarriesCleanState::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ReplyCarriesCleanState"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);

	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel is clean"), TickControllerFor(Env, 0.5));
	States.Reset();
	TEST_REQUIRE_EQUAL_INT(TEXT("a clean channel pushed no state"), Server->DrainStatePushes(Channel, States), 0);

	// The op changes the state without marking the channel; the reply still carries the current state.
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(9), 9);
	TEST_REQUIRE_EQUAL_INT(TEXT("the reply of an op carries one state of the clean channel"), Server->DrainStatePushes(Channel, States), 1);
	FMTFStatePush_TestState Replied;
	TEST_REQUIRE_TRUE(TEXT("reply state unmarshals"), UnmarshalState(States[0], Replied));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state has the current marker"), Replied.Marker, 9);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_KeepAliveOffGoesSilent::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.KeepAliveOffGoesSilent"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TMTFScopedCVar<UMTFBuiltInServerOps> KeepAliveOff(BuiltInOps, TEXT("MTF.E2E.StateKeepAliveSeconds"), TEXT("0"));
	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);

	// With keep-alives off, nothing refreshes the age of a clean channel, which shows the keep-alive is what holds it down.
	const bool bSilent = Env->TickUntil(TEXT("push age passes 0.5 s"), [Server, Channel]()
	{
		return Server->GetSecondsSinceStatePush(Channel) > 0.5;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_ASSERT_TRUE(TEXT("a clean channel goes silent without keep-alives"), bSilent);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ImportantInsideInterval::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ImportantInsideInterval"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	// 0.25 Hz: the interval is 4 s, far longer than this test waits.
	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.25, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, Collected) >= 1);

	// The first mark is due at once (no frame push yet) and starts the interval.
	Collected.Reset();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame 1"), Ops->SetMarkerNextFrame(1, false));
	const bool bFirst = Env->TickUntil(TEXT("state with marker 1"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return HasStateWithMarker(Collected, 1);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("the first mark is pushed"), bFirst);

	Collected.Reset();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame 2"), Ops->SetMarkerNextFrame(2, false));
	TEST_REQUIRE_TRUE(TEXT("controller ticks inside the interval"), CollectStatesFor(Env, Server, Channel, 1.0, Collected));
	TEST_ASSERT_FALSE(TEXT("a normal mark inside the interval is not pushed"), HasStateWithMarker(Collected, 2));

	Collected.Reset();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame 3 important"), Ops->SetMarkerNextFrame(3, true));
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the important mark"), CollectStatesFor(Env, Server, Channel, 1.0, Collected));
	TEST_ASSERT_TRUE(TEXT("an important mark inside the interval is pushed"), HasStateWithMarker(Collected, 3));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_TwoChannelsShareWorkerFrame::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName ChannelA(TEXT("StatePush.TwoChannelsA"));
	const FName ChannelB(TEXT("StatePush.TwoChannelsB"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, ChannelA);
	DiscardStatePushes(Server, ChannelB);

	TEST_REQUIRE_TRUE(TEXT("channel A registered on the worker"), Ops->BeginChannel(ChannelA, 0.0, false));
	TEST_REQUIRE_TRUE(TEXT("channel B registered on the worker"), Ops->BeginChannel(ChannelB, 0.0, false));

	TArray<FMTFStatePushPayload> StatesA;
	TArray<FMTFStatePushPayload> StatesB;
	const bool bCollected = Env->TickUntil(TEXT("eight states per channel"), [Server, ChannelA, ChannelB, &StatesA, &StatesB]()
	{
		Server->DrainStatePushes(ChannelA, StatesA);
		Server->DrainStatePushes(ChannelB, StatesB);
		return (StatesA.Num() >= 8) && (StatesB.Num() >= 8);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("both channels push"), bCollected);

	// Both channels snapshot in the same worker frame, so their WorkerFrame values match (one message per frame carries both).
	TSet<int64> FramesA;
	for (const FMTFStatePushPayload& State : StatesA)
	{
		FramesA.Add(State.WorkerFrame);
	}

	int32 CommonFrames = 0;
	for (const FMTFStatePushPayload& State : StatesB)
	{
		CommonFrames += FramesA.Contains(State.WorkerFrame) ? 1 : 0;
	}
	TEST_ASSERT_TRUE(TEXT("at least five frames carry a state of both channels"), CommonFrames >= 5);

	Ops->EndChannel(ChannelA);
	Ops->EndChannel(ChannelB);
}

void UMTFStatePush_E2E_ResetMetricsClearsChannels::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ResetMetricsClearsChannels"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, false));
	TArray<FMTFStatePushPayload> Collected;
	const bool bCollected = Env->TickUntil(TEXT("three pushed states"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 3;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("three states arrive"), bCollected);

	// The controller calls this op at the end of every test.
	TEST_REQUIRE_TRUE(TEXT("ResetMetrics result"), BuiltInOps->ResetMetrics());

	// Pushes already in flight arrive in this window.
	TEST_REQUIRE_TRUE(TEXT("controller ticks while pushes settle"), TickControllerFor(Env, 0.5));
	DiscardStatePushes(Server, Channel);
	const int64 SettledSequence = Server->GetStatePushSequence(Channel);

	TEST_REQUIRE_TRUE(TEXT("controller ticks without a channel"), TickControllerFor(Env, 0.5));
	TEST_ASSERT_TRUE(TEXT("the test-end reset cleared the channel: no push arrives"), Server->GetStatePushSequence(Channel) == SettledSequence);

	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("channel registered again"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Again;
	TEST_REQUIRE_TRUE(TEXT("the new subscribe reply carries a state"), Server->DrainStatePushes(Channel, Again) >= 1);
	TEST_ASSERT_TRUE(TEXT("sequences continue above the settled one"), Again[0].Sequence > SettledSequence);

	// The test end also clears the states the controller received and did not drain, so they never show on a same-name channel of the next test.
	TEST_REQUIRE_TRUE(TEXT("channel registered for the controller side clear"), Ops->BeginChannel(Channel, 0.0, false));
	const bool bReceived = Env->TickUntil(TEXT("three states received, not drained"), [Server, Channel, SettledSequence]()
	{
		return Server->GetStatePushSequence(Channel) >= (SettledSequence + 3);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("states arrive and wait undrained"), bReceived);
	const int64 UndrainedSequence = Server->GetStatePushSequence(Channel);

	Env->ResetWorkerMetricValuesForTest();
	TEST_ASSERT_EQUAL_INT(TEXT("the controller buffers of the channel are cleared"), static_cast<int32>(Server->GetStatePushSequence(Channel)), 0);

	// Drained at once, so a state that survived the clear shows here and is not hidden by the discard below.
	TArray<FMTFStatePushPayload> Leftover;
	TEST_ASSERT_EQUAL_INT(TEXT("no undrained state survives the clear"), Server->DrainStatePushes(Channel, Leftover), 0);

	// Pushes already in flight arrive in this window; the new channel then starts clean.
	TEST_REQUIRE_TRUE(TEXT("controller ticks while pushes settle"), TickControllerFor(Env, 0.5));
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("channel registered after the clear"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Fresh;
	const bool bFresh = Env->TickUntil(TEXT("subscribe reply state"), [Server, Channel, &Fresh]()
	{
		Server->DrainStatePushes(Channel, Fresh);
		return !Fresh.IsEmpty();
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("the new subscribe reply carries a state"), bFresh);
	TEST_ASSERT_TRUE(TEXT("no undrained state of the cleared channel shows up"), Fresh[0].Sequence > UndrainedSequence);

	Ops->EndChannel(Channel);
}

namespace
{
	const FName StatePushUnitChannelA(TEXT("StatePush.UnitA"));
	const FName StatePushUnitChannelB(TEXT("StatePush.UnitB"));

	// A push message with one state per channel; the state's sequence and WorkerFrame are the message number.
	bool AddMessageStates(FMTFStatePushStreamTracker& Tracker, FMTFStatePushBuffer& BufferA, FMTFStatePushBuffer& BufferB, int64 MessageSequence, double NowSeconds)
	{
		if (!Tracker.NoteMessage(MessageSequence))
		{
			return false;
		}

		BufferA.Add(MakeSnapshot(StatePushUnitChannelA, MessageSequence), NowSeconds);
		BufferB.Add(MakeSnapshot(StatePushUnitChannelB, MessageSequence), NowSeconds);
		return true;
	}

	bool NoteMessages(FMTFStatePushStreamTracker& Tracker, int64 FirstSequence, int64 LastSequence)
	{
		bool bAllAccepted = true;
		for (int64 Sequence = FirstSequence; Sequence <= LastSequence; ++Sequence)
		{
			bAllAccepted &= Tracker.NoteMessage(Sequence);
		}
		return bAllAccepted;
	}

	// Frames that both lists reach must be in both: a frame is never split between channels.
	bool FramesAgree(const TArray<FMTFStatePushPayload>& StatesA, const TArray<FMTFStatePushPayload>& StatesB)
	{
		if (StatesA.IsEmpty() || StatesB.IsEmpty())
		{
			return false;
		}

		TSet<int64> FramesA;
		TSet<int64> FramesB;
		for (const FMTFStatePushPayload& State : StatesA)
		{
			FramesA.Add(State.WorkerFrame);
		}
		for (const FMTFStatePushPayload& State : StatesB)
		{
			FramesB.Add(State.WorkerFrame);
		}

		// States arrive in frame order, so the ends of each list give its range.
		const int64 FirstCommon = FMath::Max(StatesA[0].WorkerFrame, StatesB[0].WorkerFrame);
		const int64 LastCommon = FMath::Min(StatesA.Last().WorkerFrame, StatesB.Last().WorkerFrame);
		bool bAgree = true;
		for (const int64 Frame : FramesA)
		{
			bAgree &= (Frame < FirstCommon) || (Frame > LastCommon) || FramesB.Contains(Frame);
		}
		for (const int64 Frame : FramesB)
		{
			bAgree &= (Frame < FirstCommon) || (Frame > LastCommon) || FramesA.Contains(Frame);
		}
		return bAgree;
	}

	// Waits for MinCount states of a channel, collecting them with the repair of lost messages that DrainStatePushes does.
	bool CollectStatesUntil(UMTFEnv* Env, UMTFServerRole* Server, FName Channel, int32 MinCount, TArray<FMTFStatePushPayload>& OutStates)
	{
		return Env->TickUntil(TEXT("collect pushed states"), [Server, Channel, MinCount, &OutStates]()
		{
			Server->DrainStatePushes(Channel, OutStates);
			return OutStates.Num() >= MinCount;
		}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	}
}

void UMTFStatePush_Tracker_LostMiddleMessage::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double Start = 100.0;
	const double InsideWindow = Start + (FMTFStatePushStreamTracker::GapRepairSeconds * 0.5);
	const double PastWindow = Start + (FMTFStatePushStreamTracker::GapRepairSeconds * 1.5);

	FMTFStatePushStreamTracker Tracker;
	FMTFStatePushBuffer BufferA;
	FMTFStatePushBuffer BufferB;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), AddMessageStates(Tracker, BufferA, BufferB, 1, Start));
	TEST_ASSERT_TRUE(TEXT("message 3 accepted"), AddMessageStates(Tracker, BufferA, BufferB, 3, Start));
	TEST_ASSERT_TRUE(TEXT("a fresh gap waits"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Waiting);
	TEST_ASSERT_TRUE(TEXT("inside the window the gap still waits"), Tracker.CheckGap(InsideWindow) == FMTFStatePushStreamTracker::EGap::Waiting);
	TEST_ASSERT_TRUE(TEXT("past the window the gap is stale"), Tracker.CheckGap(PastWindow) == FMTFStatePushStreamTracker::EGap::Stale);
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 1"), Tracker.GetLastContiguousSequence() == 1);
	TEST_ASSERT_EQUAL_INT(TEXT("channel A holds messages 1 and 3"), BufferA.GetPendingCount(), 2);
	TEST_ASSERT_EQUAL_INT(TEXT("channel B holds messages 1 and 3"), BufferB.GetPendingCount(), 2);

	// The repair: the worker returns message 2 from its history, with both channels' states of that frame.
	TEST_ASSERT_TRUE(TEXT("the repaired message 2 is accepted"), AddMessageStates(Tracker, BufferA, BufferB, 2, PastWindow));
	TEST_ASSERT_TRUE(TEXT("the gap is closed"), Tracker.CheckGap(PastWindow) == FMTFStatePushStreamTracker::EGap::None);
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 3"), Tracker.GetLastContiguousSequence() == 3);

	const TArray<FMTFStatePushPayload> DrainedA = DrainBuffer(BufferA);
	const TArray<FMTFStatePushPayload> DrainedB = DrainBuffer(BufferB);
	TEST_ASSERT_EQUAL_STRING(TEXT("channel A drains every frame"), SequencesToString(DrainedA), TEXT("1,2,3"));
	TEST_ASSERT_EQUAL_STRING(TEXT("channel B drains every frame"), SequencesToString(DrainedB), TEXT("1,2,3"));
	TEST_ASSERT_TRUE(TEXT("both channels carry the same worker frames"), FramesAgree(DrainedA, DrainedB));
}

void UMTFStatePush_Tracker_TailLossRevealedByKeepAlive::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double Start = 100.0;
	const double PastWindow = Start + (FMTFStatePushStreamTracker::GapRepairSeconds * 1.5);

	FMTFStatePushStreamTracker Tracker;
	TEST_ASSERT_TRUE(TEXT("messages 1 and 2 accepted"), NoteMessages(Tracker, 1, 2));
	TEST_ASSERT_TRUE(TEXT("no gap before the keep-alive"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::None);

	Tracker.NoteKeepAlive(2);
	TEST_ASSERT_TRUE(TEXT("a keep-alive naming the last received message is no gap"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::None);

	// The worker's last message was 3, and it never arrived.
	Tracker.NoteKeepAlive(3);
	TEST_ASSERT_TRUE(TEXT("a keep-alive ahead of the received messages is a gap"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Waiting);
	TEST_ASSERT_TRUE(TEXT("the lost tail turns stale"), Tracker.CheckGap(PastWindow) == FMTFStatePushStreamTracker::EGap::Stale);
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 2"), Tracker.GetLastContiguousSequence() == 2);

	TEST_ASSERT_TRUE(TEXT("the late message 3 is accepted"), Tracker.NoteMessage(3));
	TEST_ASSERT_TRUE(TEXT("the late message closes the gap"), Tracker.CheckGap(PastWindow) == FMTFStatePushStreamTracker::EGap::None);

	FMTFStatePushStreamTracker GivenUp;
	NoteMessages(GivenUp, 1, 2);
	GivenUp.NoteKeepAlive(3);
	TEST_ASSERT_TRUE(TEXT("giving up counts the lost message"), GivenUp.SkipGap() == 1);
	TEST_ASSERT_TRUE(TEXT("giving up moves the last contiguous message to the named one"), GivenUp.GetLastContiguousSequence() == 3);
	TEST_ASSERT_TRUE(TEXT("no gap after giving up"), GivenUp.CheckGap(PastWindow) == FMTFStatePushStreamTracker::EGap::None);
}

void UMTFStatePush_Tracker_ContinuesAcrossClear::RunTest_Implementation(UModularTestSuite* Suite)
{
	FMTFStatePushStreamTracker Tracker;
	TEST_ASSERT_TRUE(TEXT("messages 1 to 5 accepted"), NoteMessages(Tracker, 1, 5));

	// Test end: the controller settles what it knows; the worker keeps counting.
	Tracker.ForgetKnownMessages();
	TEST_ASSERT_FALSE(TEXT("a replay of a settled message is dropped"), Tracker.NoteMessage(3));
	TEST_ASSERT_TRUE(TEXT("the next message of the worker is accepted"), Tracker.NoteMessage(6));
	TEST_ASSERT_TRUE(TEXT("the numbering continuing is no gap"), Tracker.CheckGap(100.0) == FMTFStatePushStreamTracker::EGap::None);
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 6"), Tracker.GetLastContiguousSequence() == 6);
}

void UMTFStatePush_Tracker_NewSessionRestartsAtOne::RunTest_Implementation(UModularTestSuite* Suite)
{
	FMTFStatePushStreamTracker OldSession;
	TEST_ASSERT_TRUE(TEXT("old session messages 1 to 9 accepted"), NoteMessages(OldSession, 1, 9));
	TEST_ASSERT_FALSE(TEXT("the old session reads numbering that restarts at 1 as a replay"), OldSession.NoteMessage(1));

	// A new claim is a new session, so the wire session starts a new tracker for it.
	FMTFStatePushStreamTracker NewSession;
	TEST_ASSERT_TRUE(TEXT("a new session accepts message 1"), NewSession.NoteMessage(1));
	TEST_ASSERT_TRUE(TEXT("message 1 of a new session is no gap"), NewSession.CheckGap(100.0) == FMTFStatePushStreamTracker::EGap::None);
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 1"), NewSession.GetLastContiguousSequence() == 1);

	FMTFStatePushStreamTracker MissedStart;
	TEST_ASSERT_TRUE(TEXT("a tracker whose first message is 3 accepts it"), MissedStart.NoteMessage(3));
	TEST_ASSERT_TRUE(TEXT("missing messages 1 and 2 is a gap"), MissedStart.CheckGap(100.0) == FMTFStatePushStreamTracker::EGap::Waiting);
	TEST_ASSERT_TRUE(TEXT("nothing is contiguous yet"), MissedStart.GetLastContiguousSequence() == 0);
}

void UMTFStatePush_Tracker_WrapSafe::RunTest_Implementation(UModularTestSuite* Suite)
{
	TEST_ASSERT_TRUE(TEXT("2 is newer than 1"), UE::MTF::IsMessageSequenceNewer(2, 1));
	TEST_ASSERT_FALSE(TEXT("1 is not newer than 2"), UE::MTF::IsMessageSequenceNewer(1, 2));
	TEST_ASSERT_FALSE(TEXT("a sequence is not newer than itself"), UE::MTF::IsMessageSequenceNewer(5, 5));
	TEST_ASSERT_TRUE(TEXT("the lowest value follows the highest one"), UE::MTF::IsMessageSequenceNewer(TNumericLimits<int64>::Min(), TNumericLimits<int64>::Max()));
	TEST_ASSERT_FALSE(TEXT("the highest value does not follow the lowest one"), UE::MTF::IsMessageSequenceNewer(TNumericLimits<int64>::Max(), TNumericLimits<int64>::Min()));
}

void UMTFStatePush_E2E_LostMiddleMessageRepaired::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName ChannelA(TEXT("StatePush.LostMiddleA"));
	const FName ChannelB(TEXT("StatePush.LostMiddleB"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	TEST_REQUIRE_TRUE(TEXT("channel A registered on the worker"), Ops->BeginChannel(ChannelA, 0.0, false));
	TEST_REQUIRE_TRUE(TEXT("channel B registered on the worker"), Ops->BeginChannel(ChannelB, 0.0, false));

	// Leaves the frames from before both channels existed behind.
	DiscardStatePushes(Server, ChannelA);
	DiscardStatePushes(Server, ChannelB);

	const int32 RepairedBefore = GetRepairedPushMessageCount();
	TEST_REQUIRE_TRUE(TEXT("the next push message is lost"), Ops->DropNextPushMessages(1));

	TArray<FMTFStatePushPayload> StatesA;
	TArray<FMTFStatePushPayload> StatesB;
	FDrainWaitTracker WaitTracker;
	const bool bCollected = Env->TickUntil(TEXT("ten states per channel"), [Server, ChannelA, ChannelB, &StatesA, &StatesB, &WaitTracker]()
	{
		WaitTracker.Note(Server->DrainStatePushes(ChannelA, StatesA));
		WaitTracker.Note(Server->DrainStatePushes(ChannelB, StatesB));
		return (StatesA.Num() >= 10) && (StatesB.Num() >= 10);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("both channels keep delivering after the loss"), bCollected);

	// Both channels push every frame, so only a held-back repair makes a wait this long.
	TEST_ASSERT_TRUE(TEXT("the lost message held the channels until it was repaired"), WaitTracker.WasHeldForRepair());

	TEST_ASSERT_TRUE(TEXT("the controller fetched the lost message from the worker's history"), GetRepairedPushMessageCount() > RepairedBefore);
	TEST_ASSERT_TRUE(TEXT("channel A has no missing state"), CheckSeries(StatesA).bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("channel B has no missing state"), CheckSeries(StatesB).bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("both channels carry the same worker frames, the repaired frame included"), FramesAgree(StatesA, StatesB));

	Ops->EndChannel(ChannelA);
	Ops->EndChannel(ChannelB);
}

void UMTFStatePush_E2E_LostPushOnQuietChannelRepaired::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.LostPushQuiet"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, Collected) >= 1);

	// The only push of this channel is in the lost message. Later messages or keep-alives of the worker name a newer message than the controller has.
	Collected.Reset();
	const int32 RepairedBefore = GetRepairedPushMessageCount();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrameLosePush result"), Ops->SetMarkerNextFrameLosePush(5));
	FDrainWaitTracker WaitTracker;
	const bool bRecovered = Env->TickUntil(TEXT("state with the new marker"), [Server, Channel, &Collected, &WaitTracker]()
	{
		WaitTracker.Note(Server->DrainStatePushes(Channel, Collected));
		return HasStateWithMarker(Collected, 5);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_ASSERT_TRUE(TEXT("the lost push is fetched from the worker's history"), bRecovered);
	TEST_ASSERT_TRUE(TEXT("no state is missing"), CheckSeries(Collected).bSequencesContiguous);

	// The op reply state drains at once; the marked state waits for the keep-alive that names the loss and the repair hold.
	TEST_ASSERT_TRUE(TEXT("the push was lost and repaired, not delivered"), WaitTracker.WasHeldForRepair());

	TEST_ASSERT_TRUE(TEXT("the controller fetched the lost push from the worker's history"), GetRepairedPushMessageCount() > RepairedBefore);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ShouldSendSkip::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ShouldSendSkip"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel with a Skip hook registered on the worker"), Ops->BeginChannelWithHook(Channel, 0));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries the first state"), Server->DrainStatePushes(Channel, Collected) >= 1);
	const int64 QuietSequence = Server->GetStatePushSequence(Channel);

	// The hook decides after the first snapshot: no frame push, and the stream keep-alive still holds the push age down.
	int32 KeepAliveRefreshes = 0;
	TEST_REQUIRE_TRUE(TEXT("controller ticks during the quiet period"), CountAgeRefreshesFor(Env, Server, Channel, 0.5, KeepAliveRefreshes));
	TEST_ASSERT_TRUE(TEXT("a Skip hook suppresses every due frame push"), Server->GetStatePushSequence(Channel) == QuietSequence);
	TEST_ASSERT_GT_INT(TEXT("the keep-alive still flows"), KeepAliveRefreshes, 0);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ShouldSendImportantBypassesFloor::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName HookedChannel(TEXT("StatePush.ImportantHooked"));
	const FName PlainChannel(TEXT("StatePush.ImportantPlain"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());

	TMTFScopedCVar<UMTFBuiltInServerOps> FloorTwoHz(BuiltInOps, TEXT("MTF.E2E.StatePushMaxHz"), TEXT("2"));
	TEST_REQUIRE_TRUE(TEXT("channel with a SendImportant hook registered"), Ops->BeginChannelWithHook(HookedChannel, 1));
	TEST_REQUIRE_TRUE(TEXT("channel without a hook registered"), Ops->BeginChannel(PlainChannel, 0.0, false));

	// Leaves the replies of the two Begin ops behind.
	DiscardStatePushes(Server, HookedChannel);
	DiscardStatePushes(Server, PlainChannel);

	TArray<FMTFStatePushPayload> HookedStates;
	TArray<FMTFStatePushPayload> PlainStates;
	const double StartSeconds = FPlatformTime::Seconds();
	const bool bCollected = Env->TickUntil(TEXT("collect pushed states"), [Server, HookedChannel, PlainChannel, StartSeconds, &HookedStates, &PlainStates]()
	{
		Server->DrainStatePushes(HookedChannel, HookedStates);
		Server->DrainStatePushes(PlainChannel, PlainStates);
		return (FPlatformTime::Seconds() - StartSeconds) >= 1.0;
	}, FMTFWaitOptions{ .MaxSeconds = 30.0 });
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channels push"), bCollected);

	// The floor allows about 2 pushes in 1 s; the hooked channel pushes on every worker frame. Compared with the worker frames the states span, so a slow worker does not fail it.
	TEST_REQUIRE_TRUE(TEXT("the hooked channel pushed"), HookedStates.Num() >= 2);
	const int64 HookedFrameSpan = HookedStates.Last().WorkerFrame - HookedStates[0].WorkerFrame;
	TEST_ASSERT_TRUE(TEXT("a SendImportant hook ignores the 2 Hz floor"), (HookedStates.Num() >= 8) && (static_cast<int64>(HookedStates.Num()) * 2 >= HookedFrameSpan));
	TEST_ASSERT_TRUE(TEXT("a channel without a hook stays under the 2 Hz floor"), PlainStates.Num() <= 6);

	Ops->EndChannel(HookedChannel);
	Ops->EndChannel(PlainChannel);
}

void UMTFStatePush_E2E_ShouldSendUnsetIsBuiltIn::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName HooklessChannel(TEXT("StatePush.HooklessChannel"));
	const FName PlainChannel(TEXT("StatePush.HooklessPlain"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, HooklessChannel);
	DiscardStatePushes(Server, PlainChannel);

	TEST_REQUIRE_TRUE(TEXT("channel registered through the hook op with mode 2 (no hook)"), Ops->BeginChannelWithHook(HooklessChannel, 2));
	TArray<FMTFStatePushPayload> HooklessStates;
	TEST_REQUIRE_TRUE(TEXT("the channel pushes every frame"), CollectStatesUntil(Env, Server, HooklessChannel, 5, HooklessStates));
	Ops->EndChannel(HooklessChannel);

	TEST_REQUIRE_TRUE(TEXT("plain channel registered"), Ops->BeginChannel(PlainChannel, 0.0, false));
	TArray<FMTFStatePushPayload> PlainStates;
	TEST_REQUIRE_TRUE(TEXT("the plain channel pushes every frame"), CollectStatesUntil(Env, Server, PlainChannel, 5, PlainStates));
	Ops->EndChannel(PlainChannel);

	const FStatePushSeriesCheck HooklessCheck = CheckSeries(HooklessStates);
	const FStatePushSeriesCheck PlainCheck = CheckSeries(PlainStates);
	TEST_ASSERT_TRUE(TEXT("both push complete, contiguous states"), HooklessCheck.bUnmarshalled && HooklessCheck.bSequencesContiguous && PlainCheck.bUnmarshalled && PlainCheck.bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("an unset hook pushes on every frame like the built-in rules"), HooklessCheck.bFillCountRising && HooklessCheck.bWorkerFrameNonDecreasing);
}

void UMTFStatePush_E2E_StaleHandleIsNoOp::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.StaleHandle"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	// A handle of a cleared channel marks nothing, also when a channel of the same name exists again. The stale mark runs on the next worker frame,
	// so the channel of the same name is registered first: a handle that matched by name would mark it.
	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("a copy of the handle is valid while the channel exists"), Ops->KeepHandle());
	TEST_REQUIRE_TRUE(TEXT("EndChannel result"), Ops->EndChannel(Channel));
	TEST_REQUIRE_TRUE(TEXT("channel of the same name registered again"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_FALSE(TEXT("the copy is not valid after the channel is cleared"), Ops->MarkKeptHandleNextFrame());
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the stale mark"), TickControllerFor(Env, 0.6));
	// The op reply of the mark carries one snapshot of the channel; a push from the stale mark would be a second state.
	TEST_ASSERT_LT_INT(TEXT("a stale handle did not mark the new channel"), Server->DrainStatePushes(Channel, States), 2);

	// The same after the test-end reset, which drops every channel.
	TEST_REQUIRE_TRUE(TEXT("a copy of the new handle is valid"), Ops->KeepHandle());
	TEST_REQUIRE_TRUE(TEXT("ResetMetrics result"), BuiltInOps->ResetMetrics());
	TEST_REQUIRE_TRUE(TEXT("channel registered after the reset"), Ops->BeginChannel(Channel, 0.0, true));
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_FALSE(TEXT("the copy is not valid after the reset"), Ops->MarkKeptHandleNextFrame());
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the second stale mark"), TickControllerFor(Env, 0.6));
	TEST_ASSERT_LT_INT(TEXT("a handle from before the reset did not mark the new channel"), Server->DrainStatePushes(Channel, States), 2);

	// The current handle still works.
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame result"), Ops->SetMarkerNextFrame(4, false));
	const bool bPushed = Env->TickUntil(TEXT("state with the new marker"), [Server, Channel, &States]()
	{
		Server->DrainStatePushes(Channel, States);
		return HasStateWithMarker(States, 4);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_ASSERT_TRUE(TEXT("the current handle marks its channel"), bPushed);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_Tracker_ReplyHeldUntilMessageArrives::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double Start = 100.0;
	FMTFStatePushStreamTracker Tracker;
	FMTFStatePushBuffer Buffer;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), Tracker.NoteMessage(1));
	AddSnapshot(Buffer, StatePushUnitChannelA, 1, Start);

	// The reply snapshot (state 3) was taken after the worker push message 2, which has not arrived.
	TArray<FMTFStatePushPayload> ReplyStates;
	ReplyStates.Add(MakeSnapshot(StatePushUnitChannelA, 3));
	TEST_ASSERT_TRUE(TEXT("a reply after a missing message is held"), Tracker.HoldReplyStates(2, ReplyStates));
	TEST_ASSERT_TRUE(TEXT("the held states left the caller"), ReplyStates.IsEmpty());
	TEST_ASSERT_TRUE(TEXT("the reply reveals the missing message"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Waiting);

	TArray<FMTFStatePushPayload> Released;
	Tracker.ReleaseReplyStates(Released);
	TEST_ASSERT_TRUE(TEXT("nothing is released while the message is missing"), Released.IsEmpty());

	// Message 2 arrives or is repaired: its state first, then the released reply state.
	TEST_ASSERT_TRUE(TEXT("message 2 accepted"), Tracker.NoteMessage(2));
	AddSnapshot(Buffer, StatePushUnitChannelA, 2, Start);
	Tracker.ReleaseReplyStates(Released);
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state is released"), Released.Num(), 1);
	for (FMTFStatePushPayload& State : Released)
	{
		Buffer.Add(MoveTemp(State), Start);
	}
	TEST_ASSERT_EQUAL_STRING(TEXT("the states drain in order"), SequencesToString(DrainBuffer(Buffer)), TEXT("1,2,3"));
	TEST_ASSERT_TRUE(TEXT("no gap is left"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::None);

	// A reply after a message that arrived, or before any push message, is added at once.
	TArray<FMTFStatePushPayload> Immediate;
	Immediate.Add(MakeSnapshot(StatePushUnitChannelA, 4));
	TEST_ASSERT_FALSE(TEXT("a reply after an arrived message is not held"), Tracker.HoldReplyStates(2, Immediate));
	TEST_ASSERT_FALSE(TEXT("a reply before any push message is not held"), Tracker.HoldReplyStates(0, Immediate));
	TEST_ASSERT_EQUAL_INT(TEXT("the states stay with the caller"), Immediate.Num(), 1);
}

void UMTFStatePush_Tracker_ReplyReleasedBySkipOrDroppedByClear::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double Start = 100.0;
	const double PastWindow = Start + (FMTFStatePushStreamTracker::GapRepairSeconds * 1.5);

	// Messages 2 and 3 never arrive and the worker has no history of them any more.
	FMTFStatePushStreamTracker Tracker;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), Tracker.NoteMessage(1));
	TArray<FMTFStatePushPayload> ReplyStates;
	ReplyStates.Add(MakeSnapshot(StatePushUnitChannelA, 5));
	TEST_ASSERT_TRUE(TEXT("a reply after message 3 is held"), Tracker.HoldReplyStates(3, ReplyStates));
	TEST_ASSERT_TRUE(TEXT("the gap waits"), Tracker.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Waiting);
	TEST_ASSERT_TRUE(TEXT("the gap turns stale"), Tracker.CheckGap(PastWindow) == FMTFStatePushStreamTracker::EGap::Stale);
	TEST_ASSERT_TRUE(TEXT("giving up counts both lost messages"), Tracker.SkipGap() == 2);

	TArray<FMTFStatePushPayload> Released;
	Tracker.ReleaseReplyStates(Released);
	TEST_ASSERT_EQUAL_STRING(TEXT("skipping releases the reply state"), SequencesToString(Released), TEXT("5"));
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 3"), Tracker.GetLastContiguousSequence() == 3);

	// Test end: held reply states of the old test are dropped.
	FMTFStatePushStreamTracker Cleared;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted by the second tracker"), Cleared.NoteMessage(1));
	TArray<FMTFStatePushPayload> OldReplyStates;
	OldReplyStates.Add(MakeSnapshot(StatePushUnitChannelA, 5));
	TEST_ASSERT_TRUE(TEXT("a reply after message 2 is held"), Cleared.HoldReplyStates(2, OldReplyStates));
	Cleared.ForgetKnownMessages();

	TArray<FMTFStatePushPayload> ReleasedAfterClear;
	Cleared.ReleaseReplyStates(ReleasedAfterClear);
	TEST_ASSERT_TRUE(TEXT("the test-end clear dropped the held states"), ReleasedAfterClear.IsEmpty());
	TEST_ASSERT_TRUE(TEXT("no gap after the clear"), Cleared.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::None);
}

void UMTFStatePush_E2E_ReplyAheadOfLostPushIsHeld::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ReplyAheadOfLostPush"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply state arrives"), CollectStatesUntil(Env, Server, Channel, 1, Collected));

	// The push message of the marked frame is lost. The replies of the polls after that frame carry its number and reach the controller
	// before a later message names the loss, so their states must wait for the repaired push state, which has the lower sequence.
	const int32 RepairedBefore = GetRepairedPushMessageCount();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrameLosePush result"), Ops->SetMarkerNextFrameLosePush(5));
	bool bLostPushSent = false;
	for (int32 Attempt = 0; (Attempt < 300) && !bLostPushSent; ++Attempt)
	{
		bLostPushSent = Ops->IsLostPushSent();
	}
	TEST_REQUIRE_TRUE(TEXT("the worker passed the frame of the lost push"), bLostPushSent);

	FDrainWaitTracker WaitTracker;
	const bool bPushed = Env->TickUntil(TEXT("state with the new marker"), [Server, Channel, &Collected, &WaitTracker]()
	{
		WaitTracker.Note(Server->DrainStatePushes(Channel, Collected));
		return HasStateWithMarker(Collected, 5);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_ASSERT_TRUE(TEXT("the marked state arrives"), bPushed);

	// The held reply states and the repaired push state drain together after the repair hold; nothing drains before it.
	TEST_ASSERT_TRUE(TEXT("the push was lost and repaired, not delivered"), WaitTracker.WasHeldForRepair());

	TEST_ASSERT_TRUE(TEXT("the controller fetched the lost push from the worker's history"), GetRepairedPushMessageCount() > RepairedBefore);

	TEST_REQUIRE_TRUE(TEXT("controller ticks while the repair settles"), CollectStatesFor(Env, Server, Channel, 0.6, Collected));
	const FStatePushSeriesCheck Check = CheckSeries(Collected);
	TEST_ASSERT_TRUE(TEXT("no state is missing or out of order, the lost push state included"), Check.bSequencesContiguous && Check.bFillCountRising);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_WaitForStatePush::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.WaitFor"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	// Passes once a pushed state satisfies the predicate; the drained states come back in order.
	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame result"), Ops->SetMarkerNextFrame(9, false));
	TArray<FMTFStatePushPayload> Drained;
	const bool bReached = Env->WaitForStatePush(Server, Channel, [](const FMTFStatePushPayload& State)
	{
		FMTFStatePush_TestState Decoded;
		return UnmarshalState(State, Decoded) && (Decoded.Marker == 9);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 }, &Drained);
	TEST_ASSERT_TRUE(TEXT("a state with the new marker arrives"), bReached);
	TEST_ASSERT_TRUE(TEXT("the drained states hold that state"), HasStateWithMarker(Drained, 9));
	TEST_ASSERT_TRUE(TEXT("the drained states are in sequence order"), CheckSeries(Drained).bSequencesContiguous);

	// A state that never comes: times out (this one is expected, so it logs no error).
	const double TimeoutStartSeconds = FPlatformTime::Seconds();
	const bool bNeverReached = Env->WaitForStatePush(Server, Channel, [](const FMTFStatePushPayload& State)
	{
		FMTFStatePush_TestState Decoded;
		return UnmarshalState(State, Decoded) && (Decoded.Marker == 12345);
	}, FMTFWaitOptions{ .MaxSeconds = 1.0, .bExpectTimeout = true });
	TEST_ASSERT_TRUE(TEXT("a marker nobody sets times out"), !bNeverReached);
	TEST_ASSERT_TRUE(TEXT("the wait lasted until its cap"), (FPlatformTime::Seconds() - TimeoutStartSeconds) >= 0.9);
	Ops->EndChannel(Channel);

	// A channel nobody began never pushes, so the wait times out the same way.
	const FName NeverBegun(TEXT("StatePush.WaitFor.NeverBegun"));
	const bool bNeverBegunReached = Env->WaitForStatePush(Server, NeverBegun, [](const FMTFStatePushPayload&)
	{
		return true;
	}, FMTFWaitOptions{ .MaxSeconds = 0.5, .bExpectTimeout = true });
	TEST_ASSERT_TRUE(TEXT("a channel that was never begun times out"), !bNeverBegunReached);
}

void UMTFStatePush_E2E_WaitForStatePushInProcess::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.WaitFor.InProcess"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	const bool bReached = Env->WaitForStatePush(Server, Channel, [](const FMTFStatePushPayload&)
	{
		return true;
	}, FMTFWaitOptions{ .MaxSeconds = 0.5, .bExpectTimeout = true });
	TEST_ASSERT_TRUE(TEXT("a channel nobody began never satisfies the wait"), !bReached);
	TEST_ASSERT_TRUE(TEXT("a channel nobody began has no worker frame"), Server->GetStatePushWorkerFrame(Channel) == 0);

	// The op reply already holds the new marker, so the wait passes on its first look; the drained states come back in order.
	TEST_REQUIRE_TRUE(TEXT("channel registered on the role"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(9), 9);
	TArray<FMTFStatePushPayload> Drained;
	const bool bMarkerReached = Env->WaitForStatePush(Server, Channel, [](const FMTFStatePushPayload& State)
	{
		FMTFStatePush_TestState Decoded;
		return UnmarshalState(State, Decoded) && (Decoded.Marker == 9);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 }, &Drained);
	TEST_ASSERT_TRUE(TEXT("a state with the new marker arrives"), bMarkerReached);
	TEST_ASSERT_TRUE(TEXT("the drained states hold that state"), HasStateWithMarker(Drained, 9));
	TEST_ASSERT_TRUE(TEXT("the drained states are in sequence order"), CheckSeries(Drained).bSequencesContiguous);
	TEST_REQUIRE_TRUE(TEXT("states were drained"), !Drained.IsEmpty());
	TEST_ASSERT_TRUE(TEXT("the worker frame accessor gives the newest state's frame"), (Server->GetStatePushWorkerFrame(Channel) > 0) && (Server->GetStatePushWorkerFrame(Channel) == Drained.Last().WorkerFrame));

	// A marker nobody sets times out (expected, so it logs no error).
	const bool bNeverReached = Env->WaitForStatePush(Server, Channel, [](const FMTFStatePushPayload& State)
	{
		FMTFStatePush_TestState Decoded;
		return UnmarshalState(State, Decoded) && (Decoded.Marker == 12345);
	}, FMTFWaitOptions{ .MaxSeconds = 1.0, .bExpectTimeout = true });
	TEST_ASSERT_TRUE(TEXT("a marker nobody sets times out"), !bNeverReached);
	Ops->EndChannel(Channel);
}

void UMTFStatePush_Buffer_LatestWorkerFrame::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));
	const double Now = 100.0;

	FMTFStatePushBuffer Buffer;
	TEST_ASSERT_TRUE(TEXT("a new buffer has no worker frame"), Buffer.GetLatestWorkerFrame() == 0);

	// WorkerFrame equals the sequence in MakeSnapshot; arrival order 3, 1, 2.
	AddSnapshot(Buffer, Channel, 3, Now);
	AddSnapshot(Buffer, Channel, 1, Now);
	AddSnapshot(Buffer, Channel, 2, Now);
	TEST_ASSERT_TRUE(TEXT("older sequences arriving later do not lower it"), Buffer.GetLatestWorkerFrame() == 3);

	DrainBuffer(Buffer);
	TEST_ASSERT_TRUE(TEXT("draining keeps it"), Buffer.GetLatestWorkerFrame() == 3);

	TEST_ASSERT_FALSE(TEXT("a drained replay is dropped"), AddSnapshot(Buffer, Channel, 2, Now));
	TEST_ASSERT_TRUE(TEXT("a replay does not change it"), Buffer.GetLatestWorkerFrame() == 3);

	AddSnapshot(Buffer, Channel, 4, Now);
	TEST_ASSERT_TRUE(TEXT("a newer sequence raises it"), Buffer.GetLatestWorkerFrame() == 4);
}

void UMTFStatePush_Handle_MarkFromAnyThreadNoOp::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FMTFStateChannelHandle Handle;
	TEST_ASSERT_FALSE(TEXT("a default handle is not valid"), Handle.IsValid());

	Async(EAsyncExecution::ThreadPool, [Handle]()
	{
		Handle.MarkDirtyFromAnyThread();
	}).Wait();
	TEST_ASSERT_FALSE(TEXT("a mark from another thread leaves it invalid"), Handle.IsValid());
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, MarkHandleFromThreadAfter, double, DelaySeconds)

bool UMTFStatePush_ServerOps::MarkHandleFromThreadAfter_Impl(double DelaySeconds)
{
	// The handle is copied on the game thread; the task only marks it.
	Async(EAsyncExecution::ThreadPool, [Handle = GStatePushHandle, DelaySeconds]()
	{
		FPlatformProcess::Sleep(static_cast<float>(DelaySeconds));
		Handle.MarkDirtyFromAnyThread();
	});
	return GStatePushHandle.IsValid();
}

void UMTFStatePush_E2E_WorkerFrameAccessor::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.WorkerFrameAccessor"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);
	TEST_ASSERT_TRUE(TEXT("a channel nobody began has no worker frame"), Server->GetStatePushWorkerFrame(Channel) == 0);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	const int64 SubscribeFrame = Server->GetStatePushWorkerFrame(Channel);
	TEST_ASSERT_TRUE(TEXT("the accessor gives the worker frame of the last state"), (SubscribeFrame > 0) && (SubscribeFrame == States.Last().WorkerFrame));

	// Keep-alives of a clean channel carry no state, so the frame stays.
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel is clean"), TickControllerFor(Env, 0.5));
	TEST_ASSERT_TRUE(TEXT("the worker frame does not move while the channel is clean"), Server->GetStatePushWorkerFrame(Channel) == SubscribeFrame);

	States.Reset();
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame result"), Ops->SetMarkerNextFrame(5, false));
	const bool bPushed = Env->TickUntil(TEXT("state with the new marker"), [Server, Channel, &States]()
	{
		Server->DrainStatePushes(Channel, States);
		return HasStateWithMarker(States, 5);
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("the marked change is pushed"), bPushed);
	TEST_ASSERT_TRUE(TEXT("the worker frame rises with the pushed state"), Server->GetStatePushWorkerFrame(Channel) > SubscribeFrame);
	TEST_ASSERT_TRUE(TEXT("the accessor gives the worker frame of the newest state"), Server->GetStatePushWorkerFrame(Channel) == States.Last().WorkerFrame);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_MarkDirtyFromAnyThread::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.MarkDirtyFromAnyThread"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, Collected) >= 1);
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel is clean"), TickControllerFor(Env, 0.5));
	TEST_REQUIRE_EQUAL_INT(TEXT("a clean channel pushed no state"), Server->DrainStatePushes(Channel, Collected), 0);

	// The mark comes after the op reply, so the reply snapshot does not clear it.
	TEST_REQUIRE_TRUE(TEXT("the handle is valid on the worker"), Ops->MarkHandleFromThreadAfter(0.2));
	const int64 AfterOpSequence = Server->GetStatePushSequence(Channel);
	const bool bPushed = Env->TickUntil(TEXT("state pushed for the thread mark"), [Server, Channel, AfterOpSequence]()
	{
		return Server->GetStatePushSequence(Channel) > AfterOpSequence;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_ASSERT_TRUE(TEXT("a mark from another thread pushes the channel"), bPushed);

	// One mark gives one push: the flag is taken, not left set.
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the push settles"), TickControllerFor(Env, 0.5));
	Server->DrainStatePushes(Channel, Collected);
	TEST_ASSERT_TRUE(TEXT("one push for the mark"), Collected.Last().Sequence == (AfterOpSequence + 1));
	const FStatePushSeriesCheck Check = CheckSeries(Collected);
	TEST_ASSERT_TRUE(TEXT("no state is missing or out of order"), Check.bSequencesContiguous && Check.bFillCountRising);

	Ops->EndChannel(Channel);
}

namespace
{
	int32 GStatePushOpCalls = 0;

	bool BeginMarkerTestChannel(FName Channel, int32 Marker)
	{
		FMTFStateChannelSettings Settings;
		Settings.bPushOnlyWhenDirty = true;
		TFunction<void(FMTFStatePush_TestState&)> Fill = [Marker](FMTFStatePush_TestState& OutState)
		{
			OutState.Marker = Marker;
		};
		return UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, MoveTemp(Fill), Settings);
	}

	// Marker of the only state in States, or INDEX_NONE when there is not exactly one.
	int32 OnlyStateMarker(const TArray<FMTFStatePushPayload>& States)
	{
		FMTFStatePush_TestState Decoded;
		return ((States.Num() == 1) && UnmarshalState(States[0], Decoded)) ? Decoded.Marker : INDEX_NONE;
	}
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginMarkerChannel, FName, Channel, int32, Marker)

bool UMTFStatePush_ServerOps::BeginMarkerChannel_Impl(FName Channel, int32 Marker)
{
	return BeginMarkerTestChannel(Channel, Marker);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginFillCallsOpChannel, FName, Channel)

bool UMTFStatePush_ServerOps::BeginFillCallsOpChannel_Impl(FName Channel)
{
	GStatePushOpCalls = 0;
	FMTFStateChannelSettings Settings;
	Settings.bPushOnlyWhenDirty = true;
	TFunction<void(FMTFStatePush_TestState&)> Fill = [WeakOps = TWeakObjectPtr<UMTFStatePush_ServerOps>(this)](FMTFStatePush_TestState& OutState)
	{
		if (UMTFStatePush_ServerOps* Ops = WeakOps.Get())
		{
			Ops->CountFillCall();
		}
		OutState.Marker = 1;
	};
	return UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, MoveTemp(Fill), Settings);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, int32, CountFillCall)

int32 UMTFStatePush_ServerOps::CountFillCall_Impl()
{
	return ++GStatePushOpCalls;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, IsKeptHandleValid)

bool UMTFStatePush_ServerOps::IsKeptHandleValid_Impl()
{
	return GStatePushKeptHandle.IsValid();
}

MTF_DEFINE_CLIENT_OPERATION(UMTFStatePush_ClientOps, bool, BeginMarkerChannel, FName, Channel, int32, Marker)

bool UMTFStatePush_ClientOps::BeginMarkerChannel_Impl(FName Channel, int32 Marker)
{
	return BeginMarkerTestChannel(Channel, Marker);
}

void UMTFStatePush_IP_SupportsAndFramePush::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.FramePush"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("channel registered on the role"), Ops->BeginChannel(Channel, 0.0, false));

	// The subscribe reply state plus one push per world tick of the wait.
	TArray<FMTFStatePushPayload> States;
	const bool bCollected = Env->TickUntil(TEXT("six pushed states"), [Server, Channel, &States]()
	{
		Server->DrainStatePushes(Channel, States);
		return States.Num() >= 6;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("the reply state and several frame pushes arrived"), bCollected);

	const FStatePushSeriesCheck Check = CheckSeries(States);
	TEST_ASSERT_TRUE(TEXT("every state unmarshals"), Check.bUnmarshalled);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), Check.bSequencesContiguous);
	TEST_ASSERT_TRUE(TEXT("worker frame does not go back"), Check.bWorkerFrameNonDecreasing);
	TEST_ASSERT_TRUE(TEXT("fill count rises by one per state"), Check.bFillCountRising);
	TEST_ASSERT_TRUE(TEXT("struct fields round trip"), Check.bFieldsRoundTrip);
	TEST_ASSERT_TRUE(TEXT("state frame equals the payload worker frame"), Check.bFrameMatchesPayload);

	// The reply state and the first tick push can share the body's frame (a tick push is stamped before the counter is bumped); after that every push is a new frame.
	bool bPushFramesRise = true;
	for (int32 Index = 2; Index < States.Num(); ++Index)
	{
		bPushFramesRise &= (States[Index].WorkerFrame > States[Index - 1].WorkerFrame);
	}
	TEST_ASSERT_TRUE(TEXT("no two frame pushes share a worker frame"), bPushFramesRise);
	TEST_ASSERT_TRUE(TEXT("the frame pushes come from later frames than the reply state"), States.Last().WorkerFrame > States[0].WorkerFrame);
	TEST_ASSERT_TRUE(TEXT("GetStatePushSequence matches the newest state"), Server->GetStatePushSequence(Channel) == States.Last().Sequence);
	TEST_ASSERT_TRUE(TEXT("GetStatePushWorkerFrame matches the newest state"), Server->GetStatePushWorkerFrame(Channel) == States.Last().WorkerFrame);
	TEST_ASSERT_LT_FLOAT(TEXT("the last push is recent"), static_cast<float>(Server->GetSecondsSinceStatePush(Channel)), 1.0f);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_IP_RolesDoNotCollide::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* ServerOps = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFStatePush_ClientOps* ClientOps = RequireClientOps<UMTFStatePush_ClientOps>(Client);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.RolesDoNotCollide"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	TEST_REQUIRE_TRUE(TEXT("client supports state push"), Client->SupportsStatePush());
	DiscardStatePushes(Server, Channel);
	DiscardStatePushes(Client, Channel);

	TEST_REQUIRE_TRUE(TEXT("server channel registered"), ServerOps->BeginMarkerChannel(Channel, 11));
	TEST_REQUIRE_TRUE(TEXT("client channel registered under the same name"), ClientOps->BeginMarkerChannel(Channel, 22));

	TArray<FMTFStatePushPayload> ServerStates;
	TArray<FMTFStatePushPayload> ClientStates;
	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("the server drains its own marker"), OnlyStateMarker(ServerStates), 11);
	TEST_ASSERT_EQUAL_INT(TEXT("the client drains its own marker"), OnlyStateMarker(ClientStates), 22);

	// Both roles are registered now: a later op of one role snapshots only that role's channel.
	ServerStates.Reset();
	ClientStates.Reset();
	ServerOps->SetMarker(0);
	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("a later server op still snapshots the server marker"), OnlyStateMarker(ServerStates), 11);
	TEST_ASSERT_TRUE(TEXT("a server op added no state to the client role"), ClientStates.IsEmpty());

	ServerStates.Reset();
	ClientOps->SetMarker(0);
	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("a later client op still snapshots the client marker"), OnlyStateMarker(ClientStates), 22);
	TEST_ASSERT_TRUE(TEXT("a client op added no state to the server role"), ServerStates.IsEmpty());

	ServerOps->EndChannel(Channel);
	ClientOps->EndChannel(Channel);
}

void UMTFStatePush_IP_ClearKeepsSequence::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.ClearKeepsSequence"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	const int64 LastDrained = States.Last().Sequence;

	TEST_REQUIRE_TRUE(TEXT("EndChannel result"), Ops->EndChannel(Channel));
	States.Reset();
	TEST_ASSERT_EQUAL_INT(TEXT("a cleared channel gives no state"), Server->DrainStatePushes(Channel, States), 0);

	TEST_REQUIRE_TRUE(TEXT("channel registered again"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("the new subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	TEST_ASSERT_TRUE(TEXT("sequences continue above the last drained one"), States[0].Sequence > LastDrained);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_IP_KillSwitch::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.KillSwitch"));
	IConsoleVariable* WireSwitch = IConsoleManager::Get().FindConsoleVariable(KillSwitchCVarName);
	IConsoleVariable* InProcessSwitch = IConsoleManager::Get().FindConsoleVariable(TEXT("MTF.InProcess.StatePush"));
	TEST_REQUIRE_TRUE(TEXT("both kill switch cvars exist"), (WireSwitch != nullptr) && (InProcessSwitch != nullptr));
	const int32 PriorWireValue = WireSwitch->GetInt();
	const int32 PriorInProcessValue = InProcessSwitch->GetInt();
	ON_SCOPE_EXIT
	{
		WireSwitch->Set(PriorWireValue, ECVF_SetByCode);
		InProcessSwitch->Set(PriorInProcessValue, ECVF_SetByCode);
	};

	WireSwitch->Set(1, ECVF_SetByCode);
	InProcessSwitch->Set(0, ECVF_SetByCode);
	TEST_ASSERT_FALSE(TEXT("server role refuses push with MTF.InProcess.StatePush 0"), Server->SupportsStatePush());
	TEST_ASSERT_FALSE(TEXT("a channel is refused with MTF.InProcess.StatePush 0"), Ops->BeginChannel(Channel, 0.0, true));

	InProcessSwitch->Set(1, ECVF_SetByCode);
	WireSwitch->Set(0, ECVF_SetByCode);
	TEST_ASSERT_FALSE(TEXT("server role refuses push with MTF.E2E.StatePush 0"), Server->SupportsStatePush());
	TEST_ASSERT_FALSE(TEXT("a channel is refused with MTF.E2E.StatePush 0"), Ops->BeginChannel(Channel, 0.0, true));

	WireSwitch->Set(1, ECVF_SetByCode);
	TEST_ASSERT_TRUE(TEXT("server role supports push with both switches on"), Server->SupportsStatePush());
	TEST_ASSERT_TRUE(TEXT("a channel is accepted with both switches on"), Ops->BeginChannel(Channel, 0.0, true));
	Ops->EndChannel(Channel);
}

void UMTFStatePush_IP_FillCallsOpNoRecursion::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.FillCallsOp"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	// The Fill of the reply snapshot calls an op stub; that nested op takes no snapshot of its own.
	TEST_REQUIRE_TRUE(TEXT("channel registered"), Ops->BeginFillCallsOpChannel(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_ASSERT_EQUAL_INT(TEXT("one state for the registering op"), Server->DrainStatePushes(Channel, States), 1);
	TEST_ASSERT_EQUAL_INT(TEXT("the Fill ran once and called the op once"), GStatePushOpCalls, 1);

	States.Reset();
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(2), 2);
	TEST_ASSERT_EQUAL_INT(TEXT("one state for the next op"), Server->DrainStatePushes(Channel, States), 1);
	TEST_ASSERT_EQUAL_INT(TEXT("the Fill ran once more"), GStatePushOpCalls, 2);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_IP_RunInlineScope::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	const FName Channel(TEXT("StatePush.IP.RunInline"));
	DiscardStatePushes(Server, Channel);
	DiscardStatePushes(Client, Channel);

	const bool bSet = Server->RunInline(MTF_OP(TEXT("SetStateChannelInline")), [](UWorld*) -> bool
	{
		return BeginMarkerTestChannel(FName(TEXT("StatePush.IP.RunInline")), 31);
	});
	TEST_REQUIRE_TRUE(TEXT("a RunInline lambda registers a channel on the server role"), bSet);

	TArray<FMTFStatePushPayload> ServerStates;
	TArray<FMTFStatePushPayload> ClientStates;
	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("the server role drains the state of that op"), OnlyStateMarker(ServerStates), 31);
	TEST_ASSERT_TRUE(TEXT("the client role has no state on that name"), ClientStates.IsEmpty());

	Server->RunInline(MTF_OP(TEXT("ClearStateChannelInline")), [](UWorld*) -> bool
	{
		UE::MTF::ClearStateChannel(FName(TEXT("StatePush.IP.RunInline")));
		return true;
	});
}

void UMTFStatePush_IP_HandleAfterReplace::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.HandleAfterReplace"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	TEST_REQUIRE_TRUE(TEXT("channel registered"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("the handle of the channel is kept"), Ops->KeepHandle());
	TEST_ASSERT_TRUE(TEXT("the kept handle is valid"), Ops->IsKeptHandleValid());

	TEST_REQUIRE_TRUE(TEXT("channel registered again"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_ASSERT_FALSE(TEXT("the kept handle is a no-op after a second SetStateChannel of the name"), Ops->IsKeptHandleValid());

	// The replaced handle also marks nothing: no push follows its mark, only the op reply snapshot.
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_FALSE(TEXT("the replaced handle is not valid to mark"), Ops->MarkKeptHandleNextFrame());
	TEST_REQUIRE_TRUE(TEXT("world ticks after the stale mark"), TickControllerFor(Env, 0.3));
	TArray<FMTFStatePushPayload> States;
	TEST_ASSERT_LT_INT(TEXT("the replaced handle did not mark the channel"), Server->DrainStatePushes(Channel, States), 2);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_IP_RateCapAndDirtyOnly::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName CapChannel(TEXT("StatePush.IP.RateCap"));
	const FName QuietChannel(TEXT("StatePush.IP.DirtyOnly"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, CapChannel);
	DiscardStatePushes(Server, QuietChannel);

	// The quiet channel is registered last, so its handle is the one SetMarkerNextFrame marks.
	TEST_REQUIRE_TRUE(TEXT("capped channel registered"), Ops->BeginChannel(CapChannel, 5.0, false));
	TEST_REQUIRE_TRUE(TEXT("dirty-only channel registered"), Ops->BeginChannel(QuietChannel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("SetMarkerNextFrame result"), Ops->SetMarkerNextFrame(5, false));

	// Every op reply snapshots both channels: drop those so only pushes are counted.
	DiscardStatePushes(Server, CapChannel);
	DiscardStatePushes(Server, QuietChannel);
	int32 PushStreamRefreshes = 0;
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channels push"), CountAgeRefreshesFor(Env, Server, QuietChannel, 1.5, PushStreamRefreshes));

	TArray<FMTFStatePushPayload> CapStates;
	TArray<FMTFStatePushPayload> QuietStates;
	Server->DrainStatePushes(CapChannel, CapStates);
	Server->DrainStatePushes(QuietChannel, QuietStates);

	// 5 Hz for 1.5 s is about 8 pushes; a push on every tick would be many more.
	TEST_ASSERT_GT_INT(TEXT("a 5 Hz channel pushed more than twice"), CapStates.Num(), 2);
	TEST_ASSERT_LT_INT(TEXT("a 5 Hz channel pushed far less than every tick"), CapStates.Num(), 12);
	TEST_ASSERT_TRUE(TEXT("capped sequences rise by one"), CheckSeries(CapStates).bSequencesContiguous);

	// Exactly one push for the mark, and it holds the whole struct of its frame.
	TEST_REQUIRE_EQUAL_INT(TEXT("the dirty-only channel pushed once for its mark"), QuietStates.Num(), 1);
	TEST_ASSERT_TRUE(TEXT("the pushed state has the new marker"), HasStateWithMarker(QuietStates, 5));
	const FStatePushSeriesCheck QuietCheck = CheckSeries(QuietStates);
	TEST_ASSERT_TRUE(TEXT("the dirty-only state unmarshals"), QuietCheck.bUnmarshalled);
	TEST_ASSERT_TRUE(TEXT("the pushed struct keeps its other fields"), QuietCheck.bFieldsRoundTrip);
	TEST_ASSERT_TRUE(TEXT("the pushed struct has the frame of its worker frame"), QuietCheck.bFrameMatchesPayload);
	TEST_ASSERT_GT_INT(TEXT("the role push stream keeps refreshing the quiet channel's push age"), PushStreamRefreshes, 0);

	Ops->EndChannel(CapChannel);
	Ops->EndChannel(QuietChannel);
}

void UMTFStatePush_IP_PerTestClear::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.PerTestClear"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	TEST_REQUIRE_TRUE(TEXT("channel registered"), Ops->BeginChannel(Channel, 0.0, false));
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel pushes"), TickControllerFor(Env, 0.2));
	TEST_REQUIRE_TRUE(TEXT("the server holds undrained states"), Server->GetStatePushSequence(Channel) > 0);

	// The same clear the backend runs between tests.
	Env->ResetWorkerMetricValuesForTest();

	TArray<FMTFStatePushPayload> States;
	TEST_ASSERT_EQUAL_INT(TEXT("the undrained states are gone"), Server->DrainStatePushes(Channel, States), 0);
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the cleared channel stays quiet"), TickControllerFor(Env, 0.3));
	TEST_ASSERT_EQUAL_INT(TEXT("no state arrived from the cleared channel"), Server->DrainStatePushes(Channel, States), 0);

	// An op on the role after the clear: its reply snapshots every channel the role still holds, so a channel set that was not emptied shows here.
	Ops->SetMarker(0);
	TEST_ASSERT_EQUAL_INT(TEXT("an op after the clear took no reply snapshot"), Server->DrainStatePushes(Channel, States), 0);
}

// Named namespace gives the token defs external linkage so static-init registration is not culled.
namespace MTFStatePushByNameTokens
{
	TServerOpToken<FMTFBoolResult> SetServerChannel = ::MTF::DefineServerOp<+[](UWorld*) -> FMTFBoolResult
	{
		FMTFBoolResult Result;
		Result.bValue = BeginMarkerTestChannel(FName(TEXT("StatePush.IP.ByName")), 51);
		return Result;
	}>(TEXT("StatePush.IP.ByName.SetServer"));

	TClientOpToken<FMTFBoolResult> SetClientChannel = ::MTF::DefineClientOp<+[](UWorld*) -> FMTFBoolResult
	{
		FMTFBoolResult Result;
		Result.bValue = BeginMarkerTestChannel(FName(TEXT("StatePush.IP.ByName")), 52);
		return Result;
	}>(TEXT("StatePush.IP.ByName.SetClient"));
}

void UMTFStatePush_IP_ByNameScope::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	const FName Channel(TEXT("StatePush.IP.ByName"));
	DiscardStatePushes(Server, Channel);
	DiscardStatePushes(Client, Channel);

	const TArray<FInstancedStruct> NoArgs;
	FInstancedStruct ServerResult = FInstancedStruct::Make<FMTFBoolResult>();
	TEST_REQUIRE_TRUE(TEXT("server op dispatched by name"), Server->InvokeServerOpByName(FName(TEXT("StatePush.IP.ByName.SetServer")), NoArgs, ServerResult));
	TEST_ASSERT_TRUE(TEXT("the server op registered its channel"), ServerResult.Get<FMTFBoolResult>().bValue);

	TArray<FMTFStatePushPayload> ServerStates;
	TArray<FMTFStatePushPayload> ClientStates;
	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("the server role drains the state of its by-name op"), OnlyStateMarker(ServerStates), 51);
	TEST_ASSERT_TRUE(TEXT("the client role has no state on that name"), ClientStates.IsEmpty());

	ServerStates.Reset();
	FInstancedStruct ClientResult = FInstancedStruct::Make<FMTFBoolResult>();
	TEST_REQUIRE_TRUE(TEXT("client op dispatched by name"), Client->InvokeClientOpByName(FName(TEXT("StatePush.IP.ByName.SetClient")), NoArgs, ClientResult));
	TEST_ASSERT_TRUE(TEXT("the client op registered its channel"), ClientResult.Get<FMTFBoolResult>().bValue);

	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("the client role drains the state of its by-name op"), OnlyStateMarker(ClientStates), 52);
	TEST_ASSERT_TRUE(TEXT("the client op added no state to the server role"), ServerStates.IsEmpty());

	Server->RunInline(MTF_OP(TEXT("ClearByNameServerChannel")), [](UWorld*) -> bool
	{
		UE::MTF::ClearStateChannel(FName(TEXT("StatePush.IP.ByName")));
		return true;
	});
	Client->RunInline(MTF_OP(TEXT("ClearByNameClientChannel")), [](UWorld*) -> bool
	{
		UE::MTF::ClearStateChannel(FName(TEXT("StatePush.IP.ByName")));
		return true;
	});
}

FString UMTFStatePush_IP_ParkedClientClear::GetTags_Implementation() const
{
	return TEXT("[Slow]");
}

void UMTFStatePush_IP_ParkedClientClear::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	int32 LateJoinIdx = INDEX_NONE;
	{
		[[maybe_unused]] FMTFScopedSuspendErrorCapture Suppress;

		LateJoinIdx = Env->RequestAdditionalClient();
		TEST_REQUIRE_TRUE(TEXT("RequestAdditionalClient returned a valid index"), LateJoinIdx != INDEX_NONE);
		TEST_REQUIRE_TRUE(TEXT("late-join client connected"), Env->WaitForAdditionalClientReady(LateJoinIdx));
	}

	UMTFClientRole* LateJoinClient = Env->GetClient(LateJoinIdx);
	TEST_REQUIRE_VALID(TEXT("late-join client role"), LateJoinClient);
	TEST_REQUIRE_TRUE(TEXT("late-join client supports state push"), LateJoinClient->SupportsStatePush());

	const FName Channel(TEXT("StatePush.IP.ParkedClear"));
	const bool bSet = LateJoinClient->RunInline(MTF_OP(TEXT("SetParkedClearChannel")), [](UWorld*) -> bool
	{
		return BeginTestChannel(FName(TEXT("StatePush.IP.ParkedClear")), 0.0, false);
	});
	TEST_REQUIRE_TRUE(TEXT("the channel is registered on the late-join client"), bSet);
	TEST_REQUIRE_TRUE(TEXT("the late-join client holds an undrained state"), LateJoinClient->GetStatePushSequence(Channel) > 0);

	// Parking takes the role out of the staged clients, so the per-test reset no longer reaches it.
	Env->AbandonAdditionalClientSlot(LateJoinIdx);

	TArray<FMTFStatePushPayload> States;
	TEST_ASSERT_EQUAL_INT(TEXT("the parked client dropped its undrained states"), LateJoinClient->DrainStatePushes(Channel, States), 0);
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the cleared channel stays quiet"), TickControllerFor(Env, 0.3));
	TEST_ASSERT_EQUAL_INT(TEXT("the parked client pushed nothing after the clear"), LateJoinClient->DrainStatePushes(Channel, States), 0);

	// An op on the parked role: its reply snapshots every channel the role still holds.
	LateJoinClient->RunInline(MTF_OP(TEXT("ParkedClearNoOp")), [](UWorld*) -> bool { return true; });
	TEST_ASSERT_EQUAL_INT(TEXT("an op on the parked client took no reply snapshot"), LateJoinClient->DrainStatePushes(Channel, States), 0);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, ResetWorkerChannels)

bool UMTFStatePush_ServerOps::ResetWorkerChannels_Impl()
{
#if !UE_BUILD_SHIPPING
	UE::MTF::ResetWorkerStateChannelsForTest();
	return true;
#else
	return false;
#endif
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginQuietChannel, FName, Channel, bool, bAttachToReplies)

bool UMTFStatePush_ServerOps::BeginQuietChannel_Impl(FName Channel, bool bAttachToReplies)
{
	return BeginTestChannel(Channel, 0.0, true, nullptr, bAttachToReplies);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginChannelLosePushes, FName, Channel)

bool UMTFStatePush_ServerOps::BeginChannelLosePushes_Impl(FName Channel)
{
#if !UE_BUILD_SHIPPING
	UE::MTF::DropNextStatePushMessagesForTest(1000);
	return BeginTestChannel(Channel, 0.0, true, nullptr, false);
#else
	return false;
#endif
}

void UMTFStatePush_E2E_WorkerResetKeepsNumbering::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.WorkerResetKeepsNumbering"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, false));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("ten states arrive"), CollectStatesUntil(Env, Server, Channel, 10, Collected));

	Ops->SetMarker(1);
	const int64 BeforeResetSequence = UE::MTF::GetLastOpReplyAfterMessageSequence();
	// The ten states hold the BeginChannel reply snapshot, which is not a push message.
	TEST_REQUIRE_TRUE(TEXT("the reply names a push message"), BeforeResetSequence >= 5);

	TEST_REQUIRE_TRUE(TEXT("worker channels reset"), Ops->ResetWorkerChannels());
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("channel registered after the reset"), Ops->BeginChannel(Channel, 0.0, false));

	// Right after the reset: a restarted numbering would name message 0 or 1 here. BeginChannel and SetMarker can run in one worker frame, so no new push is needed.
	Ops->SetMarker(2);
	TEST_ASSERT_TRUE(TEXT("push message numbering continues across the worker reset"), UE::MTF::GetLastOpReplyAfterMessageSequence() >= BeforeResetSequence);

	Collected.Reset();
	TEST_ASSERT_TRUE(TEXT("frame pushes after the reset reach the controller (not dropped as replays)"), CollectStatesUntil(Env, Server, Channel, 5, Collected));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_ResetReachesChannelWithoutStates::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ResetReachesChannelWithoutStates"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());

	// Settles what earlier tests left, so only this test's replies can ask for the next reset.
	Env->ResetWorkerMetricValuesForTest();

	ON_SCOPE_EXIT
	{
		Ops->DropNextPushMessages(0);
	};
	TEST_REQUIRE_TRUE(TEXT("channel registered with its pushes lost"), Ops->BeginChannelLosePushes(Channel));
	TEST_REQUIRE_TRUE(TEXT("handle kept"), Ops->KeepHandle());
	TEST_REQUIRE_EQUAL_INT(TEXT("no state of the channel reached the controller"), static_cast<int32>(Server->GetStatePushSequence(Channel)), 0);

	Env->ResetWorkerMetricValuesForTest();
	TEST_ASSERT_FALSE(TEXT("the test-end reset cleared the worker channel, known only from the reply flag"), Ops->IsKeptHandleValid());
}

void UMTFStatePush_E2E_ReplyRefreshesQuietChannelAge::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName QuietChannel(TEXT("StatePush.ReplyAge.Quiet"));
	const FName ReplyChannel(TEXT("StatePush.ReplyAge.Reply"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, QuietChannel);

	TEST_REQUIRE_TRUE(TEXT("quiet channel registered"), Ops->BeginQuietChannel(QuietChannel, false));
	TEST_REQUIRE_TRUE(TEXT("reply channel registered"), Ops->BeginQuietChannel(ReplyChannel, true));
	const bool bFirst = Env->TickUntil(TEXT("first state of the quiet channel"), [Server, QuietChannel]()
	{
		return Server->GetStatePushSequence(QuietChannel) > 0;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_REQUIRE_TRUE(TEXT("the quiet channel's first snapshot arrives"), bFirst);

	// Back-to-back ops: each reply snapshot delays the worker's keep-alive, and neither channel pushes a frame.
	FPushAgeRefreshCounter AgeCounter;
	const double StartSeconds = FPlatformTime::Seconds();
	for (int32 Marker = 1; (FPlatformTime::Seconds() - StartSeconds) < 1.5; ++Marker)
	{
		Ops->SetMarker(Marker);
		AgeCounter.Sample(Server->GetSecondsSinceStatePush(QuietChannel));
	}
	TEST_ASSERT_GT_INT(TEXT("replies refresh the quiet channel's push age"), AgeCounter.RefreshCount, 4);

	Ops->EndChannel(QuietChannel);
	Ops->EndChannel(ReplyChannel);
}

void UMTFStatePush_Buffer_ClearKeepsSequenceFloor::RunTest_Implementation(UModularTestSuite* Suite)
{
	const FName Channel(TEXT("StatePush.Unit"));

	FMTFStatePushBuffer Buffer;
	AddSnapshot(Buffer, Channel, 1, 100.0);
	AddSnapshot(Buffer, Channel, 2, 100.0);
	DrainBuffer(Buffer);
	TEST_REQUIRE_TRUE(TEXT("sequence 4 pending"), AddSnapshot(Buffer, Channel, 4, 101.0));

	Buffer.ClearKeepSequenceFloor();
	TEST_ASSERT_EQUAL_INT(TEXT("no state left"), Buffer.GetPendingCount(), 0);
	TEST_ASSERT_TRUE(TEXT("latest sequence reads as a new buffer"), Buffer.GetLatestSequence() == 0);
	TEST_ASSERT_TRUE(TEXT("age reads as a new buffer"), Buffer.GetSecondsSinceReceive(102.0) == TNumericLimits<double>::Max());
	TEST_ASSERT_FALSE(TEXT("a late copy of the pending state is dropped"), AddSnapshot(Buffer, Channel, 4, 102.0));
	TEST_ASSERT_FALSE(TEXT("a late older state is dropped"), AddSnapshot(Buffer, Channel, 3, 102.0));
	TEST_ASSERT_TRUE(TEXT("a newer state is taken"), AddSnapshot(Buffer, Channel, 5, 102.0));
}

void UMTFStatePush_Clock_ImportantWithoutDirtyTracking::RunTest_Implementation(UModularTestSuite* Suite)
{
	const double IntervalSeconds = FMTFStateChannelPushClock::GetIntervalSeconds(10.0, 0.0);

	FMTFStateChannelPushClock Clock;
	Clock.NoteFramePush(IntervalSeconds, 100.0);
	TEST_ASSERT_FALSE(TEXT("inside the interval, no mark: not due"), Clock.IsPushDue(false, false, false, IntervalSeconds, 100.05));
	TEST_ASSERT_FALSE(TEXT("inside the interval, normal mark: not due"), Clock.IsPushDue(false, true, false, IntervalSeconds, 100.05));
	TEST_ASSERT_TRUE(TEXT("inside the interval, important mark: due without dirty tracking"), Clock.IsPushDue(false, true, true, IntervalSeconds, 100.05));
	TEST_ASSERT_TRUE(TEXT("after the interval: due"), Clock.IsPushDue(false, false, false, IntervalSeconds, 100.11));
}

namespace
{
	// What DeferWhileTickCallsOp saw inside its wait.
	struct FStatePushWaitProbe
	{
		bool bTickRan = false;
		int64 SequenceBeforeTickOp = 0;
		int64 SequenceAfterTickOp = 0;
		bool bTickSetChannel = false;
		bool bPredicateSetChannel = false;
	};
	FStatePushWaitProbe GStatePushWaitProbe;

	const TCHAR* const WaitTickChannelName = TEXT("StatePush.IP.WaitTickOutsideOp");
	const TCHAR* const WaitPredicateChannelName = TEXT("StatePush.IP.WaitPredicate");
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DeferWhileTickCallsOp, FName, Channel)

bool UMTFStatePush_ServerOps::DeferWhileTickCallsOp_Impl(FName Channel)
{
	GStatePushWaitProbe = FStatePushWaitProbe();
	UMTFServerRole* Role = Cast<UMTFServerRole>(GetOuter());
	if (Role == nullptr)
	{
		return false;
	}

	const TSharedRef<FDelegateHandle> Handle = MakeShared<FDelegateHandle>();
	*Handle = FWorldDelegates::OnWorldTickStart.AddLambda([Handle, WeakOps = TWeakObjectPtr<UMTFStatePush_ServerOps>(this), WeakRole = TWeakObjectPtr<UMTFServerRole>(Role), Channel](UWorld*, ELevelTick, float)
	{
		// Removing the delegate can destroy this closure, so copy what it uses first.
		UMTFStatePush_ServerOps* Ops = WeakOps.Get();
		UMTFServerRole* TickRole = WeakRole.Get();
		const FName TickChannel = Channel;
		FWorldDelegates::OnWorldTickStart.Remove(*Handle);
		if (Ops == nullptr || TickRole == nullptr)
		{
			return;
		}

		GStatePushWaitProbe.SequenceBeforeTickOp = TickRole->GetStatePushSequence(TickChannel);
		Ops->SetMarker(5);
		GStatePushWaitProbe.SequenceAfterTickOp = TickRole->GetStatePushSequence(TickChannel);
		GStatePushWaitProbe.bTickSetChannel = BeginMarkerTestChannel(FName(WaitTickChannelName), 6);
		GStatePushWaitProbe.bTickRan = true;
	});

	UE::MTF::FMTFDeferOptions Options;
	Options.TimeoutFrames = 60;
	Options.Label = TEXT("a world tick called an op");
	return UE::MTF::DeferReplyUntil([]() -> bool
	{
		if (!GStatePushWaitProbe.bTickRan)
		{
			return false;
		}
		GStatePushWaitProbe.bPredicateSetChannel = BeginMarkerTestChannel(FName(WaitPredicateChannelName), 7);
		return true;
	}, Options);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DeferWithoutCap)

bool UMTFStatePush_ServerOps::DeferWithoutCap_Impl()
{
	UE::MTF::FMTFDeferOptions Options;
	Options.TimeoutSeconds = 0.0;
	Options.Label = TEXT("never holds");
	return UE::MTF::DeferReplyUntil([]() -> bool { return false; }, Options);
}

void UMTFStatePush_IP_WaitTickOpIsOutermost::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.WaitTickOp"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	TEST_REQUIRE_TRUE(TEXT("channel registered"), Ops->BeginQuietChannel(Channel, true));

	TEST_REQUIRE_TRUE(TEXT("the wait held"), Ops->DeferWhileTickCallsOp(Channel));
	TEST_REQUIRE_TRUE(TEXT("a world tick ran inside the wait"), GStatePushWaitProbe.bTickRan);
	TEST_ASSERT_TRUE(TEXT("the op a tick called inside the wait took its own reply snapshot"), GStatePushWaitProbe.SequenceAfterTickOp == (GStatePushWaitProbe.SequenceBeforeTickOp + 1));
	TEST_ASSERT_FALSE(TEXT("SetStateChannel outside an op inside the wait is refused, as on a worker"), GStatePushWaitProbe.bTickSetChannel);
	TEST_ASSERT_TRUE(TEXT("the wait's predicate runs as the waiting op"), GStatePushWaitProbe.bPredicateSetChannel);

	Ops->EndChannel(Channel);
	Ops->EndChannel(FName(WaitTickChannelName));
	Ops->EndChannel(FName(WaitPredicateChannelName));
}

void UMTFStatePush_IP_UncappedWaitEndsAtDeadline::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	// Under -MTF.NoTimeouts every wait runs until it holds, so there is nothing to check.
	if (UE::MTF::AreTimeoutsSuppressed())
	{
		return;
	}

	bool bHeld = true;
	double ElapsedSeconds = 0.0;
	{
		// The timed out wait logs an error.
		[[maybe_unused]] FMTFScopedSuspendErrorCapture Suppress;
		FMTFDeadlineScope TightDeadline(Env, 1.0);
		const double StartSeconds = FPlatformTime::Seconds();
		bHeld = Ops->DeferWithoutCap();
		ElapsedSeconds = FPlatformTime::Seconds() - StartSeconds;
	}

	TEST_ASSERT_FALSE(TEXT("the wait timed out"), bHeld);
	TEST_ASSERT_TRUE(TEXT("a wait with no cap of its own ends at the test deadline"), ElapsedSeconds < 10.0);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SendReplyTwice)

bool UMTFStatePush_ServerOps::SendReplyTwice_Impl()
{
#if !UE_BUILD_SHIPPING
	UE::MTF::SendNextOpReplyTwiceForTest();
	return true;
#else
	return false;
#endif
}

void UMTFStatePush_E2E_ShouldSendSendFollowsFloor::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFBuiltInServerOps* BuiltInOps = RequireServerOps<UMTFBuiltInServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	constexpr double FloorHz = 30.0;
	const FName Channel(TEXT("StatePush.SendFollowsFloor"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());

	// The channel's own rate is 2 Hz; a hook that answers Send is held back by the global floor only, so it pushes at the floor rate.
	TMTFScopedCVar<UMTFBuiltInServerOps> FloorThirtyHz(BuiltInOps, TEXT("MTF.E2E.StatePushMaxHz"), TEXT("30"));
	TEST_REQUIRE_TRUE(TEXT("channel with a Send hook and a 2 Hz rate registered"), Ops->BeginChannelWithHook(Channel, 3));
	DiscardStatePushes(Server, Channel);

	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel pushes"), CollectStatesFor(Env, Server, Channel, 1.0, States));

	// Without the fix the channel's 2 Hz schedule also held the hook back: 2 or 3 pushes in 1 s.
	TEST_REQUIRE_TRUE(TEXT("the hooked channel pushed"), States.Num() >= 2);
	TEST_ASSERT_GT_INT(TEXT("a Send hook is not held to the channel's own 2 Hz rate"), States.Num(), 7);
	const double WorkerSpanSeconds = States.Last().WorkerSeconds - States[0].WorkerSeconds;
	TEST_ASSERT_TRUE(TEXT("a Send hook still stays under the 30 Hz floor"), static_cast<double>(States.Num() - 1) <= ((WorkerSpanSeconds * FloorHz) + 3.0));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_DuplicateReplyDropped::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.DuplicateReply"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));

	// The reply of this op carries the channel's state and goes out twice; the second copy arrives for an op that is no longer pending.
	const int32 IgnoredBefore = GetIgnoredReplyStateCount();
	TEST_REQUIRE_TRUE(TEXT("SendReplyTwice result"), Ops->SendReplyTwice());
	const bool bDropped = Env->TickUntil(TEXT("duplicate reply states dropped"), [IgnoredBefore]()
	{
		return GetIgnoredReplyStateCount() > IgnoredBefore;
	}, FMTFWaitOptions{ .MaxSeconds = 10.0 });
	TEST_ASSERT_TRUE(TEXT("the states of the duplicate reply were dropped"), bDropped);

	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the duplicate"), CollectStatesFor(Env, Server, Channel, 0.3, States));
	TEST_ASSERT_TRUE(TEXT("the channel's states carry no duplicate or gap"), CheckSeries(States).bSequencesContiguous);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_Tracker_GapBeyondHistoryGivenUp::RunTest_Implementation(UModularTestSuite* Suite)
{
	constexpr int64 History = FMTFStatePushStreamTracker::WorkerHistorySize;
	const double Start = 100.0;

	// A message that jumps far ahead: everything older than the worker's history is given up at once, the rest still waits for repair.
	FMTFStatePushStreamTracker Jump;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), Jump.NoteMessage(1));
	TEST_ASSERT_TRUE(TEXT("a message far ahead accepted"), Jump.NoteMessage(200));
	TEST_ASSERT_TRUE(TEXT("the gap is stale at once, no repair wait for messages the worker no longer has"), Jump.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Stale);
	TEST_ASSERT_TRUE(TEXT("the contiguous sequence moved to the start of the worker history"), Jump.GetLastContiguousSequence() == (200 - History));
	TEST_ASSERT_TRUE(TEXT("SkipGap counts every missing message, given up and still missing (2 to 199)"), Jump.SkipGap() == 198);
	TEST_ASSERT_TRUE(TEXT("the last contiguous message is 200"), Jump.GetLastContiguousSequence() == 200);
	TEST_ASSERT_TRUE(TEXT("no gap after giving up"), Jump.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::None);
	TEST_ASSERT_TRUE(TEXT("a later SkipGap counts nothing"), Jump.SkipGap() == 0);

	// A keep-alive that names a message far ahead (the tail was lost).
	FMTFStatePushStreamTracker KeepAlive;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), KeepAlive.NoteMessage(1));
	KeepAlive.NoteKeepAlive(200);
	TEST_ASSERT_TRUE(TEXT("a keep-alive far ahead is stale at once"), KeepAlive.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Stale);
	TEST_ASSERT_TRUE(TEXT("SkipGap counts messages 2 to 200"), KeepAlive.SkipGap() == 199);

	// Exactly the history size back is still repairable: a fresh gap waits.
	FMTFStatePushStreamTracker AtLimit;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), AtLimit.NoteMessage(1));
	TEST_ASSERT_TRUE(TEXT("message 65 accepted"), AtLimit.NoteMessage(1 + History));
	TEST_ASSERT_TRUE(TEXT("a gap inside the worker history waits for repair"), AtLimit.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Waiting);
	TEST_ASSERT_TRUE(TEXT("nothing was given up early"), AtLimit.GetLastContiguousSequence() == 1);
	TEST_ASSERT_TRUE(TEXT("SkipGap counts messages 2 to 64"), AtLimit.SkipGap() == (History - 1));

	// One message beyond: the oldest missing message is given up, the gap is stale at once.
	FMTFStatePushStreamTracker BeyondLimit;
	TEST_ASSERT_TRUE(TEXT("message 1 accepted"), BeyondLimit.NoteMessage(1));
	TEST_ASSERT_TRUE(TEXT("message 66 accepted"), BeyondLimit.NoteMessage(2 + History));
	TEST_ASSERT_TRUE(TEXT("a gap beyond the worker history is stale at once"), BeyondLimit.CheckGap(Start) == FMTFStatePushStreamTracker::EGap::Stale);
	TEST_ASSERT_TRUE(TEXT("SkipGap counts messages 2 to 65"), BeyondLimit.SkipGap() == History);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginMarkInFillChannel, FName, Channel)

bool UMTFStatePush_ServerOps::BeginMarkInFillChannel_Impl(FName Channel)
{
	static bool bMarked = false;
	bMarked = false;
	GStatePushHandle = FMTFStateChannelHandle();

	FMTFStateChannelSettings Settings;
	Settings.bPushOnlyWhenDirty = true;
	TFunction<void(FMTFStatePush_TestState&)> Fill = [](FMTFStatePush_TestState& OutState)
	{
		OutState.FillCount = ++GStatePushFillCount;
		if (!bMarked && GStatePushHandle.IsValid())
		{
			bMarked = true;
			GStatePushHandle.MarkDirty();
		}
	};
	GStatePushFillCount = 0;
	return UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, MoveTemp(Fill), Settings, GStatePushHandle);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SetEmptyFillResetsHandle, FName, Channel)

bool UMTFStatePush_ServerOps::SetEmptyFillResetsHandle_Impl(FName Channel)
{
	if (!BeginTestChannel(Channel, 0.0, true) || !GStatePushHandle.IsValid())
	{
		return false;
	}

	TFunction<void(FMTFStatePush_TestState&)> EmptyFill;
	const bool bSet = UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, EmptyFill, FMTFStateChannelSettings(), GStatePushHandle);
	return !bSet && !GStatePushHandle.IsValid();
}

void UMTFStatePush_E2E_MarkDuringReplyFillSurvives::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.MarkDuringReplyFill"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginMarkInFillChannel(Channel));

	// The reply state is the first; the mark made while it was filled must still cause a frame push, which a clean dirty-only channel would not send.
	TArray<FMTFStatePushPayload> Collected;
	const bool bPushed = Env->TickUntil(TEXT("a push after the reply state"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 2;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_ASSERT_TRUE(TEXT("the mark made during the reply fill is pushed"), bPushed);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_EmptyFillResetsHandle::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	const FName Channel(TEXT("StatePush.EmptyFillResetsHandle"));
	TEST_ASSERT_TRUE(TEXT("an empty Fill fails and resets the handle"), Ops->SetEmptyFillResetsHandle(Channel));
	Ops->EndChannel(Channel);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginChannelWithOlderPending, FName, Channel)

bool UMTFStatePush_ServerOps::BeginChannelWithOlderPending_Impl(FName Channel)
{
	TFunction<bool(void*)> FillOlder = [](void* OutState)
	{
		if (GStatePushOlderPending <= 0)
		{
			return false;
		}
		--GStatePushOlderPending;
		static_cast<FMTFStatePush_TestState*>(OutState)->Marker = 300 + (++GStatePushOlderSent);
		return true;
	};
	return BeginTestChannel(Channel, 0.0, true, nullptr, true, MoveTemp(FillOlder));
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, ReplyOlderOnlyOp, int32, OlderCount, bool, bMarkDirty, bool, bAlsoSkipReply)

bool UMTFStatePush_ServerOps::ReplyOlderOnlyOp_Impl(int32 OlderCount, bool bMarkDirty, bool bAlsoSkipReply)
{
	GStatePushOlderPending = OlderCount;
	if (bMarkDirty)
	{
		GStatePushHandle.MarkDirty(false);
	}
	UE::MTF::ReplyOlderSnapshotsOnly();
	if (bAlsoSkipReply)
	{
		UE::MTF::SkipReplySnapshot();
	}
	return true;
}

void UMTFStatePush_E2E_ReplyOlderOnlySkipsFill::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.ReplyOlderOnlySkipsFill"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannelWithOlderPending(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	FMTFStatePush_TestState Begun;
	TEST_REQUIRE_TRUE(TEXT("subscribe state unmarshals"), UnmarshalState(States.Last(), Begun));
	const int32 BeginFillCount = Begun.FillCount;

	// The op marks the channel dirty and asks for two older states; its reply carries them and no Fill state, the dirty mark stays for the frame push
	TEST_REQUIRE_TRUE(TEXT("the older-only op ran"), Ops->ReplyOlderOnlyOp(2, /*bMarkDirty*/ true, /*bAlsoSkipReply*/ false));
	TArray<FMTFStatePushPayload> Collected;
	// MultiProcess: the end-of-frame push of the kept mark can arrive with the reply, as a third state; the content is checked below.
	const int32 ReplyStateCount = Server->DrainStatePushes(Channel, Collected);
	TEST_REQUIRE_TRUE(TEXT("the reply carries the two older states, and at most the frame push"), (ReplyStateCount == 2) || (ReplyStateCount == 3));
	const bool bPushed = Env->TickUntil(TEXT("the frame push after the reply"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 3;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("the older states and a frame push arrived"), bPushed);
	TEST_ASSERT_EQUAL_INT(TEXT("two older states and one frame push"), Collected.Num(), 3);
	FMTFStatePush_TestState First;
	FMTFStatePush_TestState Second;
	FMTFStatePush_TestState Third;
	TEST_REQUIRE_TRUE(TEXT("state 1 unmarshals"), UnmarshalState(Collected[0], First));
	TEST_REQUIRE_TRUE(TEXT("state 2 unmarshals"), UnmarshalState(Collected[1], Second));
	TEST_REQUIRE_TRUE(TEXT("state 3 unmarshals"), UnmarshalState(Collected[2], Third));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply carries the first older state"), First.Marker, 301);
	TEST_ASSERT_EQUAL_INT(TEXT("and the second"), Second.Marker, 302);
	TEST_ASSERT_EQUAL_INT(TEXT("the older states did not run Fill"), First.FillCount + Second.FillCount, 0);
	TEST_ASSERT_EQUAL_INT(TEXT("the reply made no Fill snapshot: the frame push is the first Fill"), Third.FillCount, BeginFillCount + 1);
	TEST_ASSERT_TRUE(TEXT("the dirty mark stayed: the frame push followed in sequence"), Collected[2].Sequence == (Collected[1].Sequence + 1));

	// The flag is spent by that reply: the next reply is a normal one with its Fill state
	States.Reset();
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(5), 5);
	TEST_REQUIRE_EQUAL_INT(TEXT("exactly the Fill state rides the next reply"), Server->DrainStatePushes(Channel, States), 1);
	FMTFStatePush_TestState Normal;
	TEST_REQUIRE_TRUE(TEXT("reply state unmarshals"), UnmarshalState(States[0], Normal));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state has the new marker"), Normal.Marker, 5);
	TEST_ASSERT_EQUAL_INT(TEXT("the reply filled the channel"), Normal.FillCount, BeginFillCount + 2);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_SkipReplyWinsOverOlderOnly::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.SkipReplyWinsOverOlderOnly"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannelWithOlderPending(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	FMTFStatePush_TestState Begun;
	TEST_REQUIRE_TRUE(TEXT("subscribe state unmarshals"), UnmarshalState(States.Last(), Begun));
	const int32 BeginFillCount = Begun.FillCount;

	// Two older states are asked for, but the same op skips its reply's snapshots: nothing rides it, and the channel is clean so no frame push follows
	States.Reset();
	TEST_REQUIRE_TRUE(TEXT("the op ran"), Ops->ReplyOlderOnlyOp(2, /*bMarkDirty*/ false, /*bAlsoSkipReply*/ true));
	TEST_ASSERT_EQUAL_INT(TEXT("no older state rides a skipped reply"), Server->DrainStatePushes(Channel, States), 0);

	// Both flags are spent: the next reply is a normal one, and it takes the older states that were not sent, then its Fill state
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(5), 5);
	TEST_REQUIRE_EQUAL_INT(TEXT("the two older states and the Fill state ride the next reply"), Server->DrainStatePushes(Channel, States), 3);
	FMTFStatePush_TestState First;
	FMTFStatePush_TestState Last;
	TEST_REQUIRE_TRUE(TEXT("state 1 unmarshals"), UnmarshalState(States[0], First));
	TEST_REQUIRE_TRUE(TEXT("state 3 unmarshals"), UnmarshalState(States[2], Last));
	TEST_ASSERT_EQUAL_INT(TEXT("the older state was kept for this reply"), First.Marker, 301);
	TEST_ASSERT_EQUAL_INT(TEXT("the Fill state has the new marker"), Last.Marker, 5);
	TEST_ASSERT_EQUAL_INT(TEXT("the skipped reply did not fill"), Last.FillCount, BeginFillCount + 1);

	Ops->EndChannel(Channel);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginDropReplyFillChannel, FName, Channel)

bool UMTFStatePush_ServerOps::BeginDropReplyFillChannel_Impl(FName Channel)
{
	CancelPendingTickActions();
	ResetStatePushOlderAndDropState();
	GStatePushMarker = 0;
	GStatePushFillCount = 0;

	FMTFStateChannelSettings Settings;
	Settings.MaxPushHz = 0.0;
	Settings.bPushOnlyWhenDirty = true;
	Settings.bAttachToReplies = true;

	TFunction<void(FMTFStatePush_TestState&)> Fill = [](FMTFStatePush_TestState& OutState)
	{
		if (GStatePushDropReplyFill && UE::MTF::IsTakingReplySnapshot())
		{
			GStatePushDropReplyFill = false;
			++GStatePushDropCount;
			if (GStatePushMarkInDroppedFill)
			{
				GStatePushMarkInDroppedFill = false;
				GStatePushHandle.MarkDirty(false);
			}
			UE::MTF::DropReplyFill();
			return;
		}
		if (GStatePushDropInPushFill && !UE::MTF::IsTakingReplySnapshot())
		{
			// Not a reply Fill: DropReplyFill is ignored and this Fill still makes the pushed state.
			GStatePushDropInPushFill = false;
			UE::MTF::DropReplyFill();
		}
		OutState.Marker = GStatePushMarker;
		OutState.FillCount = ++GStatePushFillCount;
	};
	return UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, MoveTemp(Fill), Settings, GStatePushHandle);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DropReplyFillOp, int32, NewMarker, bool, bDrop)

bool UMTFStatePush_ServerOps::DropReplyFillOp_Impl(int32 NewMarker, bool bDrop)
{
	GStatePushMarker = NewMarker;
	GStatePushDropReplyFill = bDrop;
	GStatePushHandle.MarkDirty(false);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DropReplyFillMarkedInFillOp, int32, NewMarker)

bool UMTFStatePush_ServerOps::DropReplyFillMarkedInFillOp_Impl(int32 NewMarker)
{
	GStatePushMarker = NewMarker;
	GStatePushDropReplyFill = true;
	GStatePushMarkInDroppedFill = true;
	return true;
}

void UMTFStatePush_E2E_DropReplyFillKeepsDirtyMark::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.DropReplyFillKeepsDirtyMark"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginDropReplyFillChannel(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	const int64 SubscribeSequence = States.Last().Sequence;

	// The op marks the channel dirty and its reply Fill drops: the reply carries no state, the mark stays and the frame push sends one state
	TEST_REQUIRE_TRUE(TEXT("the dropping op ran"), Ops->DropReplyFillOp(7, /*bDrop*/ true));
	// The Fill counts its drops: a count of 0 means the reply Fill did not run as a reply snapshot (no bTakingReplySnapshot guard). A drain returning 0 right after the op
	// would not tell: on MultiProcess the end-of-frame push can arrive first.
	TEST_ASSERT_EQUAL_INT(TEXT("the reply Fill dropped its state once"), Ops->GetStatePushCounter(StatePushCounterDrops), 1);
	TArray<FMTFStatePushPayload> Collected;
	const bool bPushed = Env->TickUntil(TEXT("the frame push of the kept dirty mark"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 1;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("a frame push arrived"), bPushed);
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the frame push"), TickControllerFor(Env, 0.3));
	Server->DrainStatePushes(Channel, Collected);
	TEST_ASSERT_EQUAL_INT(TEXT("one state: the frame push, none in the reply"), Collected.Num(), 1);
	FMTFStatePush_TestState Pushed;
	TEST_REQUIRE_TRUE(TEXT("the frame push state unmarshals"), UnmarshalState(Collected[0], Pushed));
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push has the marker the dropped reply would have sent"), Pushed.Marker, 7);
	TEST_ASSERT_TRUE(TEXT("the dropped Fill used no sequence number"), Collected[0].Sequence == (SubscribeSequence + 1));

	// Without DropReplyFill the reply attaches the state and clears the mark: no frame push follows
	States.Reset();
	TEST_REQUIRE_TRUE(TEXT("the plain op ran"), Ops->DropReplyFillOp(8, /*bDrop*/ false));
	TEST_REQUIRE_EQUAL_INT(TEXT("the reply carries the state"), Server->DrainStatePushes(Channel, States), 1);
	FMTFStatePush_TestState Replied;
	TEST_REQUIRE_TRUE(TEXT("the reply state unmarshals"), UnmarshalState(States[0], Replied));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state has the new marker"), Replied.Marker, 8);
	States.Reset();
	TEST_REQUIRE_TRUE(TEXT("controller ticks while the channel is clean"), TickControllerFor(Env, 0.3));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply cleared the mark: no frame push"), Server->DrainStatePushes(Channel, States), 0);

	// A mark made inside the dropping Fill (the channel was clean before the op) must stay too. Fails without the restore keeping marks made during the Fill.
	TEST_REQUIRE_TRUE(TEXT("the op that does not mark ran"), Ops->DropReplyFillMarkedInFillOp(9));
	// The count is the phase 1 drop plus this one.
	TEST_ASSERT_EQUAL_INT(TEXT("the reply Fill dropped its state again"), Ops->GetStatePushCounter(StatePushCounterDrops), 2);
	Collected.Reset();
	const bool bMarkedInFillPushed = Env->TickUntil(TEXT("the frame push of the mark made inside the dropped Fill"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 1;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("a frame push arrived for the mark made inside the Fill"), bMarkedInFillPushed);
	// Exactly one state ever: the dropped reply carries none and the mark inside the Fill makes one frame push. A reply state plus a frame push would be 2.
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the frame push"), TickControllerFor(Env, 0.3));
	Server->DrainStatePushes(Channel, Collected);
	TEST_ASSERT_EQUAL_INT(TEXT("one state: the frame push of the mark made inside the Fill"), Collected.Num(), 1);
	FMTFStatePush_TestState MarkedInFill;
	TEST_REQUIRE_TRUE(TEXT("the marked-in-Fill state unmarshals"), UnmarshalState(Collected[0], MarkedInFill));
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push has the marker the dropped reply would have sent"), MarkedInFill.Marker, 9);

	Ops->EndChannel(Channel);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginDropReplyFillChannelWithOlder, FName, Channel)

bool UMTFStatePush_ServerOps::BeginDropReplyFillChannelWithOlder_Impl(FName Channel)
{
	CancelPendingTickActions();
	ResetStatePushOlderAndDropState();
	GStatePushMarker = 0;
	GStatePushFillCount = 0;

	FMTFStateChannelSettings Settings;
	Settings.MaxPushHz = 0.0;
	Settings.bPushOnlyWhenDirty = true;
	Settings.bAttachToReplies = true;
	Settings.FillOlder = [](void* OutState)
	{
		if (GStatePushOlderPending <= 0)
		{
			return false;
		}
		--GStatePushOlderPending;
		static_cast<FMTFStatePush_TestState*>(OutState)->Marker = 300 + (++GStatePushOlderSent);
		return true;
	};

	TFunction<void(FMTFStatePush_TestState&)> Fill = [](FMTFStatePush_TestState& OutState)
	{
		if (GStatePushDropReplyFill && UE::MTF::IsTakingReplySnapshot())
		{
			GStatePushDropReplyFill = false;
			UE::MTF::DropReplyFill();
			return;
		}
		OutState.Marker = GStatePushMarker;
		OutState.FillCount = ++GStatePushFillCount;
	};
	return UE::MTF::SetStateChannel<FMTFStatePush_TestState>(Channel, MoveTemp(Fill), Settings, GStatePushHandle);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DropReplyFillWithOlderOp, int32, NewMarker, int32, OlderCount)

bool UMTFStatePush_ServerOps::DropReplyFillWithOlderOp_Impl(int32 NewMarker, int32 OlderCount)
{
	GStatePushOlderPending = OlderCount;
	GStatePushMarker = NewMarker;
	GStatePushDropReplyFill = true;
	GStatePushHandle.MarkDirty(false);
	return true;
}

void UMTFStatePush_E2E_DropReplyFillKeepsOlderSnapshots::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.DropReplyFillKeepsOlderSnapshots"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginDropReplyFillChannelWithOlder(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	FMTFStatePush_TestState Begun;
	TEST_REQUIRE_TRUE(TEXT("subscribe state unmarshals"), UnmarshalState(States.Last(), Begun));
	const int32 BeginFillCount = Begun.FillCount;

	// The reply Fill drops: the reply carries the two older states only
	States.Reset();
	TEST_REQUIRE_TRUE(TEXT("the dropping op ran"), Ops->DropReplyFillWithOlderOp(7, 2));
	// MultiProcess: the end-of-frame push of the kept mark can arrive with the reply, as a third state; it moves to Collected and is checked below.
	const int32 ReplyStateCount = Server->DrainStatePushes(Channel, States);
	TEST_REQUIRE_TRUE(TEXT("the reply carries the two older states, no Fill state, and at most the frame push"), (ReplyStateCount == 2) || (ReplyStateCount == 3));
	TArray<FMTFStatePushPayload> Collected;
	if (ReplyStateCount == 3)
	{
		Collected.Add(States.Pop());
	}
	FMTFStatePush_TestState First;
	FMTFStatePush_TestState Second;
	TEST_REQUIRE_TRUE(TEXT("older state 1 unmarshals"), UnmarshalState(States[0], First));
	TEST_REQUIRE_TRUE(TEXT("older state 2 unmarshals"), UnmarshalState(States[1], Second));
	TEST_ASSERT_EQUAL_INT(TEXT("the first older state"), First.Marker, 301);
	TEST_ASSERT_EQUAL_INT(TEXT("the second older state"), Second.Marker, 302);
	TEST_ASSERT_EQUAL_INT(TEXT("the older states did not run Fill"), First.FillCount + Second.FillCount, 0);

	// The dirty mark stays: the frame push sends the Fill state, next in sequence because the dropped Fill used no number
	const bool bPushed = Env->TickUntil(TEXT("the frame push of the kept dirty mark"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 1;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("a frame push arrived"), bPushed);
	TEST_ASSERT_EQUAL_INT(TEXT("one frame push state"), Collected.Num(), 1);
	FMTFStatePush_TestState Pushed;
	TEST_REQUIRE_TRUE(TEXT("the frame push state unmarshals"), UnmarshalState(Collected[0], Pushed));
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push has the marker the dropped reply would have sent"), Pushed.Marker, 7);
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push is the first Fill after the subscribe"), Pushed.FillCount, BeginFillCount + 1);
	TEST_ASSERT_TRUE(TEXT("the dropped Fill used no sequence number"), Collected[0].Sequence == (States[1].Sequence + 1));

	Ops->EndChannel(Channel);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, int32, GetStatePushCounter, int32, Which)

int32 UMTFStatePush_ServerOps::GetStatePushCounter_Impl(int32 Which)
{
	// A query: its reply takes no snapshot, so it changes nothing it reads.
	UE::MTF::SkipReplySnapshot();
	if (Which == StatePushCounterDrops)
	{
		return GStatePushDropCount;
	}
	if (Which == StatePushCounterOutsideSkips)
	{
		return GStatePushOutsideSkips;
	}
	return (Which == StatePushCounterReplyFills) ? GStatePushFillsInReply : GStatePushFillsInPush;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, BeginChannelWithEndlessOlder, FName, Channel)

bool UMTFStatePush_ServerOps::BeginChannelWithEndlessOlder_Impl(FName Channel)
{
	TFunction<bool(void*)> FillOlder = [](void* OutState)
	{
		static_cast<FMTFStatePush_TestState*>(OutState)->Marker = 300 + (++GStatePushOlderSent);
		return true;
	};
	return BeginTestChannel(Channel, 0.0, true, nullptr, true, MoveTemp(FillOlder));
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, OlderPendingMarkNextFrame, int32, OlderCount, int32, NewMarker)

bool UMTFStatePush_ServerOps::OlderPendingMarkNextFrame_Impl(int32 OlderCount, int32 NewMarker)
{
	GStatePushOlderPending = OlderCount;
	UE::MTF::SkipReplySnapshot();
	ScheduleMarkNextFrame(NewMarker, false, 0, Cast<UMTFServerRole>(GetOuter()) != nullptr);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SkipReplyOp, int32, NewMarker, bool, bMarkDirty)

bool UMTFStatePush_ServerOps::SkipReplyOp_Impl(int32 NewMarker, bool bMarkDirty)
{
	GStatePushMarker = NewMarker;
	if (bMarkDirty)
	{
		GStatePushHandle.MarkDirty(false);
	}
	UE::MTF::SkipReplySnapshot();
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, DropInPushFillOp, int32, NewMarker)

bool UMTFStatePush_ServerOps::DropInPushFillOp_Impl(int32 NewMarker)
{
	GStatePushDropInPushFill = true;
	UE::MTF::SkipReplySnapshot();
	ScheduleMarkNextFrame(NewMarker, false, 0, Cast<UMTFServerRole>(GetOuter()) != nullptr);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, MarkNextFrameProbeEndFramePush, int32, NewMarker)

bool UMTFStatePush_ServerOps::MarkNextFrameProbeEndFramePush_Impl(int32 NewMarker)
{
	const bool bInProcess = Cast<UMTFServerRole>(GetOuter()) != nullptr;
	UE::MTF::GetLastEndFramePushSeconds(GStatePushProbeVisitBefore);
	GStatePushProbeInProcess = bInProcess;
	GStatePushProbeResult = -1;
	GStatePushProbeArmed = true;
	ScheduleMarkNextFrame(NewMarker, false, 0, bInProcess);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, int32, ReadEndFrameProbe)

int32 UMTFStatePush_ServerOps::ReadEndFrameProbe_Impl()
{
	UE::MTF::SkipReplySnapshot();
	return GStatePushProbeResult;
}

void UMTFStatePush_E2E_OlderSnapshotsInFramePush::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.OlderSnapshotsInFramePush"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannelWithOlderPending(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	FMTFStatePush_TestState Begun;
	TEST_REQUIRE_TRUE(TEXT("subscribe state unmarshals"), UnmarshalState(States.Last(), Begun));
	const int32 BeginFillCount = Begun.FillCount;

	// Two kept states are pending, the reply takes no snapshot and the mark comes from the next frame: only the frame push can carry them.
	TEST_REQUIRE_TRUE(TEXT("the op ran"), Ops->OlderPendingMarkNextFrame(2, 5));
	TArray<FMTFStatePushPayload> Collected;
	int32 FirstBatchCount = 0;
	const bool bPushed = Env->TickUntil(TEXT("the frame push with the older states"), [Server, Channel, &Collected, &FirstBatchCount]()
	{
		const int32 DrainedCount = Server->DrainStatePushes(Channel, Collected);
		if ((FirstBatchCount == 0) && (DrainedCount > 0))
		{
			FirstBatchCount = DrainedCount;
		}
		return Collected.Num() >= 3;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("the older states and the Fill state arrived"), bPushed);
	TEST_ASSERT_EQUAL_INT(TEXT("two older states and the Fill state"), Collected.Num(), 3);
	TEST_ASSERT_EQUAL_INT(TEXT("all three arrived in one push"), FirstBatchCount, 3);
	FMTFStatePush_TestState First;
	FMTFStatePush_TestState Second;
	FMTFStatePush_TestState Third;
	TEST_REQUIRE_TRUE(TEXT("state 1 unmarshals"), UnmarshalState(Collected[0], First));
	TEST_REQUIRE_TRUE(TEXT("state 2 unmarshals"), UnmarshalState(Collected[1], Second));
	TEST_REQUIRE_TRUE(TEXT("state 3 unmarshals"), UnmarshalState(Collected[2], Third));
	TEST_ASSERT_EQUAL_INT(TEXT("the first older state comes first"), First.Marker, 301);
	TEST_ASSERT_EQUAL_INT(TEXT("the second older state follows"), Second.Marker, 302);
	TEST_ASSERT_EQUAL_INT(TEXT("the Fill state comes last"), Third.Marker, 5);
	TEST_ASSERT_EQUAL_INT(TEXT("an older state did not run Fill"), First.FillCount + Second.FillCount, 0);
	TEST_ASSERT_EQUAL_INT(TEXT("the push is the first Fill after the subscribe"), Third.FillCount, BeginFillCount + 1);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), (Collected[1].Sequence == (Collected[0].Sequence + 1)) && (Collected[2].Sequence == (Collected[1].Sequence + 1)));
	TEST_ASSERT_TRUE(TEXT("the states share the worker frame"), (Collected[0].WorkerFrame == Collected[2].WorkerFrame) && (Collected[1].WorkerFrame == Collected[2].WorkerFrame));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_FillOlderCapEndsVisit::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.FillOlderCapEndsVisit"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	// The cap warns where the visit runs: in this process for InProcess, in the worker's log for MultiProcess
	const bool bInProcess = Server->IsA<UMTFServerRole_InProcess>();
	if (bInProcess)
	{
		AddExpectedMessage(TEXT("FillOlder made"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, /*bIsRegex=*/false);
	}

	// The subscribe reply is the visit: without the cap this op would not return.
	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannelWithEndlessOlder(Channel));
	TArray<FMTFStatePushPayload> States;
	// The capped visit marks the channel again, so a frame push of the same kind can follow the reply (MultiProcess: possibly already in this drain); the reply's states come first.
	TEST_REQUIRE_TRUE(TEXT("the reply carries the cap's number of older states and the Fill state"), Server->DrainStatePushes(Channel, States) >= (StatePushOlderCap + 1));
	FMTFStatePush_TestState FirstOlder;
	FMTFStatePush_TestState LastOlder;
	FMTFStatePush_TestState Fill;
	TEST_REQUIRE_TRUE(TEXT("first older state unmarshals"), UnmarshalState(States[0], FirstOlder));
	TEST_REQUIRE_TRUE(TEXT("last older state unmarshals"), UnmarshalState(States[StatePushOlderCap - 1], LastOlder));
	TEST_REQUIRE_TRUE(TEXT("Fill state unmarshals"), UnmarshalState(States[StatePushOlderCap], Fill));
	TEST_ASSERT_EQUAL_INT(TEXT("the first older state"), FirstOlder.Marker, 301);
	TEST_ASSERT_EQUAL_INT(TEXT("the last older state is the cap's"), LastOlder.Marker, (300 + StatePushOlderCap));
	TEST_ASSERT_EQUAL_INT(TEXT("the Fill state comes last and ran Fill once"), Fill.FillCount, 1);
	TEST_ASSERT_EQUAL_INT(TEXT("an older state did not run Fill"), LastOlder.FillCount, 0);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), States[StatePushOlderCap].Sequence == (States[0].Sequence + StatePushOlderCap));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_SkipReplySendsNoState::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.SkipReplySendsNoState"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	const int32 ReplyFillsBefore = Ops->GetStatePushCounter(StatePushCounterReplyFills);

	// The channel is clean, so no frame push follows: nothing can arrive
	States.Reset();
	TEST_REQUIRE_TRUE(TEXT("the skipping op ran"), Ops->SkipReplyOp(5, /*bMarkDirty*/ false));
	TEST_ASSERT_EQUAL_INT(TEXT("a skipped reply carries no state"), Server->DrainStatePushes(Channel, States), 0);
	TEST_ASSERT_EQUAL_INT(TEXT("a skipped reply ran no Fill"), Ops->GetStatePushCounter(StatePushCounterReplyFills), ReplyFillsBefore);

	// The flag is spent by that reply
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(6), 6);
	TEST_REQUIRE_EQUAL_INT(TEXT("the next reply carries the state"), Server->DrainStatePushes(Channel, States), 1);
	FMTFStatePush_TestState Replied;
	TEST_REQUIRE_TRUE(TEXT("the reply state unmarshals"), UnmarshalState(States[0], Replied));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state has the new marker"), Replied.Marker, 6);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_SkipReplyKeepsDirtyMark::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.SkipReplyKeepsDirtyMark"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	const int64 SubscribeSequence = States.Last().Sequence;
	const int32 ReplyFillsBefore = Ops->GetStatePushCounter(StatePushCounterReplyFills);
	const int32 PushFillsBefore = Ops->GetStatePushCounter(StatePushCounterPushFills);

	// The op marks the channel dirty and skips its reply: the mark stays and the frame push sends the state. The Fill counters tell it from a reply state.
	TEST_REQUIRE_TRUE(TEXT("the skipping op ran"), Ops->SkipReplyOp(7, /*bMarkDirty*/ true));
	TArray<FMTFStatePushPayload> Collected;
	const bool bPushed = Env->TickUntil(TEXT("the frame push of the kept dirty mark"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 1;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("a frame push arrived"), bPushed);
	TEST_ASSERT_EQUAL_INT(TEXT("one state"), Collected.Num(), 1);
	FMTFStatePush_TestState Pushed;
	TEST_REQUIRE_TRUE(TEXT("the frame push state unmarshals"), UnmarshalState(Collected[0], Pushed));
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push has the op's marker"), Pushed.Marker, 7);
	TEST_ASSERT_TRUE(TEXT("the skipped reply used no sequence number"), Collected[0].Sequence == (SubscribeSequence + 1));
	TEST_ASSERT_EQUAL_INT(TEXT("the skipped reply ran no Fill"), Ops->GetStatePushCounter(StatePushCounterReplyFills), ReplyFillsBefore);
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push ran Fill once"), Ops->GetStatePushCounter(StatePushCounterPushFills), (PushFillsBefore + 1));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_DropReplyFillOutsideReplyIgnored::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.DropReplyFillOutsideReplyIgnored"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginDropReplyFillChannel(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);
	const int64 SubscribeSequence = States.Last().Sequence;

	// The Fill of the frame push calls DropReplyFill: ignored there, so the push still sends its state
	TEST_REQUIRE_TRUE(TEXT("the op ran"), Ops->DropInPushFillOp(11));
	TArray<FMTFStatePushPayload> Collected;
	const bool bPushed = Env->TickUntil(TEXT("the frame push"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 1;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("the frame push arrived, DropReplyFill did not drop it"), bPushed);
	TEST_REQUIRE_TRUE(TEXT("controller ticks after the frame push"), TickControllerFor(Env, 0.3));
	Server->DrainStatePushes(Channel, Collected);
	TEST_ASSERT_EQUAL_INT(TEXT("one state: the frame push"), Collected.Num(), 1);
	FMTFStatePush_TestState Pushed;
	TEST_REQUIRE_TRUE(TEXT("the frame push state unmarshals"), UnmarshalState(Collected[0], Pushed));
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push has the op's marker"), Pushed.Marker, 11);
	TEST_ASSERT_TRUE(TEXT("the push is the next sequence"), Collected[0].Sequence == (SubscribeSequence + 1));
	TEST_ASSERT_EQUAL_INT(TEXT("no reply Fill dropped"), Ops->GetStatePushCounter(StatePushCounterDrops), 0);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_FramePushFillIsNotReplySnapshot::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.FramePushFillIsNotReplySnapshot"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, Collected) >= 1);
	const int32 ReplyFillsBefore = Ops->GetStatePushCounter(StatePushCounterReplyFills);
	const int32 PushFillsBefore = Ops->GetStatePushCounter(StatePushCounterPushFills);

	// The op's own reply Fill runs as a reply snapshot; the Fill of the push that follows the mark does not
	TEST_REQUIRE_TRUE(TEXT("the mark is scheduled"), Ops->SetMarkerNextFrame(5, false));
	// The op reply's state arrives first, so wait for the push Fill itself (the counter query skips its own reply snapshot)
	const int32 PushFillsWanted = PushFillsBefore + 1;
	const bool bPushed = Env->TickUntil(TEXT("the frame push Fill"), [Ops, PushFillsWanted]()
	{
		return Ops->GetStatePushCounter(StatePushCounterPushFills) >= PushFillsWanted;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("a frame push Fill ran"), bPushed);
	TEST_ASSERT_EQUAL_INT(TEXT("the op reply Fill ran as a reply snapshot"), Ops->GetStatePushCounter(StatePushCounterReplyFills), (ReplyFillsBefore + 1));
	TEST_ASSERT_EQUAL_INT(TEXT("the frame push Fill did not"), Ops->GetStatePushCounter(StatePushCounterPushFills), (PushFillsBefore + 1));

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_EndFramePushIsTimed::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.EndFramePushIsTimed"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> Collected;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, Collected) >= 1);

	// The Fill of the frame push reads the last visit's number and seconds one frame later, when that visit is done
	TEST_REQUIRE_TRUE(TEXT("the probe is armed"), Ops->MarkNextFrameProbeEndFramePush(5));
	Collected.Reset();
	const bool bPushed = Env->TickUntil(TEXT("the frame push"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= 1;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("a frame push arrived"), bPushed);
	TEST_REQUIRE_TRUE(TEXT("controller ticks past the next frame"), TickControllerFor(Env, 0.3));
	TEST_ASSERT_EQUAL_INT(TEXT("the push visit was counted and timed (1), not 0 or unread (-1)"), Ops->ReadEndFrameProbe(), 1);

	Ops->EndChannel(Channel);
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SkipAndCallClientOp, int32, ClientMarker)

bool UMTFStatePush_ServerOps::SkipAndCallClientOp_Impl(int32 ClientMarker)
{
	UE::MTF::SkipReplySnapshot();
	UMTFStatePush_ClientOps* ClientOps = GStatePushClientOps.Get();
	if (ClientOps == nullptr)
	{
		return false;
	}
	ClientOps->SetMarker(ClientMarker);
	return true;
}

MTF_DEFINE_SERVER_OPERATION(UMTFStatePush_ServerOps, bool, SkipOutsideOpNextFrame)

bool UMTFStatePush_ServerOps::SkipOutsideOpNextFrame_Impl()
{
	GStatePushOutsideSkips = 0;
	RunNextFrame([]()
	{
		UE::MTF::SkipReplySnapshot();
		++GStatePushOutsideSkips;
	}, Cast<UMTFServerRole>(GetOuter()) != nullptr);
	return true;
}

void UMTFStatePush_E2E_DeferredSkipStaysWithItsOp::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.DeferredSkipStaysWithItsOp"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);

	// The op skips its reply and parks it until marker 6. No other op may run before SetMarker(5): it would take a leaked flag instead.
	TFuture<FMTFOpReplyResult> Pending = Server->RunInlineAsync(MTF_OP(TEXT("skip then defer until marker 6")), [](UWorld*) -> bool
	{
		UE::MTF::SkipReplySnapshot();
		UE::MTF::FMTFDeferOptions Options;
		Options.TimeoutSeconds = 10.0;
		Options.Label = TEXT("DeferredSkipStaysWithItsOp");
		return UE::MTF::DeferReplyUntil([]() -> bool { return GStatePushMarker == 6; }, Options);
	});
	const bool bAcked = Env->TickUntil(TEXT("deferral ack"), []() -> bool { return UE::MTF::Private::GetControllerDeferExtraSeconds() > 0.0; }, FMTFWaitOptions{ .MaxSeconds = 4.0 });
	TEST_REQUIRE_TRUE(TEXT("the worker parked the skipping reply"), bAcked);

	States.Reset();
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(5), 5);
	TEST_REQUIRE_EQUAL_INT(TEXT("the op run while the skipping reply is parked carries its snapshot"), Server->DrainStatePushes(Channel, States), 1);
	FMTFStatePush_TestState Replied;
	TEST_REQUIRE_TRUE(TEXT("the reply state unmarshals"), UnmarshalState(States[0], Replied));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state has the new marker"), Replied.Marker, 5);
	// A frame push can still land in a drain, so the reply Fill count tells whether the deferred reply took a snapshot.
	// The release op skips its own reply, so the parked reply is the only reply that can Fill after this read.
	const int32 ReplyFillsBefore = Ops->GetStatePushCounter(StatePushCounterReplyFills);
	TEST_REQUIRE_TRUE(TEXT("the release op ran"), Ops->SkipReplyOp(6, /*bMarkDirty*/ false));

	const bool bCompleted = Env->TickUntil(TEXT("the deferred reply"), [&Pending]() -> bool { return Pending.IsReady(); }, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_REQUIRE_TRUE(TEXT("the deferred reply arrived"), bCompleted);
	TEST_ASSERT_TRUE(TEXT("the deferred op succeeded"), Pending.Get().bSucceeded);
	TEST_ASSERT_EQUAL_INT(TEXT("the deferred reply keeps its skip and runs no reply Fill"), Ops->GetStatePushCounter(StatePushCounterReplyFills), ReplyFillsBefore);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_IP_SkipInServerOpKeepsClientReply::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* ServerOps = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	UMTFStatePush_ClientOps* ClientOps = RequireClientOps<UMTFStatePush_ClientOps>(Client);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.IP.SkipInServerOpKeepsClientReply"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	TEST_REQUIRE_TRUE(TEXT("client supports state push"), Client->SupportsStatePush());
	DiscardStatePushes(Server, Channel);
	DiscardStatePushes(Client, Channel);

	TEST_REQUIRE_TRUE(TEXT("server channel registered"), ServerOps->BeginMarkerChannel(Channel, 11));
	TEST_REQUIRE_TRUE(TEXT("client channel registered under the same name"), ClientOps->BeginMarkerChannel(Channel, 22));
	DiscardStatePushes(Server, Channel);
	DiscardStatePushes(Client, Channel);

	GStatePushClientOps = ClientOps;
	ON_SCOPE_EXIT
	{
		GStatePushClientOps.Reset();
	};

	TEST_REQUIRE_TRUE(TEXT("the server op called the client op"), ServerOps->SkipAndCallClientOp(5));
	TArray<FMTFStatePushPayload> ServerStates;
	TArray<FMTFStatePushPayload> ClientStates;
	Server->DrainStatePushes(Channel, ServerStates);
	Client->DrainStatePushes(Channel, ClientStates);
	TEST_ASSERT_EQUAL_INT(TEXT("the client op's reply carries its own snapshot"), OnlyStateMarker(ClientStates), 22);
	TEST_ASSERT_EQUAL_INT(TEXT("the skipping server op's reply carries none"), ServerStates.Num(), 0);

	ServerOps->EndChannel(Channel);
	ClientOps->EndChannel(Channel);
}

void UMTFStatePush_E2E_SkipOutsideOpIgnored::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	// The ignored call warns; on MultiProcess the warning stays in the worker log
	AddExpectedMessage(TEXT("called outside an op: ignored"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, /*bIsRegex=*/false);

	const FName Channel(TEXT("StatePush.SkipOutsideOpIgnored"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannel(Channel, 0.0, true));
	TEST_REQUIRE_TRUE(TEXT("the outside call is scheduled"), Ops->SkipOutsideOpNextFrame());
	DiscardStatePushes(Server, Channel);
	TEST_REQUIRE_TRUE(TEXT("controller ticks past the next frame"), TickControllerFor(Env, 0.3));

	// The first op after the outside call: an old leaked flag would skip this reply
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_EQUAL_INT(TEXT("SetMarker result"), Ops->SetMarker(6), 6);
	TEST_REQUIRE_EQUAL_INT(TEXT("the next reply carries its snapshot"), Server->DrainStatePushes(Channel, States), 1);
	FMTFStatePush_TestState Replied;
	TEST_REQUIRE_TRUE(TEXT("the reply state unmarshals"), UnmarshalState(States[0], Replied));
	TEST_ASSERT_EQUAL_INT(TEXT("the reply state has the new marker"), Replied.Marker, 6);
	TEST_ASSERT_EQUAL_INT(TEXT("the outside call ran once, before SetMarker"), Ops->GetStatePushCounter(StatePushCounterOutsideSkips), 1);

	Ops->EndChannel(Channel);
}

void UMTFStatePush_E2E_FillOlderBacklogContinues::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	UMTFStatePush_ServerOps* Ops = RequireServerOps<UMTFStatePush_ServerOps>(Server);
	if (HasFatalFailure())
	{
		return;
	}

	const FName Channel(TEXT("StatePush.FillOlderBacklogContinues"));
	TEST_REQUIRE_TRUE(TEXT("server supports state push"), Server->SupportsStatePush());
	DiscardStatePushes(Server, Channel);

	// The first visit hits the cap and warns where it runs: in this process for InProcess, in the worker's log for MultiProcess
	const bool bInProcess = Server->IsA<UMTFServerRole_InProcess>();
	if (bInProcess)
	{
		AddExpectedMessage(TEXT("FillOlder made"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, /*bIsRegex=*/false);
	}

	TEST_REQUIRE_TRUE(TEXT("channel registered on the worker"), Ops->BeginChannelWithOlderPending(Channel));
	TArray<FMTFStatePushPayload> States;
	TEST_REQUIRE_TRUE(TEXT("the subscribe reply carries a state"), Server->DrainStatePushes(Channel, States) >= 1);

	// More older states are pending than one visit takes, and the only mark comes from the next frame: the first visit stops at the cap and must mark the channel again, or the rest is never sent.
	constexpr int32 OlderCount = 300;
	constexpr int32 FillMarker = 5;
	constexpr int32 ExpectedCount = OlderCount + 2;
	TEST_REQUIRE_TRUE(TEXT("the op ran"), Ops->OlderPendingMarkNextFrame(OlderCount, FillMarker));
	TArray<FMTFStatePushPayload> Collected;
	const bool bPushed = Env->TickUntil(TEXT("the frame pushes with all older states"), [Server, Channel, &Collected]()
	{
		Server->DrainStatePushes(Channel, Collected);
		return Collected.Num() >= ExpectedCount;
	}, FMTFWaitOptions{ .MaxSeconds = 5.0 });
	TEST_ASSERT_EQUAL_INT(TEXT("the older states and one Fill state per visit, nothing more"), Collected.Num(), ExpectedCount);
	TEST_REQUIRE_TRUE(TEXT("all older states and both Fill states arrived"), bPushed);

	bool bOlderInOrder = true;
	bool bSequencesContiguous = true;
	int32 OlderStateCount = 0;
	int32 FillStateCount = 0;
	for (int32 Index = 0; Index < Collected.Num(); ++Index)
	{
		FMTFStatePush_TestState State;
		TEST_REQUIRE_TRUE(TEXT("state unmarshals"), UnmarshalState(Collected[Index], State));
		bSequencesContiguous = bSequencesContiguous && (Collected[Index].Sequence == (Collected[0].Sequence + Index));
		if (State.Marker == FillMarker)
		{
			++FillStateCount;
			continue;
		}
		++OlderStateCount;
		bOlderInOrder = bOlderInOrder && (State.Marker == (300 + OlderStateCount));
	}
	TEST_ASSERT_EQUAL_INT(TEXT("every older state arrived"), OlderStateCount, OlderCount);
	TEST_ASSERT_TRUE(TEXT("the older states have markers 301 to 600, in order"), bOlderInOrder);
	TEST_ASSERT_EQUAL_INT(TEXT("one Fill state per visit"), FillStateCount, 2);
	TEST_ASSERT_TRUE(TEXT("sequences rise by one"), bSequencesContiguous);

	// The first visit sent the cap's number of older states, then its Fill state; the rest followed in the second visit
	FMTFStatePush_TestState FirstFill;
	FMTFStatePush_TestState LastState;
	TEST_REQUIRE_TRUE(TEXT("first Fill state unmarshals"), UnmarshalState(Collected[StatePushOlderCap], FirstFill));
	TEST_REQUIRE_TRUE(TEXT("last state unmarshals"), UnmarshalState(Collected.Last(), LastState));
	TEST_ASSERT_EQUAL_INT(TEXT("the first visit ended with its Fill state after the cap's older states"), FirstFill.Marker, FillMarker);
	TEST_ASSERT_EQUAL_INT(TEXT("the second visit ended with its Fill state"), LastState.Marker, FillMarker);

	Ops->EndChannel(Channel);
}
