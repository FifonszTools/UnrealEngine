// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: the ways a body comes to be dynamic and where it sits: through the rigid body, with no physics body at first, in a hierarchy, and as a focal particle. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityPathsSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Checks ENT-04's two expectations of a body made dynamic through the rigid body: a bridged replication component, and a correction. */
	void JudgeRigidBodyDynamic(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Body);
	void RunRigidBodyDynamicBefore(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunRigidBodyDynamicAfter(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNoBodyAtBeginSimulation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeBeginSimulationWork);
	void RunAuthoredDynamicThroughBoth(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHierarchy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunChildUnderMovedParent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunChildUnderRotatedScaledParent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunFocalFollowed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunFocalRecreated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Sets the fixture up with the replication LOD on and its distances pinned: full prediction within 200 cm of a focal particle. False when it could not run. */
	bool SetUpWithPinnedLod(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Moves the body 50 cm on the owner, ticks 60 frames and returns how often the owner resimulated. */
	int32 CountOwnerResimsForDisplacement(UE::NetPhysics::Tests::FNetPhysBodyId Body);

	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityPathsSpec)

void FNetPhysEntityPathsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-04a A body made dynamic through the rigid body component before it begins simulation"), [this, Context]()
		{
			RunRigidBodyDynamicBefore(Context);
		});

		Case(TEXT("ENT-04b A body made dynamic through the rigid body after it began simulation"), [this, Context]()
		{
			RunRigidBodyDynamicAfter(Context);
		});

		Case(TEXT("ENT-32a Begin simulation with no physics body, collision enabled later: replication"), [this, Context]()
		{
			RunNoBodyAtBeginSimulation(Context, /*bJudgeBeginSimulationWork*/ false);
		});

		Case(TEXT("ENT-32b Begin simulation with no physics body, collision enabled later: what begin simulation sets up"), [this, Context]()
		{
			RunNoBodyAtBeginSimulation(Context, /*bJudgeBeginSimulationWork*/ true);
		});

		Case(TEXT("ENT-36 An entity authored dynamic through both the rigid body component and has_dynamics"), [this, Context]()
		{
			RunAuthoredDynamicThroughBoth(Context);
		});

		Case(TEXT("ENT-07 A hierarchy with a dynamic body on each of two child entities"), [this, Context]()
		{
			RunHierarchy(Context);
		});

		Case(TEXT("ENT-30a A dynamic child body under a kinematic parent moved by its transform"), [this, Context]()
		{
			RunChildUnderMovedParent(Context);
		});

		Case(TEXT("ENT-30b A dynamic child body under a rotated and scaled parent"), [this, Context]()
		{
			RunChildUnderRotatedScaledParent(Context);
		});

		Case(TEXT("ENT-20a A focal entity body that moves away and is destroyed.ByBehaviour"), [this, Context]()
		{
			RunFocalFollowed(Context);
		});

		Case(TEXT("ENT-20b A focal entity body whose particle is recreated.ByBehaviour"), [this, Context]()
		{
			RunFocalRecreated(Context);
		});
	});
}

void FNetPhysEntityPathsSpec::JudgeRigidBodyDynamic(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Body)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	/** Nothing replicates a rigid body's dynamic flag: game code sets it on every machine, and so does the case. */
	for (int32 WorldIndex = OwnerWorld; WorldIndex <= ObserverWorld; ++WorldIndex)
	{
		EntityHost.SetBodyDynamicThroughRigidBody(Body, WorldIndex, true);
	}
	Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(0.0, 30.0, 0.0));
	Fixture.TickPhysicsFrames(45);
	FNetPhysStateRow ServerRow;
	FNetPhysStateRow OwnerRow;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerRow) && GetLatestState(Fixture, OwnerWorld, Body, OwnerRow);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bHasRows && !ServerRow.bKinematic && !OwnerRow.bKinematic && ServerRow.LinearVelocity.Size() > 20.0, FString::Printf(TEXT("the body is dynamic on the server: %d and on the owner: %d, and the server's drifts at %.1f cm/s"), ServerRow.bKinematic ? 0 : 1, OwnerRow.bKinematic ? 0 : 1, ServerRow.LinearVelocity.Size())))
	{
		return;
	}
	const bool bServerHasComponent = EntityHost.HasReplicationComponent(Body, ServerWorld);
	const bool bBridged = EntityHost.IsReplicationComponentBridged(Body, OwnerClient) && EntityHost.IsReplicationComponentBridged(Body, ObserverClient);
	Check(*FString::Printf(TEXT("%s.1"), Id), bServerHasComponent && bBridged, FString::Printf(TEXT("the server's entity has a physics replication component: %d, and each client's is the one bridged to it: %d; both expected for a dynamic body"), bServerHasComponent ? 1 : 0, bBridged ? 1 : 0));

	const double SettledErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("SettledErrorCm"), SettledErrorCm);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(*FString::Printf(TEXT("%s.2"), Id), SettledErrorCm <= ToleranceCm && NumResims >= 1 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the owner's body was %.3f cm from the server's before it was moved %.0f cm, was then corrected with %d resimulations (at least one expected) and ended %.3f cm from the server's; tolerance %.1f cm"), SettledErrorCm, DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityPathsSpec::RunRigidBodyDynamicBefore(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	/** The rigid body component applies its dynamic flag as the entity initializes, so the mesh finds a dynamic body when it begins simulation. */
	FNetPhysEntityHost::FSpawnShape Shape;
	Shape.bRigidBodyComponentDynamic = true;
	const FNetPhysBodyId Body = GetEntityHost(Fixture).SpawnShapedBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector::ZeroVector), Shape);
	if (!Body.IsValid() || !TickUntilReady(Fixture, 10))
	{
		return;
	}
	JudgeRigidBodyDynamic(TEXT("ENT-04a"), Body);
}

void FNetPhysEntityPathsSpec::RunRigidBodyDynamicAfter(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	FNetPhysBodyParams BodyParams = MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector::ZeroVector);
	BodyParams.bSimulatePhysics = false;
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(BodyParams);
	if (!TickUntilReady(Fixture, 10))
	{
		return;
	}
	GetEntityHost(Fixture).SetBodyDynamicThroughRigidBody(Body, ServerWorld, true);
	JudgeRigidBodyDynamic(TEXT("ENT-04b"), Body);
}

void FNetPhysEntityPathsSpec::RunNoBodyAtBeginSimulation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeBeginSimulationWork)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	/** A reference body spawned the usual way shows what a dynamic body has on this build. */
	const FNetPhysBodyId Reference = Host.SpawnBody(MakeDriftingBodyParams(FVector(0.0, 600.0, 300.0), FVector(0.0, 30.0, 0.0)));
	FNetPhysEntityHost::FSpawnShape Shape;
	Shape.bCollisionOff = true;
	const FNetPhysBodyId Body = EntityHost.SpawnShapedBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)), Shape);
	if (!Body.IsValid() || !Fixture.TickUntilSynced())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);
	const bool bNoBodyYet = Host.GetPhysicsObject(Body, ServerWorld) == nullptr;
	EntityHost.SetServerMeshCollision(Body, true, true);
	if (!Check(bJudgeBeginSimulationWork ? TEXT("ENT-32b.0") : TEXT("ENT-32a.0"), bNoBodyYet && Fixture.TickUntilBodiesReplicated(240), TEXT("the body had no physics object while its mesh neither collided nor answered queries, and has one on every machine once it does")))
	{
		return;
	}
	Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(0.0, 30.0, 0.0));
	Fixture.TickPhysicsFrames(45);

	const TArray<FNetPhysEntityHost::FSimulationAnnouncement>& Announcements = EntityHost.GetSimulationAnnouncements();
	int32 NumWorldsAnnounced = 0;
	int32 NumReferenceWorldsAnnounced = 0;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		bool bAnnounced = false;
		bool bReferenceAnnounced = false;
		for (int32 Index = 0; Index < Announcements.Num(); ++Index)
		{
			bAnnounced |= Announcements[Index].bStarted && Announcements[Index].WorldIndex == WorldIndex && Announcements[Index].PhysicsObject == Host.GetPhysicsObject(Body, WorldIndex);
			bReferenceAnnounced |= Announcements[Index].bStarted && Announcements[Index].WorldIndex == WorldIndex && Announcements[Index].PhysicsObject == Host.GetPhysicsObject(Reference, WorldIndex);
		}
		NumWorldsAnnounced += bAnnounced ? 1 : 0;
		NumReferenceWorldsAnnounced += bReferenceAnnounced ? 1 : 0;
	}
	FNetPhysStateRow ServerRow;
	FNetPhysStateRow ReferenceRow;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerRow) && GetLatestState(Fixture, ServerWorld, Reference, ReferenceRow);
	LogValue(TEXT("WorldsAnnounced"), NumWorldsAnnounced);
	LogValue(TEXT("ReferenceWorldsAnnounced"), NumReferenceWorldsAnnounced);
	LogValue(TEXT("ServerNeverSleep"), ServerRow.bNeverSleep ? 1.0 : 0.0);
	LogValue(TEXT("ReferenceServerNeverSleep"), ReferenceRow.bNeverSleep ? 1.0 : 0.0);
	if (bJudgeBeginSimulationWork)
	{
		Check(TEXT("ENT-32b.1"), bHasRows && NumWorldsAnnounced == NumReferenceWorldsAnnounced && ServerRow.bNeverSleep == ReferenceRow.bNeverSleep,
			FString::Printf(TEXT("the start of the simulation of the late physics object was announced in %d worlds (%d for a body that had its physics object from the start), and the server's body is never-sleep: %d (%d for that body); the same expected: what runs when a body begins simulation runs when it appears later"), NumWorldsAnnounced, NumReferenceWorldsAnnounced, ServerRow.bNeverSleep ? 1 : 0, ReferenceRow.bNeverSleep ? 1 : 0));
		RecorderHash.Add(NumWorldsAnnounced);
		RecorderHash.Add(ServerRow.bNeverSleep ? 1 : 0);
		return;
	}
	Check(TEXT("ENT-32a.1"), bHasRows && !ServerRow.bKinematic && EntityHost.HasReplicationComponent(Body, ServerWorld) && EntityHost.IsReplicationComponentBridged(Body, OwnerClient) && EntityHost.IsReplicationComponentBridged(Body, ObserverClient),
		FString::Printf(TEXT("once it has a physics body the body is dynamic on the server: %d, with a physics replication component bridged to each client's"), (bHasRows && !ServerRow.bKinematic) ? 1 : 0));

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("ENT-32a.2"), NumResims >= 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner was corrected with %d resimulations (at least one expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityPathsSpec::RunAuthoredDynamicThroughBoth(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	FNetPhysEntityHost::FSpawnShape Shape;
	Shape.bRigidBodyComponentDynamic = true;
	Shape.bHasDynamicsDynamic = true;
	const FNetPhysBodyId Body = EntityHost.SpawnShapedBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)), Shape);
	if (!Body.IsValid() || !Fixture.TickUntilSynced())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	Fixture.TickUntil([this, Body, JoinerWorld]() { return Fixture.GetHost().DoesBodyExist(Body, JoinerWorld) && Fixture.IsTickOffsetAssigned(JoinerWorld - 1); }, 300);
	Fixture.TickPhysicsFrames(60);

	/** Per world: is the body dynamic, and does its entity have a physics replication component (on a client: the one bridged to the server's). */
	int32 NumWorldsDynamic = 0;
	int32 NumWorldsWithComponent = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumWorldsDynamic += EntityHost.IsBodyDynamic(Body, WorldIndex) ? 1 : 0;
		NumWorldsWithComponent += (WorldIndex == ServerWorld ? EntityHost.HasReplicationComponent(Body, ServerWorld) : EntityHost.IsReplicationComponentBridged(Body, WorldIndex - 1)) ? 1 : 0;
	}
	LogValue(TEXT("WorldsDynamic"), NumWorldsDynamic);
	LogValue(TEXT("WorldsWithComponent"), NumWorldsWithComponent);
	Check(TEXT("ENT-36.1"), Fixture.NumWorlds() == 4 && NumWorldsDynamic == 4 && NumWorldsWithComponent == 4, FString::Printf(TEXT("of the server, two clients and a late joiner, %d have the body dynamic and %d have its physics replication component; all four expected for both"), NumWorldsDynamic, NumWorldsWithComponent));

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const double SettledErrorCm = FMath::Max3(MeasureErrorNow(Fixture, Body, OwnerWorld), MeasureErrorNow(Fixture, Body, ObserverWorld), MeasureErrorNow(Fixture, Body, JoinerWorld));
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("SettledErrorCm"), SettledErrorCm);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("ENT-36.2"), SettledErrorCm <= ToleranceCm && NumResims == 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("the three clients' bodies were at most %.3f cm from the server's; a %.0f cm displacement on the owner was corrected with %d resimulations (one expected) and ended %.3f cm from the server's; tolerance %.1f cm"), SettledErrorCm, DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	RecorderHash.Add(NumWorldsDynamic);
	RecorderHash.Add(NumWorldsWithComponent);
	RecorderHash.Add(NumResims);
}

void FNetPhysEntityPathsSpec::RunHierarchy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	FNetPhysBodyParams ParentParams;
	ParentParams.Location = FVector(0.0, 0.0, 300.0);
	ParentParams.bSimulatePhysics = false;
	const FNetPhysBodyId Parent = Host.SpawnBody(ParentParams);
	const FNetPhysBodyId Children[2] = {
		EntityHost.SpawnChildBody(MakeDriftingBodyParams(FVector(400.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)), Parent),
		EntityHost.SpawnChildBody(MakeDriftingBodyParams(FVector(-400.0, 0.0, 300.0), FVector(0.0, -30.0, 0.0)), Parent) };
	if (!Children[0].IsValid() || !Children[1].IsValid() || !TickUntilReady(Fixture, 45))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	for (int32 ChildIndex = 0; ChildIndex < 2; ++ChildIndex)
	{
		const FNetPhysBodyId Child = Children[ChildIndex];
		const bool bBridged = EntityHost.HasReplicationComponent(Child, ServerWorld) && EntityHost.IsReplicationComponentBridged(Child, OwnerClient) && EntityHost.IsReplicationComponentBridged(Child, ObserverClient);
		const double SettledErrorCm = FMath::Max(MeasureErrorNow(Fixture, Child, OwnerWorld), MeasureErrorNow(Fixture, Child, ObserverWorld));
		const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
		Fixture.DisplaceOnClient(Child, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
		Fixture.TickPhysicsFrames(45);
		const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
		const double ErrorCm = MeasureErrorNow(Fixture, Child, OwnerWorld);
		LogValue(*FString::Printf(TEXT("Child%d.SettledErrorCm"), ChildIndex), SettledErrorCm);
		LogValue(*FString::Printf(TEXT("Child%d.Resims"), ChildIndex), NumResims);
		LogValue(*FString::Printf(TEXT("Child%d.OwnerErrorCm"), ChildIndex), ErrorCm);
		Check(*FString::Printf(TEXT("ENT-07.%d"), ChildIndex + 1), bBridged && SettledErrorCm <= ToleranceCm && NumResims == 1 && ErrorCm <= ToleranceCm,
			FString::Printf(TEXT("child %d has its own physics replication component bridged to each client's: %d; its client bodies were at most %.3f cm from the server's, a %.0f cm displacement on the owner was corrected with %d resimulations (one expected) and ended %.3f cm from the server's; tolerance %.1f cm"), ChildIndex, bBridged ? 1 : 0, SettledErrorCm, DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	}
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityPathsSpec::RunChildUnderMovedParent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	FNetPhysBodyParams ParentParams;
	ParentParams.Location = FVector(0.0, 0.0, 300.0);
	ParentParams.bSimulatePhysics = false;
	const FNetPhysBodyId Parent = Host.SpawnBody(ParentParams);
	const FNetPhysBodyId Child = EntityHost.SpawnChildBody(MakeDriftingBodyParams(FVector(400.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)), Parent);
	if (!Child.IsValid() || !TickUntilReady(Fixture, 45))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysStateRow ChildBefore;
	GetLatestState(Fixture, ServerWorld, Child, ChildBefore);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 SeqBefore = EntityHost.GetMovementTeleportSeq(Child, ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	/** The parent moves 5 cm along Z on each of 20 frames, as a keyframed or code-driven entity does. */
	static constexpr int32 NumMoves = 20;
	for (int32 MoveIndex = 0; MoveIndex < NumMoves; ++MoveIndex)
	{
		const FVector ParentLocation = EntityHost.GetBodyGlobalTransform(Parent, ServerWorld).GetLocation() + FVector(0.0, 0.0, 5.0);
		EntityHost.TeleportBodyBy(Parent, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, ParentLocation, FQuat::Identity);
		Fixture.TickFrames(1);
	}
	Fixture.TickPhysicsFrames(14);
	FNetPhysStateRow ChildAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Child, ChildAfter);
	const int32 SeqAdvance = EntityHost.GetMovementTeleportSeq(Child, ServerWorld) - SeqBefore;
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	const double ErrorCm = FMath::Max(MeasureErrorNow(Fixture, Child, OwnerWorld), MeasureErrorNow(Fixture, Child, ObserverWorld));
	const double VelocityChange = FVector::Dist(ChildAfter.LinearVelocity, ChildBefore.LinearVelocity);
	LogValue(TEXT("ChildTeleportSeqAdvance"), SeqAdvance);
	LogValue(TEXT("ChildServerVelocityChange"), VelocityChange);
	LogValue(TEXT("ChildServerMovedZCm"), ChildAfter.Position.Z - ChildBefore.Position.Z);
	LogValue(TEXT("ClientResims"), NumResims);
	LogValue(TEXT("ClientErrorCm"), ErrorCm);
	Check(TEXT("ENT-30a.1"), bHasRows && SeqAdvance == 0 && VelocityChange <= 1.0, FString::Printf(TEXT("over %d moves of its parent the child body's teleport sequence advanced by %d and its velocity on the server changed by %.2f cm/s; 0 and none expected: a parent move does not teleport a dynamic child body"), NumMoves, SeqAdvance, VelocityChange));
	Check(TEXT("ENT-30a.2"), ErrorCm <= ToleranceCm && NumResims <= 2, FString::Printf(TEXT("after the parent's moves the clients' child bodies are at most %.3f cm from the server's (tolerance %.1f cm) and the clients resimulated %d times; at most one each expected"), ErrorCm, ToleranceCm, NumResims));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityPathsSpec::RunChildUnderRotatedScaledParent(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	FNetPhysBodyParams ParentParams;
	ParentParams.Location = FVector(0.0, 0.0, 300.0);
	ParentParams.Rotation = FQuat(FVector(1.0, 2.0, 3.0).GetSafeNormal(), FMath::DegreesToRadians(37.0));
	ParentParams.HalfExtent = FVector(30.0, 50.0, 85.0);
	ParentParams.bSimulatePhysics = false;
	const FNetPhysBodyId Parent = Host.SpawnBody(ParentParams);
	const FNetPhysBodyId Child = EntityHost.SpawnChildBody(MakeDriftingBodyParams(FVector(400.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)), Parent);
	if (!Child.IsValid() || !TickUntilReady(Fixture, 45))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysStateRow ChildBefore;
	GetLatestState(Fixture, ServerWorld, Child, ChildBefore);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 SeqBefore[3] = { EntityHost.GetMovementTeleportSeq(Child, ServerWorld), EntityHost.GetMovementTeleportSeq(Child, OwnerWorld), EntityHost.GetMovementTeleportSeq(Child, ObserverWorld) };
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	Fixture.TickPhysicsFrames(60);
	FNetPhysStateRow ChildAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Child, ChildAfter);
	const int32 SeqAdvance = EntityHost.GetMovementTeleportSeq(Child, ServerWorld) - SeqBefore[0];
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	const double ErrorCm = FMath::Max(MeasureErrorNow(Fixture, Child, OwnerWorld), MeasureErrorNow(Fixture, Child, ObserverWorld));
	const double VelocityChange = FVector::Dist(ChildAfter.LinearVelocity, ChildBefore.LinearVelocity);
	LogValue(TEXT("ChildTeleportSeqAdvance"), SeqAdvance);
	LogValue(TEXT("ChildServerVelocityChange"), VelocityChange);
	LogValue(TEXT("ClientResims"), NumResims);
	LogValue(TEXT("ClientErrorCm"), ErrorCm);
	Check(TEXT("ENT-30b.1"), bHasRows && SeqAdvance == 0 && VelocityChange <= 1.0, FString::Printf(TEXT("over 60 frames under a rotated and scaled parent that stands still the child body's teleport sequence advanced by %d and its velocity on the server changed by %.2f cm/s; 0 and none expected: the body's own write-back to the entity transform does not teleport it"), SeqAdvance, VelocityChange));
	Check(TEXT("ENT-30b.2"), ErrorCm <= ToleranceCm && NumResims == 0, FString::Printf(TEXT("the clients' child bodies are at most %.3f cm from the server's (tolerance %.1f cm) and the clients resimulated %d times; none expected"), ErrorCm, ToleranceCm, NumResims));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

bool FNetPhysEntityPathsSpec::SetUpWithPinnedLod(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.ReplicationLOD.OverrideEnabled"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.ReplicationLOD.MinimumBaseDistance"), TEXT("200") });
	Options.CVars.Add({ TEXT("p.ReplicationLOD.BaseDistanceRadiusMultiplier"), TEXT("0") });
	Options.CVars.Add({ TEXT("p.ReplicationLOD.BaseDistancesForFullPrediction"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.ReplicationLOD.BaseDistancesForResimulationMode"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.ReplicationLOD.TimeOverDistance"), TEXT("1") });
	return SetUpOnEntityHost(Fixture, *this, Options);
}

int32 FNetPhysEntityPathsSpec::CountOwnerResimsForDisplacement(UE::NetPhysics::Tests::FNetPhysBodyId Body)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	return Recorder.NumResims(OwnerWorld) - NumResimsBefore;
}

void FNetPhysEntityPathsSpec::RunFocalFollowed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpWithPinnedLod(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(300.0, 0.0, 300.0), FVector(0.0, 6.0, 0.0)));
	FNetPhysBodyParams FocalParams;
	FocalParams.Location = FVector(0.0, 0.0, 300.0);
	FocalParams.bSimulatePhysics = false;
	const FNetPhysBodyId Focal = Host.SpawnBody(FocalParams);
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}
	/** A displaced body corrected by one resimulation is in the focal body's inner zone; corrected with none, it is interpolated: outside it, or there is no focal particle. */
	EntityHost.SetBodyIsFocal(Focal, OwnerClient, true);
	Fixture.TickPhysicsFrames(30);
	const int32 NumResimsNear = CountOwnerResimsForDisplacement(Body);

	EntityHost.TeleportBodyBy(Focal, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, FVector(5000.0, 0.0, 300.0), FQuat::Identity);
	Fixture.TickPhysicsFrames(30);
	const int32 NumResimsFar = CountOwnerResimsForDisplacement(Body);

	EntityHost.TeleportBodyBy(Focal, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, FVector(0.0, 0.0, 300.0), FQuat::Identity);
	Fixture.TickPhysicsFrames(30);
	const int32 NumResimsNearAgain = CountOwnerResimsForDisplacement(Body);

	Host.DestroyBody(Focal);
	Fixture.TickPhysicsFrames(30);
	const int32 NumResimsDestroyed = CountOwnerResimsForDisplacement(Body);
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("Resims.FocalNear"), NumResimsNear);
	LogValue(TEXT("Resims.FocalFar"), NumResimsFar);
	LogValue(TEXT("Resims.FocalNearAgain"), NumResimsNearAgain);
	LogValue(TEXT("Resims.FocalDestroyed"), NumResimsDestroyed);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("ENT-20a.1"), NumResimsNear == 1 && NumResimsFar == 0 && NumResimsNearAgain == 1, FString::Printf(TEXT("a displaced body 300 cm from the focal entity body was corrected with %d resimulations, with the focal body moved 50 m away with %d, and with it back with %d; 1, 0 and 1 expected: the zones follow the focal body"), NumResimsNear, NumResimsFar, NumResimsNearAgain));
	Check(TEXT("ENT-20a.2"), NumResimsDestroyed == 0 && ErrorCm <= 4.2, FString::Printf(TEXT("with the focal entity destroyed the displaced body was corrected with %d resimulations and ended %.3f cm from the server's; none expected and 4.2 cm allowed: with no focal particle left every target is interpolated"), NumResimsDestroyed, ErrorCm));
	RecorderHash.Add(NumResimsNear);
	RecorderHash.Add(NumResimsFar);
	RecorderHash.Add(NumResimsNearAgain);
	RecorderHash.Add(NumResimsDestroyed);
}

void FNetPhysEntityPathsSpec::RunFocalRecreated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpWithPinnedLod(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(300.0, 0.0, 300.0), FVector(0.0, 6.0, 0.0)));
	FNetPhysBodyParams FocalParams;
	FocalParams.Location = FVector(0.0, 0.0, 300.0);
	FocalParams.bSimulatePhysics = false;
	const FNetPhysBodyId Focal = Host.SpawnBody(FocalParams);
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}
	EntityHost.SetBodyIsFocal(Focal, OwnerClient, true);
	Fixture.TickPhysicsFrames(30);
	const int32 NumResimsBefore = CountOwnerResimsForDisplacement(Body);
	const Chaos::FConstPhysicsObjectHandle FocalObjectBefore = Host.GetPhysicsObject(Focal, OwnerWorld);

	EntityHost.SetServerMeshCollision(Focal, false, false);
	Fixture.TickPhysicsFrames(10);
	EntityHost.SetServerMeshCollision(Focal, true, true);
	const bool bFocalBack = Fixture.TickUntil([this, Focal]() { return Fixture.GetHost().GetPhysicsObject(Focal, UE::NetPhysics::Tests::EntityCases::OwnerWorld) != nullptr; }, 60);
	Fixture.TickPhysicsFrames(30);
	const bool bFocalRecreated = bFocalBack && Host.GetPhysicsObject(Focal, OwnerWorld) != FocalObjectBefore;
	const int32 NumResimsAfter = CountOwnerResimsForDisplacement(Body);
	LogValue(TEXT("Resims.BeforeRecreate"), NumResimsBefore);
	LogValue(TEXT("Resims.AfterRecreate"), NumResimsAfter);
	if (!Check(TEXT("ENT-20b.0"), NumResimsBefore == 1 && bFocalRecreated, FString::Printf(TEXT("before the recreate a displaced body near the focal body was corrected with %d resimulations (one expected), and the focal body's physics object on the owner is another one after it: %d"), NumResimsBefore, bFocalRecreated ? 1 : 0)))
	{
		return;
	}
	Check(TEXT("ENT-20b.1"), NumResimsAfter == 1, FString::Printf(TEXT("after the focal body's particle was recreated a displaced body 300 cm from it was corrected with %d resimulations; one expected: the body is a focal particle again and the judged body is in its inner zone"), NumResimsAfter));
	RecorderHash.Add(NumResimsBefore);
	RecorderHash.Add(NumResimsAfter);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
