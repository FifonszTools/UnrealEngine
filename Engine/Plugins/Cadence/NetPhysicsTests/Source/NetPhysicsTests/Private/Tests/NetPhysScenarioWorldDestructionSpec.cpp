// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysScenarioWorldDestruction.h"
#include "NetPhysScenarioWorldStand.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.World, destruction: a geometry collection broken by an impact and by strain, moved by velocities, and under noise, uniform, radial, sleeping and disable fields. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldDestructionSpec, "Scenario.World", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	NETPHYS_WORLD_STAND_SPEC_MEMBERS()
	using FDestructionStand = UE::NetPhysics::Tests::WorldStand::FDestructionStand;

	/** bJudgePlace false: the state of the collection as every machine shows it; true: where every machine has its pieces. */
	void BreakOnLanding(FWorldStand& Stand, bool bJudgePlace);
	void BreakByStrain(FWorldStand& Stand, bool bJudgePlace);
	void ScatterByNoise(FWorldStand& Stand, bool bJudgePlace);
	void PushByUniformField(FWorldStand& Stand, bool bJudgePlace);
	void PushApartByRadialField(FWorldStand& Stand, bool bJudgePlace);
	void SleepByField(FWorldStand& Stand, bool bJudgePlace);
	void DisableByField(FWorldStand& Stand, bool bJudgePlace);
	void Spin(FWorldStand& Stand, bool bJudgePlace);
	void PushAlong(FWorldStand& Stand, bool bJudgePlace);

	/** Defines a stand twice in every mode: under StateId for the state every machine shows, under PlaceId for where every machine has the pieces. */
	void DefineStandPair(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StateId, const TCHAR* PlaceId, const TCHAR* Title, void (FNetPhysScenarioWorldDestructionSpec::*Run)(FWorldStand&, bool));

	/** Sets the stand up with one collection and ticks until every machine has it whole; false when the stand cannot run. */
	bool BeginWithCollection(FWorldStand& Stand, FDestructionStand& Destruction, const UE::NetPhysics::Tests::FNetPhysCollectionParams& Params);
	/** The server alone strains every piece past its threshold and the stand waits for the pieces to lie loose; false when the server's collection did not break into all its pieces. */
	bool BreakIntoPieces(FWorldStand& Stand, FDestructionStand& Destruction);
	/** The checks every destruction stand ends with: the server at rest, every machine agreeing with it on the state or on the place, and the hash. */
	void JudgeEnd(FWorldStand& Stand, FDestructionStand& Destruction, bool bJudgePlace);
	/** How far the furthest piece of a reading is from where the same piece is in another, in cm. */
	static double MeasureMaxPieceMove(const UE::NetPhysics::Tests::FNetPhysCollectionState& From, const UE::NetPhysics::Tests::FNetPhysCollectionState& To);

	/** Where the row of pieces rests on the floor. */
	static FVector GetRestLocation()
	{
		return FVector(0.0, 0.0, 25.0);
	}

	/** Taken from the first clean run at 1.5 times the worst measured among the stands whose machines came to agree: a piece 0.624 cm (sleeping field) and 0.451 degrees (anchored collection) from the server's, the same in every mode. */
	static constexpr double ToleranceCm = 0.94;
	static constexpr double ToleranceDegrees = 0.68;
	/** A strain far above the threshold of a piece. */
	static constexpr float BreakingStrain = 1.0e7f;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldDestructionSpec)

NETPHYS_DEFINE_WORLD_STAND_SPEC_MEMBERS(FNetPhysScenarioWorldDestructionSpec)

void FNetPhysScenarioWorldDestructionSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineStandPair(Context, TEXT("SC-WLD-06a"), TEXT("SC-WLD-06ap"), TEXT("Collection thrown up that breaks when it lands"), &FNetPhysScenarioWorldDestructionSpec::BreakOnLanding);
		DefineStandPair(Context, TEXT("SC-WLD-06b"), TEXT("SC-WLD-06bp"), TEXT("Anchored collection broken at its free end by external strain"), &FNetPhysScenarioWorldDestructionSpec::BreakByStrain);
		DefineStandPair(Context, TEXT("SC-WLD-06c"), TEXT("SC-WLD-06cp"), TEXT("Pieces scattered by a noise field"), &FNetPhysScenarioWorldDestructionSpec::ScatterByNoise);
		DefineStandPair(Context, TEXT("SC-WLD-06d"), TEXT("SC-WLD-06dp"), TEXT("Collection pushed by a uniform field"), &FNetPhysScenarioWorldDestructionSpec::PushByUniformField);
		DefineStandPair(Context, TEXT("SC-WLD-06e"), TEXT("SC-WLD-06ep"), TEXT("Pieces pushed apart by a radial field"), &FNetPhysScenarioWorldDestructionSpec::PushApartByRadialField);
		DefineStandPair(Context, TEXT("SC-WLD-06f"), TEXT("SC-WLD-06fp"), TEXT("Collection put to sleep by a sleeping field"), &FNetPhysScenarioWorldDestructionSpec::SleepByField);
		DefineStandPair(Context, TEXT("SC-WLD-06g"), TEXT("SC-WLD-06gp"), TEXT("Pieces disabled by a disable field.ByBehaviour"), &FNetPhysScenarioWorldDestructionSpec::DisableByField);
		DefineStandPair(Context, TEXT("SC-WLD-06h"), TEXT("SC-WLD-06hp"), TEXT("Collection given an angular velocity"), &FNetPhysScenarioWorldDestructionSpec::Spin);
		DefineStandPair(Context, TEXT("SC-WLD-06i"), TEXT("SC-WLD-06ip"), TEXT("Collection given a linear velocity"), &FNetPhysScenarioWorldDestructionSpec::PushAlong);

		/** The strain with the collection's own replication off: the agreement of every destruction stand rests on it. */
		Control(TEXT("SC-WLD-06b.Resimulation"), { TEXT("SC-WLD-06b.3.Broken"), TEXT("SC-WLD-06b.3.Pieces") }, [this, Context]()
		{
			RunStand(Context, TEXT("SC-WLD-06b"), EPhysicsReplicationMode::Resimulation, /*bClientsIgnoreServer*/ true, [this](FWorldStand& Stand) { BreakByStrain(Stand, /*bJudgePlace*/ false); });
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);
	});
}

void FNetPhysScenarioWorldDestructionSpec::DefineStandPair(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StateId, const TCHAR* PlaceId, const TCHAR* Title, void (FNetPhysScenarioWorldDestructionSpec::*Run)(FWorldStand&, bool))
{
	DefineStand(Context, StateId, Title, [this, Run](FWorldStand& Stand) { (this->*Run)(Stand, /*bJudgePlace*/ false); });
	DefineStand(Context, PlaceId, *FString::Printf(TEXT("%s, every piece where the server has it"), Title), [this, Run](FWorldStand& Stand) { (this->*Run)(Stand, /*bJudgePlace*/ true); });
}

bool FNetPhysScenarioWorldDestructionSpec::BeginWithCollection(FWorldStand& Stand, FDestructionStand& Destruction, const UE::NetPhysics::Tests::FNetPhysCollectionParams& Params)
{
	if (!Stand.SetUp())
	{
		return false;
	}
	/** For a control the collection's own replication is off: nothing the server does to its copy reaches the clients'. */
	UE::NetPhysics::Tests::FNetPhysCollectionParams SpawnParams = Params;
	SpawnParams.bReplicates = !Stand.bClientsIgnoreServer;
	Destruction.Spawn(SpawnParams);
	if (!Stand.Begin())
	{
		return false;
	}
	const bool bIntact = Destruction.WaitUntilIntactEverywhere();
	Destruction.LogStates(TEXT("Start"));
	return bIntact;
}

bool FNetPhysScenarioWorldDestructionSpec::BreakIntoPieces(FWorldStand& Stand, FDestructionStand& Destruction)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysCollectionState Before = Destruction.Read(FWorldStand::ServerWorld);
	Fixture.GetHost().ApplyCollectionStrain(Destruction.GetCollection(), FWorldStand::ServerWorld, Before.RootTransform.GetLocation(), 1000.0f, BreakingStrain);
	Stand.Tick(5);
	const FNetPhysCollectionState After = Destruction.Read(FWorldStand::ServerWorld);
	Stand.AddValue(TEXT("Broke.Server.ReleasedMask"), WorldStand::GetReleasedMask(After));
	Stand.AddValue(TEXT("Broke.Server.SimulatedMask"), WorldStand::GetActiveMask(After));
	Stand.AddValue(TEXT("Broke.Server.InClusterMask"), WorldStand::GetInternalClusterMask(After));
	Stand.AddValue(TEXT("Broke.Server.PiecesSleeping"), After.NumSleeping());
	return Stand.Check(TEXT("Broke"), After.bRootBroken && After.NumReleased() == After.Pieces.Num() && After.NumActive() == After.Pieces.Num() && WorldStand::GetInternalClusterMask(After) == 0,
		FString::Printf(TEXT("strained past its threshold everywhere, the server's collection is %s with %d of %d pieces released, %d simulated and the pieces 0x%x left in a cluster five frames later; broken into all its pieces, each on its own, expected"),
			After.bRootBroken ? TEXT("broken") : TEXT("whole"), After.NumReleased(), After.Pieces.Num(), After.NumActive(), WorldStand::GetInternalClusterMask(After)));
}

void FNetPhysScenarioWorldDestructionSpec::JudgeEnd(FWorldStand& Stand, FDestructionStand& Destruction, bool bJudgePlace)
{
	Destruction.JudgeServerAtRest();
	Destruction.LogStates(TEXT("End"));
	if (!bJudgePlace)
	{
		Destruction.JudgeMachinesAgreeOnState();
	}
	Destruction.MeasureMachinesAgreeOnPlace(bJudgePlace, ToleranceCm, ToleranceDegrees);
	Destruction.AddToHash(RecorderHash);
}

double FNetPhysScenarioWorldDestructionSpec::MeasureMaxPieceMove(const UE::NetPhysics::Tests::FNetPhysCollectionState& From, const UE::NetPhysics::Tests::FNetPhysCollectionState& To)
{
	double MaxMove = 0.0;
	for (int32 PieceIndex = 0; PieceIndex < From.Pieces.Num() && PieceIndex < To.Pieces.Num(); ++PieceIndex)
	{
		MaxMove = FMath::Max(MaxMove, FVector::Dist(From.Pieces[PieceIndex].Transform.GetLocation(), To.Pieces[PieceIndex].Transform.GetLocation()));
	}
	return MaxMove;
}

void FNetPhysScenarioWorldDestructionSpec::BreakOnLanding(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	if (!BeginWithCollection(Stand, Destruction, FDestructionStand::MakeParams(GetRestLocation())))
	{
		return;
	}
	/** The server alone throws the whole collection up; it comes down on the floor at the same speed, which strains its pieces past their threshold. The clients learn of all of it from the collection's replication. */
	const double ThrowSpeed = 1200.0;
	Fixture.GetHost().ApplyCollectionLinearVelocity(Destruction.GetCollection(), FWorldStand::ServerWorld, INDEX_NONE, FVector(0.0, 0.0, ThrowSpeed));
	Stand.Tick(30);
	const FNetPhysCollectionState Flying = Destruction.Read(FWorldStand::ServerWorld);
	const double Height = Flying.Pieces.Num() > 0 ? Flying.Pieces[0].Transform.GetLocation().Z : 0.0;
	Stand.AddValue(TEXT("ServerHeightAfterOneSecond"), Height);
	Stand.Tick(270);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	Stand.Check(TEXT("Script"), Height >= 300.0 && !Flying.bRootBroken && ServerState.bRootBroken && ServerState.NumReleased() >= 1,
		FString::Printf(TEXT("thrown up at %.0f cm/s the server's collection was %.1f cm high and %s a second later, and is %s with %d of %d pieces released at the end; whole at 300 cm or more, then broken by the landing expected"),
			ThrowSpeed, Height, Flying.bRootBroken ? TEXT("broken") : TEXT("whole"), ServerState.bRootBroken ? TEXT("broken") : TEXT("whole"), ServerState.NumReleased(), ServerState.Pieces.Num()));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::BreakByStrain(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	/** A collection held in the air by its first piece, which is anchored: the row hangs 125 cm above where it would lie on the floor. */
	const FVector HangLocation(0.0, 0.0, 150.0);
	FNetPhysCollectionParams Params = FDestructionStand::MakeParams(HangLocation);
	Params.bAnchored = true;
	if (!BeginWithCollection(Stand, Destruction, Params))
	{
		return;
	}
	const FNetPhysCollectionState Hanging = Destruction.Read(FWorldStand::ServerWorld);
	const int32 EndPiece = Hanging.Pieces.Num() - 1;
	const double HangingHeight = EndPiece >= 0 ? Hanging.Pieces[EndPiece].Transform.GetLocation().Z : 0.0;
	Stand.AddValue(TEXT("ServerEndPieceHeightBefore"), HangingHeight);

	/** The server alone strains the piece at the free end of the row past its threshold: it comes off and falls, the rest stays up as one cluster. */
	const FVector EndPieceCentre = HangLocation + FVector(75.0, 0.0, 0.0);
	Fixture.GetHost().ApplyCollectionStrain(Destruction.GetCollection(), FWorldStand::ServerWorld, EndPieceCentre, 30.0f, BreakingStrain);
	Stand.Tick(150);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	const uint32 EndPieceBit = EndPiece >= 0 ? (1u << EndPiece) : 0u;
	const uint32 OtherPieceBits = EndPieceBit - 1u;
	const double EndPieceHeight = ServerState.Pieces.IsValidIndex(EndPiece) ? ServerState.Pieces[EndPiece].Transform.GetLocation().Z : 0.0;
	double OthersOffCm = 0.0;
	for (int32 PieceIndex = 0; PieceIndex < EndPiece && PieceIndex < ServerState.Pieces.Num(); ++PieceIndex)
	{
		OthersOffCm = FMath::Max(OthersOffCm, FVector::Dist(ServerState.Pieces[PieceIndex].Transform.GetLocation(), Hanging.Pieces[PieceIndex].Transform.GetLocation()));
	}
	Stand.AddValue(TEXT("ServerEndPieceHeight"), EndPieceHeight);
	Stand.AddValue(TEXT("ServerOtherPiecesOffCm"), OthersOffCm);
	const bool bHung = FMath::Abs(HangingHeight - HangLocation.Z) <= 1.0 && !Hanging.bRootBroken;
	const bool bEndPieceFell = (WorldStand::GetReleasedMask(ServerState) & EndPieceBit) != 0 && (WorldStand::GetInternalClusterMask(ServerState) & EndPieceBit) == 0 && EndPieceHeight <= GetRestLocation().Z + 2.0;
	const bool bOthersStayed = WorldStand::GetInternalClusterMask(ServerState) == OtherPieceBits && OthersOffCm <= 1.0;
	Stand.Check(TEXT("Script"), bHung && ServerState.bRootBroken && bEndPieceFell && bOthersStayed,
		FString::Printf(TEXT("the server's anchored collection hung with its end piece at %.2f cm before; strained at the free end it is %s, the pieces 0x%x released and 0x%x left in a cluster (one bit a piece), the end piece at %.2f cm and the others %.3f cm from where they hung; hanging at %.0f cm before, then broken, the end piece 0x%x on its own on the floor at %.0f cm and the others 0x%x still up as one cluster expected"),
			HangingHeight, ServerState.bRootBroken ? TEXT("broken") : TEXT("whole"), WorldStand::GetReleasedMask(ServerState), WorldStand::GetInternalClusterMask(ServerState), EndPieceHeight, OthersOffCm, HangLocation.Z, EndPieceBit, GetRestLocation().Z, OtherPieceBits));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::ScatterByNoise(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	if (!BeginWithCollection(Stand, Destruction, FDestructionStand::MakeParams(GetRestLocation())) || !BreakIntoPieces(Stand, Destruction))
	{
		return;
	}
	const FNetPhysCollectionState Before = Destruction.Read(FWorldStand::ServerWorld);
	/** The server alone applies a velocity across the row whose size is a noise over space: each loose piece gets its own share of it. */
	FNetPhysCollectionField Field;
	Field.Kind = ENetPhysCollectionField::NoiseVelocity;
	Field.Vector = FVector(0.0, 600.0, 0.0);
	Fixture.GetHost().ApplyCollectionField(Destruction.GetCollection(), FWorldStand::ServerWorld, Field);
	Stand.Tick(240);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	double MinMove = TNumericLimits<double>::Max();
	double MaxMove = 0.0;
	for (int32 PieceIndex = 0; PieceIndex < ServerState.Pieces.Num() && PieceIndex < Before.Pieces.Num(); ++PieceIndex)
	{
		const double Move = FVector::Dist(Before.Pieces[PieceIndex].Transform.GetLocation(), ServerState.Pieces[PieceIndex].Transform.GetLocation());
		Stand.AddValue(FString::Printf(TEXT("ServerPieceMoveCm.%d"), PieceIndex), Move);
		MinMove = FMath::Min(MinMove, Move);
		MaxMove = FMath::Max(MaxMove, Move);
	}
	Stand.Check(TEXT("Script"), MaxMove >= 20.0 && MaxMove - MinMove >= 10.0,
		FString::Printf(TEXT("under a noise field of up to %.0f cm/s the server's pieces moved between %.2f and %.2f cm; at least 20 cm for the furthest and 10 cm between the furthest and the nearest expected"), Field.Vector.Size(), MinMove, MaxMove));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::PushByUniformField(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	if (!BeginWithCollection(Stand, Destruction, FDestructionStand::MakeParams(GetRestLocation())))
	{
		return;
	}
	const FNetPhysCollectionState Before = Destruction.Read(FWorldStand::ServerWorld);
	/** The server alone applies a field that adds the same velocity everywhere, across the row: the whole collection slides sideways until the floor stops it. */
	FNetPhysCollectionField Field;
	Field.Kind = ENetPhysCollectionField::UniformVelocity;
	Field.Vector = FVector(0.0, 400.0, 0.0);
	Fixture.GetHost().ApplyCollectionField(Destruction.GetCollection(), FWorldStand::ServerWorld, Field);
	Stand.Tick(240);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	const double MovedY = ServerState.Pieces.Num() > 0 && Before.Pieces.Num() > 0 ? ServerState.Pieces[0].Transform.GetLocation().Y - Before.Pieces[0].Transform.GetLocation().Y : 0.0;
	Stand.AddValue(TEXT("ServerMovedY"), MovedY);
	Stand.Check(TEXT("Script"), MovedY >= 50.0 && !ServerState.bRootBroken,
		FString::Printf(TEXT("under a uniform field of %.0f cm/s the server's collection slid %.2f cm sideways and is %s; at least 50 cm and whole expected"), Field.Vector.Size(), MovedY, ServerState.bRootBroken ? TEXT("broken") : TEXT("whole")));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::PushApartByRadialField(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	if (!BeginWithCollection(Stand, Destruction, FDestructionStand::MakeParams(GetRestLocation())) || !BreakIntoPieces(Stand, Destruction))
	{
		return;
	}
	const FNetPhysCollectionState Before = Destruction.Read(FWorldStand::ServerWorld);
	/** The server alone applies a velocity away from the middle of the row: the loose pieces are pushed apart along it. */
	FNetPhysCollectionField Field;
	Field.Kind = ENetPhysCollectionField::RadialVelocity;
	Field.Center = GetRestLocation();
	Field.Magnitude = 400.0f;
	Fixture.GetHost().ApplyCollectionField(Destruction.GetCollection(), FWorldStand::ServerWorld, Field);
	Stand.Tick(240);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	double MinOutwardMove = TNumericLimits<double>::Max();
	for (int32 PieceIndex = 0; PieceIndex < ServerState.Pieces.Num() && PieceIndex < Before.Pieces.Num(); ++PieceIndex)
	{
		const double OutwardMove = FVector::Dist2D(ServerState.Pieces[PieceIndex].Transform.GetLocation(), Field.Center) - FVector::Dist2D(Before.Pieces[PieceIndex].Transform.GetLocation(), Field.Center);
		Stand.AddValue(FString::Printf(TEXT("ServerPieceOutwardCm.%d"), PieceIndex), OutwardMove);
		MinOutwardMove = FMath::Min(MinOutwardMove, OutwardMove);
	}
	Stand.Check(TEXT("Script"), MinOutwardMove >= 20.0,
		FString::Printf(TEXT("under a radial field of %.0f cm/s every piece of the server's collection ended at least %.2f cm further from the middle of the row; at least 20 cm expected"), Field.Magnitude, MinOutwardMove));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::SleepByField(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	/** A collection that floats, with no gravity: nothing but the field stops it. */
	FNetPhysCollectionParams Params = FDestructionStand::MakeParams(FVector(0.0, 0.0, 300.0));
	Params.bEnableGravity = false;
	if (!BeginWithCollection(Stand, Destruction, Params))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysCollectionState Start = Destruction.Read(FWorldStand::ServerWorld);
	const double DriftSpeed = 30.0;
	Host.ApplyCollectionLinearVelocity(Destruction.GetCollection(), FWorldStand::ServerWorld, INDEX_NONE, FVector(DriftSpeed, 0.0, 0.0));
	Stand.Tick(30);
	const FNetPhysCollectionState Drifting = Destruction.Read(FWorldStand::ServerWorld);
	const double DriftedCm = MeasureMaxPieceMove(Start, Drifting);
	Stand.AddValue(TEXT("ServerDriftedCm"), DriftedCm);
	Stand.AddValue(TEXT("ServerAsleepWhileDrifting"), Drifting.bRootSleeping ? 1.0 : 0.0);

	/** The server alone applies a field that puts everything slower than 100 cm/s to sleep. */
	FNetPhysCollectionField Field;
	Field.Kind = ENetPhysCollectionField::SleepingThreshold;
	Field.Magnitude = 100.0f;
	Host.ApplyCollectionField(Destruction.GetCollection(), FWorldStand::ServerWorld, Field);
	Stand.Tick(90);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	Stand.AddValue(TEXT("ServerMovedAfterFieldCm"), MeasureMaxPieceMove(Drifting, ServerState));
	Stand.Check(TEXT("Script"), DriftedCm >= 20.0 && !Drifting.bRootSleeping && ServerState.bRootSleeping && !ServerState.bRootBroken,
		FString::Printf(TEXT("drifting at %.0f cm/s the server's collection moved %.2f cm in a second and was %s; three seconds after a sleeping field of %.0f cm/s it is %s; awake and 20 cm or more before, asleep after expected"),
			DriftSpeed, DriftedCm, Drifting.bRootSleeping ? TEXT("asleep") : TEXT("awake"), Field.Magnitude, ServerState.bRootSleeping ? TEXT("asleep") : TEXT("awake")));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::DisableByField(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	/** A collection that floats, with no gravity: its loose pieces keep the speed they are given, and a piece that lies still would fall asleep before a disable field takes it. */
	FNetPhysCollectionParams Params = FDestructionStand::MakeParams(FVector(0.0, 0.0, 300.0));
	Params.bEnableGravity = false;
	if (!BeginWithCollection(Stand, Destruction, Params) || !BreakIntoPieces(Stand, Destruction))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysCollectionState Loose = Destruction.Read(FWorldStand::ServerWorld);
	/** The server alone sets the loose pieces drifting across the row at 20 cm/s. */
	FNetPhysCollectionField Drift;
	Drift.Kind = ENetPhysCollectionField::UniformVelocity;
	Drift.Vector = FVector(0.0, 20.0, 0.0);
	Host.ApplyCollectionField(Destruction.GetCollection(), FWorldStand::ServerWorld, Drift);
	Stand.Tick(10);
	const FNetPhysCollectionState Drifting = Destruction.Read(FWorldStand::ServerWorld);
	const double DriftedCm = MeasureMaxPieceMove(Loose, Drifting);
	Stand.AddValue(TEXT("ServerDriftedCm"), DriftedCm);
	Stand.AddValue(TEXT("ServerSimulatedWhileDrifting"), Drifting.NumActive());

	/** The server alone applies a field that disables everything slower than 100 cm/s: the drifting pieces are taken out of the simulation where they are. */
	FNetPhysCollectionField Field;
	Field.Kind = ENetPhysCollectionField::DisableThreshold;
	Field.Magnitude = 100.0f;
	Host.ApplyCollectionField(Destruction.GetCollection(), FWorldStand::ServerWorld, Field);
	Stand.Tick(120);

	/** Judged by its effect: a piece taken out of the simulation stays where it was, and a piece left in it would be 80 cm further on by now. */
	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	const double MovedAfterFieldCm = MeasureMaxPieceMove(Drifting, ServerState);
	Stand.AddValue(TEXT("ServerMovedAfterFieldCm"), MovedAfterFieldCm);
	Stand.Check(TEXT("Script"), DriftedCm >= 3.0 && Drifting.NumActive() == Drifting.Pieces.Num() && ServerState.NumReleased() == ServerState.Pieces.Num() && MovedAfterFieldCm <= 6.0,
		FString::Printf(TEXT("drifting at %.0f cm/s the server's %d loose pieces moved %.2f cm in ten frames with %d simulated, and %.2f cm in the four seconds after a disable field of %.0f cm/s; all simulated and 3 cm or more before, stopped within 6 cm after expected"),
			Drift.Vector.Size(), Drifting.Pieces.Num(), DriftedCm, Drifting.NumActive(), MovedAfterFieldCm, Field.Magnitude));
	JudgeEnd(Stand, Destruction, bJudgePlace);
	if (bJudgePlace)
	{
		return;
	}

	int32 NumClientsStopped = 0;
	FString ClientDrifts;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const WorldStand::FCollectionDifference ClientDrift = Destruction.GetDrift(FNetPhysFixture::GetClientWorldIndex(ClientIndex));
		NumClientsStopped += (ClientDrift.bCompared && ClientDrift.PositionCm <= FDestructionStand::RestDriftCm) ? 1 : 0;
		ClientDrifts += FString::Printf(TEXT(" %.3f"), ClientDrift.PositionCm);
	}
	Stand.Check(TEXT("4"), NumClientsStopped == Fixture.NumClients(),
		FString::Printf(TEXT("%d of %d clients have the pieces the server disabled out of their simulation too: at the end their fastest piece moves%s cm in %d frames (at most %.2f cm expected)"),
			NumClientsStopped, Fixture.NumClients(), *ClientDrifts, FDestructionStand::NumRestFrames, FDestructionStand::RestDriftCm));
	Stand.Check(TEXT("5"), ServerState.NumActive() == 0,
		FString::Printf(TEXT("the server's game thread shows %d of the %d pieces its physics disabled as still simulated (none expected)"), ServerState.NumActive(), ServerState.Pieces.Num()));
}

void FNetPhysScenarioWorldDestructionSpec::Spin(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	if (!BeginWithCollection(Stand, Destruction, FDestructionStand::MakeParams(GetRestLocation())))
	{
		return;
	}
	const FNetPhysCollectionState Before = Destruction.Read(FWorldStand::ServerWorld);
	/** The server alone gives the whole collection an angular velocity about the vertical: it turns on the floor until the floor stops it. */
	const double SpinDegreesPerSecond = 360.0;
	Fixture.GetHost().ApplyCollectionAngularVelocity(Destruction.GetCollection(), FWorldStand::ServerWorld, INDEX_NONE, FVector(0.0, 0.0, SpinDegreesPerSecond));
	Stand.Tick(240);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	const double TurnedDegrees = ServerState.Pieces.Num() > 0 && Before.Pieces.Num() > 0 ? FMath::RadiansToDegrees(ServerState.Pieces[0].Transform.GetRotation().AngularDistance(Before.Pieces[0].Transform.GetRotation())) : 0.0;
	Stand.AddValue(TEXT("ServerTurnedDeg"), TurnedDegrees);
	Stand.Check(TEXT("Script"), TurnedDegrees >= 20.0 && !ServerState.bRootBroken,
		FString::Printf(TEXT("given %.0f deg/s the server's collection turned %.2f deg and is %s; at least 20 deg and whole expected"), SpinDegreesPerSecond, TurnedDegrees, ServerState.bRootBroken ? TEXT("broken") : TEXT("whole")));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

void FNetPhysScenarioWorldDestructionSpec::PushAlong(FWorldStand& Stand, bool bJudgePlace)
{
	using namespace UE::NetPhysics::Tests;

	FDestructionStand Destruction(Stand, Fixture);
	if (!BeginWithCollection(Stand, Destruction, FDestructionStand::MakeParams(GetRestLocation())))
	{
		return;
	}
	const FNetPhysCollectionState Before = Destruction.Read(FWorldStand::ServerWorld);
	/** The server alone gives the whole collection a linear velocity along the row: it slides until the floor stops it. */
	const double PushSpeed = 400.0;
	Fixture.GetHost().ApplyCollectionLinearVelocity(Destruction.GetCollection(), FWorldStand::ServerWorld, INDEX_NONE, FVector(PushSpeed, 0.0, 0.0));
	Stand.Tick(240);

	const FNetPhysCollectionState ServerState = Destruction.Read(FWorldStand::ServerWorld);
	const double MovedX = ServerState.Pieces.Num() > 0 && Before.Pieces.Num() > 0 ? ServerState.Pieces[0].Transform.GetLocation().X - Before.Pieces[0].Transform.GetLocation().X : 0.0;
	Stand.AddValue(TEXT("ServerMovedX"), MovedX);
	Stand.Check(TEXT("Script"), MovedX >= 50.0 && !ServerState.bRootBroken,
		FString::Printf(TEXT("given %.0f cm/s the server's collection slid %.2f cm along the row and is %s; at least 50 cm and whole expected"), PushSpeed, MovedX, ServerState.bRootBroken ? TEXT("broken") : TEXT("whole")));
	JudgeEnd(Stand, Destruction, bJudgePlace);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
