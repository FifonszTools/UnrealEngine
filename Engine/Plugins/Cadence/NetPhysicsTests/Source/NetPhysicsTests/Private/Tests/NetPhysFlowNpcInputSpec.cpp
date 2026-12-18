// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#include <limits>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcInput: the input of a network physics component from the owner to the server and on to the observers: loss, merge, validation, decay, and what a resimulation applies. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcInputSpec, "Flow.NpcInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunNoLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bDropOwnerPackets);
	void RunBeforeOffset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bHandshake, bool bYoungServer);
	void RunHoles(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeReturnToOwner, int32 NumFramesBeforeLoss);
	void RunCompareInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bCompareInput);
	void RunNoExtrapolation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunLateInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunObserverRuntimeInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bApplyAtRuntime);
	void RunObserverGap(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bApplyInsteadOfMerge);
	void RunOwnerResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bWithHole);

	/** What decides the decay of an input a simulated proxy reuses. */
	enum class EDecay : uint8
	{
		/** The curve of the settings asset over the steps of the resimulation past the newest input. */
		Curve,
		/** The curve over a set time. */
		SetTime,
		/** No settings asset: no curve. */
		NoAsset,
		/** The curve, scaled by how far the client predicts ahead of the newest state. */
		LagScaled,
		/** A fixed amount on every step outside a resimulation. */
		Runtime,
	};
	void RunDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EDecay Variant);

	/** Where the server validates a received input. */
	enum class EValidation : uint8
	{
		LegacyPhysicsThread,
		LegacyGameThread,
		PayloadInternal,
		PayloadBoth,
	};
	/** Whose view of a clamped input a validation case judges. */
	enum class EValidationJudge : uint8
	{
		Server,
		Owner,
		Observer,
	};
	void DefineValidationCases(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdBase, const TCHAR* Name, EValidation Variant);
	void RunValidation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EValidation Variant, EValidationJudge Judge);
	void RunFirstBatches(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunResimOnInputReceive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bTriggerResim);
	void RunRemoteInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bSendAllUnsent);
	void RunInputOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunConsumerDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunStepsPerFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, float FrameScale);
	void RunSustainedLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunCountAtSixteen(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunFarFutureFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunHostileClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bFarFutureFrame, bool bJudgeOtherClientsPrediction);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	/** How the inputs the server applied over a loss window sit against its hole frames. */
	struct FHoleJudgement
	{
		int32 NumFrames = 0;
		int32 NumWithoutApply = 0;
		/** Hole frames whose applied input is not flagged altered and not received. */
		int32 NumHolesNotAltered = 0;
		/** Hole frames whose applied input is neither the previous frame's value nor an interpolation. */
		int32 NumHolesNotHeldOrInterpolated = 0;
		/** Frames that are no hole and whose applied input is neither the owner's own nor one a late input was merged into. */
		int32 NumOthersNotOwners = 0;
	};
	FHoleJudgement JudgeHoles(const TArray<FNetPhysPawnCallbackRow>& ServerRows, const TArray<FNetPhysPawnCallbackRow>& OwnerRows, const UE::NetPhysics::Tests::NpcFlow::FLossWindow& Window) const;
	/** The fixture options of a loss case: the number of inputs per message is fixed, so the redundancy is known. */
	UE::NetPhysics::Tests::FNetPhysFixtureOptions MakeLossOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context) const;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcInputSpec)

void FNetPhysFlowNpcInputSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);

		DefineValidationCases(Context, TEXT("INP-12"), TEXT("legacy, on the physics thread"), EValidation::LegacyPhysicsThread);
		DefineValidationCases(Context, TEXT("INP-12g"), TEXT("legacy, on the game thread"), EValidation::LegacyGameThread);
		DefineValidationCases(Context, TEXT("INP-12p"), TEXT("payload, internal"), EValidation::PayloadInternal);
		DefineValidationCases(Context, TEXT("INP-12e"), TEXT("payload, internal and external"), EValidation::PayloadBoth);

		/** The legacy model only: the payload model has no send-all-unsent mode. */
		Case(TEXT("INP-16b Remote inputs, every unsent input sent on, legacy"), [this, Context]()
		{
			RunRemoteInputs(Context, TEXT("INP-16b"), ENetPhysPawnModel::Legacy, /*bSendAllUnsent*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("INP-17 Input-only registration end to end"), [this, Context]()
		{
			RunInputOnly(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("INP-18 Legacy consumer destroyed while its input is recorded"), [this, Context]()
		{
			RunConsumerDestroyed(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowNpcInputSpec::DefineValidationCases(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdBase, const TCHAR* Name, EValidation Variant)
{
	using namespace UE::NetPhysics::Tests;

	const FString ServerId = IdBase;
	Case(FString::Printf(TEXT("%s Server validation clamps an out-of-range input, %s"), *ServerId, Name), [this, Context, ServerId, Variant]()
	{
		RunValidation(Context, ServerId, Variant, EValidationJudge::Server);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnerId = FString::Printf(TEXT("%so"), IdBase);
	Case(FString::Printf(TEXT("%s Server validation clamps an out-of-range input, the owner ends with the clamped value, %s"), *OwnerId, Name), [this, Context, OwnerId, Variant]()
	{
		RunValidation(Context, OwnerId, Variant, EValidationJudge::Owner);
	}, ENetPhysHostCapability::Pawn);

	const FString ObserverId = FString::Printf(TEXT("%ss"), IdBase);
	Case(FString::Printf(TEXT("%s Server validation clamps an out-of-range input, observers end with the clamped value, %s"), *ObserverId, Name), [this, Context, ObserverId, Variant]()
	{
		RunValidation(Context, ObserverId, Variant, EValidationJudge::Observer);
	}, ENetPhysHostCapability::Pawn);
}

void FNetPhysFlowNpcInputSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString NoLossId = FString::Printf(TEXT("INP-01%s"), *Suffix);
	Case(FString::Printf(TEXT("%s No loss, %s"), *NoLossId, *ModelName), [this, Context, NoLossId, Model]()
	{
		RunNoLoss(Context, NoLossId, Model, /*bDropOwnerPackets*/ false);
	}, ENetPhysHostCapability::Pawn);

	/** The transport off: with every packet of the owner lost the server has nothing of the owner's to apply. */
	Control(NoLossId, { *FString::Printf(TEXT("%s.1"), *NoLossId), *FString::Printf(TEXT("%s.2"), *NoLossId) }, [this, Context, NoLossId, Model]()
	{
		RunNoLoss(Context, NoLossId, Model, /*bDropOwnerPackets*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString HolesId = FString::Printf(TEXT("INP-02%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Consecutive input packets lost, %s"), *HolesId, *ModelName), [this, Context, HolesId, Model]()
	{
		RunHoles(Context, HolesId, Model, /*bJudgeReturnToOwner*/ false, /*NumFramesBeforeLoss*/ 90);
	}, ENetPhysHostCapability::Pawn);

	const FString ReturnId = FString::Printf(TEXT("INP-02b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Consecutive input packets lost, the altered inputs return to the owner, %s"), *ReturnId, *ModelName), [this, Context, ReturnId, Model]()
	{
		RunHoles(Context, ReturnId, Model, /*bJudgeReturnToOwner*/ true, /*NumFramesBeforeLoss*/ 90);
	}, ENetPhysHostCapability::Pawn);

	/** One frame later: the altered frames fall on the other slots of the updates that return them. */
	const FString ReturnOddId = FString::Printf(TEXT("INP-02c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Consecutive input packets lost one frame later, the altered inputs return to the owner, %s"), *ReturnOddId, *ModelName), [this, Context, ReturnOddId, Model]()
	{
		RunHoles(Context, ReturnOddId, Model, /*bJudgeReturnToOwner*/ true, /*NumFramesBeforeLoss*/ 91);
	}, ENetPhysHostCapability::Pawn);

	const FString CompareInputId = FString::Printf(TEXT("INP-03%s"), *Suffix);
	Case(FString::Printf(TEXT("%s A hole with compare-input on, %s"), *CompareInputId, *ModelName), [this, Context, CompareInputId, Model]()
	{
		RunCompareInput(Context, CompareInputId, Model, /*bCompareInput*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** Compare-input off: the altered input reaches the owner and nothing compares it. */
	Control(CompareInputId, { *FString::Printf(TEXT("%s.1"), *CompareInputId), *FString::Printf(TEXT("%s.2"), *CompareInputId) }, [this, Context, CompareInputId, Model]()
	{
		RunCompareInput(Context, CompareInputId, Model, /*bCompareInput*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString NoExtrapolationId = FString::Printf(TEXT("INP-04%s"), *Suffix);
	Case(FString::Printf(TEXT("%s A hole with input extrapolation off, %s"), *NoExtrapolationId, *ModelName), [this, Context, NoExtrapolationId, Model]()
	{
		RunNoExtrapolation(Context, NoExtrapolationId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString LateInputId = FString::Printf(TEXT("INP-05%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Input arriving after the server used its frame, %s"), *LateInputId, *ModelName), [this, Context, LateInputId, Model]()
	{
		RunLateInput(Context, LateInputId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString RuntimeInputId = FString::Printf(TEXT("INP-08%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer runtime input apply on, %s"), *RuntimeInputId, *ModelName), [this, Context, RuntimeInputId, Model]()
	{
		RunObserverRuntimeInput(Context, RuntimeInputId, Model, /*bApplyAtRuntime*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString RuntimeInputOffId = FString::Printf(TEXT("INP-08b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer runtime input apply off, %s"), *RuntimeInputOffId, *ModelName), [this, Context, RuntimeInputOffId, Model]()
	{
		RunObserverRuntimeInput(Context, RuntimeInputOffId, Model, /*bApplyAtRuntime*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString GapMergeId = FString::Printf(TEXT("INP-09%s"), *Suffix);
	Case(FString::Printf(TEXT("%s A gap in the inputs an observer applies, merged, %s"), *GapMergeId, *ModelName), [this, Context, GapMergeId, Model]()
	{
		RunObserverGap(Context, GapMergeId, Model, /*bApplyInsteadOfMerge*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString GapApplyId = FString::Printf(TEXT("INP-09b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s A gap in the inputs an observer applies, each applied, %s"), *GapApplyId, *ModelName), [this, Context, GapApplyId, Model]()
	{
		RunObserverGap(Context, GapApplyId, Model, /*bApplyInsteadOfMerge*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnerResimId = FString::Printf(TEXT("INP-10%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Owner resimulation, %s"), *OwnerResimId, *ModelName), [this, Context, OwnerResimId, Model]()
	{
		RunOwnerResim(Context, OwnerResimId, Model, /*bWithHole*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnerResimHoleId = FString::Printf(TEXT("INP-10b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Owner resimulation across an input the server altered, %s"), *OwnerResimHoleId, *ModelName), [this, Context, OwnerResimHoleId, Model]()
	{
		RunOwnerResim(Context, OwnerResimHoleId, Model, /*bWithHole*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString DecayId = FString::Printf(TEXT("INP-11%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer resimulation past its newest input, decay by the curve, %s"), *DecayId, *ModelName), [this, Context, DecayId, Model]()
	{
		RunDecay(Context, DecayId, Model, EDecay::Curve);
	}, ENetPhysHostCapability::Pawn);

	const FString DecaySetTimeId = FString::Printf(TEXT("INP-11b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer resimulation past its newest input, decay over a set time, %s"), *DecaySetTimeId, *ModelName), [this, Context, DecaySetTimeId, Model]()
	{
		RunDecay(Context, DecaySetTimeId, Model, EDecay::SetTime);
	}, ENetPhysHostCapability::Pawn);

	const FString DecayNoAssetId = FString::Printf(TEXT("INP-11c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer resimulation past its newest input, no settings asset, %s"), *DecayNoAssetId, *ModelName), [this, Context, DecayNoAssetId, Model]()
	{
		RunDecay(Context, DecayNoAssetId, Model, EDecay::NoAsset);
	}, ENetPhysHostCapability::Pawn);

	const FString DecayLagId = FString::Printf(TEXT("INP-11d%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer resimulation past its newest input, decay scaled by lag, %s"), *DecayLagId, *ModelName), [this, Context, DecayLagId, Model]()
	{
		RunDecay(Context, DecayLagId, Model, EDecay::LagScaled);
	}, ENetPhysHostCapability::Pawn);

	const FString DecayRuntimeId = FString::Printf(TEXT("INP-11e%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer runtime input decay, %s"), *DecayRuntimeId, *ModelName), [this, Context, DecayRuntimeId, Model]()
	{
		RunDecay(Context, DecayRuntimeId, Model, EDecay::Runtime);
	}, ENetPhysHostCapability::Pawn);

	const FString FirstBatchesId = FString::Printf(TEXT("INP-14%s"), *Suffix);
	Case(FString::Printf(TEXT("%s First batches after spawn, %s"), *FirstBatchesId, *ModelName), [this, Context, FirstBatchesId, Model]()
	{
		RunFirstBatches(Context, FirstBatchesId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimOnReceiveId = FString::Printf(TEXT("INP-15%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Observer resimulation when an input is received, %s"), *ResimOnReceiveId, *ModelName), [this, Context, ResimOnReceiveId, Model]()
	{
		RunResimOnInputReceive(Context, ResimOnReceiveId, Model, /*bTriggerResim*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** The setting off, the default: a received input alone asks for nothing. */
	Control(ResimOnReceiveId, { *FString::Printf(TEXT("%s.1"), *ResimOnReceiveId), *FString::Printf(TEXT("%s.2"), *ResimOnReceiveId) }, [this, Context, ResimOnReceiveId, Model]()
	{
		RunResimOnInputReceive(Context, ResimOnReceiveId, Model, /*bTriggerResim*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString RemoteInputsId = FString::Printf(TEXT("INP-16%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Remote inputs, a fixed number per update, %s"), *RemoteInputsId, *ModelName), [this, Context, RemoteInputsId, Model]()
	{
		RunRemoteInputs(Context, RemoteInputsId, Model, /*bSendAllUnsent*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString TwoStepsId = FString::Printf(TEXT("INP-19%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Two physics steps in one game frame, %s"), *TwoStepsId, *ModelName), [this, Context, TwoStepsId, Model]()
	{
		RunStepsPerFrame(Context, TwoStepsId, Model, /*FrameScale*/ 2.0f);
	}, ENetPhysHostCapability::Pawn);

	const FString ZeroStepsId = FString::Printf(TEXT("INP-19b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Game frames without a physics step, %s"), *ZeroStepsId, *ModelName), [this, Context, ZeroStepsId, Model]()
	{
		RunStepsPerFrame(Context, ZeroStepsId, Model, /*FrameScale*/ 0.5f);
	}, ENetPhysHostCapability::Pawn);

	const FString SustainedLossId = FString::Printf(TEXT("INP-06%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Sustained loss, %s"), *SustainedLossId, *ModelName), [this, Context, SustainedLossId, Model]()
	{
		RunSustainedLoss(Context, SustainedLossId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString SixteenId = FString::Printf(TEXT("INP-06b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Sustained loss at 180 steps a second, the count at its cap of 16, %s"), *SixteenId, *ModelName), [this, Context, SixteenId, Model]()
	{
		RunCountAtSixteen(Context, SixteenId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString FarFutureId = FString::Printf(TEXT("INP-13%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Hostile client, an input stamped far in the future, %s"), *FarFutureId, *ModelName), [this, Context, FarFutureId, Model]()
	{
		RunFarFutureFrame(Context, FarFutureId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString HostileId = FString::Printf(TEXT("INP-13b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Hostile client, moves that are not finite, another client's pawn stays correct, %s"), *HostileId, *ModelName), [this, Context, HostileId, Model]()
	{
		RunHostileClient(Context, HostileId, Model, /*bFarFutureFrame*/ false, /*bJudgeOtherClientsPrediction*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString HostileFarId = FString::Printf(TEXT("INP-13c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Hostile client, an input stamped far in the future, another client's pawn stays correct, %s"), *HostileFarId, *ModelName), [this, Context, HostileFarId, Model]()
	{
		RunHostileClient(Context, HostileFarId, Model, /*bFarFutureFrame*/ true, /*bJudgeOtherClientsPrediction*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString HostilePredictionId = FString::Printf(TEXT("INP-13d%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Hostile client, an input stamped far in the future, another client's prediction of its own pawn, %s"), *HostilePredictionId, *ModelName), [this, Context, HostilePredictionId, Model]()
	{
		RunHostileClient(Context, HostilePredictionId, Model, /*bFarFutureFrame*/ true, /*bJudgeOtherClientsPrediction*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString BeforeOffsetId = FString::Printf(TEXT("INP-07%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Before the tick offset is assigned, %s"), *BeforeOffsetId, *ModelName), [this, Context, BeforeOffsetId, Model]()
	{
		RunBeforeOffset(Context, BeforeOffsetId, Model, /*bHandshake*/ false, /*bYoungServer*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString YoungServerId = FString::Printf(TEXT("INP-07b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Before the tick offset is assigned, on a server younger than its input history, %s"), *YoungServerId, *ModelName), [this, Context, YoungServerId, Model]()
	{
		RunBeforeOffset(Context, YoungServerId, Model, /*bHandshake*/ false, /*bYoungServer*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** The handshake on: the owner gets its offset and sends. */
	Control(BeforeOffsetId, { *FString::Printf(TEXT("%s.1"), *BeforeOffsetId), *FString::Printf(TEXT("%s.3"), *BeforeOffsetId) }, [this, Context, BeforeOffsetId, Model]()
	{
		RunBeforeOffset(Context, BeforeOffsetId, Model, /*bHandshake*/ true, /*bYoungServer*/ false);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowNpcInputSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

void FNetPhysFlowNpcInputSpec::RunNoLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bDropOwnerPackets)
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
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(60);

	/** The control loses the owner's packets of 20 frames, fewer than the server's input history holds, so the server still has an input to extrapolate from on every frame. */
	const int32 NumJudgedFrames = 120;
	Fixture.SetDropPackets(OwnerWorld, bDropOwnerPackets);
	Sampler.Tick(20);
	Fixture.SetDropPackets(OwnerWorld, false);
	Sampler.Tick(NumJudgedFrames - 10);

	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 FromFrame = ToFrame - NumJudgedFrames + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FromFrame, ToFrame);
	LogValue(TEXT("ServerFrames"), Comparison.NumServerFrames);
	LogValue(TEXT("Equal"), Comparison.NumEqual);
	CheckNumbered(CaseId, 1, Comparison.NumServerFrames == NumJudgedFrames && Comparison.NumEqual == NumJudgedFrames,
		FString::Printf(TEXT("server frames %d to %d: %s; expected the owner's input of the same frame on every one of the %d frames"), FromFrame, ToFrame, *NpcRows::DescribeInputs(Comparison), NumJudgedFrames));

	const int32 NumAltered = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame, AlteredFlag, 0);
	LogValue(TEXT("Altered"), NumAltered);
	LogValue(TEXT("NotReceived"), Comparison.NumNotReceived);
	CheckNumbered(CaseId, 2, NumAltered == 0 && Comparison.NumNotReceived == 0,
		FString::Printf(TEXT("of the inputs the server applied on frames %d to %d, %d carry the altered flag and %d lack the received flag; expected none: nothing was lost, so nothing is extrapolated"), FromFrame, ToFrame, NumAltered, Comparison.NumNotReceived));

	const int32 NumFramesWithoutOneApply = NpcRows::CountFramesWithoutExactlyOne(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame);
	const int32 NumFramesWithoutOneBuild = NpcRows::CountFramesWithoutExactlyOne(OwnerRows, ENetPhysPawnCallback::BuildInput, FromFrame, ToFrame);
	CheckNumbered(CaseId, 3, NumFramesWithoutOneApply == 0 && NumFramesWithoutOneBuild == 0,
		FString::Printf(TEXT("%d of %d server frames have no input applied on the server or more than one, and %d have no input built by the owner or more than one; expected exactly one each"), NumFramesWithoutOneApply, NumJudgedFrames, NumFramesWithoutOneBuild));

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumAltered);
	RecorderHash.Add(NumFramesWithoutOneApply);
}

void FNetPhysFlowNpcInputSpec::RunBeforeOffset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bHandshake, bool bYoungServer)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bHandshake)
	{
		/** The handshake that assigns the tick offset never runs: the state a client is in before its first sync, held for the whole case. */
		Options.CVars.Add({ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("0") });
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	if (!bYoungServer)
	{
		/** The server has stepped more frames than its input history holds: no slot of the history can pass for a frame it never held. */
		Fixture.TickPhysicsFrames(45);
	}
	LogValue(TEXT("ServerFrameAtSpawn"), Fixture.GetUpcomingServerFrame(ServerWorld));
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")) || (bHandshake && !Fixture.TickUntilSynced()))
	{
		return;
	}

	const int32 FromOwnerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 2;
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);
	const int32 ToOwnerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 1;
	const int32 NumOwnerFrames = ToOwnerFrame - FromOwnerFrame + 1;

	const bool bOffsetAssigned = Fixture.IsTickOffsetAssigned(OwnerClient);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);

	/** A validation row is the server's physics thread being handed an input of the owner's, and the received flag on an applied input says the same. */
	const int32 NumValidations = NpcRows::Count(ServerRows, ENetPhysPawnCallback::ValidateInput, NpcRows::EStep::Any);
	const int32 NumReceivedApplied = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, MIN_int32, MAX_int32, ReceivedFlag, 0);
	const int32 ServerLatestInputFrame = Sampler.Last().Server.InputHistoryLatestServerFrame;
	LogValue(TEXT("OffsetAssigned"), bOffsetAssigned ? 1.0 : 0.0);
	LogValue(TEXT("ServerValidations"), NumValidations);
	LogValue(TEXT("ServerReceivedInputsApplied"), NumReceivedApplied);
	LogValue(TEXT("ServerLatestInputFrame"), ServerLatestInputFrame);
	CheckNumbered(CaseId, 1, !bOffsetAssigned && NumValidations == 0 && NumReceivedApplied == 0,
		FString::Printf(TEXT("the owner's tick offset is %s; in 90 frames the server validated %d inputs of the owner and applied %d received inputs; expected no offset and none of either: the owner sends nothing before its offset is assigned"),
			bOffsetAssigned ? TEXT("assigned") : TEXT("not assigned"), NumValidations, NumReceivedApplied));

	const int32 NumBuilt = NpcRows::Count(OwnerRows, ENetPhysPawnCallback::BuildInput, NpcRows::EStep::Forward, FromOwnerFrame, ToOwnerFrame);
	const int32 NumFramesWithoutOneBuild = NpcRows::CountFramesWithoutExactlyOne(OwnerRows, ENetPhysPawnCallback::BuildInput, FromOwnerFrame, ToOwnerFrame);
	LogValue(TEXT("OwnerInputsBuilt"), NumBuilt);
	CheckNumbered(CaseId, 2, NumOwnerFrames > 0 && NumBuilt == NumOwnerFrames && NumFramesWithoutOneBuild == 0,
		FString::Printf(TEXT("the owner built %d inputs on its %d frames (%d frames without exactly one); expected one per frame: it builds and records its input whether or not it may send"), NumBuilt, NumOwnerFrames, NumFramesWithoutOneBuild));

	const int32 NumServerApplied = NpcRows::Count(ServerRows, ENetPhysPawnCallback::ApplyInput, NpcRows::EStep::Forward);
	LogValue(TEXT("ServerInputsApplied"), NumServerApplied);
	CheckNumbered(CaseId, 3, NumServerApplied == 0 && ServerLatestInputFrame == INDEX_NONE,
		FString::Printf(TEXT("the server applied %d inputs and its input history ends at frame %d; expected none applied and an empty history: it has nothing to extrapolate from"), NumServerApplied, ServerLatestInputFrame));

	RecorderHash.Add(bOffsetAssigned ? 1 : 0);
	RecorderHash.Add(NumValidations);
	RecorderHash.Add(NumReceivedApplied);
	RecorderHash.Add(NumBuilt - NumOwnerFrames);
	RecorderHash.Add(NumServerApplied);
}

UE::NetPhysics::Tests::FNetPhysFixtureOptions FNetPhysFlowNpcInputSpec::MakeLossOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context) const
{
	UE::NetPhysics::Tests::FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.Enabled"), TEXT("0") });
	return Options;
}

FNetPhysFlowNpcInputSpec::FHoleJudgement FNetPhysFlowNpcInputSpec::JudgeHoles(const TArray<FNetPhysPawnCallbackRow>& ServerRows, const TArray<FNetPhysPawnCallbackRow>& OwnerRows, const UE::NetPhysics::Tests::NpcFlow::FLossWindow& Window) const
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FHoleJudgement Judgement;
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
	float PreviousValue = 0.0f;
	bool bHasPrevious = false;
	for (int32 Frame = Window.FromFrame; Frame <= Window.ToFrame; ++Frame)
	{
		++Judgement.NumFrames;
		const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Frame);
		if (Applied == nullptr)
		{
			++Judgement.NumWithoutApply;
			continue;
		}
		const bool bAltered = (Applied->Flags & AlteredFlag) != 0;
		const bool bReceived = (Applied->Flags & ReceivedFlag) != 0;
		if (Window.HoleFrames.Contains(Frame))
		{
			Judgement.NumHolesNotAltered += (bAltered && !bReceived) ? 0 : 1;
			const bool bHeld = bHasPrevious && Applied->Value == PreviousValue;
			Judgement.NumHolesNotHeldOrInterpolated += (bHeld || Applied->Marks.NumInterpolated > 0) ? 0 : 1;
		}
		else
		{
			const float* OwnerValue = OwnerValues.Find(Frame);
			const bool bIsOwners = OwnerValue != nullptr && *OwnerValue == Applied->Value && !bAltered;
			const bool bHasLateInputMerged = bAltered && Applied->Marks.NumMerged > 0;
			Judgement.NumOthersNotOwners += (bIsOwners || bHasLateInputMerged) ? 0 : 1;
		}
		PreviousValue = Applied->Value;
		bHasPrevious = true;
	}
	return Judgement;
}

void FNetPhysFlowNpcInputSpec::RunHoles(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeReturnToOwner, int32 NumFramesBeforeLoss)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeLossOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(NumFramesBeforeLoss);

	/** One lost packet, which the two redundant copies and the buffer cover, then six in a row, which they do not. */
	FLossWindow Absorbed = LoseOwnerPackets(Fixture, Sampler, 1, 40);
	FLossWindow Lost = LoseOwnerPackets(Fixture, Sampler, 6, 18);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	FindHoles(ServerRows, Absorbed);
	FindHoles(ServerRows, Lost);
	const FHoleJudgement AbsorbedJudgement = JudgeHoles(ServerRows, OwnerRows, Absorbed);
	const FHoleJudgement LostJudgement = JudgeHoles(ServerRows, OwnerRows, Lost);
	LogValue(TEXT("BufferFramesBeforeOnePacket"), Absorbed.BufferFrames);
	LogValue(TEXT("BufferFramesBeforeSixPackets"), Lost.BufferFrames);
	LogValue(TEXT("HolesAfterOnePacket"), Absorbed.HoleFrames.Num());
	LogValue(TEXT("HolesAfterSixPackets"), Lost.HoleFrames.Num());
	LogValue(TEXT("LateInputsAfterSixPackets"), Lost.LateFrames.Num());
	LogValue(TEXT("OwnerInputsPerMessage"), Sampler.Last().Owner.InputsToNetworkOwner);

	if (bJudgeReturnToOwner)
	{
		/** The owner's history is read while it still holds the frames of the loss: about 30 frames after the first hole. */
		int32 NumNotReturned = 0;
		for (int32 Index = 0; Index < Lost.HoleFrames.Num(); ++Index)
		{
			const int32 Frame = Lost.HoleFrames[Index];
			const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Frame);
			const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ false, Frame);
			const bool bReturned = Applied != nullptr && Entry.bIsValid && (Entry.Flags & ReceivedFlag) != 0 && Entry.Value == Applied->Value;
			NumNotReturned += bReturned ? 0 : 1;
			UE_LOGF(LogNetPhysicsTests, Display, "Hole Path=%ls Index=%d FrameAfterFirstLost=%d ServerValue=%.4f OwnerEntryValid=%d OwnerEntryFlags=%d OwnerEntryValue=%.4f Returned=%d",
				*GetTestFullName(), Index, Frame - Lost.FirstLostFrame, Applied ? Applied->Value : 0.0f, Entry.bIsValid ? 1 : 0, static_cast<int32>(Entry.Flags), Entry.Value, bReturned ? 1 : 0);
		}
		LogValue(TEXT("HolesNotReturnedToOwner"), NumNotReturned);
		CheckNumbered(CaseId, 1, Lost.HoleFrames.Num() > 0 && NumNotReturned == 0,
			FString::Printf(TEXT("for %d of %d holes the owner's input history does not hold the server's altered input, flagged received, in place of its own prediction; expected every altered input to be returned to the owner and recorded"), NumNotReturned, Lost.HoleFrames.Num()));
		RecorderHash.Add(Lost.HoleFrames.Num());
		RecorderHash.Add(NumNotReturned);
		return;
	}

	CheckNumbered(CaseId, 1, Absorbed.BufferFrames >= 1 && Absorbed.HoleFrames.Num() == 0 && AbsorbedJudgement.NumOthersNotOwners == 0 && AbsorbedJudgement.NumWithoutApply == 0,
		FString::Printf(TEXT("one packet lost with %d frames buffered and 3 inputs per message: %d frames were holes and %d of %d frames did not apply the owner's own input; expected the redundant copies to cover the loss: no hole, every input the owner's"),
			Absorbed.BufferFrames, Absorbed.HoleFrames.Num(), AbsorbedJudgement.NumOthersNotOwners + AbsorbedJudgement.NumWithoutApply, AbsorbedJudgement.NumFrames));

	CheckNumbered(CaseId, 2, Lost.HoleFrames.Num() > 0 && LostJudgement.NumHolesNotAltered == 0 && LostJudgement.NumOthersNotOwners == 0 && LostJudgement.NumWithoutApply == 0,
		FString::Printf(TEXT("six packets lost with %d frames buffered: %d frames were holes (their input had not reached the server when it stepped them); %d of them did not apply an input flagged altered and not received, %d of the other %d frames did not apply the owner's own input, %d frames applied nothing; expected an altered input on every hole and only there"),
			Lost.BufferFrames, Lost.HoleFrames.Num(), LostJudgement.NumHolesNotAltered, LostJudgement.NumOthersNotOwners, LostJudgement.NumFrames - Lost.HoleFrames.Num(), LostJudgement.NumWithoutApply));

	CheckNumbered(CaseId, 3, Lost.HoleFrames.Num() > 0 && LostJudgement.NumHolesNotHeldOrInterpolated == 0,
		FString::Printf(TEXT("on %d of %d holes the server applied neither the value of the frame before nor an interpolated one; expected it to hold or interpolate"), LostJudgement.NumHolesNotHeldOrInterpolated, Lost.HoleFrames.Num()));

	RecorderHash.Add(Absorbed.BufferFrames);
	RecorderHash.Add(Absorbed.HoleFrames.Num());
	RecorderHash.Add(Lost.BufferFrames);
	RecorderHash.Add(Lost.HoleFrames.Num());
	RecorderHash.Add(Lost.LateFrames.Num());
	RecorderHash.Add(LostJudgement.NumHolesNotAltered);
	RecorderHash.Add(LostJudgement.NumOthersNotOwners);
	RecorderHash.Add(LostJudgement.NumHolesNotHeldOrInterpolated);
}

void FNetPhysFlowNpcInputSpec::RunCompareInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bCompareInput)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	Params.bSetCompareFlags = true;
	Params.bCompareInput = bCompareInput;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeLossOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	/** Growing moves: the input that arrives late and is merged into the next one leaves that one's value alone, so the one hole is the one difference. */
	Sampler.bGrowingMoves = true;
	Sampler.Tick(90);

	/** One packet more than the buffer and the two redundant copies cover: exactly one frame reaches the server too late. */
	const FFrameSample& Before = Sampler.Last();
	const int32 BufferFrames = Before.Server.InputHistoryLatestServerFrame - (Before.ServerUpcomingFrame - 1);
	const int32 NumPackets = FMath::Clamp(BufferFrames, 0, 2) + 1;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	FLossWindow Window = LoseOwnerPackets(Fixture, Sampler, NumPackets, 24);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	FindHoles(ServerRows, Window);
	LogValue(TEXT("BufferFrames"), BufferFrames);
	LogValue(TEXT("PacketsLost"), NumPackets);
	LogValue(TEXT("Holes"), Window.HoleFrames.Num());
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), Window.HoleFrames.Num() == 1,
		FString::Printf(TEXT("%d packets lost with %d frames buffered made %d holes; the case needs exactly one"), NumPackets, BufferFrames, Window.HoleFrames.Num())))
	{
		return;
	}
	const int32 HoleFrame = Window.HoleFrames[0];
	const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, HoleFrame);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
	const float* OwnerValue = OwnerValues.Find(HoleFrame);
	if (!Check(*FString::Printf(TEXT("%s.Script2"), *CaseId), Applied != nullptr && OwnerValue != nullptr && *OwnerValue != Applied->Value,
		TEXT("the server applied an input on the hole frame that differs from the one the owner built for it")))
	{
		return;
	}
	CA_ASSUME(Applied != nullptr && OwnerValue != nullptr);

	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore) : FNetPhysResimRow();
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimStartMinusHoleFrame"), NumResims > 0 ? Resim.StartServerFrame - HoleFrame : 0);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	CheckNumbered(CaseId, 1, NumResims == 1 && Resim.StartServerFrame == HoleFrame,
		FString::Printf(TEXT("the owner resimulated %d times, the first from frame %d; expected one resimulation from frame %d, the frame of the altered input"), NumResims, Resim.StartServerFrame, HoleFrame));

	/** In the resimulation the owner applies the server's input on the hole frame, not the one it built. */
	int32 NumResimAppliesOfServerValue = 0;
	int32 NumResimAppliesOnHoleFrame = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.bIsResim && Row.ServerFrame == HoleFrame)
		{
			++NumResimAppliesOnHoleFrame;
			NumResimAppliesOfServerValue += (Row.Value == Applied->Value && (Row.Flags & ReceivedFlag) != 0) ? 1 : 0;
		}
	}
	CheckNumbered(CaseId, 2, NumResimAppliesOnHoleFrame == 1 && NumResimAppliesOfServerValue == 1,
		FString::Printf(TEXT("in a resimulation the owner applied an input on frame %d %d times, %d of them the server's altered input flagged received; expected once, the server's"), HoleFrame, NumResimAppliesOnHoleFrame, NumResimAppliesOfServerValue));

	RecorderHash.Add(BufferFrames);
	RecorderHash.Add(NumPackets);
	RecorderHash.Add(NumResims);
	RecorderHash.Add(NumResims > 0 ? Resim.StartServerFrame - HoleFrame : 0);
	RecorderHash.Add(NumResimAppliesOfServerValue);
}

void FNetPhysFlowNpcInputSpec::RunNoExtrapolation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeLossOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.AllowInputExtrapolation"), TEXT("0") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);
	FLossWindow Window = LoseOwnerPackets(Fixture, Sampler, 6, 18);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	FindHoles(ServerRows, Window);

	/** Per frame of the window: an input is applied exactly when a copy of it had arrived, and on a hole the step simulates with the input applied last. */
	int32 NumHolesWithApply = 0;
	int32 NumOthersWithoutApply = 0;
	int32 NumHolesSimulatedWithOtherValue = 0;
	int32 NumAlteredOnHoles = 0;
	float LastAppliedValue = 0.0f;
	bool bHasLastApplied = false;
	for (int32 Frame = Window.FromFrame; Frame <= Window.ToFrame; ++Frame)
	{
		const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Frame);
		const FNetPhysPawnCallbackRow* Simulated = FindForwardRow(ServerRows, ENetPhysPawnCallback::Simulate, Frame);
		if (Window.HoleFrames.Contains(Frame))
		{
			NumHolesWithApply += Applied != nullptr ? 1 : 0;
			NumAlteredOnHoles += (Applied != nullptr && (Applied->Flags & AlteredFlag) != 0) ? 1 : 0;
			NumHolesSimulatedWithOtherValue += (Simulated != nullptr && bHasLastApplied && Simulated->Value == LastAppliedValue) ? 0 : 1;
		}
		else
		{
			NumOthersWithoutApply += Applied == nullptr ? 1 : 0;
		}
		if (Applied != nullptr)
		{
			LastAppliedValue = Applied->Value;
			bHasLastApplied = true;
		}
	}
	const int32 FrameAfterHoles = Window.HoleFrames.Num() > 0 ? Window.HoleFrames.Last() + 1 : INDEX_NONE;
	const FNetPhysPawnCallbackRow* AppliedAfterHoles = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, FrameAfterHoles);
	LogValue(TEXT("BufferFrames"), Window.BufferFrames);
	LogValue(TEXT("Holes"), Window.HoleFrames.Num());
	LogValue(TEXT("HolesWithApply"), NumHolesWithApply);
	LogValue(TEXT("MergedIntoFirstInputAfterHoles"), AppliedAfterHoles ? AppliedAfterHoles->Marks.NumMerged : -1);

	CheckNumbered(CaseId, 1, Window.HoleFrames.Num() > 0 && NumHolesWithApply == 0 && NumOthersWithoutApply == 0,
		FString::Printf(TEXT("six packets lost with extrapolation off: %d frames were holes; the server applied an input on %d of them (%d flagged altered) and none on %d of the other frames; expected nothing applied on a hole and an input on every other frame"),
			Window.HoleFrames.Num(), NumHolesWithApply, NumAlteredOnHoles, NumOthersWithoutApply));
	CheckNumbered(CaseId, 2, Window.HoleFrames.Num() > 0 && NumHolesSimulatedWithOtherValue == 0,
		FString::Printf(TEXT("on %d of %d holes the server's step did not simulate with the input it applied last; expected the consumer to keep its previous input"), NumHolesSimulatedWithOtherValue, Window.HoleFrames.Num()));

	RecorderHash.Add(Window.BufferFrames);
	RecorderHash.Add(Window.HoleFrames.Num());
	RecorderHash.Add(NumHolesWithApply);
	RecorderHash.Add(NumOthersWithoutApply);
	RecorderHash.Add(NumHolesSimulatedWithOtherValue);
	RecorderHash.Add(AppliedAfterHoles ? AppliedAfterHoles->Marks.NumMerged : -1);
}

void FNetPhysFlowNpcInputSpec::RunLateInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeLossOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);

	/** Six packets lost while the owner's lag grows by two frames: the first message that gets through carries inputs of frames the server has already stepped, beside newer ones. */
	FLossWindow Window = LoseOwnerPackets(Fixture, Sampler, 6, 22, /*ExtraLagFrames*/ 2);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	FindHoles(ServerRows, Window);
	const int32 NumLate = Window.LateFrames.Num();
	LogValue(TEXT("BufferFrames"), Window.BufferFrames);
	LogValue(TEXT("Holes"), Window.HoleFrames.Num());
	LogValue(TEXT("LateInputs"), NumLate);
	const bool bLateFramesAreOneRun = NumLate > 0 && (Window.LateFrames.Last() - Window.LateFrames[0] + 1) == NumLate;
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), bLateFramesAreOneRun,
		FString::Printf(TEXT("%d inputs reached the server after it had stepped their frames (%d holes in all); the case needs at least one, in consecutive frames"), NumLate, Window.HoleFrames.Num())))
	{
		return;
	}

	/** The first frame after the late ones is the next entry of the message they came in: they are merged into it, oldest first. */
	const int32 NextFrame = Window.LateFrames.Last() + 1;
	const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, NextFrame);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
	float LargestValue = 0.0f;
	bool bHasEveryOwnerValue = true;
	for (int32 Frame = Window.LateFrames[0]; Frame <= NextFrame; ++Frame)
	{
		const float* OwnerValue = OwnerValues.Find(Frame);
		bHasEveryOwnerValue &= OwnerValue != nullptr;
		LargestValue = (OwnerValue != nullptr && FMath::Abs(*OwnerValue) > FMath::Abs(LargestValue)) ? *OwnerValue : LargestValue;
	}
	const float* OwnValue = OwnerValues.Find(NextFrame);
	LogValue(TEXT("MergedIntoNextInput"), Applied ? Applied->Marks.NumMerged : -1);
	CheckNumbered(CaseId, 1, Applied != nullptr && Applied->Marks.NumMerged == NumLate && (Applied->Flags & AlteredFlag) != 0,
		FString::Printf(TEXT("the input the server applied on frame %d, the next after %d late inputs, carries %d merges and flags 0x%x; expected one MergeData call per late input and the altered flag"),
			NextFrame, NumLate, Applied ? Applied->Marks.NumMerged : -1, Applied ? static_cast<uint32>(Applied->Flags) : 0u));
	CheckNumbered(CaseId, 2, Applied != nullptr && bHasEveryOwnerValue && OwnValue != nullptr && Applied->Value == LargestValue && LargestValue != *OwnValue,
		FString::Printf(TEXT("the server applied %.4f on frame %d; the owner built %.4f for it and the largest of the late inputs and it is %.4f; expected the merge of the late inputs into it, which keeps the largest move"),
			Applied ? Applied->Value : 0.0f, NextFrame, OwnValue ? *OwnValue : 0.0f, LargestValue));

	/** No late input is applied on its own: its frame keeps the input the server made for it. */
	int32 NumLateFramesNotServerMade = 0;
	for (int32 Index = 0; Index < NumLate; ++Index)
	{
		const FNetPhysPawnCallbackRow* LateApplied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Window.LateFrames[Index]);
		NumLateFramesNotServerMade += (LateApplied != nullptr && (LateApplied->Flags & AlteredFlag) != 0 && (LateApplied->Flags & ReceivedFlag) == 0) ? 0 : 1;
	}
	CheckNumbered(CaseId, 3, NumLateFramesNotServerMade == 0,
		FString::Printf(TEXT("on %d of the %d frames whose input came late the server did not apply an input of its own making; expected its altered input to stand"), NumLateFramesNotServerMade, NumLate));

	RecorderHash.Add(Window.BufferFrames);
	RecorderHash.Add(Window.HoleFrames.Num());
	RecorderHash.Add(NumLate);
	RecorderHash.Add(Applied ? Applied->Marks.NumMerged : -1);
	RecorderHash.Add(static_cast<double>(Applied ? Applied->Value : 0.0f));
}

void FNetPhysFlowNpcInputSpec::RunObserverRuntimeInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bApplyAtRuntime)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.ApplySimProxyInputAtRuntime"), bApplyAtRuntime ? TEXT("1") : TEXT("0") });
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
	if (!bApplyAtRuntime)
	{
		/** A light steady move that does not get the pawn moving: an observer that applies no input still predicts it, so only the forced resimulation runs. */
		Sampler.bHasFixedMove = true;
		Sampler.FixedMove = 0.2f;
	}
	Sampler.Tick(40);
	const int32 FirstSample = Sampler.Num();
	Sampler.Tick(40);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);

	/** Per engine frame of the window the observer steps one frame: the input applied on it against the newest input the observer held by then. */
	int32 NumFrames = 0;
	int32 NumFramesWithoutOneInput = 0;
	int32 NumApplied = 0;
	int32 NumOtherFrame = 0;
	int32 NumNotOwnersValue = 0;
	int32 NumOlderThanStep = 0;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const FFrameSample& Sample = Sampler[Index];
		const int32 StepFrame = Sample.ObserverUpcomingFrame - 1;
		const int32 ExpectedFrame = FMath::Min(StepFrame, Sample.Observer.InputHistoryLatestServerFrame);
		++NumFrames;
		int32 NumOnFrame = 0;
		for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
		{
			if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame == StepFrame)
			{
				++NumOnFrame;
				++NumApplied;
				NumOtherFrame += Row.DataServerFrame != ExpectedFrame ? 1 : 0;
				NumOlderThanStep += Row.DataServerFrame < StepFrame ? 1 : 0;
				const float* OwnerValue = OwnerValues.Find(Row.DataServerFrame);
				NumNotOwnersValue += (OwnerValue != nullptr && *OwnerValue == Row.Value) ? 0 : 1;
			}
		}
		NumFramesWithoutOneInput += NumOnFrame == 1 ? 0 : 1;
	}
	LogValue(TEXT("ObserverFrames"), NumFrames);
	LogValue(TEXT("ObserverInputsApplied"), NumApplied);
	LogValue(TEXT("AppliedInputsOlderThanStep"), NumOlderThanStep);
	LogValue(TEXT("FramesNewestInputIsBehindStep"), Sampler.Last().ObserverUpcomingFrame - 1 - Sampler.Last().Observer.InputHistoryLatestServerFrame);

	if (bApplyAtRuntime)
	{
		CheckNumbered(CaseId, 1, NumFrames > 0 && NumFramesWithoutOneInput == 0,
			FString::Printf(TEXT("the observer applied %d inputs outside a resimulation on %d frames, %d frames without exactly one; expected one on every step"), NumApplied, NumFrames, NumFramesWithoutOneInput));
		CheckNumbered(CaseId, 2, NumApplied > 0 && NumOtherFrame == 0,
			FString::Printf(TEXT("%d of the %d inputs the observer applied are not of the older of its step's frame and the newest input frame it held (%d are of a frame older than their step); expected that frame on every step"),
				NumOtherFrame, NumApplied, NumOlderThanStep));
		CheckNumbered(CaseId, 3, NumApplied > 0 && NumNotOwnersValue == 0,
			FString::Printf(TEXT("%d of the %d inputs the observer applied do not hold the value the owner built for their frame"), NumNotOwnersValue, NumApplied));
	}
	else
	{
		CheckNumbered(CaseId, 1, NumFrames > 0 && NumApplied == 0,
			FString::Printf(TEXT("with runtime input apply off the observer applied %d inputs outside a resimulation on %d frames; expected none"), NumApplied, NumFrames));

		const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);
		Fixture.RequestResim(Pawn, ObserverClient, 6);
		Sampler.Tick(10);
		const int32 NumResims = Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsBefore;
		const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(ObserverWorld, NumResimsBefore) : FNetPhysResimRow();
		ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
		int32 NumResimInputs = 0;
		for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
		{
			NumResimInputs += (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.bIsResim && Row.LocalFrame >= Resim.StartLocalFrame && Row.LocalFrame < Resim.StartLocalFrame + Resim.NumSteps) ? 1 : 0;
		}
		LogValue(TEXT("ObserverResims"), NumResims);
		LogValue(TEXT("ObserverResimSteps"), Resim.NumSteps);
		CheckNumbered(CaseId, 2, NumResims == 1 && Resim.NumSteps > 0 && NumResimInputs == Resim.NumSteps,
			FString::Printf(TEXT("the observer resimulated %d times; in the first, of %d steps, it applied %d inputs; expected one resimulation with one input applied on every step"), NumResims, Resim.NumSteps, NumResimInputs));
		RecorderHash.Add(NumResimInputs - Resim.NumSteps);
	}

	RecorderHash.Add(NumFramesWithoutOneInput);
	RecorderHash.Add(NumApplied - NumFrames);
	RecorderHash.Add(NumOtherFrame);
	RecorderHash.Add(NumNotOwnersValue);
}

void FNetPhysFlowNpcInputSpec::RunObserverGap(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bApplyInsteadOfMerge)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.ApplyDataInsteadOfMergeData"), bApplyInsteadOfMerge ? TEXT("1") : TEXT("0") });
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
	/** Growing moves: a merge of older inputs into a newer one leaves the newer value as it is, so the merge shows in its marks alone. */
	Sampler.bGrowingMoves = true;
	Sampler.Tick(60);

	/** The server's packets of four frames are lost: the newest input the observer holds stands still, then jumps. */
	const int32 FirstStepOfLoss = Fixture.GetUpcomingServerFrame(ObserverWorld);
	Fixture.SetDropPackets(ServerWorld, true);
	Sampler.Tick(4);
	Fixture.SetDropPackets(ServerWorld, false);
	Sampler.Tick(20);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);

	/** The first step after the loss began whose newest applied input is more than one frame past the input applied on the step before. */
	TArray<int32> Steps;
	TArray<int32> NewestFrameOnStep;
	for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
	{
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput || Row.bIsResim)
		{
			continue;
		}
		if (Steps.Num() == 0 || Steps.Last() != Row.ServerFrame)
		{
			Steps.Add(Row.ServerFrame);
			NewestFrameOnStep.Add(Row.DataServerFrame);
		}
		else
		{
			NewestFrameOnStep.Last() = FMath::Max(NewestFrameOnStep.Last(), Row.DataServerFrame);
		}
	}
	int32 JumpStep = INDEX_NONE;
	int32 FrameBeforeJump = INDEX_NONE;
	int32 FrameAfterJump = INDEX_NONE;
	for (int32 StepIndex = 1; StepIndex < Steps.Num() && JumpStep == INDEX_NONE; ++StepIndex)
	{
		if (Steps[StepIndex] >= FirstStepOfLoss && NewestFrameOnStep[StepIndex] - NewestFrameOnStep[StepIndex - 1] > 1)
		{
			JumpStep = Steps[StepIndex];
			FrameBeforeJump = NewestFrameOnStep[StepIndex - 1];
			FrameAfterJump = NewestFrameOnStep[StepIndex];
		}
	}
	const int32 NumSkipped = JumpStep != INDEX_NONE ? FrameAfterJump - FrameBeforeJump - 1 : 0;
	LogValue(TEXT("SkippedFrames"), NumSkipped);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), JumpStep != INDEX_NONE && NumSkipped >= 2,
		FString::Printf(TEXT("after the loss the input the observer applies jumped from frame %d to frame %d on step %d; the case needs a jump over at least two frames"), FrameBeforeJump, FrameAfterJump, JumpStep)))
	{
		return;
	}

	/** The inputs applied on the step of the jump, in the order they were applied. */
	int32 NumOnJumpStep = 0;
	int32 NumOutOfOrder = 0;
	int32 NumNotOwnersValue = 0;
	int32 NumMergedIntoNewest = 0;
	int32 NumMergedIntoOthers = 0;
	uint8 NewestFlags = 0;
	int32 LastFrameOnStep = INDEX_NONE;
	for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame == JumpStep)
		{
			++NumOnJumpStep;
			NumOutOfOrder += Row.DataServerFrame <= LastFrameOnStep ? 1 : 0;
			LastFrameOnStep = Row.DataServerFrame;
			const float* OwnerValue = OwnerValues.Find(Row.DataServerFrame);
			NumNotOwnersValue += (OwnerValue != nullptr && *OwnerValue == Row.Value) ? 0 : 1;
			if (Row.DataServerFrame == FrameAfterJump)
			{
				NumMergedIntoNewest = Row.Marks.NumMerged;
				NewestFlags = Row.Flags;
			}
			else
			{
				NumMergedIntoOthers += Row.Marks.NumMerged;
			}
		}
	}
	/** Which of the skipped frames the observer was sent: the others were never in its history, or only as what a merge made up for them. */
	int32 NumSkippedHeld = 0;
	for (int32 Frame = FrameBeforeJump + 1; Frame < FrameAfterJump; ++Frame)
	{
		const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ false, Frame);
		const float* OwnerValue = OwnerValues.Find(Frame);
		NumSkippedHeld += (Entry.bIsValid && OwnerValue != nullptr && *OwnerValue == Entry.Value) ? 1 : 0;
	}
	LogValue(TEXT("InputsAppliedOnJumpStep"), NumOnJumpStep);
	LogValue(TEXT("MergedIntoNewest"), NumMergedIntoNewest);
	LogValue(TEXT("SkippedFramesTheObserverHolds"), NumSkippedHeld);

	if (bApplyInsteadOfMerge)
	{
		CheckNumbered(CaseId, 1, NumOnJumpStep == NumSkippedHeld + 1 && NumOnJumpStep >= 2 && NumOutOfOrder == 0 && LastFrameOnStep == FrameAfterJump,
			FString::Printf(TEXT("on the step of the jump the observer applied %d inputs, %d out of frame order, the last of frame %d; it holds %d of the %d skipped frames; expected each skipped frame it holds applied in order and then frame %d"),
				NumOnJumpStep, NumOutOfOrder, LastFrameOnStep, NumSkippedHeld, NumSkipped, FrameAfterJump));
		CheckNumbered(CaseId, 2, NumNotOwnersValue == 0 && NumMergedIntoNewest == 0 && NumMergedIntoOthers == 0,
			FString::Printf(TEXT("of the inputs applied on that step %d do not hold the owner's value of their frame, and they carry %d merges; expected the owner's values, unmerged"), NumNotOwnersValue, NumMergedIntoNewest + NumMergedIntoOthers));
	}
	else
	{
		CheckNumbered(CaseId, 1, NumOnJumpStep == 1 && NumMergedIntoNewest == NumSkipped && (NewestFlags & AlteredFlag) != 0,
			FString::Printf(TEXT("on the step of the jump the observer applied %d inputs; the one of frame %d carries %d merges and flags 0x%x; expected one input with one MergeData call per skipped frame (%d) and the altered flag"),
				NumOnJumpStep, FrameAfterJump, NumMergedIntoNewest, static_cast<uint32>(NewestFlags), NumSkipped));
		CheckNumbered(CaseId, 2, NumNotOwnersValue == 0,
			FString::Printf(TEXT("the merged input does not hold the owner's value of frame %d, which is the largest of the frames merged; expected the merge to keep it"), FrameAfterJump));
	}

	RecorderHash.Add(NumSkipped);
	RecorderHash.Add(NumOnJumpStep);
	RecorderHash.Add(NumMergedIntoNewest);
	RecorderHash.Add(NumSkippedHeld);
	RecorderHash.Add(NumNotOwnersValue);
}

void FNetPhysFlowNpcInputSpec::RunOwnerResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bWithHole)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeLossOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);

	int32 HoleFrame = INDEX_NONE;
	if (bWithHole)
	{
		/** One packet more than the buffer and the two redundant copies cover: exactly one frame reaches the server too late, and the server's input for it comes back to the owner. */
		const int32 BufferFrames = Sampler.Last().ServerBufferFrames;
		FLossWindow Window = LoseOwnerPackets(Fixture, Sampler, FMath::Clamp(BufferFrames, 0, 2) + 1, 14);
		FindHoles(Host.GetPawnCallbackRows(Pawn, ServerWorld), Window);
		LogValue(TEXT("BufferFrames"), BufferFrames);
		LogValue(TEXT("Holes"), Window.HoleFrames.Num());
		if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), Window.HoleFrames.Num() == 1,
			FString::Printf(TEXT("the lost packets made %d holes with %d frames buffered; the case needs exactly one"), Window.HoleFrames.Num(), BufferFrames)))
		{
			return;
		}
		HoleFrame = Window.HoleFrames[0];
	}

	const int32 Depth = bWithHole ? (Fixture.GetUpcomingServerFrame(OwnerWorld) - HoleFrame) + 2 : 8;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, Depth);
	Sampler.Tick(12);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore) : FNetPhysResimRow();
	const int32 LastResimFrame = Resim.StartServerFrame + Resim.NumSteps - 1;
	LogValue(TEXT("Depth"), Depth);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	if (!Check(*FString::Printf(TEXT("%s.Script2"), *CaseId), NumResims == 1 && Resim.NumSteps >= 4 && (!bWithHole || (HoleFrame >= Resim.StartServerFrame && HoleFrame <= LastResimFrame)),
		FString::Printf(TEXT("the owner resimulated %d times, the first over frames %d to %d; the case needs one resimulation of at least four steps%s"), NumResims, Resim.StartServerFrame, LastResimFrame, bWithHole ? TEXT(" that covers the hole frame") : TEXT(""))))
	{
		return;
	}

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);

	/** On every resimulated step the owner applies the entry its history holds for that step: what it built there, or the server's input where the server altered it. */
	int32 NumApplied = 0;
	int32 NumBuilt = 0;
	int32 NumNotForwardValue = 0;
	int32 NumServerInputs = 0;
	int32 NumNotServerInput = 0;
	TArray<int32> NumAppliedPerStep;
	NumAppliedPerStep.SetNumZeroed(Resim.NumSteps);
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (!Row.bIsResim || Row.ServerFrame < Resim.StartServerFrame || Row.ServerFrame > LastResimFrame)
		{
			continue;
		}
		NumBuilt += Row.Kind == ENetPhysPawnCallback::BuildInput ? 1 : 0;
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput)
		{
			continue;
		}
		++NumApplied;
		++NumAppliedPerStep[Row.ServerFrame - Resim.StartServerFrame];
		const FNetPhysPawnCallbackRow* ServerApplied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Row.ServerFrame);
		const bool bServerAltered = ServerApplied != nullptr && (ServerApplied->Flags & AlteredFlag) != 0;
		if (bServerAltered)
		{
			++NumServerInputs;
			NumNotServerInput += (Row.Value == ServerApplied->Value && (Row.Flags & ReceivedFlag) != 0) ? 0 : 1;
		}
		else
		{
			const float* OwnerValue = OwnerValues.Find(Row.ServerFrame);
			NumNotForwardValue += (OwnerValue != nullptr && *OwnerValue == Row.Value && (Row.Flags & ReceivedFlag) == 0) ? 0 : 1;
		}
	}
	int32 NumStepsWithoutOneInput = 0;
	for (int32 StepIndex = 0; StepIndex < NumAppliedPerStep.Num(); ++StepIndex)
	{
		NumStepsWithoutOneInput += NumAppliedPerStep[StepIndex] == 1 ? 0 : 1;
	}
	LogValue(TEXT("InputsAppliedInResim"), NumApplied);
	LogValue(TEXT("ServerInputsAppliedInResim"), NumServerInputs);

	CheckNumbered(CaseId, 1, NumStepsWithoutOneInput == 0 && NumBuilt == 0,
		FString::Printf(TEXT("in a resimulation of %d steps the owner applied %d inputs, %d steps without exactly one, and built %d; expected one applied on every step and none built"), Resim.NumSteps, NumApplied, NumStepsWithoutOneInput, NumBuilt));
	CheckNumbered(CaseId, 2, NumApplied > NumServerInputs && NumNotForwardValue == 0,
		FString::Printf(TEXT("%d of the %d inputs applied on frames the server did not alter are not the input the owner built for that frame the first time; expected the forward value on every one"), NumNotForwardValue, NumApplied - NumServerInputs));
	if (bWithHole)
	{
		CheckNumbered(CaseId, 3, NumServerInputs >= 1 && NumNotServerInput == 0,
			FString::Printf(TEXT("on the %d frames whose input the server altered, %d of the inputs the owner applied are not the server's, flagged received; expected the server's input in place of the owner's own"), NumServerInputs, NumNotServerInput));
	}

	RecorderHash.Add(Resim.NumSteps);
	RecorderHash.Add(NumStepsWithoutOneInput);
	RecorderHash.Add(NumBuilt);
	RecorderHash.Add(NumNotForwardValue);
	RecorderHash.Add(NumServerInputs);
	RecorderHash.Add(NumNotServerInput);
}

void FNetPhysFlowNpcInputSpec::RunDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EDecay Variant)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (Variant == EDecay::SetTime)
	{
		Options.CVars.Add({ TEXT("np2.Resim.ApplyInputDecayOverSetTime"), TEXT("1") });
	}
	else if (Variant == EDecay::LagScaled)
	{
		Options.CVars.Add({ TEXT("np2.Resim.EnableLagScalingInputDecay"), TEXT("1") });
	}
	else if (Variant == EDecay::Runtime)
	{
		Options.CVars.Add({ TEXT("np2.Resim.ApplyInputDecaySimProxyInputAtRuntime"), TEXT("1") });
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	/** The decay curve lives in the settings asset alone: a pawn with one gets the asset's default curve, 0 at the start, full decay from half way on. */
	Params.bHasSettings = Variant != EDecay::NoAsset;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	/** One light steady move: every input holds the same value, so a decayed input shows by its size, and the observer predicts the pawn exactly, so only the forced resimulation runs. */
	const float Move = 0.2f;
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = Move;
	Sampler.Tick(60);
	const float ValueTolerance = 1.0e-5f;
	const float DecayTolerance = 1.0e-3f;

	if (Variant == EDecay::Runtime)
	{
		const int32 FromFrame = Fixture.GetUpcomingServerFrame(ObserverWorld);
		Sampler.Tick(30);
		const int32 ToFrame = Fixture.GetUpcomingServerFrame(ObserverWorld) - 1;
		const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
		const float RuntimeDecay = 0.25f;
		int32 NumApplied = 0;
		int32 NumOtherDecay = 0;
		int32 NumOtherValue = 0;
		for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
		{
			if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame)
			{
				++NumApplied;
				NumOtherDecay += FMath::Abs(Row.Marks.DecayAmount - RuntimeDecay) <= DecayTolerance ? 0 : 1;
				NumOtherValue += FMath::Abs(Row.Value - Move * (1.0f - RuntimeDecay)) <= ValueTolerance ? 0 : 1;
			}
		}
		const FNetPhysPawnHistoryEntry Newest = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ false, Sampler.Last().Observer.InputHistoryLatestServerFrame);
		LogValue(TEXT("ObserverInputsApplied"), NumApplied);
		CheckNumbered(CaseId, 1, NumApplied == ToFrame - FromFrame + 1 && NumOtherDecay == 0 && NumOtherValue == 0,
			FString::Printf(TEXT("outside a resimulation the observer applied %d inputs on %d frames; %d were not decayed by %.2f and %d do not hold %.4f; expected every input decayed by the runtime amount"),
				NumApplied, ToFrame - FromFrame + 1, NumOtherDecay, RuntimeDecay, NumOtherValue, Move * (1.0f - RuntimeDecay)));
		CheckNumbered(CaseId, 2, Newest.bIsValid && Newest.Value == Move,
			FString::Printf(TEXT("the newest input in the observer's history holds %.4f; expected the undecayed %.4f: the decay is not kept in the history"), Newest.Value, Move));
		RecorderHash.Add(NumApplied - (ToFrame - FromFrame + 1));
		RecorderHash.Add(NumOtherDecay);
		RecorderHash.Add(NumOtherValue);
		return;
	}

	/** A resimulation of the observer from before its newest input to its head: the steps past the newest input reuse that input, decayed. */
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);
	Fixture.RequestResim(Pawn, ObserverClient, 12);
	int32 NewestInputFrame = INDEX_NONE;
	int32 LatestStateFrame = INDEX_NONE;
	for (int32 Index = 0; Index < 4 && NewestInputFrame == INDEX_NONE; ++Index)
	{
		Sampler.Tick(1);
		if (Sampler.Last().ObserverNumResims > NumResimsBefore)
		{
			NewestInputFrame = Sampler.Last().Observer.InputHistoryLatestServerFrame;
			LatestStateFrame = Sampler.Last().Observer.LatestReceivedStateServerFrame;
		}
	}
	Sampler.Tick(6);
	const int32 NumResims = Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(ObserverWorld, NumResimsBefore) : FNetPhysResimRow();
	const int32 HeadFrame = Resim.StartServerFrame + Resim.NumSteps;
	const int32 NumPredictedSteps = HeadFrame - 1 - NewestInputFrame;
	LogValue(TEXT("ObserverResims"), NumResims);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("StepsPastNewestInput"), NumPredictedSteps);
	LogValue(TEXT("HeadMinusLatestState"), HeadFrame - LatestStateFrame);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), NumResims == 1 && NewestInputFrame != INDEX_NONE && NumPredictedSteps >= 3 && Resim.StartServerFrame <= NewestInputFrame,
		FString::Printf(TEXT("the observer resimulated %d times, over frames %d to %d, with its newest input of frame %d; the case needs one resimulation that starts at or before the newest input and runs at least three steps past it"),
			NumResims, Resim.StartServerFrame, HeadFrame - 1, NewestInputFrame)))
	{
		return;
	}

	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const float StepSeconds = Fixture.GetStepSeconds();
	int32 NumPredictedApplied = 0;
	int32 NumOtherDecay = 0;
	int32 NumOtherValue = 0;
	int32 NumExactApplied = 0;
	int32 NumExactDecayed = 0;
	float FirstDecay = -1.0f;
	float LastDecay = -1.0f;
	for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
	{
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput || !Row.bIsResim || Row.ServerFrame < Resim.StartServerFrame || Row.ServerFrame >= HeadFrame)
		{
			continue;
		}
		const int32 StepsPast = Row.ServerFrame - NewestInputFrame;
		if (StepsPast <= 0)
		{
			++NumExactApplied;
			NumExactDecayed += (Row.Marks.DecayAmount >= 0.0f || Row.Value != Move) ? 1 : 0;
			continue;
		}
		/** The engine's formula: how far into the predicted stretch the step is, through the curve, then scaled by the lag where that is on. */
		const float MaxPredicted = Variant == EDecay::SetTime ? (0.15f / StepSeconds) : static_cast<float>(NumPredictedSteps);
		const float Alpha = FMath::Clamp(static_cast<float>(StepsPast) / MaxPredicted, 0.0f, 1.0f);
		float ExpectedDecay = Variant == EDecay::NoAsset ? 0.0f : FMath::Min(2.0f * Alpha, 1.0f);
		if (Variant == EDecay::LagScaled)
		{
			const float ReferenceLagSeconds = 0.1f;
			const float LagSeconds = static_cast<float>(FMath::Max(HeadFrame - LatestStateFrame, 0)) * StepSeconds;
			ExpectedDecay = LagSeconds <= ReferenceLagSeconds ? ExpectedDecay * LagSeconds / ReferenceLagSeconds : 1.0f - (ReferenceLagSeconds / LagSeconds) * (1.0f - ExpectedDecay);
		}
		++NumPredictedApplied;
		FirstDecay = StepsPast == 1 ? Row.Marks.DecayAmount : FirstDecay;
		LastDecay = StepsPast == NumPredictedSteps ? Row.Marks.DecayAmount : LastDecay;
		NumOtherDecay += FMath::Abs(Row.Marks.DecayAmount - ExpectedDecay) <= DecayTolerance ? 0 : 1;
		NumOtherValue += FMath::Abs(Row.Value - Move * (1.0f - Row.Marks.DecayAmount)) <= ValueTolerance ? 0 : 1;
	}
	const FNetPhysPawnHistoryEntry Newest = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ false, NewestInputFrame);
	LogValue(TEXT("DecayOnFirstStepPastNewestInput"), FirstDecay);
	LogValue(TEXT("DecayOnLastStep"), LastDecay);
	LogValue(TEXT("StepsWithOtherDecay"), NumOtherDecay);

	if (Variant == EDecay::NoAsset)
	{
		/** Characterization: without a settings asset the decay curve has no keys, so every reused input is decayed by 0. */
		CheckNumbered(CaseId, 1, NumPredictedApplied == NumPredictedSteps && NumOtherDecay == 0 && NumOtherValue == 0,
			FString::Printf(TEXT("on the %d steps past its newest input the observer applied %d inputs; %d were decayed by another amount than 0 and %d do not hold the undecayed value; pinned: DecayData is called with 0 on every one"),
				NumPredictedSteps, NumPredictedApplied, NumOtherDecay, NumOtherValue));
	}
	else
	{
		CheckNumbered(CaseId, 1, NumPredictedApplied == NumPredictedSteps && NumOtherDecay == 0 && NumOtherValue == 0,
			FString::Printf(TEXT("on the %d steps past its newest input the observer applied %d inputs; %d were not decayed by the amount of the curve for that step (first %.4f, last %.4f) and %d do not hold the newest input's value less that amount; expected the curve's amount on every one"),
				NumPredictedSteps, NumPredictedApplied, NumOtherDecay, FirstDecay, LastDecay, NumOtherValue));
	}
	CheckNumbered(CaseId, 2, NumExactApplied > 0 && NumExactDecayed == 0,
		FString::Printf(TEXT("%d of the %d inputs applied on steps the observer holds an input of were decayed; expected none"), NumExactDecayed, NumExactApplied));
	CheckNumbered(CaseId, 3, Newest.bIsValid && Newest.Value == Move,
		FString::Printf(TEXT("after the resimulation the newest input in the observer's history holds %.4f; expected the undecayed %.4f: the decay is not kept in the history"), Newest.Value, Move));

	RecorderHash.Add(NumPredictedSteps);
	RecorderHash.Add(NumPredictedApplied);
	RecorderHash.Add(NumOtherDecay);
	RecorderHash.Add(NumOtherValue);
	RecorderHash.Add(NumExactDecayed);
}

void FNetPhysFlowNpcInputSpec::RunValidation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EValidation Variant, EValidationJudge Judge)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	const bool bLegacy = Variant == EValidation::LegacyPhysicsThread || Variant == EValidation::LegacyGameThread;
	const bool bExpectGameThread = Variant == EValidation::LegacyGameThread || Variant == EValidation::PayloadBoth;
	const bool bExpectPhysicsThread = Variant != EValidation::LegacyGameThread;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (Variant == EValidation::LegacyGameThread)
	{
		Options.CVars.Add({ TEXT("np2.Resim.ValidateDataOnGameThread"), TEXT("1") });
	}
	const float Clamp = 0.4f;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = bLegacy ? ENetPhysPawnModel::Legacy : ENetPhysPawnModel::Payload;
	Params.bLogLegacyValidation = true;
	Params.ValidationClamp = Clamp;
	Params.bRegisterExternalHandler = Variant == EValidation::PayloadBoth;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(100);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumJudgedFrames = Judge == EValidationJudge::Server ? 60 : 18;
	const int32 FromFrame = ToFrame - NumJudgedFrames + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);

	/** The frames of the window whose input the owner built out of range: the ones the server's validation has to clamp. */
	int32 NumOutOfRange = 0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		const float* OwnerValue = OwnerValues.Find(Frame);
		NumOutOfRange += (OwnerValue != nullptr && FMath::Abs(*OwnerValue) > Clamp) ? 1 : 0;
	}
	LogValue(TEXT("FramesJudged"), NumJudgedFrames);
	LogValue(TEXT("OwnerInputsOutOfRange"), NumOutOfRange);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), NumOutOfRange >= 3 && (Judge != EValidationJudge::Server || NumOutOfRange < NumJudgedFrames),
		FString::Printf(TEXT("%d of the %d inputs of the window are out of range; the case needs at least three that are and, for the server's values, some that are not"), NumOutOfRange, NumJudgedFrames)))
	{
		return;
	}

	if (Judge == EValidationJudge::Server)
	{
		int32 NumApplied = 0;
		int32 NumNotClamped = 0;
		for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
		{
			const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Frame);
			const float* OwnerValue = OwnerValues.Find(Frame);
			NumApplied += Applied != nullptr ? 1 : 0;
			NumNotClamped += (Applied != nullptr && OwnerValue != nullptr && Applied->Value == FMath::Clamp(*OwnerValue, -Clamp, Clamp)) ? 0 : 1;
		}
		CheckNumbered(CaseId, 1, NumApplied == NumJudgedFrames && NumNotClamped == 0,
			FString::Printf(TEXT("the server applied an input on %d of %d frames and %d of them are not the owner's input clamped to %.1f; expected the clamped value on every frame"), NumApplied, NumJudgedFrames, NumNotClamped, Clamp));

		/** Where the validation ran, and how often each input of the window was validated there. */
		TArray<int32> NumGameThreadPerFrame;
		TArray<int32> NumPhysicsThreadPerFrame;
		NumGameThreadPerFrame.SetNumZeroed(NumJudgedFrames);
		NumPhysicsThreadPerFrame.SetNumZeroed(NumJudgedFrames);
		int32 NumGameThread = 0;
		int32 NumPhysicsThread = 0;
		for (const FNetPhysPawnCallbackRow& Row : ServerRows)
		{
			if (Row.Kind == ENetPhysPawnCallback::ValidateInput && Row.DataServerFrame >= FromFrame && Row.DataServerFrame <= ToFrame)
			{
				const bool bOnGameThread = (Row.Flags & FNetPhysPawnCallbackRow::GameThreadFlag) != 0;
				NumGameThread += bOnGameThread ? 1 : 0;
				NumPhysicsThread += bOnGameThread ? 0 : 1;
				++(bOnGameThread ? NumGameThreadPerFrame : NumPhysicsThreadPerFrame)[Row.DataServerFrame - FromFrame];
			}
		}
		int32 NumFramesNotValidated = 0;
		int32 NumFramesValidatedMoreThanOnce = 0;
		for (int32 FrameIndex = 0; FrameIndex < NumJudgedFrames; ++FrameIndex)
		{
			const bool bValidatedOnGameThread = NumGameThreadPerFrame[FrameIndex] > 0;
			const bool bValidatedOnPhysicsThread = NumPhysicsThreadPerFrame[FrameIndex] > 0;
			NumFramesNotValidated += ((bExpectGameThread && !bValidatedOnGameThread) || (bExpectPhysicsThread && !bValidatedOnPhysicsThread)) ? 1 : 0;
			NumFramesValidatedMoreThanOnce += (NumGameThreadPerFrame[FrameIndex] > 1 || NumPhysicsThreadPerFrame[FrameIndex] > 1) ? 1 : 0;
		}
		LogValue(TEXT("GameThreadValidations"), NumGameThread);
		LogValue(TEXT("PhysicsThreadValidations"), NumPhysicsThread);
		LogValue(TEXT("FramesValidatedMoreThanOnce"), NumFramesValidatedMoreThanOnce);
		CheckNumbered(CaseId, 2, (NumGameThread > 0) == bExpectGameThread && (NumPhysicsThread > 0) == bExpectPhysicsThread,
			FString::Printf(TEXT("%d validations ran on the game thread and %d on the physics thread; expected %s on the game thread and %s on the physics thread"),
				NumGameThread, NumPhysicsThread, bExpectGameThread ? TEXT("some") : TEXT("none"), bExpectPhysicsThread ? TEXT("some") : TEXT("none")));
		/** The payload model validates an input once per thread; the legacy model validates every copy that arrives, and each input is sent three times. */
		CheckNumbered(CaseId, 3, NumFramesNotValidated == 0 && (bLegacy || NumFramesValidatedMoreThanOnce == 0),
			FString::Printf(TEXT("%d of the %d inputs of the window were not validated where validation runs, %d were validated more than once on a thread; expected every input validated%s"),
				NumFramesNotValidated, NumJudgedFrames, NumFramesValidatedMoreThanOnce, bLegacy ? TEXT("") : TEXT(" exactly once per thread")));
		RecorderHash.Add(NumNotClamped);
		RecorderHash.Add(NumGameThread > 0 ? 1 : 0);
		RecorderHash.Add(NumPhysicsThread > 0 ? 1 : 0);
		RecorderHash.Add(NumFramesNotValidated);
	}
	else if (Judge == EValidationJudge::Owner)
	{
		/** The server's answer for the newest frames of the window is on its way back for as long as the lag: the owner's history is read 4 frames later, while it still holds the frames of the window. */
		Sampler.Tick(4);
		int32 NumNotClamped = 0;
		int32 NumRead = 0;
		for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
		{
			const float* OwnerValue = OwnerValues.Find(Frame);
			if (OwnerValue == nullptr || FMath::Abs(*OwnerValue) <= Clamp)
			{
				continue;
			}
			const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ false, Frame);
			NumRead += Entry.bIsValid ? 1 : 0;
			NumNotClamped += (Entry.bIsValid && Entry.Value == FMath::Clamp(*OwnerValue, -Clamp, Clamp)) ? 0 : 1;
		}
		LogValue(TEXT("OwnerEntriesRead"), NumRead);
		LogValue(TEXT("OwnerEntriesNotClamped"), NumNotClamped);
		CheckNumbered(CaseId, 1, NumRead == NumOutOfRange && NumNotClamped == 0,
			FString::Printf(TEXT("for %d of the %d frames whose input the server clamped the owner's input history does not hold the clamped value (%d entries read); expected the owner to be told what the server made of its input"),
				NumNotClamped, NumOutOfRange, NumRead));
		RecorderHash.Add(NumNotClamped - NumOutOfRange);
	}
	else
	{
		const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
		int32 NumApplied = 0;
		int32 NumNotClamped = 0;
		for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
		{
			const float* OwnerValue = OwnerValues.Find(Row.DataServerFrame);
			if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.DataServerFrame >= FromFrame && Row.DataServerFrame <= ToFrame && OwnerValue != nullptr && FMath::Abs(*OwnerValue) > Clamp)
			{
				++NumApplied;
				NumNotClamped += Row.Value == FMath::Clamp(*OwnerValue, -Clamp, Clamp) ? 0 : 1;
			}
		}
		LogValue(TEXT("ObserverInputsApplied"), NumApplied);
		LogValue(TEXT("ObserverInputsNotClamped"), NumNotClamped);
		CheckNumbered(CaseId, 1, NumApplied > 0 && NumNotClamped == 0,
			FString::Printf(TEXT("of the %d inputs the observer applied for frames whose input the server clamped, %d do not hold the clamped value; expected the observer to get what the server validated"), NumApplied, NumNotClamped));
		RecorderHash.Add(NumApplied > 0 ? 1 : 0);
		RecorderHash.Add(NumNotClamped > 0 ? 1 : 0);
	}
}

void FNetPhysFlowNpcInputSpec::RunFirstBatches(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** The server is older than its input history and the owner has its tick offset: the owner sends from its first step with the pawn. */
	Fixture.TickPhysicsFrames(45);
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")))
	{
		return;
	}
	/** Sampled from the spawn on: the first messages are sent while the pawn settles in. */
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(80);

	/** In the steady state the newest input the server holds after an engine frame is the one the owner built a fixed number of engine frames earlier. */
	const int32 LastIndex = Sampler.Num() - 1;
	int32 Delay = INDEX_NONE;
	for (int32 Candidate = 0; Candidate < 12 && Delay == INDEX_NONE; ++Candidate)
	{
		Delay = (Sampler[LastIndex - Candidate].OwnerUpcomingFrame - 1 == Sampler[LastIndex].Server.InputHistoryLatestServerFrame) ? Candidate : INDEX_NONE;
	}
	int32 NumSteadyMismatches = 0;
	for (int32 Index = LastIndex - 19; Delay != INDEX_NONE && Index <= LastIndex; ++Index)
	{
		NumSteadyMismatches += (Sampler[Index - Delay].OwnerUpcomingFrame - 1 == Sampler[Index].Server.InputHistoryLatestServerFrame) ? 0 : 1;
	}
	LogValue(TEXT("EngineFramesFromBuildToServer"), Delay);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), Delay != INDEX_NONE && NumSteadyMismatches == 0,
		FString::Printf(TEXT("in the last 20 engine frames the newest input the server holds is the one the owner built %d engine frames earlier on all but %d; the case needs that to hold in the steady state"), Delay, NumSteadyMismatches)))
	{
		return;
	}

	/** The first engine frame the server holds an input at all, and the frames from there on: each message brings the input built the same number of frames earlier. */
	int32 FirstIndex = INDEX_NONE;
	for (int32 Index = 0; Index < Sampler.Num() && FirstIndex == INDEX_NONE; ++Index)
	{
		FirstIndex = Sampler[Index].Server.InputHistoryLatestServerFrame != INDEX_NONE ? Index : INDEX_NONE;
	}
	const int32 NumFirstFrames = 16;
	int32 NumBehind = 0;
	int32 MaxFramesBehind = 0;
	int32 NumJudged = 0;
	for (int32 Index = FirstIndex; FirstIndex != INDEX_NONE && Index < FirstIndex + NumFirstFrames && Index <= LastIndex; ++Index)
	{
		if (Index - Delay < 0)
		{
			continue;
		}
		++NumJudged;
		const int32 FramesBehind = (Sampler[Index - Delay].OwnerUpcomingFrame - 1) - Sampler[Index].Server.InputHistoryLatestServerFrame;
		NumBehind += FramesBehind != 0 ? 1 : 0;
		MaxFramesBehind = FMath::Max(MaxFramesBehind, FramesBehind);
	}
	LogValue(TEXT("FirstEngineFrameWithServerInput"), FirstIndex);
	LogValue(TEXT("FirstFramesBehind"), NumBehind);
	LogValue(TEXT("MaxFramesBehind"), MaxFramesBehind);
	CheckNumbered(CaseId, 1, FirstIndex != INDEX_NONE && NumJudged == NumFirstFrames && NumBehind == 0,
		FString::Printf(TEXT("on %d of the first %d engine frames the server holds inputs, its newest input is not the newest of the message that arrived, by up to %d frames; expected every entry of the first messages to be consumed, as later"),
			NumBehind, NumJudged, MaxFramesBehind));

	RecorderHash.Add(Delay);
	RecorderHash.Add(NumBehind);
	RecorderHash.Add(MaxFramesBehind);
}

void FNetPhysFlowNpcInputSpec::RunResimOnInputReceive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bTriggerResim)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.TriggerResimOnInputReceive"), bTriggerResim ? TEXT("1") : TEXT("0") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	FSampler Sampler(Fixture, Pawn);
	/** One light steady move: the observer predicts the pawn exactly, so nothing but a received input asks it to resimulate. */
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = 0.2f;
	Sampler.Tick(40);
	const int32 FirstSample = Sampler.Num();
	const int32 NumJudgedFrames = 30;
	Sampler.Tick(NumJudgedFrames);

	/** Per engine frame of the window the observer receives one newer input: one resimulation, from the latest state frame it had received by then. */
	int32 NumFramesWithoutOneResim = 0;
	int32 NumResims = 0;
	int32 NumNotFromLatestState = 0;
	int32 FirstStartMinusLatestState = 0;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const FFrameSample& Sample = Sampler[Index];
		const int32 NumInFrame = Sample.ObserverNumResims - Sampler[Index - 1].ObserverNumResims;
		NumFramesWithoutOneResim += NumInFrame == 1 ? 0 : 1;
		for (int32 ResimIndex = Sampler[Index - 1].ObserverNumResims; ResimIndex < Sample.ObserverNumResims; ++ResimIndex)
		{
			const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(ObserverWorld, ResimIndex);
			FirstStartMinusLatestState = NumResims == 0 ? Resim.StartServerFrame - Sample.Observer.LatestReceivedStateServerFrame : FirstStartMinusLatestState;
			++NumResims;
			NumNotFromLatestState += Resim.StartServerFrame == Sample.Observer.LatestReceivedStateServerFrame ? 0 : 1;
		}
	}
	const int32 NumOwnerResims = Sampler.Last().OwnerNumResims - Sampler[FirstSample - 1].OwnerNumResims;
	LogValue(TEXT("ObserverResims"), NumResims);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("FirstResimStartMinusLatestState"), FirstStartMinusLatestState);
	CheckNumbered(CaseId, 1, NumFramesWithoutOneResim == 0,
		FString::Printf(TEXT("the observer resimulated %d times in %d engine frames, %d frames without exactly one; expected one for every frame a newer input arrives in"), NumResims, NumJudgedFrames, NumFramesWithoutOneResim));
	CheckNumbered(CaseId, 2, NumResims > 0 && NumNotFromLatestState == 0,
		FString::Printf(TEXT("%d of the observer's %d resimulations do not start at the latest state frame it had received (the first starts %d frames from it); expected every one to start there"), NumNotFromLatestState, NumResims, FirstStartMinusLatestState));
	CheckNumbered(CaseId, 3, NumOwnerResims == 0,
		FString::Printf(TEXT("the owner resimulated %d times; expected none: the setting is for simulated proxies"), NumOwnerResims));

	RecorderHash.Add(NumFramesWithoutOneResim);
	RecorderHash.Add(NumResims);
	RecorderHash.Add(NumNotFromLatestState);
	RecorderHash.Add(NumOwnerResims);
}

void FNetPhysFlowNpcInputSpec::RunRemoteInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bSendAllUnsent)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeLossOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.RemoteInputSendAllUnsent"), bSendAllUnsent ? TEXT("1") : TEXT("0") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);

	/** Two owner packets lost: the next message brings the server three inputs it has not sent on, one more than a remote update holds by default. */
	FLossWindow Window = LoseOwnerPackets(Fixture, Sampler, 2, 14);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);
	int32 NumFrames = 0;
	int32 NumServerHolds = 0;
	int32 NumObserverLacks = 0;
	for (int32 Frame = Window.FromFrame; Frame <= Window.ToFrame; ++Frame)
	{
		const float* OwnerValue = OwnerValues.Find(Frame);
		const FNetPhysPawnHistoryEntry ServerEntry = Host.GetPawnHistoryEntry(Pawn, ServerWorld, /*bStateHistory*/ false, Frame);
		const FNetPhysPawnHistoryEntry ObserverEntry = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ false, Frame);
		/** Held means held as the owner built it: a frame a merge made up on the way has another value. */
		const bool bServerHolds = OwnerValue != nullptr && ServerEntry.bIsValid && ServerEntry.Value == *OwnerValue && (ServerEntry.Flags & ReceivedFlag) != 0;
		const bool bObserverHolds = OwnerValue != nullptr && ObserverEntry.bIsValid && ObserverEntry.Value == *OwnerValue;
		++NumFrames;
		NumServerHolds += bServerHolds ? 1 : 0;
		NumObserverLacks += (bServerHolds && !bObserverHolds) ? 1 : 0;
	}
	LogValue(TEXT("BufferFrames"), Window.BufferFrames);
	LogValue(TEXT("FramesTheServerHolds"), NumServerHolds);
	LogValue(TEXT("FramesTheObserverLacks"), NumObserverLacks);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), NumServerHolds == NumFrames,
		FString::Printf(TEXT("the server holds the owner's input of %d of the %d frames around the loss; the case needs a loss the server's buffer covers, so that every frame is the server's to send on"), NumServerHolds, NumFrames)))
	{
		return;
	}
	if (bSendAllUnsent)
	{
		CheckNumbered(CaseId, 1, NumObserverLacks == 0,
			FString::Printf(TEXT("with every unsent input sent on, the observer's input history lacks %d of the %d frames the server holds; expected none"), NumObserverLacks, NumFrames));
	}
	else
	{
		/** Characterization: a remote update holds the two newest inputs, so of three that arrive in one message the oldest never reaches an observer. */
		CheckNumbered(CaseId, 1, NumObserverLacks == 1,
			FString::Printf(TEXT("with a fixed two inputs per remote update, the observer's input history lacks %d of the %d frames the server holds; pinned: one, the oldest of the three that arrived in one message"), NumObserverLacks, NumFrames));
	}

	RecorderHash.Add(Window.BufferFrames);
	RecorderHash.Add(NumServerHolds - NumFrames);
	RecorderHash.Add(NumObserverLacks);
}

void FNetPhysFlowNpcInputSpec::RunInputOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = ENetPhysPawnModel::LegacyInputOnly;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(100);
	const FNetPhysInputComparison Comparison = NpcRows::CompareLastInputs(Fixture, Pawn, OwnerWorld, 60);
	CheckNumbered(TEXT("INP-17"), 1, Comparison.NumServerFrames == 60 && Comparison.NumEqual == 60 && Comparison.NumNotReceived == 0,
		FString::Printf(TEXT("input-only registration: %s; expected the owner's input of the same frame on each of the last 60 frames"), *NpcRows::DescribeInputs(Comparison)));

	const int32 ToObserverFrame = Fixture.GetUpcomingServerFrame(ObserverWorld) - 1;
	const int32 FromObserverFrame = ToObserverFrame - 59;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, 6);
	Sampler.Tick(12);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore) : FNetPhysResimRow();
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);

	int32 NumObserverApplied = 0;
	int32 NumObserverNotOwners = 0;
	for (const FNetPhysPawnCallbackRow& Row : ObserverRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FromObserverFrame && Row.ServerFrame <= ToObserverFrame)
		{
			const float* OwnerValue = OwnerValues.Find(Row.DataServerFrame);
			++NumObserverApplied;
			NumObserverNotOwners += (OwnerValue != nullptr && *OwnerValue == Row.Value) ? 0 : 1;
		}
	}
	LogValue(TEXT("ObserverInputsApplied"), NumObserverApplied);
	CheckNumbered(TEXT("INP-17"), 2, NumObserverApplied == 60 && NumObserverNotOwners == 0,
		FString::Printf(TEXT("on its last 60 frames the observer applied %d inputs outside a resimulation and %d of them do not hold the owner's value of their frame; expected one of the owner's inputs on every step"), NumObserverApplied, NumObserverNotOwners));

	int32 NumResimInputs = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		NumResimInputs += (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.bIsResim && Row.LocalFrame >= Resim.StartLocalFrame && Row.LocalFrame < Resim.StartLocalFrame + Resim.NumSteps) ? 1 : 0;
	}
	LogValue(TEXT("OwnerResims"), NumResims);
	CheckNumbered(TEXT("INP-17"), 3, NumResims == 1 && Resim.NumSteps > 0 && NumResimInputs == Resim.NumSteps,
		FString::Printf(TEXT("the owner resimulated %d times; in the first, of %d steps, it applied %d inputs; expected one resimulation with one input applied on every step"), NumResims, Resim.NumSteps, NumResimInputs));

	const int32 NumStateCallbacks = NpcRows::Count(ServerRows, ENetPhysPawnCallback::BuildState, NpcRows::EStep::Any) + NpcRows::Count(ServerRows, ENetPhysPawnCallback::ApplyState, NpcRows::EStep::Any)
		+ NpcRows::Count(OwnerRows, ENetPhysPawnCallback::BuildState, NpcRows::EStep::Any) + NpcRows::Count(OwnerRows, ENetPhysPawnCallback::ApplyState, NpcRows::EStep::Any)
		+ NpcRows::Count(ObserverRows, ENetPhysPawnCallback::BuildState, NpcRows::EStep::Any) + NpcRows::Count(ObserverRows, ENetPhysPawnCallback::ApplyState, NpcRows::EStep::Any);
	CheckNumbered(TEXT("INP-17"), 4, NumStateCallbacks == 0,
		FString::Printf(TEXT("%d state callbacks ran on the server, the owner and the observer; expected none: no state type is registered"), NumStateCallbacks));

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumObserverNotOwners);
	RecorderHash.Add(NumResimInputs - Resim.NumSteps);
	RecorderHash.Add(NumStateCallbacks);
}

void FNetPhysFlowNpcInputSpec::RunConsumerDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = ENetPhysPawnModel::Legacy;
	/** The component is added to the pawn beside the drive, not created inside it: the drive can go and the component stays a replicated part of the pawn. */
	Params.Component = ENetPhysPawnComponent::AddedAtInitialize;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(60);

	/** The owner's rows go with its drive, so the last input it built is read before the drive is destroyed. */
	const TArray<FNetPhysPawnCallbackRow> OwnerRowsBefore = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 LastBuiltFrame = NpcRows::GetLastFrame(OwnerRowsBefore, ENetPhysPawnCallback::BuildInput, NpcRows::EStep::Forward);
	const FNetPhysPawnCallbackRow* LastBuilt = FindForwardRow(OwnerRowsBefore, ENetPhysPawnCallback::BuildInput, LastBuiltFrame);
	if (!Check(TEXT("INP-18.Script"), LastBuilt != nullptr, TEXT("the owner built an input before its drive was destroyed")))
	{
		return;
	}
	CA_ASSUME(LastBuilt != nullptr);
	const float LastBuiltValue = LastBuilt->Value;
	Host.DestroyPawnDrive(Pawn, OwnerWorld);
	Sampler.Tick(40);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 FromFrame = LastBuiltFrame + 3;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);

	/** Characterization: with its consumer gone the owner's component still records and sends an input on every step, stamped with the new frame and holding the last value its consumer built. */
	int32 NumApplied = 0;
	int32 NumStale = 0;
	int32 NumReceivedUnaltered = 0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		if (const FNetPhysPawnCallbackRow* Applied = FindForwardRow(ServerRows, ENetPhysPawnCallback::ApplyInput, Frame))
		{
			++NumApplied;
			NumStale += Applied->Value == LastBuiltValue ? 1 : 0;
			NumReceivedUnaltered += ((Applied->Flags & ReceivedFlag) != 0 && (Applied->Flags & AlteredFlag) == 0) ? 1 : 0;
		}
	}
	const int32 NumFrames = ToFrame - FromFrame + 1;
	LogValue(TEXT("FramesAfterDestroy"), NumFrames);
	LogValue(TEXT("ServerInputsApplied"), NumApplied);
	LogValue(TEXT("ServerInputsWithLastValue"), NumStale);
	LogValue(TEXT("ServerInputsReceivedUnaltered"), NumReceivedUnaltered);
	Check(TEXT("INP-18.1"), NumFrames > 10 && NumApplied == NumFrames && NumStale == NumFrames && NumReceivedUnaltered == NumFrames,
		FString::Printf(TEXT("on the %d server frames after the owner's consumer was destroyed the server applied %d inputs; %d hold the last value the consumer built (%.4f) and %d are flagged received and not altered; pinned: all of them"),
			NumFrames, NumApplied, NumStale, LastBuiltValue, NumReceivedUnaltered));

	RecorderHash.Add(NumApplied - NumFrames);
	RecorderHash.Add(NumStale - NumFrames);
	RecorderHash.Add(NumReceivedUnaltered - NumFrames);
}

void FNetPhysFlowNpcInputSpec::RunStepsPerFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, float FrameScale)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(30);
	/** Every world's engine frame is FrameScale physics steps long from here on: two steps in a frame, or a step in every other frame. */
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Fixture.SetFrameSeconds(WorldIndex, Fixture.GetStepSeconds() * FrameScale);
	}
	Sampler.Tick(30);
	const int32 FirstSample = Sampler.Num();
	Sampler.Tick(FrameScale > 1.0f ? 40 : 80);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> OwnerValues = GetForwardValuesByFrame(OwnerRows, ENetPhysPawnCallback::BuildInput);

	/** Per engine frame of the window: the steps the owner ran in it, and whether each built the move written before that frame or before the frame earlier. */
	int32 NumSteps = 0;
	int32 NumEngineFramesWithoutStep = 0;
	int32 NumEngineFramesWithSeveralSteps = 0;
	int32 NumBuiltFromThisFrame = 0;
	int32 NumBuiltFromFrameBefore = 0;
	const int32 FromOwnerFrame = Sampler[FirstSample - 1].OwnerUpcomingFrame;
	const int32 ToOwnerFrame = Sampler.Last().OwnerUpcomingFrame - 1;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const int32 NumInFrame = Sampler[Index].OwnerUpcomingFrame - Sampler[Index - 1].OwnerUpcomingFrame;
		NumEngineFramesWithoutStep += NumInFrame == 0 ? 1 : 0;
		NumEngineFramesWithSeveralSteps += NumInFrame > 1 ? 1 : 0;
		for (int32 Frame = Sampler[Index - 1].OwnerUpcomingFrame; Frame < Sampler[Index].OwnerUpcomingFrame; ++Frame)
		{
			const float* Built = OwnerValues.Find(Frame);
			++NumSteps;
			NumBuiltFromThisFrame += (Built != nullptr && *Built == Sampler[Index].OwnerMove) ? 1 : 0;
			NumBuiltFromFrameBefore += (Built != nullptr && *Built == Sampler[Index - 1].OwnerMove) ? 1 : 0;
		}
	}
	const int32 NumFramesWithoutOneBuild = NpcRows::CountFramesWithoutExactlyOne(OwnerRows, ENetPhysPawnCallback::BuildInput, FromOwnerFrame, ToOwnerFrame);
	LogValue(TEXT("OwnerSteps"), NumSteps);
	LogValue(TEXT("EngineFramesWithoutStep"), NumEngineFramesWithoutStep);
	LogValue(TEXT("EngineFramesWithSeveralSteps"), NumEngineFramesWithSeveralSteps);
	LogValue(TEXT("BuiltFromThisFramesWrite"), NumBuiltFromThisFrame);
	LogValue(TEXT("BuiltFromTheWriteBefore"), NumBuiltFromFrameBefore);
	const bool bCadenceIsAsMeant = FrameScale > 1.0f ? (NumEngineFramesWithSeveralSteps > 10) : (NumEngineFramesWithoutStep > 10);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), bCadenceIsAsMeant,
		FString::Printf(TEXT("the owner ran %d steps in the window, %d engine frames had none and %d had several; the case needs %s"), NumSteps, NumEngineFramesWithoutStep, NumEngineFramesWithSeveralSteps,
			FrameScale > 1.0f ? TEXT("frames with several steps") : TEXT("frames without a step"))))
	{
		return;
	}
	CheckNumbered(CaseId, 1, NumSteps > 0 && NumFramesWithoutOneBuild == 0,
		FString::Printf(TEXT("%d of the owner's %d steps have no input built or more than one; expected exactly one per step"), NumFramesWithoutOneBuild, NumSteps));
	CheckNumbered(CaseId, 2, NumBuiltFromThisFrame == NumSteps || NumBuiltFromFrameBefore == NumSteps,
		FString::Printf(TEXT("of the owner's %d steps, %d built the move written before their own engine frame and %d the one written before the frame earlier; expected every step to build from the newest write it can have, the same age for all"),
			NumSteps, NumBuiltFromThisFrame, NumBuiltFromFrameBefore));

	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 FromFrame = FMath::Max(Sampler[FirstSample - 1].ServerUpcomingFrame, FromOwnerFrame);
	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FromFrame, ToFrame);
	const int32 NumAltered = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame, AlteredFlag, 0);
	CheckNumbered(CaseId, 3, Comparison.NumServerFrames == ToFrame - FromFrame + 1 && Comparison.NumEqual == Comparison.NumServerFrames && NumAltered == 0,
		FString::Printf(TEXT("server frames %d to %d: %s, %d altered; expected the owner's input of the same frame on every frame"), FromFrame, ToFrame, *NpcRows::DescribeInputs(Comparison), NumAltered));

	/** A message is handed to the physics thread once: with two steps in an engine frame the second step has nothing left to validate. */
	int32 NumValidations = 0;
	int32 NumValidationsOnLaterSteps = 0;
	for (int32 Index = FirstSample; Index < Sampler.Num(); ++Index)
	{
		const int32 FirstStepFrame = Sampler[Index - 1].ServerUpcomingFrame;
		for (const FNetPhysPawnCallbackRow& Row : ServerRows)
		{
			if (Row.Kind == ENetPhysPawnCallback::ValidateInput && Row.ServerFrame >= FirstStepFrame && Row.ServerFrame < Sampler[Index].ServerUpcomingFrame)
			{
				++NumValidations;
				NumValidationsOnLaterSteps += Row.ServerFrame > FirstStepFrame ? 1 : 0;
			}
		}
	}
	LogValue(TEXT("ServerValidations"), NumValidations);
	LogValue(TEXT("ServerValidationsOnLaterSteps"), NumValidationsOnLaterSteps);
	CheckNumbered(CaseId, 4, NumValidations > 0 && NumValidationsOnLaterSteps == 0,
		FString::Printf(TEXT("the server validated %d received inputs in the window, %d of them on a step that was not the first of its engine frame; expected the received data to be processed on the first step only"), NumValidations, NumValidationsOnLaterSteps));

	RecorderHash.Add(NumFramesWithoutOneBuild);
	RecorderHash.Add(NumBuiltFromThisFrame == NumSteps ? 0 : 1);
	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumValidationsOnLaterSteps);
}

void FNetPhysFlowNpcInputSpec::RunSustainedLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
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
	FSampler Sampler(Fixture, Pawn);
	const float StepSeconds = Fixture.GetStepSeconds();
	/** np2.Resim.DynamicInputReplicationScaling: at least 2 inputs, at most a tenth of a second of them and never more than 16, one more every 2 s with holes, one fewer every 10 s without. */
	const int32 MinInputs = 2;
	const int32 MaxInputs = FMath::Min(16, FMath::CeilToInt32(0.1f / StepSeconds));
	const int32 IncreaseFrames = FMath::CeilToInt32(2.0f / StepSeconds);
	const int32 DecreaseFrames = FMath::CeilToInt32(10.0f / StepSeconds);
	Sampler.Tick(1);
	LogValue(TEXT("CountAtStart"), Sampler.Last().Server.InputsToNetworkOwner);

	/** No loss: the count comes down to its minimum once the first decrease interval has passed. */
	int32 NumFramesToMinimum = 0;
	while (NumFramesToMinimum < DecreaseFrames + 150 && Sampler.Last().Server.InputsToNetworkOwner != MinInputs)
	{
		Sampler.Tick(1);
		++NumFramesToMinimum;
	}
	LogValue(TEXT("FramesToMinimum"), NumFramesToMinimum);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), Sampler.Last().Server.InputsToNetworkOwner == MinInputs && MaxInputs > MinInputs,
		FString::Printf(TEXT("without loss the server asks the owner for %d inputs per message after %d frames; the case needs the minimum of %d, below the cap of %d"), Sampler.Last().Server.InputsToNetworkOwner, NumFramesToMinimum, MinInputs, MaxInputs)))
	{
		return;
	}

	/** Sustained loss: five of every ten owner packets, until the count is at its cap. */
	int32 NumFramesToCap = 0;
	int32 HighestCount = Sampler.Last().Server.InputsToNetworkOwner;
	while (NumFramesToCap < IncreaseFrames * (MaxInputs - MinInputs) + 60 && Sampler.Last().Server.InputsToNetworkOwner < MaxInputs)
	{
		Fixture.SetDropPackets(OwnerWorld, true);
		Sampler.Tick(5);
		Fixture.SetDropPackets(OwnerWorld, false);
		Sampler.Tick(5);
		NumFramesToCap += 10;
		HighestCount = FMath::Max(HighestCount, Sampler.Last().Server.InputsToNetworkOwner);
	}
	const int32 CountAfterLoss = Sampler.Last().Server.InputsToNetworkOwner;
	Sampler.Tick(10);
	const int32 OwnerCountAfterLoss = Sampler.Last().Owner.InputsToNetworkOwner;
	LogValue(TEXT("Cap"), MaxInputs);
	LogValue(TEXT("FramesToCap"), NumFramesToCap);
	LogValue(TEXT("HighestCount"), HighestCount);
	LogValue(TEXT("OwnerCountAfterLoss"), OwnerCountAfterLoss);
	CheckNumbered(CaseId, 1, CountAfterLoss == MaxInputs && HighestCount == MaxInputs,
		FString::Printf(TEXT("under sustained loss the server asks for %d inputs per message after %d frames, %d at most; expected the count to climb to the cap of %d and no further"), CountAfterLoss, NumFramesToCap, HighestCount, MaxInputs));
	CheckNumbered(CaseId, 2, OwnerCountAfterLoss == CountAfterLoss,
		FString::Printf(TEXT("ten frames later the owner holds a count of %d; expected the server's %d"), OwnerCountAfterLoss, CountAfterLoss));

	/** No loss again: the count returns to its minimum, and not before a decrease interval has passed. */
	int32 NumFramesToReturn = 10;
	while (NumFramesToReturn < DecreaseFrames + IncreaseFrames + 120 && Sampler.Last().Server.InputsToNetworkOwner != MinInputs)
	{
		Sampler.Tick(1);
		++NumFramesToReturn;
	}
	LogValue(TEXT("FramesToReturn"), NumFramesToReturn);
	CheckNumbered(CaseId, 3, Sampler.Last().Server.InputsToNetworkOwner == MinInputs && NumFramesToReturn >= DecreaseFrames - IncreaseFrames,
		FString::Printf(TEXT("after the loss the server asks for %d inputs per message %d frames later; expected the minimum of %d again, after a decrease interval of %d frames from its last change and not sooner"),
			Sampler.Last().Server.InputsToNetworkOwner, NumFramesToReturn, MinInputs, DecreaseFrames));

	RecorderHash.Add(MaxInputs);
	RecorderHash.Add(HighestCount);
	RecorderHash.Add(OwnerCountAfterLoss);
	RecorderHash.Add(Sampler.Last().Server.InputsToNetworkOwner);
}

void FNetPhysFlowNpcInputSpec::RunCountAtSixteen(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	/** 180 steps a second: a tenth of a second of inputs is 18, so the cap is the limit of 16. The count goes up every quarter second instead of every two, which only shortens the climb. */
	Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / 180.0f;
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.IncreaseTimeInterval"), TEXT("0.25") });
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(120);
	const int32 MaxInputs = FMath::Min(16, FMath::CeilToInt32(0.1f / Fixture.GetStepSeconds()));

	/** Sustained loss: 24 of every 36 owner packets, more than any buffer and count cover, until the count is at its cap. */
	int32 NumFramesToCap = 0;
	while (NumFramesToCap < 3600 && Sampler.Last().Server.InputsToNetworkOwner < MaxInputs)
	{
		Fixture.SetDropPackets(OwnerWorld, true);
		Sampler.Tick(24);
		Fixture.SetDropPackets(OwnerWorld, false);
		Sampler.Tick(12);
		NumFramesToCap += 36;
	}
	const int32 CountAtCap = Sampler.Last().Server.InputsToNetworkOwner;
	LogValue(TEXT("Cap"), MaxInputs);
	LogValue(TEXT("FramesToCap"), NumFramesToCap);
	LogValue(TEXT("CountAfterLoss"), CountAtCap);
	if (!Check(*FString::Printf(TEXT("%s.Script"), *CaseId), MaxInputs == 16 && CountAtCap == 16,
		FString::Printf(TEXT("under sustained loss the server asks for %d inputs per message after %d frames, with a cap of %d; the case needs the count at 16"), CountAtCap, NumFramesToCap, MaxInputs)))
	{
		return;
	}

	/** No loss from here on, and the count stays at 16 for the ten seconds of the decrease interval. */
	Sampler.Tick(300);
	const int32 OwnerCount = Sampler.Last().Owner.InputsToNetworkOwner;
	const FNetPhysInputComparison Comparison = NpcRows::CompareLastInputs(Fixture, Pawn, OwnerWorld, 120);
	LogValue(TEXT("OwnerCount"), OwnerCount);
	LogValue(TEXT("Equal"), Comparison.NumEqual);
	LogValue(TEXT("NotReceived"), Comparison.NumNotReceived);
	CheckNumbered(CaseId, 1, OwnerCount == 16 && Comparison.NumServerFrames == 120 && Comparison.NumEqual == 120 && Comparison.NumNotReceived == 0,
		FString::Printf(TEXT("with the owner sending %d inputs per message and nothing lost: %s; expected the owner's input of the same frame on each of the last 120 frames"), OwnerCount, *NpcRows::DescribeInputs(Comparison)));

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(OwnerCount);
}

void FNetPhysFlowNpcInputSpec::RunFarFutureFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bLogLegacyValidation = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeLossOptions(Context), Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);

	/** One input of the owner is stamped 100000 frames ahead: what a hostile client can send. Everything after it is honest. */
	const int32 HostileFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.StampNextPawnInputAhead(Pawn, OwnerWorld, 100000);
	Sampler.Tick(150);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 FromFrame = HostileFrame + 6;
	const int32 NumFrames = ToFrame - FromFrame + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FromFrame, ToFrame);
	const int32 NumAltered = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame, AlteredFlag, 0);
	const int32 ServerLatestFrame = Sampler.Last().Server.InputHistoryLatestServerFrame;
	LogValue(TEXT("FramesJudged"), NumFrames);
	LogValue(TEXT("Equal"), Comparison.NumEqual);
	LogValue(TEXT("Altered"), NumAltered);
	LogValue(TEXT("ServerLatestInputFrameAheadOfStep"), ServerLatestFrame - ToFrame);
	CheckNumbered(CaseId, 1, NumFrames >= 100 && Comparison.NumServerFrames == NumFrames && Comparison.NumEqual == NumFrames && NumAltered == 0,
		FString::Printf(TEXT("after one input stamped 100000 frames ahead, server frames %d to %d: %s, %d altered; expected the owner's honest inputs to be applied as before"), FromFrame, ToFrame, *NpcRows::DescribeInputs(Comparison), NumAltered));
	CheckNumbered(CaseId, 2, ServerLatestFrame - ToFrame <= 64,
		FString::Printf(TEXT("the newest frame of the server's input history is %d frames ahead of its step; expected the far-future input to be refused, so the history ends at most a buffer ahead"), ServerLatestFrame - ToFrame));

	/** Every honest input reaches the server's validation; a validation row is the physics thread being handed an input. */
	TArray<int32> NumValidationsPerFrame;
	NumValidationsPerFrame.SetNumZeroed(FMath::Max(NumFrames, 0));
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ValidateInput && Row.DataServerFrame >= FromFrame && Row.DataServerFrame <= ToFrame)
		{
			++NumValidationsPerFrame[Row.DataServerFrame - FromFrame];
		}
	}
	int32 NumNotValidated = 0;
	for (int32 FrameIndex = 0; FrameIndex < NumValidationsPerFrame.Num(); ++FrameIndex)
	{
		NumNotValidated += NumValidationsPerFrame[FrameIndex] == 0 ? 1 : 0;
	}
	LogValue(TEXT("InputsNotValidated"), NumNotValidated);
	CheckNumbered(CaseId, 3, NumNotValidated == 0,
		FString::Printf(TEXT("%d of the %d honest inputs after the far-future one were never validated by the server; expected every one validated"), NumNotValidated, NumFrames));

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumAltered);
	RecorderHash.Add(ServerLatestFrame - ToFrame > 64 ? 1 : 0);
	RecorderHash.Add(NumNotValidated);
}

void FNetPhysFlowNpcInputSpec::RunHostileClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bFarFutureFrame, bool bJudgeOtherClientsPrediction)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	if (!Fixture.SetUp(*this, MakeLossOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** Two pawns ten metres apart: the hostile client's, whose inputs the server validates, and another client's. */
	const float Clamp = 0.4f;
	FNetPhysPawnParams HostileParams;
	HostileParams.OwnerClient = OwnerClient;
	HostileParams.Model = Model;
	HostileParams.bLogLegacyValidation = true;
	HostileParams.ValidationClamp = Clamp;
	HostileParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId HostilePawn = Host.SpawnPawn(HostileParams);
	FNetPhysPawnParams OtherParams;
	OtherParams.OwnerClient = ObserverClient;
	OtherParams.Model = Model;
	OtherParams.Location = FVector(0.0, 1000.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId OtherPawn = Host.SpawnPawn(OtherParams);
	if (!NpcRows::WaitForPawn(*this, HostilePawn, /*bHasOwner*/ true) || !NpcRows::WaitForPawn(*this, OtherPawn, /*bHasOwner*/ true))
	{
		return;
	}

	/** Each client feeds its own pawn a move no two frames have alike; then the hostile one sends one input stamped far in the future, or six moves that are not finite. */
	const int32 NumFramesBefore = 120;
	const int32 HostileFrom = NumFramesBefore;
	const int32 NumFrames = NumFramesBefore + 6 + 150;
	int32 FirstFrameBefore = 0;
	int32 LastFrameBefore = 0;
	int32 FirstFrameAfter = 0;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		const int32 EngineFrame = Fixture.GetEngineFrame();
		const bool bNotFinite = !bFarFutureFrame && Index >= HostileFrom && Index < HostileFrom + 6;
		if (Index == 40)
		{
			FirstFrameBefore = Fixture.GetUpcomingServerFrame(ObserverWorld);
		}
		if (Index == HostileFrom)
		{
			LastFrameBefore = Fixture.GetUpcomingServerFrame(ObserverWorld) - 1;
			if (bFarFutureFrame)
			{
				Host.StampNextPawnInputAhead(HostilePawn, OwnerWorld, 100000);
			}
		}
		if (Index == HostileFrom + 6)
		{
			FirstFrameAfter = Fixture.GetUpcomingServerFrame(ObserverWorld) + 2;
		}
		Host.SetPawnMoveInputInWorld(HostilePawn, OwnerWorld, FVector2D(bNotFinite ? std::numeric_limits<double>::infinity() : static_cast<double>(GetDistinctMove(EngineFrame)), 0.0));
		Host.SetPawnMoveInputInWorld(OtherPawn, ObserverWorld, FVector2D(GetGrowingMove(EngineFrame), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 FromFrame = ToFrame - 199;

	/** The other client's own first prediction of its pawn against the server, after the hostile input against before it. */
	int32 NumComparedBefore = 0;
	int32 NumComparedAfter = 0;
	const double ErrorBeforeCm = Fixture.GetRecorder().MeasureMaxPositionError(ObserverWorld, ServerWorld, OtherPawn.Index, FirstFrameBefore, LastFrameBefore, ENetPhysPass::First, NumComparedBefore);
	const double ErrorAfterCm = Fixture.GetRecorder().MeasureMaxPositionError(ObserverWorld, ServerWorld, OtherPawn.Index, FirstFrameAfter, ToFrame, ENetPhysPass::First, NumComparedAfter);
	LogValue(TEXT("OtherPawnErrorBeforeCm"), ErrorBeforeCm);
	LogValue(TEXT("OtherPawnErrorAfterCm"), ErrorAfterCm);
	LogValue(TEXT("OtherClientResims"), Fixture.GetRecorder().NumResims(ObserverWorld));
	if (bJudgeOtherClientsPrediction)
	{
		CheckNumbered(CaseId, 1, NumComparedBefore >= 60 && NumComparedAfter >= 60 && ErrorAfterCm <= FMath::Max(ErrorBeforeCm * 1.5, 0.01),
			FString::Printf(TEXT("the other client predicted its own pawn within %.4f cm of the server over %d frames after the hostile input and within %.4f cm over %d frames before it; expected no more than half as much again after: nothing was done to that pawn"),
				ErrorAfterCm, NumComparedAfter, ErrorBeforeCm, NumComparedBefore));
		RecorderHash.Add(ErrorAfterCm <= FMath::Max(ErrorBeforeCm * 1.5, 0.01) ? 1 : 0);
		return;
	}

	/** The other client's pawn through all of it: the server applies what that client built, frame for frame. */
	const TArray<FNetPhysPawnCallbackRow> OtherServerRows = Host.GetPawnCallbackRows(OtherPawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OtherOwnerRows = Host.GetPawnCallbackRows(OtherPawn, ObserverWorld);
	const FNetPhysInputComparison Comparison = CompareAppliedInputs(OtherServerRows, OtherOwnerRows, FromFrame, ToFrame);
	const int32 NumAltered = CountForwardWithFlags(OtherServerRows, ENetPhysPawnCallback::ApplyInput, FromFrame, ToFrame, AlteredFlag, 0);
	LogValue(TEXT("OtherPawnEqual"), Comparison.NumEqual);
	LogValue(TEXT("OtherPawnAltered"), NumAltered);
	CheckNumbered(CaseId, 1, Comparison.NumServerFrames == 200 && Comparison.NumEqual == 200 && Comparison.NumNotReceived == 0 && NumAltered == 0,
		FString::Printf(TEXT("the other client's pawn, server frames %d to %d: %s, %d altered; expected that client's input of the same frame on every frame, whatever the hostile client sends"), FromFrame, ToFrame, *NpcRows::DescribeInputs(Comparison), NumAltered));

	/** The hostile client's pawn: nothing the server applied is out of the range its validation allows. */
	const TArray<FNetPhysPawnCallbackRow> HostileServerRows = Host.GetPawnCallbackRows(HostilePawn, ServerWorld);
	int32 NumApplied = 0;
	int32 NumOutOfRange = 0;
	int32 NumNotFiniteValidated = 0;
	for (const FNetPhysPawnCallbackRow& Row : HostileServerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.ServerFrame >= FromFrame)
		{
			++NumApplied;
			NumOutOfRange += (FMath::IsFinite(Row.Value) && FMath::Abs(Row.Value) <= Clamp) ? 0 : 1;
		}
		NumNotFiniteValidated += (Row.Kind == ENetPhysPawnCallback::ValidateInput && !FMath::IsFinite(Row.Value)) ? 1 : 0;
	}
	LogValue(TEXT("HostileInputsApplied"), NumApplied);
	LogValue(TEXT("HostileInputsOutOfRange"), NumOutOfRange);
	LogValue(TEXT("NotFiniteInputsValidated"), NumNotFiniteValidated);
	if (!bFarFutureFrame)
	{
		CheckNumbered(CaseId, 2, NumApplied >= 190 && NumOutOfRange == 0 && NumNotFiniteValidated >= 6,
			FString::Printf(TEXT("the hostile client's pawn: the server validated %d inputs that were not finite and applied %d inputs, %d of them not finite or outside the %.1f its validation allows; expected the inputs that are not finite to reach the validation and none to get past it"),
				NumNotFiniteValidated, NumApplied, NumOutOfRange, Clamp));
	}

	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumAltered);
	RecorderHash.Add(NumOutOfRange);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
