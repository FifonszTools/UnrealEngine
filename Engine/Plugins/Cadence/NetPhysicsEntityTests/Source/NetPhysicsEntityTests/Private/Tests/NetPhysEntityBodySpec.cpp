// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: what only a Scene Graph body has, starting with a dynamic box whose movement the physics replication component carries. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityBodySpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunDynamicBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunBodyAtRest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunClientWorldGuard(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bDynamicAtSpawn);
	void RunSleepPolicy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Sets the fixture up on the Entity host with a floor and one box resting on it, replicated and synced. An invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpRestingBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bDynamicAtSpawn);
	UE::NetPhysics::Tests::FNetPhysEntityHost& GetEntityHost();
	/** The newest state row of the body in one world; false when the world has none. */
	bool GetLatestState(int32 WorldIndex, int32 BodyIndex, UE::NetPhysics::Tests::FNetPhysStateRow& OutRow) const;
	/** Checks that the body's sleep type is the same on the server and on every client, and logs them under Step. */
	bool CheckOneSleepPolicy(const TCHAR* Id, int32 BodyIndex, const TCHAR* Step);
	/** Logs every resimulation of one client since FromResim: where it started and how far the body then was from the server's. */
	void LogResims(int32 ClientIndex, int32 BodyIndex, int32 FromResim);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityBodySpec)

void FNetPhysEntityBodySpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-01 A box entity made dynamic on the server, perturbed on the client"), [this, Context]()
		{
			RunDynamicBox(Context);
		});

		Case(TEXT("ENT-10 A body at rest"), [this, Context]()
		{
			RunBodyAtRest(Context);
		});

		Case(TEXT("ENT-27 Guard: the client world of the fixture, body made dynamic later"), [this, Context]()
		{
			RunClientWorldGuard(Context, /*bDynamicAtSpawn*/ false);
		});

		Case(TEXT("ENT-27b Guard: the client world of the fixture, body dynamic from its spawn"), [this, Context]()
		{
			RunClientWorldGuard(Context, /*bDynamicAtSpawn*/ true);
		});

		Case(TEXT("ENT-28 Sleep policy after property writes"), [this, Context]()
		{
			RunSleepPolicy(Context);
		});
	});
}

UE::NetPhysics::Tests::FNetPhysEntityHost& FNetPhysEntityBodySpec::GetEntityHost()
{
	return static_cast<UE::NetPhysics::Tests::FNetPhysEntityHost&>(Fixture.GetHost());
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysEntityBodySpec::SetUpRestingBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bDynamicAtSpawn)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Host = GetEntityHostName();
	if (!Fixture.SetUp(*this, Options))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	GetEntityHost().SetMakeDynamicAtSpawn(bDynamicAtSpawn);
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	/** The box may sleep: it has the sleep policy the engine gives a dynamic entity, which these cases are about. */
	BodyParams.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated(240))
	{
		return FNetPhysBodyId();
	}
	return Body;
}

bool FNetPhysEntityBodySpec::GetLatestState(int32 WorldIndex, int32 BodyIndex, UE::NetPhysics::Tests::FNetPhysStateRow& OutRow) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestFrame = Recorder.GetLatestServerFrame(WorldIndex, BodyIndex);
	return LatestFrame != INDEX_NONE && Recorder.FindState(WorldIndex, BodyIndex, LatestFrame, ENetPhysPass::Last, OutRow);
}

bool FNetPhysEntityBodySpec::CheckOneSleepPolicy(const TCHAR* Id, int32 BodyIndex, const TCHAR* Step)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysStateRow ServerRow;
	bool bHasRows = GetLatestState(FNetPhysFixture::ServerWorldIndex, BodyIndex, ServerRow);
	bool bSamePolicy = true;
	int32 NumClientsNeverSleep = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		FNetPhysStateRow ClientRow;
		bHasRows &= GetLatestState(FNetPhysFixture::GetClientWorldIndex(ClientIndex), BodyIndex, ClientRow);
		bSamePolicy &= ClientRow.bNeverSleep == ServerRow.bNeverSleep;
		NumClientsNeverSleep += ClientRow.bNeverSleep ? 1 : 0;
	}
	UE_LOGF(LogNetPhysicsTests, Display, "SleepPolicy Path=%ls Step=%ls ServerNeverSleep=%d ClientsNeverSleep=%d Clients=%d", *GetTestFullName(), Step, ServerRow.bNeverSleep ? 1 : 0, NumClientsNeverSleep, Fixture.NumClients());
	RecorderHash.Add(ServerRow.bNeverSleep ? 1 : 0);
	RecorderHash.Add(NumClientsNeverSleep);
	return Check(Id, bHasRows && bSamePolicy, FString::Printf(TEXT("%s: the body's sleep type is never-sleep on the server: %d, and on %d of %d clients; one policy on every machine expected"), Step, ServerRow.bNeverSleep ? 1 : 0, NumClientsNeverSleep, Fixture.NumClients()));
}

void FNetPhysEntityBodySpec::LogResims(int32 ClientIndex, int32 BodyIndex, int32 FromResim)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	for (int32 ResimIndex = FromResim; ResimIndex < Recorder.NumResims(ClientWorld); ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(ClientWorld, ResimIndex);
		FNetPhysStateRow ClientRow;
		FNetPhysStateRow ServerRow;
		const bool bHasRows = Recorder.FindState(ClientWorld, BodyIndex, Resim.StartServerFrame, ENetPhysPass::First, ClientRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, BodyIndex, Resim.StartServerFrame, ENetPhysPass::Last, ServerRow);
		UE_LOGF(LogNetPhysicsTests, Display, "Resim Client=%d Index=%d StartServerFrame=%d Steps=%d Rows=%d PositionErrorCm=%.4f VelocityError=%.4f ClientSleeping=%d ServerSleeping=%d",
			ClientIndex, ResimIndex, Resim.StartServerFrame, Resim.NumSteps, bHasRows ? 1 : 0, FVector::Dist(ClientRow.Position, ServerRow.Position), FVector::Dist(ClientRow.LinearVelocity, ServerRow.LinearVelocity),
			ClientRow.bSleeping ? 1 : 0, ServerRow.bSleeping ? 1 : 0);
	}
}

void FNetPhysEntityBodySpec::RunDynamicBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Body = SetUpRestingBox(Context, /*bDynamicAtSpawn*/ false);
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

	bool bBridgedOnEveryClient = Fixture.NumClients() > 0;
	bool bStampedOnEveryClient = Fixture.NumClients() > 0;
	const int32 ServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysReceivedMovement LastMovement;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		bBridgedOnEveryClient &= GetEntityHost().IsReplicationComponentBridged(Body, ClientIndex);
		const bool bHasMovement = Host.GetReceivedMovement(Body, ClientIndex, LastMovement);
		/** What a client holds was stamped on the server at most the lag and a few frames ago. */
		bStampedOnEveryClient &= bHasMovement && LastMovement.ServerFrame > ServerFrame - 12 && LastMovement.ServerFrame <= ServerFrame;
	}
	Check(TEXT("ENT-01.1"), bBridgedOnEveryClient, TEXT("every client entity has a physics replication component that the replication bridge maps to the server's, with no test code adding it"));
	Check(TEXT("ENT-01.2"), bStampedOnEveryClient, FString::Printf(TEXT("every client holds a movement state stamped with a recent server frame (last client: frame %d, server at %d)"), LastMovement.ServerFrame, ServerFrame));

	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	LogValue(TEXT("OwnerResimsBeforeDisplace"), NumOwnerResimsBefore);
	LogValue(TEXT("ObserverResimsBeforeDisplace"), NumObserverResimsBefore);

	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	LogValue(TEXT("OwnerResimsAfterDisplace"), NumOwnerResims);
	LogValue(TEXT("ObserverResimsAfterDisplace"), Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore);

	/** The owner's own body is back on the server's by the frame the correction reached it: the lag both ways and a few frames after the displaced frame. */
	const int32 AgreeFromFrame = DisplaceFrame + 20;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, AgreeFromFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("OwnerErrorAfterCorrectionCm"), ErrorCm);
	LogValue(TEXT("FramesCompared"), NumFramesCompared);
	Check(TEXT("ENT-01.3"), NumOwnerResims >= 1 && NumFramesCompared > 0 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the owner resimulated %d times after its body was moved 50 cm (at least once expected) and from server frame %d on is at most %.3f cm from the server at the same server frame over %d frames; tolerance %.1f cm"), NumOwnerResims, AgreeFromFrame, ErrorCm, NumFramesCompared, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysEntityBodySpec::RunBodyAtRest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Body = SetUpRestingBox(Context, /*bDynamicAtSpawn*/ false);
	if (!Body.IsValid())
	{
		return;
	}
	/** Three seconds for the box to settle on the floor, then five seconds judged. */
	Fixture.TickPhysicsFrames(90);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.TickPhysicsFrames(150);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;

	/** Frames of the judged span on which a client's body sleeps while the server's does not, or the other way round. */
	int32 NumFrames = 0;
	int32 NumOwnerSleepMismatches = 0;
	int32 NumObserverSleepMismatches = 0;
	int32 NumServerSleeping = 0;
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		FNetPhysStateRow ObserverRow;
		if (!Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, Frame, ENetPhysPass::Last, ServerRow) || !Recorder.FindState(OwnerWorld, Body.Index, Frame, ENetPhysPass::First, OwnerRow)
			|| !Recorder.FindState(ObserverWorld, Body.Index, Frame, ENetPhysPass::First, ObserverRow))
		{
			continue;
		}
		++NumFrames;
		NumServerSleeping += ServerRow.bSleeping ? 1 : 0;
		NumOwnerSleepMismatches += OwnerRow.bSleeping != ServerRow.bSleeping ? 1 : 0;
		NumObserverSleepMismatches += ObserverRow.bSleeping != ServerRow.bSleeping ? 1 : 0;
	}
	LogValue(TEXT("FramesJudged"), NumFrames);
	LogValue(TEXT("ServerFramesAsleep"), NumServerSleeping);
	LogValue(TEXT("OwnerSleepMismatchFrames"), NumOwnerSleepMismatches);
	LogValue(TEXT("ObserverSleepMismatchFrames"), NumObserverSleepMismatches);
	Check(TEXT("ENT-10.1"), NumFrames >= 100 && NumOwnerSleepMismatches == 0 && NumObserverSleepMismatches == 0,
		FString::Printf(TEXT("a box at rest for %d frames: the owner's body is in another sleep state than the server's on %d frames and the observer's on %d (the server's sleeps on %d); the same sleep state on every machine expected"), NumFrames, NumOwnerSleepMismatches, NumObserverSleepMismatches, NumServerSleeping));

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerResimsAtRest"), NumOwnerResims);
	LogValue(TEXT("ObserverResimsAtRest"), NumObserverResims);
	LogResims(OwnerClient, Body.Index, FMath::Max(Recorder.NumResims(OwnerWorld) - 3, 0));
	Check(TEXT("ENT-10.2"), NumOwnerResims == 0 && NumObserverResims == 0, FString::Printf(TEXT("a box at rest for 5 s made the owner resimulate %d times and the observer %d times; none expected"), NumOwnerResims, NumObserverResims));

	Recorder.AddRowsToHash(RecorderHash, FromFrame);
}

void FNetPhysEntityBodySpec::RunClientWorldGuard(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bDynamicAtSpawn)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Body = SetUpRestingBox(Context, bDynamicAtSpawn);
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Over four seconds: is what the client holds ever a state the client world wrote itself (it would carry a frame the server has not reached)? */
	int32 NumFramesWithMovement = 0;
	int32 NumFramesStampedAheadOfServer = 0;
	bool bBridgedThroughout = true;
	for (int32 Frame = 0; Frame < 120; ++Frame)
	{
		Fixture.TickFrames(1);
		const int32 ServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			FNetPhysReceivedMovement Movement;
			if (Host.GetReceivedMovement(Body, ClientIndex, Movement))
			{
				++NumFramesWithMovement;
				NumFramesStampedAheadOfServer += Movement.ServerFrame > ServerFrame ? 1 : 0;
			}
			bBridgedThroughout &= GetEntityHost().IsReplicationComponentBridged(Body, ClientIndex);
		}
	}
	LogValue(TEXT("ClientFramesWithMovement"), NumFramesWithMovement);
	LogValue(TEXT("ClientFramesStampedAheadOfServer"), NumFramesStampedAheadOfServer);
	Check(TEXT("ENT-27.1"), bBridgedThroughout, TEXT("on every client and every frame the entity's physics replication component is the one the replication bridge maps to the server's: none was created by the client world itself"));
	Check(TEXT("ENT-27.2"), NumFramesWithMovement >= 200 && NumFramesStampedAheadOfServer == 0,
		FString::Printf(TEXT("the replicated movement a client holds carried a frame the server had not reached on %d of %d samples; only replication writes it on a client"), NumFramesStampedAheadOfServer, NumFramesWithMovement));

	/** No machine writes a sleep type of its own for a dynamic entity, so the particle keeps the sleep type of its material in every world. */
	int32 NumClientsNeverSleep = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		FNetPhysStateRow ClientRow;
		NumClientsNeverSleep += (GetLatestState(FNetPhysFixture::GetClientWorldIndex(ClientIndex), Body.Index, ClientRow) && ClientRow.bNeverSleep) ? 1 : 0;
	}
	FNetPhysStateRow ServerRow;
	GetLatestState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerRow);
	LogValue(TEXT("ServerNeverSleep"), ServerRow.bNeverSleep ? 1.0 : 0.0);
	LogValue(TEXT("ClientsNeverSleep"), NumClientsNeverSleep);
	Check(TEXT("ENT-27.3"), NumClientsNeverSleep == 0 && !ServerRow.bNeverSleep, FString::Printf(TEXT("the body's particle is never-sleep on the server: %d, and on %d of %d client worlds; none expected: a dynamic entity keeps the sleep type of its material on every machine"), ServerRow.bNeverSleep ? 1 : 0, NumClientsNeverSleep, Fixture.NumClients()));

	RecorderHash.Add(NumFramesStampedAheadOfServer);
	RecorderHash.Add(NumClientsNeverSleep);
	RecorderHash.Add(ServerRow.bNeverSleep ? 1 : 0);
}

void FNetPhysEntityBodySpec::RunSleepPolicy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Body = SetUpRestingBox(Context, /*bDynamicAtSpawn*/ false);
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	Fixture.TickPhysicsFrames(30);
	CheckOneSleepPolicy(TEXT("ENT-28.1"), Body.Index, TEXT("after the body was made dynamic"));

	GetEntityHost().SetServerBodyGravity(Body, false);
	GetEntityHost().SetServerBodyGravity(Body, true);
	Fixture.TickPhysicsFrames(30);
	CheckOneSleepPolicy(TEXT("ENT-28.2"), Body.Index, TEXT("after gravity was turned off and on on the server"));

	GetEntityHost().SetServerBodyCCD(Body, true);
	Fixture.TickPhysicsFrames(30);
	CheckOneSleepPolicy(TEXT("ENT-28.3"), Body.Index, TEXT("after continuous collision detection was turned on on the server"));

	Host.SetBodySimulatePhysics(Body, ServerWorld, false);
	Fixture.TickPhysicsFrames(30);
	Host.SetBodySimulatePhysics(Body, ServerWorld, true);
	Fixture.TickPhysicsFrames(60);
	CheckOneSleepPolicy(TEXT("ENT-28.4"), Body.Index, TEXT("after dynamic was turned off and on on the server"));

	Host.SetBodyCollisionEnabled(Body, ServerWorld, false);
	Fixture.TickPhysicsFrames(10);
	Host.SetBodyCollisionEnabled(Body, ServerWorld, true);
	Fixture.TickPhysicsFrames(60);
	CheckOneSleepPolicy(TEXT("ENT-28.5"), Body.Index, TEXT("after collision was turned off and on on the server"));

	/** At rest at the end, every machine has the body in the same sleep state. */
	Fixture.TickPhysicsFrames(90);
	FNetPhysStateRow ServerRow;
	FNetPhysStateRow OwnerRow;
	const bool bHasRows = GetLatestState(ServerWorld, Body.Index, ServerRow) && GetLatestState(FNetPhysFixture::GetClientWorldIndex(OwnerClient), Body.Index, OwnerRow);
	Check(TEXT("ENT-28.6"), bHasRows && ServerRow.bSleeping == OwnerRow.bSleeping, FString::Printf(TEXT("at rest at the end the body sleeps on the server: %d, on the owner: %d; the same state expected"), ServerRow.bSleeping ? 1 : 0, OwnerRow.bSleeping ? 1 : 0));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
