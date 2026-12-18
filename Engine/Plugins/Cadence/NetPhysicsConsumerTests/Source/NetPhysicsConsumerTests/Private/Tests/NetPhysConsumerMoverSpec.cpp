// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "MoverSimulationTypes.h"
#include "NetPhysConsumerEngineStand.h"
#include "NetPhysConsumerMoverStand.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, the Chaos Mover character on the actor path: its network physics by role, a walk, a jump and a fall, each on a server, the owner and an observer. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerMoverSpec, "Consumer.Engine.Mover", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What one world showed of the character over the frames a case ticked through. */
	struct FWorldTrace
	{
		int32 FirstMoveFrame = INDEX_NONE;
		int32 FirstFallingFrame = INDEX_NONE;
		/** The first frame in the walking mode after a frame in the falling mode. */
		int32 FirstLandedFrame = INDEX_NONE;
		double MaxZ = -1.0e9;
	};

	/** Ticks NumFrames engine frames and notes after each what every world shows of the character; frames count on from FirstFrameIndex. */
	void TickAndTrace(UE::NetPhysics::Tests::FNetPhysBodyId Mover, int32 NumFrames, int32 FirstFrameIndex, const FVector& RestLocation, FWorldTrace* Traces);
	/** Logs what every world shows of the character under Tag. */
	void LogMover(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Mover);
	/** Checks Id: the character is within the rest bound of the server's on both clients over the last ten server frames. */
	void CheckMoverConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Mover);

	void RunRoles(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunWalk(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunJump(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLedge(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunQuietSpawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = UE::NetPhysics::Tests::ConsumerEngine::OwnerClient;
	static constexpr int32 ServerWorld = UE::NetPhysics::Tests::ConsumerEngine::ServerWorld;
	static constexpr int32 OwnerWorld = UE::NetPhysics::Tests::ConsumerEngine::OwnerWorld;
	static constexpr int32 ObserverWorld = UE::NetPhysics::Tests::ConsumerEngine::ObserverWorld;
	static constexpr int32 NumWorlds = UE::NetPhysics::Tests::ConsumerEngine::NumWorlds;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerMoverSpec)

void FNetPhysConsumerMoverSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CON-MOV-01 The mover's network physics component by role"), [this, Context]()
		{
			RunRoles(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-02 Walk: hold a direction 3 s and release"), [this, Context]()
		{
			RunWalk(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-03a Jump from standing and land"), [this, Context]()
		{
			RunJump(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-03b Walk off a ledge, fall and land"), [this, Context]()
		{
			RunLedge(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-10 Character waiting for its owner's first input logs no warning"), [this, Context]()
		{
			RunQuietSpawn(Context);
		}, ENetPhysHostCapability::ActorClass);
	});
}

void FNetPhysConsumerMoverSpec::TickAndTrace(UE::NetPhysics::Tests::FNetPhysBodyId Mover, int32 NumFrames, int32 FirstFrameIndex, const FVector& RestLocation, FWorldTrace* Traces)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 FrameIndex = FirstFrameIndex; FrameIndex < FirstFrameIndex + NumFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			const FNetPhysConsumerMoverStatus Status = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
			FWorldTrace& Trace = Traces[WorldIndex];
			if (Trace.FirstMoveFrame == INDEX_NONE && FVector::Dist2D(Status.Location, RestLocation) >= 1.0)
			{
				Trace.FirstMoveFrame = FrameIndex;
			}
			if (Trace.FirstFallingFrame == INDEX_NONE && Status.MovementMode == DefaultModeNames::Falling)
			{
				Trace.FirstFallingFrame = FrameIndex;
			}
			if (Trace.FirstFallingFrame != INDEX_NONE && Trace.FirstLandedFrame == INDEX_NONE && Status.MovementMode == DefaultModeNames::Walking)
			{
				Trace.FirstLandedFrame = FrameIndex;
			}
			Trace.MaxZ = FMath::Max(Trace.MaxZ, Status.Location.Z);
		}
	}
}

void FNetPhysConsumerMoverSpec::LogMover(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Mover)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysConsumerMoverStatus Status = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
		const FString Prefix = FString::Printf(TEXT("%s.%s"), Tag, ConsumerEngine::GetWorldName(WorldIndex));
		LogValue(*(Prefix + TEXT(".X")), Status.Location.X);
		LogValue(*(Prefix + TEXT(".Y")), Status.Location.Y);
		LogValue(*(Prefix + TEXT(".Z")), Status.Location.Z);
		LogValue(*(Prefix + TEXT(".Mode")), MoverStand::GetModeNumber(Status.MovementMode));
		LogValue(*(Prefix + TEXT(".ProducedInputs")), Status.NumProducedInputs);
		LogValue(*(Prefix + TEXT(".PhysicsThreadRollbacks")), Status.NumPhysicsThreadRollbacks);
		LogValue(*(Prefix + TEXT(".GameThreadRollbacks")), Status.NumGameThreadRollbacks);
		LogValue(*(Prefix + TEXT(".Landings")), Status.NumLandings);
		LogValue(*(Prefix + TEXT(".Jumps")), Status.NumJumps);
		LogValue(*(Prefix + TEXT(".Resims")), Fixture.GetRecorder().NumResims(WorldIndex));
	}
}

void FNetPhysConsumerMoverSpec::CheckMoverConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Mover)
{
	using namespace UE::NetPhysics::Tests;

	const double OwnerCm = ConsumerEngine::MeasureRestError(Fixture.GetRecorder(), OwnerWorld, Mover);
	const double ObserverCm = ConsumerEngine::MeasureRestError(Fixture.GetRecorder(), ObserverWorld, Mover);
	LogValue(TEXT("Rest.OwnerCm"), OwnerCm);
	LogValue(TEXT("Rest.ObserverCm"), ObserverCm);
	Check(*Id, OwnerCm >= 0.0 && ObserverCm >= 0.0 && OwnerCm <= ConsumerEngine::RestCm && ObserverCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("over the last ten server frames the mover is at most %.2f cm from the server's on the owner and %.2f cm on the observer (at most %.0f cm expected)"), OwnerCm, ObserverCm, ConsumerEngine::RestCm));
}

void FNetPhysConsumerMoverSpec::RunRoles(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-01");
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	FNetPhysConsumerMoverStatus Before[NumWorlds];
	int32 SolverFramesBefore[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Before[WorldIndex] = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
		SolverFramesBefore[WorldIndex] = FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(WorldIndex));
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	bool bAllHaveComponent = true;
	bool bAllResimulation = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysConsumerMoverStatus& Status = Before[WorldIndex];
		bAllHaveComponent &= Status.bHasComponent && Status.bComponentReplicates && Status.bHasPhysicsThreadHalf && Status.bHasInputHistory && Status.bHasStateHistory;
		bAllResimulation &= Status.ReplicationMode == EPhysicsReplicationMode::Resimulation && Status.PhysicsThreadMode == EPhysicsReplicationMode::Resimulation && Status.bSimulatingPhysics;
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasComponent"), WorldIndex), Status.bHasComponent ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasPhysicsThreadHalf"), WorldIndex), Status.bHasPhysicsThreadHalf ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("ReplicationMode"), WorldIndex), static_cast<int32>(Status.ReplicationMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("PhysicsThreadMode"), WorldIndex), static_cast<int32>(Status.PhysicsThreadMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("LocallyControlled"), WorldIndex), Status.bIsLocallyControlled ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Relaying"), WorldIndex), Status.bIsRelayingLocalInputs ? 1.0 : 0.0);
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), bAllHaveComponent,
		TEXT("in every world the mover's backend made a replicated network physics component with a physics thread half, an input history and a state history"));
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), bAllResimulation,
		FString::Printf(TEXT("in every world the pawn simulates physics in Resimulation mode on the game thread and on the physics thread (game thread modes %d, %d, %d; physics thread modes %d, %d, %d; Resimulation is %d)"),
			static_cast<int32>(Before[ServerWorld].ReplicationMode), static_cast<int32>(Before[OwnerWorld].ReplicationMode), static_cast<int32>(Before[ObserverWorld].ReplicationMode),
			static_cast<int32>(Before[ServerWorld].PhysicsThreadMode), static_cast<int32>(Before[OwnerWorld].PhysicsThreadMode), static_cast<int32>(Before[ObserverWorld].PhysicsThreadMode), static_cast<int32>(EPhysicsReplicationMode::Resimulation)));
	const FNetPhysConsumerMoverStatus& Server = Before[ServerWorld];
	const FNetPhysConsumerMoverStatus& Owner = Before[OwnerWorld];
	const FNetPhysConsumerMoverStatus& Observer = Before[ObserverWorld];
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), Server.LocalRole == ROLE_Authority && Owner.LocalRole == ROLE_AutonomousProxy && Observer.LocalRole == ROLE_SimulatedProxy,
		FString::Printf(TEXT("the pawn has local role %d on the server, %d on the owner and %d on the observer (authority 3, autonomous proxy 2 and simulated proxy 1 expected)"),
			static_cast<int32>(Server.LocalRole), static_cast<int32>(Owner.LocalRole), static_cast<int32>(Observer.LocalRole)));
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), !Server.bIsLocallyControlled && Owner.bIsLocallyControlled && !Observer.bIsLocallyControlled
		&& !Server.bPhysicsThreadIsLocallyControlled && Owner.bPhysicsThreadIsLocallyControlled && !Observer.bPhysicsThreadIsLocallyControlled
		&& Server.bPhysicsThreadIsServer && !Owner.bPhysicsThreadIsServer && !Observer.bPhysicsThreadIsServer,
		FString::Printf(TEXT("the component is locally controlled on the owner alone, on both threads, and its physics thread half is the server's on the server alone (game thread %d, %d, %d; physics thread %d, %d, %d; is server %d, %d, %d)"),
			Server.bIsLocallyControlled, Owner.bIsLocallyControlled, Observer.bIsLocallyControlled, Server.bPhysicsThreadIsLocallyControlled, Owner.bPhysicsThreadIsLocallyControlled, Observer.bPhysicsThreadIsLocallyControlled,
			Server.bPhysicsThreadIsServer, Owner.bPhysicsThreadIsServer, Observer.bPhysicsThreadIsServer));
	Check(*ConsumerEngine::MakeId(Id, TEXT("5")), !Server.bIsRelayingLocalInputs && !Owner.bIsRelayingLocalInputs && !Observer.bIsRelayingLocalInputs,
		FString::Printf(TEXT("no world relays local inputs for a pawn a player controls (server %d, owner %d, observer %d)"), Server.bIsRelayingLocalInputs, Owner.bIsRelayingLocalInputs, Observer.bIsRelayingLocalInputs));

	/** The owner holds a direction for two seconds: who produces the input, and who uses it. */
	constexpr int32 NumFrames = 60;
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D(1.0, 0.0));
	Fixture.TickFrames(NumFrames);
	FNetPhysConsumerMoverStatus After[NumWorlds];
	int32 NumSteps[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		After[WorldIndex] = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
		NumSteps[WorldIndex] = FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(WorldIndex)) - SolverFramesBefore[WorldIndex];
		LogValue(*ConsumerEngine::MakeKey(TEXT("Steps"), WorldIndex), NumSteps[WorldIndex]);
		LogValue(*ConsumerEngine::MakeKey(TEXT("LastUsedMoveX"), WorldIndex), After[WorldIndex].LastUsedMoveX);
	}
	const int32 ServerProduced = After[ServerWorld].NumProducedInputs - Server.NumProducedInputs;
	const int32 OwnerProduced = After[OwnerWorld].NumProducedInputs - Owner.NumProducedInputs;
	const int32 ObserverProduced = After[ObserverWorld].NumProducedInputs - Observer.NumProducedInputs;
	Check(*ConsumerEngine::MakeId(Id, TEXT("6")), NumSteps[OwnerWorld] > 0 && OwnerProduced == NumSteps[OwnerWorld] && ServerProduced == 0 && ObserverProduced == 0,
		FString::Printf(TEXT("over %d steps the owner's pawn produced %d inputs, the server's %d and the observer's %d (one per step on the owner and none elsewhere expected)"), NumSteps[OwnerWorld], OwnerProduced, ServerProduced, ObserverProduced));
	Check(*ConsumerEngine::MakeId(Id, TEXT("7")), After[ServerWorld].bHasLastUsedInput && After[ServerWorld].LastUsedMoveX == 1.0 && After[ObserverWorld].bHasLastUsedInput && After[ObserverWorld].LastUsedMoveX == 1.0,
		FString::Printf(TEXT("two seconds into the hold the last input the mover used has move x %.2f on the server and %.2f on the observer (the owner's 1 expected on both)"), After[ServerWorld].LastUsedMoveX, After[ObserverWorld].LastUsedMoveX));
	const double ServerTravelCm = After[ServerWorld].Location.X - Server.Location.X;
	Check(*ConsumerEngine::MakeId(Id, TEXT("8")), ServerTravelCm >= 500.0,
		FString::Printf(TEXT("the server's mover walked %.1f cm on the owner's input (500 cm or more expected)"), ServerTravelCm));
	const int32 ServerPhysicsRollbacks = After[ServerWorld].NumPhysicsThreadRollbacks - Server.NumPhysicsThreadRollbacks;
	const int32 ServerGameRollbacks = After[ServerWorld].NumGameThreadRollbacks - Server.NumGameThreadRollbacks;
	Check(*ConsumerEngine::MakeId(Id, TEXT("9")), ServerPhysicsRollbacks == 0 && ServerGameRollbacks == 0 && Fixture.GetRecorder().NumResims(ServerWorld) == 0,
		FString::Printf(TEXT("the server's simulation was told of %d rollbacks on the physics thread and %d on the game thread (none expected: a server never rewinds)"), ServerPhysicsRollbacks, ServerGameRollbacks));

	MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
	Fixture.TickFrames(60);
	LogMover(TEXT("End"), Mover);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverSpec::RunWalk(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-02");
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(-1000.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Mover, TEXT("Mover"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	LogValue(TEXT("SetupResims.Owner"), OwnerResimsBefore);
	LogValue(TEXT("SetupResims.Observer"), ObserverResimsBefore);
	const FNetPhysConsumerMoverStatus ServerStart = MoverStand::GetStatus(Fixture, Mover, ServerWorld);
	FVector DrawnRest[NumWorlds];
	int32 FirstMoveFrames[NumWorlds] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		DrawnRest[WorldIndex] = MoverStand::GetStatus(Fixture, Mover, WorldIndex).Location;
	}

	/** One second of press, two of steady, one of release and three of tail. */
	struct FPhase
	{
		const TCHAR* Name;
		int32 NumFrames;
		double MoveX;
	};
	const FPhase Phases[] = { { TEXT("press"), 30, 1.0 }, { TEXT("steady"), 60, 1.0 }, { TEXT("release"), 30, 0.0 }, { TEXT("tail"), 90, 0.0 } };
	int32 FrameIndex = 0;
	for (const FPhase& Phase : Phases)
	{
		Scenario.BeginPhase(Phase.Name);
		MoverStand::SetMoveInput(Fixture, Mover, FVector2D(Phase.MoveX, 0.0));
		for (int32 PhaseFrame = 0; PhaseFrame < Phase.NumFrames; ++PhaseFrame, ++FrameIndex)
		{
			Scenario.Tick(1);
			for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
			{
				if (FirstMoveFrames[WorldIndex] == INDEX_NONE && FVector::Dist2D(MoverStand::GetStatus(Fixture, Mover, WorldIndex).Location, DrawnRest[WorldIndex]) >= 1.0)
				{
					FirstMoveFrames[WorldIndex] = FrameIndex;
				}
			}
		}
	}
	Scenario.EndPhase();
	LogMover(TEXT("End"), Mover);
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstMoveFrame"), WorldIndex), FirstMoveFrames[WorldIndex]);
	}

	const double ServerTravelCm = MoverStand::GetStatus(Fixture, Mover, ServerWorld).Location.X - ServerStart.Location.X;
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), ServerTravelCm >= 500.0 && FirstMoveFrames[ServerWorld] != INDEX_NONE, FString::Printf(TEXT("the server's mover walked %.1f cm (500 cm or more expected)"), ServerTravelCm)))
	{
		return;
	}
	/** The lag one way and the buffer the tick offset keeps, 90 ms at 30 Hz. */
	const int32 MaxDelayFrames = static_cast<int32>(Fixture.GetLagFrames()) + 3;
	const int32 ObserverDelay = FirstMoveFrames[ObserverWorld] - FirstMoveFrames[ServerWorld];
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), FirstMoveFrames[ObserverWorld] != INDEX_NONE && ObserverDelay <= MaxDelayFrames,
		FString::Printf(TEXT("the observer shows the mover's start %d engine frames after the server does (at most %d expected: the lag and the buffer)"), ObserverDelay, MaxDelayFrames));
	const int32 OwnerLead = FirstMoveFrames[ServerWorld] - FirstMoveFrames[OwnerWorld];
	LogValue(TEXT("OwnerLeadFrames"), OwnerLead);
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), FirstMoveFrames[OwnerWorld] != INDEX_NONE && FirstMoveFrames[OwnerWorld] <= 2,
		FString::Printf(TEXT("the owner shows its mover's start on engine frame %d of the press (within 2 expected: its own input is predicted, not waited for)"), FirstMoveFrames[OwnerWorld]));

	FNetPhysScenarioReport SteadyOwner;
	FNetPhysScenarioReport SteadyObserver;
	Scenario.GetReport(TEXT("steady"), ConsumerEngine::OwnerClient, SteadyOwner);
	Scenario.GetReport(TEXT("steady"), ConsumerEngine::ObserverClient, SteadyObserver);
	LogValue(TEXT("SteadyResims.Owner"), SteadyOwner.NumResims);
	LogValue(TEXT("SteadyResims.Observer"), SteadyObserver.NumResims);
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), SteadyOwner.NumResims == 0 && SteadyObserver.NumResims == 0,
		FString::Printf(TEXT("while the direction was held steady the owner resimulated %d times and the observer %d times (none expected: nothing changes)"), SteadyOwner.NumResims, SteadyObserver.NumResims));
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), NumOwnerResims == 0,
		FString::Printf(TEXT("the owner resimulated %d times over the walk (none expected: it predicts its own input on a flat floor)"), NumOwnerResims));
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	const double OwnerFirstBeliefCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::First);
	LogValue(TEXT("OwnerFirstBeliefCm"), OwnerFirstBeliefCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("5")), OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the owner's first simulation of a server frame has the mover at most %.2f cm from where the server puts it on that frame (at most %.0f cm expected)"), OwnerFirstBeliefCm, ConsumerEngine::RestCm));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("6")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverSpec::RunJump(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-03a");
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysConsumerMoverStatus Before[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Before[WorldIndex] = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ResimsBefore[NumWorlds] = { Recorder.NumResims(ServerWorld), Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	ANetPhysConsumerMoverPawn* OwnerPawn = MoverStand::FindPawn(Fixture, Mover, OwnerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), OwnerPawn != nullptr, TEXT("the owner has its pawn")))
	{
		return;
	}
	OwnerPawn->PressJump();
	FWorldTrace Traces[NumWorlds];
	TickAndTrace(Mover, 120, 0, Before[ServerWorld].Location, Traces);
	LogMover(TEXT("End"), Mover);
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstFallingFrame"), WorldIndex), Traces[WorldIndex].FirstFallingFrame);
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstLandedFrame"), WorldIndex), Traces[WorldIndex].FirstLandedFrame);
		LogValue(*ConsumerEngine::MakeKey(TEXT("DrawnApexCm"), WorldIndex), Traces[WorldIndex].MaxZ - Before[WorldIndex].Location.Z);
	}

	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	double ServerMinZ = 0.0;
	double ServerMaxZ = 0.0;
	const bool bHasRange = ConsumerEngine::FindServerHeightRange(Recorder, Mover, StartFrame, LatestFrame, ServerMinZ, ServerMaxZ);
	const double ApexCm = ServerMaxZ - Before[ServerWorld].Location.Z;
	LogValue(TEXT("ServerApexCm"), ApexCm);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), bHasRange && Traces[ServerWorld].FirstFallingFrame != INDEX_NONE && Traces[ServerWorld].FirstLandedFrame != INDEX_NONE,
		FString::Printf(TEXT("the server's mover left the walking mode on engine frame %d after the press and was back in it on frame %d (both expected)"), Traces[ServerWorld].FirstFallingFrame, Traces[ServerWorld].FirstLandedFrame)))
	{
		return;
	}
	/** A jump of 700 cm/s under 980 cm/s^2 rises 250 cm; a step of 1/30 s is 23 cm of that at take-off. */
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), ApexCm >= 225.0 && ApexCm <= 275.0,
		FString::Printf(TEXT("the server's mover rose %.1f cm (250 cm within 25 cm expected: 700 cm/s under gravity)"), ApexCm));

	bool bOneJumpEach = true;
	bool bOneLandingEach = true;
	int32 NumJumps[NumWorlds];
	int32 NumLandings[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysConsumerMoverStatus Status = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
		NumJumps[WorldIndex] = Status.NumJumps - Before[WorldIndex].NumJumps;
		NumLandings[WorldIndex] = Status.NumLandings - Before[WorldIndex].NumLandings;
		bOneJumpEach &= NumJumps[WorldIndex] == 1;
		bOneLandingEach &= NumLandings[WorldIndex] == 1;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), bOneJumpEach,
		FString::Printf(TEXT("the game thread was told of %d jumps on the server, %d on the owner and %d on the observer (one each expected)"), NumJumps[ServerWorld], NumJumps[OwnerWorld], NumJumps[ObserverWorld]));
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), bOneLandingEach,
		FString::Printf(TEXT("the game thread was told of %d landings on the server, %d on the owner and %d on the observer (one each expected)"), NumLandings[ServerWorld], NumLandings[OwnerWorld], NumLandings[ObserverWorld]));

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - ResimsBefore[OwnerWorld];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - ResimsBefore[ObserverWorld];
	const double OwnerFirstBeliefCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::First);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerFirstBeliefCm"), OwnerFirstBeliefCm);
	LogValue(TEXT("ObserverFirstBeliefCm"), ConsumerEngine::MeasureError(Recorder, ObserverWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::First));
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), NumOwnerResims == 0 && OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the owner resimulated %d times and its first simulation of a server frame has the mover at most %.2f cm from the server's (no resimulation and at most %.0f cm expected: it predicts its own jump)"), NumOwnerResims, OwnerFirstBeliefCm, ConsumerEngine::RestCm));
	Check(*ConsumerEngine::MakeId(Id, TEXT("5")), Traces[ObserverWorld].FirstFallingFrame != INDEX_NONE && Traces[ObserverWorld].FirstLandedFrame != INDEX_NONE && Traces[ObserverWorld].MaxZ - Before[ObserverWorld].Location.Z >= 200.0,
		FString::Printf(TEXT("the observer shows the mover leave the walking mode on engine frame %d, rise %.1f cm and land on frame %d (a jump of 200 cm or more expected)"),
			Traces[ObserverWorld].FirstFallingFrame, Traces[ObserverWorld].MaxZ - Before[ObserverWorld].Location.Z, Traces[ObserverWorld].FirstLandedFrame));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("6")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverSpec::RunLedge(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-03b");
	/** A kinematic block a metre high and three metres square stands on the floor; the character starts on its middle. */
	constexpr double BlockTopZ = 100.0;
	FNetPhysBodyId Mover;
	FNetPhysBodyId Block;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, BlockTopZ + MoverStand::SpawnZ), [&Block](IHost& Host)
	{
		FNetPhysBodyParams BlockParams;
		BlockParams.bSimulatePhysics = false;
		BlockParams.HalfExtent = FVector(150.0, 150.0, 50.0);
		BlockParams.Location = FVector(0.0, 0.0, 50.0);
		Block = Host.SpawnBody(BlockParams);
	}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysConsumerMoverStatus Before[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Before[WorldIndex] = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
	}
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), FMath::Abs(Before[ServerWorld].Location.Z - (BlockTopZ + MoverStand::StandZ)) <= 2.0,
		FString::Printf(TEXT("the server's mover stands on the block with its centre at height %.1f (%.1f within 2 cm expected)"), Before[ServerWorld].Location.Z, BlockTopZ + MoverStand::StandZ)))
	{
		return;
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	/** The owner walks along X for a second, which takes the character over the edge, and lets go. */
	FWorldTrace Traces[NumWorlds];
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D(1.0, 0.0));
	TickAndTrace(Mover, 30, 0, Before[ServerWorld].Location, Traces);
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
	TickAndTrace(Mover, 120, 30, Before[ServerWorld].Location, Traces);
	LogMover(TEXT("End"), Mover);
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstFallingFrame"), WorldIndex), Traces[WorldIndex].FirstFallingFrame);
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstLandedFrame"), WorldIndex), Traces[WorldIndex].FirstLandedFrame);
	}

	const FNetPhysConsumerMoverStatus ServerEnd = MoverStand::GetStatus(Fixture, Mover, ServerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), Traces[ServerWorld].FirstFallingFrame != INDEX_NONE && Traces[ServerWorld].FirstLandedFrame != INDEX_NONE && ServerEnd.Location.X > 150.0,
		FString::Printf(TEXT("the server's mover went into the falling mode on engine frame %d, was back in the walking mode on frame %d and ends at x %.1f (a fall, a landing and an end past the edge at x 150 expected)"),
			Traces[ServerWorld].FirstFallingFrame, Traces[ServerWorld].FirstLandedFrame, ServerEnd.Location.X)))
	{
		return;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), ServerEnd.MovementMode == DefaultModeNames::Walking && FMath::Abs(ServerEnd.Location.Z - MoverStand::StandZ) <= 2.0,
		FString::Printf(TEXT("the server's mover ends in the mode '%s' with its centre at height %.1f (walking on the floor at %.1f within 2 cm expected)"), *ServerEnd.MovementMode.ToString(), ServerEnd.Location.Z, MoverStand::StandZ));
	bool bSameModes = true;
	bool bOneLandingEach = true;
	int32 NumLandings[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysConsumerMoverStatus Status = MoverStand::GetStatus(Fixture, Mover, WorldIndex);
		NumLandings[WorldIndex] = Status.NumLandings - Before[WorldIndex].NumLandings;
		bOneLandingEach &= NumLandings[WorldIndex] == 1;
		bSameModes &= Traces[WorldIndex].FirstFallingFrame != INDEX_NONE && Traces[WorldIndex].FirstLandedFrame != INDEX_NONE && Status.MovementMode == DefaultModeNames::Walking;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), bSameModes,
		FString::Printf(TEXT("every world shows the fall and the landing: falling from engine frames %d, %d, %d and walking again from %d, %d, %d on server, owner and observer"),
			Traces[ServerWorld].FirstFallingFrame, Traces[OwnerWorld].FirstFallingFrame, Traces[ObserverWorld].FirstFallingFrame, Traces[ServerWorld].FirstLandedFrame, Traces[OwnerWorld].FirstLandedFrame, Traces[ObserverWorld].FirstLandedFrame));
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), bOneLandingEach,
		FString::Printf(TEXT("the game thread was told of %d landings on the server, %d on the owner and %d on the observer (one each expected)"), NumLandings[ServerWorld], NumLandings[OwnerWorld], NumLandings[ObserverWorld]));
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	const double OwnerFirstBeliefCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::First);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	LogValue(TEXT("OwnerFirstBeliefCm"), OwnerFirstBeliefCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), NumOwnerResims == 0 && OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the owner resimulated %d times and its first simulation of a server frame has the mover at most %.2f cm from the server's (no resimulation and at most %.0f cm expected: it predicts its own walk and fall)"), NumOwnerResims, OwnerFirstBeliefCm, ConsumerEngine::RestCm));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("5")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverSpec::RunQuietSpawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** No warning is declared: the case fails on any warning a world logs between the spawn and the owner's first input. */
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover, INDEX_NONE))
	{
		return;
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.TickFrames(30);
	LogMover(TEXT("End"), Mover);
	bool bAllWalking = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		bAllWalking &= MoverStand::GetStatus(Fixture, Mover, WorldIndex).MovementMode == DefaultModeNames::Walking;
	}
	Check(TEXT("CON-MOV-10.1"), bAllWalking, TEXT("a second after the set-up every world has the mover standing in the walking mode"));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
