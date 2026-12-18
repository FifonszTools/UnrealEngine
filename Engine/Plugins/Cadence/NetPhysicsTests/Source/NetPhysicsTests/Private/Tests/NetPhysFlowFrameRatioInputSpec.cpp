// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, inputs: what an owner that steps slower than the server builds and sends, and what the server applies of it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioInputSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The fixture with both clients at Ratio and a pawn the owner controls, at rest on a floor; an invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpPawn(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const UE::NetPhysics::Tests::FNetPhysPawnParams& Params, int32 OwnerRatio, int32 ObserverRatio);
	/** Ticks NumEngineFrames frames, feeding the owner's drive a move that no two ticks of the owner in a row have alike, too weak to beat the floor's friction, so the pawn stays where it is and no step length shows in its motion. */
	void TickWithMovePerOwnerTick(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumEngineFrames);
	/** Holds the inputs the server applied on [FromServerFrame, ToServerFrame] against the input the owner built for the local frame that covers each of them. */
	FNetPhysInputComparison CompareWithCoveringInputs(const TArray<FNetPhysPawnCallbackRow>& ServerRows, const TArray<FNetPhysPawnCallbackRow>& OwnerRows, int32 FromServerFrame, int32 ToServerFrame) const;
	/** Forward rows of one kind in the frame range that are not on the first server frame of their local frame in that world. */
	int32 CountRowsOffLocalFrameStart(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame) const;

	void RunRoleMatrix(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, ENetPhysPawnModel Model);
	void RunNoLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio);
	/** bJudgeRecords: the slots and records of the owner's message are judged (.1); bJudgeArrival: whether the server applies the owner's inputs (.2). */
	void RunRecordsPerMessage(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 RedundantInputs, int32 ExpectedRecords, const TCHAR* Expectation, bool bJudgeRecords = true, bool bJudgeArrival = true);
	/** True for the length of a case whose slower clients tick on every engine frame and step on every Ratio-th tick, with the fixture's lag: a client whose frame rate is above its physics rate sends within a server frame of its step. */
	bool bClientsTickAtServerRate = false;
	/** FRT-05b: the owner's tick offset moves by one server frame, to the other parity, while its inputs are on their way. */
	void RunOffsetChangeWithInputsInFlight(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-17 and b: the owner's messages are lost until the count is at its cap, then none until it is back at its minimum. ServerStepsPerSecond 0 leaves the fixture's rate and the engine's intervals; otherwise the count goes up every half second and down every two. */
	void RunSustainedLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 ServerStepsPerSecond);
	/** FRT-02e: an owner that has its pawn long before it has its tick offset. */
	void RunNothingSentBeforeOffset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioInputSpec)

void FNetPhysFlowFrameRatioInputSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		/** No separate control: the three roles are each other's, and every row of the matrix can fail on its own. */
		Case(TEXT("FRT-10 The callback-by-role matrix at ratio 2, legacy"), [this, Context]()
		{
			RunRoleMatrix(Context, TEXT("FRT-10"), ENetPhysPawnModel::Legacy);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-10p The callback-by-role matrix at ratio 2, payload"), [this, Context]()
		{
			RunRoleMatrix(Context, TEXT("FRT-10p"), ENetPhysPawnModel::Payload);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-11 No loss at ratio 2"), [this, Context]()
		{
			RunNoLoss(Context, TEXT("FRT-11"), 2);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-11b No loss at ratio 3"), [this, Context]()
		{
			RunNoLoss(Context, TEXT("FRT-11b"), 3);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-12 Records per input message at ratio 2, 3 inputs per message"), [this, Context]()
		{
			RunRecordsPerMessage(Context, TEXT("FRT-12"), 2, 2, 6, TEXT("one copy per server frame of the newest 3 local frames"));
		}, ENetPhysHostCapability::Pawn);

		/** Characterization: the count at ratio 1, which the cases at a higher ratio are held against. */
		Case(TEXT("FRT-12a Records per input message at ratio 1, 3 inputs per message"), [this, Context]()
		{
			RunRecordsPerMessage(Context, TEXT("FRT-12a"), 1, 2, 3, TEXT("the newest 3 frames"));
		}, ENetPhysHostCapability::Pawn);

		/** Characterization: the engine sends as many local frames as fit under the 15 records one message carries. */
		Case(TEXT("FRT-12b Records per input message at ratio 2, 13 inputs per message"), [this, Context]()
		{
			RunRecordsPerMessage(Context, TEXT("FRT-12b"), 2, 12, 14, TEXT("the 7 local frames that fit in one message"));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-12c Records per input message at ratio 4, 13 inputs per message"), [this, Context]()
		{
			RunRecordsPerMessage(Context, TEXT("FRT-12c"), 4, 12, 12, TEXT("the 3 local frames that fit in one message"));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-12d Records per input message at ratio 15, 13 inputs per message"), [this, Context]()
		{
			RunRecordsPerMessage(Context, TEXT("FRT-12d"), 15, 12, 15, TEXT("the one local frame that fits in one message"), /*bJudgeRecords*/ true, /*bJudgeArrival*/ false);
		}, ENetPhysHostCapability::Pawn);

		/** A client that steps twice a second still ticks and sends at its frame rate: its packets are held the fixture's lag, not one of its steps. */
		Case(TEXT("FRT-12da The inputs of an owner at ratio 15 that ticks at the server's frame rate reach the server in time"), [this, Context]()
		{
			TGuardValue<bool> PacingGuard(bClientsTickAtServerRate, true);
			RunRecordsPerMessage(Context, TEXT("FRT-12da"), 15, 12, 15, TEXT("the one local frame that fits in one message"), /*bJudgeRecords*/ false, /*bJudgeArrival*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-17b Sustained loss of input messages at ratio 2 at 120 server steps a second"), [this, Context]()
		{
			RunSustainedLoss(Context, TEXT("FRT-17b"), 120);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-05b The owner's tick offset moves to the other parity while its inputs are in flight"), [this, Context]()
		{
			RunOffsetChangeWithInputsInFlight(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-17 Sustained loss of input messages at ratio 2 with the dynamic input count on"), [this, Context]()
		{
			RunSustainedLoss(Context, TEXT("FRT-17"), 0);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-02e An owner at ratio 2 sends no input before it has its tick offset"), [this, Context]()
		{
			RunNothingSentBeforeOffset(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysFlowFrameRatioInputSpec::SetUpPawn(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const UE::NetPhysics::Tests::FNetPhysPawnParams& Params, int32 OwnerRatio, int32 ObserverRatio)
{
	using namespace UE::NetPhysics::Tests;

	if (!FrameRatioRows::SetUp(*this, Options, OwnerRatio, ObserverRatio))
	{
		return FNetPhysBodyId();
	}
	for (int32 ClientIndex = 0; bClientsTickAtServerRate && ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		if (Fixture.GetWorldFrameRatio(WorldIndex) > 1)
		{
			Fixture.SetFrameSeconds(WorldIndex, Fixture.GetStepSeconds());
			Fixture.SetTickCadence(WorldIndex, 1, 1);
			Fixture.SetLagFrames(WorldIndex, Fixture.GetLagFrames());
		}
	}
	return NpcRows::SpawnPawnAndWait(*this, Params);
}

void FNetPhysFlowFrameRatioInputSpec::TickWithMovePerOwnerTick(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumEngineFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 Ratio = Fixture.GetWorldFrameRatio(OwnerWorld);
	for (int32 Index = 0; Index < NumEngineFrames; ++Index)
	{
		Fixture.GetHost().SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
	}
}

FNetPhysInputComparison FNetPhysFlowFrameRatioInputSpec::CompareWithCoveringInputs(const TArray<FNetPhysPawnCallbackRow>& ServerRows, const TArray<FNetPhysPawnCallbackRow>& OwnerRows, int32 FromServerFrame, int32 ToServerFrame) const
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** By the first server frame of the local frame the owner built the input in. */
	TMap<int32, float> OwnerValueByFrame;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim)
		{
			OwnerValueByFrame.Add(Fixture.LocalToServerFrame(OwnerWorld, Row.LocalFrame), Row.Value);
		}
	}

	FNetPhysInputComparison Comparison;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput || Row.bIsResim || Row.ServerFrame < FromServerFrame || Row.ServerFrame > ToServerFrame)
		{
			continue;
		}
		++Comparison.NumServerFrames;
		Comparison.NumNotReceived += (Row.Flags & NpcFlow::ReceivedFlag) == 0 ? 1 : 0;
		const int32 CoveringFrame = Fixture.LocalToServerFrame(OwnerWorld, Fixture.ServerToLocalFrame(OwnerWorld, Row.ServerFrame));
		const float* OwnerValue = OwnerValueByFrame.Find(CoveringFrame);
		if (OwnerValue == nullptr)
		{
			++Comparison.NumWithoutOwnerInput;
		}
		else if (*OwnerValue == Row.Value)
		{
			++Comparison.NumEqual;
		}
		else
		{
			++Comparison.NumDifferent;
			Comparison.FirstDifferentServerFrame = Comparison.FirstDifferentServerFrame == INDEX_NONE ? Row.ServerFrame : Comparison.FirstDifferentServerFrame;
		}
	}
	return Comparison;
}

int32 FNetPhysFlowFrameRatioInputSpec::CountRowsOffLocalFrameStart(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame) const
{
	int32 NumRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (!Row.bIsResim && Row.ServerFrame >= FromServerFrame && Row.ServerFrame <= ToServerFrame)
		{
			NumRows += Row.ServerFrame != Fixture.LocalToServerFrame(WorldIndex, Row.LocalFrame) ? 1 : 0;
		}
	}
	return NumRows;
}

void FNetPhysFlowFrameRatioInputSpec::RunRoleMatrix(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;
	using namespace UE::NetPhysics::Tests::NpcRows;

	const int32 Ratio = 2;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context), Params, Ratio, Ratio);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Fixture.TickPhysicsFrames(30);

	/** The owner's next step is the first it builds the held input for; two local frames later every row is of the held input. The move is too weak to beat the floor's friction: a pawn that accelerates leaves the server's by the step length alone. */
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 2 * Ratio;
	const float HeldMove = 0.2f;
	Host.SetPawnMoveInput(Pawn, FVector2D(HeldMove, 0.0));
	Fixture.TickPhysicsFrames(30);

	/** Three local frames back: inside the frames the owner leads the server by, so no step after the first has a state of the server's to apply, as in the matrix at ratio 1. */
	const int32 ResimDepth = 3;
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 NumOwnerHooksBefore = Host.GetPawnNumFirstResimSteps(Pawn, OwnerWorld);
	const int32 RequestFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, ResimDepth);
	Fixture.TickPhysicsFrames(30);

	/** The server trails the owner, so the frames every world has simulated end at the server's last; the range holds whole local frames of the owner. */
	const int32 NumLocalFrames = (Fixture.GetUpcomingServerFrame(ServerWorld) - FromFrame) / Ratio;
	const int32 NumFrames = NumLocalFrames * Ratio;
	const int32 ToFrame = FromFrame + NumFrames - 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	LogValue(TEXT("FramesJudged"), NumFrames);
	LogValue(TEXT("OwnerOffsetRemainder"), GetOffsetRemainder(Fixture, OwnerClient));
	LogValue(TEXT("ObserverOffsetRemainder"), GetOffsetRemainder(Fixture, ObserverClient));

	const int32 ServerApplyInputs = Count(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
	const int32 ServerOtherValues = CountOtherValue(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, HeldMove, FromFrame, ToFrame);
	const int32 ServerSimulates = Count(ServerRows, ENetPhysPawnCallback::Simulate, EStep::Forward, FromFrame, ToFrame);
	const int32 ServerBuildStates = Count(ServerRows, ENetPhysPawnCallback::BuildState, EStep::Forward, FromFrame, ToFrame);
	const int32 ServerBuildInputs = Count(ServerRows, ENetPhysPawnCallback::BuildInput, EStep::Any);
	const int32 ServerApplyStates = Count(ServerRows, ENetPhysPawnCallback::ApplyState, EStep::Any);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumFrames > 0 && ServerApplyInputs == NumFrames && ServerOtherValues == 0 && ServerSimulates == NumFrames && ServerBuildStates == NumFrames && ServerBuildInputs == 0 && ServerApplyStates == 0,
		FString::Printf(TEXT("server, %d server frames: %d inputs applied (%d not the owner's value), %d simulated, %d states built, expected one each per server frame; %d inputs built and %d states applied, expected none"),
			NumFrames, ServerApplyInputs, ServerOtherValues, ServerSimulates, ServerBuildStates, ServerBuildInputs, ServerApplyStates));

	const int32 OwnerBuildInputs = Count(OwnerRows, ENetPhysPawnCallback::BuildInput, EStep::Forward, FromFrame, ToFrame);
	const int32 OwnerSimulates = Count(OwnerRows, ENetPhysPawnCallback::Simulate, EStep::Forward, FromFrame, ToFrame);
	const int32 OwnerForwardApplyInputs = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	const int32 OwnerForwardApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Forward);
	const int32 OwnerBuildStates = Count(OwnerRows, ENetPhysPawnCallback::BuildState, EStep::Any);
	LogValue(TEXT("OwnerBuildStates"), OwnerBuildStates);
	Check(*FString::Printf(TEXT("%s.2"), Id), OwnerBuildInputs == NumLocalFrames && OwnerSimulates == NumLocalFrames && OwnerForwardApplyInputs == 0 && OwnerForwardApplyStates == 0 && OwnerBuildStates == 0,
		FString::Printf(TEXT("owner, forward, %d local frames: %d inputs built and %d simulated, expected one each per local frame; %d inputs applied and %d states applied outside a resimulation, and %d states built without the compare-state flag, expected none"),
			NumLocalFrames, OwnerBuildInputs, OwnerSimulates, OwnerForwardApplyInputs, OwnerForwardApplyStates, OwnerBuildStates));

	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumOwnerHooks = Host.GetPawnNumFirstResimSteps(Pawn, OwnerWorld) - NumOwnerHooksBefore;
	const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(OwnerWorld, NumOwnerResimsBefore);
	const int32 OwnerResimSimulates = Count(OwnerRows, ENetPhysPawnCallback::Simulate, EStep::Resim);
	const int32 OwnerResimApplyInputs = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Resim);
	const int32 OwnerResimBuildInputs = Count(OwnerRows, ENetPhysPawnCallback::BuildInput, EStep::Resim);
	const int32 OwnerResimApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Resim);
	const int32 OwnerFirstStepApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Resim, Resim.StartServerFrame, Resim.StartServerFrame);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("OwnerResimSteps"), Resim.NumSteps);
	LogValue(TEXT("OwnerResimStartBeforeRequestLocalFrames"), (RequestFrame - Resim.StartServerFrame) / Ratio);
	/** The engine starts from the frame asked for or from the nearest frame before it that it can start from, and runs to the owner's newest frame, which is one or two steps past the one the request was made before. */
	Check(*FString::Printf(TEXT("%s.3"), Id), NumOwnerResims == 1 && NumOwnerHooks == 1 && Resim.NumSteps >= ResimDepth && Resim.NumSteps <= ResimDepth + 2 && OwnerResimSimulates == Resim.NumSteps
			&& OwnerResimApplyInputs == Resim.NumSteps && OwnerResimBuildInputs == 0 && OwnerResimApplyStates == 1 && OwnerFirstStepApplyStates == 1,
		FString::Printf(TEXT("owner, resimulation: %d resimulations and %d first-step hooks, expected one each; %d steps for a depth of %d local frames (the depth to two more expected); %d simulated and %d inputs applied, expected one each per step; %d inputs built, expected none; %d states applied, %d of them on the first step, expected one on the first step"),
			NumOwnerResims, NumOwnerHooks, Resim.NumSteps, ResimDepth, OwnerResimSimulates, OwnerResimApplyInputs, OwnerResimBuildInputs, OwnerResimApplyStates, OwnerFirstStepApplyStates));

	const int32 ObserverApplyInputs = Count(ObserverRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
	const int32 ObserverSimulates = Count(ObserverRows, ENetPhysPawnCallback::Simulate, EStep::Forward, FromFrame, ToFrame);
	const int32 ObserverBuildInputs = Count(ObserverRows, ENetPhysPawnCallback::BuildInput, EStep::Any);
	const int32 ObserverForwardApplyStates = Count(ObserverRows, ENetPhysPawnCallback::ApplyState, EStep::Forward);
	const int32 ObserverBuildStates = Count(ObserverRows, ENetPhysPawnCallback::BuildState, EStep::Any);
	LogValue(TEXT("ObserverInputsApplied"), ObserverApplyInputs);
	LogValue(TEXT("ObserverResims"), Fixture.GetRecorder().NumResims(ObserverWorld));
	Check(*FString::Printf(TEXT("%s.4"), Id), ObserverApplyInputs > 0 && ObserverSimulates == NumLocalFrames && ObserverBuildInputs == 0 && ObserverForwardApplyStates == 0 && ObserverBuildStates == 0,
		FString::Printf(TEXT("observer, %d server frames: %d inputs applied, expected some; %d simulated, expected one per local frame, %d; %d inputs built, %d states applied outside a resimulation and %d states built, expected none"),
			NumFrames, ObserverApplyInputs, ObserverSimulates, NumLocalFrames, ObserverBuildInputs, ObserverForwardApplyStates, ObserverBuildStates));

	const int32 NumRepeated = CountRepeated(ServerRows) + CountRepeated(OwnerRows) + CountRepeated(ObserverRows);
	Check(*FString::Printf(TEXT("%s.5"), Id), NumRepeated == 0, FString::Printf(TEXT("%d rows repeat a callback of the same step and pass (server %d, owner %d, observer %d), expected none"), NumRepeated, CountRepeated(ServerRows), CountRepeated(OwnerRows), CountRepeated(ObserverRows)));

	const int32 NumOutOfOrder = CountOutOfOrder(ServerRows) + CountOutOfOrder(OwnerRows) + CountOutOfOrder(ObserverRows);
	Check(*FString::Printf(TEXT("%s.6"), Id), NumOutOfOrder == 0, FString::Printf(TEXT("%d rows are out of the order validation, state, input, consumer, build input, simulate, build state within their step (server %d, owner %d, observer %d)"), NumOutOfOrder, CountOutOfOrder(ServerRows), CountOutOfOrder(OwnerRows), CountOutOfOrder(ObserverRows)));

	/** The frames: a client's callbacks run on the first server frame of their local frame, and an input is stamped with the server frame of the row it is built or applied on. */
	const int32 NumOwnerRowsOffStart = CountRowsOffLocalFrameStart(OwnerRows, OwnerWorld, FromFrame, ToFrame);
	const int32 NumObserverRowsOffStart = CountRowsOffLocalFrameStart(ObserverRows, ObserverWorld, FromFrame, ToFrame);
	int32 NumOwnerInputsStampedElsewhere = 0;
	int32 NumServerInputsStampedElsewhere = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		NumOwnerInputsStampedElsewhere += (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame && Row.DataServerFrame != Row.ServerFrame) ? 1 : 0;
	}
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		NumServerInputsStampedElsewhere += (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame && Row.DataServerFrame != Row.ServerFrame) ? 1 : 0;
	}
	Check(*FString::Printf(TEXT("%s.7"), Id), NumOwnerRowsOffStart == 0 && NumObserverRowsOffStart == 0 && NumOwnerInputsStampedElsewhere == 0 && NumServerInputsStampedElsewhere == 0,
		FString::Printf(TEXT("%d owner rows and %d observer rows are not on the first server frame of their local frame; %d inputs the owner built and %d inputs the server applied are stamped with another server frame than the row's; expected none of each"),
			NumOwnerRowsOffStart, NumObserverRowsOffStart, NumOwnerInputsStampedElsewhere, NumServerInputsStampedElsewhere));

	AddToHash(RecorderHash, ServerRows, FromFrame);
	AddToHash(RecorderHash, OwnerRows, FromFrame);
	AddToHash(RecorderHash, ObserverRows, FromFrame);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, FromFrame);
}

void FNetPhysFlowFrameRatioInputSpec::RunNoLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context), Params, Ratio, Ratio);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickWithMovePerOwnerTick(Pawn, 60);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	TickWithMovePerOwnerTick(Pawn, 150);

	/** Whole local frames of the owner that the server has simulated too. */
	const int32 NumLocalFrames = (Fixture.GetUpcomingServerFrame(ServerWorld) - FromFrame) / Ratio;
	const int32 NumFrames = NumLocalFrames * Ratio;
	const int32 ToFrame = FromFrame + NumFrames - 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const FNetPhysInputComparison Comparison = CompareWithCoveringInputs(ServerRows, OwnerRows, FromFrame, ToFrame);
	LogValue(TEXT("ServerFrames"), Comparison.NumServerFrames);
	LogValue(TEXT("Equal"), Comparison.NumEqual);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumFrames >= 100 && Comparison.NumServerFrames == NumFrames && Comparison.NumEqual == NumFrames,
		FString::Printf(TEXT("server frames %d to %d: %s; expected the input the owner built for the local frame that covers the server frame on every one of the %d frames"), FromFrame, ToFrame, *NpcRows::DescribeInputs(Comparison), NumFrames));

	const int32 NumAltered = NpcFlow::CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame, NpcFlow::AlteredFlag, 0);
	LogValue(TEXT("Altered"), NumAltered);
	LogValue(TEXT("NotReceived"), Comparison.NumNotReceived);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumAltered == 0 && Comparison.NumNotReceived == 0,
		FString::Printf(TEXT("of the inputs the server applied on frames %d to %d, %d carry the altered flag and %d lack the received flag; expected none: nothing was lost, so nothing is extrapolated"), FromFrame, ToFrame, NumAltered, Comparison.NumNotReceived));

	const int32 NumFramesWithoutOneApply = NpcRows::CountFramesWithoutExactlyOne(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame);
	const int32 NumOwnerBuilds = NpcRows::Count(OwnerRows, ENetPhysPawnCallback::BuildInput, NpcRows::EStep::Forward, FromFrame, ToFrame);
	const int32 NumOwnerRowsOffStart = CountRowsOffLocalFrameStart(OwnerRows, OwnerWorld, FromFrame, ToFrame);
	Check(*FString::Printf(TEXT("%s.3"), Id), NumFramesWithoutOneApply == 0 && NumOwnerBuilds == NumLocalFrames && NumOwnerRowsOffStart == 0,
		FString::Printf(TEXT("%d of %d server frames have no input applied on the server or more than one; the owner built %d inputs in %d local frames, %d of its rows not on the first server frame of their local frame; expected one applied per server frame and one built per local frame"),
			NumFramesWithoutOneApply, NumFrames, NumOwnerBuilds, NumLocalFrames, NumOwnerRowsOffStart));

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumAltered);
	RecorderHash.Add(NumFramesWithoutOneApply);
	RecorderHash.Add(NumOwnerBuilds);
}

void FNetPhysFlowFrameRatioInputSpec::RunRecordsPerMessage(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 RedundantInputs, int32 ExpectedRecords, const TCHAR* Expectation, bool bJudgeRecords, bool bJudgeArrival)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** The count the owner sends is fixed: the server does not raise it for a hole. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.Enabled"), TEXT("0") });
	Options.CVars.Add({ TEXT("np2.Resim.RedundantInputs"), FString::FromInt(RedundantInputs) });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = SetUpPawn(Options, Params, Ratio, Ratio);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickWithMovePerOwnerTick(Pawn, FMath::Max(90, 12 * Ratio));

	const int32 InputsPerMessage = Host.GetPawnTransportStatus(Pawn, OwnerWorld).InputsToNetworkOwner;
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), InputsPerMessage == RedundantInputs + 1, FString::Printf(TEXT("the owner is told to send %d inputs per message, the case needs %d"), InputsPerMessage, RedundantInputs + 1)))
	{
		return;
	}

	/** What the owner's last input call to the server carried: the slots of the message, and the records written into them. */
	const int32 NumSlots = Host.GetPawnChannelSize(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs);
	const TArray<FNetPhysChannelEntry> Entries = Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs);
	int32 MinFrame = MAX_int32;
	int32 MaxFrame = MIN_int32;
	for (const FNetPhysChannelEntry& Entry : Entries)
	{
		MinFrame = FMath::Min(MinFrame, Entry.ServerFrame);
		MaxFrame = FMath::Max(MaxFrame, Entry.ServerFrame);
	}
	const int32 NumServerFramesSpanned = Entries.Num() > 0 ? MaxFrame - MinFrame + 1 : 0;
	LogValue(TEXT("InputsPerMessage"), InputsPerMessage);
	LogValue(TEXT("MessageSlots"), NumSlots);
	LogValue(TEXT("MessageRecords"), Entries.Num());
	LogValue(TEXT("ServerFramesSpanned"), NumServerFramesSpanned);
	if (bJudgeRecords)
	{
		Check(*FString::Printf(TEXT("%s.1"), Id), NumSlots == ExpectedRecords && Entries.Num() == ExpectedRecords && NumServerFramesSpanned == ExpectedRecords,
			FString::Printf(TEXT("at ratio %d with %d inputs per message the owner's input message has %d slots and %d records over %d server frames; expected %d of each: %s"),
				Ratio, InputsPerMessage, NumSlots, Entries.Num(), NumServerFramesSpanned, ExpectedRecords, Expectation));
	}

	/** The inputs still arrive: what is judged above is how many records carry them. */
	int32 NumFramesJudged = 20;
	if (bClientsTickAtServerRate)
	{
		/** The server's answer to late inputs reaches an owner that steps once in Ratio ticks once per step: the arrival is judged after 40 more steps, over 4 of them. */
		NumFramesJudged = 4 * Ratio;
		const int32 EarlyToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
		const FNetPhysInputComparison Early = CompareWithCoveringInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), EarlyToFrame - NumFramesJudged + 1, EarlyToFrame);
		LogValue(TEXT("ServerFramesWithoutAReceivedInputBefore"), Early.NumNotReceived);
		LogValue(TEXT("OwnerTickOffsetBefore"), Fixture.GetTickOffset(OwnerWorld));
		TickWithMovePerOwnerTick(Pawn, 40 * Ratio);
		LogValue(TEXT("OwnerTickOffsetAfter"), Fixture.GetTickOffset(OwnerWorld));
	}
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const FNetPhysInputComparison Comparison = CompareWithCoveringInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), ToFrame - NumFramesJudged + 1, ToFrame);
	LogValue(TEXT("ServerFramesWithTheOwnersInput"), Comparison.NumEqual);
	LogValue(TEXT("ServerFramesWithoutAReceivedInput"), Comparison.NumNotReceived);
	if (bJudgeArrival)
	{
		Check(*FString::Printf(TEXT("%s.2"), Id), Comparison.NumServerFrames == NumFramesJudged && Comparison.NumEqual == NumFramesJudged, FString::Printf(TEXT("on its last %d frames %s; expected the owner's input on each"), NumFramesJudged, *NpcRows::DescribeInputs(Comparison)));
	}

	RecorderHash.Add(NumSlots);
	RecorderHash.Add(Entries.Num());
	RecorderHash.Add(NumServerFramesSpanned);
	NpcRows::AddToHash(RecorderHash, Comparison);
}

void FNetPhysFlowFrameRatioInputSpec::RunNothingSentBeforeOffset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	constexpr int32 Ratio = 2;
	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	/** The owner's question about its tick offset is held 20 of its ticks, the server's pawn comes at the server's lag: the owner drives the pawn long before it can name a server frame. */
	constexpr int32 OwnerLagTicks = 20;
	Fixture.SetLagFrames(OwnerWorld, OwnerLagTicks);
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);

	int32 NumOwnerTicksWithPawn = 0;
	int32 NumRecordsBeforeOffset = 0;
	int32 NumBuildsBeforeOffset = 0;
	const int32 MaxFrames = 6 * OwnerLagTicks * Ratio;
	int32 NumFrames = 0;
	while (NumFrames < MaxFrames && !Fixture.IsTickOffsetAssigned(OwnerClient))
	{
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
		++NumFrames;
		if (!Fixture.IsTickOffsetAssigned(OwnerClient))
		{
			NumBuildsBeforeOffset = 0;
			for (const FNetPhysPawnCallbackRow& Row : Host.GetPawnCallbackRows(Pawn, OwnerWorld))
			{
				NumBuildsBeforeOffset += (Row.Kind == ENetPhysPawnCallback::BuildInput) ? 1 : 0;
			}
			NumOwnerTicksWithPawn += (NumBuildsBeforeOffset > 0) ? 1 : 0;
			NumRecordsBeforeOffset = FMath::Max(NumRecordsBeforeOffset, Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs).Num());
		}
	}
	LogValue(TEXT("FramesUntilOffset"), NumFrames);
	LogValue(TEXT("InputsBuiltBeforeOffset"), NumBuildsBeforeOffset);
	LogValue(TEXT("RecordsSentBeforeOffset"), NumRecordsBeforeOffset);
	if (!Check(TEXT("FRT-02e.Script"), Fixture.IsTickOffsetAssigned(OwnerClient) && NumBuildsBeforeOffset >= 4,
		FString::Printf(TEXT("the owner built %d inputs for its pawn before it got its tick offset, %d engine frames after the first tick; the case needs 4 or more"), NumBuildsBeforeOffset, NumFrames)))
	{
		return;
	}
	Check(TEXT("FRT-02e.1"), NumRecordsBeforeOffset == 0, FString::Printf(TEXT("before it had its tick offset the owner's input message to the server held up to %d records; expected none: without the offset its frames name no server frame"), NumRecordsBeforeOffset));

	/** With the offset the inputs flow: the server applies what the owner built for the covering local frame. */
	TickWithMovePerOwnerTick(Pawn, 120);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const FNetPhysInputComparison Comparison = CompareWithCoveringInputs(Host.GetPawnCallbackRows(Pawn, ServerWorld), Host.GetPawnCallbackRows(Pawn, OwnerWorld), ToFrame - 19, ToFrame);
	Check(TEXT("FRT-02e.2"), Comparison.NumServerFrames == 20 && Comparison.NumEqual == 20, FString::Printf(TEXT("once the owner has its offset, on the server's last 20 frames %s; expected the owner's input on each"), *NpcRows::DescribeInputs(Comparison)));

	RecorderHash.Add(NumRecordsBeforeOffset);
	NpcRows::AddToHash(RecorderHash, Comparison);
}

void FNetPhysFlowFrameRatioInputSpec::RunSustainedLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 ServerStepsPerSecond)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	constexpr int32 Ratio = 2;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	float IncreaseSeconds = 2.0f;
	float DecreaseSeconds = 10.0f;
	if (ServerStepsPerSecond > 0)
	{
		Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / static_cast<float>(ServerStepsPerSecond);
		IncreaseSeconds = 0.5f;
		DecreaseSeconds = 2.0f;
		Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.IncreaseTimeInterval"), TEXT("0.5") });
		Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.DecreaseTimeInterval"), TEXT("2.0") });
	}
	const FNetPhysBodyId Pawn = SetUpPawn(Options, Params, Ratio, Ratio);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** np2.Resim.DynamicInputReplicationScaling: at least 2 inputs, at most a tenth of a second of the server's steps and never more than the 15 one message carries, one more per increase interval with holes (2 s unless the case set it), one fewer per decrease interval without (10 s). */
	const float StepSeconds = Fixture.GetStepSeconds();
	const int32 MinInputs = 2;
	const int32 MaxInputs = FMath::Min(15, FMath::CeilToInt32(0.1f / StepSeconds));
	const int32 IncreaseFrames = FMath::CeilToInt32(IncreaseSeconds / StepSeconds);
	const int32 DecreaseFrames = FMath::CeilToInt32(DecreaseSeconds / StepSeconds);
	LogValue(TEXT("CountAtStart"), Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner);

	/** No loss: the count comes down to its minimum, one fewer per decrease interval. */
	int32 NumFramesToMinimum = 0;
	while (NumFramesToMinimum < DecreaseFrames * (MaxInputs - MinInputs) + 150 && Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner != MinInputs)
	{
		TickWithMovePerOwnerTick(Pawn, 1);
		++NumFramesToMinimum;
	}
	LogValue(TEXT("FramesToMinimum"), NumFramesToMinimum);
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner == MinInputs && MaxInputs > MinInputs,
		FString::Printf(TEXT("without loss the server asks the owner for %d inputs per message after %d frames; the case needs the minimum of %d, below the cap of %d"), Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner, NumFramesToMinimum, MinInputs, MaxInputs)))
	{
		return;
	}

	/** Sustained loss: five of every ten ticks of the owner send nothing that arrives, until the count is at its cap; when that loss leaves the server no frame without an input, eight of every ten. */
	int32 NumFramesToCap = 0;
	int32 HighestCount = MinInputs;
	int32 MaxRecords = 0;
	int32 NumHoles[2] = { 0, 0 };
	int32 NumLostTicksUsed = 5;
	for (int32 PatternIndex = 0; PatternIndex < 2 && Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner < MaxInputs; ++PatternIndex)
	{
		if (PatternIndex == 1 && NumHoles[0] > 0)
		{
			break;
		}
		NumLostTicksUsed = PatternIndex == 0 ? 5 : 8;
		NumFramesToCap = 0;
		const int32 LossStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 2 * Ratio;
		while (NumFramesToCap < IncreaseFrames * (MaxInputs - MinInputs) + 120 && Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner < MaxInputs)
		{
			Fixture.SetDropPackets(OwnerWorld, true);
			TickWithMovePerOwnerTick(Pawn, NumLostTicksUsed * Ratio);
			Fixture.SetDropPackets(OwnerWorld, false);
			TickWithMovePerOwnerTick(Pawn, (10 - NumLostTicksUsed) * Ratio);
			NumFramesToCap += 10 * Ratio;
			HighestCount = FMath::Max(HighestCount, Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner);
			MaxRecords = FMath::Max(MaxRecords, Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs).Num());
		}
		for (const FNetPhysPawnCallbackRow& Row : Host.GetPawnCallbackRows(Pawn, ServerWorld))
		{
			NumHoles[PatternIndex] += (!Row.bIsResim && Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.ServerFrame >= LossStartFrame && (Row.Flags & NpcFlow::ReceivedFlag) == 0) ? 1 : 0;
		}
	}
	LogValue(TEXT("ServerFramesWithoutAReceivedInput.FiveOfTenLost"), NumHoles[0]);
	LogValue(TEXT("ServerFramesWithoutAReceivedInput.EightOfTenLost"), NumHoles[1]);
	LogValue(TEXT("LostTicksOfTenAtTheEnd"), NumLostTicksUsed);
	const int32 CountAfterLoss = Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner;
	TickWithMovePerOwnerTick(Pawn, 10 * Ratio);
	const int32 OwnerCountAfterLoss = Host.GetPawnTransportStatus(Pawn, OwnerWorld).InputsToNetworkOwner;
	MaxRecords = FMath::Max(MaxRecords, Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs).Num());
	LogValue(TEXT("Cap"), MaxInputs);
	LogValue(TEXT("FramesToCap"), NumFramesToCap);
	LogValue(TEXT("HighestCount"), HighestCount);
	LogValue(TEXT("OwnerCountAfterLoss"), OwnerCountAfterLoss);
	LogValue(TEXT("MaxRecordsPerMessage"), MaxRecords);
	if (ServerStepsPerSecond > 0)
	{
		/** With a cap above what the loss needs the count stops where the copies of a message cover the lost ones: judged is that it climbs while inputs are missing and stays under the cap. */
		Check(*FString::Printf(TEXT("%s.1"), Id), NumHoles[0] + NumHoles[1] > 0 && HighestCount > MinInputs && HighestCount <= MaxInputs && OwnerCountAfterLoss >= MinInputs && OwnerCountAfterLoss <= HighestCount,
			FString::Printf(TEXT("with %d of every ten of the owner's ticks lost the server stepped %d frames without a received input and asked the owner at ratio %d for up to %d inputs per message in %d frames of that loss (%d at the end, the owner holds %d); expected frames without an input, a count above the minimum of %d and no higher than the cap of %d"),
				NumLostTicksUsed, NumHoles[0] + NumHoles[1], Ratio, HighestCount, NumFramesToCap, CountAfterLoss, OwnerCountAfterLoss, MinInputs, MaxInputs));
	}
	else
	{
		Check(*FString::Printf(TEXT("%s.1"), Id), NumHoles[0] + NumHoles[1] > 0 && CountAfterLoss == MaxInputs && HighestCount == MaxInputs && OwnerCountAfterLoss == CountAfterLoss,
			FString::Printf(TEXT("with %d of every ten of the owner's ticks lost the server stepped %d frames without a received input (%d while 5 of ten were lost), and asks the owner at ratio %d for %d inputs per message after %d frames of that loss, %d at most, and the owner holds %d; expected frames without an input, the count to climb to the cap of %d, no further, and the owner to hold the server's"),
				NumLostTicksUsed, NumHoles[0] + NumHoles[1], NumHoles[0], Ratio, CountAfterLoss, NumFramesToCap, HighestCount, OwnerCountAfterLoss, MaxInputs));
	}
	/** A message has 15 slots: the copies of 7 local frames at ratio 2. */
	Check(*FString::Printf(TEXT("%s.2"), Id), MaxRecords > 0 && MaxRecords <= 7 * Ratio, FString::Printf(TEXT("at the cap the owner's input message held up to %d records; expected no more than the copies of 7 local frames, %d"), MaxRecords, 7 * Ratio));

	/** No loss again: the count returns to its minimum, one fewer per decrease interval. */
	int32 NumFramesToReturn = 0;
	const int32 MaxFramesToReturn = DecreaseFrames * (MaxInputs - MinInputs) + 150;
	while (NumFramesToReturn < MaxFramesToReturn && Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner != MinInputs)
	{
		TickWithMovePerOwnerTick(Pawn, 1);
		++NumFramesToReturn;
	}
	LogValue(TEXT("FramesToReturn"), NumFramesToReturn);
	Check(*FString::Printf(TEXT("%s.3"), Id), Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner == MinInputs,
		FString::Printf(TEXT("without loss again the server asks for %d inputs per message after %d frames; expected the minimum of %d within %d frames"), Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner, NumFramesToReturn, MinInputs, MaxFramesToReturn));
	RecorderHash.Add(HighestCount);
	RecorderHash.Add(MaxRecords);
	RecorderHash.Add(NumFramesToCap);
}

void FNetPhysFlowFrameRatioInputSpec::RunOffsetChangeWithInputsInFlight(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	constexpr int32 Ratio = 2;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context), Params, Ratio, Ratio);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickWithMovePerOwnerTick(Pawn, 90);
	const int32 RemainderBefore = GetOffsetRemainder(Fixture, OwnerClient);
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);

	/** One server frame on, as code of the owner's machine; the claim keeps the stock handshake from moving the offset back. */
	APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	const float OwnerSeconds = Fixture.GetClientWorld(OwnerClient)->GetTimeSeconds();
	Fixture.RunAsWorld(OwnerWorld, [OwnerController, OwnerSeconds]()
	{
		OwnerController->SetNetworkPhysicsTickOffsetExternallyDriven(true);
		OwnerController->SetNetworkPhysicsTickOffset(OwnerController->GetNetworkPhysicsTickOffset() + 1, true, OwnerSeconds);
	});
	TickWithMovePerOwnerTick(Pawn, 120);
	const int32 RemainderAfter = GetOffsetRemainder(Fixture, OwnerClient);
	LogValue(TEXT("OffsetRemainderBefore"), RemainderBefore);
	LogValue(TEXT("OffsetRemainderAfter"), RemainderAfter);
	LogValue(TEXT("OwnerResimsAfterChange"), Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore);
	if (!Check(TEXT("FRT-05b.Script"), RemainderAfter != RemainderBefore, FString::Printf(TEXT("the owner's tick offset left %d modulo 2 before the change and leaves %d after it; the case needs the other parity"), RemainderBefore, RemainderAfter)))
	{
		return;
	}

	/** What the owner builds after the change is stamped under the new offset: the server applies it on the server frames the owner's local frame now covers. */
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const FNetPhysInputComparison Comparison = CompareWithCoveringInputs(ServerRows, OwnerRows, ToFrame - 39, ToFrame);
	const int32 NumOwnerRowsOffStart = CountRowsOffLocalFrameStart(OwnerRows, OwnerWorld, ToFrame - 39, ToFrame);
	Check(TEXT("FRT-05b.1"), Comparison.NumServerFrames == 40 && Comparison.NumEqual == 40 && NumOwnerRowsOffStart == 0,
		FString::Printf(TEXT("on its last 40 frames %s, and %d of the owner's rows are not on the first server frame of their local frame under the new offset; expected the owner's input on each frame and none"), *NpcRows::DescribeInputs(Comparison), NumOwnerRowsOffStart));
	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(RemainderAfter - RemainderBefore);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
