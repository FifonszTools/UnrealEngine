// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Tick, the server's input buffer target of a client-controlled network physics component, and who writes it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickBufferSpec, "Flow.Tick", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunBufferTarget(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunBumpOncePerDispatch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bBumpOncePerDispatch);
	void RunServerRelayedActor(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunTwoComponentsOneController(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	/** The limits and rates of the buffer scaling at the fixture's step, from the defaults of its console variables. */
	struct FBufferLimits
	{
		float StepMs = 0.0f;
		float MinMs = 0.0f;
		float MaxMs = 0.0f;
		/** What one step with an empty buffer adds. */
		float BumpMs = 0.0f;
		/** What one step with a low buffer adds. */
		float ScaleUpMs = 0.0f;
	};
	FBufferLimits GetBufferLimits() const;

	/** Float noise of a target that is added to and clamped every step. */
	static constexpr float ToleranceMs = 0.01f;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickBufferSpec)

void FNetPhysFlowTickBufferSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysFlowTickBufferSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString TargetId = FString::Printf(TEXT("TCK-09%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Input buffer target: empty, low, too large, good, %s"), *TargetId, *ModelName), [this, Context, TargetId, Model]()
	{
		RunBufferTarget(Context, TargetId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString BumpId = FString::Printf(TEXT("TCK-09b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Input buffer target: an empty buffer bumps it once per dispatch, %s"), *BumpId, *ModelName), [this, Context, BumpId, Model]()
	{
		RunBumpOncePerDispatch(Context, BumpId, Model, /*bBumpOncePerDispatch*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** The bump charged on every step, as before the once-per-dispatch rule. */
	Control(BumpId, { *FString::Printf(TEXT("%s.1"), *BumpId) }, [this, Context, BumpId, Model]()
	{
		RunBumpOncePerDispatch(Context, BumpId, Model, /*bBumpOncePerDispatch*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString RelayId = FString::Printf(TEXT("TCK-10%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Server-controlled relaying component owned by a player controller, %s"), *RelayId, *ModelName), [this, Context, RelayId, Model]()
	{
		RunServerRelayedActor(Context, RelayId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString TwoId = FString::Printf(TEXT("TCK-11%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Two components resolving to one player controller, %s"), *TwoId, *ModelName), [this, Context, TwoId, Model]()
	{
		RunTwoComponentsOneController(Context, TwoId, Model);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowTickBufferSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

FNetPhysFlowTickBufferSpec::FBufferLimits FNetPhysFlowTickBufferSpec::GetBufferLimits() const
{
	/** np2.Resim.DynamicInputBufferScaling: MinBufferTime 17 ms, MaxBufferTime 90 ms, BumpUpMultiplier 0.2, ScaleUpMultiplier 1. */
	FBufferLimits Limits;
	const float StepSeconds = Fixture.GetStepSeconds();
	Limits.StepMs = StepSeconds * 1000.0f;
	Limits.MinMs = FMath::Max(17.0f, Limits.StepMs);
	Limits.MaxMs = FMath::Max(90.0f, Limits.MinMs + Limits.StepMs * 2.0f);
	Limits.BumpMs = Limits.StepMs * 0.2f;
	Limits.ScaleUpMs = 1.0f * Limits.StepMs * StepSeconds;
	return Limits;
}

void FNetPhysFlowTickBufferSpec::RunBufferTarget(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	const FBufferLimits Limits = GetBufferLimits();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(60);
	const int32 FirstSample = Sampler.Num();

	/** The owner's packets take two frames longer: the buffer runs low. Then sixteen are lost: it runs empty until the target is at its maximum. Then nothing: the client leads by more than it needs, and the target comes down. */
	Fixture.SetLagFrames(OwnerWorld, Fixture.GetLagFrames() + 2);
	Sampler.Tick(40);
	Fixture.SetDropPackets(OwnerWorld, true);
	Sampler.Tick(16);
	Fixture.SetDropPackets(OwnerWorld, false);
	/** The target comes down only once the 30 s average of the buffer is above what counts as good, which takes over 20 s from a buffer of three steps. */
	Sampler.Tick(900);

	/** Per engine frame the server runs one step: what the buffer held on it, and what the target did. */
	int32 NumEmpty = 0;
	int32 NumEmptyWrong = 0;
	int32 NumLow = 0;
	int32 NumLowWrong = 0;
	int32 NumUnchanged = 0;
	int32 NumShrunk = 0;
	int32 NumOther = 0;
	int32 NumOutOfRange = 0;
	int32 NumAtMax = 0;
	float LowestMs = Limits.MaxMs;
	float HighestMs = 0.0f;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const float Previous = Sampler[Index - 1].ServerBufferTargetMs;
		const float Current = Sampler[Index].ServerBufferTargetMs;
		const int32 BufferFrames = Sampler[Index].ServerBufferFrames;
		const float BufferMs = static_cast<float>(BufferFrames) * Limits.StepMs;
		LowestMs = FMath::Min(LowestMs, Current);
		HighestMs = FMath::Max(HighestMs, Current);
		NumOutOfRange += (Current < Limits.MinMs - ToleranceMs || Current > Limits.MaxMs + ToleranceMs) ? 1 : 0;
		NumAtMax += FMath::Abs(Current - Limits.MaxMs) <= ToleranceMs ? 1 : 0;
		if (BufferFrames <= 0)
		{
			++NumEmpty;
			NumEmptyWrong += FMath::Abs(Current - FMath::Min(Previous + Limits.BumpMs, Limits.MaxMs)) <= ToleranceMs ? 0 : 1;
		}
		else if (BufferMs <= Limits.MinMs)
		{
			++NumLow;
			NumLowWrong += FMath::Abs(Current - FMath::Min(Previous + Limits.ScaleUpMs, Limits.MaxMs)) <= ToleranceMs ? 0 : 1;
		}
		else if (FMath::Abs(Current - Previous) <= UE_SMALL_NUMBER)
		{
			++NumUnchanged;
		}
		else if (Current < Previous && BufferMs > Limits.MinMs + Limits.StepMs && (Previous - Current) <= Previous * 0.1f * Fixture.GetStepSeconds() + ToleranceMs)
		{
			/** Too large: the target comes down by at most a tenth of itself per second. */
			++NumShrunk;
		}
		else
		{
			++NumOther;
		}
	}
	LogValue(TEXT("StepsWithEmptyBuffer"), NumEmpty);
	LogValue(TEXT("StepsWithLowBuffer"), NumLow);
	LogValue(TEXT("StepsTargetUnchanged"), NumUnchanged);
	LogValue(TEXT("StepsTargetShrunk"), NumShrunk);
	LogValue(TEXT("StepsTargetMovedOtherwise"), NumOther);
	LogValue(TEXT("LowestTargetMs"), LowestMs);
	LogValue(TEXT("HighestTargetMs"), HighestMs);
	LogValue(TEXT("FinalTargetMs"), Sampler.Last().ServerBufferTargetMs);
	LogValue(TEXT("FinalBufferFrames"), Sampler.Last().ServerBufferFrames);

	CheckNumbered(CaseId, 1, NumEmpty >= 5 && NumEmptyWrong == 0,
		FString::Printf(TEXT("on %d steps the buffer was empty and on %d of them the target did not go up by a fifth of a step (%.3f ms), capped at the maximum; expected that on every one"), NumEmpty, NumEmptyWrong, Limits.BumpMs));
	CheckNumbered(CaseId, 2, NumLow >= 5 && NumLowWrong == 0,
		FString::Printf(TEXT("on %d steps the buffer held one step or less and on %d of them the target did not go up by a step per second (%.3f ms a step); expected that on every one"), NumLow, NumLowWrong, Limits.ScaleUpMs));
	CheckNumbered(CaseId, 3, NumShrunk >= 5 && NumUnchanged >= 5 && NumOther == 0,
		FString::Printf(TEXT("on the steps with more than one step buffered the target stayed on %d, came down by at most a tenth of itself per second on %d, and moved some other way on %d; expected it to stay while the buffer is good, to come down while it is too large, and nothing else"),
			NumUnchanged, NumShrunk, NumOther));
	CheckNumbered(CaseId, 4, NumOutOfRange == 0 && NumAtMax >= 1,
		FString::Printf(TEXT("the target ran from %.3f ms to %.3f ms, %d samples outside the limits of %.3f and %.3f ms; expected it to reach the maximum under the loss and never to leave the limits"),
			LowestMs, HighestMs, NumOutOfRange, Limits.MinMs, Limits.MaxMs));

	RecorderHash.Add(NumEmpty);
	RecorderHash.Add(NumEmptyWrong);
	RecorderHash.Add(NumLow);
	RecorderHash.Add(NumLowWrong);
	RecorderHash.Add(NumShrunk);
	RecorderHash.Add(NumOther);
	RecorderHash.Add(NumOutOfRange);
}

void FNetPhysFlowTickBufferSpec::RunBumpOncePerDispatch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bBumpOncePerDispatch)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputBufferScaling.BumpOncePerDispatch"), bBumpOncePerDispatch ? TEXT("1") : TEXT("0") });
	/** With the default maximum the target is at the maximum from the first frames with the pawn on, and a bump does not show: the maximum is raised to give it room. */
	const float RaisedMaxMs = 400.0f;
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputBufferScaling.MaxBufferTime"), TEXT("400") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	FBufferLimits Limits = GetBufferLimits();
	Limits.MaxMs = RaisedMaxMs;
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(30);
	/** Every world's engine frame is two physics steps long: the server dispatches two steps at a time. */
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Fixture.SetFrameSeconds(WorldIndex, Fixture.GetStepSeconds() * 2.0f);
	}
	Sampler.Tick(40);
	const int32 FirstSample = Sampler.Num();
	Fixture.SetDropPackets(OwnerWorld, true);
	Sampler.Tick(8);
	Fixture.SetDropPackets(OwnerWorld, false);
	Sampler.Tick(10);

	/** Engine frames in which both steps found the buffer empty, with room below the maximum for two bumps. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Fixture.GetHost().GetPawnCallbackRows(Pawn, ServerWorld);
	int32 NumEmptyDispatches = 0;
	int32 NumBumpedOnce = 0;
	int32 NumBumpedTwice = 0;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const float Previous = Sampler[Index - 1].ServerBufferTargetMs;
		const float Current = Sampler[Index].ServerBufferTargetMs;
		const int32 NumSteps = Sampler[Index].ServerUpcomingFrame - Sampler[Index - 1].ServerUpcomingFrame;
		/** The server made up the input of the second step itself: it held no received input of that step or any later one, on either step of the dispatch. */
		const FNetPhysPawnCallbackRow* AppliedOnLastStep = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Sampler[Index].ServerUpcomingFrame - 1);
		const bool bBothStepsEmpty = NumSteps == 2 && Sampler[Index].ServerBufferFrames <= 0 && AppliedOnLastStep != nullptr && (AppliedOnLastStep->Flags & AlteredFlag) != 0 && (AppliedOnLastStep->Flags & ReceivedFlag) == 0;
		if (bBothStepsEmpty && Previous + 2.0f * Limits.BumpMs <= Limits.MaxMs)
		{
			++NumEmptyDispatches;
			NumBumpedOnce += FMath::Abs((Current - Previous) - Limits.BumpMs) <= ToleranceMs ? 1 : 0;
			NumBumpedTwice += FMath::Abs((Current - Previous) - 2.0f * Limits.BumpMs) <= ToleranceMs ? 1 : 0;
		}
	}
	LogValue(TEXT("DispatchesWithEmptyBuffer"), NumEmptyDispatches);
	LogValue(TEXT("BumpedOnce"), NumBumpedOnce);
	LogValue(TEXT("BumpedTwice"), NumBumpedTwice);
	CheckNumbered(CaseId, 1, NumEmptyDispatches >= 3 && NumBumpedOnce == NumEmptyDispatches,
		FString::Printf(TEXT("in %d engine frames both of the server's two steps found the buffer empty; the target went up by one bump (%.3f ms) in %d of them and by two in %d; expected one bump per dispatch"),
			NumEmptyDispatches, Limits.BumpMs, NumBumpedOnce, NumBumpedTwice));

	RecorderHash.Add(NumEmptyDispatches);
	RecorderHash.Add(NumBumpedOnce);
	RecorderHash.Add(NumBumpedTwice);
}

void FNetPhysFlowTickBufferSpec::RunServerRelayedActor(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	Fixture.TickFrames(10);
	const APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	const float BufferBeforeMs = ServerController ? ServerController->GetTickOffsetBufferTime() : -1.0f;

	/** An actor that is no pawn, owned by the client's player controller on the server, which the server drives itself. */
	FNetPhysPawnParams Params;
	Params.bIsPawn = false;
	Params.OwnerClient = OwnerClient;
	Params.bServerRelaysLocalInputs = true;
	Params.Model = Model;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Actor = Host.SpawnPawn(Params);
	if (!Check(TEXT("Setup.Spawn"), Actor.IsValid(), TEXT("the host spawned the actor")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	float HighestMs = BufferBeforeMs;
	float LowestMs = BufferBeforeMs;
	for (int32 Index = 0; Index < 240; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Actor, ServerWorld, FVector2D(GetDistinctMove(Fixture.GetEngineFrame()), 0.0));
		Fixture.TickFrames(1);
		HighestMs = FMath::Max(HighestMs, ServerController ? ServerController->GetTickOffsetBufferTime() : -1.0f);
		LowestMs = FMath::Min(LowestMs, ServerController ? ServerController->GetTickOffsetBufferTime() : -1.0f);
	}
	LogValue(TEXT("LowestBufferMs"), LowestMs);
	const float BufferAfterMs = ServerController ? ServerController->GetTickOffsetBufferTime() : -1.0f;
	const FNetPhysPawnStatus Status = Host.GetPawnStatus(Actor, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Actor, ServerWorld);
	const int32 NumBuilt = NpcRows::Count(ServerRows, ENetPhysPawnCallback::BuildInput, NpcRows::EStep::Forward);
	LogValue(TEXT("BufferBeforeMs"), BufferBeforeMs);
	LogValue(TEXT("BufferAfterMs"), BufferAfterMs);
	LogValue(TEXT("HighestBufferMs"), HighestMs);
	LogValue(TEXT("ServerInputsBuilt"), NumBuilt);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), ServerController != nullptr && Status.bIsRelayingLocalInputs && Status.bPhysicsThreadIsLocallyControlled && NumBuilt >= 80,
		FString::Printf(TEXT("the server relays local inputs for the actor (%d), controls it on the physics thread (%d) and built %d inputs in 240 frames; the case needs a server-controlled component"),
			Status.bIsRelayingLocalInputs ? 1 : 0, Status.bPhysicsThreadIsLocallyControlled ? 1 : 0, NumBuilt)))
	{
		return;
	}
	CheckNumbered(CaseId, 1, FMath::Abs(BufferAfterMs - BufferBeforeMs) <= ToleranceMs && FMath::Abs(HighestMs - BufferBeforeMs) <= ToleranceMs && FMath::Abs(LowestMs - BufferBeforeMs) <= ToleranceMs,
		FString::Printf(TEXT("the input buffer time of the player controller that owns the actor was %.3f ms before the actor spawned, ran from %.3f ms to %.3f ms and is %.3f ms after 240 frames; expected it unchanged: no input of that player feeds the component"),
			BufferBeforeMs, LowestMs, HighestMs, BufferAfterMs));

	RecorderHash.Add(static_cast<double>(BufferBeforeMs));
	RecorderHash.Add(static_cast<double>(BufferAfterMs));
}

void FNetPhysFlowTickBufferSpec::RunTwoComponentsOneController(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FBufferLimits Limits = GetBufferLimits();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(60);

	/** Twelve owner packets lost: the pawn's component raises the buffer target of its player controller. */
	Fixture.SetDropPackets(OwnerWorld, true);
	Sampler.Tick(12);
	Fixture.SetDropPackets(OwnerWorld, false);
	Sampler.Tick(20);
	const float TargetOfPawnAloneMs = Sampler.Last().ServerBufferTargetMs;
	LogValue(TEXT("TargetOfPawnAloneMs"), TargetOfPawnAloneMs);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), TargetOfPawnAloneMs >= Limits.MinMs + 3.0f * Limits.BumpMs,
		FString::Printf(TEXT("after the loss the buffer target of the player controller is %.3f ms; the case needs it well above the minimum of %.3f ms"), TargetOfPawnAloneMs, Limits.MinMs)))
	{
		return;
	}

	/** A second component for the same player: an actor owned by the pawn, whose component is controlled through the owner chain and starts with a target of its own. */
	FNetPhysPawnParams ActorParams;
	ActorParams.bIsPawn = false;
	ActorParams.OwnerClient = OwnerClient;
	ActorParams.OwnerBody = Pawn;
	ActorParams.Model = Model;
	ActorParams.Location = FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Actor = Host.SpawnPawn(ActorParams);
	if (!Check(TEXT("Setup.Spawn"), Actor.IsValid(), TEXT("the host spawned the second actor")))
	{
		return;
	}
	Sampler.Tick(45);
	const float TargetWithBothMs = Sampler.Last().ServerBufferTargetMs;
	const TArray<FNetPhysPawnCallbackRow> ActorServerRows = Host.GetPawnCallbackRows(Actor, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> PawnServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const int32 FromFrame = Sampler.Last().ServerUpcomingFrame - 20;
	const int32 NumActorInputs = CountForwardWithFlags(ActorServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, MAX_int32, ReceivedFlag, 0);
	const int32 NumPawnInputs = CountForwardWithFlags(PawnServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, MAX_int32, ReceivedFlag, 0);
	LogValue(TEXT("TargetWithBothMs"), TargetWithBothMs);
	LogValue(TEXT("ActorInputsApplied"), NumActorInputs);
	LogValue(TEXT("PawnInputsApplied"), NumPawnInputs);
	if (!Check(*FString::Printf(TEXT("%s.Script2"), *CaseId), NumActorInputs >= 15 && NumPawnInputs >= 15,
		FString::Printf(TEXT("on its last 20 frames the server applied %d received inputs for the second actor and %d for the pawn; the case needs both components fed by the same client"), NumActorInputs, NumPawnInputs)))
	{
		return;
	}
	/** Characterization: nothing arbitrates between the two writers; the controller holds what the component that ticks last wrote. */
	CheckNumbered(CaseId, 1, FMath::Abs(TargetWithBothMs - Limits.MinMs) <= ToleranceMs,
		FString::Printf(TEXT("with the pawn's component alone the player controller's buffer target was %.3f ms; with a second component of the same player, whose own target is the minimum of %.3f ms, it is %.3f ms; pinned: the second component's value, the pawn's is overwritten every frame"),
			TargetOfPawnAloneMs, Limits.MinMs, TargetWithBothMs));

	RecorderHash.Add(static_cast<double>(TargetOfPawnAloneMs));
	RecorderHash.Add(static_cast<double>(TargetWithBothMs));
}

/** Flow.Setup, the histories of a network physics component against the latency setting and the step size. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupNpcSpec, "Flow.Setup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunHistoryLengths(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupNpcSpec)

void FNetPhysFlowSetupNpcSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SET-06b Latency setting and step size, the component's histories, legacy"), [this, Context]()
		{
			RunHistoryLengths(Context, TEXT("SET-06b"), ENetPhysPawnModel::Legacy);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SET-06bp Latency setting and step size, the component's histories, payload"), [this, Context]()
		{
			RunHistoryLengths(Context, TEXT("SET-06bp"), ENetPhysPawnModel::Payload);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowSetupNpcSpec::RunHistoryLengths(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	const float LatenciesMs[] = { 1000.0f, 500.0f };
	const float StepRates[] = { 30.0f, 60.0f, 120.0f };
	for (const float LatencyMs : LatenciesMs)
	{
		for (const float StepRate : StepRates)
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / StepRate;
			Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = LatencyMs;
			FNetPhysPawnParams Params;
			Params.OwnerClient = OwnerClient;
			Params.Model = Model;
			const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
			if (!Pawn.IsValid())
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			Fixture.TickPhysicsFrames(30);

			/** A client's histories are as long as the rewind history of its solver; the server has none and takes the latency setting in steps, rounded up. */
			const int32 LatencyFrames = FMath::Max(1, FMath::CeilToInt32((0.001f * LatencyMs) / Fixture.GetStepSeconds()));
			const FNetPhysPawnFlowStatus Server = Host.GetPawnFlowStatus(Pawn, ServerWorld);
			const FNetPhysPawnFlowStatus Owner = Host.GetPawnFlowStatus(Pawn, OwnerWorld);
			const FNetPhysPawnFlowStatus Observer = Host.GetPawnFlowStatus(Pawn, ObserverWorld);
			const int32 OwnerCapacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld));
			const int32 ObserverCapacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(ObserverWorld));
			const int32 ServerCapacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(ServerWorld));
			UE_LOGF(LogNetPhysicsTests, Display, "NpcHistoryLength Path=%ls LatencyMs=%.0f StepRate=%.0f LatencyFrames=%d ServerInput=%d ServerState=%d OwnerInput=%d OwnerState=%d OwnerRewind=%d ObserverInput=%d ObserverState=%d ObserverRewind=%d ServerRewind=%d",
				*GetTestFullName(), LatencyMs, StepRate, LatencyFrames, Server.InputHistorySize, Server.StateHistorySize, Owner.InputHistorySize, Owner.StateHistorySize, OwnerCapacity, Observer.InputHistorySize, Observer.StateHistorySize, ObserverCapacity, ServerCapacity);

			Check(*FString::Printf(TEXT("%s.1"), *CaseId), OwnerCapacity > 0 && Owner.InputHistorySize == OwnerCapacity && Owner.StateHistorySize == OwnerCapacity,
				FString::Printf(TEXT("at %.0f steps per second and a latency setting of %.0f ms the owner's input history holds %d frames and its state history %d; expected the %d frames of its rewind history"),
					StepRate, LatencyMs, Owner.InputHistorySize, Owner.StateHistorySize, OwnerCapacity));
			Check(*FString::Printf(TEXT("%s.2"), *CaseId), ObserverCapacity > 0 && Observer.InputHistorySize == ObserverCapacity && Observer.StateHistorySize == ObserverCapacity,
				FString::Printf(TEXT("at %.0f steps per second and a latency setting of %.0f ms the observer's input history holds %d frames and its state history %d; expected the %d frames of its rewind history"),
					StepRate, LatencyMs, Observer.InputHistorySize, Observer.StateHistorySize, ObserverCapacity));
			Check(*FString::Printf(TEXT("%s.3"), *CaseId), Server.InputHistorySize == LatencyFrames && Server.StateHistorySize == LatencyFrames,
				FString::Printf(TEXT("at %.0f steps per second and a latency setting of %.0f ms the server's input history holds %d frames and its state history %d; expected the latency in steps, %d"),
					StepRate, LatencyMs, Server.InputHistorySize, Server.StateHistorySize, LatencyFrames));

			RecorderHash.Add(Server.InputHistorySize);
			RecorderHash.Add(Server.StateHistorySize);
			RecorderHash.Add(Owner.InputHistorySize);
			RecorderHash.Add(Owner.StateHistorySize);
			RecorderHash.Add(Observer.InputHistorySize);
			RecorderHash.Add(Observer.StateHistorySize);
			Fixture.TearDown();
		}
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
