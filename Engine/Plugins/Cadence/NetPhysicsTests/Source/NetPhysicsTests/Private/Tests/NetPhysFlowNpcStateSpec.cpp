// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowLifted.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcState: the custom state of a network physics component from the server's step to a client's history, and what a client applies and compares of it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcStateSpec, "Flow.NpcState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunServerStatePerStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bRecordPostSolve);
	void RunClientReceive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	/** Which states a forced resimulation of the owner is judged for. */
	enum class EResimApply : uint8
	{
		/** From a frame the owner holds a received state of: that state on the first step, the received states of the later frames on theirs. */
		ReceivedStates,
		/** Compare-state on, from a frame newer than every received state: the owner's own predicted state on the first step, nothing later. */
		PredictedState,
		/** From a frame newer than every received state with the closest state not allowed: nothing. */
		ClosestNotAllowed,
		/** The same with the closest state allowed, the default: the newest older state on the first step. */
		ClosestAllowed,
		/** Compare-state on, from a frame the owner holds a received state of: the received states of the later frames have to survive the resimulation. */
		ReceivedStatesWithCompare,
	};
	void RunResimApply(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EResimApply Variant);
	void RunStateCompare(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bCompareState, bool bOnObserver, bool bIncludeSimProxies);

	/** Where a client's compare-state flag comes from. */
	enum class ECompareSource : uint8
	{
		CVarAfterSpawn,
		CVarBeforeSpawn,
		SetterAtRuntime,
		SettingsAsset,
	};
	void RunCompareFlagSource(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, ECompareSource Source);
	void RunStateLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, int32 RedundantStates);
	/** Loses every packet the server sends for NumLost engine frames and counts the frames around the loss the owner's state history then lacks. */
	void LoseServerPackets(UE::NetPhysics::Tests::NpcFlow::FSampler& Sampler, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumLost, int32& OutNumMissing, int32& OutNumJudged);
	void RunRuntimeStateApply(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bApplyAtRuntime);
	void RunFrozenInResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bBubble);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcStateSpec)

void FNetPhysFlowNpcStateSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);

		/** A pawn with an input and no state type: its component never receives a state of its own. */
		Case(TEXT("STA-02b Client receive without a state of the component's own"), [this, Context]()
		{
			RunClientReceive(Context, TEXT("STA-02b"), ENetPhysPawnModel::LegacyInputOnly);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowNpcStateSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString PostSolveId = FString::Printf(TEXT("STA-01%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Server state per step, recorded after the solve, %s"), *PostSolveId, *ModelName), [this, Context, PostSolveId, Model]()
	{
		RunServerStatePerStep(Context, PostSolveId, Model, /*bRecordPostSolve*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString PreSolveId = FString::Printf(TEXT("STA-01b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Server state per step, recorded before the solve, %s"), *PreSolveId, *ModelName), [this, Context, PreSolveId, Model]()
	{
		RunServerStatePerStep(Context, PreSolveId, Model, /*bRecordPostSolve*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimReceivedId = FString::Printf(TEXT("STA-03%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Resimulation from a frame with a received state, %s"), *ResimReceivedId, *ModelName), [this, Context, ResimReceivedId, Model]()
	{
		RunResimApply(Context, ResimReceivedId, Model, EResimApply::ReceivedStates);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimPredictedId = FString::Printf(TEXT("STA-03b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Resimulation from a frame with a predicted state, %s"), *ResimPredictedId, *ModelName), [this, Context, ResimPredictedId, Model]()
	{
		RunResimApply(Context, ResimPredictedId, Model, EResimApply::PredictedState);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimNotClosestId = FString::Printf(TEXT("STA-03c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Resimulation from a frame without a state, closest state not allowed, %s"), *ResimNotClosestId, *ModelName), [this, Context, ResimNotClosestId, Model]()
	{
		RunResimApply(Context, ResimNotClosestId, Model, EResimApply::ClosestNotAllowed);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimClosestId = FString::Printf(TEXT("STA-10%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Resimulation from a frame newer than the latest received state, %s"), *ResimClosestId, *ModelName), [this, Context, ResimClosestId, Model]()
	{
		RunResimApply(Context, ResimClosestId, Model, EResimApply::ClosestAllowed);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimSurviveId = FString::Printf(TEXT("STA-05%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Compare-state on, received states of later frames survive a resimulation, %s"), *ResimSurviveId, *ModelName), [this, Context, ResimSurviveId, Model]()
	{
		RunResimApply(Context, ResimSurviveId, Model, EResimApply::ReceivedStatesWithCompare);
	}, ENetPhysHostCapability::Pawn);

	const FString CompareId = FString::Printf(TEXT("STA-04%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Custom state wrong on the owner, compare-state on, %s"), *CompareId, *ModelName), [this, Context, CompareId, Model]()
	{
		RunStateCompare(Context, CompareId, Model, /*bCompareState*/ true, /*bOnObserver*/ false, /*bIncludeSimProxies*/ false);
	}, ENetPhysHostCapability::Pawn);

	/** Compare-state off: the owner keeps no predicted state for a server state to be compared with. */
	Control(CompareId, { *FString::Printf(TEXT("%s.1"), *CompareId), *FString::Printf(TEXT("%s.2"), *CompareId) }, [this, Context, CompareId, Model]()
	{
		RunStateCompare(Context, CompareId, Model, /*bCompareState*/ false, /*bOnObserver*/ false, /*bIncludeSimProxies*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString CompareProxyId = FString::Printf(TEXT("STA-04b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Custom state wrong on a simulated proxy, compare-state with simulated proxies, %s"), *CompareProxyId, *ModelName), [this, Context, CompareProxyId, Model]()
	{
		RunStateCompare(Context, CompareProxyId, Model, /*bCompareState*/ true, /*bOnObserver*/ true, /*bIncludeSimProxies*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** Simulated proxies left out: the observer keeps no predicted state. */
	Control(CompareProxyId, { *FString::Printf(TEXT("%s.1"), *CompareProxyId), *FString::Printf(TEXT("%s.2"), *CompareProxyId) }, [this, Context, CompareProxyId, Model]()
	{
		RunStateCompare(Context, CompareProxyId, Model, /*bCompareState*/ true, /*bOnObserver*/ true, /*bIncludeSimProxies*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString CVarAfterId = FString::Printf(TEXT("STA-06%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Compare flag from the console variable after the spawn, %s"), *CVarAfterId, *ModelName), [this, Context, CVarAfterId, Model]()
	{
		RunCompareFlagSource(Context, CVarAfterId, Model, ECompareSource::CVarAfterSpawn);
	}, ENetPhysHostCapability::Pawn);

	const FString CVarBeforeId = FString::Printf(TEXT("STA-06d%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Compare flag from the console variable before the spawn, %s"), *CVarBeforeId, *ModelName), [this, Context, CVarBeforeId, Model]()
	{
		RunCompareFlagSource(Context, CVarBeforeId, Model, ECompareSource::CVarBeforeSpawn);
	}, ENetPhysHostCapability::Pawn);

	const FString SetterId = FString::Printf(TEXT("STA-06b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Compare flag from the setter at runtime, %s"), *SetterId, *ModelName), [this, Context, SetterId, Model]()
	{
		RunCompareFlagSource(Context, SetterId, Model, ECompareSource::SetterAtRuntime);
	}, ENetPhysHostCapability::Pawn);

	const FString AssetId = FString::Printf(TEXT("STA-06c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Compare flag from the settings asset, %s"), *AssetId, *ModelName), [this, Context, AssetId, Model]()
	{
		RunCompareFlagSource(Context, AssetId, Model, ECompareSource::SettingsAsset);
	}, ENetPhysHostCapability::Pawn);

	const FString LossId = FString::Printf(TEXT("STA-07%s"), *Suffix);
	Case(FString::Printf(TEXT("%s State loss without redundant states, %s"), *LossId, *ModelName), [this, Context, LossId, Model]()
	{
		RunStateLoss(Context, LossId, Model, /*RedundantStates*/ 0);
	}, ENetPhysHostCapability::Pawn);

	const FString LossRedundantId = FString::Printf(TEXT("STA-07b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s State loss with 2 redundant states, %s"), *LossRedundantId, *ModelName), [this, Context, LossRedundantId, Model]()
	{
		RunStateLoss(Context, LossRedundantId, Model, /*RedundantStates*/ 2);
	}, ENetPhysHostCapability::Pawn);

	const FString RuntimeApplyId = FString::Printf(TEXT("STA-08%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer runtime state apply on, %s"), *RuntimeApplyId, *ModelName), [this, Context, RuntimeApplyId, Model]()
	{
		RunRuntimeStateApply(Context, RuntimeApplyId, Model, /*bApplyAtRuntime*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** Runtime state apply off, the default: a simulated proxy applies states in a resimulation only. */
	Control(RuntimeApplyId, { *FString::Printf(TEXT("%s.1"), *RuntimeApplyId), *FString::Printf(TEXT("%s.2"), *RuntimeApplyId) }, [this, Context, RuntimeApplyId, Model]()
	{
		RunRuntimeStateApply(Context, RuntimeApplyId, Model, /*bApplyAtRuntime*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString FrozenId = FString::Printf(TEXT("STA-09%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Particle frozen during a resimulation, %s"), *FrozenId, *ModelName), [this, Context, FrozenId, Model]()
	{
		RunFrozenInResim(Context, FrozenId, Model, /*bBubble*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** No bubble: the whole world is resimulated and the pawn with it. */
	Control(FrozenId, { *FString::Printf(TEXT("%s.1"), *FrozenId), *FString::Printf(TEXT("%s.2"), *FrozenId) }, [this, Context, FrozenId, Model]()
	{
		RunFrozenInResim(Context, FrozenId, Model, /*bBubble*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString ReceiveId = FString::Printf(TEXT("STA-02%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Client receive, %s"), *ReceiveId, *ModelName), [this, Context, ReceiveId, Model]()
	{
		RunClientReceive(Context, ReceiveId, Model);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowNpcStateSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

void FNetPhysFlowNpcStateSpec::RunServerStatePerStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bRecordPostSolve)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.RecordStatePostSolve"), bRecordPostSolve ? TEXT("1") : TEXT("0") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Nothing drives the pawn until here, so its charge is still 0 when the first move arrives. */
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(80);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumFrames = ToFrame - FromFrame + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);

	const int32 NumFramesWithoutOneState = NpcRows::CountFramesWithoutExactlyOne(ServerRows, ENetPhysPawnCallback::BuildState, FromFrame, ToFrame);
	CheckNumbered(CaseId, 1, NumFrames > 0 && NumFramesWithoutOneState == 0,
		FString::Printf(TEXT("%d of the server's %d frames have no state built or more than one; expected exactly one per step"), NumFramesWithoutOneState, NumFrames));

	/** The stamp of each state against its step, and whether the state was built after or before the step simulated. */
	const int32 ExpectedStampOffset = bRecordPostSolve ? 1 : 0;
	int32 NumStates = 0;
	int32 NumOtherStamp = 0;
	int32 NumOnOtherSideOfSimulate = 0;
	int32 LastSimulateFrame = INDEX_NONE;
	TMap<int32, float> ChargeByStamp;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.ServerFrame < FromFrame || Row.ServerFrame > ToFrame || Row.bIsResim)
		{
			continue;
		}
		if (Row.Kind == ENetPhysPawnCallback::Simulate)
		{
			LastSimulateFrame = Row.ServerFrame;
		}
		else if (Row.Kind == ENetPhysPawnCallback::BuildState)
		{
			++NumStates;
			NumOtherStamp += (Row.DataServerFrame - Row.ServerFrame) != ExpectedStampOffset ? 1 : 0;
			const bool bBuiltAfterSimulate = LastSimulateFrame == Row.ServerFrame;
			NumOnOtherSideOfSimulate += bBuiltAfterSimulate != bRecordPostSolve ? 1 : 0;
			ChargeByStamp.Add(Row.DataServerFrame, Row.Value);
		}
	}
	LogValue(TEXT("States"), NumStates);
	LogValue(TEXT("StatesWithOtherStamp"), NumOtherStamp);
	CheckNumbered(CaseId, 2, NumStates > 0 && NumOtherStamp == 0,
		FString::Printf(TEXT("%d of %d states the server built are not stamped with their step plus %d; expected %s"), NumOtherStamp, NumStates, ExpectedStampOffset,
			bRecordPostSolve ? TEXT("every state recorded after the solve to be stamped with the next step") : TEXT("every state recorded before the solve to be stamped with its own step")));
	CheckNumbered(CaseId, 3, NumStates > 0 && NumOnOtherSideOfSimulate == 0,
		FString::Printf(TEXT("%d of %d states were built on the other side of their step's simulate callback; expected every state to be built %s it"), NumOnOtherSideOfSimulate, NumStates, bRecordPostSolve ? TEXT("after") : TEXT("before")));

	/** Either way a state stamped with a frame is what that frame starts from: the charge grows by one per driven step from the first one. */
	int32 FirstDrivenFrame = INDEX_NONE;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::Simulate && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.Value != 0.0f)
		{
			FirstDrivenFrame = Row.ServerFrame;
			break;
		}
	}
	const int32 NumChargeFrames = 25;
	int32 NumChargesJudged = 0;
	int32 NumOtherCharge = 0;
	for (int32 Index = 0; FirstDrivenFrame != INDEX_NONE && Index <= NumChargeFrames; ++Index)
	{
		if (const float* Charge = ChargeByStamp.Find(FirstDrivenFrame + Index))
		{
			++NumChargesJudged;
			NumOtherCharge += *Charge != static_cast<float>(Index) ? 1 : 0;
		}
	}
	LogValue(TEXT("FirstDrivenFrameAfterStart"), FirstDrivenFrame - FromFrame);
	LogValue(TEXT("ChargesJudged"), NumChargesJudged);
	CheckNumbered(CaseId, 4, FirstDrivenFrame != INDEX_NONE && NumChargesJudged == NumChargeFrames + 1 && NumOtherCharge == 0,
		FString::Printf(TEXT("the server first drove the pawn on frame %d; of the states stamped with that frame and the %d after it, %d were found and %d do not hold the charge the frame starts from (0, 1, 2, ...)"),
			FirstDrivenFrame, NumChargeFrames, NumChargesJudged, NumOtherCharge));

	RecorderHash.Add(NumFramesWithoutOneState);
	RecorderHash.Add(NumOtherStamp);
	RecorderHash.Add(NumOnOtherSideOfSimulate);
	RecorderHash.Add(FirstDrivenFrame - FromFrame);
	RecorderHash.Add(NumOtherCharge);
}

void FNetPhysFlowNpcStateSpec::RunClientReceive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	const bool bHasStateType = Model != ENetPhysPawnModel::LegacyInputOnly;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(30);
	const int32 FirstSample = Sampler.Num();
	const int32 NumJudgedFrames = 60;
	Sampler.Tick(NumJudgedFrames);

	/** Per engine frame and client: how far the latest received state frame is behind the frame the server simulates next, and whether it moved on by one. */
	int32 NumNotAdvancedByOne = 0;
	int32 NumNotBehindServer = 0;
	int32 NumOtherDistance = 0;
	int32 NumOtherThanTarget = 0;
	int32 NumWithoutStateFrame = 0;
	const int32 OwnerDistance = Sampler[FirstSample].ServerUpcomingFrame - Sampler[FirstSample].Owner.LatestReceivedStateServerFrame;
	const int32 ObserverDistance = Sampler[FirstSample].ServerUpcomingFrame - Sampler[FirstSample].Observer.LatestReceivedStateServerFrame;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const FFrameSample& Sample = Sampler[Index];
		const FFrameSample& Previous = Sampler[Index - 1];
		NumWithoutStateFrame += (Sample.Owner.LatestReceivedStateServerFrame == INDEX_NONE ? 1 : 0) + (Sample.Observer.LatestReceivedStateServerFrame == INDEX_NONE ? 1 : 0);
		NumNotAdvancedByOne += (Sample.Owner.LatestReceivedStateServerFrame - Previous.Owner.LatestReceivedStateServerFrame) != 1 ? 1 : 0;
		NumNotAdvancedByOne += (Sample.Observer.LatestReceivedStateServerFrame - Previous.Observer.LatestReceivedStateServerFrame) != 1 ? 1 : 0;
		NumNotBehindServer += Sample.Owner.LatestReceivedStateServerFrame > Sample.ServerUpcomingFrame ? 1 : 0;
		NumNotBehindServer += Sample.Observer.LatestReceivedStateServerFrame > Sample.ServerUpcomingFrame ? 1 : 0;
		NumOtherDistance += (Sample.ServerUpcomingFrame - Sample.Owner.LatestReceivedStateServerFrame) != OwnerDistance ? 1 : 0;
		NumOtherDistance += (Sample.ServerUpcomingFrame - Sample.Observer.LatestReceivedStateServerFrame) != ObserverDistance ? 1 : 0;
		NumOtherThanTarget += Sample.Owner.LatestReceivedStateServerFrame != Sample.Owner.RewindTargetServerFrame ? 1 : 0;
		NumOtherThanTarget += Sample.Observer.LatestReceivedStateServerFrame != Sample.Observer.RewindTargetServerFrame ? 1 : 0;
	}
	const FFrameSample& LastSample = Sampler.Last();
	LogValue(TEXT("OwnerFramesBehindServer"), OwnerDistance);
	LogValue(TEXT("ObserverFramesBehindServer"), ObserverDistance);
	LogValue(TEXT("OwnerStateFrameMinusTargetFrame"), LastSample.Owner.LatestReceivedStateServerFrame - LastSample.Owner.RewindTargetServerFrame);
	LogValue(TEXT("SamplesOtherThanTarget"), NumOtherThanTarget);
	LogValue(TEXT("OwnerStateHistorySize"), LastSample.Owner.StateHistorySize);

	CheckNumbered(CaseId, 1, NumWithoutStateFrame == 0 && NumNotAdvancedByOne == 0,
		FString::Printf(TEXT("over %d engine frames on the owner and the observer: %d samples have no latest received state frame, and on %d the frame did not move on by exactly one; expected one newer state frame per frame with nothing lost"),
			NumJudgedFrames, NumWithoutStateFrame, NumNotAdvancedByOne));
	const int32 MaxDistance = static_cast<int32>(Fixture.GetLagFrames()) + 2;
	CheckNumbered(CaseId, 2, NumNotBehindServer == 0 && NumOtherDistance == 0 && OwnerDistance >= 0 && OwnerDistance <= MaxDistance && ObserverDistance >= 0 && ObserverDistance <= MaxDistance,
		FString::Printf(TEXT("the latest received state frame is %d frames (owner) and %d frames (observer) behind the frame the server simulates next, on %d samples another distance, on %d ahead of the server; expected a constant distance of at most the lag of %d frames plus 2"),
			OwnerDistance, ObserverDistance, NumOtherDistance, NumNotBehindServer, static_cast<int32>(Fixture.GetLagFrames())));
	if (bHasStateType)
	{
		const bool bHasHistory = LastSample.Owner.StateHistorySize > 0 && LastSample.Owner.StateHistoryLatestServerFrame == LastSample.Owner.LatestReceivedStateServerFrame;
		CheckNumbered(CaseId, 3, bHasHistory,
			FString::Printf(TEXT("the owner's state history holds %d frames and ends at frame %d, the latest received state frame is %d; expected the component's own received states to be what the frame is read from"),
				LastSample.Owner.StateHistorySize, LastSample.Owner.StateHistoryLatestServerFrame, LastSample.Owner.LatestReceivedStateServerFrame));
	}
	else
	{
		CheckNumbered(CaseId, 3, LastSample.Owner.StateHistorySize == 0 && NumOtherThanTarget == 0,
			FString::Printf(TEXT("the component has a state history of %d frames, and on %d samples its latest received state frame is not the newest replication target the rewind data holds for the pawn's body; expected no state history and the target frame on every sample"),
				LastSample.Owner.StateHistorySize, NumOtherThanTarget));
	}

	RecorderHash.Add(NumNotAdvancedByOne);
	RecorderHash.Add(OwnerDistance);
	RecorderHash.Add(ObserverDistance);
	RecorderHash.Add(NumOtherThanTarget);
}

void FNetPhysFlowNpcStateSpec::RunResimApply(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EResimApply Variant)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	const bool bCompareState = Variant == EResimApply::PredictedState || Variant == EResimApply::ReceivedStatesWithCompare;
	const bool bFromReceivedState = Variant == EResimApply::ReceivedStates || Variant == EResimApply::ReceivedStatesWithCompare;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (Variant == EResimApply::ClosestNotAllowed)
	{
		Options.CVars.Add({ TEXT("np2.Resim.AllowRewindToClosestState"), TEXT("0") });
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bSetCompareFlags = bCompareState;
	Params.bCompareState = bCompareState;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	/** Eighteen driven frames: the charge still grows by one per frame, so the state of every frame has a value of its own. */
	Sampler.Tick(18);

	/** From four frames before the newest received state, or from three frames back, which is newer than any state the owner has received. */
	const int32 FramesAheadOfLatestState = Sampler.Last().OwnerUpcomingFrame - Sampler.Last().Owner.LatestReceivedStateServerFrame;
	const int32 Depth = bFromReceivedState ? FramesAheadOfLatestState + 4 : 3;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, Depth);
	int32 LatestStateAtResim = INDEX_NONE;
	for (int32 Index = 0; Index < 4 && LatestStateAtResim == INDEX_NONE; ++Index)
	{
		Sampler.Tick(1);
		if (Fixture.GetRecorder().NumResims(OwnerWorld) > NumResimsBefore)
		{
			LatestStateAtResim = Sampler.Last().Owner.LatestReceivedStateServerFrame;
		}
	}
	Sampler.Tick(8);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore) : FNetPhysResimRow();
	const int32 StartFrame = Resim.StartServerFrame;
	const int32 LastResimFrame = StartFrame + Resim.NumSteps - 1;
	LogValue(TEXT("FramesAheadOfLatestState"), FramesAheadOfLatestState);
	LogValue(TEXT("Depth"), Depth);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("StartMinusLatestState"), StartFrame - LatestStateAtResim);
	const bool bStartIsAsMeant = bFromReceivedState ? (StartFrame < LatestStateAtResim) : (StartFrame > LatestStateAtResim);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), NumResims == 1 && LatestStateAtResim != INDEX_NONE && bStartIsAsMeant,
		FString::Printf(TEXT("the owner resimulated %d times, from frame %d, with its newest received state of frame %d; the case needs one resimulation that starts %s the newest received state"),
			NumResims, StartFrame, LatestStateAtResim, bFromReceivedState ? TEXT("before") : TEXT("after"))))
	{
		return;
	}

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> ServerStates = GetStateValuesByStamp(ServerRows);
	const TMap<int32, float> OwnerStates = GetStateValuesByStamp(OwnerRows);

	/** The states the owner applied in the resimulation: on the first step, and on the later ones. */
	int32 NumFirstStep = 0;
	uint8 FirstStepFlags = 0;
	float FirstStepValue = 0.0f;
	int32 FirstStepStamp = INDEX_NONE;
	int32 NumLaterSteps = 0;
	int32 NumLaterNotServerState = 0;
	int32 NumLaterPastLatestState = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind != ENetPhysPawnCallback::ApplyState || !Row.bIsResim || Row.ServerFrame < StartFrame || Row.ServerFrame > LastResimFrame)
		{
			continue;
		}
		if (Row.ServerFrame == StartFrame)
		{
			++NumFirstStep;
			FirstStepFlags = Row.Flags;
			FirstStepValue = Row.Value;
			FirstStepStamp = Row.DataServerFrame;
		}
		else
		{
			++NumLaterSteps;
			const float* ServerState = ServerStates.Find(Row.ServerFrame);
			const bool bIsServerState = ServerState != nullptr && *ServerState == Row.Value && Row.DataServerFrame == Row.ServerFrame && (Row.Flags & ReceivedFlag) != 0 && (Row.Flags & AlteredFlag) == 0;
			NumLaterNotServerState += bIsServerState ? 0 : 1;
			NumLaterPastLatestState += Row.ServerFrame > LatestStateAtResim ? 1 : 0;
		}
	}
	const float* ServerStateAtStart = ServerStates.Find(StartFrame);
	const float* ServerStateAtLatest = ServerStates.Find(LatestStateAtResim);
	const float* OwnerStateAtStart = OwnerStates.Find(StartFrame);
	const bool bFirstReceived = (FirstStepFlags & ReceivedFlag) != 0;
	const bool bFirstAltered = (FirstStepFlags & AlteredFlag) != 0;
	const int32 NumReceivedLaterFrames = FMath::Max(LatestStateAtResim - StartFrame, 0);
	LogValue(TEXT("StatesAppliedOnFirstStep"), NumFirstStep);
	LogValue(TEXT("StatesAppliedOnLaterSteps"), NumLaterSteps);
	LogValue(TEXT("FirstStepFlags"), FirstStepFlags);
	LogValue(TEXT("FirstStepValue"), FirstStepValue);

	if (Variant == EResimApply::ReceivedStates)
	{
		CheckNumbered(CaseId, 1, NumFirstStep == 1 && FirstStepStamp == StartFrame && bFirstReceived && !bFirstAltered && ServerStateAtStart != nullptr && *ServerStateAtStart == FirstStepValue,
			FString::Printf(TEXT("first step, frame %d: %d states applied, stamped %d, flags 0x%x, charge %.1f; the server's state of that frame holds %.1f; expected that received state, once, unaltered"),
				StartFrame, NumFirstStep, FirstStepStamp, static_cast<uint32>(FirstStepFlags), FirstStepValue, ServerStateAtStart ? *ServerStateAtStart : -1.0f));
		CheckNumbered(CaseId, 2, NumLaterSteps == NumReceivedLaterFrames && NumLaterNotServerState == 0 && NumLaterPastLatestState == 0,
			FString::Printf(TEXT("later steps: %d states applied, %d of them not the server's received state of their frame, %d on frames past the newest received state; expected one on each of the %d frames up to frame %d the owner holds a received state of, and none after"),
				NumLaterSteps, NumLaterNotServerState, NumLaterPastLatestState, NumReceivedLaterFrames, LatestStateAtResim));
	}
	else if (Variant == EResimApply::PredictedState)
	{
		CheckNumbered(CaseId, 1, NumFirstStep == 1 && FirstStepStamp == StartFrame && !bFirstReceived && !bFirstAltered && OwnerStateAtStart != nullptr && *OwnerStateAtStart == FirstStepValue,
			FString::Printf(TEXT("first step, frame %d: %d states applied, stamped %d, flags 0x%x, charge %.1f; the owner's own predicted state of that frame holds %.1f; expected that predicted state, once"),
				StartFrame, NumFirstStep, FirstStepStamp, static_cast<uint32>(FirstStepFlags), FirstStepValue, OwnerStateAtStart ? *OwnerStateAtStart : -1.0f));
		CheckNumbered(CaseId, 2, NumLaterSteps == 0,
			FString::Printf(TEXT("later steps: %d states applied; expected none, the owner holds only predicted states of those frames"), NumLaterSteps));
	}
	else if (Variant == EResimApply::ClosestNotAllowed)
	{
		CheckNumbered(CaseId, 1, NumFirstStep == 0 && NumLaterSteps == 0,
			FString::Printf(TEXT("%d states applied on the first step and %d on later steps of a resimulation from frame %d, %d frames past the newest received state; expected none without a state of exactly that frame"),
				NumFirstStep, NumLaterSteps, StartFrame, StartFrame - LatestStateAtResim));
	}
	else if (Variant == EResimApply::ClosestAllowed)
	{
		/** Characterization: the newest older state is copied, stamped with the resimulation's first frame and flagged altered; the charge it carries is that of the older frame. */
		CheckNumbered(CaseId, 1, NumFirstStep == 1 && FirstStepStamp == StartFrame && bFirstReceived && bFirstAltered,
			FString::Printf(TEXT("first step, frame %d: %d states applied, stamped %d, flags 0x%x; pinned: one state, stamped with the frame of the first step, flagged received and altered"), StartFrame, NumFirstStep, FirstStepStamp, static_cast<uint32>(FirstStepFlags)));
		CheckNumbered(CaseId, 2, ServerStateAtLatest != nullptr && ServerStateAtStart != nullptr && FirstStepValue == *ServerStateAtLatest && *ServerStateAtLatest != *ServerStateAtStart,
			FString::Printf(TEXT("the state applied on frame %d holds charge %.1f; the server's state of frame %d, the newest the owner had received, holds %.1f and its state of frame %d holds %.1f; pinned: the older state's charge"),
				StartFrame, FirstStepValue, LatestStateAtResim, ServerStateAtLatest ? *ServerStateAtLatest : -1.0f, StartFrame, ServerStateAtStart ? *ServerStateAtStart : -1.0f));
		CheckNumbered(CaseId, 3, NumLaterSteps == 0, FString::Printf(TEXT("later steps: %d states applied; pinned: none"), NumLaterSteps));
	}
	else
	{
		CheckNumbered(CaseId, 1, NumLaterSteps == NumReceivedLaterFrames && NumLaterNotServerState == 0,
			FString::Printf(TEXT("later steps: %d states applied, %d of them not the server's received state of their frame; expected one on each of the %d frames up to frame %d the owner had a received state of when the resimulation began"),
				NumLaterSteps, NumLaterNotServerState, NumReceivedLaterFrames, LatestStateAtResim));
		int32 NumNoLongerReceived = 0;
		for (int32 Frame = StartFrame + 1; Frame <= LatestStateAtResim; ++Frame)
		{
			const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ true, Frame);
			NumNoLongerReceived += (Entry.bIsValid && (Entry.Flags & ReceivedFlag) != 0) ? 0 : 1;
		}
		LogValue(TEXT("ReceivedStatesNoLongerReceived"), NumNoLongerReceived);
		CheckNumbered(CaseId, 2, NumReceivedLaterFrames > 0 && NumNoLongerReceived == 0,
			FString::Printf(TEXT("after the resimulation %d of the %d states of frames %d to %d are no longer in the owner's history as received states; expected the resimulation to leave every received state in place"),
				NumNoLongerReceived, NumReceivedLaterFrames, StartFrame + 1, LatestStateAtResim));
	}

	RecorderHash.Add(StartFrame - LatestStateAtResim);
	RecorderHash.Add(NumFirstStep);
	RecorderHash.Add(static_cast<int32>(FirstStepFlags));
	RecorderHash.Add(static_cast<double>(FirstStepValue));
	RecorderHash.Add(NumLaterSteps);
	RecorderHash.Add(NumLaterNotServerState);
}

void FNetPhysFlowNpcStateSpec::RunStateCompare(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bCompareState, bool bOnObserver, bool bIncludeSimProxies)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bSetCompareFlags = true;
	Params.bCompareState = bCompareState;
	Params.bCompareStateIncludeSimProxies = bIncludeSimProxies;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ClientWorld = bOnObserver ? ObserverWorld : OwnerWorld;
	/** The legacy state answers a compare with "equal" unless the drive that built the predicted state says it compares the charge. */
	Host.SetPawnStateComparesCharge(Pawn, ClientWorld, true);
	FSampler Sampler(Fixture, Pawn);
	/** One steady move: the charge is full on every machine after a second, and a client that holds the last input it has predicts the pawn exactly, so nothing else asks for a resimulation. */
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = 0.2f;
	Sampler.Tick(75);

	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(ClientWorld);
	const int32 WrongFrame = Fixture.GetUpcomingServerFrame(ClientWorld);
	const float WrongCharge = 5.0f;
	Host.SetPawnCharge(Pawn, ClientWorld, WrongCharge);
	Sampler.Tick(40);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumResims = Fixture.GetRecorder().NumResims(ClientWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(ClientWorld, NumResimsBefore) : FNetPhysResimRow();
	LogValue(TEXT("ResimsBeforeWrongState"), NumResimsBefore);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ResimStartMinusWrongFrame"), NumResims > 0 ? Resim.StartServerFrame - WrongFrame : 0);
	CheckNumbered(CaseId, 1, NumResims == 1 && Resim.StartServerFrame > WrongFrame,
		FString::Printf(TEXT("after its charge was set wrong on frame %d the client resimulated %d times, the first from frame %d; expected one resimulation, from a frame after the wrong one"), WrongFrame, NumResims, Resim.StartServerFrame));

	/** The states the client predicted against the server's states of the same frames: the server's from the resimulation on. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> ClientRows = Host.GetPawnCallbackRows(Pawn, ClientWorld);
	const TMap<int32, float> ServerStates = GetStateValuesByStamp(ServerRows);
	TMap<int32, float> ClientLastStates;
	for (const FNetPhysPawnCallbackRow& Row : ClientRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::BuildState)
		{
			ClientLastStates.Add(Row.DataServerFrame, Row.Value);
		}
	}
	const int32 FirstFrameAfter = NumResims > 0 ? Resim.StartServerFrame + 1 : WrongFrame + 1;
	int32 NumCompared = 0;
	int32 NumDifferent = 0;
	for (int32 Frame = FirstFrameAfter; Frame <= ToFrame; ++Frame)
	{
		const float* ServerState = ServerStates.Find(Frame);
		const float* ClientState = ClientLastStates.Find(Frame);
		if (ServerState != nullptr && ClientState != nullptr)
		{
			++NumCompared;
			NumDifferent += *ServerState != *ClientState ? 1 : 0;
		}
	}
	LogValue(TEXT("StatesCompared"), NumCompared);
	LogValue(TEXT("StatesDifferent"), NumDifferent);
	CheckNumbered(CaseId, 2, NumCompared > 10 && NumDifferent == 0,
		FString::Printf(TEXT("of the %d frames from %d to %d that both the client and the server built a state for, the client's state differs from the server's on %d; expected the client's state to be the server's on every frame after the resimulation"),
			NumCompared, FirstFrameAfter, ToFrame, NumDifferent));

	RecorderHash.Add(NumResims);
	RecorderHash.Add(NumResims > 0 ? Resim.StartServerFrame - WrongFrame : 0);
	RecorderHash.Add(NumCompared);
	RecorderHash.Add(NumDifferent);
}

void FNetPhysFlowNpcStateSpec::RunCompareFlagSource(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, ECompareSource Source)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (Source == ECompareSource::CVarBeforeSpawn)
	{
		Options.CVars.Add({ TEXT("np2.Resim.CompareStateToTriggerRewind"), TEXT("1") });
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	if (Source == ECompareSource::SettingsAsset)
	{
		Params.bHasSettings = true;
		Params.Settings.bOverrideCompareState = true;
		Params.Settings.bCompareState = true;
	}
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(20);
	if (Source == ECompareSource::CVarAfterSpawn)
	{
		Fixture.GetSettings().SetInt(TEXT("np2.Resim.CompareStateToTriggerRewind"), 1);
	}
	else if (Source == ECompareSource::SetterAtRuntime)
	{
		Host.SetPawnCompareFlags(Pawn, OwnerWorld, /*bCompareInput*/ false, /*bCompareState*/ true, /*bCompareStateIncludeSimProxies*/ false);
	}
	Sampler.Tick(10);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Sampler.Tick(30);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 1;
	const int32 NumFrames = ToFrame - FromFrame + 1;

	/** A client builds a state of its own on a step exactly when its compare-state flag is on: that is what a server state is compared with. */
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const int32 NumOwnerStates = NpcRows::Count(OwnerRows, ENetPhysPawnCallback::BuildState, NpcRows::EStep::Forward, FromFrame, ToFrame);
	const int32 NumObserverStates = NpcRows::Count(ObserverRows, ENetPhysPawnCallback::BuildState, NpcRows::EStep::Any);
	LogValue(TEXT("OwnerFrames"), NumFrames);
	LogValue(TEXT("OwnerStatesBuilt"), NumOwnerStates);
	LogValue(TEXT("ObserverStatesBuilt"), NumObserverStates);
	const bool bExpectEffect = Source != ECompareSource::CVarAfterSpawn;
	const int32 NumExpectedStates = bExpectEffect ? NumFrames : 0;
	const TCHAR* SourceName = Source == ECompareSource::CVarAfterSpawn ? TEXT("the console variable set after the pawn spawned") : (Source == ECompareSource::CVarBeforeSpawn ? TEXT("the console variable set before the pawn spawned")
		: (Source == ECompareSource::SetterAtRuntime ? TEXT("the setter called on the owner at runtime") : TEXT("the override of the pawn's settings asset")));
	CheckNumbered(CaseId, 1, NumFrames > 0 && NumOwnerStates == NumExpectedStates,
		FString::Printf(TEXT("compare-state from %s: the owner built %d predicted states on %d frames; expected %d"), SourceName, NumOwnerStates, NumFrames, NumExpectedStates));
	CheckNumbered(CaseId, 2, NumObserverStates == 0,
		FString::Printf(TEXT("the observer built %d predicted states; expected none, the flag for simulated proxies is off"), NumObserverStates));

	RecorderHash.Add(NumOwnerStates - NumFrames);
	RecorderHash.Add(NumObserverStates);
}

void FNetPhysFlowNpcStateSpec::LoseServerPackets(UE::NetPhysics::Tests::NpcFlow::FSampler& Sampler, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumLost, int32& OutNumMissing, int32& OutNumJudged)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	StateLoss::LoseServerPackets(Fixture, Sampler, Pawn, ServerWorld, OwnerWorld, NumLost, OutNumMissing, OutNumJudged);
}

void FNetPhysFlowNpcStateSpec::RunStateLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, int32 RedundantStates)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	if (RedundantStates > 0)
	{
		Params.bHasSettings = true;
		Params.Settings.bOverrideRedundantStates = true;
		Params.Settings.RedundantStates = RedundantStates;
	}
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	FSampler Sampler(Fixture, Pawn);
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = 0.2f;
	Sampler.Tick(60);
	const int32 DistanceBefore = Sampler.Last().ServerUpcomingFrame - Sampler.Last().Owner.LatestReceivedStateServerFrame;

	/** The states the server stamped while its packets were lost are in no later packet unless it sends redundant ones. */
	int32 NumMissingAfterTwo = 0;
	int32 NumJudgedAfterTwo = 0;
	LoseServerPackets(Sampler, Pawn, 2, NumMissingAfterTwo, NumJudgedAfterTwo);
	Sampler.Tick(20);
	int32 NumMissingAfterFour = 0;
	int32 NumJudgedAfterFour = 0;
	LoseServerPackets(Sampler, Pawn, 4, NumMissingAfterFour, NumJudgedAfterFour);
	const int32 DistanceAfter = Sampler.Last().ServerUpcomingFrame - Sampler.Last().Owner.LatestReceivedStateServerFrame;
	LogValue(TEXT("StatesPerUpdate"), RedundantStates + 1);
	LogValue(TEXT("MissingAfterTwoLost"), NumMissingAfterTwo);
	LogValue(TEXT("MissingAfterFourLost"), NumMissingAfterFour);
	LogValue(TEXT("FramesBehindServerBefore"), DistanceBefore);
	LogValue(TEXT("FramesBehindServerAfter"), DistanceAfter);

	const int32 ExpectedAfterTwo = FMath::Max(2 - RedundantStates, 0);
	const int32 ExpectedAfterFour = FMath::Max(4 - RedundantStates, 0);
	CheckNumbered(CaseId, 1, NumMissingAfterTwo == ExpectedAfterTwo,
		FString::Printf(TEXT("%d states per update, the server's packets of 2 frames lost: the owner's state history lacks %d of the %d frames around the loss; expected %d"), RedundantStates + 1, NumMissingAfterTwo, NumJudgedAfterTwo, ExpectedAfterTwo));
	CheckNumbered(CaseId, 2, NumMissingAfterFour == ExpectedAfterFour,
		FString::Printf(TEXT("%d states per update, the server's packets of 4 frames lost: the owner's state history lacks %d of the %d frames around the loss; expected %d"), RedundantStates + 1, NumMissingAfterFour, NumJudgedAfterFour, ExpectedAfterFour));
	CheckNumbered(CaseId, 3, DistanceAfter == DistanceBefore,
		FString::Printf(TEXT("twelve frames after the loss the owner's latest received state frame is %d frames behind the server, before the loss %d; expected the same: the next state that arrives brings the owner up to date"), DistanceAfter, DistanceBefore));

	RecorderHash.Add(NumMissingAfterTwo);
	RecorderHash.Add(NumMissingAfterFour);
	RecorderHash.Add(DistanceAfter - DistanceBefore);
}

void FNetPhysFlowNpcStateSpec::RunRuntimeStateApply(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bApplyAtRuntime)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.ApplySimProxyStateAtRuntime"), bApplyAtRuntime ? TEXT("1") : TEXT("0") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	/** Judged while the charge still grows by one per driven frame, so the state of every frame has a value of its own. */
	Sampler.Tick(12);
	const int32 FirstSample = Sampler.Num();
	Sampler.Tick(14);

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const TMap<int32, float> ServerStates = GetStateValuesByStamp(ServerRows);

	/** Per engine frame of the window the observer steps one frame: the state applied on it against the newest state the observer had received by then. */
	int32 NumFrames = 0;
	int32 NumFramesWithoutOneState = 0;
	int32 NumStatesApplied = 0;
	int32 NumNotNewestState = 0;
	int32 NumNotStampedWithStep = 0;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const FFrameSample& Sample = Sampler[Index];
		const int32 StepFrame = Sample.ObserverUpcomingFrame - 1;
		++NumFrames;
		int32 NumOnFrame = 0;
		for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
		{
			if (Row.Kind == ENetPhysPawnCallback::ApplyState && !Row.bIsResim && Row.ServerFrame == StepFrame)
			{
				++NumOnFrame;
				++NumStatesApplied;
				const float* NewestState = ServerStates.Find(Sample.Observer.LatestReceivedStateServerFrame);
				NumNotNewestState += (NewestState != nullptr && *NewestState == Row.Value) ? 0 : 1;
				NumNotStampedWithStep += Row.DataServerFrame == StepFrame ? 0 : 1;
			}
		}
		NumFramesWithoutOneState += NumOnFrame == 1 ? 0 : 1;
	}
	const int32 NumOwnerForwardStates = NpcRows::Count(OwnerRows, ENetPhysPawnCallback::ApplyState, NpcRows::EStep::Forward);
	const int32 NumServerStates = NpcRows::Count(ServerRows, ENetPhysPawnCallback::ApplyState, NpcRows::EStep::Any);
	LogValue(TEXT("ObserverFrames"), NumFrames);
	LogValue(TEXT("ObserverStatesApplied"), NumStatesApplied);
	LogValue(TEXT("ObserverStatesNotNewest"), NumNotNewestState);
	LogValue(TEXT("ObserverStatesNotStampedWithStep"), NumNotStampedWithStep);

	CheckNumbered(CaseId, 1, NumFrames > 0 && NumFramesWithoutOneState == 0,
		FString::Printf(TEXT("the observer applied %d states outside a resimulation on %d frames, %d frames without exactly one; expected one on every step"), NumStatesApplied, NumFrames, NumFramesWithoutOneState));
	CheckNumbered(CaseId, 2, NumStatesApplied > 0 && NumNotNewestState == 0,
		FString::Printf(TEXT("%d of the %d states the observer applied do not hold the charge of the newest state it had received; expected the newest received state again on every step (%d are stamped with another frame than the step's)"),
			NumNotNewestState, NumStatesApplied, NumNotStampedWithStep));
	CheckNumbered(CaseId, 3, NumOwnerForwardStates == 0 && NumServerStates == 0,
		FString::Printf(TEXT("the owner applied %d states outside a resimulation and the server %d; expected none: the setting is for simulated proxies"), NumOwnerForwardStates, NumServerStates));

	RecorderHash.Add(NumFramesWithoutOneState);
	RecorderHash.Add(NumStatesApplied - NumFrames);
	RecorderHash.Add(NumNotNewestState);
	RecorderHash.Add(NumNotStampedWithStep);
}

void FNetPhysFlowNpcStateSpec::RunFrozenInResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bBubble)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.Enable"), bBubble ? TEXT("1") : TEXT("0") });
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.FreezeMode"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.MaxNumTriesForResimBubbleGrowth"), TEXT("3") });
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.IncludeKinematicParticlesInBubbleGrowth"), TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** A body the owner is corrected for, and the pawn 20 m from it: outside the bubble a resimulation of that body's correction covers. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.Location = FVector(0.0, 2000.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!NpcRows::WaitForPawn(*this, Pawn, /*bHasOwner*/ true))
	{
		return;
	}
	FSampler Sampler(Fixture, Pawn);
	/** A light steady move: the pawn has an input and a state on every frame and stays where it is. */
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = 0.05f;
	Sampler.Tick(60);

	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(0.0, 50.0, 0.0));
	Sampler.Tick(60);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore) : FNetPhysResimRow();
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), NumResims == 1 && Resim.NumSteps >= 2,
		FString::Printf(TEXT("the owner resimulated %d times for the body it was moved 50 cm for, the first over %d steps; the case needs one resimulation of at least two steps"), NumResims, Resim.NumSteps)))
	{
		return;
	}

	/** The pawn's particle on each resimulated step, and what its component called on those steps. */
	int32 NumFrozenSteps = 0;
	for (int32 StepIndex = 0; StepIndex < Resim.NumSteps; ++StepIndex)
	{
		FNetPhysStateRow Row;
		const bool bFound = Fixture.GetRecorder().FindState(OwnerWorld, Pawn.Index, Resim.StartServerFrame + StepIndex, ENetPhysPass::Last, Row);
		NumFrozenSteps += (bFound && Row.Pass > 0 && Row.ResimType == 2) ? 1 : 0;
	}
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumStates = 0;
	int32 NumInputs = 0;
	int32 NumSimulates = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.bIsResim && Row.LocalFrame >= Resim.StartLocalFrame && Row.LocalFrame < Resim.StartLocalFrame + Resim.NumSteps)
		{
			NumStates += Row.Kind == ENetPhysPawnCallback::ApplyState ? 1 : 0;
			NumInputs += Row.Kind == ENetPhysPawnCallback::ApplyInput ? 1 : 0;
			NumSimulates += Row.Kind == ENetPhysPawnCallback::Simulate ? 1 : 0;
		}
	}
	LogValue(TEXT("PawnFrozenSteps"), NumFrozenSteps);
	LogValue(TEXT("StatesAppliedInResim"), NumStates);
	LogValue(TEXT("InputsAppliedInResim"), NumInputs);
	LogValue(TEXT("SimulatesInResim"), NumSimulates);
	CheckNumbered(CaseId, 1, NumFrozenSteps == Resim.NumSteps,
		FString::Printf(TEXT("the pawn's particle is frozen on %d of the %d resimulated steps; expected every one: it is outside the bubble"), NumFrozenSteps, Resim.NumSteps));
	CheckNumbered(CaseId, 2, NumStates == 0 && NumInputs == 0,
		FString::Printf(TEXT("in the resimulation the pawn's component applied %d states and %d inputs; expected none while its particle is frozen"), NumStates, NumInputs));
	CheckNumbered(CaseId, 3, NumSimulates == Resim.NumSteps,
		FString::Printf(TEXT("the pawn's own sim callback ran on %d of the %d resimulated steps; expected every one: only the component's applies are held back"), NumSimulates, Resim.NumSteps));

	RecorderHash.Add(Resim.NumSteps);
	RecorderHash.Add(NumFrozenSteps);
	RecorderHash.Add(NumStates);
	RecorderHash.Add(NumInputs);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
