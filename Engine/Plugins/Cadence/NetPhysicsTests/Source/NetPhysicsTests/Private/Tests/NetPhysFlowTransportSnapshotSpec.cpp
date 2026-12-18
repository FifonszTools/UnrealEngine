// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "NetPhysTransportRows.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot
{
	static const TCHAR* SnapshotCVar = TEXT("np2.Snapshot.Enable");
	static const TCHAR* InputRelayCVar = TEXT("np2.Snapshot.InputRelay");

	/** The inputs a proxy applied in forward steps as it received them, against the inputs the server held for their frames. */
	struct FAppliedInputs
	{
		int32 NumEqual = 0;
		int32 NumOther = 0;
		/** Inputs applied as received that the server sent before its channel was first sampled, so there is no value to compare them with. */
		int32 NumBeforeSamples = 0;
		/** How many frames behind its own step the newest applied input was stamped, at least and at most. */
		int32 MinAge = MAX_int32;
		int32 MaxAge = 0;
	};
}

/** Flow.Transport, third part: the snapshot replicator that carries the states, remote inputs and movement of legacy components in place of their own properties, and its input relay. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTransportSnapshotSpec, "Flow.Transport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Worlds with the snapshot on and the pawn's legacy types registered with it. */
	bool SetUpSnapshot(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bInputRelay, bool bReplicateMovement);
	UE::NetPhysics::Tests::Private::FlowTransportSnapshot::FAppliedInputs CompareApplied(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 WorldIndex, const UE::NetPhysics::Tests::TransportRows::FChannelLog& ServerInputs, int32 FromFrame);
	void RunJoin(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunMovement(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLeave(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunSlots(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** bJudgeValues: the case is about what the late joiner's consumer is handed, against the server's inputs; else about the data arriving at all, and on which path. */
	void RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, bool bSnapshot, bool bJudgeValues);
	void RunOwnerChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Reports how old the inputs are that a late joiner's proxy applies over the 400 frames after it joined a server of a given age; bSpawnAfterJoin spawns the pawn only once the joiner has its tick offset. */
	void RunLateJoinerAge(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, int32 ServerFrameAtJoin, bool bSpawnAfterJoin);
	void RunInputRelay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTransportSnapshotSpec)

void FNetPhysFlowTransportSnapshotSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TRN-07 Snapshot on: the component joins, its own properties go quiet and the data still arrives, legacy"), [this, Context]()
		{
			RunJoin(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07b Snapshot on: the pawn's movement arrives through the replicator.ByBehaviour"), [this, Context]()
		{
			RunMovement(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07c Snapshot switched off at runtime: the component leaves and its own properties carry again, legacy"), [this, Context]()
		{
			RunLeave(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07d Snapshot slots: the 65th component keeps its own properties and a destroyed component's slot is reused, legacy"), [this, Context]()
		{
			RunSlots(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07e Snapshot on: a late joiner gets the data of a component that joined before it through the replicator, legacy"), [this, Context]()
		{
			RunLateJoiner(Context, TEXT("TRN-07e"), /*bSnapshot*/ true, /*bJudgeValues*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07g Snapshot off: a late joiner gets the data of a component on the component's own properties, legacy"), [this, Context]()
		{
			RunLateJoiner(Context, TEXT("TRN-07g"), /*bSnapshot*/ false, /*bJudgeValues*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07h Snapshot on: a late joiner applies the inputs the server holds, as the first observer does, legacy"), [this, Context]()
		{
			RunLateJoiner(Context, TEXT("TRN-07h"), /*bSnapshot*/ true, /*bJudgeValues*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07i Snapshot off: a late joiner applies the inputs the server holds, as the first observer does, legacy"), [this, Context]()
		{
			RunLateJoiner(Context, TEXT("TRN-07i"), /*bSnapshot*/ false, /*bJudgeValues*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07j Late joiner of a server 60 frames old: how old the inputs its proxy applies are.Script"), [this, Context]()
		{
			RunLateJoinerAge(Context, TEXT("TRN-07j"), 60, /*bSpawnAfterJoin*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07k Late joiner of a server 300 frames old: how old the inputs its proxy applies are.Script"), [this, Context]()
		{
			RunLateJoinerAge(Context, TEXT("TRN-07k"), 300, /*bSpawnAfterJoin*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07l Late joiner of a server 60 frames old, the pawn spawned once the joiner has its tick offset: how old the inputs its proxy applies are.Script"), [this, Context]()
		{
			RunLateJoinerAge(Context, TEXT("TRN-07l"), 60, /*bSpawnAfterJoin*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-07f Snapshot on: the pawn changes owner, legacy"), [this, Context]()
		{
			RunOwnerChange(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TRN-08 Input relay on: the observer gets the server's inputs a frame earlier than without the relay.ByBehaviour"), [this, Context]()
		{
			RunInputRelay(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

bool FNetPhysFlowTransportSnapshotSpec::SetUpSnapshot(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bInputRelay, bool bReplicateMovement)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ FString(SnapshotCVar), TEXT("1") });
	Options.CVars.Add({ FString(InputRelayCVar), bInputRelay ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return false;
	}
	Fixture.GetHost().SetPawnSnapshotTypeRegistered(true, bReplicateMovement);
	return true;
}

UE::NetPhysics::Tests::Private::FlowTransportSnapshot::FAppliedInputs FNetPhysFlowTransportSnapshotSpec::CompareApplied(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 WorldIndex, const UE::NetPhysics::Tests::TransportRows::FChannelLog& ServerInputs, int32 FromFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	FAppliedInputs Applied;
	int32 FirstSampledFrame = MAX_int32;
	for (const TPair<int32, float>& FrameAndValue : ServerInputs.ValueByFrame)
	{
		FirstSampledFrame = FMath::Min(FirstSampledFrame, FrameAndValue.Key);
	}
	const TArray<FNetPhysPawnCallbackRow> Rows = Fixture.GetHost().GetPawnCallbackRows(Pawn, WorldIndex);
	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = Rows[RowIndex];
		const bool bAsReceived = (Row.Flags & 1) != 0 && (Row.Flags & 2) == 0;
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput || Row.bIsResim || !bAsReceived || Row.ServerFrame < FromFrame)
		{
			continue;
		}
		const float* ServerValue = ServerInputs.ValueByFrame.Find(Row.DataServerFrame);
		const bool bEqual = ServerValue != nullptr && *ServerValue == Row.Value;
		const bool bBeforeSamples = ServerValue == nullptr && Row.DataServerFrame < FirstSampledFrame;
		Applied.NumEqual += bEqual ? 1 : 0;
		Applied.NumOther += (bEqual || bBeforeSamples) ? 0 : 1;
		Applied.NumBeforeSamples += bBeforeSamples ? 1 : 0;
		Applied.MinAge = FMath::Min(Applied.MinAge, Row.ServerFrame - Row.DataServerFrame);
		Applied.MaxAge = FMath::Max(Applied.MaxAge, Row.ServerFrame - Row.DataServerFrame);
	}
	return Applied;
}

void FNetPhysFlowTransportSnapshotSpec::RunJoin(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	if (!SetUpSnapshot(Context, /*bInputRelay*/ false, /*bReplicateMovement*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ObserverWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 60, Log);

	const bool bJoined = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;
	Check(TEXT("TRN-07.1"), bJoined, FString::Printf(TEXT("the server's component is in the snapshot: %d"), bJoined ? 1 : 0));

	/** The states and the remote inputs leave the component's own properties; the delta sources stay on them, for the owner's inputs. */
	const int32 QuietFrames = Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyStates).NumFrames() + Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).NumFrames() + Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs).NumFrames();
	const int32 ClientSources = Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput).NumFrames() + Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput).NumFrames();
	const int32 ServerStateFrames = Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates).NumFrames();
	LogValue(TEXT("ClientFramesOnOwnProperties"), QuietFrames);
	LogValue(TEXT("ClientDeltaSources"), ClientSources);
	Check(TEXT("TRN-07.2"), QuietFrames == 0 && ClientSources >= 2 && ServerStateFrames >= 60,
		FString::Printf(TEXT("the component's own state and remote input properties held %d frames on the clients, expected none; the clients hold %d delta sources, expected one each; the server's own state property held %d frames, expected every frame"), QuietFrames, ClientSources, ServerStateFrames));

	/** What the clients' consumers are handed came through the replicator, and is what the server holds. */
	const FAppliedInputs ObserverApplied = CompareApplied(Pawn, ObserverWorld, Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs), FromFrame);
	const FNetPhysInputComparison ServerApplied = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 6;
	Fixture.RequestResim(Pawn, OwnerClient, 6);
	Fixture.TickPhysicsFrames(10);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const int32 ResimApplyStates = Count(Host.GetPawnCallbackRows(Pawn, OwnerWorld), ENetPhysPawnCallback::ApplyState, EStep::Resim, ResimFromFrame - 1);
	LogValue(TEXT("ObserverInputsAppliedAsServerHeld"), ObserverApplied.NumEqual);
	LogValue(TEXT("ObserverInputAgeMin"), ObserverApplied.MinAge);
	LogValue(TEXT("ObserverInputAgeMax"), ObserverApplied.MaxAge);
	/** Measured 38; the floor is that over 1.5. */
	const int32 MinApplied = 25;
	Check(TEXT("TRN-07.3"), ObserverApplied.NumEqual >= MinApplied && ObserverApplied.NumOther == 0 && ServerApplied.NumEqual == 20 && NumResims >= 1 && ResimApplyStates >= 1,
		FString::Printf(TEXT("through the replicator: the observer applied %d inputs as received with the value the server held for their frame and %d with another, expected at least %d and no other; on the server's last 20 frames %s; the owner's forced resimulation (%d ran) applied %d states, expected at least one"),
			ObserverApplied.NumEqual, ObserverApplied.NumOther, MinApplied, *DescribeInputs(ServerApplied), NumResims, ResimApplyStates));

	RecorderHash.Add(bJoined ? 1 : 0);
	RecorderHash.Add(QuietFrames);
	RecorderHash.Add(ObserverApplied.NumEqual);
	RecorderHash.Add(ObserverApplied.NumOther);
	NpcRows::AddToHash(RecorderHash, ServerApplied);
}

void FNetPhysFlowTransportSnapshotSpec::RunMovement(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!SetUpSnapshot(Context, /*bInputRelay*/ false, /*bReplicateMovement*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	/** The owner drives the pawn across the floor; with the type registered for movement the actor's own movement property is off, so what a client receives came with the snapshot. */
	TSet<int32> MovementFrames;
	FNetPhysReceivedMovement Movement;
	const int32 NumFrames = 60;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		TickWithChangingInput(Fixture, Pawn, OwnerWorld, 1, /*bDriving*/ true);
		if (Host.GetReceivedMovement(Pawn, ObserverClient, Movement))
		{
			MovementFrames.Add(Movement.ServerFrame);
		}
	}
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const bool bJoined = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;
	int32 NumFramesCompared = 0;
	const double ObserverError = Fixture.GetRecorder().MeasureMaxPositionError(ObserverWorld, ServerWorld, Pawn.Index, ToFrame - 20, ToFrame, ENetPhysPass::Last, NumFramesCompared);
	const double Travelled = FMath::Abs(Movement.Location.X);
	LogValue(TEXT("ObserverMovementUpdates"), MovementFrames.Num());
	LogValue(TEXT("ObserverErrorCm"), ObserverError);
	LogValue(TEXT("TravelledCm"), Travelled);
	/** Measured 56 updates and 1.39 cm; the floor is the first over 1.5, the ceiling the second times 1.5. */
	const int32 MinUpdates = 37;
	const double MaxErrorCm = 2.1;
	Check(TEXT("TRN-07b.1"), bJoined && MovementFrames.Num() >= MinUpdates && Travelled > 100.0 && NumFramesCompared > 0 && ObserverError <= MaxErrorCm,
		FString::Printf(TEXT("in the snapshot (%d) with movement: the observer received the pawn's movement stamped with %d different server frames in %d frames, expected at least %d; the last one puts the pawn %.1f cm along its drive, expected over 100; the observer's body is within %.2f cm of the server's on the last 20 frames, expected at most %.1f"),
			bJoined ? 1 : 0, MovementFrames.Num(), NumFrames, MinUpdates, Travelled, ObserverError, MaxErrorCm));
	RecorderHash.Add(bJoined ? 1 : 0);
	RecorderHash.Add(MovementFrames.Num());
}

void FNetPhysFlowTransportSnapshotSpec::RunLeave(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	if (!SetUpSnapshot(Context, /*bInputRelay*/ false, /*bReplicateMovement*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 30, Log);
	const bool bJoined = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;
	const int32 QuietFrames = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).NumFrames() + Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs).NumFrames();
	if (!Check(TEXT("Setup.Joined"), bJoined && QuietFrames == 0, FString::Printf(TEXT("before the switch the component is in the snapshot (%d) and the observer's own properties held %d frames, expected none"), bJoined ? 1 : 0, QuietFrames)))
	{
		return;
	}

	Fixture.GetSettings().SetInt(SnapshotCVar, 0);
	int32 FramesUntilLeft = 0;
	while (FramesUntilLeft < 10 && Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		++FramesUntilLeft;
	}
	const int32 LeftAtFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);
	const int32 Margin = 12;
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1 - Margin;
	LogValue(TEXT("FramesUntilLeft"), FramesUntilLeft);
	Check(TEXT("TRN-07c.1"), !Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot && FramesUntilLeft <= 2,
		FString::Printf(TEXT("the component left the snapshot %d frames after the switch, expected within 2"), FramesUntilLeft));

	const FChannelComparison ObserverInputs = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs));
	const FChannelComparison ObserverStates = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	const int32 MissingInputs = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs).CountMissingFrames(LeftAtFrame + 2, ToFrame);
	const int32 MissingStates = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).CountMissingFrames(LeftAtFrame + 2, ToFrame);
	const FNetPhysInputComparison ServerApplied = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	Check(TEXT("TRN-07c.2"), ObserverInputs.IsClean() && ObserverStates.IsClean() && MissingInputs == 0 && MissingStates == 0 && ObserverInputs.NumFrames > 0 && ServerApplied.NumEqual == 20,
		FString::Printf(TEXT("after it left, the component's own properties carry again: the observer's remote inputs: %s, %d frames missing from frame %d on; its states: %s, %d missing; on the server's last 20 frames %s; expected every frame, nothing wrong"),
			*DescribeComparison(ObserverInputs), MissingInputs, LeftAtFrame + 2, *DescribeComparison(ObserverStates), MissingStates, *DescribeInputs(ServerApplied)));
	RecorderHash.Add(FramesUntilLeft);
	RecorderHash.Add(MissingInputs);
	RecorderHash.Add(MissingStates);
	NpcRows::AddToHash(RecorderHash, ServerApplied);
}

void FNetPhysFlowTransportSnapshotSpec::RunSlots(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!SetUpSnapshot(Context, /*bInputRelay*/ false, /*bReplicateMovement*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** One pawn more than the replicator has slots; nobody possesses them, the server builds a state for each on every step. */
	const int32 NumSlots = 64;
	const int32 NumPawns = NumSlots + 1;
	TArray<FNetPhysBodyId> Pawns;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		FNetPhysPawnParams Params;
		Params.OwnerClient = INDEX_NONE;
		Params.Location = FVector(-1600.0 + 400.0 * (PawnIndex % 9), -1600.0 + 400.0 * (PawnIndex / 9), Host.GetBodyHalfHeight() + 1.0);
		Pawns.Add(Host.SpawnPawn(Params));
		Fixture.TickFrames(1);
	}
	if (!Check(TEXT("Setup.Spawn"), Pawns.Num() == NumPawns && Pawns.Last().IsValid(), TEXT("the host spawned 65 pawns")) || !Fixture.TickUntilBodiesReplicated(240))
	{
		return;
	}
	Fixture.TickFrames(10);

	int32 NumInSnapshot = 0;
	int32 OutsiderIndex = INDEX_NONE;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		const bool bIn = Host.GetPawnTransportStatus(Pawns[PawnIndex], ServerWorld).bIsInSnapshot;
		NumInSnapshot += bIn ? 1 : 0;
		OutsiderIndex = (!bIn && OutsiderIndex == INDEX_NONE) ? PawnIndex : OutsiderIndex;
	}
	LogValue(TEXT("ComponentsInSnapshot"), NumInSnapshot);
	LogValue(TEXT("OutsiderIndex"), OutsiderIndex);
	if (!Check(TEXT("TRN-07d.1"), NumInSnapshot == NumSlots && OutsiderIndex != INDEX_NONE, FString::Printf(TEXT("%d of %d components are in the snapshot, expected %d and one outside"), NumInSnapshot, NumPawns, NumSlots)))
	{
		return;
	}

	/** The one outside keeps sending its states in its own property; one inside does not. */
	const FNetPhysBodyId Outsider = Pawns[OutsiderIndex];
	const FNetPhysBodyId Insider = Pawns[OutsiderIndex == 0 ? 1 : 0];
	FTransportLog OutsiderLog;
	FTransportLog InsiderLog;
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Fixture.TickFrames(1);
		OutsiderLog.Sample(Fixture, Outsider);
		InsiderLog.Sample(Fixture, Insider);
	}
	const FChannelComparison OutsiderStates = Compare(OutsiderLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates), OutsiderLog.Get(ServerWorld, ENetPhysPawnChannel::LegacyStates));
	const int32 InsiderFrames = InsiderLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).NumFrames();
	Check(TEXT("TRN-07d.2"), OutsiderStates.NumFrames >= 10 && OutsiderStates.NumDifferent == 0 && InsiderFrames == 0,
		FString::Printf(TEXT("the component without a slot: the observer's own state property of it: %s, expected at least 10 frames in 20; of a component with a slot it held %d frames, expected none"), *DescribeComparison(OutsiderStates), InsiderFrames));

	/** A destroyed component frees its slot when the next component asks for one, and the one without a slot asks on every tick: it gets it, and a pawn spawned after that finds no slot. */
	Host.DestroyBody(Insider);
	Fixture.TickFrames(5);
	const bool bOutsiderIsIn = Host.GetPawnTransportStatus(Outsider, ServerWorld).bIsInSnapshot;
	FNetPhysPawnParams NewParams;
	NewParams.OwnerClient = INDEX_NONE;
	NewParams.Location = FVector(-1600.0, 2000.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId NewPawn = Host.SpawnPawn(NewParams);
	Fixture.TickFrames(20);
	const bool bNewIsIn = NewPawn.IsValid() && Host.GetPawnTransportStatus(NewPawn, ServerWorld).bIsInSnapshot;
	int32 NumLiveInSnapshot = 0;
	for (int32 PawnIndex = 0; PawnIndex < NumPawns; ++PawnIndex)
	{
		NumLiveInSnapshot += (Host.DoesBodyExist(Pawns[PawnIndex], ServerWorld) && Host.GetPawnTransportStatus(Pawns[PawnIndex], ServerWorld).bIsInSnapshot) ? 1 : 0;
	}
	FTransportLog NewLog;
	FTransportLog FormerOutsiderLog;
	for (int32 Index = 0; Index < 10; ++Index)
	{
		Fixture.TickFrames(1);
		NewLog.Sample(Fixture, NewPawn);
		FormerOutsiderLog.Sample(Fixture, Outsider);
	}
	const int32 NewOwnPropertyFrames = NewLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).NumFrames();
	const int32 FormerOutsiderNewestBefore = OutsiderLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).NewestFrame;
	const int32 FormerOutsiderFramesAfter = FormerOutsiderLog.Get(ObserverWorld, ENetPhysPawnChannel::LegacyStates).CountFramesFrom(FormerOutsiderNewestBefore + 8);
	LogValue(TEXT("LiveComponentsInSnapshotAfterReuse"), NumLiveInSnapshot);
	Check(TEXT("TRN-07d.3"), bOutsiderIsIn && NumLiveInSnapshot == NumSlots && FormerOutsiderFramesAfter == 0 && !bNewIsIn && NewOwnPropertyFrames >= 5,
		FString::Printf(TEXT("after one component with a slot was destroyed: the one that had none is in the snapshot (%d), %d live components are in it, and the observer's own state property of the former outsider got %d newer frames; a pawn spawned after that is in the snapshot (%d) and the observer's own state property of it held %d frames in 10; expected the waiting one in the freed slot and quiet on its own property, %d in the snapshot, and the new one outside with its own property in use"),
			bOutsiderIsIn ? 1 : 0, NumLiveInSnapshot, FormerOutsiderFramesAfter, bNewIsIn ? 1 : 0, NewOwnPropertyFrames, NumSlots));
	RecorderHash.Add(NumInSnapshot);
	RecorderHash.Add(OutsiderIndex);
	RecorderHash.Add(bNewIsIn ? 1 : 0);
	RecorderHash.Add(bOutsiderIsIn ? 1 : 0);
	RecorderHash.Add(NumLiveInSnapshot);
}

void FNetPhysFlowTransportSnapshotSpec::RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, bool bSnapshot, bool bJudgeValues)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	if (bSnapshot ? !SetUpSnapshot(Context, /*bInputRelay*/ false, /*bReplicateMovement*/ false) : !(Fixture.SetUp(*this, MakeFixtureOptions(Context)) && Fixture.TickUntilSynced()))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 30, Log);
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	int32 FramesUntilPawn = 0;
	while (FramesUntilPawn < 120 && Host.GetPhysicsObject(Pawn, JoinerWorld) == nullptr)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		++FramesUntilPawn;
	}
	if (!Check(TEXT("Setup.Joiner"), Host.GetPhysicsObject(Pawn, JoinerWorld) != nullptr && Fixture.TickUntilSynced(), FString::Printf(TEXT("the late joiner has the pawn %d frames after it connected and its tick offset"), FramesUntilPawn)))
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 12, Log);
	const int32 JoinerFromFrame = Fixture.GetUpcomingServerFrame(JoinerWorld);
	const int32 ObserverFromFrame = Fixture.GetUpcomingServerFrame(ObserverWorld);
	FTransportLog JoinerLog;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 50, JoinerLog);

	/** The observer that was there from the start, over the same frames, is the measure of what a proxy gets. */
	const FAppliedInputs JoinerApplied = CompareApplied(Pawn, JoinerWorld, JoinerLog.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs), JoinerFromFrame);
	const FAppliedInputs ObserverApplied = CompareApplied(Pawn, ObserverWorld, JoinerLog.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs), ObserverFromFrame);
	const int32 JoinerForwardInputs = Count(Host.GetPawnCallbackRows(Pawn, JoinerWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, JoinerFromFrame);
	const int32 OwnPropertyFrames = JoinerLog.Get(JoinerWorld, ENetPhysPawnChannel::LegacyStates).NumFrames() + JoinerLog.Get(JoinerWorld, ENetPhysPawnChannel::LegacyRemoteInputs).NumFrames();
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(JoinerWorld);
	const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(JoinerWorld) - 6;
	Fixture.RequestResim(Pawn, JoinerClient, 6);
	Fixture.TickPhysicsFrames(10);
	const int32 NumResims = Fixture.GetRecorder().NumResims(JoinerWorld) - NumResimsBefore;
	const int32 ResimApplyStates = Count(Host.GetPawnCallbackRows(Pawn, JoinerWorld), ENetPhysPawnCallback::ApplyState, EStep::Resim, ResimFromFrame - 1);
	int32 JoinerReceivedInputs = 0;
	int32 JoinerAlteredInputs = 0;
	const TArray<FNetPhysPawnCallbackRow> JoinerRows = Host.GetPawnCallbackRows(Pawn, JoinerWorld);
	for (int32 RowIndex = 0; RowIndex < JoinerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = JoinerRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= JoinerFromFrame)
		{
			JoinerReceivedInputs += (Row.Flags & 1) != 0 ? 1 : 0;
			JoinerAlteredInputs += (Row.Flags & 2) != 0 ? 1 : 0;
		}
	}
	LogValue(TEXT("JoinerFramesUntilPawn"), FramesUntilPawn);
	LogValue(TEXT("JoinerInputsAppliedAsServerHeld"), JoinerApplied.NumEqual);
	LogValue(TEXT("JoinerInputsAppliedAsReceivedWithAnotherValue"), JoinerApplied.NumOther);
	LogValue(TEXT("JoinerInputsAppliedFromBeforeTheSamples"), JoinerApplied.NumBeforeSamples);
	LogValue(TEXT("JoinerInputsAppliedInForwardSteps"), JoinerForwardInputs);
	LogValue(TEXT("JoinerInputsFlaggedReceived"), JoinerReceivedInputs);
	LogValue(TEXT("JoinerInputsFlaggedAltered"), JoinerAlteredInputs);
	LogValue(TEXT("JoinerInputAgeMin"), JoinerApplied.NumEqual + JoinerApplied.NumOther > 0 ? JoinerApplied.MinAge : -1);
	LogValue(TEXT("JoinerInputAgeMax"), JoinerApplied.MaxAge);
	LogValue(TEXT("ObserverInputsAppliedAsServerHeld"), ObserverApplied.NumEqual);
	LogValue(TEXT("ObserverInputsAppliedAsReceivedWithAnotherValue"), ObserverApplied.NumOther);
	LogValue(TEXT("ObserverInputsAppliedFromBeforeTheSamples"), ObserverApplied.NumBeforeSamples);
	LogValue(TEXT("ObserverInputAgeMin"), ObserverApplied.MinAge);
	LogValue(TEXT("JoinerFramesOnOwnProperties"), OwnPropertyFrames);
	if (bJudgeValues)
	{
		/** The first observer applied 48 inputs as the server held them over these frames; the floor is that over 1.5. */
		const int32 MinApplied = 32;
		Check(*FString::Printf(TEXT("%s.1"), *CaseId), JoinerApplied.NumEqual >= MinApplied && JoinerApplied.NumOther == 0,
			FString::Printf(TEXT("the late joiner applied %d inputs as received with the value the server held for their frame and %d as received with another; of its %d inputs in forward steps %d are flagged received and %d altered; the first observer applied %d as the server held them over the same frames; expected at least %d as the server held them and no other"),
				JoinerApplied.NumEqual, JoinerApplied.NumOther, JoinerForwardInputs, JoinerReceivedInputs, JoinerAlteredInputs, ObserverApplied.NumEqual, MinApplied));
	}
	else
	{
		/** Measured 50 inputs in the 50 forward steps; the floor is that over 1.5. */
		const int32 MinForwardInputs = 33;
		const bool bPropertiesAsExpected = bSnapshot ? OwnPropertyFrames == 0 : OwnPropertyFrames > 0;
		Check(*FString::Printf(TEXT("%s.1"), *CaseId), bPropertiesAsExpected && JoinerForwardInputs >= MinForwardInputs && NumResims >= 1 && ResimApplyStates >= 1,
			FString::Printf(TEXT("on the late joiner the component's own state and remote input properties held %d frames, expected %s; it applied %d inputs in forward steps, expected at least %d; its forced resimulation (%d ran) applied %d states, expected at least one"),
				OwnPropertyFrames, bSnapshot ? TEXT("none") : TEXT("some"), JoinerForwardInputs, MinForwardInputs, NumResims, ResimApplyStates));
	}
	RecorderHash.Add(JoinerApplied.NumEqual);
	RecorderHash.Add(JoinerApplied.NumOther);
	RecorderHash.Add(OwnPropertyFrames);
	RecorderHash.Add(JoinerForwardInputs);
}

void FNetPhysFlowTransportSnapshotSpec::RunLateJoinerAge(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, int32 ServerFrameAtJoin, bool bSpawnAfterJoin)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	FNetPhysBodyId Pawn;
	if (!bSpawnAfterJoin)
	{
		Pawn = SpawnPawnAndSample(*this, Params, Log);
		if (!Pawn.IsValid())
		{
			return;
		}
	}
	/** The server and the first clients run until the server is as old as the case says. */
	int32 FramesBeforeJoin = 0;
	while (FramesBeforeJoin < 2 * ServerFrameAtJoin && Fixture.GetUpcomingServerFrame(ServerWorld) < ServerFrameAtJoin)
	{
		if (Pawn.IsValid())
		{
			TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		}
		else
		{
			Fixture.TickFrames(1);
		}
		++FramesBeforeJoin;
	}
	const int32 JoinServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 JoinEngineFrame = Fixture.GetEngineFrame();
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const int32 ConnectFrames = Fixture.GetEngineFrame() - JoinEngineFrame;
	if (bSpawnAfterJoin)
	{
		if (!Fixture.TickUntilSynced())
		{
			return;
		}
		Fixture.TickFrames(5);
		Pawn = SpawnPawnAndSample(*this, Params, Log);
		if (!Pawn.IsValid())
		{
			return;
		}
	}
	int32 FramesUntilPawn = 0;
	while (FramesUntilPawn < 120 && Host.GetPhysicsObject(Pawn, JoinerWorld) == nullptr)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		++FramesUntilPawn;
	}
	const bool bHasPawn = Host.GetPhysicsObject(Pawn, JoinerWorld) != nullptr;
	const bool bOffsetAssignedWhenPawnArrived = Fixture.IsTickOffsetAssigned(JoinerClient);
	const int32 PawnArrivedEngineFrame = Fixture.GetEngineFrame();

	/** Over the 400 frames after the join: how far ahead of the joiner's own step the newest entry of its input history is, and when its tick offset is assigned. */
	const int32 NumFramesAfterJoin = 400;
	int32 OffsetAssignedAfterFrames = bOffsetAssignedWhenPawnArrived ? 0 : INDEX_NONE;
	int32 NewestAheadAtArrival = MIN_int32;
	int32 NewestAheadAtAssignment = MIN_int32;
	int32 NewestAheadMax = MIN_int32;
	int32 NewestBackInStepAfterFrames = INDEX_NONE;
	for (int32 Index = 0; Index < NumFramesAfterJoin; ++Index)
	{
		const FNetPhysPawnFlowStatus FlowStatus = Host.GetPawnFlowStatus(Pawn, JoinerWorld);
		const int32 NewestAhead = FlowStatus.InputHistoryLatestServerFrame == INDEX_NONE ? MIN_int32 : FlowStatus.InputHistoryLatestServerFrame - Fixture.GetUpcomingServerFrame(JoinerWorld);
		const bool bAssigned = Fixture.IsTickOffsetAssigned(JoinerClient);
		if (Index == 0)
		{
			NewestAheadAtArrival = NewestAhead;
		}
		if (bAssigned && OffsetAssignedAfterFrames == INDEX_NONE)
		{
			OffsetAssignedAfterFrames = Index;
		}
		if (bAssigned && NewestAheadAtAssignment == MIN_int32)
		{
			NewestAheadAtAssignment = NewestAhead;
		}
		if (bAssigned)
		{
			NewestAheadMax = FMath::Max(NewestAheadMax, NewestAhead);
			if (NewestBackInStepAfterFrames == INDEX_NONE && NewestAhead != MIN_int32 && NewestAhead <= 10)
			{
				NewestBackInStepAfterFrames = Index;
			}
		}
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
	}

	/** The inputs the joiner applied in forward steps, in windows of 50 of its frames counted from the server frame of the join; an input is fresh when it is stamped at most 12 frames behind the step. */
	static constexpr int32 NumWindows = 9;
	static constexpr int32 WindowFrames = 50;
	static constexpr int32 FreshAge = 12;
	int32 NumInputs[NumWindows] = {};
	int32 NumFresh[NumWindows] = {};
	int32 NumAltered[NumWindows] = {};
	int32 AgeMin[NumWindows];
	int32 AgeMax[NumWindows];
	for (int32 WindowIndex = 0; WindowIndex < NumWindows; ++WindowIndex)
	{
		AgeMin[WindowIndex] = MAX_int32;
		AgeMax[WindowIndex] = MIN_int32;
	}
	int32 FirstFreshFrame = INDEX_NONE;
	int32 LastStaleFrame = INDEX_NONE;
	int32 NumForwardInputs = 0;
	int32 NumFreshWithAnotherValue = 0;
	const FChannelLog& ServerInputs = Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs);
	const TArray<FNetPhysPawnCallbackRow> JoinerRows = Host.GetPawnCallbackRows(Pawn, JoinerWorld);
	for (int32 RowIndex = 0; RowIndex < JoinerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = JoinerRows[RowIndex];
		const int32 FrameAfterJoin = Row.ServerFrame - JoinServerFrame;
		const int32 WindowIndex = FrameAfterJoin / WindowFrames;
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput || Row.bIsResim || FrameAfterJoin < 0 || WindowIndex >= NumWindows)
		{
			continue;
		}
		++NumForwardInputs;
		++NumInputs[WindowIndex];
		const bool bAltered = (Row.Flags & 2) != 0;
		NumAltered[WindowIndex] += bAltered ? 1 : 0;
		if ((Row.Flags & 1) == 0 || bAltered)
		{
			LastStaleFrame = FrameAfterJoin;
			continue;
		}
		const int32 Age = Row.ServerFrame - Row.DataServerFrame;
		AgeMin[WindowIndex] = FMath::Min(AgeMin[WindowIndex], Age);
		AgeMax[WindowIndex] = FMath::Max(AgeMax[WindowIndex], Age);
		if (Age <= FreshAge)
		{
			++NumFresh[WindowIndex];
			const float* ServerValue = ServerInputs.ValueByFrame.Find(Row.DataServerFrame);
			NumFreshWithAnotherValue += (ServerValue != nullptr && *ServerValue != Row.Value) ? 1 : 0;
			FirstFreshFrame = FirstFreshFrame == INDEX_NONE ? FrameAfterJoin : FirstFreshFrame;
		}
		else
		{
			LastStaleFrame = FrameAfterJoin;
		}
	}
	const int32 FirstObserverFromFrame = JoinServerFrame + 20;
	int32 ObserverAgeMin = MAX_int32;
	int32 ObserverAgeMax = MIN_int32;
	const TArray<FNetPhysPawnCallbackRow> ObserverRows = Host.GetPawnCallbackRows(Pawn, ObserverWorld);
	for (int32 RowIndex = 0; RowIndex < ObserverRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = ObserverRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FirstObserverFromFrame && (Row.Flags & 1) != 0 && (Row.Flags & 2) == 0)
		{
			ObserverAgeMin = FMath::Min(ObserverAgeMin, Row.ServerFrame - Row.DataServerFrame);
			ObserverAgeMax = FMath::Max(ObserverAgeMax, Row.ServerFrame - Row.DataServerFrame);
		}
	}

	LogValue(TEXT("ServerFrameAtJoin"), JoinServerFrame);
	LogValue(TEXT("ConnectEngineFrames"), ConnectFrames);
	LogValue(TEXT("PawnOnJoinerAfterEngineFrames"), PawnArrivedEngineFrame - JoinEngineFrame);
	LogValue(TEXT("OffsetAssignedWhenPawnArrived"), bOffsetAssignedWhenPawnArrived ? 1.0 : 0.0);
	LogValue(TEXT("OffsetAssignedFramesAfterPawnArrived"), OffsetAssignedAfterFrames);
	LogValue(TEXT("HistoryNewestAheadOfStepAtArrival"), NewestAheadAtArrival == MIN_int32 ? -100000 : NewestAheadAtArrival);
	LogValue(TEXT("HistoryNewestAheadOfStepAtAssignment"), NewestAheadAtAssignment == MIN_int32 ? -100000 : NewestAheadAtAssignment);
	LogValue(TEXT("HistoryNewestAheadOfStepMax"), NewestAheadMax == MIN_int32 ? -100000 : NewestAheadMax);
	LogValue(TEXT("HistoryNewestBackInStepAfterFrames"), NewestBackInStepAfterFrames);
	LogValue(TEXT("FirstFreshInputFrameAfterJoin"), FirstFreshFrame);
	LogValue(TEXT("LastStaleInputFrameAfterJoin"), LastStaleFrame);
	LogValue(TEXT("FreshInputsWithAnotherValue"), NumFreshWithAnotherValue);
	LogValue(TEXT("FirstObserverAgeMin"), ObserverAgeMin == MAX_int32 ? -1 : ObserverAgeMin);
	LogValue(TEXT("FirstObserverAgeMax"), ObserverAgeMax == MIN_int32 ? -1 : ObserverAgeMax);
	for (int32 WindowIndex = 0; WindowIndex < NumWindows; ++WindowIndex)
	{
		LogValue(*FString::Printf(TEXT("W%d.Inputs"), WindowIndex), NumInputs[WindowIndex]);
		LogValue(*FString::Printf(TEXT("W%d.Fresh"), WindowIndex), NumFresh[WindowIndex]);
		LogValue(*FString::Printf(TEXT("W%d.Altered"), WindowIndex), NumAltered[WindowIndex]);
		LogValue(*FString::Printf(TEXT("W%d.AgeMin"), WindowIndex), AgeMin[WindowIndex] == MAX_int32 ? -1 : AgeMin[WindowIndex]);
		LogValue(*FString::Printf(TEXT("W%d.AgeMax"), WindowIndex), AgeMax[WindowIndex] == MIN_int32 ? -1 : AgeMax[WindowIndex]);
	}
	/** These cases report; the one check is that the scene ran. */
	Check(*FString::Printf(TEXT("%s.Script"), *CaseId), bHasPawn && JoinServerFrame >= ServerFrameAtJoin && NumForwardInputs >= 300,
		FString::Printf(TEXT("the joiner connected to a server at frame %d (asked for %d), has the pawn (%d) and applied %d inputs in forward steps in the %d frames after; expected the pawn and at least 300 inputs"), JoinServerFrame, ServerFrameAtJoin, bHasPawn ? 1 : 0, NumForwardInputs, NumFramesAfterJoin));
	RecorderHash.Add(JoinServerFrame);
	RecorderHash.Add(FirstFreshFrame);
	RecorderHash.Add(LastStaleFrame);
	RecorderHash.Add(NumForwardInputs);
}

void FNetPhysFlowTransportSnapshotSpec::RunOwnerChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	if (!SetUpSnapshot(Context, /*bInputRelay*/ false, /*bReplicateMovement*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 30, Log);

	/** The observer becomes the owner: the snapshot holds back a component's inputs from its owner's connection, so that has to follow. */
	Host.PossessPawn(Pawn, ObserverClient);
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Possess"), bControlled, TEXT("the new owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}
	Fixture.TickFrames(12);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FTransportLog AfterLog;
	TickWithUniqueInput(Fixture, Pawn, ObserverWorld, 50, AfterLog);

	const FAppliedInputs OldOwnerApplied = CompareApplied(Pawn, OwnerWorld, AfterLog.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs), FromFrame + 12);
	const int32 NewOwnerForwardInputs = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, Fixture.GetUpcomingServerFrame(ObserverWorld) - 20);
	const FNetPhysInputComparison ServerApplied = CompareLastInputs(Fixture, Pawn, ObserverWorld, 20);
	const bool bStillIn = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;
	LogValue(TEXT("OldOwnerInputsAppliedAsServerHeld"), OldOwnerApplied.NumEqual);
	/** Measured 35; the floor is that over 1.5. */
	const int32 MinApplied = 23;
	Check(TEXT("TRN-07f.1"), bStillIn && OldOwnerApplied.NumEqual >= MinApplied && OldOwnerApplied.NumOther == 0 && NewOwnerForwardInputs == 0 && ServerApplied.NumEqual == 20,
		FString::Printf(TEXT("after the owner changed, still in the snapshot (%d): the old owner applied %d inputs as received with the value the server held and %d with another, expected at least %d and no other; the new owner applied %d inputs in its last 20 forward steps, expected none; on the server's last 20 frames %s"),
			bStillIn ? 1 : 0, OldOwnerApplied.NumEqual, OldOwnerApplied.NumOther, MinApplied, NewOwnerForwardInputs, *DescribeInputs(ServerApplied)));
	RecorderHash.Add(OldOwnerApplied.NumEqual);
	RecorderHash.Add(OldOwnerApplied.NumOther);
	NpcRows::AddToHash(RecorderHash, ServerApplied);
}

void FNetPhysFlowTransportSnapshotSpec::RunInputRelay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransportSnapshot;

	/** The same run twice: the snapshot alone, then with the relay of new remote inputs right after the server received them. */
	FAppliedInputs Applied[2];
	int32 MissingFrames[2] = { 0, 0 };
	for (int32 RunIndex = 0; RunIndex < 2; ++RunIndex)
	{
		if (!SetUpSnapshot(Context, /*bInputRelay*/ RunIndex == 1, /*bReplicateMovement*/ false))
		{
			return;
		}
		FNetPhysPawnParams Params;
		Params.OwnerClient = OwnerClient;
		FTransportLog Log;
		const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
		if (!Pawn.IsValid())
		{
			return;
		}
		const int32 FromFrame = Fixture.GetUpcomingServerFrame(ObserverWorld) + 12;
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 60, Log);
		Applied[RunIndex] = CompareApplied(Pawn, ObserverWorld, Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyRemoteInputs), FromFrame);
		MissingFrames[RunIndex] = CountFramesWithoutExactlyOne(Fixture.GetHost().GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, FromFrame, Fixture.GetUpcomingServerFrame(ObserverWorld) - 1);
		if (!Check(TEXT("Setup.Joined"), Fixture.GetHost().GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot, TEXT("the server's component is in the snapshot")))
		{
			return;
		}
	}
	LogValue(TEXT("AgeMinWithoutRelay"), Applied[0].MinAge);
	LogValue(TEXT("AgeMaxWithoutRelay"), Applied[0].MaxAge);
	LogValue(TEXT("AgeMinWithRelay"), Applied[1].MinAge);
	LogValue(TEXT("AgeMaxWithRelay"), Applied[1].MaxAge);
	LogValue(TEXT("AppliedWithoutRelay"), Applied[0].NumEqual);
	LogValue(TEXT("AppliedWithRelay"), Applied[1].NumEqual);
	/** Measured 34 with and without the relay; the floor is that over 1.5. */
	const int32 MinApplied = 22;
	Check(TEXT("TRN-08.1"), Applied[1].NumEqual >= MinApplied && Applied[1].NumOther == 0 && Applied[0].NumOther == 0 && MissingFrames[1] <= MissingFrames[0],
		FString::Printf(TEXT("with the relay the observer applied %d inputs as received with the value the server held for their frame and %d with another (without it %d and %d), and %d of its frames have no single applied input (without it %d); expected at least %d, no other, and no more frames without one"),
			Applied[1].NumEqual, Applied[1].NumOther, Applied[0].NumEqual, Applied[0].NumOther, MissingFrames[1], MissingFrames[0], MinApplied));
	Check(TEXT("TRN-08.2"), Applied[1].MinAge <= Applied[0].MinAge - 1 && Applied[1].MaxAge <= Applied[0].MaxAge,
		FString::Printf(TEXT("the input the observer applies is stamped %d to %d frames behind its step with the relay and %d to %d without; expected the relay to bring the freshest one at least one frame earlier and the oldest no later"), Applied[1].MinAge, Applied[1].MaxAge, Applied[0].MinAge, Applied[0].MaxAge));
	RecorderHash.Add(Applied[0].NumEqual);
	RecorderHash.Add(Applied[1].NumEqual);
	RecorderHash.Add(Applied[0].MinAge);
	RecorderHash.Add(Applied[1].MinAge);
	RecorderHash.Add(Applied[1].MaxAge);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
