// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysScenarioPawnStand.h"
#include "NetPhysTestPlatformTypes.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"
#include "Templates/FunctionFwd.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Pawn, the pawn against the world: a wall, a ledge over a triangle mesh and over a height field, and kinematic platforms it rides. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnWorldSpec, "Scenario.Pawn", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What the pawn drives into. */
	enum class EObstacle : uint8
	{
		Wall,
		/** Off a ledge onto triangles. */
		TriangleMesh,
		/** Off a ledge onto a height field. */
		HeightField,
	};

	/** What rider and platform do. */
	enum class ERide : uint8
	{
		/** The rider stands on a platform that travels. */
		Standing,
		/** The rider walks forth and back on a platform that travels. */
		Moving,
		/** The rider stands off the centre of a platform that turns. */
		Turning,
	};

	struct FRideScene
	{
		UE::NetPhysics::Tests::FNetPhysBodyId Rider;
		UE::NetPhysics::Tests::FNetPhysBodyId Platform;
		int32 StartServerFrame = 0;
	};

	/** What a ride on a platform the server drives measured in its first clean run: the resimulations of owner plus observer per second, and the farthest a client had the rider from its place on the platform. */
	struct FDrivenPins
	{
		double ResimsPerSecond = 0.0;
		double SlipCm = 0.0;
	};

	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunObstacle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EObstacle Obstacle);
	/** Sets up a platform and a rider on it and ticks to ten frames before the platform starts; false when a set-up check failed. */
	bool SetUpRide(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model, const UE::NetPhysics::Tests::FNetPhysPlatformParams& PlatformParams, const FVector& RiderOffset, FRideScene& OutScene);
	/** The script of a ride: its phases in order, ticked by TickPhase, with the rider's input set between them. */
	void PlayRide(ERide Ride, UE::NetPhysics::Tests::FNetPhysBodyId Rider, TFunctionRef<void(const TCHAR* Phase, int32 NumFrames)> TickPhase);
	/** The ride with a platform that stays where it is, ticked without the scenario: the resimulations of owner and observer the rider's own script costs. False when the fixture could not run it. */
	bool CountResimsOnStillPlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model, ERide Ride, int32 OutNumResims[2]);
	void RunFramePlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, ERide Ride);
	void RunDrivenPlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, UE::NetPhysics::Tests::ENetPhysPlatformDrive Drive, const FDrivenPins& Pins);
	/** Logs a ride of one world under Who and returns it. */
	UE::NetPhysics::Tests::PawnStand::FRide LogRide(const TCHAR* Who, int32 WorldIndex, const FRideScene& Scene, int32 FromServerFrame, int32 ToServerFrame);
	static UE::NetPhysics::Tests::FNetPhysPlatformParams MakePlatformParams(ERide Ride, bool bMoves);
	static bool IsWithinFactor(double Value, double Pin);

	static constexpr double HoldInput = 0.5;
	/** The top of a platform: 25 cm above its centre at height 100. */
	static constexpr double PlatformTopZ = 125.0;
	/** How far from the platform's centre the centre of a 100 cm rider can be with all of it on a platform 500 cm wide. */
	static constexpr double MaxReachOnPlatformCm = 200.0;
	/** Two periods of four seconds and the ten frames before the platform starts. */
	static constexpr int32 NumRideFrames = 250;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnWorldSpec)

void FNetPhysScenarioPawnWorldSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysScenarioPawnWorldSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString WallId = PawnStand::MakeCaseId(TEXT("SC-PWN-05a"), Model);
	Case(PawnStand::MakeCaseName(WallId, TEXT("Drive into a static wall"), Model), [this, Context, WallId, Model]()
	{
		RunObstacle(Context, WallId, Model, EObstacle::Wall);
	}, ENetPhysHostCapability::Pawn);

	const FString TriangleMeshId = PawnStand::MakeCaseId(TEXT("SC-PWN-05b"), Model);
	Case(PawnStand::MakeCaseName(TriangleMeshId, TEXT("Drive off a ledge onto a triangle mesh"), Model), [this, Context, TriangleMeshId, Model]()
	{
		RunObstacle(Context, TriangleMeshId, Model, EObstacle::TriangleMesh);
	}, ENetPhysHostCapability::Pawn);

	const FString HeightFieldId = PawnStand::MakeCaseId(TEXT("SC-PWN-05c"), Model);
	Case(PawnStand::MakeCaseName(HeightFieldId, TEXT("Drive off a ledge onto a height field"), Model), [this, Context, HeightFieldId, Model]()
	{
		RunObstacle(Context, HeightFieldId, Model, EObstacle::HeightField);
	}, ENetPhysHostCapability::Pawn);

	const FString HeightFieldRestId = PawnStand::MakeCaseId(TEXT("SC-PWN-05c"), Model) + TEXT("r");
	if (RestRule::HasRestCaseOfItsOwn(HeightFieldId))
	{
		Case(PawnStand::MakeCaseName(HeightFieldRestId, TEXT("Drive off a ledge onto a height field, the pawn rests where the server has it"), Model), [this, Context, HeightFieldRestId, Model]()
		{
			RunObstacle(Context, HeightFieldRestId, Model, EObstacle::HeightField);
		}, ENetPhysHostCapability::Pawn);
	}

	const FString StandingId = PawnStand::MakeCaseId(TEXT("SC-PWN-09a"), Model);
	Case(PawnStand::MakeCaseName(StandingId, TEXT("Standing on a platform that travels by the server frame"), Model), [this, Context, StandingId, Model]()
	{
		RunFramePlatform(Context, StandingId, Model, ERide::Standing);
	}, ENetPhysHostCapability::Pawn);

	const FString MovingId = PawnStand::MakeCaseId(TEXT("SC-PWN-09b"), Model);
	Case(PawnStand::MakeCaseName(MovingId, TEXT("Walking on a platform that travels by the server frame"), Model), [this, Context, MovingId, Model]()
	{
		RunFramePlatform(Context, MovingId, Model, ERide::Moving);
	}, ENetPhysHostCapability::Pawn);

	const FString TurningId = PawnStand::MakeCaseId(TEXT("SC-PWN-09c"), Model);
	Case(PawnStand::MakeCaseName(TurningId, TEXT("Standing on a platform that turns by the server frame"), Model), [this, Context, TurningId, Model]()
	{
		RunFramePlatform(Context, TurningId, Model, ERide::Turning);
	}, ENetPhysHostCapability::Pawn);

	const FString MoverId = PawnStand::MakeCaseId(TEXT("SC-PWN-13a"), Model);
	Case(PawnStand::MakeCaseName(MoverId, TEXT("Rider on a platform the server moves and replicates"), Model), [this, Context, MoverId, Model]()
	{
		/** Characterization: the clients resimulate 5.65 times per second and have the rider up to 55.7 cm from its place on the platform; on the server it stays within 0.05 cm. */
		RunDrivenPlatform(Context, MoverId, Model, ENetPhysPlatformDrive::ReplicatedMover, FDrivenPins{ 5.65, 55.7 });
	}, ENetPhysHostCapability::Pawn);

	const FString MoverRestId = PawnStand::MakeCaseId(TEXT("SC-PWN-13a"), Model) + TEXT("r");
	if (RestRule::HasRestCaseOfItsOwn(MoverId))
	{
		Case(PawnStand::MakeCaseName(MoverRestId, TEXT("Rider on a platform the server moves and replicates, the pawn rests where the server has it"), Model), [this, Context, MoverRestId, Model]()
		{
			RunDrivenPlatform(Context, MoverRestId, Model, ENetPhysPlatformDrive::ReplicatedMover, FDrivenPins{ 5.65, 55.7 });
		}, ENetPhysHostCapability::Pawn);
	}

	const FString KeyframedId = PawnStand::MakeCaseId(TEXT("SC-PWN-13b"), Model);
	Case(PawnStand::MakeCaseName(KeyframedId, TEXT("Rider on a platform every machine keyframes from the server's clock"), Model), [this, Context, KeyframedId, Model]()
	{
		/** Characterization: the clients resimulate 4.24 times per second and have the rider up to 42.0 cm from its place on the platform; on the server it stays within 0.05 cm. */
		RunDrivenPlatform(Context, KeyframedId, Model, ENetPhysPlatformDrive::KeyframedFromServerTime, FDrivenPins{ 4.24, 42.0 });
	}, ENetPhysHostCapability::Pawn);

	const FString KeyframedRestId = PawnStand::MakeCaseId(TEXT("SC-PWN-13b"), Model) + TEXT("r");
	if (RestRule::HasRestCaseOfItsOwn(KeyframedId))
	{
		Case(PawnStand::MakeCaseName(KeyframedRestId, TEXT("Rider on a platform every machine keyframes from the server's clock, the pawn rests where the server has it"), Model), [this, Context, KeyframedRestId, Model]()
		{
			RunDrivenPlatform(Context, KeyframedRestId, Model, ENetPhysPlatformDrive::KeyframedFromServerTime, FDrivenPins{ 4.24, 42.0 });
		}, ENetPhysHostCapability::Pawn);
	}

	const FString TeleportedId = PawnStand::MakeCaseId(TEXT("SC-PWN-13c"), Model);
	Case(PawnStand::MakeCaseName(TeleportedId, TEXT("Rider on a platform the server teleports every frame"), Model), [this, Context, TeleportedId, Model]()
	{
		/** Characterization: the clients resimulate 7.06 times per second; a platform that is teleported carries nothing, so the rider is left 200 cm behind on the server and 198.7 cm on a client. */
		RunDrivenPlatform(Context, TeleportedId, Model, ENetPhysPlatformDrive::TeleportedEveryFrame, FDrivenPins{ 7.06, 198.7 });
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysScenarioPawnWorldSpec::IsWithinFactor(double Value, double Pin)
{
	return Pin == 0.0 ? Value == 0.0 : (Value >= Pin / 1.5 && Value <= Pin * 1.5);
}

void FNetPhysScenarioPawnWorldSpec::RunObstacle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EObstacle Obstacle)
{
	using namespace UE::NetPhysics::Tests;

	const bool bWall = Obstacle == EObstacle::Wall;
	/** A terrain is its own ground: a bowl 20 m across whose lowest point is at height 0. */
	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context), /*bWithFloor*/ bWall))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams FixedParams;
	FixedParams.bSimulatePhysics = false;
	FVector PawnLocation(0.0, 0.0, PawnStand::RestZ);
	if (bWall)
	{
		/** A wall 20 cm thick whose near face is 340 cm from the pawn's. */
		FixedParams.Location = FVector(400.0, 0.0, 100.0);
		FixedParams.HalfExtent = FVector(10.0, 200.0, 100.0);
	}
	else
	{
		Host.SpawnTerrain(Obstacle == EObstacle::HeightField ? ENetPhysTerrain::HeightField : ENetPhysTerrain::TriangleMesh, FVector::ZeroVector);
		/** A ledge 3 m square whose top is 300 cm above the lowest point of the terrain and whose edge is 300 cm short of it. */
		FixedParams.Location = FVector(-450.0, 0.0, 275.0);
		FixedParams.HalfExtent = FVector(150.0, 150.0, 25.0);
		PawnLocation = FVector(-500.0, 0.0, 300.0 + PawnStand::RestZ);
	}
	Host.SpawnBody(FixedParams);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnStand::MakePawnParams(Model, PawnLocation, PawnStand::OwnerClient));
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Pawn);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(HoldInput, 0.0));
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	/** Into the wall the direction is held for three seconds; off the ledge it is let go once the pawn is over the edge, so the pawn lands in the bowl and stays there. */
	Scenario.BeginPhase(TEXT("steady"));
	PawnStand::Tick(Scenario, Trace, Fixture, bWall ? 60 : 10);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, bWall ? 120 : 170);
	Scenario.EndPhase();

	/** The contact: the first step that took 100 cm/s off the pawn's speed towards the wall, or off its fall. */
	const FVector ContactAxis = bWall ? FVector::ForwardVector : FVector::UpVector;
	const double ContactChange = bWall ? -100.0 : 100.0;
	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	const int32 ServerContact = PawnStand::FindVelocityChangeFrame(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, ENetPhysPass::Last, ContactAxis, ContactChange, StartFrame, LastFrame);
	const int32 OwnerContact = PawnStand::FindVelocityChangeFrame(Recorder, OwnerWorld, Pawn, ENetPhysPass::First, ContactAxis, ContactChange, StartFrame, LastFrame);
	const int32 ObserverContact = PawnStand::FindVelocityChangeFrame(Recorder, ObserverWorld, Pawn, ENetPhysPass::Last, ContactAxis, ContactChange, StartFrame, LastFrame);
	const int32 ObserverFirstContact = PawnStand::FindVelocityChangeFrame(Recorder, ObserverWorld, Pawn, ENetPhysPass::First, ContactAxis, ContactChange, StartFrame, LastFrame);
	FNetPhysStateRow ContactRow;
	FNetPhysStateRow EndRow;
	const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ServerContact, ENetPhysPass::Last, ContactRow) && PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, EndRow);
	LogValue(TEXT("ServerContactFrame"), ServerContact - StartFrame);
	LogValue(TEXT("OwnerFirstContactFrame"), OwnerContact - StartFrame);
	LogValue(TEXT("ObserverContactFrame"), ObserverContact - StartFrame);
	LogValue(TEXT("ObserverFirstContactFrame"), ObserverFirstContact - StartFrame);
	LogValue(TEXT("ServerEndX"), EndRow.Position.X);
	LogValue(TEXT("ServerEndZ"), EndRow.Position.Z);
	/** At the wall the pawn stops with its face on the wall's; off the ledge it lands more than a metre below the ledge's top and comes to rest in the bowl. */
	const bool bInBowl = FMath::Abs(EndRow.Position.X) < 900.0 && FMath::Abs(EndRow.Position.Y) < 900.0 && EndRow.Position.Z > 0.0 && EndRow.Position.Z < 250.0;
	const bool bScript = ServerContact != INDEX_NONE && bHasRows && (bWall ? (EndRow.Position.X > 300.0 && EndRow.Position.X < 345.0) : (ContactRow.Position.Z < 250.0 && bInBowl));
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bScript, FString::Printf(TEXT("on the server the pawn met the obstacle on script frame %d at height %.1f and ended at x %.1f, height %.1f"), ServerContact - StartFrame, ContactRow.Position.Z, EndRow.Position.X, EndRow.Position.Z)))
	{
		return;
	}
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), OwnerContact != INDEX_NONE && FMath::Abs(OwnerContact - ServerContact) <= 1,
		FString::Printf(TEXT("the owner's first simulation has the contact on script frame %d and the server on frame %d (at most one step apart expected)"), OwnerContact - StartFrame, ServerContact - StartFrame));
	Check(*PawnStand::MakeId(CaseId, TEXT("2")), ObserverContact != INDEX_NONE && FMath::Abs(ObserverContact - ServerContact) <= 1,
		FString::Printf(TEXT("the observer has the contact on script frame %d and the server on frame %d (at most one step apart expected; the observer's first simulation had it on frame %d)"), ObserverContact - StartFrame, ServerContact - StartFrame, ObserverFirstContact - StartFrame));
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld) - OwnerResimsBefore);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("3"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

UE::NetPhysics::Tests::FNetPhysPlatformParams FNetPhysScenarioPawnWorldSpec::MakePlatformParams(ERide Ride, bool bMoves)
{
	UE::NetPhysics::Tests::FNetPhysPlatformParams Params;
	Params.Location = FVector(0.0, 0.0, PlatformTopZ - 25.0);
	Params.NumPeriods = 2;
	if (bMoves && Ride == ERide::Turning)
	{
		Params.YawDegreesPerSecond = 45.0f;
	}
	else if (bMoves)
	{
		/** 3 m there and back in four seconds: 236 cm/s and 370 cm/s^2 at most, which the pawn's friction of 686 cm/s^2 holds. */
		Params.Travel = FVector(300.0, 0.0, 0.0);
	}
	return Params;
}

bool FNetPhysScenarioPawnWorldSpec::SetUpRide(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model, const UE::NetPhysics::Tests::FNetPhysPlatformParams& PlatformParams, const FVector& RiderOffset, FRideScene& OutScene)
{
	using namespace UE::NetPhysics::Tests;

	/** The clients are synced before the platform spawns: its start frame is then far enough ahead for every machine to know it in time. */
	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPlatformParams Params = PlatformParams;
	Params.StartServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 150;
	OutScene.StartServerFrame = Params.StartServerFrame;
	OutScene.Platform = Host.SpawnPlatform(Params);
	OutScene.Rider = Host.SpawnPawn(PawnStand::MakePawnParams(Model, Params.Location + FVector(RiderOffset.X, RiderOffset.Y, 25.0 + PawnStand::RestZ), PawnStand::OwnerClient));
	const FNetPhysBodyId Pawns[] = { OutScene.Rider };
	if (!Check(TEXT("Setup.Platform"), OutScene.Platform.IsValid(), TEXT("the host spawned the platform")) || !PawnStand::FinishSetUp(*this, Pawns))
	{
		return false;
	}
	const int32 NumFramesToWait = Params.StartServerFrame - 10 - Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	if (!Check(TEXT("Setup.Start"), NumFramesToWait >= 0, FString::Printf(TEXT("the scene was set up %d frames before the platform's start frame (10 or more expected)"), NumFramesToWait + 10)))
	{
		return false;
	}
	return NumFramesToWait == 0 || Fixture.TickPhysicsFrames(NumFramesToWait);
}

void FNetPhysScenarioPawnWorldSpec::PlayRide(ERide Ride, UE::NetPhysics::Tests::FNetPhysBodyId Rider, TFunctionRef<void(const TCHAR* Phase, int32 NumFrames)> TickPhase)
{
	UE::NetPhysics::Tests::IHost& Host = Fixture.GetHost();
	if (Ride != ERide::Moving)
	{
		TickPhase(TEXT("ride"), NumRideFrames);
		TickPhase(TEXT("tail"), 90);
		return;
	}
	/** The rider walks along the platform's travel and back while the platform swings: a third of a second of drive each way. */
	TickPhase(TEXT("wait"), 30);
	Host.SetPawnMoveInput(Rider, FVector2D(HoldInput, 0.0));
	TickPhase(TEXT("press"), 10);
	Host.SetPawnMoveInput(Rider, FVector2D::ZeroVector);
	TickPhase(TEXT("release"), 40);
	Host.SetPawnMoveInput(Rider, FVector2D(-HoldInput, 0.0));
	TickPhase(TEXT("back"), 10);
	Host.SetPawnMoveInput(Rider, FVector2D::ZeroVector);
	TickPhase(TEXT("rest"), NumRideFrames - 90);
	TickPhase(TEXT("tail"), 90);
}

bool FNetPhysScenarioPawnWorldSpec::CountResimsOnStillPlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model, ERide Ride, int32 OutNumResims[2])
{
	using namespace UE::NetPhysics::Tests;

	FRideScene Scene;
	if (!SetUpRide(Context, Model, MakePlatformParams(Ride, /*bMoves*/ false), FVector::ZeroVector, Scene))
	{
		return false;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	PlayRide(Ride, Scene.Rider, [this](const TCHAR* Phase, int32 NumFrames)
	{
		Fixture.TickFrames(NumFrames);
	});
	OutNumResims[PawnStand::OwnerClient] = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	OutNumResims[PawnStand::ObserverClient] = Recorder.NumResims(ObserverWorld) - ObserverResimsBefore;
	return true;
}

UE::NetPhysics::Tests::PawnStand::FRide FNetPhysScenarioPawnWorldSpec::LogRide(const TCHAR* Who, int32 WorldIndex, const FRideScene& Scene, int32 FromServerFrame, int32 ToServerFrame)
{
	const UE::NetPhysics::Tests::PawnStand::FRide Ride = UE::NetPhysics::Tests::PawnStand::MeasureRide(Fixture.GetRecorder(), WorldIndex, Scene.Rider, Scene.Platform, FromServerFrame, ToServerFrame);
	LogValue(*FString::Printf(TEXT("%sRiderSlipCm"), Who), Ride.MaxSlipCm);
	LogValue(*FString::Printf(TEXT("%sRiderReachCm"), Who), Ride.MaxReachCm);
	LogValue(*FString::Printf(TEXT("%sRiderRiseCm"), Who), Ride.MaxRiseCm);
	LogValue(*FString::Printf(TEXT("%sRiderDropCm"), Who), Ride.MaxDropCm);
	return Ride;
}

void FNetPhysScenarioPawnWorldSpec::RunFramePlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, ERide Ride)
{
	using namespace UE::NetPhysics::Tests;

	/** What the rider's own walk costs on a platform at rest; a rider that stands costs nothing. */
	int32 StillResims[2] = { 0, 0 };
	if (Ride == ERide::Moving)
	{
		if (!CountResimsOnStillPlatform(Context, Model, Ride, StillResims))
		{
			return;
		}
		Fixture.TearDown();
	}

	FRideScene Scene;
	/** On a platform that turns the rider stands 150 cm off the centre, so the platform has to carry it round. */
	const FVector RiderOffset(Ride == ERide::Turning ? 150.0 : 0.0, 0.0, 0.0);
	if (!SetUpRide(Context, Model, MakePlatformParams(Ride, /*bMoves*/ true), RiderOffset, Scene))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Scene.Rider, TEXT("Rider"));
	Scenario.Track(Scene.Platform, TEXT("Platform"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Scene.Rider);
	Trace.Track(Scene.Platform);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	PlayRide(Ride, Scene.Rider, [this, &Scenario, &Trace](const TCHAR* Phase, int32 NumFrames)
	{
		Scenario.BeginPhase(Phase);
		PawnStand::Tick(Scenario, Trace, Fixture, NumFrames);
	});
	Scenario.EndPhase();

	/** Half a period after its start the platform is at the far end of its travel, or has turned 67.5 degrees. */
	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Scene.Platform.Index);
	FNetPhysStateRow FarRow;
	const bool bHasFarRow = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Scene.Platform.Index, Scene.StartServerFrame + 60, ENetPhysPass::Last, FarRow);
	const double FarCm = FarRow.Position.X;
	const double FarDegrees = FMath::RadiansToDegrees(FarRow.Rotation.AngularDistance(FQuat::Identity));
	LogValue(TEXT("PlatformFarCm"), FarCm);
	LogValue(TEXT("PlatformFarDegrees"), FarDegrees);
	const bool bPlatformMoved = bHasFarRow && (Ride == ERide::Turning ? FMath::IsNearlyEqual(FarDegrees, 67.5, 0.5) : FMath::IsNearlyEqual(FarCm, 300.0, 0.5));
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bPlatformMoved, FString::Printf(TEXT("on the server the platform is at x %.2f, turned %.2f degrees, 60 frames after its start (300 cm, or 67.5 degrees for the platform that turns, expected)"), FarCm, FarDegrees)))
	{
		return;
	}

	const PawnStand::FRide ServerRide = LogRide(TEXT("Server"), FNetPhysFixture::ServerWorldIndex, Scene, StartFrame, LastFrame);
	const PawnStand::FRide OwnerRide = LogRide(TEXT("Owner"), OwnerWorld, Scene, StartFrame, LastFrame);
	const PawnStand::FRide ObserverRide = LogRide(TEXT("Observer"), ObserverWorld, Scene, StartFrame, LastFrame);
	const double MaxReachCm = FMath::Max3(ServerRide.MaxReachCm, OwnerRide.MaxReachCm, ObserverRide.MaxReachCm);
	const double MaxLiftCm = FMath::Max3(FMath::Max(ServerRide.MaxRiseCm, ServerRide.MaxDropCm), FMath::Max(OwnerRide.MaxRiseCm, OwnerRide.MaxDropCm), FMath::Max(ObserverRide.MaxRiseCm, ObserverRide.MaxDropCm));
	const bool bAllMeasured = ServerRide.NumFrames > 0 && OwnerRide.NumFrames > 0 && ObserverRide.NumFrames > 0;
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), bAllMeasured && MaxReachCm <= MaxReachOnPlatformCm && MaxLiftCm <= 10.0,
		FString::Printf(TEXT("the rider's centre is at most %.1f cm from the platform's centre along a side and %.2f cm off its riding height, over server, owner and observer (at most %.0f cm and 10 cm expected: all of the rider on the platform)"), MaxReachCm, MaxLiftCm, MaxReachOnPlatformCm));

	double OwnerPoseCm = 0.0;
	double OwnerPoseDegrees = 0.0;
	int32 NumOwnerRows = 0;
	double ObserverPoseCm = 0.0;
	double ObserverPoseDegrees = 0.0;
	int32 NumObserverRows = 0;
	PawnStand::MeasurePoseDifference(Recorder, OwnerWorld, Scene.Platform, StartFrame, Recorder.NumResims(OwnerWorld), OwnerPoseCm, OwnerPoseDegrees, NumOwnerRows);
	PawnStand::MeasurePoseDifference(Recorder, ObserverWorld, Scene.Platform, StartFrame, Recorder.NumResims(ObserverWorld), ObserverPoseCm, ObserverPoseDegrees, NumObserverRows);
	LogValue(TEXT("OwnerPlatformPoseCm"), OwnerPoseCm);
	LogValue(TEXT("OwnerPlatformPoseDegrees"), OwnerPoseDegrees);
	LogValue(TEXT("OwnerPlatformRows"), NumOwnerRows);
	LogValue(TEXT("ObserverPlatformPoseCm"), ObserverPoseCm);
	LogValue(TEXT("ObserverPlatformPoseDegrees"), ObserverPoseDegrees);
	LogValue(TEXT("ObserverPlatformRows"), NumObserverRows);
	Check(*PawnStand::MakeId(CaseId, TEXT("2")), NumOwnerRows > 0 && NumObserverRows > 0 && FMath::Max(OwnerPoseCm, ObserverPoseCm) <= 0.01 && FMath::Max(OwnerPoseDegrees, ObserverPoseDegrees) <= 0.01,
		FString::Printf(TEXT("at the start of a step of the same server frame, resimulated steps included, the platform is at most %.4f cm and %.4f degrees from the server's on the owner (%d rows) and %.4f cm and %.4f degrees on the observer (%d rows); the same pose expected"),
			OwnerPoseCm, OwnerPoseDegrees, NumOwnerRows, ObserverPoseCm, ObserverPoseDegrees, NumObserverRows));

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - ObserverResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerResimsOnStillPlatform"), StillResims[PawnStand::OwnerClient]);
	LogValue(TEXT("ObserverResimsOnStillPlatform"), StillResims[PawnStand::ObserverClient]);
	Check(*PawnStand::MakeId(CaseId, TEXT("3")), NumOwnerResims <= StillResims[PawnStand::OwnerClient] && NumObserverResims <= StillResims[PawnStand::ObserverClient],
		FString::Printf(TEXT("the owner resimulated %d times and the observer %d times; with the platform at rest the same script costs %d and %d (no more expected: the platform causes no resimulation)"),
			NumOwnerResims, NumObserverResims, StillResims[PawnStand::OwnerClient], StillResims[PawnStand::ObserverClient]));
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("4"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioPawnWorldSpec::RunDrivenPlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, UE::NetPhysics::Tests::ENetPhysPlatformDrive Drive, const FDrivenPins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	/** 2 m there and back: a rider the platform leaves where it stands still has its centre over the platform. */
	FNetPhysPlatformParams PlatformParams = MakePlatformParams(ERide::Standing, /*bMoves*/ true);
	PlatformParams.Drive = Drive;
	PlatformParams.Travel = FVector(200.0, 0.0, 0.0);
	FRideScene Scene;
	if (!SetUpRide(Context, Model, PlatformParams, FVector::ZeroVector, Scene))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Scene.Rider, TEXT("Rider"));
	Scenario.Track(Scene.Platform, TEXT("Platform"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Scene.Rider);
	Trace.Track(Scene.Platform);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	PlayRide(ERide::Standing, Scene.Rider, [this, &Scenario, &Trace](const TCHAR* Phase, int32 NumFrames)
	{
		Scenario.BeginPhase(Phase);
		PawnStand::Tick(Scenario, Trace, Fixture, NumFrames);
	});
	Scenario.EndPhase();

	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Scene.Platform.Index);
	double ServerTravelCm = 0.0;
	for (int32 ServerFrame = StartFrame; ServerFrame <= LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow PlatformRow;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Scene.Platform.Index, ServerFrame, ENetPhysPass::Last, PlatformRow))
		{
			ServerTravelCm = FMath::Max(ServerTravelCm, PlatformRow.Position.X);
		}
	}
	LogValue(TEXT("ServerPlatformTravelCm"), ServerTravelCm);
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), ServerTravelCm > 190.0 && ServerTravelCm < 210.0, FString::Printf(TEXT("on the server the platform travelled %.1f cm (200 cm expected)"), ServerTravelCm)))
	{
		return;
	}

	const PawnStand::FRide ServerRide = LogRide(TEXT("Server"), FNetPhysFixture::ServerWorldIndex, Scene, StartFrame, LastFrame);
	const PawnStand::FRide OwnerRide = LogRide(TEXT("Owner"), OwnerWorld, Scene, StartFrame, LastFrame);
	const PawnStand::FRide ObserverRide = LogRide(TEXT("Observer"), ObserverWorld, Scene, StartFrame, LastFrame);
	const double MaxReachCm = FMath::Max3(ServerRide.MaxReachCm, OwnerRide.MaxReachCm, ObserverRide.MaxReachCm);
	const double MaxRiseCm = FMath::Max3(ServerRide.MaxRiseCm, OwnerRide.MaxRiseCm, ObserverRide.MaxRiseCm);
	const bool bAllMeasured = ServerRide.NumFrames > 0 && OwnerRide.NumFrames > 0 && ObserverRide.NumFrames > 0;
	/** Ejected: thrown up off the platform, or pushed until its centre is past the platform's edge. */
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), bAllMeasured && MaxRiseCm <= 20.0 && MaxReachCm <= 250.0,
		FString::Printf(TEXT("the rider's centre rises at most %.2f cm above its riding height and is at most %.1f cm from the platform's centre along a side, over server, owner and observer (at most 20 cm and 250 cm expected: not ejected)"), MaxRiseCm, MaxReachCm));

	double OwnerPoseCm = 0.0;
	double ObserverPoseCm = 0.0;
	double UnusedDegrees = 0.0;
	int32 NumUnusedRows = 0;
	PawnStand::MeasurePoseDifference(Recorder, OwnerWorld, Scene.Platform, StartFrame, 0, OwnerPoseCm, UnusedDegrees, NumUnusedRows);
	PawnStand::MeasurePoseDifference(Recorder, ObserverWorld, Scene.Platform, StartFrame, 0, ObserverPoseCm, UnusedDegrees, NumUnusedRows);
	LogValue(TEXT("OwnerPlatformBehindCm"), OwnerPoseCm);
	LogValue(TEXT("ObserverPlatformBehindCm"), ObserverPoseCm);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - OwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - ObserverResimsBefore;
	const double ResimsPerSecond = static_cast<double>(NumOwnerResims + NumObserverResims) / (static_cast<double>(NumRideFrames + 90) * static_cast<double>(Fixture.GetStepSeconds()));
	const double ClientSlipCm = FMath::Max(OwnerRide.MaxSlipCm, ObserverRide.MaxSlipCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("ClientResimsPerSecond"), ResimsPerSecond);
	LogValue(TEXT("ClientRiderSlipCm"), ClientSlipCm);
	/** Characterization: a platform that is no function of the server frame is on another timeline than a predicted rider; these two numbers are what that costs today. */
	Check(*PawnStand::MakeId(CaseId, TEXT("Char1")), IsWithinFactor(ResimsPerSecond, Pins.ResimsPerSecond),
		FString::Printf(TEXT("owner and observer resimulated %.2f times per second over the ride (pinned at %.2f, within a factor of 1.5)"), ResimsPerSecond, Pins.ResimsPerSecond));
	Check(*PawnStand::MakeId(CaseId, TEXT("Char2")), IsWithinFactor(ClientSlipCm, Pins.SlipCm),
		FString::Printf(TEXT("a client has the rider up to %.2f cm from its place on the platform (pinned at %.2f cm, within a factor of 1.5; on the server %.2f cm)"), ClientSlipCm, Pins.SlipCm, ServerRide.MaxSlipCm));
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("2"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
