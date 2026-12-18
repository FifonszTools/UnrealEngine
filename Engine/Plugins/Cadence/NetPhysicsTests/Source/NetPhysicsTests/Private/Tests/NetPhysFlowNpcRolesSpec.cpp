// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Set.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcRoles: which callback the network physics component makes on the server, the owner and an observer, on which step and in which order. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRolesSpec, "Flow.NpcRoles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunRoleMatrix(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Rows of one kind whose server frame is in [FromFrame, ToFrame]; bResim selects resimulated or forward rows. */
	static int32 CountRows(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, bool bResim, int32 FromFrame, int32 ToFrame);
	/** Rows of one kind in the frame range, forward, whose value differs from Value. */
	static int32 CountForwardRowsWithOtherValue(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, float Value, int32 FromFrame, int32 ToFrame);
	/** Rows that repeat the callback kind, local frame and pass of an earlier row. */
	static int32 CountRepeatedRows(const TArray<FNetPhysPawnCallbackRow>& Rows);
	/** Rows that come after a row of a later callback kind in the same step and pass. */
	static int32 CountRowsOutOfOrder(const TArray<FNetPhysPawnCallbackRow>& Rows);
	void AddRowsToRecorderHash(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 BaseFrame);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRolesSpec)

void FNetPhysFlowNpcRolesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		/** No separate control: the three roles are each other's, and every row of the matrix can fail on its own. */
		Case(TEXT("ROL-01 The callback-by-role matrix"), [this, Context]()
		{
			RunRoleMatrix(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowNpcRolesSpec::RunRoleMatrix(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}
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

	const int32 ServerApplyInputs = CountRows(ServerRows, ENetPhysPawnCallback::ApplyInput, false, FromFrame, ToFrame);
	const int32 ServerOtherValues = CountForwardRowsWithOtherValue(ServerRows, ENetPhysPawnCallback::ApplyInput, HeldMove, FromFrame, ToFrame);
	const int32 ServerSimulates = CountRows(ServerRows, ENetPhysPawnCallback::Simulate, false, FromFrame, ToFrame);
	const int32 ServerBuildStates = CountRows(ServerRows, ENetPhysPawnCallback::BuildState, false, FromFrame, ToFrame);
	const int32 ServerBuildInputs = CountRows(ServerRows, ENetPhysPawnCallback::BuildInput, false, MIN_int32, MAX_int32);
	const int32 ServerApplyStates = CountRows(ServerRows, ENetPhysPawnCallback::ApplyState, false, MIN_int32, MAX_int32);
	Check(TEXT("ROL-01.1"), NumFrames > 0 && ServerApplyInputs == NumFrames && ServerOtherValues == 0 && ServerSimulates == NumFrames && ServerBuildStates == NumFrames && ServerBuildInputs == 0 && ServerApplyStates == 0,
		FString::Printf(TEXT("server, %d frames: %d inputs applied (%d not the owner's value), %d simulated, %d states built, expected one each per frame; %d inputs built and %d states applied, expected none"),
			NumFrames, ServerApplyInputs, ServerOtherValues, ServerSimulates, ServerBuildStates, ServerBuildInputs, ServerApplyStates));

	const int32 OwnerBuildInputs = CountRows(OwnerRows, ENetPhysPawnCallback::BuildInput, false, FromFrame, ToFrame);
	const int32 OwnerSimulates = CountRows(OwnerRows, ENetPhysPawnCallback::Simulate, false, FromFrame, ToFrame);
	const int32 OwnerForwardApplyInputs = CountRows(OwnerRows, ENetPhysPawnCallback::ApplyInput, false, MIN_int32, MAX_int32);
	const int32 OwnerForwardApplyStates = CountRows(OwnerRows, ENetPhysPawnCallback::ApplyState, false, MIN_int32, MAX_int32);
	Check(TEXT("ROL-01.2"), OwnerBuildInputs == NumFrames && OwnerSimulates == NumFrames && OwnerForwardApplyInputs == 0 && OwnerForwardApplyStates == 0,
		FString::Printf(TEXT("owner, forward, %d frames: %d inputs built and %d simulated, expected one each per frame; %d inputs applied and %d states applied outside a resimulation, expected none"),
			NumFrames, OwnerBuildInputs, OwnerSimulates, OwnerForwardApplyInputs, OwnerForwardApplyStates));

	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumOwnerHooks = Host.GetPawnNumFirstResimSteps(Pawn, OwnerWorld) - NumOwnerHooksBefore;
	const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(OwnerWorld, NumOwnerResimsBefore);
	const int32 OwnerResimSimulates = CountRows(OwnerRows, ENetPhysPawnCallback::Simulate, true, MIN_int32, MAX_int32);
	const int32 OwnerResimApplyInputs = CountRows(OwnerRows, ENetPhysPawnCallback::ApplyInput, true, MIN_int32, MAX_int32);
	const int32 OwnerResimBuildInputs = CountRows(OwnerRows, ENetPhysPawnCallback::BuildInput, true, MIN_int32, MAX_int32);
	const int32 OwnerResimApplyStates = CountRows(OwnerRows, ENetPhysPawnCallback::ApplyState, true, MIN_int32, MAX_int32);
	const int32 OwnerFirstStepApplyStates = CountRows(OwnerRows, ENetPhysPawnCallback::ApplyState, true, Resim.StartServerFrame, Resim.StartServerFrame);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("OwnerResimSteps"), Resim.NumSteps);
	Check(TEXT("ROL-01.3"), NumOwnerResims == 1 && NumOwnerHooks == 1 && Resim.NumSteps >= ResimDepth && Resim.NumSteps <= ResimDepth + 1 && OwnerResimSimulates == Resim.NumSteps
			&& OwnerResimApplyInputs == Resim.NumSteps && OwnerResimBuildInputs == 0 && OwnerResimApplyStates == 1 && OwnerFirstStepApplyStates == 1,
		FString::Printf(TEXT("owner, resimulation: %d resimulations and %d first-step hooks, expected one each; %d steps for a depth of %d; %d simulated and %d inputs applied, expected one each per step; %d inputs built, expected none; %d states applied, %d of them on the first step, expected one on the first step"),
			NumOwnerResims, NumOwnerHooks, Resim.NumSteps, ResimDepth, OwnerResimSimulates, OwnerResimApplyInputs, OwnerResimBuildInputs, OwnerResimApplyStates, OwnerFirstStepApplyStates));

	const int32 ObserverApplyInputs = CountRows(ObserverRows, ENetPhysPawnCallback::ApplyInput, false, FromFrame, ToFrame);
	const int32 ObserverSimulates = CountRows(ObserverRows, ENetPhysPawnCallback::Simulate, false, FromFrame, ToFrame);
	const int32 ObserverBuildInputs = CountRows(ObserverRows, ENetPhysPawnCallback::BuildInput, false, MIN_int32, MAX_int32) + CountRows(ObserverRows, ENetPhysPawnCallback::BuildInput, true, MIN_int32, MAX_int32);
	const int32 ObserverForwardApplyStates = CountRows(ObserverRows, ENetPhysPawnCallback::ApplyState, false, MIN_int32, MAX_int32);
	LogValue(TEXT("ObserverInputsApplied"), ObserverApplyInputs);
	LogValue(TEXT("ObserverResims"), Fixture.GetRecorder().NumResims(ObserverWorld));
	Check(TEXT("ROL-01.4"), ObserverApplyInputs > 0 && ObserverSimulates == NumFrames && ObserverBuildInputs == 0 && ObserverForwardApplyStates == 0,
		FString::Printf(TEXT("observer, %d frames: %d inputs applied, expected some; %d simulated, expected one per frame; %d inputs built and %d states applied outside a resimulation, expected none"),
			NumFrames, ObserverApplyInputs, ObserverSimulates, ObserverBuildInputs, ObserverForwardApplyStates));

	const int32 NumRepeated = CountRepeatedRows(ServerRows) + CountRepeatedRows(OwnerRows) + CountRepeatedRows(ObserverRows);
	Check(TEXT("ROL-01.5"), NumRepeated == 0, FString::Printf(TEXT("%d rows repeat a callback of the same step and pass (server %d, owner %d, observer %d), expected none"), NumRepeated, CountRepeatedRows(ServerRows), CountRepeatedRows(OwnerRows), CountRepeatedRows(ObserverRows)));

	const int32 NumOutOfOrder = CountRowsOutOfOrder(ServerRows) + CountRowsOutOfOrder(OwnerRows) + CountRowsOutOfOrder(ObserverRows);
	Check(TEXT("ROL-01.6"), NumOutOfOrder == 0, FString::Printf(TEXT("%d rows are out of the order state, input, consumer, build input, simulate, build state within their step (server %d, owner %d, observer %d)"), NumOutOfOrder, CountRowsOutOfOrder(ServerRows), CountRowsOutOfOrder(OwnerRows), CountRowsOutOfOrder(ObserverRows)));

	AddRowsToRecorderHash(ServerRows, FromFrame);
	AddRowsToRecorderHash(OwnerRows, FromFrame);
	AddRowsToRecorderHash(ObserverRows, FromFrame);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, FromFrame);
}

int32 FNetPhysFlowNpcRolesSpec::CountRows(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, bool bResim, int32 FromFrame, int32 ToFrame)
{
	int32 NumRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		NumRows += (Row.Kind == Kind && Row.bIsResim == bResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame) ? 1 : 0;
	}
	return NumRows;
}

int32 FNetPhysFlowNpcRolesSpec::CountForwardRowsWithOtherValue(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, float Value, int32 FromFrame, int32 ToFrame)
{
	int32 NumRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		NumRows += (Row.Kind == Kind && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame && Row.Value != Value) ? 1 : 0;
	}
	return NumRows;
}

int32 FNetPhysFlowNpcRolesSpec::CountRepeatedRows(const TArray<FNetPhysPawnCallbackRow>& Rows)
{
	TSet<uint64> Seen;
	int32 NumRepeated = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		const uint64 Key = (static_cast<uint64>(static_cast<uint32>(Row.LocalFrame)) << 24) | (static_cast<uint64>(Row.Pass & 0xFFFF) << 8) | static_cast<uint64>(Row.Kind);
		bool bAlreadySeen = false;
		Seen.Add(Key, &bAlreadySeen);
		NumRepeated += bAlreadySeen ? 1 : 0;
	}
	return NumRepeated;
}

int32 FNetPhysFlowNpcRolesSpec::CountRowsOutOfOrder(const TArray<FNetPhysPawnCallbackRow>& Rows)
{
	int32 NumOutOfOrder = 0;
	for (int32 RowIndex = 1; RowIndex < Rows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Previous = Rows[RowIndex - 1];
		const FNetPhysPawnCallbackRow& Row = Rows[RowIndex];
		const bool bSameStep = Row.LocalFrame == Previous.LocalFrame && Row.Pass == Previous.Pass;
		NumOutOfOrder += (bSameStep && Row.Kind < Previous.Kind) ? 1 : 0;
	}
	return NumOutOfOrder;
}

void FNetPhysFlowNpcRolesSpec::AddRowsToRecorderHash(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 BaseFrame)
{
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		RecorderHash.Add(static_cast<int32>(Row.Kind));
		RecorderHash.Add(Row.ServerFrame - BaseFrame);
		RecorderHash.Add(Row.Pass);
		RecorderHash.Add(static_cast<int32>(Row.Flags));
		RecorderHash.Add(static_cast<double>(Row.Value));
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
