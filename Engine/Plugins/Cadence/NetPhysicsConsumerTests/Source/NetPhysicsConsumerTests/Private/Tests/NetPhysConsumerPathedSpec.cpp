// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysConsumerEngineStand.h"
#include "NetPhysConsumerPathedActors.h"
#include "NetPhysTestConsumerTypes.h"
#include "NetPhysTestSpec.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Templates/FunctionFwd.h"
#include "UObject/Class.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, Chaos Mover pathed movement: a platform the server starts on a server frame, on a server and two clients; its start, its pose frame by frame, a rider, a start that arrives late and the scheduling delay. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerPathedSpec, "Consumer.Engine.Pathed", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a run of the platform judges. */
	enum class EJudge : uint8
	{
		/** Roles, the start frame in every world, the pose frame by frame and the events. */
		ScheduledStart,
		/** The delay between the request and the start alone. */
		DelayOnly,
		/** A start that reaches the clients after its frame: that it is late, and that the clients are on the server's path a second after it. */
		LateStart,
		/** A late start: the resimulations it costs. */
		LateStartResims,
		/** A late start: what the game threads are told. */
		LateStartEvents,
		/** That the platform moves, with no warning declared: the case fails on any warning the platform logs. */
		NoWarning,
	};

	/** Sets the fixture up with a floor and a platform of PlatformClass three metres over it; false when a set-up check failed. BeforeSettle spawns what else the scene has once the platform is there. */
	bool SetUpPlatform(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, UClass* PlatformClass, TFunctionRef<void(UE::NetPhysics::Tests::IHost&)> BeforeSettle, UE::NetPhysics::Tests::FNetPhysBodyId& OutPlatform);
	FNetPhysConsumerPathedStatus GetStatus(UE::NetPhysics::Tests::FNetPhysBodyId Platform, int32 WorldIndex);
	/** Has the server ask the platform's controller to start; false when the server has no platform. */
	bool StartOnServer(UE::NetPhysics::Tests::FNetPhysBodyId Platform, bool bScheduled);
	/** The first server frame from FromServerFrame whose step moved the platform in one world, as that world simulated it first; INDEX_NONE without one. */
	int32 FindFirstMovingFrame(UE::NetPhysics::Tests::FNetPhysBodyId Platform, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame) const;

	/** How a start is asked for and how far apart the machines are. */
	struct FStartVariant
	{
		bool bScheduled = true;
		/** Frames each side holds back its packets. */
		uint32 LagFrames = 3;
	};

	void RunStart(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UClass* PlatformClass, EJudge Judge, int32 ExpectedDelayFrames, const FStartVariant& Variant);
	void RunRider(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UClass* PlatformClass);

	static constexpr int32 ServerWorld = UE::NetPhysics::Tests::ConsumerEngine::ServerWorld;
	static constexpr int32 OwnerWorld = UE::NetPhysics::Tests::ConsumerEngine::OwnerWorld;
	static constexpr int32 ObserverWorld = UE::NetPhysics::Tests::ConsumerEngine::ObserverWorld;
	static constexpr int32 NumWorlds = UE::NetPhysics::Tests::ConsumerEngine::NumWorlds;
	/** Where the centre of the platform is at the start of its path. */
	static constexpr double PlatformZ = 300.0;
	/** The minimum scheduling delay a network physics settings component has without an asset, in seconds. */
	static constexpr double SettingsDelaySeconds = 0.3;
	/** How far a platform that is a function of the server frame may be from the server's on a client at the same frame, in cm: rounding only. */
	static constexpr double FrameFunctionCm = 0.1;
	/** The warning a kinematic platform logs once in every world when its mode first makes the body kinematic. */
	static constexpr const TCHAR* KinematicWarning = TEXT("is not set to Update Kinematic from Simulation but is being moved kinematically");
	static constexpr int32 NumKinematicWarnings = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerPathedSpec)

void FNetPhysConsumerPathedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CON-PTH-01 Kinematic platform starts on the scheduled server frame in every world and keeps the server's pose"), [this, Context]()
		{
			const int32 DelayFrames = FMath::CeilToInt32(SettingsDelaySeconds / static_cast<double>(MakeFixtureOptions(Context).PhysicsSettings.AsyncFixedTimeStepSize));
			/** One frame of lag each way: the delay of the settings is longer than the way of the start to a client that runs ahead of the server. */
			FStartVariant Variant;
			Variant.LagFrames = 1;
			RunStart(Context, TEXT("CON-PTH-01"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::ScheduledStart, DelayFrames, Variant);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-02a Unscheduled start reaches the clients after its frame"), [this, Context]()
		{
			FStartVariant Variant;
			Variant.bScheduled = false;
			RunStart(Context, TEXT("CON-PTH-02a"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::LateStart, 0, Variant);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-02c Unscheduled start costs a client one correction"), [this, Context]()
		{
			FStartVariant Variant;
			Variant.bScheduled = false;
			RunStart(Context, TEXT("CON-PTH-02c"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::LateStartResims, 0, Variant);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-02d Unscheduled start is told to every game thread once"), [this, Context]()
		{
			FStartVariant Variant;
			Variant.bScheduled = false;
			RunStart(Context, TEXT("CON-PTH-02d"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::LateStartEvents, 0, Variant);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-02e Scheduled start at 100 ms of lag each way is told to every game thread once"), [this, Context]()
		{
			const int32 DelayFrames = FMath::CeilToInt32(SettingsDelaySeconds / static_cast<double>(MakeFixtureOptions(Context).PhysicsSettings.AsyncFixedTimeStepSize));
			RunStart(Context, TEXT("CON-PTH-02e"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::LateStartEvents, DelayFrames, FStartVariant());
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-02b Scheduled start at 100 ms of lag each way reaches the clients after its frame"), [this, Context]()
		{
			const int32 DelayFrames = FMath::CeilToInt32(SettingsDelaySeconds / static_cast<double>(MakeFixtureOptions(Context).PhysicsSettings.AsyncFixedTimeStepSize));
			RunStart(Context, TEXT("CON-PTH-02b"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::LateStart, DelayFrames, FStartVariant());
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-03a Predicted box rides a kinematic platform"), [this, Context]()
		{
			RunRider(Context, TEXT("CON-PTH-03a"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass());
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-05 Kinematic platform that shows on the game thread where the simulation has it logs no warning"), [this, Context]()
		{
			FStartVariant Variant;
			Variant.bScheduled = false;
			RunStart(Context, TEXT("CON-PTH-05"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::NoWarning, 0, Variant);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-04a Minimum scheduling delay with a settings component is the component's"), [this, Context]()
		{
			const int32 DelayFrames = FMath::CeilToInt32(SettingsDelaySeconds / static_cast<double>(MakeFixtureOptions(Context).PhysicsSettings.AsyncFixedTimeStepSize));
			RunStart(Context, TEXT("CON-PTH-04a"), ANetPhysConsumerPathedPlatformWithSettings::StaticClass(), EJudge::DelayOnly, DelayFrames, FStartVariant());
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-PTH-04b Minimum scheduling delay without a settings component is the latency the project supports"), [this, Context]()
		{
			/** The supported latency is a setting in milliseconds. */
			const FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			const double LatencySeconds = 0.001 * static_cast<double>(Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction);
			const int32 DelayFrames = FMath::CeilToInt32(LatencySeconds / static_cast<double>(Options.PhysicsSettings.AsyncFixedTimeStepSize));
			RunStart(Context, TEXT("CON-PTH-04b"), ANetPhysConsumerPathedPlatform::StaticClass(), EJudge::DelayOnly, DelayFrames, FStartVariant());
		}, ENetPhysHostCapability::ActorClass);
	});
}

bool FNetPhysConsumerPathedSpec::SetUpPlatform(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, UClass* PlatformClass, TFunctionRef<void(UE::NetPhysics::Tests::IHost&)> BeforeSettle, UE::NetPhysics::Tests::FNetPhysBodyId& OutPlatform)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysActorBodyParams Params;
	Params.ActorClass = PlatformClass;
	Params.Location = FVector(0.0, 0.0, PlatformZ);
	OutPlatform = Host.SpawnBodyOfClass(Params);
	if (!Check(TEXT("Setup.Platform"), OutPlatform.IsValid(), TEXT("the host spawned the pathed platform")))
	{
		return false;
	}
	BeforeSettle(Host);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FNetPhysBodyId Platform = OutPlatform;
	const bool bEverywhere = Fixture.TickUntil([this, Platform]()
	{
		return GetStatus(Platform, OwnerWorld).bHasController && GetStatus(Platform, ObserverWorld).bHasController;
	}, 120);
	if (!Check(TEXT("Setup.Everywhere"), bEverywhere && GetStatus(Platform, ServerWorld).bHasController, TEXT("the platform has its pathed movement controller in every world within 120 engine frames")))
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

FNetPhysConsumerPathedStatus FNetPhysConsumerPathedSpec::GetStatus(UE::NetPhysics::Tests::FNetPhysBodyId Platform, int32 WorldIndex)
{
	using namespace UE::NetPhysics::Tests;

	const ANetPhysConsumerPathedPlatform* Actor = ConsumerEngine::FindActor<ANetPhysConsumerPathedPlatform>(Fixture, Platform, WorldIndex);
	if (Actor == nullptr)
	{
		return FNetPhysConsumerPathedStatus();
	}
	FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
	return Actor->GetStatus();
}

bool FNetPhysConsumerPathedSpec::StartOnServer(UE::NetPhysics::Tests::FNetPhysBodyId Platform, bool bScheduled)
{
	using namespace UE::NetPhysics::Tests;

	ANetPhysConsumerPathedPlatform* Actor = ConsumerEngine::FindActor<ANetPhysConsumerPathedPlatform>(Fixture, Platform, ServerWorld);
	if (Actor == nullptr)
	{
		return false;
	}
	FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(ServerWorld));
	Actor->StartPlayback(bScheduled);
	return true;
}

int32 FNetPhysConsumerPathedSpec::FindFirstMovingFrame(UE::NetPhysics::Tests::FNetPhysBodyId Platform, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	for (int32 ServerFrame = FromServerFrame; ServerFrame < ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(WorldIndex, Platform.Index, ServerFrame, ENetPhysPass::First, Row) && Recorder.FindState(WorldIndex, Platform.Index, ServerFrame + 1, ENetPhysPass::First, NextRow))
		{
			if (FVector::Dist(NextRow.Position, Row.Position) > 0.01)
			{
				return ServerFrame;
			}
		}
	}
	return INDEX_NONE;
}

void FNetPhysConsumerPathedSpec::RunStart(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UClass* PlatformClass, EJudge Judge, int32 ExpectedDelayFrames, const FStartVariant& Variant)
{
	using namespace UE::NetPhysics::Tests;

	if (Judge != EJudge::NoWarning)
	{
		/** A case of its own judges the warning. */
		AddExpectedMessagePlain(KinematicWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumKinematicWarnings);
	}
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.LagFrames = Variant.LagFrames;
	FNetPhysBodyId Platform;
	if (!SetUpPlatform(Options, PlatformClass, [](IHost&) {}, Platform))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysConsumerPathedStatus Before[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Before[WorldIndex] = GetStatus(Platform, WorldIndex);
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasComponent"), WorldIndex), Before[WorldIndex].bHasComponent ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Relaying"), WorldIndex), Before[WorldIndex].bIsRelayingLocalInputs ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("LocallyControlled"), WorldIndex), Before[WorldIndex].bIsLocallyControlled ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("ReplicationMode"), WorldIndex), static_cast<int32>(Before[WorldIndex].ReplicationMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasSettingsComponent"), WorldIndex), Before[WorldIndex].bHasSettingsComponent ? 1.0 : 0.0);
	}
	if (Judge == EJudge::ScheduledStart)
	{
		const FNetPhysConsumerPathedStatus& Server = Before[ServerWorld];
		const FNetPhysConsumerPathedStatus& Owner = Before[OwnerWorld];
		const FNetPhysConsumerPathedStatus& Observer = Before[ObserverWorld];
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), Server.bHasComponent && Server.bHasPhysicsThreadHalf && Owner.bHasComponent && Owner.bHasPhysicsThreadHalf && Observer.bHasComponent && Observer.bHasPhysicsThreadHalf
			&& Server.ReplicationMode == EPhysicsReplicationMode::Resimulation && Owner.ReplicationMode == EPhysicsReplicationMode::Resimulation && Observer.ReplicationMode == EPhysicsReplicationMode::Resimulation,
			FString::Printf(TEXT("in every world the platform's backend made a network physics component with a physics thread half and the actor is in Resimulation mode (modes %d, %d, %d; Resimulation is %d)"),
				static_cast<int32>(Server.ReplicationMode), static_cast<int32>(Owner.ReplicationMode), static_cast<int32>(Observer.ReplicationMode), static_cast<int32>(EPhysicsReplicationMode::Resimulation)));
		Check(*ConsumerEngine::MakeId(Id, TEXT("2")), Server.bIsRelayingLocalInputs && Server.bIsLocallyControlled && !Owner.bIsLocallyControlled && !Observer.bIsLocallyControlled && !Owner.bIsRelayingLocalInputs && !Observer.bIsRelayingLocalInputs,
			FString::Printf(TEXT("the server relays its own inputs for an actor no player controls and the clients do not (relaying %d, %d, %d; locally controlled %d, %d, %d)"),
				Server.bIsRelayingLocalInputs, Owner.bIsRelayingLocalInputs, Observer.bIsRelayingLocalInputs, Server.bIsLocallyControlled, Owner.bIsLocallyControlled, Observer.bIsLocallyControlled));
	}

	const int32 RequestFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), StartOnServer(Platform, Variant.bScheduled), TEXT("the server has the platform to start")))
	{
		return;
	}
	/** The delay, the three seconds of the path and a second after it. */
	const int32 NumTravelFrames = FMath::CeilToInt32(ANetPhysConsumerPathedPlatform::OneWaySeconds / Fixture.GetStepSeconds());
	Fixture.TickFrames(ExpectedDelayFrames + NumTravelFrames + 30);
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Platform.Index);

	int32 StartFrames[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		StartFrames[WorldIndex] = FindFirstMovingFrame(Platform, WorldIndex, RequestFrame - 5, LatestFrame);
		LogValue(*ConsumerEngine::MakeKey(TEXT("StartFrameAfterRequest"), WorldIndex), StartFrames[WorldIndex] != INDEX_NONE ? StartFrames[WorldIndex] - RequestFrame : -1000.0);
	}
	const int32 ServerDelay = StartFrames[ServerWorld] - RequestFrame;
	if (Judge == EJudge::DelayOnly)
	{
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), StartFrames[ServerWorld] != INDEX_NONE && ServerDelay >= ExpectedDelayFrames && ServerDelay <= ExpectedDelayFrames + 1,
			StartFrames[ServerWorld] != INDEX_NONE
				? FString::Printf(TEXT("the server's platform first moved in the step of the server frame %d after the request (%d expected, or one more for the step that takes the target)"), ServerDelay, ExpectedDelayFrames)
				: FString::Printf(TEXT("the server's platform did not move within %d server frames of the request (a start %d frames after it expected)"), LatestFrame - RequestFrame, ExpectedDelayFrames));
		Recorder.AddRowsToHash(RecorderHash, RequestFrame);
		return;
	}
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), StartFrames[ServerWorld] != INDEX_NONE, FString::Printf(TEXT("the server's platform moved within %d server frames of the request"), LatestFrame - RequestFrame)) || Judge == EJudge::NoWarning)
	{
		return;
	}

	FNetPhysStateRow ServerEnd;
	ConsumerEngine::FindLatestState(Recorder, ServerWorld, Platform, ServerEnd);
	const double OwnerFirstCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Platform, RequestFrame, LatestFrame, ENetPhysPass::First);
	const double ObserverFirstCm = ConsumerEngine::MeasureError(Recorder, ObserverWorld, Platform, RequestFrame, LatestFrame, ENetPhysPass::First);
	const double OwnerLastCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Platform, RequestFrame, LatestFrame, ENetPhysPass::Last);
	const double ObserverLastCm = ConsumerEngine::MeasureError(Recorder, ObserverWorld, Platform, RequestFrame, LatestFrame, ENetPhysPass::Last);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - ObserverResimsBefore;
	LogValue(TEXT("ServerEndX"), ServerEnd.Position.X);
	LogValue(TEXT("FirstBeliefCm.Owner"), OwnerFirstCm);
	LogValue(TEXT("FirstBeliefCm.Observer"), ObserverFirstCm);
	LogValue(TEXT("LastBeliefCm.Owner"), OwnerLastCm);
	LogValue(TEXT("LastBeliefCm.Observer"), ObserverLastCm);
	LogValue(TEXT("Resims.Owner"), NumOwnerResims);
	LogValue(TEXT("Resims.Observer"), NumObserverResims);
	FNetPhysConsumerPathedStatus After[NumWorlds];
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		After[WorldIndex] = GetStatus(Platform, WorldIndex);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Started"), WorldIndex), After[WorldIndex].NumStarted - Before[WorldIndex].NumStarted);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Stopped"), WorldIndex), After[WorldIndex].NumStopped - Before[WorldIndex].NumStopped);
		LogValue(*ConsumerEngine::MakeKey(TEXT("DrawnEndX"), WorldIndex), After[WorldIndex].Location.X);
	}
	const bool bEventsOnce = After[ServerWorld].NumStarted - Before[ServerWorld].NumStarted == 1 && After[OwnerWorld].NumStarted - Before[OwnerWorld].NumStarted == 1 && After[ObserverWorld].NumStarted - Before[ObserverWorld].NumStarted == 1
		&& After[ServerWorld].NumStopped - Before[ServerWorld].NumStopped == 1 && After[OwnerWorld].NumStopped - Before[OwnerWorld].NumStopped == 1 && After[ObserverWorld].NumStopped - Before[ObserverWorld].NumStopped == 1;
	const FString EventsText = FString::Printf(TEXT("the game thread was told of the start %d, %d and %d times and of the stop %d, %d and %d times on server, owner and observer (once each expected)"),
		After[ServerWorld].NumStarted - Before[ServerWorld].NumStarted, After[OwnerWorld].NumStarted - Before[OwnerWorld].NumStarted, After[ObserverWorld].NumStarted - Before[ObserverWorld].NumStarted,
		After[ServerWorld].NumStopped - Before[ServerWorld].NumStopped, After[OwnerWorld].NumStopped - Before[OwnerWorld].NumStopped, After[ObserverWorld].NumStopped - Before[ObserverWorld].NumStopped);
	const bool bAtEnd = FMath::Abs(ServerEnd.Position.X - ANetPhysConsumerPathedPlatform::PathLengthCm) <= FrameFunctionCm && !After[ServerWorld].bIsPlaying && !After[OwnerWorld].bIsPlaying && !After[ObserverWorld].bIsPlaying;
	const FString EndText = FString::Printf(TEXT("the server's platform ends at x %.2f and the controllers say playing %d, %d, %d (the end of the path at x %.0f and no playback under way expected)"),
		ServerEnd.Position.X, After[ServerWorld].bIsPlaying, After[OwnerWorld].bIsPlaying, After[ObserverWorld].bIsPlaying, ANetPhysConsumerPathedPlatform::PathLengthCm);

	if (Judge == EJudge::ScheduledStart)
	{
		Check(*ConsumerEngine::MakeId(Id, TEXT("3")), ServerDelay >= ExpectedDelayFrames && ServerDelay <= ExpectedDelayFrames + 1,
			FString::Printf(TEXT("the server's platform first moved in the step of the server frame %d after the request (%d expected, or one more for the step that takes the target)"), ServerDelay, ExpectedDelayFrames));
		Check(*ConsumerEngine::MakeId(Id, TEXT("4")), StartFrames[OwnerWorld] == StartFrames[ServerWorld] && StartFrames[ObserverWorld] == StartFrames[ServerWorld],
			FString::Printf(TEXT("the platform first moved in the step of server frame %d on the server, %d on the owner and %d on the observer, counted from the request (the same frame expected)"),
				ServerDelay, StartFrames[OwnerWorld] - RequestFrame, StartFrames[ObserverWorld] - RequestFrame));
		Check(*ConsumerEngine::MakeId(Id, TEXT("5")), OwnerFirstCm >= 0.0 && ObserverFirstCm >= 0.0 && OwnerFirstCm <= FrameFunctionCm && ObserverFirstCm <= FrameFunctionCm,
			FString::Printf(TEXT("a client's first simulation of a server frame has the platform at most %.3f cm (owner) and %.3f cm (observer) from the server's on that frame (at most %.1f cm expected: the pose is a function of the frame)"), OwnerFirstCm, ObserverFirstCm, FrameFunctionCm));
		Check(*ConsumerEngine::MakeId(Id, TEXT("6")), NumOwnerResims == 0 && NumObserverResims == 0,
			FString::Printf(TEXT("the owner resimulated %d times and the observer %d times (none expected: every machine has the start before its frame)"), NumOwnerResims, NumObserverResims));
		Check(*ConsumerEngine::MakeId(Id, TEXT("7")), bAtEnd, EndText);
		Check(*ConsumerEngine::MakeId(Id, TEXT("8")), bEventsOnce, EventsText);
	}
	else
	{
		/** Characterization: what a client believed before the start reached it. */
		LogValue(TEXT("LateStartFrames.Owner"), StartFrames[OwnerWorld] - StartFrames[ServerWorld]);
		LogValue(TEXT("LateStartFrames.Observer"), StartFrames[ObserverWorld] - StartFrames[ServerWorld]);
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), ServerDelay >= ExpectedDelayFrames && ServerDelay <= ExpectedDelayFrames + 1 && StartFrames[OwnerWorld] > StartFrames[ServerWorld] && StartFrames[ObserverWorld] > StartFrames[ServerWorld],
			FString::Printf(TEXT("the platform first moved in the step of the server frame %d after the request on the server, and as the clients first simulated it %d (owner) and %d (observer) frames after that (a server start %d frames after the request, or one more, and both clients late expected: the scenario is a late start)"),
				ServerDelay, StartFrames[OwnerWorld] - StartFrames[ServerWorld], StartFrames[ObserverWorld] - StartFrames[ServerWorld], ExpectedDelayFrames));
		const int32 SettledFromFrame = StartFrames[ServerWorld] + 30;
		const double OwnerSettledCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Platform, SettledFromFrame, LatestFrame, ENetPhysPass::First);
		const double ObserverSettledCm = ConsumerEngine::MeasureError(Recorder, ObserverWorld, Platform, SettledFromFrame, LatestFrame, ENetPhysPass::First);
		LogValue(TEXT("SettledFirstBeliefCm.Owner"), OwnerSettledCm);
		LogValue(TEXT("SettledFirstBeliefCm.Observer"), ObserverSettledCm);
		if (Judge == EJudge::LateStartResims)
		{
			Check(*ConsumerEngine::MakeId(Id, TEXT("2")), NumOwnerResims <= 2 && NumObserverResims <= 2,
				FString::Printf(TEXT("the owner resimulated %d times and the observer %d times (at most 2 each expected: one correction for one late start)"), NumOwnerResims, NumObserverResims));
			Recorder.AddRowsToHash(RecorderHash, RequestFrame);
			return;
		}
		if (Judge == EJudge::LateStartEvents)
		{
			Check(*ConsumerEngine::MakeId(Id, TEXT("2")), bEventsOnce, EventsText);
			Recorder.AddRowsToHash(RecorderHash, RequestFrame);
			return;
		}
		Check(*ConsumerEngine::MakeId(Id, TEXT("2")), OwnerSettledCm >= 0.0 && ObserverSettledCm >= 0.0 && OwnerSettledCm <= FrameFunctionCm && ObserverSettledCm <= FrameFunctionCm,
			FString::Printf(TEXT("from a second after the start a client's first simulation of a server frame has the platform at most %.3f cm (owner) and %.3f cm (observer) from the server's (at most %.1f cm expected: the client caught up with the start it got late)"), OwnerSettledCm, ObserverSettledCm, FrameFunctionCm));
		Check(*ConsumerEngine::MakeId(Id, TEXT("3")), bAtEnd, EndText);
	}
	Recorder.AddRowsToHash(RecorderHash, RequestFrame);
}

void FNetPhysConsumerPathedSpec::RunRider(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UClass* PlatformClass)
{
	using namespace UE::NetPhysics::Tests;

	/** A case of its own judges the warning. */
	AddExpectedMessagePlain(KinematicWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumKinematicWarnings);
	/** A predicted box of 100 kg rests on the middle of the platform. */
	FNetPhysBodyId Platform;
	FNetPhysBodyId Rider;
	if (!SetUpPlatform(MakeFixtureOptions(Context), PlatformClass, [&Rider](IHost& Host)
	{
		FNetPhysBodyParams RiderParams;
		RiderParams.Location = FVector(0.0, 0.0, PlatformZ + ANetPhysConsumerPathedPlatform::HalfExtentZ + Host.GetBodyHalfHeight() + 1.0);
		Rider = Host.SpawnBody(RiderParams);
	}, Platform))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	Fixture.TickPhysicsFrames(30);
	FNetPhysStateRow RiderRest;
	FNetPhysStateRow PlatformRest;
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Setup")), ConsumerEngine::FindLatestState(Recorder, ServerWorld, Rider, RiderRest) && ConsumerEngine::FindLatestState(Recorder, ServerWorld, Platform, PlatformRest)
		&& StartOnServer(Platform, /*bScheduled*/ true), TEXT("the server has the rider on the platform and the platform to start")))
	{
		return;
	}
	const int32 RequestFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ResimsBefore[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	const int32 NumRideFrames = FMath::CeilToInt32((SettingsDelaySeconds + ANetPhysConsumerPathedPlatform::OneWaySeconds) / Fixture.GetStepSeconds());
	Fixture.TickFrames(NumRideFrames);
	const int32 RideResims[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld) - ResimsBefore[OwnerWorld], Recorder.NumResims(ObserverWorld) - ResimsBefore[ObserverWorld] };
	const int32 RideEndFrame = Recorder.GetLatestServerFrame(ServerWorld, Rider.Index);
	Fixture.TickFrames(90);
	const int32 RestResims[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld) - ResimsBefore[OwnerWorld] - RideResims[OwnerWorld], Recorder.NumResims(ObserverWorld) - ResimsBefore[ObserverWorld] - RideResims[ObserverWorld] };

	FNetPhysStateRow RiderEnd;
	FNetPhysStateRow PlatformEnd;
	ConsumerEngine::FindLatestState(Recorder, ServerWorld, Rider, RiderEnd);
	ConsumerEngine::FindLatestState(Recorder, ServerWorld, Platform, PlatformEnd);
	const FVector OffsetBefore = RiderRest.Position - PlatformRest.Position;
	const FVector OffsetAfter = RiderEnd.Position - PlatformEnd.Position;
	LogValue(TEXT("ServerPlatformEndX"), PlatformEnd.Position.X);
	LogValue(TEXT("ServerRiderEndX"), RiderEnd.Position.X);
	LogValue(TEXT("ServerRiderSlipCm"), FVector::Dist2D(OffsetAfter, OffsetBefore));
	LogValue(TEXT("ServerRiderLiftCm"), OffsetAfter.Z - OffsetBefore.Z);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), FMath::Abs(PlatformEnd.Position.X - ANetPhysConsumerPathedPlatform::PathLengthCm) <= FrameFunctionCm,
		FString::Printf(TEXT("the server's platform ends at x %.2f (the end of the path at x %.0f expected)"), PlatformEnd.Position.X, ANetPhysConsumerPathedPlatform::PathLengthCm)))
	{
		return;
	}
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), FMath::Abs(OffsetAfter.X) <= ANetPhysConsumerPathedPlatform::HalfExtentX && FMath::Abs(OffsetAfter.Y) <= ANetPhysConsumerPathedPlatform::HalfExtentY && FMath::Abs(OffsetAfter.Z - OffsetBefore.Z) <= 2.0,
		FString::Printf(TEXT("on the server the rider ends %.1f cm along the path and %.1f cm across it from the platform's middle and %.2f cm off its height over it (on the platform, within its half size of %.0f cm and 2 cm of its height, expected)"),
			OffsetAfter.X, OffsetAfter.Y, OffsetAfter.Z - OffsetBefore.Z, ANetPhysConsumerPathedPlatform::HalfExtentX));
	const double RideSeconds = FMath::Max(1.0, NumRideFrames * static_cast<double>(Fixture.GetStepSeconds()));
	const double WorstRate = FMath::Max3(RideResims[OwnerWorld] / RideSeconds, RideResims[ObserverWorld] / RideSeconds, FMath::Max(RestResims[OwnerWorld], RestResims[ObserverWorld]) / 3.0);
	LogValue(TEXT("RideResims.Owner"), RideResims[OwnerWorld]);
	LogValue(TEXT("RideResims.Observer"), RideResims[ObserverWorld]);
	LogValue(TEXT("RestResims.Owner"), RestResims[OwnerWorld]);
	LogValue(TEXT("RestResims.Observer"), RestResims[ObserverWorld]);
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), WorstRate <= ConsumerEngine::StormResimsPerSecond,
		FString::Printf(TEXT("the owner resimulated %d times and the observer %d times during the ride, and %d and %d times in the three seconds after it (at most %.0f per second in either stage expected: no resimulation storm)"),
			RideResims[OwnerWorld], RideResims[ObserverWorld], RestResims[OwnerWorld], RestResims[ObserverWorld], ConsumerEngine::StormResimsPerSecond));
	const double RiderRideOwnerCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Rider, RequestFrame, RideEndFrame, ENetPhysPass::Last);
	const double RiderRideObserverCm = ConsumerEngine::MeasureError(Recorder, ObserverWorld, Rider, RequestFrame, RideEndFrame, ENetPhysPass::Last);
	LogValue(TEXT("RideLastBeliefCm.Rider.Owner"), RiderRideOwnerCm);
	LogValue(TEXT("RideLastBeliefCm.Rider.Observer"), RiderRideObserverCm);
	LogValue(TEXT("RideFirstBeliefCm.Rider.Owner"), ConsumerEngine::MeasureError(Recorder, OwnerWorld, Rider, RequestFrame, RideEndFrame, ENetPhysPass::First));
	LogValue(TEXT("RideFirstBeliefCm.Rider.Observer"), ConsumerEngine::MeasureError(Recorder, ObserverWorld, Rider, RequestFrame, RideEndFrame, ENetPhysPass::First));
	const double RiderOwnerCm = ConsumerEngine::MeasureRestError(Recorder, OwnerWorld, Rider);
	const double RiderObserverCm = ConsumerEngine::MeasureRestError(Recorder, ObserverWorld, Rider);
	const double PlatformOwnerCm = ConsumerEngine::MeasureRestError(Recorder, OwnerWorld, Platform);
	const double PlatformObserverCm = ConsumerEngine::MeasureRestError(Recorder, ObserverWorld, Platform);
	LogValue(TEXT("Rest.Rider.OwnerCm"), RiderOwnerCm);
	LogValue(TEXT("Rest.Rider.ObserverCm"), RiderObserverCm);
	LogValue(TEXT("Rest.Platform.OwnerCm"), PlatformOwnerCm);
	LogValue(TEXT("Rest.Platform.ObserverCm"), PlatformObserverCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("3")), RiderOwnerCm >= 0.0 && RiderObserverCm >= 0.0 && RiderOwnerCm <= ConsumerEngine::RestCm && RiderObserverCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("three seconds after the ride the rider is at most %.2f cm from the server's on the owner and %.2f cm on the observer over the last ten server frames (at most %.0f cm expected)"), RiderOwnerCm, RiderObserverCm, ConsumerEngine::RestCm));
	Check(*ConsumerEngine::MakeId(Id, TEXT("4")), PlatformOwnerCm >= 0.0 && PlatformObserverCm >= 0.0 && PlatformOwnerCm <= FrameFunctionCm && PlatformObserverCm <= FrameFunctionCm,
		FString::Printf(TEXT("the platform under it is at most %.3f cm from the server's on the owner and %.3f cm on the observer (at most %.1f cm expected)"), PlatformOwnerCm, PlatformObserverCm, FrameFunctionCm));
	Recorder.AddRowsToHash(RecorderHash, RequestFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
