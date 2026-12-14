// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "E2EAcceptanceTests.h"
#include "ModularTest.h"

#include "E2E/MTFOpRegistry.h"

#include "MTFStatePushTests.generated.h"

USTRUCT()
struct FMTFStatePush_TestState
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Marker = 0;

	UPROPERTY()
	int32 FillCount = 0;

	UPROPERTY()
	int64 Frame = 0;

	UPROPERTY()
	FName Label;

	UPROPERTY()
	FString Text;

	UPROPERTY()
	TArray<int32> Numbers;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;
};

// FMTFStatePush_TestState with Marker and FillCount swapped: an unversioned payload would read into the wrong fields.
USTRUCT()
struct FMTFStatePush_TestStateReordered
{
	GENERATED_BODY()

	UPROPERTY()
	int32 FillCount = 0;

	UPROPERTY()
	int32 Marker = 0;

	UPROPERTY()
	int64 Frame = 0;

	UPROPERTY()
	FName Label;

	UPROPERTY()
	FString Text;

	UPROPERTY()
	TArray<int32> Numbers;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;
};

// Worker side ops that register, change and clear a state channel filled from file-scope test state.
UCLASS()
class UMTFStatePush_ServerOps : public UMTFServerOpHandler
{
	GENERATED_BODY()

public:
	// Resets the marker and registers Channel with MaxPushHz (0 = every frame) and optionally dirty-only. False when the worker refuses state channels.
	UFUNCTION()
	bool BeginChannel(FName Channel, double MaxPushHz, bool bDirtyOnly);

	// Changes the marker inside the op. The op reply snapshot clears the dirty mark, so a dirty-only channel is not pushed for it.
	UFUNCTION()
	int32 SetMarker(int32 NewMarker);

	// Sets the marker and marks the channel dirty (bImportant: push inside the interval) from the core ticker of the next frame, after the op reply.
	UFUNCTION()
	bool SetMarkerNextFrame(int32 NewMarker, bool bImportant);

	// Like SetMarkerNextFrame (not important), and the push message of that frame is lost on the way to the controller (test seam; false in shipping builds).
	UFUNCTION()
	bool SetMarkerNextFrameLosePush(int32 NewMarker);

	// True once the worker passed the frame of the last SetMarkerNextFrame* mark, so the push message of that frame is sent (or lost) and replies are sent after it.
	UFUNCTION()
	bool IsLostPushSent();

	// The next Count push messages are lost on the way to the controller (test seam; false in shipping builds).
	UFUNCTION()
	bool DropNextPushMessages(int32 Count);

	// Registers Channel (every frame) with a ShouldSend hook: Mode 0 always Skip, 1 always SendImportant, 2 no hook, 3 always Send with MaxPushHz 2 (the channel's own rate must not hold a Send hook back).
	UFUNCTION()
	bool BeginChannelWithHook(FName Channel, int32 Mode);

	// Registers Channel (dirty only) with a FillOlder that sends OlderCount more snapshots (Marker 101, 102, ...) before the Fill snapshot, once.
	UFUNCTION()
	bool BeginChannelWithOlder(FName Channel, int32 OlderCount);

	// Registers Channel (dirty only) with a FillOlder that sends the snapshots ReplyOlderOnlyOp asked for (Marker 301, 302, ...), each once.
	UFUNCTION()
	bool BeginChannelWithOlderPending(FName Channel);

	// Asks for OlderCount older snapshots, optionally marks the channel dirty, and makes this op's reply older-only (ReplyOlderSnapshotsOnly), also skipping it when bAlsoSkipReply.
	UFUNCTION()
	bool ReplyOlderOnlyOp(int32 OlderCount, bool bMarkDirty, bool bAlsoSkipReply);

	// Registers Channel (dirty only, attached to replies) whose Fill calls DropReplyFill while it fills an op reply and DropReplyFillOp asked for it.
	UFUNCTION()
	bool BeginDropReplyFillChannel(FName Channel);

	// Sets the marker, marks the channel dirty and, when bDrop, makes the reply Fill of this op call DropReplyFill.
	UFUNCTION()
	bool DropReplyFillOp(int32 NewMarker, bool bDrop);

	// Sets the marker and makes the reply Fill of this op mark the channel dirty itself and then call DropReplyFill. The op does not mark the channel.
	UFUNCTION()
	bool DropReplyFillMarkedInFillOp(int32 NewMarker);

	// Registers Channel like BeginDropReplyFillChannel, plus a FillOlder that sends the snapshots DropReplyFillWithOlderOp asked for (Marker 301, 302, ...), each once.
	UFUNCTION()
	bool BeginDropReplyFillChannelWithOlder(FName Channel);

	// Asks for OlderCount older snapshots, sets the marker, marks the channel dirty and makes the reply Fill of this op call DropReplyFill.
	UFUNCTION()
	bool DropReplyFillWithOlderOp(int32 NewMarker, int32 OlderCount);

	// Reads a Fill counter of the test channels (Which: 0 reply Fills that dropped, 1 Fills that ran for an op reply, 2 Fills that ran for a frame push, 3 SkipOutsideOpNextFrame calls). Its own reply takes no snapshot.
	UFUNCTION()
	int32 GetStatePushCounter(int32 Which);

	// Registers Channel (dirty only, attached to replies) whose FillOlder never returns false (Marker 301, 302, ...).
	UFUNCTION()
	bool BeginChannelWithEndlessOlder(FName Channel);

	// BeginChannelWithOlderPending channel: asks for OlderCount older snapshots, skips this reply's snapshots and marks the channel dirty with NewMarker from the next frame, so only the frame push carries them.
	UFUNCTION()
	bool OlderPendingMarkNextFrame(int32 OlderCount, int32 NewMarker);

	// Sets the marker, marks the channel dirty when bMarkDirty and skips this op's reply snapshots (SkipReplySnapshot only).
	UFUNCTION()
	bool SkipReplyOp(int32 NewMarker, bool bMarkDirty);

	// InProcess: skips this op's reply snapshots, then calls SetMarker(ClientMarker) on the client ops the test stored. False when none is stored.
	UFUNCTION()
	bool SkipAndCallClientOp(int32 ClientMarker);

	// Calls SkipReplySnapshot from the next frame, outside any op (counted, GetStatePushCounter 3).
	UFUNCTION()
	bool SkipOutsideOpNextFrame();

	// DropReplyFill channel: skips this reply's snapshots, makes the next frame push Fill call DropReplyFill (ignored there) and marks the channel dirty with NewMarker from the next frame.
	UFUNCTION()
	bool DropInPushFillOp(int32 NewMarker);

	// Marks the channel dirty with NewMarker from the next frame; the Fill of that frame push reads GetLastEndFramePushSeconds one frame later (ReadEndFrameProbe).
	UFUNCTION()
	bool MarkNextFrameProbeEndFramePush(int32 NewMarker);

	// -1 while the probe did not read yet, 0 when the visit that ran the frame push Fill was not timed (index not advanced or 0 seconds), 1 when it was. Its own reply takes no snapshot.
	UFUNCTION()
	int32 ReadEndFrameProbe();

	// Keeps a copy of the handle of the channel registered last; true when the copy is valid.
	UFUNCTION()
	bool KeepHandle();

	// Returns whether the kept handle is valid now, then marks it dirty (important) and destroys it from the core ticker of the next frame.
	UFUNCTION()
	bool MarkKeptHandleNextFrame();

	// Marks the channel registered last dirty with MarkDirtyFromAnyThread from a thread pool task after DelaySeconds; true when the handle is valid.
	UFUNCTION()
	bool MarkHandleFromThreadAfter(double DelaySeconds);

	// Registers Channel (dirty-only) whose state always has Marker, so roles that use one channel name can be told apart. False when the role refuses state channels.
	UFUNCTION()
	bool BeginMarkerChannel(FName Channel, int32 Marker);

	// Registers Channel (dirty-only) whose Fill calls CountFillCall. InProcess only: on a worker the nested op would be proxied.
	UFUNCTION()
	bool BeginFillCallsOpChannel(FName Channel);

	// Returns how often it ran since BeginFillCallsOpChannel.
	UFUNCTION()
	int32 CountFillCall();

	// Whether the handle KeepHandle copied still belongs to a channel.
	UFUNCTION()
	bool IsKeptHandleValid();

	UFUNCTION()
	bool EndChannel(FName Channel);

	// Does to the state channels what a worker reset does (test seam; false in shipping builds).
	UFUNCTION()
	bool ResetWorkerChannels();

	// Registers Channel (dirty-only, every frame) with bAttachToReplies.
	UFUNCTION()
	bool BeginQuietChannel(FName Channel, bool bAttachToReplies);

	// Like BeginQuietChannel without reply snapshots, and the next 1000 push messages are lost, so no state of the channel reaches the controller (test seam; false in shipping builds).
	UFUNCTION()
	bool BeginChannelLosePushes(FName Channel);

	// InProcess: waits with DeferReplyUntil until a world tick inside the wait called SetMarker on this role and set a channel outside any op; the predicate then sets a channel. Results in file-scope test state.
	UFUNCTION()
	bool DeferWhileTickCallsOp(FName Channel);

	// DeferReplyUntil on a predicate that never holds, with no seconds or frame cap of its own.
	UFUNCTION()
	bool DeferWithoutCap();

	// The reply of this op goes out twice (test seam; false in shipping builds): the copy reaches the controller for an op that is no longer pending.
	UFUNCTION()
	bool SendReplyTwice();

	// Registers Channel (dirty-only, every frame) whose first Fill, run for the op reply, marks the channel dirty. False when the worker refuses state channels.
	UFUNCTION()
	bool BeginMarkInFillChannel(FName Channel);

	// Registers Channel with a handle, then sets it again with an empty Fill and the same handle. True when the second set fails and resets the handle.
	UFUNCTION()
	bool SetEmptyFillResetsHandle(FName Channel);

private:
	bool BeginChannel_Impl(FName Channel, double MaxPushHz, bool bDirtyOnly);
	int32 SetMarker_Impl(int32 NewMarker);
	bool SetMarkerNextFrame_Impl(int32 NewMarker, bool bImportant);
	bool SetMarkerNextFrameLosePush_Impl(int32 NewMarker);
	bool IsLostPushSent_Impl();
	bool DropNextPushMessages_Impl(int32 Count);
	bool BeginChannelWithHook_Impl(FName Channel, int32 Mode);
	bool BeginChannelWithOlder_Impl(FName Channel, int32 OlderCount);
	bool BeginChannelWithOlderPending_Impl(FName Channel);
	bool ReplyOlderOnlyOp_Impl(int32 OlderCount, bool bMarkDirty, bool bAlsoSkipReply);
	bool BeginDropReplyFillChannel_Impl(FName Channel);
	bool DropReplyFillOp_Impl(int32 NewMarker, bool bDrop);
	bool DropReplyFillMarkedInFillOp_Impl(int32 NewMarker);
	bool BeginDropReplyFillChannelWithOlder_Impl(FName Channel);
	bool DropReplyFillWithOlderOp_Impl(int32 NewMarker, int32 OlderCount);
	int32 GetStatePushCounter_Impl(int32 Which);
	bool BeginChannelWithEndlessOlder_Impl(FName Channel);
	bool OlderPendingMarkNextFrame_Impl(int32 OlderCount, int32 NewMarker);
	bool SkipReplyOp_Impl(int32 NewMarker, bool bMarkDirty);
	bool SkipAndCallClientOp_Impl(int32 ClientMarker);
	bool SkipOutsideOpNextFrame_Impl();
	bool DropInPushFillOp_Impl(int32 NewMarker);
	bool MarkNextFrameProbeEndFramePush_Impl(int32 NewMarker);
	int32 ReadEndFrameProbe_Impl();
	bool KeepHandle_Impl();
	bool MarkKeptHandleNextFrame_Impl();
	bool MarkHandleFromThreadAfter_Impl(double DelaySeconds);
	bool BeginMarkerChannel_Impl(FName Channel, int32 Marker);
	bool BeginFillCallsOpChannel_Impl(FName Channel);
	int32 CountFillCall_Impl();
	bool IsKeptHandleValid_Impl();
	bool EndChannel_Impl(FName Channel);
	bool ResetWorkerChannels_Impl();
	bool BeginQuietChannel_Impl(FName Channel, bool bAttachToReplies);
	bool BeginChannelLosePushes_Impl(FName Channel);
	bool DeferWhileTickCallsOp_Impl(FName Channel);
	bool DeferWithoutCap_Impl();
	bool SendReplyTwice_Impl();
	bool BeginMarkInFillChannel_Impl(FName Channel);
	bool SetEmptyFillResetsHandle_Impl(FName Channel);
};

UCLASS()
class UMTFStatePush_ClientOps : public UMTFClientOpHandler
{
	GENERATED_BODY()

public:
	UFUNCTION()
	bool BeginChannel(FName Channel, double MaxPushHz, bool bDirtyOnly);

	UFUNCTION()
	int32 SetMarker(int32 NewMarker);

	UFUNCTION()
	bool BeginMarkerChannel(FName Channel, int32 Marker);

	UFUNCTION()
	bool EndChannel(FName Channel);

private:
	bool BeginChannel_Impl(FName Channel, double MaxPushHz, bool bDirtyOnly);
	int32 SetMarker_Impl(int32 NewMarker);
	bool BeginMarkerChannel_Impl(FName Channel, int32 Marker);
	bool EndChannel_Impl(FName Channel);
};

// Unit tests of the controller buffer (no workers).
UCLASS()
class UMTFStatePush_Buffer_InOrderDrain : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Buffer_DropsDuplicates : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Buffer_DroppedWorkerStartsFresh : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Buffer_SecondsSinceReceive : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Marshal_RoundTrip : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Marshal_SchemaHash : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_KillSwitch_Off : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

// E2E tests. They need real workers, so they pin the MultiProcess backend.
UCLASS()
class UMTFStatePush_E2E_ReplyCarriesPostOpState : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// Several snapshots of one channel in one reply: sequence order, the Fill snapshot last
UCLASS()
class UMTFStatePush_E2E_MultiSnapshotOrder : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_FrameSequencesRise : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ClientChannel : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_HistoryRepair : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ClearStopsPushes : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_KillSwitch : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// Unit tests of the push rate, dirty and keep-alive rules (no workers).
UCLASS()
class UMTFStatePush_Clock_EveryFrameByDefault : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Clock_IntervalCap : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Clock_IntervalFloor : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Clock_DirtyOnly : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_StreamClock_KeepAlive : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Buffer_KeepAliveAge : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_E2E_MaxPushHzCap : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_DirtyOnlyKeepAlive : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ReplyCarriesCleanState : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_KeepAliveOffGoesSilent : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ImportantInsideInterval : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_TwoChannelsShareWorkerFrame : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ResetMetricsClearsChannels : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// Unit tests of the push message stream tracker (no workers).
UCLASS()
class UMTFStatePush_Tracker_LostMiddleMessage : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Tracker_TailLossRevealedByKeepAlive : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Tracker_ContinuesAcrossClear : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Tracker_NewSessionRestartsAtOne : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Tracker_WrapSafe : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_E2E_LostMiddleMessageRepaired : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_LostPushOnQuietChannelRepaired : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ShouldSendSkip : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ShouldSendImportantBypassesFloor : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_ShouldSendUnsetIsBuiltIn : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_StaleHandleIsNoOp : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_Tracker_ReplyHeldUntilMessageArrives : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_Tracker_ReplyReleasedBySkipOrDroppedByClear : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_E2E_ReplyAheadOfLostPushIsHeld : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_WaitForStatePush : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_WaitForStatePushInProcess : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_Buffer_LatestWorkerFrame : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

// A handle that never belonged to a channel ignores a mark from another thread.
UCLASS()
class UMTFStatePush_Handle_MarkFromAnyThreadNoOp : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

UCLASS()
class UMTFStatePush_E2E_WorkerFrameAccessor : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_E2E_MarkDirtyFromAnyThread : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// InProcess push. A wait inside a test body ticks the staged worlds and runs the role push step after each tick, so frame pushes arrive during waits like on a worker. The E2E tests above that derive from UMTFAcc_TestBase run on both backends.

// The role's channel pushes every editor frame; the states and accessors match.
UCLASS()
class UMTFStatePush_IP_SupportsAndFramePush : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// Server and client set one channel name; each drains its own state.
UCLASS()
class UMTFStatePush_IP_RolesDoNotCollide : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_IP_ClearKeepsSequence : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_IP_KillSwitch : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A Fill that calls an op stub takes no nested snapshot.
UCLASS()
class UMTFStatePush_IP_FillCallsOpNoRecursion : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A channel set from a RunInline lambda belongs to the role that ran it.
UCLASS()
class UMTFStatePush_IP_RunInlineScope : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

UCLASS()
class UMTFStatePush_IP_HandleAfterReplace : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A rate-capped channel pushes about MaxPushHz; a dirty-only channel pushes once per mark with the full same-frame struct.
UCLASS()
class UMTFStatePush_IP_RateCapAndDirtyOnly : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// The per-test clear (the backend's reset between tests) drops a role's channels and undrained states and the channel stays quiet.
UCLASS()
class UMTFStatePush_IP_PerTestClear : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A by-name op (InvokeServerOpByName / InvokeClientOpByName) registers channels on the role that ran it.
UCLASS()
class UMTFStatePush_IP_ByNameScope : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// Parking a late-join client clears its channels and undrained states.
UCLASS()
class UMTFStatePush_IP_ParkedClientClear : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual FString GetTags_Implementation() const override;
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A worker reset keeps the push message numbering, so the controller's tracker (which outlives the reset on a recycled warm worker) still takes the new pushes.
UCLASS()
class UMTFStatePush_E2E_WorkerResetKeepsNumbering : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// The test-end reset reaches a worker channel whose states never arrived: every op reply says whether the worker holds a channel.
UCLASS()
class UMTFStatePush_E2E_ResetReachesChannelWithoutStates : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// An op reply with states delays the worker's keep-alive, so it refreshes the age of a quiet channel that does not attach to replies.
UCLASS()
class UMTFStatePush_E2E_ReplyRefreshesQuietChannelAge : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// The controller's per-test clear keeps each channel's highest sequence, so a late push of the old test is dropped.
UCLASS()
class UMTFStatePush_Buffer_ClearKeepsSequenceFloor : public UModularTest
{
	GENERATED_BODY()

public:
	virtual void RunTest_Implementation(UModularTestSuite* Suite) override;
};

// An important mark pushes inside the interval also when the channel is not dirty-tracked (MTF.E2E.StatePushDirtyOnly 0).
UCLASS()
class UMTFStatePush_Clock_ImportantWithoutDirtyTracking : public UModularTest
{
	GENERATED_BODY()

public:
	virtual void RunTest_Implementation(UModularTestSuite* Suite) override;
};

// An op that a world tick calls inside an InProcess wait is an outermost op (own reply snapshot), SetStateChannel outside an op there is refused, and the wait's predicate runs as the waiting op, as on a worker.
UCLASS()
class UMTFStatePush_IP_WaitTickOpIsOutermost : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// An InProcess DeferReplyUntil with no cap of its own still ends at the test deadline (here tightened by FMTFDeadlineScope).
UCLASS()
class UMTFStatePush_IP_UncappedWaitEndsAtDeadline : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A ShouldSend hook that answers Send follows the global MTF.E2E.StatePushMaxHz floor only, not the channel's own MaxPushHz.
UCLASS()
class UMTFStatePush_E2E_ShouldSendSendFollowsFloor : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A reply that reaches the controller twice (the copy for an op no longer pending) adds none of its states.
UCLASS()
class UMTFStatePush_E2E_DuplicateReplyDropped : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A missing message older than the worker's history is given up at once and counted by the next SkipGap (no workers).
UCLASS()
class UMTFStatePush_Tracker_GapBeyondHistoryGivenUp : public UModularTest
{
	GENERATED_BODY()

public:
	void RunTest_Implementation(UModularTestSuite* Suite) override;
};

// A MarkDirty made while the op reply snapshot fills a channel survives: the dirty-only channel is pushed at the end of the frame, as with the frame push.
UCLASS()
class UMTFStatePush_E2E_MarkDuringReplyFillSurvives : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// The typed SetStateChannel with a handle resets the handle when it fails (empty Fill).
UCLASS()
class UMTFStatePush_E2E_EmptyFillResetsHandle : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// ReplyOlderSnapshotsOnly: the reply carries the older payloads and no Fill snapshot, the dirty mark stays (the frame push sends the current state), and the next reply is normal again.
UCLASS()
class UMTFStatePush_E2E_ReplyOlderOnlySkipsFill : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// SkipReplySnapshot wins over ReplyOlderSnapshotsOnly in the same op: no older payload rides the reply, and both flags are spent by it.
UCLASS()
class UMTFStatePush_E2E_SkipReplyWinsOverOlderOnly : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// DropReplyFill: a reply Fill that calls it attaches no state for the channel and the dirty mark stays for the frame push; without the call the reply attaches the state and clears the mark.
UCLASS()
class UMTFStatePush_E2E_DropReplyFillKeepsDirtyMark : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// DropReplyFill with FillOlder: the reply keeps the older snapshots and drops only the Fill snapshot; the dropped Fill uses no sequence number and the frame push follows.
UCLASS()
class UMTFStatePush_E2E_DropReplyFillKeepsOlderSnapshots : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// Kept (older) states are sent by the frame push too: the older states, then the Fill state, in one push with contiguous sequences and one worker frame. The op's reply snapshots are skipped and the mark is made from the next frame, so nothing rides the reply.
UCLASS()
class UMTFStatePush_E2E_OlderSnapshotsInFramePush : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A FillOlder that never returns false: one visit sends the cap's number of older states and the Fill state, then ends.
UCLASS()
class UMTFStatePush_E2E_FillOlderCapEndsVisit : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A dirty-only channel with more older states pending than one visit takes: the capped visit marks the channel again, so the next frame push sends the rest without another mark.
UCLASS()
class UMTFStatePush_E2E_FillOlderBacklogContinues : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// SkipReplySnapshot alone: the reply carries no state for the channel and runs no Fill; the next reply is normal.
UCLASS()
class UMTFStatePush_E2E_SkipReplySendsNoState : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A skipped reply leaves the dirty mark: the frame push sends the state, and the reply ran no Fill.
UCLASS()
class UMTFStatePush_E2E_SkipReplyKeepsDirtyMark : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// DropReplyFill called from a Fill that runs for a frame push is ignored: the push still sends its state.
UCLASS()
class UMTFStatePush_E2E_DropReplyFillOutsideReplyIgnored : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// IsTakingReplySnapshot is true in the Fill of an op reply and false in the Fill of a frame push.
UCLASS()
class UMTFStatePush_E2E_FramePushFillIsNotReplySnapshot : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// GetLastEndFramePushSeconds: the visit of an end-of-frame push is counted and timed (InProcess too).
UCLASS()
class UMTFStatePush_E2E_EndFramePushIsTimed : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// An op that skips its reply and defers it: an op that runs while the reply is parked still carries its snapshot, and the deferred reply carries none.
// MultiProcess only: InProcess an op that defers blocks the controller, so no other op runs while it waits.
UCLASS()
class UMTFStatePush_E2E_DeferredSkipStaysWithItsOp : public UMTFAcc_MultiProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// A server op that skips its reply and calls a client op: the client reply carries its snapshot, the server reply none.
// InProcess only: a worker op cannot call an op of the other role directly.
UCLASS()
class UMTFStatePush_IP_SkipInServerOpKeepsClientReply : public UMTFAcc_InProcessTestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};

// SkipReplySnapshot outside any op is ignored: the next op's reply still carries its snapshot.
UCLASS()
class UMTFStatePush_E2E_SkipOutsideOpIgnored : public UMTFAcc_TestBase
{
	GENERATED_BODY()

public:
	virtual void RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client) override;
};
