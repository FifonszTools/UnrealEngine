// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcRoles, second file: the role matrix on the payload data model, and who builds, sends and applies the input as control of a pawn moves. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRolesMoreSpec, "Flow.NpcRoles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** A floor and one pawn built as Params say, every client synced and the pawn in every world; an invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const UE::NetPhysics::Tests::FNetPhysPawnParams& Params);
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunRoleMatrixPayload(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunServerControlled(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunPossessionMoves(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgePhysicsThreadRole);
	void RunUnpossessAndBack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunStopRelayingDeferred(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeLastInput);
	void RunStopRelayingDeferredWithoutOutput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOwnerChain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunConsumerFault(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bReadInputInResim);
	void RunSwapInPlace(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	/** In one engine frame: control of the pawn goes to the server or back to the player, the pawn is teleported sideways with its velocity kept, and the owner is asked to resimulate. */
	void SwapControlInPlace(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, bool bToServer);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	/** One write of the server's move input and the server frames that stepped in the engine frame after it. */
	struct FServerWrite
	{
		float Value = 0.0f;
		int32 FromFrame = 0;
		int32 ToFrame = 0;
	};

	/** Writes a move no other write of the case has to the server's drive before each of NumEngineFrames engine frames. */
	void TickWithServerWrites(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumEngineFrames, TArray<FServerWrite>& Writes);
	/** Sets the engine frame time of every world to Scale physics steps. */
	void SetFrameScale(float Scale);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 NumWorlds = 3;
	/** The move a drive is fed where the case expects it to go nowhere. */
	static constexpr float IgnoredMove = 0.9f;
	/** Ceilings and floors: about 1.5 times, or two thirds of, what the first clean run measured. */
	static constexpr double MaxProxyErrorCm = 143.0;
	static constexpr double MaxHandBackErrorCm = 49.0;
	static constexpr double MaxHealthyFeedErrorCm = 0.0001;
	static constexpr double MinFeedFaultErrorCm = 56.0;
	static constexpr double MaxHealthyResimErrorCm = 1.1;
	static constexpr double MinResimFaultErrorCm = 2.0;
	static constexpr double SwapTeleportCm = 300.0;
	static constexpr double MaxSwapSettledErrorCm = 10.0;
	static constexpr double MaxSecondSwapSettledErrorCm = 0.11;
	static constexpr double MaxSwapFirstPassErrorCm = 450.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRolesMoreSpec)

void FNetPhysFlowNpcRolesMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		/** No separate control: the three roles are each other's, and every row of the matrix can fail on its own. */
		Case(TEXT("ROL-01b The callback-by-role matrix, payload model"), [this, Context]()
		{
			RunRoleMatrixPayload(Context);
		}, ENetPhysHostCapability::Pawn);

		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);

		Case(TEXT("ROL-05c Stop relaying deferred with no output to wait for"), [this, Context]()
		{
			RunStopRelayingDeferredWithoutOutput(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowNpcRolesMoreSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString ServerControlledId = FString::Printf(TEXT("ROL-02%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Server-controlled pawn, %s"), *ServerControlledId, *ModelName), [this, Context, ServerControlledId, Model]()
	{
		RunServerControlled(Context, ServerControlledId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString PossessionId = FString::Printf(TEXT("ROL-03%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Possession moves to another client, %s"), *PossessionId, *ModelName), [this, Context, PossessionId, Model]()
	{
		RunPossessionMoves(Context, PossessionId, Model, /*bJudgePhysicsThreadRole*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString PossessionRoleId = FString::Printf(TEXT("ROL-03b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Possession moves to another client, role on the physics thread, %s"), *PossessionRoleId, *ModelName), [this, Context, PossessionRoleId, Model]()
	{
		RunPossessionMoves(Context, PossessionRoleId, Model, /*bJudgePhysicsThreadRole*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString UnpossessId = FString::Printf(TEXT("ROL-04%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Unpossess to server control and back, %s"), *UnpossessId, *ModelName), [this, Context, UnpossessId, Model]()
	{
		RunUnpossessAndBack(Context, UnpossessId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnerChainId = FString::Printf(TEXT("ROL-06%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Owner chain: actor owned by a pawn owned by a controller, %s"), *OwnerChainId, *ModelName), [this, Context, OwnerChainId, Model]()
	{
		RunOwnerChain(Context, OwnerChainId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString FeedFaultId = FString::Printf(TEXT("ROL-07%s"), *Suffix);
	Case(FString::Printf(TEXT("%s The consumer writes its async input on the server and on proxies, %s"), *FeedFaultId, *ModelName), [this, Context, FeedFaultId, Model]()
	{
		RunConsumerFault(Context, FeedFaultId, Model, /*bReadInputInResim*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString ResimFaultId = FString::Printf(TEXT("ROL-07b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s The consumer reads its async input during a resimulation, %s"), *ResimFaultId, *ModelName), [this, Context, ResimFaultId, Model]()
	{
		RunConsumerFault(Context, ResimFaultId, Model, /*bReadInputInResim*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString SwapId = FString::Printf(TEXT("ROL-08%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Player and bot swap possession in place with a teleport and a resimulation, %s"), *SwapId, *ModelName), [this, Context, SwapId, Model]()
	{
		RunSwapInPlace(Context, SwapId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString DeferredId = FString::Printf(TEXT("ROL-05%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Stop relaying deferred, %s"), *DeferredId, *ModelName), [this, Context, DeferredId, Model]()
	{
		RunStopRelayingDeferred(Context, DeferredId, Model, /*bJudgeLastInput*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString DeferredLastInputId = FString::Printf(TEXT("ROL-05d%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Stop relaying deferred, the last input reaches the clients, %s"), *DeferredLastInputId, *ModelName), [this, Context, DeferredLastInputId, Model]()
	{
		RunStopRelayingDeferred(Context, DeferredLastInputId, Model, /*bJudgeLastInput*/ true);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowNpcRolesMoreSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

void FNetPhysFlowNpcRolesMoreSpec::SetFrameScale(float Scale)
{
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Fixture.SetFrameSeconds(WorldIndex, Fixture.GetStepSeconds() * Scale);
	}
}

void FNetPhysFlowNpcRolesMoreSpec::TickWithServerWrites(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumEngineFrames, TArray<FServerWrite>& Writes)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 Index = 0; Index < NumEngineFrames; ++Index)
	{
		/** Opposite directions in turn, so the pawn stays near where it is, and a size that grows with every write, so each value names its write. */
		FServerWrite Write;
		const int32 WriteIndex = Writes.Num();
		Write.Value = ((WriteIndex % 2) == 0 ? 1.0f : -1.0f) * (0.2f + 0.004f * static_cast<float>(WriteIndex));
		Write.FromFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
		Fixture.GetHost().SetPawnMoveInputInWorld(Pawn, FNetPhysFixture::ServerWorldIndex, FVector2D(Write.Value, 0.0));
		Fixture.TickFrames(1);
		Write.ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
		Writes.Add(Write);
	}
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysFlowNpcRolesMoreSpec::SetUpPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const UE::NetPhysics::Tests::FNetPhysPawnParams& Params)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams = Params;
	PawnParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return FNetPhysBodyId();
	}
	if (PawnParams.OwnerClient != INDEX_NONE)
	{
		const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
		if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
		{
			return FNetPhysBodyId();
		}
	}
	return Pawn;
}

void FNetPhysFlowNpcRolesMoreSpec::RunRoleMatrixPayload(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = ENetPhysPawnModel::Payload;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Fixture.TickPhysicsFrames(30);

	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

	/** The owner's next step is the first it builds the held input for; two frames later every row is of the held input. */
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 2;
	const float HeldMove = 1.0f;
	Host.SetPawnMoveInput(Pawn, FVector2D(HeldMove, 0.0));
	Fixture.TickPhysicsFrames(30);

	const int32 ResimDepth = 6;
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 NumOwnerHooksBefore = Host.GetPawnNumFirstResimSteps(Pawn, OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, ResimDepth);
	Fixture.TickPhysicsFrames(30);

	/** The server trails the owner, so the frames every world has simulated end at the server's last. */
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumFrames = ToFrame - FromFrame + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	LogValue(TEXT("FramesJudged"), NumFrames);

	const int32 ServerApplyInputs = Count(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
	const int32 ServerOtherValues = CountOtherValue(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, HeldMove, FromFrame, ToFrame);
	const int32 ServerSimulates = Count(ServerRows, ENetPhysPawnCallback::Simulate, EStep::Forward, FromFrame, ToFrame);
	const int32 ServerBuildStates = Count(ServerRows, ENetPhysPawnCallback::BuildState, EStep::Forward, FromFrame, ToFrame);
	const int32 ServerBuildInputs = Count(ServerRows, ENetPhysPawnCallback::BuildInput, EStep::Any);
	const int32 ServerApplyStates = Count(ServerRows, ENetPhysPawnCallback::ApplyState, EStep::Any);
	Check(TEXT("ROL-01b.1"), NumFrames > 0 && ServerApplyInputs == NumFrames && ServerOtherValues == 0 && ServerSimulates == NumFrames && ServerBuildStates == NumFrames && ServerBuildInputs == 0 && ServerApplyStates == 0,
		FString::Printf(TEXT("server, %d frames: %d inputs applied (%d not the owner's value), %d simulated, %d states built, expected one each per frame; %d inputs built and %d states applied, expected none"),
			NumFrames, ServerApplyInputs, ServerOtherValues, ServerSimulates, ServerBuildStates, ServerBuildInputs, ServerApplyStates));

	const int32 OwnerBuildInputs = Count(OwnerRows, ENetPhysPawnCallback::BuildInput, EStep::Forward, FromFrame, ToFrame);
	const int32 OwnerSimulates = Count(OwnerRows, ENetPhysPawnCallback::Simulate, EStep::Forward, FromFrame, ToFrame);
	const int32 OwnerForwardApplyInputs = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	const int32 OwnerForwardApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Forward);
	const int32 OwnerBuildStates = Count(OwnerRows, ENetPhysPawnCallback::BuildState, EStep::Any);
	Check(TEXT("ROL-01b.2"), OwnerBuildInputs == NumFrames && OwnerSimulates == NumFrames && OwnerForwardApplyInputs == 0 && OwnerForwardApplyStates == 0 && OwnerBuildStates == 0,
		FString::Printf(TEXT("owner, forward, %d frames: %d inputs built and %d simulated, expected one each per frame; %d inputs applied and %d states applied outside a resimulation, and %d states built without the compare-state flag, expected none"),
			NumFrames, OwnerBuildInputs, OwnerSimulates, OwnerForwardApplyInputs, OwnerForwardApplyStates, OwnerBuildStates));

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
	Check(TEXT("ROL-01b.3"), NumOwnerResims == 1 && NumOwnerHooks == 1 && Resim.NumSteps >= ResimDepth && Resim.NumSteps <= ResimDepth + 1 && OwnerResimSimulates == Resim.NumSteps
			&& OwnerResimApplyInputs == Resim.NumSteps && OwnerResimBuildInputs == 0 && OwnerResimApplyStates == 1 && OwnerFirstStepApplyStates == 1,
		FString::Printf(TEXT("owner, resimulation: %d resimulations and %d first-step hooks, expected one each; %d steps for a depth of %d; %d simulated and %d inputs applied, expected one each per step; %d inputs built, expected none; %d states applied, %d of them on the first step, expected one on the first step"),
			NumOwnerResims, NumOwnerHooks, Resim.NumSteps, ResimDepth, OwnerResimSimulates, OwnerResimApplyInputs, OwnerResimBuildInputs, OwnerResimApplyStates, OwnerFirstStepApplyStates));

	const int32 ObserverApplyInputs = Count(ObserverRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
	const int32 ObserverSimulates = Count(ObserverRows, ENetPhysPawnCallback::Simulate, EStep::Forward, FromFrame, ToFrame);
	const int32 ObserverBuildInputs = Count(ObserverRows, ENetPhysPawnCallback::BuildInput, EStep::Any);
	const int32 ObserverForwardApplyStates = Count(ObserverRows, ENetPhysPawnCallback::ApplyState, EStep::Forward);
	const int32 ObserverBuildStates = Count(ObserverRows, ENetPhysPawnCallback::BuildState, EStep::Any);
	LogValue(TEXT("ObserverInputsApplied"), ObserverApplyInputs);
	LogValue(TEXT("ObserverResims"), Fixture.GetRecorder().NumResims(ObserverWorld));
	Check(TEXT("ROL-01b.4"), ObserverApplyInputs > 0 && ObserverSimulates == NumFrames && ObserverBuildInputs == 0 && ObserverForwardApplyStates == 0 && ObserverBuildStates == 0,
		FString::Printf(TEXT("observer, %d frames: %d inputs applied, expected some; %d simulated, expected one per frame; %d inputs built, %d states applied outside a resimulation and %d states built, expected none"),
			NumFrames, ObserverApplyInputs, ObserverSimulates, ObserverBuildInputs, ObserverForwardApplyStates, ObserverBuildStates));

	const int32 NumRepeated = CountRepeated(ServerRows) + CountRepeated(OwnerRows) + CountRepeated(ObserverRows);
	Check(TEXT("ROL-01b.5"), NumRepeated == 0, FString::Printf(TEXT("%d rows repeat a callback of the same step and pass (server %d, owner %d, observer %d), expected none"), NumRepeated, CountRepeated(ServerRows), CountRepeated(OwnerRows), CountRepeated(ObserverRows)));

	const int32 NumOutOfOrder = CountOutOfOrder(ServerRows) + CountOutOfOrder(OwnerRows) + CountOutOfOrder(ObserverRows);
	Check(TEXT("ROL-01b.6"), NumOutOfOrder == 0, FString::Printf(TEXT("%d rows are out of the order validation, state, input, consumer, build input, simulate, build state within their step (server %d, owner %d, observer %d)"), NumOutOfOrder, CountOutOfOrder(ServerRows), CountOutOfOrder(OwnerRows), CountOutOfOrder(ObserverRows)));

	/** The payload model's rule: the server validates an input when it is newer than the newest it validated, so every input frame once however many copies arrive. */
	TArray<int32> NumValidationsPerFrame;
	NumValidationsPerFrame.SetNumZeroed(FMath::Max(NumFrames, 0));
	int32 NumValidatedOtherValue = 0;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ValidateInput && Row.DataServerFrame >= FromFrame && Row.DataServerFrame <= ToFrame)
		{
			++NumValidationsPerFrame[Row.DataServerFrame - FromFrame];
			NumValidatedOtherValue += Row.Value != HeldMove ? 1 : 0;
		}
	}
	int32 NumFramesValidatedOnce = 0;
	for (int32 FrameIndex = 0; FrameIndex < NumValidationsPerFrame.Num(); ++FrameIndex)
	{
		NumFramesValidatedOnce += NumValidationsPerFrame[FrameIndex] == 1 ? 1 : 0;
	}
	const int32 NumClientValidations = Count(OwnerRows, ENetPhysPawnCallback::ValidateInput, EStep::Any) + Count(ObserverRows, ENetPhysPawnCallback::ValidateInput, EStep::Any);
	const int32 NumResimValidations = Count(ServerRows, ENetPhysPawnCallback::ValidateInput, EStep::Resim);
	Check(TEXT("ROL-01b.7"), NumFramesValidatedOnce == NumFrames && NumValidatedOtherValue == 0 && NumClientValidations == 0 && NumResimValidations == 0,
		FString::Printf(TEXT("validation: the server validated the input of %d of %d frames exactly once (%d with another value than the owner's); %d validations on the clients, expected none"),
			NumFramesValidatedOnce, NumFrames, NumValidatedOtherValue, NumClientValidations));

	/** The proof that each machine runs the payload model: every callback with data came through the implementation interface the pawn's class registers. */
	int32 ServerDataRows = 0;
	int32 ServerPayloadRows = 0;
	int32 OwnerDataRows = 0;
	int32 OwnerPayloadRows = 0;
	int32 ObserverDataRows = 0;
	int32 ObserverPayloadRows = 0;
	CountDataRows(ServerRows, ServerDataRows, ServerPayloadRows);
	CountDataRows(OwnerRows, OwnerDataRows, OwnerPayloadRows);
	CountDataRows(ObserverRows, ObserverDataRows, ObserverPayloadRows);
	Check(TEXT("ROL-01b.8"), ServerDataRows > 0 && ServerPayloadRows == ServerDataRows && OwnerDataRows > 0 && OwnerPayloadRows == OwnerDataRows && ObserverDataRows > 0 && ObserverPayloadRows == ObserverDataRows,
		FString::Printf(TEXT("callbacks with data that came through the payload model's interface: server %d of %d, owner %d of %d, observer %d of %d, expected all and some in each world"),
			ServerPayloadRows, ServerDataRows, OwnerPayloadRows, OwnerDataRows, ObserverPayloadRows, ObserverDataRows));

	AddToHash(RecorderHash, ServerRows, FromFrame);
	AddToHash(RecorderHash, OwnerRows, FromFrame);
	AddToHash(RecorderHash, ObserverRows, FromFrame);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, FromFrame);
}

void FNetPhysFlowNpcRolesMoreSpec::RunServerControlled(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = INDEX_NONE;
	Params.Model = Model;
	Params.bServerRelaysLocalInputs = true;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	Fixture.TickPhysicsFrames(20);

	/** One write per step, then two game frames and so two writes per step, then two steps per game frame and so a step without a write of its own. */
	TArray<FServerWrite> Writes;
	TickWithServerWrites(Pawn, 30, Writes);
	SetFrameScale(0.5f);
	TickWithServerWrites(Pawn, 60, Writes);
	SetFrameScale(2.0f);
	TickWithServerWrites(Pawn, 15, Writes);
	SetFrameScale(1.0f);
	Fixture.TickPhysicsFrames(20);

	/** The first frames after the first write are left out: a write reaches the physics thread with the game thread's next push. */
	const int32 FromFrame = Writes[0].ToFrame + 2;
	const int32 ToFrame = Writes.Last().ToFrame - 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const int32 NumFramesWithoutOneInput = CountFramesWithoutExactlyOne(ServerRows, ENetPhysPawnCallback::BuildInput, FromFrame, ToFrame);
	const int32 ServerApplyInputs = Count(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Any, FromFrame, ToFrame);

	/** For every step: how many writes older than the one made right before the step's engine frame the built input is. */
	TArray<float> BuiltValueByFrame;
	BuiltValueByFrame.SetNumZeroed(FMath::Max(ToFrame - FromFrame + 1, 0));
	int32 NumBuiltFromNoWrite = 0;
	int32 MaxWritesBehind = 0;
	int32 NumStepsWithoutOwnWrite = 0;
	int32 NumStepsWithTwoWrites = 0;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind != ENetPhysPawnCallback::BuildInput || Row.bIsResim || Row.ServerFrame < FromFrame || Row.ServerFrame > ToFrame)
		{
			continue;
		}
		BuiltValueByFrame[Row.ServerFrame - FromFrame] = Row.Value;
		int32 WriteOfStep = INDEX_NONE;
		int32 WriteBuilt = INDEX_NONE;
		for (int32 WriteIndex = 0; WriteIndex < Writes.Num(); ++WriteIndex)
		{
			WriteOfStep = (Row.ServerFrame >= Writes[WriteIndex].FromFrame && Row.ServerFrame < Writes[WriteIndex].ToFrame) ? WriteIndex : WriteOfStep;
			WriteBuilt = Writes[WriteIndex].Value == Row.Value ? WriteIndex : WriteBuilt;
		}
		if (WriteOfStep == INDEX_NONE || WriteBuilt == INDEX_NONE)
		{
			++NumBuiltFromNoWrite;
			continue;
		}
		MaxWritesBehind = FMath::Max(MaxWritesBehind, WriteOfStep - WriteBuilt);
		NumStepsWithoutOwnWrite += (Row.ServerFrame > Writes[WriteOfStep].FromFrame) ? 1 : 0;
		NumStepsWithTwoWrites += (WriteOfStep > 0 && Writes[WriteOfStep - 1].ToFrame == Writes[WriteOfStep - 1].FromFrame) ? 1 : 0;
	}
	LogValue(TEXT("FramesJudged"), ToFrame - FromFrame + 1);
	LogValue(TEXT("MaxWritesBehind"), MaxWritesBehind);
	LogValue(TEXT("StepsWithoutOwnWrite"), NumStepsWithoutOwnWrite);
	LogValue(TEXT("StepsWithTwoWrites"), NumStepsWithTwoWrites);
	if (!Check(TEXT("Setup.Writes"), NumStepsWithoutOwnWrite > 0 && NumStepsWithTwoWrites > 0,
		FString::Printf(TEXT("the case ran %d steps with two writes before them and %d steps with no write of their own, expected some of each"), NumStepsWithTwoWrites, NumStepsWithoutOwnWrite)))
	{
		return;
	}
	CheckNumbered(CaseId, 1, NumFramesWithoutOneInput == 0 && ServerApplyInputs == 0,
		FString::Printf(TEXT("server, frames %d to %d: %d frames without exactly one built input, expected none; %d inputs applied, expected none"), FromFrame, ToFrame, NumFramesWithoutOneInput, ServerApplyInputs));
	/** The write made right before the step's engine frame, or the one before it: the drive hands its input to the physics thread once per game frame. */
	CheckNumbered(CaseId, 2, NumBuiltFromNoWrite == 0 && MaxWritesBehind <= 1,
		FString::Printf(TEXT("server: %d built inputs carry a value no write made; the others are at most %d writes behind the write made right before their step's engine frame, expected none and at most 1"), NumBuiltFromNoWrite, MaxWritesBehind));

	int32 NumProxies = 0;
	int32 NumClientBuildInputs = 0;
	int32 NumClientAppliedInputs = 0;
	int32 NumClientAppliedOtherValue = 0;
	double MaxError = 0.0;
	int32 NumResims = 0;
	for (int32 WorldIndex = 1; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, WorldIndex);
		NumProxies += (Status.LocalRole == ROLE_SimulatedProxy && !Status.bIsLocallyControlled && !Status.bPhysicsThreadIsLocallyControlled) ? 1 : 0;
		const TArray<FNetPhysPawnCallbackRow> ClientRows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
		NumClientBuildInputs += Count(ClientRows, ENetPhysPawnCallback::BuildInput, EStep::Any);
		for (const FNetPhysPawnCallbackRow& Row : ClientRows)
		{
			if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && (Row.Flags & 2) == 0 && Row.DataServerFrame >= FromFrame && Row.DataServerFrame <= ToFrame)
			{
				++NumClientAppliedInputs;
				NumClientAppliedOtherValue += Row.Value != BuiltValueByFrame[Row.DataServerFrame - FromFrame] ? 1 : 0;
			}
		}
		int32 NumFramesCompared = 0;
		MaxError = FMath::Max(MaxError, Fixture.GetRecorder().MeasureMaxPositionError(WorldIndex, ServerWorld, Pawn.Index, FromFrame, ToFrame, ENetPhysPass::First, NumFramesCompared));
		NumResims += Fixture.GetRecorder().NumResims(WorldIndex);
	}
	CheckNumbered(CaseId, 3, NumProxies == NumWorlds - 1 && NumClientBuildInputs == 0,
		FString::Printf(TEXT("clients: %d of %d hold the pawn as a simulated proxy that is not locally controlled; they built %d inputs, expected none"), NumProxies, NumWorlds - 1, NumClientBuildInputs));
	CheckNumbered(CaseId, 4, NumClientAppliedInputs > 0 && NumClientAppliedOtherValue == 0,
		FString::Printf(TEXT("clients: they applied %d unaltered inputs of the judged frames in forward steps, %d of them with another value than the server built for that frame, expected some and none"), NumClientAppliedInputs, NumClientAppliedOtherValue));
	LogValue(TEXT("ProxyMaxErrorCm"), MaxError);
	LogValue(TEXT("ClientResims"), NumResims);
	/** Ceiling: about 1.5 times the largest error of the first clean run. */
	CheckNumbered(CaseId, 5, MaxError <= MaxProxyErrorCm, FString::Printf(TEXT("clients: the pawn was at most %.3f cm from where the server had it on the same server frame, ceiling %.3f cm"), MaxError, MaxProxyErrorCm));

	AddToHash(RecorderHash, ServerRows, FromFrame, FromFrame);
	RecorderHash.Add(NumClientAppliedInputs);
	RecorderHash.Add(MaxWritesBehind);
}

void FNetPhysFlowNpcRolesMoreSpec::RunPossessionMoves(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgePhysicsThreadRole)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 FirstWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 SecondWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	TickWithChangingInput(Fixture, Pawn, FirstWorld, 40);
	const FNetPhysInputComparison Before = CompareLastInputs(Fixture, Pawn, FirstWorld, 20);
	if (!Check(TEXT("Setup.Inputs"), Before.NumServerFrames == 20 && Before.NumEqual == 20, FString::Printf(TEXT("before the possession moves, on the server's last 20 frames %s"), *DescribeInputs(Before))))
	{
		return;
	}

	/** The first client keeps a move on its drive that the server must not see once the pawn is not its to control. */
	Host.PossessPawn(Pawn, ObserverClient);
	Host.SetPawnMoveInputInWorld(Pawn, FirstWorld, FVector2D(IgnoredMove, 0.0));
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Possess"), bControlled, TEXT("the second client controls the pawn locally within 120 engine frames of the possession")))
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, SecondWorld, 60);

	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	const int32 FromFrame = ToFrame - 29;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex);
	const TArray<FNetPhysPawnCallbackRow> FirstRows = Host.GetPawnCallbackRows(Pawn, FirstWorld);
	const TArray<FNetPhysPawnCallbackRow> SecondRows = Host.GetPawnCallbackRows(Pawn, SecondWorld);
	const FNetPhysPawnStatus FirstStatus = Host.GetPawnStatus(Pawn, FirstWorld);
	const FNetPhysPawnStatus SecondStatus = Host.GetPawnStatus(Pawn, SecondWorld);

	if (bJudgePhysicsThreadRole)
	{
		/** The role the physics thread half knows decides what a simulated proxy does there: it has to follow the possession. */
		CheckNumbered(CaseId, 1, FirstStatus.LocalRole == ROLE_SimulatedProxy && SecondStatus.LocalRole == ROLE_AutonomousProxy && FirstStatus.PhysicsThreadNetRole == ROLE_SimulatedProxy && SecondStatus.PhysicsThreadNetRole == ROLE_AutonomousProxy,
			FString::Printf(TEXT("role after the possession moved: on the game thread %d on the client that lost the pawn and %d on the one that got it; on the physics thread %d and %d; expected %d and %d on both threads"),
				static_cast<int32>(FirstStatus.LocalRole), static_cast<int32>(SecondStatus.LocalRole), static_cast<int32>(FirstStatus.PhysicsThreadNetRole), static_cast<int32>(SecondStatus.PhysicsThreadNetRole),
				static_cast<int32>(ROLE_SimulatedProxy), static_cast<int32>(ROLE_AutonomousProxy)));
		RecorderHash.Add(static_cast<int32>(FirstStatus.PhysicsThreadNetRole));
		RecorderHash.Add(static_cast<int32>(SecondStatus.PhysicsThreadNetRole));
		return;
	}

	const int32 FirstBuildInputs = Count(FirstRows, ENetPhysPawnCallback::BuildInput, EStep::Any, FromFrame);
	const int32 FirstApplyInputs = Count(FirstRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
	CheckNumbered(CaseId, 1, FirstBuildInputs == 0 && !FirstStatus.bIsLocallyControlled && !FirstStatus.bPhysicsThreadIsLocallyControlled && FirstApplyInputs > 0,
		FString::Printf(TEXT("the client that lost the pawn: %d inputs built from server frame %d on, expected none; locally controlled on the game thread %d and on the physics thread %d, expected neither; %d inputs applied in forward steps as a proxy, expected some"),
			FirstBuildInputs, FromFrame, FirstStatus.bIsLocallyControlled ? 1 : 0, FirstStatus.bPhysicsThreadIsLocallyControlled ? 1 : 0, FirstApplyInputs));

	const int32 SecondFramesWithoutOneInput = CountFramesWithoutExactlyOne(SecondRows, ENetPhysPawnCallback::BuildInput, FromFrame, ToFrame);
	const int32 SecondApplyInputs = Count(SecondRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame);
	CheckNumbered(CaseId, 2, SecondFramesWithoutOneInput == 0 && SecondStatus.bIsLocallyControlled && SecondStatus.bPhysicsThreadIsLocallyControlled && SecondApplyInputs == 0,
		FString::Printf(TEXT("the client that got the pawn, frames %d to %d: %d frames without exactly one built input, expected none; locally controlled on the game thread %d and on the physics thread %d, expected both; %d inputs applied in forward steps, expected none"),
			FromFrame, ToFrame, SecondFramesWithoutOneInput, SecondStatus.bIsLocallyControlled ? 1 : 0, SecondStatus.bPhysicsThreadIsLocallyControlled ? 1 : 0, SecondApplyInputs));

	const FNetPhysInputComparison After = CompareLastInputs(Fixture, Pawn, SecondWorld, 20);
	const int32 ServerIgnoredMoves = Count(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame, ToFrame) - CountOtherValue(ServerRows, ENetPhysPawnCallback::ApplyInput, EStep::Forward, IgnoredMove, FromFrame, ToFrame);
	CheckNumbered(CaseId, 3, After.NumServerFrames == 20 && After.NumEqual == 20 && ServerIgnoredMoves == 0,
		FString::Printf(TEXT("server, after the possession moved: on its last 20 frames %s; %d applied inputs carry the move of the client that lost the pawn, expected none"), *DescribeInputs(After), ServerIgnoredMoves));

	AddToHash(RecorderHash, Before);
	AddToHash(RecorderHash, After);
	RecorderHash.Add(FirstBuildInputs);
	RecorderHash.Add(SecondFramesWithoutOneInput);
}

void FNetPhysFlowNpcRolesMoreSpec::RunUnpossessAndBack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 30, /*bDriving*/ true);
	const FNetPhysInputComparison Before = CompareLastInputs(Fixture, Pawn, OwnerWorld, 15);
	if (!Check(TEXT("Setup.Inputs"), Before.NumServerFrames == 15 && Before.NumEqual == 15, FString::Printf(TEXT("before the pawn is taken, on the server's last 15 frames %s"), *DescribeInputs(Before))))
	{
		return;
	}

	/** The server takes the pawn and drives it on; the owner keeps a move on its drive that must go nowhere meanwhile. */
	const int32 TakenFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.PossessPawn(Pawn, INDEX_NONE);
	Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::StartRelayingLocalInputs);
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(IgnoredMove, 0.0));
	TickWithChangingInput(Fixture, Pawn, ServerWorld, 45, /*bDriving*/ true);

	const int32 ServerLastFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 MeanwhileFromFrame = ServerLastFrame - 24;
	const TArray<FNetPhysPawnCallbackRow> ServerRowsMeanwhile = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRowsMeanwhile = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 ServerFramesWithoutOneInput = CountFramesWithoutExactlyOne(ServerRowsMeanwhile, ENetPhysPawnCallback::BuildInput, MeanwhileFromFrame, ServerLastFrame);
	const int32 ServerApplyInputsMeanwhile = Count(ServerRowsMeanwhile, ENetPhysPawnCallback::ApplyInput, EStep::Forward, MeanwhileFromFrame, ServerLastFrame);
	const int32 OwnerBuildInputsMeanwhile = Count(OwnerRowsMeanwhile, ENetPhysPawnCallback::BuildInput, EStep::Any, MeanwhileFromFrame);
	const int32 OwnerApplyInputsMeanwhile = Count(OwnerRowsMeanwhile, ENetPhysPawnCallback::ApplyInput, EStep::Forward, MeanwhileFromFrame, ServerLastFrame);
	const int32 ObserverApplyInputsMeanwhile = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, MeanwhileFromFrame, ServerLastFrame);
	CheckNumbered(CaseId, 1, ServerFramesWithoutOneInput == 0 && ServerApplyInputsMeanwhile == 0 && OwnerBuildInputsMeanwhile == 0 && OwnerApplyInputsMeanwhile > 0 && ObserverApplyInputsMeanwhile > 0,
		FString::Printf(TEXT("while the server has the pawn, frames %d to %d: server %d frames without exactly one built input and %d inputs applied, expected none of either; the former owner built %d inputs, expected none, and applied %d; the observer applied %d, expected some on both"),
			MeanwhileFromFrame, ServerLastFrame, ServerFramesWithoutOneInput, ServerApplyInputsMeanwhile, OwnerBuildInputsMeanwhile, OwnerApplyInputsMeanwhile, ObserverApplyInputsMeanwhile));

	/** Hand back: the server stops relaying and the player possesses the pawn again, still moving. */
	const int32 HandBackFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::StopRelayingLocalInputs);
	Host.PossessPawn(Pawn, OwnerClient);
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.HandBack"), bControlled, TEXT("the owner controls the pawn locally again within 120 engine frames of the hand-back")))
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 45, /*bDriving*/ true);

	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const FNetPhysInputComparison After = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	const int32 ServerBuildInputsAfter = Count(Host.GetPawnCallbackRows(Pawn, ServerWorld), ENetPhysPawnCallback::BuildInput, EStep::Any, ToFrame - 19);
	CheckNumbered(CaseId, 2, After.NumServerFrames == 20 && After.NumEqual == 20 && ServerBuildInputsAfter == 0,
		FString::Printf(TEXT("after the hand-back: on the server's last 20 frames %s; the server built %d inputs on them, expected none"), *DescribeInputs(After), ServerBuildInputsAfter));

	int32 NumFramesMeanwhile = 0;
	int32 NumFramesHandBack = 0;
	const double ErrorMeanwhile = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, TakenFrame + 10, HandBackFrame - 1, ENetPhysPass::First, NumFramesMeanwhile);
	const double ErrorHandBack = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, HandBackFrame, ToFrame, ENetPhysPass::First, NumFramesHandBack);
	FNetPhysStateRow LastServerRow;
	const bool bHasLastRow = Fixture.GetRecorder().FindState(ServerWorld, Pawn.Index, ToFrame, ENetPhysPass::Last, LastServerRow);
	const double Travel = bHasLastRow ? LastServerRow.Position.X : 0.0;
	LogValue(TEXT("OwnerErrorWhileServerDrivesCm"), ErrorMeanwhile);
	LogValue(TEXT("OwnerErrorAcrossHandBackCm"), ErrorHandBack);
	LogValue(TEXT("ServerTravelCm"), Travel);
	LogValue(TEXT("OwnerResims"), Fixture.GetRecorder().NumResims(OwnerWorld));
	/** Ceiling: about 1.5 times the largest error of the first clean run. The pawn has to be travelling for the ceiling to mean anything. */
	CheckNumbered(CaseId, 3, Travel > 500.0 && NumFramesHandBack > 20 && ErrorHandBack <= MaxHandBackErrorCm,
		FString::Printf(TEXT("across the hand-back, %d frames: the owner had the pawn at most %.3f cm from where the server had it on the same server frame, ceiling %.3f cm (%.3f cm while the server drove it); the pawn travelled %.1f cm"),
			NumFramesHandBack, ErrorHandBack, MaxHandBackErrorCm, ErrorMeanwhile, Travel));

	AddToHash(RecorderHash, Before);
	AddToHash(RecorderHash, After);
	RecorderHash.Add(ServerFramesWithoutOneInput);
	AddToHash(RecorderHash, Host.GetPawnCallbackRows(Pawn, ServerWorld), TakenFrame, TakenFrame);
}

void FNetPhysFlowNpcRolesMoreSpec::RunStopRelayingDeferred(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeLastInput)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = INDEX_NONE;
	Params.Model = Model;
	Params.bServerRelaysLocalInputs = true;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	TArray<FServerWrite> Writes;
	TickWithServerWrites(Pawn, 30, Writes);
	if (!Check(TEXT("Setup.Relaying"), Host.GetPawnStatus(Pawn, ServerWorld).bIsRelayingLocalInputs, TEXT("the server relays local inputs for the pawn before the deferred stop")))
	{
		return;
	}

	Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::StopRelayingLocalInputsDeferred);
	const bool bStillRelayingAfterCall = Host.GetPawnStatus(Pawn, ServerWorld).bIsRelayingLocalInputs;
	int32 NumFramesToClear = 0;
	while (NumFramesToClear < 10 && Host.GetPawnStatus(Pawn, ServerWorld).bIsRelayingLocalInputs)
	{
		TickWithServerWrites(Pawn, 1, Writes);
		++NumFramesToClear;
	}
	LogValue(TEXT("EngineFramesToClear"), NumFramesToClear);
	if (bJudgeLastInput)
	{
		/** The deferred stop exists so the last input still goes out: every client has to have the last input the server built. */
		TickWithServerWrites(Pawn, 30, Writes);
		const int32 LastBuilt = GetLastFrame(Host.GetPawnCallbackRows(Pawn, ServerWorld), ENetPhysPawnCallback::BuildInput, EStep::Forward);
		int32 NumClientsWithLastInput = 0;
		int32 NewestInputOnClients = INDEX_NONE;
		for (int32 WorldIndex = 1; WorldIndex < NumWorlds; ++WorldIndex)
		{
			int32 NewestInput = INDEX_NONE;
			const TArray<FNetPhysPawnCallbackRow> ClientRows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
			for (const FNetPhysPawnCallbackRow& Row : ClientRows)
			{
				NewestInput = (Row.Kind == ENetPhysPawnCallback::ApplyInput && (Row.Flags & 2) == 0) ? FMath::Max(NewestInput, Row.DataServerFrame) : NewestInput;
			}
			NumClientsWithLastInput += NewestInput >= LastBuilt ? 1 : 0;
			NewestInputOnClients = FMath::Max(NewestInputOnClients, NewestInput);
		}
		LogValue(TEXT("NewestClientInputMinusLastBuilt"), NewestInputOnClients - LastBuilt);
		CheckNumbered(CaseId, 1, LastBuilt != INDEX_NONE && NumClientsWithLastInput == NumWorlds - 1,
			FString::Printf(TEXT("%d of %d clients applied the input the server built last, of frame %d; the newest unaltered input a client applied is of frame %d"), NumClientsWithLastInput, NumWorlds - 1, LastBuilt, NewestInputOnClients));
		RecorderHash.Add(NumClientsWithLastInput);
		RecorderHash.Add(NewestInputOnClients - LastBuilt);
		return;
	}
	/** One engine frame steps the physics once and pops its output, so the next output is one or two frames away. */
	CheckNumbered(CaseId, 1, bStillRelayingAfterCall && NumFramesToClear >= 1 && NumFramesToClear <= 2 && !Host.GetPawnStatus(Pawn, ServerWorld).bIsRelayingLocalInputs,
		FString::Printf(TEXT("the server still relays right after the call (%d) and stops %d engine frames later, expected 1 or 2: after the next output"), bStillRelayingAfterCall ? 1 : 0, NumFramesToClear));

	TickWithServerWrites(Pawn, 30, Writes);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const int32 LastBuiltFrame = GetLastFrame(ServerRows, ENetPhysPawnCallback::BuildInput, EStep::Forward);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 BuildInputsAtEnd = Count(ServerRows, ENetPhysPawnCallback::BuildInput, EStep::Any, ToFrame - 19);
	CheckNumbered(CaseId, 2, LastBuiltFrame != INDEX_NONE && BuildInputsAtEnd == 0,
		FString::Printf(TEXT("the server built its last input on frame %d and none on its last 20 frames (%d), which end at %d"), LastBuiltFrame, BuildInputsAtEnd, ToFrame));

	RecorderHash.Add(NumFramesToClear);
	AddToHash(RecorderHash, ServerRows, LastBuiltFrame, LastBuiltFrame - 10);
}

void FNetPhysFlowNpcRolesMoreSpec::RunStopRelayingDeferredWithoutOutput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** No data registered: the component's physics thread half has nothing to put in an output, so it produces none. */
	FNetPhysPawnParams Params;
	Params.OwnerClient = INDEX_NONE;
	Params.Registration = ENetPhysDriveRegistration::None;
	Params.bServerRelaysLocalInputs = true;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	Fixture.TickPhysicsFrames(10);
	const bool bRelayingBefore = Host.GetPawnStatus(Pawn, ServerWorld).bIsRelayingLocalInputs;
	Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::StopRelayingLocalInputsDeferred);
	Fixture.TickPhysicsFrames(60);
	const bool bRelayingAfter = Host.GetPawnStatus(Pawn, ServerWorld).bIsRelayingLocalInputs;
	/** Characterization: the deferred stop waits for an output, and a component that produces none never stops relaying. */
	Check(TEXT("ROL-05c.1"), bRelayingBefore && bRelayingAfter, FString::Printf(TEXT("relaying before the deferred stop %d and 60 physics frames after it %d: pinned at still relaying"), bRelayingBefore ? 1 : 0, bRelayingAfter ? 1 : 0));
	RecorderHash.Add(bRelayingAfter ? 1 : 0);
}

void FNetPhysFlowNpcRolesMoreSpec::RunOwnerChain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	/** The possessed pawn is only the middle of the chain: the actor under test is owned by it and is no pawn itself. */
	FNetPhysPawnParams PawnParams;
	PawnParams.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, PawnParams);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams ActorParams;
	ActorParams.Location = FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 1.0);
	ActorParams.OwnerClient = INDEX_NONE;
	ActorParams.OwnerBody = Pawn;
	ActorParams.Model = Model;
	ActorParams.bIsPawn = false;
	const FNetPhysBodyId Actor = Host.SpawnPawn(ActorParams);
	if (!WaitForPawn(*this, Actor, /*bHasOwner*/ false))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const bool bResolved = Fixture.TickUntil([this, Actor, OwnerWorld]() { return Fixture.GetHost().GetPawnStatus(Actor, OwnerWorld).bIsLocallyControlled; }, 120);
	TickWithChangingInput(Fixture, Actor, OwnerWorld, 40);

	const FNetPhysPawnStatus OwnerStatus = Host.GetPawnStatus(Actor, OwnerWorld);
	const FNetPhysPawnStatus ServerStatus = Host.GetPawnStatus(Actor, FNetPhysFixture::ServerWorldIndex);
	const FNetPhysPawnStatus ObserverStatus = Host.GetPawnStatus(Actor, ObserverWorld);
	CheckNumbered(CaseId, 1, bResolved && OwnerStatus.bIsLocallyControlled && !OwnerStatus.bIsRelayingLocalInputs && OwnerStatus.bPhysicsThreadIsLocallyControlled && !ServerStatus.bIsLocallyControlled && !ObserverStatus.bIsLocallyControlled,
		FString::Printf(TEXT("the component of an actor owned by the possessed pawn resolves the pawn's controller: locally controlled on the client that possesses the pawn %d (physics thread %d, relaying %d), on the server %d and on the observer %d; expected only on that client, without relaying"),
			OwnerStatus.bIsLocallyControlled ? 1 : 0, OwnerStatus.bPhysicsThreadIsLocallyControlled ? 1 : 0, OwnerStatus.bIsRelayingLocalInputs ? 1 : 0, ServerStatus.bIsLocallyControlled ? 1 : 0, ObserverStatus.bIsLocallyControlled ? 1 : 0));

	const FNetPhysInputComparison Comparison = CompareLastInputs(Fixture, Actor, OwnerWorld, 20);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Actor, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, ToFrame - 19, ToFrame);
	CheckNumbered(CaseId, 2, Comparison.NumServerFrames == 20 && Comparison.NumEqual == 20 && ObserverApplyInputs > 0,
		FString::Printf(TEXT("the inputs that client builds for the actor reach the server: on its last 20 frames %s; the observer applied %d of them, expected some"), *DescribeInputs(Comparison), ObserverApplyInputs));

	AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(OwnerStatus.bIsLocallyControlled ? 1 : 0);
}

void FNetPhysFlowNpcRolesMoreSpec::RunConsumerFault(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bReadInputInResim)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	/** A fault in the resimulation shows in what the owner believes after it; a fault in who feeds the simulation shows in what the owner predicted first. */
	const ENetPhysPass Pass = bReadInputInResim ? ENetPhysPass::Last : ENetPhysPass::First;
	const int32 ResimDepth = 8;

	/** The healthy consumer under the same stimulus: the owner drives, and for the resimulation fault one resimulation is forced. */
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 30, /*bDriving*/ !bReadInputInResim);
	const int32 HealthyFromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	if (bReadInputInResim)
	{
		Fixture.RequestResim(Pawn, OwnerClient, ResimDepth);
	}
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 30, /*bDriving*/ !bReadInputInResim);
	const int32 HealthyToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	int32 NumHealthyFrames = 0;
	const double HealthyError = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, HealthyFromFrame, HealthyToFrame, Pass, NumHealthyFrames);
	const int32 NumOwnerResimsHealthy = Fixture.GetRecorder().NumResims(OwnerWorld);

	/** The fault: the tutorial's rule is that only the locally controlling side writes the async input, and that a resimulated step takes its input from the history. */
	if (bReadInputInResim)
	{
		Host.ApplyPawnOperation(Pawn, OwnerWorld, ENetPhysPawnOperation::FaultReadInputInResim);
		Fixture.RequestResim(Pawn, OwnerClient, ResimDepth);
	}
	else
	{
		Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::FaultFeedInputOnEveryRole);
		Host.ApplyPawnOperation(Pawn, ObserverWorld, ENetPhysPawnOperation::FaultFeedInputOnEveryRole);
	}
	const int32 FaultFromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 30, /*bDriving*/ !bReadInputInResim);
	const int32 FaultToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	int32 NumFaultFrames = 0;
	const double FaultError = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, FaultFromFrame, FaultToFrame, Pass, NumFaultFrames);
	const int32 NumOwnerResimsFault = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsHealthy;

	const double MaxHealthyErrorCm = bReadInputInResim ? MaxHealthyResimErrorCm : MaxHealthyFeedErrorCm;
	const double MinFaultErrorCm = bReadInputInResim ? MinResimFaultErrorCm : MinFeedFaultErrorCm;
	LogValue(TEXT("HealthyErrorCm"), HealthyError);
	LogValue(TEXT("FaultErrorCm"), FaultError);
	LogValue(TEXT("OwnerResimsHealthy"), NumOwnerResimsHealthy);
	LogValue(TEXT("OwnerResimsWithFault"), NumOwnerResimsFault);
	/** Ceiling: about 1.5 times the largest error of the first clean run. */
	CheckNumbered(CaseId, 1, NumHealthyFrames >= 25 && HealthyError <= MaxHealthyErrorCm,
		FString::Printf(TEXT("healthy consumer, %d frames: the owner had the pawn at most %.3f cm from where the server had it on the same server frame, ceiling %.3f cm"), NumHealthyFrames, HealthyError, MaxHealthyErrorCm));
	/** Floor: above the healthy ceiling and about two thirds of the fault's error of the first run. */
	CheckNumbered(CaseId, 2, NumFaultFrames >= 25 && FaultError >= MinFaultErrorCm,
		FString::Printf(TEXT("with the fault, %d frames: the convergence oracle sees the owner %.3f cm from the server on the same server frame, floor %.3f cm: the divergence is caught"), NumFaultFrames, FaultError, MinFaultErrorCm));

	RecorderHash.Add(HealthyError <= MaxHealthyErrorCm ? 1 : 0);
	RecorderHash.Add(FaultError >= MinFaultErrorCm ? 1 : 0);
}

void FNetPhysFlowNpcRolesMoreSpec::SwapControlInPlace(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, bool bToServer)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	if (bToServer)
	{
		Host.PossessPawn(Pawn, INDEX_NONE);
		Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::StartRelayingLocalInputs);
	}
	else
	{
		Host.ApplyPawnOperation(Pawn, ServerWorld, ENetPhysPawnOperation::StopRelayingLocalInputs);
		Host.PossessPawn(Pawn, OwnerClient);
	}
	/** In the same engine frame: the pawn is moved sideways with its velocity kept, and the owner is asked to resimulate across the swap. */
	FNetPhysStateRow ServerRow;
	const int32 LastServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	if (Fixture.GetRecorder().FindState(ServerWorld, Pawn.Index, LastServerFrame, ENetPhysPass::Last, ServerRow))
	{
		/** The row is the start of the server's last step; one step of its velocity later is where the pawn is now, to within a centimetre. */
		const FVector Location = ServerRow.Position + ServerRow.LinearVelocity * static_cast<double>(Fixture.GetStepSeconds());
		Host.TeleportBody(Pawn, Location + FVector(0.0, SwapTeleportCm, 0.0), ServerRow.Rotation, ENetPhysTeleport::TeleportPhysics);
	}
	Fixture.RequestResim(Pawn, OwnerClient, 6);
}

void FNetPhysFlowNpcRolesMoreSpec::RunSwapInPlace(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SetUpPawn(Context, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 30, /*bDriving*/ true);

	/** Player to bot: the server takes the pawn and drives it on. */
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 10;
	const int32 FirstSwapFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	SwapControlInPlace(Pawn, /*bToServer*/ true);
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(IgnoredMove, 0.0));
	TickWithChangingInput(Fixture, Pawn, ServerWorld, 30, /*bDriving*/ true);

	/** Bot to player. */
	const int32 SecondSwapFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	SwapControlInPlace(Pawn, /*bToServer*/ false);
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.HandBack"), bControlled, TEXT("the owner controls the pawn locally again within 120 engine frames of the second swap")))
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 45, /*bDriving*/ true);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;

	/** Every server step has exactly one input: one the server built or one it applied, never both and never none. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	TArray<int32> NumInputsPerFrame;
	NumInputsPerFrame.SetNumZeroed(FMath::Max(ToFrame - FromFrame + 1, 0));
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		const bool bIsInput = Row.Kind == ENetPhysPawnCallback::BuildInput || Row.Kind == ENetPhysPawnCallback::ApplyInput;
		if (bIsInput && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame)
		{
			++NumInputsPerFrame[Row.ServerFrame - FromFrame];
		}
	}
	int32 NumFramesWithoutInput = 0;
	int32 NumFramesWithTwoInputs = 0;
	for (int32 FrameIndex = 0; FrameIndex < NumInputsPerFrame.Num(); ++FrameIndex)
	{
		NumFramesWithoutInput += NumInputsPerFrame[FrameIndex] == 0 ? 1 : 0;
		NumFramesWithTwoInputs += NumInputsPerFrame[FrameIndex] > 1 ? 1 : 0;
	}
	const FNetPhysInputComparison After = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	CheckNumbered(CaseId, 1, NumFramesWithoutInput == 0 && NumFramesWithTwoInputs == 0 && After.NumServerFrames == 20 && After.NumEqual == 20,
		FString::Printf(TEXT("server, frames %d to %d across both swaps: %d frames without an input and %d with more than one, expected none of either; after the pawn is back with the player, on the last 20 frames %s"),
			FromFrame, ToFrame, NumFramesWithoutInput, NumFramesWithTwoInputs, *DescribeInputs(After)));

	/** The teleport keeps the velocity: the speed along the drive right after each swap is what it was right before. */
	FNetPhysStateRow BeforeFirst;
	FNetPhysStateRow AfterFirst;
	FNetPhysStateRow BeforeSecond;
	FNetPhysStateRow AfterSecond;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const bool bHasRows = Recorder.FindState(ServerWorld, Pawn.Index, FirstSwapFrame - 1, ENetPhysPass::Last, BeforeFirst) && Recorder.FindState(ServerWorld, Pawn.Index, FirstSwapFrame + 1, ENetPhysPass::Last, AfterFirst)
		&& Recorder.FindState(ServerWorld, Pawn.Index, SecondSwapFrame - 1, ENetPhysPass::Last, BeforeSecond) && Recorder.FindState(ServerWorld, Pawn.Index, SecondSwapFrame + 1, ENetPhysPass::Last, AfterSecond);
	const double FirstSpeedChange = AfterFirst.LinearVelocity.X - BeforeFirst.LinearVelocity.X;
	const double SecondSpeedChange = AfterSecond.LinearVelocity.X - BeforeSecond.LinearVelocity.X;
	const double FirstSideStep = AfterFirst.Position.Y - BeforeFirst.Position.Y;
	const double SecondSideStep = AfterSecond.Position.Y - BeforeSecond.Position.Y;
	LogValue(TEXT("SpeedBeforeFirstSwapCmPerS"), BeforeFirst.LinearVelocity.X);
	LogValue(TEXT("SpeedChangeAtFirstSwapCmPerS"), FirstSpeedChange);
	LogValue(TEXT("SpeedChangeAtSecondSwapCmPerS"), SecondSpeedChange);
	/** The rows are two steps apart, and one step of the drive changes the speed by at most 2000 cm/s^2 times 0.45 over a 30th of a second: 30 cm/s. */
	CheckNumbered(CaseId, 2, bHasRows && BeforeFirst.LinearVelocity.X > 150.0 && FMath::Abs(FirstSpeedChange) <= 65.0 && FMath::Abs(SecondSpeedChange) <= 65.0
			&& FMath::Abs(FirstSideStep - SwapTeleportCm) <= 5.0 && FMath::Abs(SecondSideStep - SwapTeleportCm) <= 5.0,
		FString::Printf(TEXT("server: the pawn moved %.1f and %.1f cm sideways at the swaps, expected %.1f; its speed along the drive, %.1f cm/s before the first swap, changed by %.1f and %.1f cm/s across them, expected at most two steps of the drive, 65 cm/s"),
			FirstSideStep, SecondSideStep, SwapTeleportCm, BeforeFirst.LinearVelocity.X, FirstSpeedChange, SecondSpeedChange));

	/** What the owner believes once each swap has settled, against the server on the same server frame. */
	int32 NumFramesAfterFirst = 0;
	int32 NumFramesAfterSecond = 0;
	int32 NumFramesOverall = 0;
	const double SettledAfterFirst = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, FirstSwapFrame + 15, SecondSwapFrame - 1, ENetPhysPass::Last, NumFramesAfterFirst);
	const double SettledAfterSecond = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, SecondSwapFrame + 25, ToFrame, ENetPhysPass::Last, NumFramesAfterSecond);
	const double FirstPassOverall = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, FromFrame, ToFrame, ENetPhysPass::First, NumFramesOverall);
	LogValue(TEXT("OwnerSettledErrorAfterFirstSwapCm"), SettledAfterFirst);
	LogValue(TEXT("OwnerSettledErrorAfterSecondSwapCm"), SettledAfterSecond);
	LogValue(TEXT("OwnerFirstPassErrorOverallCm"), FirstPassOverall);
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld));
	/** Ceilings: about 1.5 times the largest errors of the first clean run; the first-pass error includes the teleports, which the owner cannot predict. */
	CheckNumbered(CaseId, 3, NumFramesAfterFirst >= 10 && NumFramesAfterSecond >= 10 && SettledAfterFirst <= MaxSwapSettledErrorCm && SettledAfterSecond <= MaxSecondSwapSettledErrorCm && FirstPassOverall <= MaxSwapFirstPassErrorCm,
		FString::Printf(TEXT("owner: settled after the swaps it had the pawn at most %.3f and %.3f cm from the server on the same server frame, ceilings %.3f and %.3f; at its first prediction of a frame at most %.3f cm, ceiling %.3f"),
			SettledAfterFirst, SettledAfterSecond, MaxSwapSettledErrorCm, MaxSecondSwapSettledErrorCm, FirstPassOverall, MaxSwapFirstPassErrorCm));

	AddToHash(RecorderHash, After);
	RecorderHash.Add(NumFramesWithoutInput);
	RecorderHash.Add(NumFramesWithTwoInputs);
	AddToHash(RecorderHash, ServerRows, FromFrame, FromFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
