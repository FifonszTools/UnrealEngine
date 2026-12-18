// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysConsumerEngineStand.h"
#include "NetPhysConsumerVehicleActors.h"
#include "NetPhysTestConsumerTypes.h"
#include "NetPhysTestSpec.h"
#include "Templates/FunctionFwd.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, the Chaos modular vehicle without a cluster union: a box chassis with one thruster module, on a server, the owner and an observer; its network physics by role, a drive, a predicted box in its way, forced resimulations and the other transports of its inputs and states. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerModularVehicleSpec, "Consumer.Engine.ModularVehicle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a drive judges. */
	enum class EJudge : uint8
	{
		/** The start as the observer shows it, what the owner predicted, and where every world ends. */
		Drive,
		/** Where the vehicle and the box it drove into end. */
		BoxConverges,
		/** The resimulations the drive into the box costs. */
		BoxStorm,
	};

	/** Sets the fixture up with a floor and a vehicle of the owner resting on it, and ticks until the owner controls it; false when a set-up check failed. BeforeVehicle spawns what else the scene has. */
	bool SetUpVehicle(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TFunctionRef<void(UE::NetPhysics::Tests::IHost&)> BeforeVehicle, UE::NetPhysics::Tests::FNetPhysBodyId& OutVehicle);
	FNetPhysConsumerVehicleStatus GetStatus(UE::NetPhysics::Tests::FNetPhysBodyId Vehicle, int32 WorldIndex);
	/** Sets the throttle the owner's machine feeds the vehicle. */
	void SetThrottle(UE::NetPhysics::Tests::FNetPhysBodyId Vehicle, double Throttle);
	/** Checks Id: a body is within the rest bound of the server's on both clients over the last ten server frames. */
	void CheckConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* Name);

	void RunRoles(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunDrive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, EJudge Judge);
	void RunForcedResims(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Above 1 for the length of a case whose owner steps its physics that many server steps at a time; the observer stays at the server's rate. */
	int32 OwnerFrameRatio = 1;
	/** Not null for the length of a case that runs the forced resimulations under an id of its own. */
	const TCHAR* ForcedResimsId = nullptr;
	/** How far the first belief of a ratio-2 client is from the server's for a body under a steady acceleration before a correction: what the longer step costs, not a defect (FRT-27d measured 15.47 cm). */
	static constexpr double SlowOwnerDriftCm = 15.5;

	static constexpr int32 OwnerClient = UE::NetPhysics::Tests::ConsumerEngine::OwnerClient;
	static constexpr int32 ServerWorld = UE::NetPhysics::Tests::ConsumerEngine::ServerWorld;
	static constexpr int32 OwnerWorld = UE::NetPhysics::Tests::ConsumerEngine::OwnerWorld;
	static constexpr int32 ObserverWorld = UE::NetPhysics::Tests::ConsumerEngine::ObserverWorld;
	static constexpr int32 NumWorlds = UE::NetPhysics::Tests::ConsumerEngine::NumWorlds;
	/** How many frames back a forced resimulation starts: inside the frames a client has server states for. */
	static constexpr int32 ResimDepth = 12;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerModularVehicleSpec)

void FNetPhysConsumerModularVehicleSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CON-MVH-01 The modular vehicle's network physics component by role"), [this, Context]()
		{
			RunRoles(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-02 Drive: throttle 1 s and release"), [this, Context]()
		{
			RunDrive(Context, TEXT("CON-MVH-02"), TConstArrayView<FNetPhysCVarOverride>(), EJudge::Drive);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("SC-FRT-03a Drive: throttle 1 s and release, the owner at frame ratio 2"), [this, Context]()
		{
			TGuardValue<int32> RatioGuard(OwnerFrameRatio, 2);
			RunDrive(Context, TEXT("SC-FRT-03a"), TConstArrayView<FNetPhysCVarOverride>(), EJudge::Drive);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-03a Vehicle drives into a predicted box"), [this, Context]()
		{
			RunDrive(Context, TEXT("CON-MVH-03a"), TConstArrayView<FNetPhysCVarOverride>(), EJudge::BoxConverges);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-03b Vehicle driving into a predicted box costs no resimulation storm"), [this, Context]()
		{
			RunDrive(Context, TEXT("CON-MVH-03b"), TConstArrayView<FNetPhysCVarOverride>(), EJudge::BoxStorm);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-04 Forced resims every 2 frames while the throttle goes on and off"), [this, Context]()
		{
			RunForcedResims(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("SC-FRT-03b Forced resims every 2 frames while the throttle goes on and off, the owner at frame ratio 2"), [this, Context]()
		{
			TGuardValue<int32> RatioGuard(OwnerFrameRatio, 2);
			TGuardValue<const TCHAR*> IdGuard(ForcedResimsId, TEXT("SC-FRT-03b"));
			RunForcedResims(Context);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-05a Drive with the reduced-bandwidth serialization of inputs alone"), [this, Context]()
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.ModularVehicle.EnableInputReducedBandwidth"), TEXT("1") } };
			RunDrive(Context, TEXT("CON-MVH-05a"), CVars, EJudge::Drive);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-05b Drive with the reduced-bandwidth serialization of states alone"), [this, Context]()
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.ModularVehicle.EnableStateReducedBandwidth"), TEXT("1") } };
			RunDrive(Context, TEXT("CON-MVH-05b"), CVars, EJudge::Drive);
		}, ENetPhysHostCapability::ActorClass);

		Case(TEXT("CON-MVH-06 Drive with the snapshot replicator and its input relay"), [this, Context]()
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("np2.Snapshot.Enable"), TEXT("1") }, { TEXT("np2.Snapshot.InputRelay"), TEXT("1") } };
			RunDrive(Context, TEXT("CON-MVH-06"), CVars, EJudge::Drive);
		}, ENetPhysHostCapability::ActorClass);
	});
}

bool FNetPhysConsumerModularVehicleSpec::SetUpVehicle(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TFunctionRef<void(UE::NetPhysics::Tests::IHost&)> BeforeVehicle, UE::NetPhysics::Tests::FNetPhysBodyId& OutVehicle)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions RatioOptions = Options;
	if (OwnerFrameRatio > 1)
	{
		RatioOptions.ClientFrameRatios.Add(OwnerFrameRatio);
		RatioOptions.ClientFrameRatios.Add(1);
	}
	if (!Fixture.SetUp(*this, RatioOptions))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	BeforeVehicle(Host);
	FNetPhysActorBodyParams Params;
	Params.ActorClass = ANetPhysConsumerModularVehicle::StaticClass();
	Params.Location = FVector(0.0, 0.0, ANetPhysConsumerModularVehicle::HalfExtentZ + 1.0);
	Params.OwnerClient = OwnerClient;
	OutVehicle = Host.SpawnBodyOfClass(Params);
	if (!Check(TEXT("Setup.Vehicle"), OutVehicle.IsValid(), TEXT("the host spawned the vehicle pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FNetPhysBodyId Vehicle = OutVehicle;
	const bool bControlled = Fixture.TickUntil([this, Vehicle]()
	{
		return GetStatus(Vehicle, OwnerWorld).bPawnLocallyControlled && GetStatus(Vehicle, ObserverWorld).bExists;
	}, 120);
	if (!Check(TEXT("Setup.Controlled"), bControlled, TEXT("the owner controls its vehicle pawn locally and the observer has it within 120 engine frames")))
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

FNetPhysConsumerVehicleStatus FNetPhysConsumerModularVehicleSpec::GetStatus(UE::NetPhysics::Tests::FNetPhysBodyId Vehicle, int32 WorldIndex)
{
	using namespace UE::NetPhysics::Tests;

	const ANetPhysConsumerModularVehicle* Pawn = ConsumerEngine::FindActor<ANetPhysConsumerModularVehicle>(Fixture, Vehicle, WorldIndex);
	if (Pawn == nullptr)
	{
		return FNetPhysConsumerVehicleStatus();
	}
	FNetPhysScopedGWorld WorldScope(Fixture.GetWorld(WorldIndex));
	return Pawn->GetStatus();
}

void FNetPhysConsumerModularVehicleSpec::SetThrottle(UE::NetPhysics::Tests::FNetPhysBodyId Vehicle, double Throttle)
{
	using namespace UE::NetPhysics::Tests;

	if (ANetPhysConsumerModularVehicle* Pawn = ConsumerEngine::FindActor<ANetPhysConsumerModularVehicle>(Fixture, Vehicle, OwnerWorld))
	{
		Pawn->Throttle = Throttle;
	}
}

void FNetPhysConsumerModularVehicleSpec::CheckConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* Name)
{
	using namespace UE::NetPhysics::Tests;

	const double OwnerCm = ConsumerEngine::MeasureRestError(Fixture.GetRecorder(), OwnerWorld, Body);
	const double ObserverCm = ConsumerEngine::MeasureRestError(Fixture.GetRecorder(), ObserverWorld, Body);
	LogValue(*FString::Printf(TEXT("Rest.%s.OwnerCm"), Name), OwnerCm);
	LogValue(*FString::Printf(TEXT("Rest.%s.ObserverCm"), Name), ObserverCm);
	Check(*Id, OwnerCm >= 0.0 && ObserverCm >= 0.0 && OwnerCm <= ConsumerEngine::RestCm && ObserverCm <= ConsumerEngine::RestCm,
		FString::Printf(TEXT("over the last ten server frames the %s is at most %.2f cm from the server's on the owner and %.2f cm on the observer (at most %.0f cm expected)"), Name, OwnerCm, ObserverCm, ConsumerEngine::RestCm));
}

void FNetPhysConsumerModularVehicleSpec::RunRoles(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = TEXT("CON-MVH-01");
	FNetPhysBodyId Vehicle;
	if (!SetUpVehicle(MakeFixtureOptions(Context), [](IHost&) {}, Vehicle))
	{
		return;
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysConsumerVehicleStatus Before[NumWorlds];
	bool bAllHaveComponent = true;
	bool bAllResimulation = true;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Before[WorldIndex] = GetStatus(Vehicle, WorldIndex);
		const FNetPhysConsumerVehicleStatus& Status = Before[WorldIndex];
		bAllHaveComponent &= Status.bHasComponent && Status.bComponentReplicates && Status.bHasPhysicsThreadHalf && Status.bHasInputHistory && Status.bHasStateHistory;
		bAllResimulation &= Status.ReplicationMode == EPhysicsReplicationMode::Resimulation && Status.PhysicsThreadMode == EPhysicsReplicationMode::Resimulation;
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasComponent"), WorldIndex), Status.bHasComponent ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasPhysicsThreadHalf"), WorldIndex), Status.bHasPhysicsThreadHalf ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("HasInputHistory"), WorldIndex), Status.bHasInputHistory ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("PhysicsThreadMode"), WorldIndex), static_cast<int32>(Status.PhysicsThreadMode));
		LogValue(*ConsumerEngine::MakeKey(TEXT("LocallyControlled"), WorldIndex), Status.bIsLocallyControlled ? 1.0 : 0.0);
		LogValue(*ConsumerEngine::MakeKey(TEXT("Relaying"), WorldIndex), Status.bIsRelayingLocalInputs ? 1.0 : 0.0);
	}
	const FNetPhysConsumerVehicleStatus& Server = Before[ServerWorld];
	const FNetPhysConsumerVehicleStatus& Owner = Before[OwnerWorld];
	const FNetPhysConsumerVehicleStatus& Observer = Before[ObserverWorld];
	Check(*ConsumerEngine::MakeId(Id, TEXT("1")), bAllHaveComponent,
		TEXT("in every world the vehicle component has a replicated network physics component with a physics thread half, an input history and a state history"));
	Check(*ConsumerEngine::MakeId(Id, TEXT("2")), bAllResimulation,
		FString::Printf(TEXT("in every world the actor is in Resimulation mode on the game thread and on the physics thread (game thread %d, %d, %d; physics thread %d, %d, %d; Resimulation is %d)"),
			static_cast<int32>(Server.ReplicationMode), static_cast<int32>(Owner.ReplicationMode), static_cast<int32>(Observer.ReplicationMode),
			static_cast<int32>(Server.PhysicsThreadMode), static_cast<int32>(Owner.PhysicsThreadMode), static_cast<int32>(Observer.PhysicsThreadMode), static_cast<int32>(EPhysicsReplicationMode::Resimulation)));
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

	/** The owner holds the throttle for a second: the server's vehicle moves on the owner's input and never rewinds. */
	SetThrottle(Vehicle, 1.0);
	Fixture.TickFrames(30);
	SetThrottle(Vehicle, 0.0);
	const double ServerTravelCm = GetStatus(Vehicle, ServerWorld).Location.X - Server.Location.X;
	LogValue(TEXT("ServerTravelCm"), ServerTravelCm);
	Check(*ConsumerEngine::MakeId(Id, TEXT("6")), ServerTravelCm >= 100.0 && Fixture.GetRecorder().NumResims(ServerWorld) == 0,
		FString::Printf(TEXT("the server's vehicle moved %.1f cm on a second of the owner's throttle and the server resimulated %d times (100 cm or more and no resimulation expected)"), ServerTravelCm, Fixture.GetRecorder().NumResims(ServerWorld)));
	Fixture.TickFrames(90);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerModularVehicleSpec::RunDrive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, EJudge Judge)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	for (int32 CVarIndex = 0; CVarIndex < CVars.Num(); ++CVarIndex)
	{
		Options.CVars.Add(CVars[CVarIndex]);
	}
	/** In the box cases a predicted box of 100 kg rests on the floor three metres ahead of the vehicle's nose. */
	const bool bWithBox = Judge != EJudge::Drive;
	FNetPhysBodyId Vehicle;
	FNetPhysBodyId Box;
	if (!SetUpVehicle(Options, [&Box, bWithBox](IHost& Host)
	{
		if (bWithBox)
		{
			FNetPhysBodyParams BoxParams;
			BoxParams.Location = FVector(ANetPhysConsumerModularVehicle::HalfExtentX + 300.0 + Host.GetBodyHalfHeight(), 0.0, Host.GetBodyHalfHeight() + 1.0);
			Box = Host.SpawnBody(BoxParams);
		}
	}, Vehicle))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ResimsBefore[NumWorlds] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	FVector DrawnRest[NumWorlds];
	int32 FirstMoveFrames[NumWorlds] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		DrawnRest[WorldIndex] = GetStatus(Vehicle, WorldIndex).Location;
	}
	FNetPhysStateRow BoxStart;
	if (bWithBox)
	{
		ConsumerEngine::FindLatestState(Recorder, ServerWorld, Box, BoxStart);
	}

	/** The owner holds the throttle for a second and lets go; the floor's friction stops the chassis, and the scene has three more seconds to rest. */
	constexpr int32 NumDriveFrames = 30;
	constexpr int32 NumRestFrames = 120;
	SetThrottle(Vehicle, 1.0);
	for (int32 FrameIndex = 0; FrameIndex < NumDriveFrames + NumRestFrames; ++FrameIndex)
	{
		if (FrameIndex == NumDriveFrames)
		{
			SetThrottle(Vehicle, 0.0);
		}
		Fixture.TickFrames(1);
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			if (FirstMoveFrames[WorldIndex] == INDEX_NONE && FVector::Dist2D(GetStatus(Vehicle, WorldIndex).Location, DrawnRest[WorldIndex]) >= 1.0)
			{
				FirstMoveFrames[WorldIndex] = FrameIndex;
			}
		}
	}
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - ResimsBefore[OwnerWorld];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - ResimsBefore[ObserverWorld];
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Vehicle.Index);
	const double ServerTravelCm = GetStatus(Vehicle, ServerWorld).Location.X - DrawnRest[ServerWorld].X;
	const double OwnerFirstBeliefCm = ConsumerEngine::MeasureError(Recorder, OwnerWorld, Vehicle, StartFrame, LatestFrame, ENetPhysPass::First);
	LogValue(TEXT("ServerTravelCm"), ServerTravelCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerFirstBeliefCm"), OwnerFirstBeliefCm);
	LogValue(TEXT("ObserverFirstBeliefCm"), ConsumerEngine::MeasureError(Recorder, ObserverWorld, Vehicle, StartFrame, LatestFrame, ENetPhysPass::First));
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerEngine::MakeKey(TEXT("FirstMoveFrame"), WorldIndex), FirstMoveFrames[WorldIndex]);
		LogValue(*ConsumerEngine::MakeKey(TEXT("EndX"), WorldIndex), GetStatus(Vehicle, WorldIndex).Location.X);
	}
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Script")), ServerTravelCm >= 100.0 && FirstMoveFrames[ServerWorld] != INDEX_NONE, FString::Printf(TEXT("the server's vehicle moved %.1f cm on a second of the owner's throttle (100 cm or more expected)"), ServerTravelCm)))
	{
		return;
	}
	if (Judge == EJudge::Drive)
	{
		/** The lag one way and the buffer the tick offset keeps, 90 ms at 30 Hz. */
		const int32 MaxDelayFrames = static_cast<int32>(Fixture.GetLagFrames()) + 3;
		const int32 ObserverDelay = FirstMoveFrames[ObserverWorld] - FirstMoveFrames[ServerWorld];
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), FirstMoveFrames[ObserverWorld] != INDEX_NONE && ObserverDelay <= MaxDelayFrames,
			FString::Printf(TEXT("the observer shows the vehicle's start %d engine frames after the server does (at most %d expected: the lag and the buffer)"), ObserverDelay, MaxDelayFrames));
		if (OwnerFrameRatio > 1)
		{
			/** A step twice as long integrates the thrust differently: the owner is held to the drift a ratio-2 client has of a body under a steady acceleration, and to no resimulation storm. */
			const double DriveSeconds = (NumDriveFrames + NumRestFrames) * static_cast<double>(Fixture.GetStepSeconds());
			Check(*ConsumerEngine::MakeId(Id, TEXT("2")), OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= SlowOwnerDriftCm && NumOwnerResims / DriveSeconds <= ConsumerEngine::StormResimsPerSecond,
				FString::Printf(TEXT("the owner at frame ratio %d resimulated %d times in %.0f s and its first simulation of a server frame has the vehicle at most %.2f cm from the server's (at most %.0f resimulations a second and %.1f cm expected: what the longer step costs under thrust)"), OwnerFrameRatio, NumOwnerResims, DriveSeconds, OwnerFirstBeliefCm, ConsumerEngine::StormResimsPerSecond, SlowOwnerDriftCm));
		}
		else
		{
			Check(*ConsumerEngine::MakeId(Id, TEXT("2")), NumOwnerResims == 0 && OwnerFirstBeliefCm >= 0.0 && OwnerFirstBeliefCm <= ConsumerEngine::RestCm,
				FString::Printf(TEXT("the owner resimulated %d times and its first simulation of a server frame has the vehicle at most %.2f cm from the server's (no resimulation and at most %.0f cm expected: it predicts its own throttle)"), NumOwnerResims, OwnerFirstBeliefCm, ConsumerEngine::RestCm));
		}
		CheckConverged(ConsumerEngine::MakeId(Id, TEXT("3")), Vehicle, TEXT("vehicle"));
	}
	else
	{
		FNetPhysStateRow BoxEnd;
		ConsumerEngine::FindLatestState(Recorder, ServerWorld, Box, BoxEnd);
		const double BoxTravelCm = BoxEnd.Position.X - BoxStart.Position.X;
		LogValue(TEXT("ServerBoxTravelCm"), BoxTravelCm);
		if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Hit")), BoxTravelCm >= 20.0, FString::Printf(TEXT("on the server the vehicle pushed the box %.1f cm along its way (20 cm or more expected)"), BoxTravelCm)))
		{
			return;
		}
		if (Judge == EJudge::BoxStorm)
		{
			const double Seconds = (NumDriveFrames + NumRestFrames) * static_cast<double>(Fixture.GetStepSeconds());
			const double WorstRate = FMath::Max(NumOwnerResims, NumObserverResims) / Seconds;
			LogValue(TEXT("WorstResimsPerSecond"), WorstRate);
			Check(*ConsumerEngine::MakeId(Id, TEXT("1")), WorstRate <= ConsumerEngine::StormResimsPerSecond,
				FString::Printf(TEXT("the owner resimulated %d times and the observer %d times in the %.0f seconds of the drive and the rest (at most %.0f per second expected: no resimulation storm)"), NumOwnerResims, NumObserverResims, Seconds, ConsumerEngine::StormResimsPerSecond));
		}
		else
		{
			CheckConverged(ConsumerEngine::MakeId(Id, TEXT("1")), Box, TEXT("box"));
			CheckConverged(ConsumerEngine::MakeId(Id, TEXT("2")), Vehicle, TEXT("vehicle"));
		}
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysConsumerModularVehicleSpec::RunForcedResims(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* Id = ForcedResimsId != nullptr ? ForcedResimsId : TEXT("CON-MVH-04");
	FNetPhysBodyId Vehicle;
	if (!SetUpVehicle(MakeFixtureOptions(Context), [](IHost&) {}, Vehicle))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const double StartX = GetStatus(Vehicle, ServerWorld).Location.X;

	/** The throttle is held for half a second and let go for a second and a half, five times over the ten seconds of the case, with a resimulation asked for every second frame. */
	constexpr int32 NumRequests = 150;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	for (int32 RequestIndex = 0; RequestIndex < NumRequests; ++RequestIndex)
	{
		SetThrottle(Vehicle, (RequestIndex % 30) < 8 ? 1.0 : 0.0);
		Fixture.RequestResim(Vehicle, OwnerClient, ResimDepth);
		Fixture.TickFrames(2);
	}
	SetThrottle(Vehicle, 0.0);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ServerTravelCm = GetStatus(Vehicle, ServerWorld).Location.X - StartX;
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ServerTravelCm"), ServerTravelCm);
	if (!Check(*ConsumerEngine::MakeId(Id, TEXT("Resims")), NumResims >= NumRequests - 5 && ServerTravelCm >= 100.0,
		FString::Printf(TEXT("%d requests two frames apart gave %d resimulations on the owner while the server's vehicle moved %.1f cm (at least %d resimulations and 100 cm expected)"), NumRequests, NumResims, ServerTravelCm, NumRequests - 5)))
	{
		return;
	}
	const int32 LatestFrame = Recorder.GetLatestServerFrame(ServerWorld, Vehicle.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Vehicle.Index, StartFrame, LatestFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("MaxErrorCm"), ErrorCm);
	if (OwnerFrameRatio > 1)
	{
		/** The owner has a row for every second server frame; its last belief is held to the bound of an owner at the server's rate. */
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), NumFramesCompared > 150 && ErrorCm <= ConsumerEngine::RestCm,
			FString::Printf(TEXT("over %d server frames the last belief of the owner at frame ratio %d of the vehicle is at most %.3f cm from the server's at the same server frame (at most %.0f cm expected: a resimulated step takes the input recorded for it, not the latest)"), NumFramesCompared, OwnerFrameRatio, ErrorCm, ConsumerEngine::RestCm));
	}
	else
	{
		Check(*ConsumerEngine::MakeId(Id, TEXT("1")), NumFramesCompared > 300 && ErrorCm <= ConsumerEngine::RestCm,
			FString::Printf(TEXT("over %d server frames the owner's last belief of the vehicle is at most %.3f cm from the server's at the same server frame (at most %.0f cm expected: a resimulated step takes the input recorded for it, not the latest)"), NumFramesCompared, ErrorCm, ConsumerEngine::RestCm));
	}
	CheckConverged(ConsumerEngine::MakeId(Id, TEXT("2")), Vehicle, TEXT("vehicle"));
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
