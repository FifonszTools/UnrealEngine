// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DefaultMovementSet/InstantMovementEffects/BasicInstantMovementEffects.h"
#include "DefaultMovementSet/LayeredMoves/LaunchMove.h"
#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "MoverSimulationTypes.h"
#include "MoverTypes.h"
#include "NetPhysConsumerEngineStand.h"
#include "NetPhysConsumerMoverStand.h"
#include "NetPhysTestSpec.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, the Chaos Mover character on the actor path: a mode change, a simulated prop in its way, forced resimulations, an instant effect and a layered move, the simulation set inactive, and possession changes. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerMoverMoreSpec, "Consumer.Engine.Mover", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a prop case judges. */
	enum class EPropJudge : uint8
	{
		Converges,
		Storm,
	};

	/** What a forced resimulation case judges. */
	enum class EResimJudge : uint8
	{
		/** One request on each client: the resimulations it gives and the rollbacks the backend is told of on the game thread. */
		RollbackCounts,
		/** One request on each client: the rollbacks the simulation is told of on the physics thread. */
		PhysicsThreadRollbacks,
		/** A request every second frame for ten seconds: the owner stays where the server is. */
		Equality,
	};

	FNetPhysConsumerMoverStatus GetStatus(UE::NetPhysics::Tests::FNetPhysBodyId Mover, int32 WorldIndex);
	/** Checks Id: the character is within the rest bound of the server's on both clients over the last ten server frames. */
	void CheckMoverConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Mover);
	/** Logs under Tag where every world has the character, its mode and the rollbacks and resimulations so far. */
	void LogMover(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Mover);
	/** The first server frame in the range whose step moved the body by JumpCm or more in one world; INDEX_NONE without one. OutNumJumps counts such frames. */
	int32 FindJumpFrame(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex, UE::NetPhysics::Tests::ENetPhysPass Pass, double JumpCm, int32 FromServerFrame, int32 ToServerFrame, int32& OutNumJumps) const;

	void RunModeChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunProp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPropJudge Judge);
	void RunForcedResims(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EResimJudge Judge);
	void RunTeleportEffect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bServerQueuesToo);
	void RunLaunchMove(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeHeight);
	/** Ticks until the server is about to simulate the server frame the owner was about to simulate when the case began waiting; false when it is not within 30 engine frames. */
	bool TickUntilServerReaches(int32 ServerFrame);
	void RunInactive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunPossession(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunStandalone(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = UE::NetPhysics::Tests::ConsumerEngine::OwnerClient;
	static constexpr int32 ObserverClient = UE::NetPhysics::Tests::ConsumerEngine::ObserverClient;
	static constexpr int32 ServerWorld = UE::NetPhysics::Tests::ConsumerEngine::ServerWorld;
	static constexpr int32 OwnerWorld = UE::NetPhysics::Tests::ConsumerEngine::OwnerWorld;
	static constexpr int32 ObserverWorld = UE::NetPhysics::Tests::ConsumerEngine::ObserverWorld;
	static constexpr int32 NumWorlds = UE::NetPhysics::Tests::ConsumerEngine::NumWorlds;
	/** How many frames back a forced resimulation starts: inside the frames a client has server states for. */
	static constexpr int32 ResimDepth = 12;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerMoverMoreSpec)

void FNetPhysConsumerMoverMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CON-MOV-04 Mode change the owner queues: flying and back to the floor"), [this, Context]()
		{
			RunModeChange(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-05a Character walks into a predicted box"), [this, Context]()
		{
			RunProp(Context, TEXT("CON-MOV-05a"), EPropJudge::Converges);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-05b Character walking into a predicted box costs no resimulation storm"), [this, Context]()
		{
			RunProp(Context, TEXT("CON-MOV-05b"), EPropJudge::Storm);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-06a One forced resimulation is one rollback on the game thread"), [this, Context]()
		{
			RunForcedResims(Context, TEXT("CON-MOV-06a"), EResimJudge::RollbackCounts);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-06c One forced resimulation is one rollback on the physics thread"), [this, Context]()
		{
			RunForcedResims(Context, TEXT("CON-MOV-06c"), EResimJudge::PhysicsThreadRollbacks);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-06b Forced resims every 2 frames while the character walks back and forth"), [this, Context]()
		{
			RunForcedResims(Context, TEXT("CON-MOV-06b"), EResimJudge::Equality);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-07a Teleport effect the owner predicts and the server performs on the same frame"), [this, Context]()
		{
			RunTeleportEffect(Context, TEXT("CON-MOV-07a"), /*bServerQueuesToo*/ true);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-07c Teleport effect only the owner queues is undone"), [this, Context]()
		{
			RunTeleportEffect(Context, TEXT("CON-MOV-07c"), /*bServerQueuesToo*/ false);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-07b Launch layered move the owner predicts and the server performs on the same frame"), [this, Context]()
		{
			RunLaunchMove(Context, TEXT("CON-MOV-07b"), /*bJudgeHeight*/ false);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-07d Launch layered move lifts the character as its velocity says"), [this, Context]()
		{
			RunLaunchMove(Context, TEXT("CON-MOV-07d"), /*bJudgeHeight*/ true);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-08 Simulation set inactive and active again"), [this, Context]()
		{
			RunInactive(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-09 Relaying follows possession"), [this, Context]()
		{
			RunPossession(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MOV-11 Standalone world: the character moves without a network physics component"), [this, Context]()
		{
			RunStandalone(Context);
		}, ENetPhysHostCapability::ActorClass);
	});
}

FNetPhysConsumerMoverStatus FNetPhysConsumerMoverMoreSpec::GetStatus(UE::NetPhysics::Tests::FNetPhysBodyId Mover, int32 WorldIndex)
{
	return UE::NetPhysics::Tests::MoverStand::GetStatus(Fixture, Mover, WorldIndex);
}

void FNetPhysConsumerMoverMoreSpec::CheckMoverConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Mover)
{
	using namespace UE::NetPhysics::Tests;

	const double OwnerCm = ConsumerEngine::MeasureRestError(Fixture.GetRecorder(), OwnerWorld, Mover);
	const double ObserverCm = ConsumerEngine::MeasureRestError(Fixture.GetRecorder(), ObserverWorld, Mover);
	LogValue(TEXT("Rest.OwnerCm"), OwnerCm);
	LogValue(TEXT("Rest.ObserverCm"), ObserverCm);
	Check(*Id, OwnerCm >= 0.0 && ObserverCm >= 0.0 && OwnerCm <= ConsumerEngine::RestCm && ObserverCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("over the last ten server frames the mover is at most %.2f cm from the server's on the owner and %.2f cm on the observer (at most %.0f cm expected)"), OwnerCm, ObserverCm, ConsumerEngine::RestCm));
}

void FNetPhysConsumerMoverMoreSpec::LogMover(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Mover)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysConsumerMoverStatus Status = GetStatus(Mover, WorldIndex);
		const FString Prefix = FString::Printf(TEXT("%s.%s"), Tag, ConsumerEngine::GetWorldName(WorldIndex));
		LogValue(*(Prefix + TEXT(".X")), Status.Location.X);
		LogValue(*(Prefix + TEXT(".Z")), Status.Location.Z);
		LogValue(*(Prefix + TEXT(".Mode")), MoverStand::GetModeNumber(Status.MovementMode));
		LogValue(*(Prefix + TEXT(".PhysicsThreadRollbacks")), Status.NumPhysicsThreadRollbacks);
		LogValue(*(Prefix + TEXT(".GameThreadRollbacks")), Status.NumGameThreadRollbacks);
		LogValue(*(Prefix + TEXT(".Resims")), Fixture.GetRecorder().NumResims(WorldIndex));
	}
}

int32 FNetPhysConsumerMoverMoreSpec::FindJumpFrame(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex, UE::NetPhysics::Tests::ENetPhysPass Pass, double JumpCm, int32 FromServerFrame, int32 ToServerFrame, int32& OutNumJumps) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	int32 FirstFrame = INDEX_NONE;
	OutNumJumps = 0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame < ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame + 1, Pass, NextRow) && FVector::Dist(NextRow.Position, Row.Position) >= JumpCm)
		{
			++OutNumJumps;
			FirstFrame = FirstFrame == INDEX_NONE ? ServerFrame : FirstFrame;
		}
	}
	return FirstFrame;
}

void FNetPhysConsumerMoverMoreSpec::RunModeChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-04");
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const FNetPhysConsumerMoverStatus ServerStart = GetStatus(Mover, ServerWorld);
	ANetPhysConsumerMoverPawn* OwnerPawn = MoverStand::FindPawn(Fixture, Mover, OwnerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), OwnerPawn != nullptr, TEXT("the owner has its pawn")))
	{
		return;
	}
	CA_ASSUME(OwnerPawn != nullptr);

	/** The owner queues the flying mode and flies along X for a second. */
	{
		FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(OwnerWorld));
		OwnerPawn->GetMover()->QueueNextMode(DefaultModeNames::Flying);
	}
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D(1.0, 0.0));
	int32 FirstFlyingFrames[NumWorlds] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	for (int32 FrameIndex = 0; FrameIndex < 30; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			if (FirstFlyingFrames[WorldIndex] == INDEX_NONE && GetStatus(Mover, WorldIndex).MovementMode == DefaultModeNames::Flying)
			{
				FirstFlyingFrames[WorldIndex] = FrameIndex;
			}
		}
	}
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
	Fixture.TickFrames(30);
	FNetPhysConsumerMoverStatus Flying[NumWorlds];
	bool bAllFlying = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Flying[WorldIndex] = GetStatus(Mover, WorldIndex);
		bAllFlying &= Flying[WorldIndex].MovementMode == DefaultModeNames::Flying && FirstFlyingFrames[WorldIndex] != INDEX_NONE;
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstFlyingFrame"), WorldIndex), FirstFlyingFrames[WorldIndex]);
	}
	LogMover(TEXT("Flying"), Mover);
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), bAllFlying,
		FString::Printf(TEXT("two seconds after the owner queued it every world has the mover in the flying mode (modes '%s', '%s', '%s'; first seen on engine frames %d, %d, %d)"),
			*Flying[ServerWorld].MovementMode.ToString(), *Flying[OwnerWorld].MovementMode.ToString(), *Flying[ObserverWorld].MovementMode.ToString(), FirstFlyingFrames[ServerWorld], FirstFlyingFrames[OwnerWorld], FirstFlyingFrames[ObserverWorld]));
	const int32 MaxDelayFrames = static_cast<int32>(Fixture.GetLagFrames()) + 3;
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), FirstFlyingFrames[OwnerWorld] != INDEX_NONE && FirstFlyingFrames[OwnerWorld] <= 2 && FirstFlyingFrames[ObserverWorld] - FirstFlyingFrames[ServerWorld] <= MaxDelayFrames,
		FString::Printf(TEXT("the owner shows the flying mode on engine frame %d after it queued it and the observer %d frames after the server (within 2 frames, and within the lag and the buffer of %d frames, expected)"),
			FirstFlyingFrames[OwnerWorld], FirstFlyingFrames[ObserverWorld] - FirstFlyingFrames[ServerWorld], MaxDelayFrames));
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), Flying[ServerWorld].Location.X - ServerStart.Location.X >= 100.0,
		FString::Printf(TEXT("the server's mover flew %.1f cm along the owner's input (100 cm or more expected)"), Flying[ServerWorld].Location.X - ServerStart.Location.X));

	/** The owner queues the falling mode: the character drops to the floor it hovers over and walks again. */
	{
		FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(OwnerWorld));
		OwnerPawn->GetMover()->QueueNextMode(DefaultModeNames::Falling);
	}
	Fixture.TickFrames(90);
	bool bAllWalking = true;
	FNetPhysConsumerMoverStatus End[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		End[WorldIndex] = GetStatus(Mover, WorldIndex);
		bAllWalking &= End[WorldIndex].MovementMode == DefaultModeNames::Walking;
	}
	LogMover(TEXT("End"), Mover);
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), bAllWalking,
		FString::Printf(TEXT("three seconds after the owner queued the falling mode every world has the mover in the walking mode (modes '%s', '%s', '%s')"),
			*End[ServerWorld].MovementMode.ToString(), *End[OwnerWorld].MovementMode.ToString(), *End[ObserverWorld].MovementMode.ToString()));
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	const double OwnerFirstBeliefCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::First);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("OwnerFirstBeliefCm"), OwnerFirstBeliefCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("5")), NumOwnerResims == 0 && OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the owner resimulated %d times and its first simulation of a server frame has the mover at most %.2f cm from the server's (no resimulation and at most %.0f cm expected: it predicts its own mode changes)"), NumOwnerResims, OwnerFirstBeliefCm, ConsumerEngine::RestCm));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("6")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverMoreSpec::RunProp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPropJudge Judge)
{
	using namespace UE::NetPhysics::Tests;

	/** A predicted box of 100 kg rests on the floor two metres ahead of the character. */
	FNetPhysBodyId Mover;
	FNetPhysBodyId Box;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [&Box](IHost& Host)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.Location = FVector(200.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
		Box = Host.SpawnBody(BoxParams);
	}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysStateRow BoxStart;
	ConsumerEngine::FindLatestState(Recorder, ServerWorld, Box, BoxStart);
	const int32 ResimsBefore[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	/** The owner walks into the box for two seconds, lets go, and the scene has three seconds to rest. */
	constexpr int32 NumPushFrames = 60;
	constexpr int32 NumRestFrames = 90;
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D(1.0, 0.0));
	Fixture.TickFrames(NumPushFrames);
	const int32 PushResims[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld) - ResimsBefore[OwnerWorld], Recorder.NumResims(ObserverWorld) - ResimsBefore[ObserverWorld] };
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
	Fixture.TickFrames(NumRestFrames);
	const int32 RestResims[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld) - ResimsBefore[OwnerWorld] - PushResims[OwnerWorld], Recorder.NumResims(ObserverWorld) - ResimsBefore[ObserverWorld] - PushResims[ObserverWorld] };
	LogMover(TEXT("End"), Mover);
	FNetPhysStateRow BoxEnd;
	ConsumerEngine::FindLatestState(Recorder, ServerWorld, Box, BoxEnd);
	const double BoxTravelCm = BoxEnd.Position.X - BoxStart.Position.X;
	LogValue(TEXT("ServerBoxTravelCm"), BoxTravelCm);
	LogValue(TEXT("PushResims.Owner"), PushResims[OwnerWorld]);
	LogValue(TEXT("PushResims.Observer"), PushResims[ObserverWorld]);
	LogValue(TEXT("RestResims.Owner"), RestResims[OwnerWorld]);
	LogValue(TEXT("RestResims.Observer"), RestResims[ObserverWorld]);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), BoxTravelCm >= 50.0, FString::Printf(TEXT("on the server the character pushed the box %.1f cm along its way (50 cm or more expected)"), BoxTravelCm)))
	{
		return;
	}
	if (Judge == EPropJudge::Storm)
	{
		const double WorstRate = FMath::Max(FMath::Max(PushResims[OwnerWorld], PushResims[ObserverWorld]) / (NumPushFrames * static_cast<double>(Fixture.GetStepSeconds())), FMath::Max(RestResims[OwnerWorld], RestResims[ObserverWorld]) / (NumRestFrames * static_cast<double>(Fixture.GetStepSeconds())));
		LogValue(TEXT("WorstResimsPerSecond"), WorstRate);
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), WorstRate <= ConsumerEngine::StormResimsPerSecond,
			FString::Printf(TEXT("the owner resimulated %d times and the observer %d times in the two seconds of the push, and %d and %d times in the three seconds after it (at most %.0f per second in either stage expected: no resimulation storm)"),
				PushResims[OwnerWorld], PushResims[ObserverWorld], RestResims[OwnerWorld], RestResims[ObserverWorld], ConsumerEngine::StormResimsPerSecond));
	}
	else
	{
		const double BoxOwnerCm = ConsumerEngine::MeasureRestError(Recorder, OwnerWorld, Box);
		const double BoxObserverCm = ConsumerEngine::MeasureRestError(Recorder, ObserverWorld, Box);
		LogValue(TEXT("Rest.Box.OwnerCm"), BoxOwnerCm);
		LogValue(TEXT("Rest.Box.ObserverCm"), BoxObserverCm);
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), BoxOwnerCm >= 0.0 && BoxObserverCm >= 0.0 && BoxOwnerCm <= ConsumerEngine::RestCm && BoxObserverCm <= ConsumerEngine::RestCm,
			FString::Printf(TEXT("three seconds after the push the box is at most %.2f cm from the server's on the owner and %.2f cm on the observer over the last ten server frames (at most %.0f cm expected)"), BoxOwnerCm, BoxObserverCm, ConsumerEngine::RestCm));
		CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("2")), Mover);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverMoreSpec::RunForcedResims(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EResimJudge Judge)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	if (Judge != EResimJudge::Equality)
	{
		/** The owner walks; once it walks steadily each client is asked for one resimulation, a second apart. */
		MoverStand::SetMoveInput(Fixture, Mover, FVector2D(1.0, 0.0));
		Fixture.TickFrames(30);
		const int32 Clients[] = { OwnerClient, ObserverClient };
		for (const int32 ClientIndex : Clients)
		{
			const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			const FNetPhysConsumerMoverStatus Before = GetStatus(Mover, WorldIndex);
			const int32 NumResimsBefore = Recorder.NumResims(WorldIndex);
			Fixture.RequestResim(Mover, ClientIndex, ResimDepth);
			Fixture.TickFrames(30);
			const FNetPhysConsumerMoverStatus After = GetStatus(Mover, WorldIndex);
			const int32 NumResims = Recorder.NumResims(WorldIndex) - NumResimsBefore;
			const int32 NumPhysicsRollbacks = After.NumPhysicsThreadRollbacks - Before.NumPhysicsThreadRollbacks;
			const int32 NumGameRollbacks = After.NumGameThreadRollbacks - Before.NumGameThreadRollbacks;
			LogValue(*ConsumerEngine::MakeKey(TEXT("Resims"), WorldIndex), NumResims);
			LogValue(*ConsumerEngine::MakeKey(TEXT("PhysicsThreadRollbacks"), WorldIndex), NumPhysicsRollbacks);
			LogValue(*ConsumerEngine::MakeKey(TEXT("GameThreadRollbacks"), WorldIndex), NumGameRollbacks);
			LogValue(*ConsumerEngine::MakeKey(TEXT("PhysicsThreadRollbacksBefore"), WorldIndex), Before.NumPhysicsThreadRollbacks);
			if (Judge == EResimJudge::RollbackCounts)
			{
				Check(*ConsumerEngine::MakeId(Id, ClientIndex == OwnerClient ? TEXT("1") : TEXT("2")), NumResims == 1 && NumGameRollbacks == 1,
					FString::Printf(TEXT("on the %s one request gave %d resimulations, and the mover's backend was told of %d rollbacks on the game thread (one each expected)"), ConsumerEngine::GetWorldName(WorldIndex), NumResims, NumGameRollbacks));
			}
			else
			{
				Check(*ConsumerEngine::MakeId(Id, ClientIndex == OwnerClient ? TEXT("1") : TEXT("2")), NumResims == 1 && NumPhysicsRollbacks == 1,
					FString::Printf(TEXT("on the %s one request gave %d resimulations of %d steps, and the mover's simulation was told of %d rollbacks on the physics thread (one expected)"), ConsumerEngine::GetWorldName(WorldIndex), NumResims, ResimDepth, NumPhysicsRollbacks));
			}
		}
		MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
		Fixture.TickFrames(90);
		LogMover(TEXT("End"), Mover);
		CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("3")), Mover);
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}

	/** The move input is held one way for a second and the other way for the next, for the ten seconds of the case. */
	constexpr int32 NumRequests = 150;
	const FNetPhysConsumerMoverStatus OwnerBefore = GetStatus(Mover, OwnerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	for (int32 RequestIndex = 0; RequestIndex < NumRequests; ++RequestIndex)
	{
		MoverStand::SetMoveInput(Fixture, Mover, FVector2D(((RequestIndex / 15) % 2) == 0 ? 1.0 : -1.0, 0.0));
		Fixture.RequestResim(Mover, OwnerClient, ResimDepth);
		Fixture.TickFrames(2);
	}
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(90);
	LogMover(TEXT("End"), Mover);
	const FNetPhysConsumerMoverStatus OwnerAfter = GetStatus(Mover, OwnerWorld);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 NumPhysicsRollbacks = OwnerAfter.NumPhysicsThreadRollbacks - OwnerBefore.NumPhysicsThreadRollbacks;
	const int32 NumGameRollbacks = OwnerAfter.NumGameThreadRollbacks - OwnerBefore.NumGameThreadRollbacks;
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("PhysicsThreadRollbacks"), NumPhysicsRollbacks);
	LogValue(TEXT("GameThreadRollbacks"), NumGameRollbacks);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Resims")), NumResims >= NumRequests - 5, FString::Printf(TEXT("%d requests two frames apart gave %d resimulations on the owner (at least %d expected)"), NumRequests, NumResims, NumRequests - 5)))
	{
		return;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), NumGameRollbacks == NumResims,
		FString::Printf(TEXT("over %d resimulations the owner's backend was told of %d rollbacks on the game thread (one per resimulation expected)"), NumResims, NumGameRollbacks));
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Mover.Index, StartFrame, LatestFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("MaxErrorCm"), ErrorCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), NumFramesCompared > 300 && ErrorCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("over %d server frames the owner's last belief of the mover is at most %.3f cm from the server's at the same server frame (at most %.0f cm expected: a resimulation replays the inputs of its steps)"), NumFramesCompared, ErrorCm, ConsumerEngine::RestCm));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("3")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

bool FNetPhysConsumerMoverMoreSpec::TickUntilServerReaches(int32 ServerFrame)
{
	const bool bReached = Fixture.TickUntil([this, ServerFrame]()
	{
		return Fixture.GetUpcomingServerFrame(ServerWorld) >= ServerFrame;
	}, 30);
	return bReached && Fixture.GetUpcomingServerFrame(ServerWorld) == ServerFrame;
}

void FNetPhysConsumerMoverMoreSpec::RunTeleportEffect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bServerQueuesToo)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const FNetPhysConsumerMoverStatus ServerStart = GetStatus(Mover, ServerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), MoverStand::FindPawn(Fixture, Mover, OwnerWorld) != nullptr && MoverStand::FindPawn(Fixture, Mover, ServerWorld) != nullptr, TEXT("the owner and the server have the pawn")))
	{
		return;
	}
	/** Game code queues a teleport five metres along X: on the owner, which predicts it, and in the first case on the server too once it is about to simulate the frame the owner queued it on, as code that reacts to the same input on every machine does. */
	const FVector Target(500.0, 0.0, MoverStand::StandZ);
	const auto QueueTeleport = [this, Mover, Target](int32 WorldIndex)
	{
		if (ANetPhysConsumerMoverPawn* Pawn = MoverStand::FindPawn(Fixture, Mover, WorldIndex))
		{
			FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
			const TSharedPtr<FTeleportEffect> Effect = MakeShared<FTeleportEffect>();
			Effect->TargetLocation = Target;
			Effect->bUseActorRotation = true;
			Pawn->GetMover()->QueueInstantMovementEffect(FQueueInstantMovementEffectParams(Effect));
		}
	};
	const int32 OwnerQueueFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	QueueTeleport(OwnerWorld);
	if (bServerQueuesToo)
	{
		if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup.Frame")), TickUntilServerReaches(OwnerQueueFrame),
			FString::Printf(TEXT("the server is about to simulate server frame %d, the frame the owner queued the effect on (%d frames after the case began)"), Fixture.GetUpcomingServerFrame(ServerWorld), OwnerQueueFrame - StartFrame)))
		{
			return;
		}
		QueueTeleport(ServerWorld);
	}
	Fixture.TickFrames(90);
	LogMover(TEXT("End"), Mover);
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	int32 NumJumps[NumWorlds] = { 0, 0, 0 };
	int32 JumpFrames[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		JumpFrames[WorldIndex] = FindJumpFrame(Mover, WorldIndex, ENetPhysPass::Last, 250.0, StartFrame - 5, LatestFrame, NumJumps[WorldIndex]);
		LogValue(*ConsumerEngine::MakeKey(TEXT("JumpFrameAfterOwnerQueue"), WorldIndex), JumpFrames[WorldIndex] != INDEX_NONE ? JumpFrames[WorldIndex] - OwnerQueueFrame : -1000.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Jumps"), WorldIndex), NumJumps[WorldIndex]);
	}
	int32 NumOwnerFirstJumps = 0;
	const int32 OwnerFirstJumpFrame = FindJumpFrame(Mover, OwnerWorld, ENetPhysPass::First, 250.0, StartFrame - 5, LatestFrame, NumOwnerFirstJumps);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const FNetPhysConsumerMoverStatus ServerEnd = GetStatus(Mover, ServerWorld);
	LogValue(TEXT("OwnerFirstBeliefJumpFrameAfterOwnerQueue"), OwnerFirstJumpFrame != INDEX_NONE ? OwnerFirstJumpFrame - OwnerQueueFrame : -1000.0);
	LogValue(TEXT("OwnerLeadFrames"), OwnerQueueFrame - StartFrame);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	if (!bServerQueuesToo)
	{
		/** The server is the authority: what only a client queued never happens there, and the client is put back. */
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), OwnerFirstJumpFrame != INDEX_NONE && NumJumps[ServerWorld] == 0 && FVector::Dist2D(ServerEnd.Location, ServerStart.Location) <= ConsumerEngine::RestCm,
			FString::Printf(TEXT("the owner first simulated the jump in the step of server frame %d after it queued the effect, and the server's mover jumped %d times and ends %.1f cm from where it stood (a predicted jump on the owner, none on the server, expected)"),
				OwnerFirstJumpFrame != INDEX_NONE ? OwnerFirstJumpFrame - OwnerQueueFrame : -1000, NumJumps[ServerWorld], FVector::Dist2D(ServerEnd.Location, ServerStart.Location)));
		Check(*ConsumerEngine::MakeId(Id, TEXT("2")), NumJumps[ObserverWorld] == 0, FString::Printf(TEXT("the observer's mover jumped %d times (none expected)"), NumJumps[ObserverWorld]));
		CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("3")), Mover);
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), JumpFrames[ServerWorld] != INDEX_NONE && FVector::Dist2D(ServerEnd.Location, Target) <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the server's mover ends %.1f cm from the place the effect names, having jumped in the step of server frame %d after the owner queued it (at the place, by one jump, expected)"),
			FVector::Dist2D(ServerEnd.Location, Target), JumpFrames[ServerWorld] != INDEX_NONE ? JumpFrames[ServerWorld] - OwnerQueueFrame : -1000)))
	{
		return;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), OwnerFirstJumpFrame == JumpFrames[ServerWorld],
		FString::Printf(TEXT("the owner first simulated the jump in the step of server frame %d after it queued the effect, the server in the step of frame %d (the same frame expected)"), OwnerFirstJumpFrame - OwnerQueueFrame, JumpFrames[ServerWorld] - OwnerQueueFrame));
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), NumJumps[ServerWorld] == 1 && NumJumps[OwnerWorld] == 1 && NumJumps[ObserverWorld] == 1 && JumpFrames[OwnerWorld] == JumpFrames[ServerWorld] && JumpFrames[ObserverWorld] == JumpFrames[ServerWorld],
		FString::Printf(TEXT("as every world believes it last, the mover jumped %d, %d and %d times on server, owner and observer, in the steps of server frames %d, %d and %d after the owner's queue (once each, on the server's frame, expected)"),
			NumJumps[ServerWorld], NumJumps[OwnerWorld], NumJumps[ObserverWorld], JumpFrames[ServerWorld] - OwnerQueueFrame, JumpFrames[OwnerWorld] - OwnerQueueFrame, JumpFrames[ObserverWorld] - OwnerQueueFrame));
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), NumOwnerResims == 0,
		FString::Printf(TEXT("the owner resimulated %d times (none expected: the server performed the teleport the owner predicted)"), NumOwnerResims));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("4")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverMoreSpec::RunLaunchMove(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeHeight)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const FNetPhysConsumerMoverStatus ServerStart = GetStatus(Mover, ServerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), MoverStand::FindPawn(Fixture, Mover, OwnerWorld) != nullptr && MoverStand::FindPawn(Fixture, Mover, ServerWorld) != nullptr, TEXT("the owner and the server have the pawn")))
	{
		return;
	}
	/** Game code queues a launch of 600 cm/s straight up into the falling mode: on the owner, which predicts it, and on the server once it is about to simulate the frame the owner queued it on. */
	constexpr double LaunchSpeed = 600.0;
	const auto QueueLaunch = [this, Mover](int32 WorldIndex)
	{
		if (ANetPhysConsumerMoverPawn* Pawn = MoverStand::FindPawn(Fixture, Mover, WorldIndex))
		{
			FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
			const TSharedPtr<FLayeredMove_Launch> Move = MakeShared<FLayeredMove_Launch>();
			Move->LaunchVelocity = FVector(0.0, 0.0, LaunchSpeed);
			Move->ForceMovementMode = DefaultModeNames::Falling;
			Pawn->GetMover()->QueueLayeredMove(FQueueLayeredMoveParams(Move));
		}
	};
	const int32 OwnerQueueFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	QueueLaunch(OwnerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup.Frame")), TickUntilServerReaches(OwnerQueueFrame),
		FString::Printf(TEXT("the server is about to simulate server frame %d, the frame the owner queued the move on (%d frames after the case began)"), Fixture.GetUpcomingServerFrame(ServerWorld), OwnerQueueFrame - StartFrame)))
	{
		return;
	}
	QueueLaunch(ServerWorld);
	Fixture.TickFrames(120);
	LogMover(TEXT("End"), Mover);
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	double ServerMinZ = 0.0;
	double ServerMaxZ = 0.0;
	const bool bHasRange = ConsumerEngine::FindServerHeightRange(Recorder, Mover, StartFrame, LatestFrame, ServerMinZ, ServerMaxZ);
	const double ApexCm = ServerMaxZ - ServerStart.Location.Z;
	/** 600 cm/s under 980 cm/s^2 rises 184 cm; a step of 1/30 s is 20 cm of that at take-off. */
	const double ExpectedApexCm = LaunchSpeed * LaunchSpeed / (2.0 * 980.0);
	LogValue(TEXT("ServerApexCm"), ApexCm);
	if (bJudgeHeight)
	{
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), bHasRange && FMath::Abs(ApexCm - ExpectedApexCm) <= 25.0,
			FString::Printf(TEXT("the server's mover rose %.1f cm on a launch of %.0f cm/s straight up (%.0f cm within 25 cm expected: the velocity of the launch under gravity)"), ApexCm, LaunchSpeed, ExpectedApexCm));
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), bHasRange && ApexCm >= 10.0, FString::Printf(TEXT("the server's mover rose %.1f cm on the launch (10 cm or more expected: the server performed it)"), ApexCm)))
	{
		return;
	}
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const double OwnerFirstBeliefCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::First);
	const double ObserverLastBeliefCm = ConsumerEngine::MeasureError(Recorder, ObserverWorld, Mover, StartFrame, LatestFrame, ENetPhysPass::Last);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	LogValue(TEXT("OwnerFirstBeliefCm"), OwnerFirstBeliefCm);
	LogValue(TEXT("ObserverLastBeliefCm"), ObserverLastBeliefCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), NumOwnerResims == 0 && OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the owner resimulated %d times and its first simulation of a server frame has the mover at most %.2f cm from the server's (no resimulation and at most %.0f cm expected: the server performed the launch the owner predicted)"), NumOwnerResims, OwnerFirstBeliefCm, ConsumerEngine::RestCm));
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), ObserverLastBeliefCm >= 0.0 && ObserverLastBeliefCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("the observer's last simulation of a server frame has the mover at most %.2f cm from the server's over the launch (at most %.0f cm expected: it has the launch on the server's frame)"), ObserverLastBeliefCm, ConsumerEngine::RestCm));
	bool bAllWalking = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		bAllWalking &= GetStatus(Mover, WorldIndex).MovementMode == DefaultModeNames::Walking;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), bAllWalking, TEXT("four seconds after the launch every world has the mover back in the walking mode"));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("4")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverMoreSpec::RunInactive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-08");
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** Every machine cedes the movement to another party, as a cutscene does, and takes it back a second later. */
	const auto SetOperationalMode = [this, Mover](EMoverOperationalMode Mode)
	{
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			if (ANetPhysConsumerMoverPawn* Pawn = MoverStand::FindPawn(Fixture, Mover, WorldIndex))
			{
				FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
				Pawn->GetMover()->SetOperationalMode(Mode);
			}
		}
	};
	SetOperationalMode(EMoverOperationalMode::ExternalControl);
	Fixture.TickFrames(30);
	FNetPhysConsumerMoverStatus Inactive[NumWorlds];
	bool bAllNone = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Inactive[WorldIndex] = GetStatus(Mover, WorldIndex);
		bAllNone &= !Inactive[WorldIndex].bSimulationActive && Inactive[WorldIndex].ReplicationMode == EPhysicsReplicationMode::None && !Inactive[WorldIndex].bSimulatingPhysics;
		LogValue(*ConsumerEngine::MakeKey(TEXT("Inactive.ReplicationMode"), WorldIndex), static_cast<int32>(Inactive[WorldIndex].ReplicationMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("Inactive.SimulatingPhysics"), WorldIndex), Inactive[WorldIndex].bSimulatingPhysics ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Inactive.Z"), WorldIndex), Inactive[WorldIndex].Location.Z);
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), bAllNone,
		FString::Printf(TEXT("with the simulation inactive the actor's replication mode is %d, %d, %d and its body simulates %d, %d, %d on server, owner and observer (mode None, which is %d, and a body that does not simulate expected)"),
			static_cast<int32>(Inactive[ServerWorld].ReplicationMode), static_cast<int32>(Inactive[OwnerWorld].ReplicationMode), static_cast<int32>(Inactive[ObserverWorld].ReplicationMode),
			Inactive[ServerWorld].bSimulatingPhysics, Inactive[OwnerWorld].bSimulatingPhysics, Inactive[ObserverWorld].bSimulatingPhysics, static_cast<int32>(EPhysicsReplicationMode::None)));

	SetOperationalMode(EMoverOperationalMode::Active);
	Fixture.TickFrames(30);
	FNetPhysConsumerMoverStatus Restored[NumWorlds];
	bool bAllRestored = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Restored[WorldIndex] = GetStatus(Mover, WorldIndex);
		bAllRestored &= Restored[WorldIndex].bSimulationActive && Restored[WorldIndex].ReplicationMode == EPhysicsReplicationMode::Resimulation && Restored[WorldIndex].PhysicsThreadMode == EPhysicsReplicationMode::Resimulation && Restored[WorldIndex].bSimulatingPhysics;
		LogValue(*ConsumerEngine::MakeKey(TEXT("Restored.ReplicationMode"), WorldIndex), static_cast<int32>(Restored[WorldIndex].ReplicationMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("Restored.PhysicsThreadMode"), WorldIndex), static_cast<int32>(Restored[WorldIndex].PhysicsThreadMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("Restored.Mode"), WorldIndex), MoverStand::GetModeNumber(Restored[WorldIndex].MovementMode));
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), bAllRestored,
		FString::Printf(TEXT("with the simulation active again the actor's replication mode is %d, %d, %d on the game thread and %d, %d, %d on the physics thread, and its body simulates %d, %d, %d (Resimulation, which is %d, and a simulating body expected)"),
			static_cast<int32>(Restored[ServerWorld].ReplicationMode), static_cast<int32>(Restored[OwnerWorld].ReplicationMode), static_cast<int32>(Restored[ObserverWorld].ReplicationMode),
			static_cast<int32>(Restored[ServerWorld].PhysicsThreadMode), static_cast<int32>(Restored[OwnerWorld].PhysicsThreadMode), static_cast<int32>(Restored[ObserverWorld].PhysicsThreadMode),
			Restored[ServerWorld].bSimulatingPhysics, Restored[OwnerWorld].bSimulatingPhysics, Restored[ObserverWorld].bSimulatingPhysics, static_cast<int32>(EPhysicsReplicationMode::Resimulation)));

	/** The character walks as before. */
	const FNetPhysConsumerMoverStatus ServerBeforeWalk = GetStatus(Mover, ServerWorld);
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D(1.0, 0.0));
	Fixture.TickFrames(30);
	MoverStand::SetMoveInput(Fixture, Mover, FVector2D::ZeroVector);
	Fixture.TickFrames(90);
	LogMover(TEXT("End"), Mover);
	const double ServerTravelCm = GetStatus(Mover, ServerWorld).Location.X - ServerBeforeWalk.Location.X;
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), ServerTravelCm >= 300.0,
		FString::Printf(TEXT("after the simulation was active again the server's mover walked %.1f cm on a second of the owner's input (300 cm or more expected)"), ServerTravelCm));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("4")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverMoreSpec::RunPossession(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-09");
	/** The worlds wait for a first input twice: after the spawn, and after the second client's player takes the pawn. */
	constexpr int32 NumWaitWarningsOfTwoOwners = 38;
	FNetPhysBodyId Mover;
	if (!MoverStand::SetUpMover(*this, MakeFixtureOptions(Context), FVector(0.0, 0.0, MoverStand::SpawnZ), [](IHost&) {}, Mover, NumWaitWarningsOfTwoOwners))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ANetPhysConsumerMoverPawn* ServerPawn = MoverStand::FindPawn(Fixture, Mover, ServerWorld);
	APlayerController* FirstController = Fixture.GetServerPlayerController(OwnerClient);
	APlayerController* SecondController = Fixture.GetServerPlayerController(ObserverClient);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), ServerPawn != nullptr && FirstController != nullptr && SecondController != nullptr, TEXT("the server has the pawn and the player controllers of both clients")))
	{
		return;
	}

	/** The first client's player lets go of the pawn: nobody controls it, so the server drives it. */
	const FNetPhysConsumerMoverStatus ServerPossessed = GetStatus(Mover, ServerWorld);
	{
		FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(ServerWorld));
		FirstController->UnPossess();
	}
	Fixture.TickFrames(30);
	const FNetPhysConsumerMoverStatus ServerFree = GetStatus(Mover, ServerWorld);
	const FNetPhysConsumerMoverStatus FirstFree = GetStatus(Mover, OwnerWorld);
	LogValue(TEXT("Free.Server.Relaying"), ServerFree.bIsRelayingLocalInputs ? 1.0 : 0.0);
	LogValue(TEXT("Free.Server.ProducedInputs"), ServerFree.NumProducedInputs - ServerPossessed.NumProducedInputs);
	LogValue(TEXT("Free.FirstClient.LocallyControlled"), FirstFree.bIsLocallyControlled ? 1.0 : 0.0);
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), !ServerPossessed.bIsRelayingLocalInputs && ServerFree.bIsRelayingLocalInputs && ServerFree.bIsLocallyControlled && ServerFree.bPhysicsThreadIsLocallyControlled && ServerFree.NumProducedInputs > ServerPossessed.NumProducedInputs,
		FString::Printf(TEXT("the server's component relayed local inputs %d while a player had the pawn and %d a second after the player let go, is locally controlled %d on the game thread and %d on the physics thread, and the server's pawn produced %d inputs since (not relaying, then relaying, locally controlled on both threads and producing inputs expected)"),
			ServerPossessed.bIsRelayingLocalInputs, ServerFree.bIsRelayingLocalInputs, ServerFree.bIsLocallyControlled, ServerFree.bPhysicsThreadIsLocallyControlled, ServerFree.NumProducedInputs - ServerPossessed.NumProducedInputs));
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), !FirstFree.bIsLocallyControlled && !FirstFree.bPawnLocallyControlled,
		FString::Printf(TEXT("the first client's component is locally controlled %d and its pawn %d a second after its player let go (neither expected)"), FirstFree.bIsLocallyControlled, FirstFree.bPawnLocallyControlled));

	/** The second client's player takes the pawn. */
	{
		FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(ServerWorld));
		SecondController->Possess(ServerPawn);
	}
	const bool bSecondControls = Fixture.TickUntil([this, Mover]()
	{
		return GetStatus(Mover, ObserverWorld).bPawnLocallyControlled;
	}, 120);
	Fixture.TickFrames(30);
	const FNetPhysConsumerMoverStatus ServerTaken = GetStatus(Mover, ServerWorld);
	const FNetPhysConsumerMoverStatus FirstTaken = GetStatus(Mover, OwnerWorld);
	const FNetPhysConsumerMoverStatus SecondTaken = GetStatus(Mover, ObserverWorld);
	LogValue(TEXT("Taken.Server.Relaying"), ServerTaken.bIsRelayingLocalInputs ? 1.0 : 0.0);
	LogValue(TEXT("Taken.SecondClient.LocallyControlled"), SecondTaken.bIsLocallyControlled ? 1.0 : 0.0);
	LogValue(TEXT("Taken.SecondClient.Role"), static_cast<int32>(SecondTaken.LocalRole));
	LogValue(TEXT("Taken.FirstClient.Role"), static_cast<int32>(FirstTaken.LocalRole));
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), bSecondControls && !ServerTaken.bIsRelayingLocalInputs && !ServerTaken.bIsLocallyControlled && !ServerTaken.bPhysicsThreadIsLocallyControlled,
		FString::Printf(TEXT("once the second client's player has the pawn the server's component relays local inputs %d and is locally controlled %d on the game thread and %d on the physics thread (none expected)"),
			ServerTaken.bIsRelayingLocalInputs, ServerTaken.bIsLocallyControlled, ServerTaken.bPhysicsThreadIsLocallyControlled));
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), SecondTaken.LocalRole == ROLE_AutonomousProxy && SecondTaken.bIsLocallyControlled && SecondTaken.bPhysicsThreadIsLocallyControlled && FirstTaken.LocalRole == ROLE_SimulatedProxy && !FirstTaken.bIsLocallyControlled && !FirstTaken.bPhysicsThreadIsLocallyControlled,
		FString::Printf(TEXT("the pawn has local role %d on the second client and %d on the first, and the component is locally controlled %d and %d on the game thread and %d and %d on the physics thread (autonomous proxy 2 and simulated proxy 1, controlled on the second client alone, expected)"),
			static_cast<int32>(SecondTaken.LocalRole), static_cast<int32>(FirstTaken.LocalRole), SecondTaken.bIsLocallyControlled, FirstTaken.bIsLocallyControlled, SecondTaken.bPhysicsThreadIsLocallyControlled, FirstTaken.bPhysicsThreadIsLocallyControlled));

	/** The new owner walks the character for a second. */
	const FNetPhysConsumerMoverStatus ServerBeforeWalk = GetStatus(Mover, ServerWorld);
	ANetPhysConsumerMoverPawn* SecondPawn = MoverStand::FindPawn(Fixture, Mover, ObserverWorld);
	if (SecondPawn != nullptr)
	{
		SecondPawn->MoveInput = FVector2D(1.0, 0.0);
	}
	Fixture.TickFrames(30);
	if (SecondPawn != nullptr)
	{
		SecondPawn->MoveInput = FVector2D::ZeroVector;
	}
	Fixture.TickFrames(90);
	LogMover(TEXT("End"), Mover);
	const double ServerTravelCm = GetStatus(Mover, ServerWorld).Location.X - ServerBeforeWalk.Location.X;
	Check(*ConsumerEngine::MakeId(Id, TEXT("5")), ServerTravelCm >= 300.0,
		FString::Printf(TEXT("the server's mover walked %.1f cm on a second of the new owner's input (300 cm or more expected)"), ServerTravelCm));
	CheckMoverConverged(ConsumerEngine::MakeId(Id, TEXT("6")), Mover);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerMoverMoreSpec::RunStandalone(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MOV-11");
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.bStandalone = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Mover = MoverStand::SpawnMover(Host, FVector(0.0, 0.0, MoverStand::SpawnZ), INDEX_NONE);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup.Mover")), Mover.IsValid(), TEXT("the host spawned the mover pawn in the standalone world")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	ANetPhysConsumerMoverPawn* Pawn = MoverStand::FindPawn(Fixture, Mover, ServerWorld);
	APlayerController* LocalController = Fixture.GetLocalPlayerController(ServerWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup.Player")), Pawn != nullptr && LocalController != nullptr, TEXT("the standalone world has the pawn and a local player")))
	{
		return;
	}
	CA_ASSUME(Pawn != nullptr && LocalController != nullptr);
	{
		FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(ServerWorld));
		LocalController->Possess(Pawn);
	}
	const bool bWalking = Fixture.TickUntil([this, Mover]()
	{
		return GetStatus(Mover, ServerWorld).MovementMode == DefaultModeNames::Walking;
	}, 120);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup.Walking")), bWalking, TEXT("the mover is in the walking mode within 120 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const FNetPhysConsumerMoverStatus Before = GetStatus(Mover, ServerWorld);
	LogValue(TEXT("HasComponent"), Before.bHasComponent ? 1.0 : 0.0);
	LogValue(TEXT("ReplicationMode"), static_cast<int32>(Before.ReplicationMode));
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), !Before.bHasComponent,
		FString::Printf(TEXT("in a standalone world the mover's backend made a network physics component: %d (none expected)"), Before.bHasComponent));

	/** The local player holds a direction for a second and lets go. */
	Pawn->MoveInput = FVector2D(1.0, 0.0);
	Fixture.TickFrames(30);
	Pawn->MoveInput = FVector2D::ZeroVector;
	Fixture.TickFrames(60);
	const FNetPhysConsumerMoverStatus After = GetStatus(Mover, ServerWorld);
	const double TravelCm = After.Location.X - Before.Location.X;
	LogValue(TEXT("TravelCm"), TravelCm);
	LogValue(TEXT("ProducedInputs"), After.NumProducedInputs - Before.NumProducedInputs);
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), TravelCm >= 300.0 && After.NumProducedInputs - Before.NumProducedInputs == 90 && After.MovementMode == DefaultModeNames::Walking,
		FString::Printf(TEXT("the mover walked %.1f cm on a second of the local player's input, its pawn produced %d inputs in 90 steps and it ends in the mode '%s' (300 cm or more, one input per step and the walking mode expected)"),
			TravelCm, After.NumProducedInputs - Before.NumProducedInputs, *After.MovementMode.ToString()));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
