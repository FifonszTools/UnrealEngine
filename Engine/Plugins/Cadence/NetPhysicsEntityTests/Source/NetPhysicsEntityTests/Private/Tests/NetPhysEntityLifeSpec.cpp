// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: the life of an entity body under replication: dynamic and kinematic flips, a recreated particle, leaving and entering the scene, and a client that joins late. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityLifeSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What one client did about a body moved 50 cm in its world alone. */
	struct FCorrection
	{
		int32 NumResims = 0;
		double ErrorCm = 0.0;
	};

	/** Sets up one body drifting at Velocity; invalid when the set-up failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpDriftingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FVector& Velocity);
	/** Moves the body 50 cm on one client and ticks NumFrames. */
	FCorrection DisplaceAndMeasure(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex, int32 NumFrames);
	/** Checks that a displaced body was corrected by a resimulation and is back on the server's. */
	bool CheckCorrected(const TCHAR* Id, const TCHAR* What, const FCorrection& Correction);

	void RunDynamicKinematicFlips(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunParticleRecreated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunShapeCollisionToggled(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunSceneLeaveAndEnter(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeSleepPolicy);
	void RunLateJoin(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bMoving);
	void RunJoinerSpawnPose(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeEntityPose);
	void RunOnceDynamicBodyAndJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeHeldState);
	void RunAnnouncementsAfterRecreate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityLifeSpec)

void FNetPhysEntityLifeSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-05 Dynamic to kinematic and back, repeatedly"), [this, Context]()
		{
			RunDynamicKinematicFlips(Context);
		});

		Case(TEXT("ENT-08a The particle recreated while dynamic"), [this, Context]()
		{
			RunParticleRecreated(Context);
		});

		Case(TEXT("ENT-08b The per-shape collision toggled while dynamic"), [this, Context]()
		{
			RunShapeCollisionToggled(Context);
		});

		Case(TEXT("ENT-25a An entity removed from the scene and added again"), [this, Context]()
		{
			RunSceneLeaveAndEnter(Context, /*bJudgeSleepPolicy*/ false);
		});

		Case(TEXT("ENT-25b The sleep policy after an entity was removed from the scene and added again"), [this, Context]()
		{
			RunSceneLeaveAndEnter(Context, /*bJudgeSleepPolicy*/ true);
		});

		Case(TEXT("ENT-21a Late join with a moving dynamic entity"), [this, Context]()
		{
			RunLateJoin(Context, TEXT("ENT-21a"), /*bMoving*/ true);
		});

		Case(TEXT("ENT-21b Late join with a dynamic entity at rest"), [this, Context]()
		{
			RunLateJoin(Context, TEXT("ENT-21b"), /*bMoving*/ false);
		});

		Case(TEXT("ENT-37a The pose of a dynamic body when a joining client first simulates it"), [this, Context]()
		{
			RunJoinerSpawnPose(Context, /*bJudgeEntityPose*/ false);
		});

		Case(TEXT("ENT-37b The pose a joining client spawns a dynamic entity at"), [this, Context]()
		{
			RunJoinerSpawnPose(Context, /*bJudgeEntityPose*/ true);
		});

		Case(TEXT("ENT-31a A once-dynamic kinematic body moved by its transform, then a client joins.ByBehaviour"), [this, Context]()
		{
			RunOnceDynamicBodyAndJoiner(Context, /*bJudgeHeldState*/ false);
		});

		Case(TEXT("ENT-31b The physics state a joining client holds of a once-dynamic kinematic body"), [this, Context]()
		{
			RunOnceDynamicBodyAndJoiner(Context, /*bJudgeHeldState*/ true);
		});

		Case(TEXT("ENT-33 The simulation announcements after the particle was recreated"), [this, Context]()
		{
			RunAnnouncementsAfterRecreate(Context);
		});
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysEntityLifeSpec::SetUpDriftingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FVector& Velocity)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return FNetPhysBodyId();
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), Velocity));
	if (!TickUntilReady(Fixture, 45))
	{
		return FNetPhysBodyId();
	}
	return Body;
}

FNetPhysEntityLifeSpec::FCorrection FNetPhysEntityLifeSpec::DisplaceAndMeasure(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(ClientWorld);
	Fixture.DisplaceOnClient(Body, ClientIndex, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFrames);
	FCorrection Correction;
	Correction.NumResims = Recorder.NumResims(ClientWorld) - NumResimsBefore;
	Correction.ErrorCm = MeasureErrorNow(Fixture, Body, ClientWorld);
	return Correction;
}

bool FNetPhysEntityLifeSpec::CheckCorrected(const TCHAR* Id, const TCHAR* What, const FCorrection& Correction)
{
	return Check(Id, Correction.NumResims >= 1 && Correction.ErrorCm <= ToleranceCm, FString::Printf(TEXT("%s: a %.0f cm displacement on a client was followed by %d resimulations (at least one expected) and ended %.3f cm from the server; tolerance %.1f cm"), What, DisplacementCm, Correction.NumResims, Correction.ErrorCm, ToleranceCm));
}

void FNetPhysEntityLifeSpec::RunDynamicKinematicFlips(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	static constexpr int32 NumFlips = 3;
	int32 NumKinematicResims = 0;
	int32 NumClientsNotKinematic = 0;
	int32 NumClientsNotDynamic = 0;
	double MaxKinematicErrorCm = 0.0;
	double MaxOwnerStepCm = 0.0;
	double MaxDynamicErrorCm = 0.0;
	int32 MaxResimsPerHandover = 0;
	for (int32 FlipIndex = 0; FlipIndex < NumFlips; ++FlipIndex)
	{
		/** To kinematic: the owner's entity may not jump by more than a few frames of its drift as the transform takes over. */
		FVector LastOwnerLocation = EntityHost.GetBodyGlobalTransform(Body, OwnerWorld).GetLocation();
		Host.SetBodySimulatePhysics(Body, ServerWorld, false);
		for (int32 Frame = 0; Frame < 20; ++Frame)
		{
			Fixture.TickFrames(1);
			const FVector OwnerLocation = EntityHost.GetBodyGlobalTransform(Body, OwnerWorld).GetLocation();
			MaxOwnerStepCm = FMath::Max(MaxOwnerStepCm, FVector::Dist(OwnerLocation, LastOwnerLocation));
			LastOwnerLocation = OwnerLocation;
		}
		/** While kinematic the server moves the entity by its transform: the clients follow the transform, and no state of the dynamic spell pulls them back. */
		const int32 NumResimsBeforeMove = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
		const FVector ServerLocation = EntityHost.GetBodyGlobalTransform(Body, ServerWorld).GetLocation() + FVector(100.0, 0.0, 0.0);
		EntityHost.TeleportBodyBy(Body, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, ServerLocation, FQuat::Identity);
		Fixture.TickPhysicsFrames(20);
		NumKinematicResims += Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBeforeMove;
		for (int32 ClientWorld = OwnerWorld; ClientWorld <= ObserverWorld; ++ClientWorld)
		{
			FNetPhysStateRow ClientRow;
			NumClientsNotKinematic += (GetLatestState(Fixture, ClientWorld, Body, ClientRow) && ClientRow.bKinematic) ? 0 : 1;
			MaxKinematicErrorCm = FMath::Max(MaxKinematicErrorCm, FVector::Dist(EntityHost.GetBodyGlobalTransform(Body, ClientWorld).GetLocation(), ServerLocation));
		}

		/** Back to dynamic, drifting again from a velocity only the server is given. */
		const int32 NumResimsBeforeDynamic[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
		Host.SetBodySimulatePhysics(Body, ServerWorld, true);
		Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(0.0, 30.0, 0.0));
		Fixture.TickPhysicsFrames(30);
		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			FNetPhysStateRow ClientRow;
			NumClientsNotDynamic += (GetLatestState(Fixture, ClientWorld, Body, ClientRow) && !ClientRow.bKinematic) ? 0 : 1;
			MaxDynamicErrorCm = FMath::Max(MaxDynamicErrorCm, MeasureErrorNow(Fixture, Body, ClientWorld));
			MaxResimsPerHandover = FMath::Max(MaxResimsPerHandover, Recorder.NumResims(ClientWorld) - NumResimsBeforeDynamic[ClientIndex]);
		}
	}
	LogValue(TEXT("MaxOwnerStepCm"), MaxOwnerStepCm);
	LogValue(TEXT("KinematicResims"), NumKinematicResims);
	LogValue(TEXT("MaxKinematicErrorCm"), MaxKinematicErrorCm);
	LogValue(TEXT("MaxDynamicErrorCm"), MaxDynamicErrorCm);
	LogValue(TEXT("MaxResimsPerHandover"), MaxResimsPerHandover);
	/** A body drifting at 30 cm/s moves 1 cm a frame; the handover may cost the frames the client runs ahead, 7 at this lag, and the lag itself: 10.0 cm in the first clean run. */
	Check(TEXT("ENT-05.1"), MaxOwnerStepCm <= 12.0, FString::Printf(TEXT("over %d flips to kinematic the owner's entity moved at most %.3f cm from one frame to the next; 12 cm allowed: no pop as the transform takes over"), NumFlips, MaxOwnerStepCm));
	Check(TEXT("ENT-05.2"), NumClientsNotKinematic == 0 && MaxKinematicErrorCm <= ToleranceCm && NumKinematicResims == 0,
		FString::Printf(TEXT("while kinematic and moved 100 cm by its transform on the server: %d client bodies were not kinematic, the client entities ended at most %.3f cm from the server's place (tolerance %.1f cm), and the clients resimulated %d times; none expected, no physics state of the dynamic spell is left to act on"), NumClientsNotKinematic, MaxKinematicErrorCm, ToleranceCm, NumKinematicResims));
	/** Each client learns of the flip some frames after the server made it, and of the velocity the server alone was given: 1 resimulation in the first clean run, times 1.5. */
	Check(TEXT("ENT-05.3"), NumClientsNotDynamic == 0 && MaxDynamicErrorCm <= ToleranceCm && MaxResimsPerHandover <= 2,
		FString::Printf(TEXT("30 frames after each flip back to dynamic: %d client bodies were not dynamic, the client bodies were at most %.3f cm from the server's (tolerance %.1f cm), and a client resimulated at most %d times for one handover; 2 allowed"), NumClientsNotDynamic, MaxDynamicErrorCm, ToleranceCm, MaxResimsPerHandover));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityLifeSpec::RunParticleRecreated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const Chaos::FConstPhysicsObjectHandle ObjectsBefore[3] = { Host.GetPhysicsObject(Body, ServerWorld), Host.GetPhysicsObject(Body, OwnerWorld), Host.GetPhysicsObject(Body, ObserverWorld) };

	/** Neither collidable nor queryable: the mesh has no physics body, on the server and, as the flags replicate, on the clients. */
	const int32 NumResimsAtRecreate[2] = { Fixture.GetRecorder().NumResims(OwnerWorld), Fixture.GetRecorder().NumResims(ObserverWorld) };
	const int32 RecreateEngineFrame = Fixture.GetEngineFrame();
	const int32 RecreateServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	EntityHost.SetServerMeshCollision(Body, false, false);
	Fixture.TickPhysicsFrames(10);
	const bool bGoneEverywhere = Host.GetPhysicsObject(Body, ServerWorld) == nullptr && Host.GetPhysicsObject(Body, OwnerWorld) == nullptr && Host.GetPhysicsObject(Body, ObserverWorld) == nullptr;
	FNetPhysReceivedMovement GatheredWithoutBody;
	EntityHost.GetGatheredMovement(Body, GatheredWithoutBody);
	LogValue(TEXT("GatheredServerFrameWithoutBody"), GatheredWithoutBody.ServerFrame);
	EntityHost.SetServerMeshCollision(Body, true, true);
	const bool bBackEverywhere = Fixture.TickUntil([this, Body]() { return Fixture.GetHost().GetPhysicsObject(Body, ServerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, OwnerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, ObserverWorld) != nullptr; }, 60);
	if (!Check(TEXT("ENT-08a.1"), bGoneEverywhere && bBackEverywhere, FString::Printf(TEXT("with collidable and queryable off the body had no physics object on any machine: %d; with both on again it had one on every machine within 60 frames: %d"), bGoneEverywhere ? 1 : 0, bBackEverywhere ? 1 : 0)))
	{
		return;
	}
	/** The new body starts at rest; the server gives it its drift again. */
	LogValue(TEXT("EngineFramesUntilBack"), Fixture.GetEngineFrame() - RecreateEngineFrame);
	Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(0.0, 30.0, 0.0));
	Fixture.TickPhysicsFrames(30);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	LogValue(TEXT("OwnerResimsOverRecreate"), Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsAtRecreate[0]);
	LogValue(TEXT("ObserverResimsOverRecreate"), Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsAtRecreate[1]);
	/** How far the owner's new body, as it first simulated each frame, was from the server's between the recreate and now. */
	int32 NumFramesAfterRecreate = 0;
	const double MaxErrorAfterRecreateCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, RecreateServerFrame, BaseServerFrame - 1, ENetPhysPass::First, NumFramesAfterRecreate);
	LogValue(TEXT("FramesComparedAfterRecreate"), NumFramesAfterRecreate);
	LogValue(TEXT("MaxFirstPassErrorAfterRecreateCm"), MaxErrorAfterRecreateCm);
	const double SettledErrorCm = FMath::Max(MeasureErrorNow(Fixture, Body, OwnerWorld), MeasureErrorNow(Fixture, Body, ObserverWorld));
	LogValue(TEXT("SettledErrorCm"), SettledErrorCm);
	Check(TEXT("ENT-08a.2"), SettledErrorCm <= ToleranceCm, FString::Printf(TEXT("30 frames after the body was recreated and given a velocity on the server the client bodies are at most %.3f cm from the server's; tolerance %.1f cm: the server gathers the new body and the clients' targets reach theirs"), SettledErrorCm, ToleranceCm));
	const FCorrection Correction = DisplaceAndMeasure(Body, OwnerClient, 45);
	LogValue(TEXT("Resims"), Correction.NumResims);
	LogValue(TEXT("OwnerErrorCm"), Correction.ErrorCm);
	CheckCorrected(TEXT("ENT-08a.3"), TEXT("after the particle was recreated"), Correction);
	/** Characterization: whether the recreated body is another physics object than the one before. */
	const int32 NumObjectsChanged = (Host.GetPhysicsObject(Body, ServerWorld) != ObjectsBefore[0] ? 1 : 0) + (Host.GetPhysicsObject(Body, OwnerWorld) != ObjectsBefore[1] ? 1 : 0) + (Host.GetPhysicsObject(Body, ObserverWorld) != ObjectsBefore[2] ? 1 : 0);
	LogValue(TEXT("PhysicsObjectsChanged"), NumObjectsChanged);
	/** The body's client rows around the recreate do not repeat from run to run, so they stay out of the hash; the server's do. */
	const int32 PingDependentBodies[] = { Body.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
	RecorderHash.Add(Correction.NumResims);
}

void FNetPhysEntityLifeSpec::RunShapeCollisionToggled(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const Chaos::FConstPhysicsObjectHandle ObjectsBefore[3] = { Host.GetPhysicsObject(Body, ServerWorld), Host.GetPhysicsObject(Body, OwnerWorld), Host.GetPhysicsObject(Body, ObserverWorld) };
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	EntityHost.SetServerPartCollidable(Body, false);
	Fixture.TickPhysicsFrames(10);
	EntityHost.SetServerPartCollidable(Body, true);
	Fixture.TickPhysicsFrames(10);
	const bool bSameObjects = Host.GetPhysicsObject(Body, ServerWorld) == ObjectsBefore[0] && Host.GetPhysicsObject(Body, OwnerWorld) == ObjectsBefore[1] && Host.GetPhysicsObject(Body, ObserverWorld) == ObjectsBefore[2];
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	const double ErrorCm = FMath::Max(MeasureErrorNow(Fixture, Body, OwnerWorld), MeasureErrorNow(Fixture, Body, ObserverWorld));
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ErrorCm"), ErrorCm);
	Check(TEXT("ENT-08b.1"), bSameObjects && NumResims == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("the part's collision turned off and on on the server: the body kept its physics object on every machine: %d; the clients resimulated %d times (none expected) and are at most %.3f cm from the server; tolerance %.1f cm"), bSameObjects ? 1 : 0, NumResims, ErrorCm, ToleranceCm));
	const FCorrection Correction = DisplaceAndMeasure(Body, OwnerClient, 45);
	CheckCorrected(TEXT("ENT-08b.2"), TEXT("after the part's collision was toggled"), Correction);
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityLifeSpec::RunSceneLeaveAndEnter(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeSleepPolicy)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	FNetPhysStateRow ServerRowBefore;
	GetLatestState(Fixture, ServerWorld, Body, ServerRowBefore);
	const Chaos::FConstPhysicsObjectHandle ServerObjectBefore = Host.GetPhysicsObject(Body, ServerWorld);
	const int32 NumAnnouncementsBefore = EntityHost.GetSimulationAnnouncements().Num();

	EntityHost.RemoveBodyFromScene(Body);
	Fixture.TickPhysicsFrames(20);
	const bool bGoneFromClients = !Host.DoesBodyExist(Body, OwnerWorld) && !Host.DoesBodyExist(Body, ObserverWorld) && Host.GetPhysicsObject(Body, ServerWorld) == nullptr;
	int32 NumStopsOfServerObject = 0;
	const TArray<FNetPhysEntityHost::FSimulationAnnouncement>& Announcements = EntityHost.GetSimulationAnnouncements();
	for (int32 Index = NumAnnouncementsBefore; Index < Announcements.Num(); ++Index)
	{
		NumStopsOfServerObject += (!Announcements[Index].bStarted && Announcements[Index].WorldIndex == ServerWorld && Announcements[Index].PhysicsObject == ServerObjectBefore) ? 1 : 0;
	}
	const int32 NumAnnouncementsWhileOut = Announcements.Num();

	EntityHost.AddBodyToScene(Body);
	const bool bBackEverywhere = Fixture.TickUntil([this, Body]() { return Fixture.GetHost().GetPhysicsObject(Body, ServerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, OwnerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, ObserverWorld) != nullptr; }, 120);
	if (!bJudgeSleepPolicy)
	{
		Check(TEXT("ENT-25a.1"), bGoneFromClients && NumStopsOfServerObject == 1, FString::Printf(TEXT("20 frames after the entity left the scene on the server the body was gone from every machine: %d, and the end of its simulation was announced %d times for the server's physics object; once expected"), bGoneFromClients ? 1 : 0, NumStopsOfServerObject));
	}
	if (!Check(bJudgeSleepPolicy ? TEXT("ENT-25b.0") : TEXT("ENT-25a.2"), bBackEverywhere, TEXT("within 120 frames of the entity entering the scene again the body has a physics object on every machine")))
	{
		return;
	}
	Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(0.0, 30.0, 0.0));
	Fixture.TickPhysicsFrames(30);
	FNetPhysStateRow ServerRowAfter;
	FNetPhysStateRow OwnerRowAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerRowAfter) && GetLatestState(Fixture, OwnerWorld, Body, OwnerRowAfter);
	if (bJudgeSleepPolicy)
	{
		LogValue(TEXT("ServerNeverSleepBefore"), ServerRowBefore.bNeverSleep ? 1.0 : 0.0);
		LogValue(TEXT("ServerNeverSleepAfter"), ServerRowAfter.bNeverSleep ? 1.0 : 0.0);
		LogValue(TEXT("OwnerNeverSleepAfter"), OwnerRowAfter.bNeverSleep ? 1.0 : 0.0);
		Check(TEXT("ENT-25b.1"), bHasRows && ServerRowAfter.bNeverSleep == ServerRowBefore.bNeverSleep, FString::Printf(TEXT("the server's body was never-sleep: %d before the entity left the scene and is never-sleep: %d after it entered again; the same sleep policy expected"), ServerRowBefore.bNeverSleep ? 1 : 0, ServerRowAfter.bNeverSleep ? 1 : 0));
		RecorderHash.Add(ServerRowBefore.bNeverSleep ? 1 : 0);
		RecorderHash.Add(ServerRowAfter.bNeverSleep ? 1 : 0);
		return;
	}
	int32 NumStartsWhileBack = 0;
	for (int32 Index = NumAnnouncementsWhileOut; Index < Announcements.Num(); ++Index)
	{
		NumStartsWhileBack += (Announcements[Index].bStarted && Announcements[Index].WorldIndex == ServerWorld && Announcements[Index].PhysicsObject == Host.GetPhysicsObject(Body, ServerWorld)) ? 1 : 0;
	}
	const bool bDynamicAgain = bHasRows && !ServerRowAfter.bKinematic && !OwnerRowAfter.bKinematic;
	Check(TEXT("ENT-25a.3"), bDynamicAgain && NumStartsWhileBack == 1 && EntityHost.IsReplicationComponentBridged(Body, OwnerClient) && EntityHost.IsReplicationComponentBridged(Body, ObserverClient),
		FString::Printf(TEXT("back in the scene the body is dynamic on the server and the owner: %d, the start of its simulation was announced %d times for the server's new physics object (once expected), and each client's replication component is the one bridged to the server's"), bDynamicAgain ? 1 : 0, NumStartsWhileBack));
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const FCorrection Correction = DisplaceAndMeasure(Body, OwnerClient, 45);
	LogValue(TEXT("Resims"), Correction.NumResims);
	LogValue(TEXT("OwnerErrorCm"), Correction.ErrorCm);
	CheckCorrected(TEXT("ENT-25a.4"), TEXT("after the entity entered the scene again"), Correction);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityLifeSpec::RunLateJoin(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bMoving)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyId Body;
	if (bMoving)
	{
		Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)));
	}
	else
	{
		Host.SpawnFloor(0.0f);
		FNetPhysBodyParams BodyParams;
		BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
		/** The box may sleep: it has the sleep policy the engine gives a dynamic entity. */
		BodyParams.bAllowSleep = true;
		Body = Host.SpawnBody(BodyParams);
	}
	if (!TickUntilReady(Fixture, 90))
	{
		return;
	}
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const bool bHasBody = Fixture.TickUntil([this, Body, JoinerWorld]() { return Fixture.GetHost().GetPhysicsObject(Body, JoinerWorld) != nullptr && Fixture.IsTickOffsetAssigned(JoinerWorld - 1); }, 300);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bHasBody, TEXT("within 300 frames of joining the client has its tick offset and the body with a physics object")))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsAtBody = Recorder.NumResims(JoinerWorld);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = Recorder.NumResims(JoinerWorld) - NumResimsAtBody;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, JoinerWorld);
	LogValue(TEXT("JoinerResims"), NumResims);
	LogValue(TEXT("JoinerErrorCm"), ErrorCm);
	/** A joiner may need a correction while it learns the body's state: 1 in the first clean run of the moving body, times 1.5. */
	Check(*FString::Printf(TEXT("%s.1"), Id), NumResims <= 2 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("in its first 90 frames with the body the joining client resimulated %d times (at most 2 expected: no run of resimulations) and ended %.3f cm from the server; tolerance %.1f cm"), NumResims, ErrorCm, ToleranceCm));
	RecorderHash.Add(NumResims);
}

void FNetPhysEntityLifeSpec::RunJoinerSpawnPose(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeEntityPose)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	/** The body drifts 8 m from where it was made dynamic before the client joins: a joiner that takes the last replicated transform has it that far off. */
	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 100.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	Fixture.TickPhysicsFrames(180);
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	/** At 100 cm/s the server's body moves 3.3 cm a frame; a joiner told the body's pose is within the frames it runs ahead and the lag of it, 10 frames. */
	static constexpr double AllowedCm = 40.0;
	/** From the first frame the joiner has the entity, for 60 frames: how far its entity is from where the server has it then. */
	double FirstEntityErrorCm = -1.0;
	int32 NumFramesWithEntity = 0;
	int32 NumFramesAtStalePose = 0;
	for (int32 Frame = 0; Frame < 360 && NumFramesWithEntity < 60; ++Frame)
	{
		Fixture.TickFrames(1);
		if (Fixture.GetHost().DoesBodyExist(Body, JoinerWorld))
		{
			const double EntityErrorCm = FVector::Dist(EntityHost.GetBodyGlobalTransform(Body, JoinerWorld).GetLocation(), EntityHost.GetBodyGlobalTransform(Body, ServerWorld).GetLocation());
			FirstEntityErrorCm = NumFramesWithEntity == 0 ? EntityErrorCm : FirstEntityErrorCm;
			NumFramesAtStalePose += EntityErrorCm > AllowedCm ? 1 : 0;
			++NumFramesWithEntity;
		}
	}
	LogValue(TEXT("FirstEntityErrorCm"), FirstEntityErrorCm);
	LogValue(TEXT("FramesAtStalePose"), NumFramesAtStalePose);
	if (!Check(bJudgeEntityPose ? TEXT("ENT-37b.0") : TEXT("ENT-37a.0"), NumFramesWithEntity == 60, TEXT("within 300 frames of joining the client has the body's entity")))
	{
		return;
	}
	if (bJudgeEntityPose)
	{
		Check(TEXT("ENT-37b.1"), NumFramesAtStalePose == 0, FString::Printf(TEXT("the first frame the joining client has the entity it is %.2f cm from the server's, and it is more than %.0f cm from it on %d of its first 60 frames; none expected: the entity spawns at the server's pose, not at the place the body turned dynamic"), FirstEntityErrorCm, AllowedCm, NumFramesAtStalePose));
		RecorderHash.Add(NumFramesAtStalePose > 0 ? 1 : 0);
		return;
	}
	/** The first step the joiner's body simulates as a dynamic body: how far it is from the server's at the same server frame. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	Fixture.TickUntil([this, Body, JoinerWorld]() { return Fixture.GetHost().GetPhysicsObject(Body, JoinerWorld) != nullptr && Fixture.IsTickOffsetAssigned(JoinerWorld - 1); }, 300);
	Fixture.TickPhysicsFrames(30);
	double FirstDynamicErrorCm = -1.0;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	for (int32 Frame = LatestServerFrame - 200; Frame <= LatestServerFrame && FirstDynamicErrorCm < 0.0; ++Frame)
	{
		FNetPhysStateRow JoinerRow;
		FNetPhysStateRow ServerRow;
		if (Recorder.FindState(JoinerWorld, Body.Index, Frame, ENetPhysPass::First, JoinerRow) && !JoinerRow.bKinematic && Recorder.FindState(ServerWorld, Body.Index, Frame, ENetPhysPass::Last, ServerRow))
		{
			FirstDynamicErrorCm = FVector::Dist(JoinerRow.Position, ServerRow.Position);
		}
	}
	LogValue(TEXT("FirstDynamicErrorCm"), FirstDynamicErrorCm);
	Check(TEXT("ENT-37a.1"), FirstDynamicErrorCm >= 0.0 && FirstDynamicErrorCm <= AllowedCm, FString::Printf(TEXT("the first step the joining client simulates the body as dynamic it is %.2f cm from the server's at the same server frame; %.0f cm allowed: the body is at the server's pose before it simulates"), FirstDynamicErrorCm, AllowedCm));
	RecorderHash.Add(FirstDynamicErrorCm <= AllowedCm ? 1 : 0);
}

void FNetPhysEntityLifeSpec::RunOnceDynamicBodyAndJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeHeldState)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	Host.SetBodySimulatePhysics(Body, ServerWorld, false);
	Fixture.TickPhysicsFrames(20);
	/** Kinematic now, moved 3 m from the last pose it had as a dynamic body. */
	const FVector ServerLocation = EntityHost.GetBodyGlobalTransform(Body, ServerWorld).GetLocation() + FVector(300.0, 0.0, 0.0);
	EntityHost.TeleportBodyBy(Body, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, ServerLocation, FQuat::Identity);
	Fixture.TickPhysicsFrames(60);
	FNetPhysReceivedMovement StaleMovement;
	const bool bHasStaleMovement = EntityHost.GetGatheredMovement(Body, StaleMovement);
	LogValue(TEXT("ServerHoldsPhysicsState"), bHasStaleMovement ? 1.0 : 0.0);
	LogValue(TEXT("HeldStateDistanceCm"), FVector::Dist(StaleMovement.Location, ServerLocation));

	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const bool bHasBody = Fixture.TickUntil([this, Body, JoinerWorld]() { return Fixture.GetHost().DoesBodyExist(Body, JoinerWorld) && Fixture.IsTickOffsetAssigned(JoinerWorld - 1); }, 300);
	if (!Check(bJudgeHeldState ? TEXT("ENT-31b.0") : TEXT("ENT-31a.0"), bHasBody, TEXT("within 300 frames of joining the client has its tick offset and the body's entity")))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsAtBody = Recorder.NumResims(JoinerWorld);
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(JoinerWorld) - NumResimsAtBody;
	FNetPhysReceivedMovement JoinerMovement;
	const bool bJoinerHoldsState = Host.GetReceivedMovement(Body, JoinerClient, JoinerMovement) && JoinerMovement.ServerFrame > 0;
	const bool bJoinerDynamic = EntityHost.IsBodyDynamic(Body, JoinerWorld);
	const double EntityErrorCm = FVector::Dist(EntityHost.GetBodyGlobalTransform(Body, JoinerWorld).GetLocation(), ServerLocation);
	LogValue(TEXT("JoinerHoldsPhysicsState"), bJoinerHoldsState ? 1.0 : 0.0);
	LogValue(TEXT("JoinerHeldStateDistanceCm"), FVector::Dist(JoinerMovement.Location, ServerLocation));
	LogValue(TEXT("JoinerBodyDynamic"), bJoinerDynamic ? 1.0 : 0.0);
	LogValue(TEXT("JoinerResims"), NumResims);
	LogValue(TEXT("JoinerEntityErrorCm"), EntityErrorCm);
	if (!bJudgeHeldState)
	{
		Check(TEXT("ENT-31a.1"), !bJoinerDynamic && EntityErrorCm <= ToleranceCm && NumResims == 0,
			FString::Printf(TEXT("60 frames after joining, the kinematic body is dynamic on the joiner: %d (not expected), its entity is %.3f cm from the server's place (tolerance %.1f cm), and the joiner resimulated %d times; none expected: the body follows its transform and no physics state acts on it"), bJoinerDynamic ? 1 : 0, EntityErrorCm, ToleranceCm, NumResims));
		RecorderHash.Add(NumResims);
		return;
	}
	Check(TEXT("ENT-31b.1"), !bJoinerHoldsState, FString::Printf(TEXT("the joiner holds a physics movement state of the body stamped with server frame %d, %.1f cm from where the body is; none expected for a body that is kinematic: the server stopped gathering 80 frames before the join"), JoinerMovement.ServerFrame, FVector::Dist(JoinerMovement.Location, ServerLocation)));
	RecorderHash.Add(NumResims);
	RecorderHash.Add(bJoinerHoldsState ? 1 : 0);
}

void FNetPhysEntityLifeSpec::RunAnnouncementsAfterRecreate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const TArray<FNetPhysEntityHost::FSimulationAnnouncement>& Announcements = EntityHost.GetSimulationAnnouncements();
	const Chaos::FConstPhysicsObjectHandle ObjectsBefore[3] = { Host.GetPhysicsObject(Body, ServerWorld), Host.GetPhysicsObject(Body, OwnerWorld), Host.GetPhysicsObject(Body, ObserverWorld) };
	int32 NumWorldsAnnouncedBefore = 0;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		bool bAnnounced = false;
		for (int32 Index = 0; Index < Announcements.Num(); ++Index)
		{
			bAnnounced |= Announcements[Index].bStarted && Announcements[Index].WorldIndex == WorldIndex && Announcements[Index].PhysicsObject == ObjectsBefore[WorldIndex];
		}
		NumWorldsAnnouncedBefore += bAnnounced ? 1 : 0;
	}
	Check(TEXT("ENT-33.1"), NumWorldsAnnouncedBefore == 3, FString::Printf(TEXT("the start of the simulation of the body's physics object was announced in %d of 3 worlds; all expected"), NumWorldsAnnouncedBefore));

	EntityHost.SetServerMeshCollision(Body, false, false);
	Fixture.TickPhysicsFrames(10);
	EntityHost.SetServerMeshCollision(Body, true, true);
	const bool bBackEverywhere = Fixture.TickUntil([this, Body]() { return Fixture.GetHost().GetPhysicsObject(Body, ServerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, OwnerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, ObserverWorld) != nullptr; }, 60);
	Fixture.TickPhysicsFrames(10);
	const Chaos::FConstPhysicsObjectHandle ObjectsAfter[3] = { Host.GetPhysicsObject(Body, ServerWorld), Host.GetPhysicsObject(Body, OwnerWorld), Host.GetPhysicsObject(Body, ObserverWorld) };
	const int32 NumObjectsChanged = (ObjectsAfter[0] != ObjectsBefore[0] ? 1 : 0) + (ObjectsAfter[1] != ObjectsBefore[1] ? 1 : 0) + (ObjectsAfter[2] != ObjectsBefore[2] ? 1 : 0);
	if (!Check(TEXT("ENT-33.0"), bBackEverywhere && NumObjectsChanged == 3, FString::Printf(TEXT("after collidable and queryable went off and on the body has a physics object on every machine: %d, and it is another object than before in %d of 3 worlds"), bBackEverywhere ? 1 : 0, NumObjectsChanged)))
	{
		return;
	}
	int32 NumWorldsAnnouncedAfter = 0;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		bool bAnnounced = false;
		for (int32 Index = 0; Index < Announcements.Num(); ++Index)
		{
			bAnnounced |= Announcements[Index].bStarted && Announcements[Index].WorldIndex == WorldIndex && Announcements[Index].PhysicsObject == ObjectsAfter[WorldIndex];
		}
		NumWorldsAnnouncedAfter += bAnnounced ? 1 : 0;
	}
	LogValue(TEXT("WorldsAnnouncedAfterRecreate"), NumWorldsAnnouncedAfter);
	Check(TEXT("ENT-33.2"), NumWorldsAnnouncedAfter == 3, FString::Printf(TEXT("the start of the simulation of the body's new physics object was announced in %d of 3 worlds; all expected: game code that listens keys its data by the object"), NumWorldsAnnouncedAfter));

	/** The entity leaves the scene: the end of the simulation is announced for the object the body has now, not for one that is gone. */
	const int32 NumAnnouncementsBeforeStop = Announcements.Num();
	EntityHost.RemoveBodyFromScene(Body);
	Fixture.TickPhysicsFrames(20);
	int32 NumStopsOfCurrentObject = 0;
	int32 NumStopsOfStaleObject = 0;
	for (int32 Index = NumAnnouncementsBeforeStop; Index < Announcements.Num(); ++Index)
	{
		if (!Announcements[Index].bStarted && Announcements[Index].WorldIndex < 3)
		{
			NumStopsOfCurrentObject += Announcements[Index].PhysicsObject == ObjectsAfter[Announcements[Index].WorldIndex] ? 1 : 0;
			NumStopsOfStaleObject += Announcements[Index].PhysicsObject == ObjectsBefore[Announcements[Index].WorldIndex] ? 1 : 0;
		}
	}
	LogValue(TEXT("StopsOfCurrentObject"), NumStopsOfCurrentObject);
	LogValue(TEXT("StopsOfStaleObject"), NumStopsOfStaleObject);
	Check(TEXT("ENT-33.3"), NumStopsOfStaleObject == 0 && NumStopsOfCurrentObject == 3, FString::Printf(TEXT("as the entity left the scene the end of the simulation was announced %d times for the physics object the body had and %d times for the one it lost in the recreate; 3 and 0 expected"), NumStopsOfCurrentObject, NumStopsOfStaleObject));
	RecorderHash.Add(NumWorldsAnnouncedAfter);
	RecorderHash.Add(NumStopsOfStaleObject);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
