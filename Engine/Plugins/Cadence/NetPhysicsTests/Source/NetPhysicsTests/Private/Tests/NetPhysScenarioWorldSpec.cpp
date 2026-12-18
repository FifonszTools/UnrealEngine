// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysScenarioWorldStand.h"
#include "NetPhysTestSpec.h"
#include "Templates/Function.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.World, bodies and surfaces: plain bodies under gravity, thrown, shot at a thin wall, spawned overlapping; physical materials; stacks. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldSpec, "Scenario.World", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	NETPHYS_WORLD_STAND_SPEC_MEMBERS()

	void DropBody(FWorldStand& Stand, UE::NetPhysics::Tests::ENetPhysBodyShape Shape);
	void ThrowBox(FWorldStand& Stand);
	void ShootBoxAtWall(FWorldStand& Stand, bool bUseCCD);
	void SpawnOverlappingBoxes(FWorldStand& Stand);
	void SlideBoxes(FWorldStand& Stand);
	void BounceBoxes(FWorldStand& Stand);
	void StackBoxes(FWorldStand& Stand);
	void PileSpheres(FWorldStand& Stand);
	void LandOnTerrain(FWorldStand& Stand, UE::NetPhysics::Tests::ENetPhysBodyShape Shape, UE::NetPhysics::Tests::ENetPhysTerrain Terrain);
	/** How far above RestHeight the server's body rose again after it first came down; 0 when it never rose. */
	double MeasureServerReboundCm(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, double RestHeight) const;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldSpec)

NETPHYS_DEFINE_WORLD_STAND_SPEC_MEMBERS(FNetPhysScenarioWorldSpec)

void FNetPhysScenarioWorldSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineStand(Context, TEXT("SC-WLD-02a"), TEXT("Box dropped under gravity"), [this](FWorldStand& Stand) { DropBody(Stand, ENetPhysBodyShape::Box); });
		DefineStand(Context, TEXT("SC-WLD-02b"), TEXT("Box thrown"), [this](FWorldStand& Stand) { ThrowBox(Stand); });
		DefineStand(Context, TEXT("SC-WLD-02c"), TEXT("Fast box at a thin wall, CCD off"), [this](FWorldStand& Stand) { ShootBoxAtWall(Stand, /*bUseCCD*/ false); });
		DefineStand(Context, TEXT("SC-WLD-02d"), TEXT("Fast box at a thin wall, CCD on"), [this](FWorldStand& Stand) { ShootBoxAtWall(Stand, /*bUseCCD*/ true); });
		DefineStand(Context, TEXT("SC-WLD-02e"), TEXT("Boxes spawned overlapping"), [this](FWorldStand& Stand) { SpawnOverlappingBoxes(Stand); });
		DefineStand(Context, TEXT("SC-WLD-02f"), TEXT("Sphere dropped under gravity"), [this](FWorldStand& Stand) { DropBody(Stand, ENetPhysBodyShape::Sphere); });
		DefineStand(Context, TEXT("SC-WLD-02g"), TEXT("Static mesh cylinder dropped under gravity"), [this](FWorldStand& Stand) { DropBody(Stand, ENetPhysBodyShape::Cylinder); });
		DefineStand(Context, TEXT("SC-WLD-02h"), TEXT("Static mesh cone dropped under gravity"), [this](FWorldStand& Stand) { DropBody(Stand, ENetPhysBodyShape::Cone); });
		DefineStand(Context, TEXT("SC-WLD-03a"), TEXT("Low and high friction"), [this](FWorldStand& Stand) { SlideBoxes(Stand); });
		DefineStand(Context, TEXT("SC-WLD-03b"), TEXT("Low and high restitution"), [this](FWorldStand& Stand) { BounceBoxes(Stand); });
		DefineStand(Context, TEXT("SC-WLD-04a"), TEXT("Stack of boxes"), [this](FWorldStand& Stand) { StackBoxes(Stand); });
		DefineStand(Context, TEXT("SC-WLD-04b"), TEXT("Pile of spheres"), [this](FWorldStand& Stand) { PileSpheres(Stand); });
		DefineStand(Context, TEXT("SC-WLD-04c"), TEXT("Cube onto a triangle mesh"), [this](FWorldStand& Stand) { LandOnTerrain(Stand, ENetPhysBodyShape::Box, ENetPhysTerrain::TriangleMesh); });
		DefineStand(Context, TEXT("SC-WLD-04d"), TEXT("Sphere onto a triangle mesh"), [this](FWorldStand& Stand) { LandOnTerrain(Stand, ENetPhysBodyShape::Sphere, ENetPhysTerrain::TriangleMesh); });
		DefineStand(Context, TEXT("SC-WLD-04e"), TEXT("Cube onto a height field"), [this](FWorldStand& Stand) { LandOnTerrain(Stand, ENetPhysBodyShape::Box, ENetPhysTerrain::HeightField); });
		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-WLD-04e")))
		{
			Case(WorldStand::MakeCaseName(TEXT("SC-WLD-04er"), EPhysicsReplicationMode::Resimulation, TEXT("Cube onto a height field, the cube rests where the server has it")), [this, Context]()
			{
				RunStand(Context, TEXT("SC-WLD-04er"), EPhysicsReplicationMode::Resimulation, /*bClientsIgnoreServer*/ false, [this](FWorldStand& Stand) { LandOnTerrain(Stand, ENetPhysBodyShape::Box, ENetPhysTerrain::HeightField); });
			}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);
		}
		DefineStand(Context, TEXT("SC-WLD-04f"), TEXT("Sphere onto a height field"), [this](FWorldStand& Stand) { LandOnTerrain(Stand, ENetPhysBodyShape::Sphere, ENetPhysTerrain::HeightField); });

		/** The throw with the clients' copies cut off from the server: the agreement of every stand rests on replication. */
		Control(TEXT("SC-WLD-02b.Resimulation"), { TEXT("SC-WLD-02b.3.Owner"), TEXT("SC-WLD-02b.3.Observer") }, [this, Context]()
		{
			RunStand(Context, TEXT("SC-WLD-02b"), EPhysicsReplicationMode::Resimulation, /*bClientsIgnoreServer*/ true, [this](FWorldStand& Stand) { ThrowBox(Stand); });
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);
	});
}

void FNetPhysScenarioWorldSpec::DropBody(FWorldStand& Stand, UE::NetPhysics::Tests::ENetPhysBodyShape Shape)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp() || !Stand.Begin())
	{
		return;
	}
	/** Spawned in the air once the clients are in step, so they receive a body that is falling. A shape that can roll is slowed by damping, so the stand comes to rest. */
	const double RestHeight = Fixture.GetHost().GetBodyHalfHeight();
	const double DropHeight = 300.0;
	FNetPhysBodyParams Params = WorldStand::MakeBodyParams(FVector(0.0, 0.0, DropHeight));
	Params.Shape = Shape;
	if (Shape != ENetPhysBodyShape::Box)
	{
		Params.LinearDamping = 0.5f;
		Params.AngularDamping = 0.5f;
	}
	const FNetPhysBodyId Body = Stand.SpawnBody(TEXT("Body"), Params);
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(Shape == ENetPhysBodyShape::Box ? 120 : 240);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Body, ServerRow);
	Stand.AddValue(TEXT("ServerRestHeight"), ServerRow.Position.Z);
	/** A cone that fell over rests on its side, lower than its half height; the other shapes are as high as they are wide. */
	const double LowestRestHeight = Shape == ENetPhysBodyShape::Cone ? 10.0 : RestHeight - 1.0;
	Stand.Check(TEXT("4"), bFound && ServerRow.Position.Z <= RestHeight + 1.0 && ServerRow.Position.Z >= LowestRestHeight,
		FString::Printf(TEXT("the server's body, dropped from %.0f cm, rests at height %.3f cm; on the floor expected, between %.1f cm and %.1f cm"), DropHeight, ServerRow.Position.Z, LowestRestHeight, RestHeight + 1.0));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::ThrowBox(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FVector Start(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Box = Stand.SpawnBody(TEXT("Box"), WorldStand::MakeBodyParams(Start));
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	/** The throw is a velocity the server alone gives the box: up and forward, so it lands on an edge and tumbles. */
	const FVector ThrowVelocity(300.0, 0.0, 500.0);
	Host.AddBodyImpulse(Box, FWorldStand::ServerWorld, ThrowVelocity);
	Stand.Tick(180);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Box, ServerRow);
	const double ThrownCm = FVector::Dist2D(ServerRow.Position, Start);
	Stand.AddValue(TEXT("ServerThrownCm"), ThrownCm);
	/** In the air for about a second at 300 cm/s. */
	Stand.Check(TEXT("4"), bFound && ThrownCm >= 250.0, FString::Printf(TEXT("the server's box came to rest %.2f cm from where it was thrown at %.0f cm/s forward and %.0f cm/s up; at least 250 cm expected"), ThrownCm, ThrowVelocity.X, ThrowVelocity.Z));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::ShootBoxAtWall(FWorldStand& Stand, bool bUseCCD)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A small box that floats and is slowed by damping alone, 300 cm in front of a wall 2 cm thick; at 6000 cm/s it moves 200 cm a step. */
	const double WallX = 0.0;
	const double Height = 250.0;
	FNetPhysBodyParams ProjectileParams = WorldStand::MakeBodyParams(FVector(WallX - 300.0, 0.0, Height));
	ProjectileParams.HalfExtent = FVector(10.0);
	ProjectileParams.bEnableGravity = false;
	ProjectileParams.LinearDamping = 3.0f;
	ProjectileParams.AngularDamping = 3.0f;
	ProjectileParams.bUseCCD = bUseCCD;
	const FNetPhysBodyId Projectile = Stand.SpawnBody(TEXT("Projectile"), ProjectileParams);
	FNetPhysBodyParams WallParams = WorldStand::MakeBodyParams(FVector(WallX, 0.0, Height));
	WallParams.HalfExtent = FVector(1.0, 200.0, 200.0);
	Stand.SpawnProp(WallParams);
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	const double Speed = 6000.0;
	Host.AddBodyImpulse(Projectile, FWorldStand::ServerWorld, FVector(Speed, 0.0, 0.0));
	Stand.Tick(150);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Projectile, ServerRow);
	const bool bServerTunnelled = ServerRow.Position.X > WallX;
	Stand.AddValue(TEXT("ServerRestX"), ServerRow.Position.X);
	Stand.Check(TEXT("4"), bFound && bServerTunnelled == !bUseCCD,
		FString::Printf(TEXT("the server's box, shot at %.0f cm/s with CCD %s, came to rest at X %.2f cm, %s the wall at X %.0f cm; %s expected"), Speed, bUseCCD ? TEXT("on") : TEXT("off"), ServerRow.Position.X,
			bServerTunnelled ? TEXT("behind") : TEXT("in front of"), WallX, bUseCCD ? TEXT("stopped by the wall") : TEXT("through the wall")));

	int32 NumClientsOnServerSide = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		FNetPhysStateRow ClientRow;
		const bool bClientFound = Stand.FindLatest(FNetPhysFixture::GetClientWorldIndex(ClientIndex), Projectile, ClientRow);
		Stand.AddValue(FString::Printf(TEXT("RestX.%s"), FWorldStand::GetClientName(ClientIndex)), ClientRow.Position.X);
		NumClientsOnServerSide += (bClientFound && (ClientRow.Position.X > WallX) == bServerTunnelled) ? 1 : 0;
	}
	Stand.Check(TEXT("5"), bFound && NumClientsOnServerSide == Fixture.NumClients(),
		FString::Printf(TEXT("%d of %d clients have the box on the side of the wall the server has it on (%s)"), NumClientsOnServerSide, Fixture.NumClients(), bServerTunnelled ? TEXT("behind") : TEXT("in front")));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::SpawnOverlappingBoxes(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp() || !Stand.Begin())
	{
		return;
	}
	/** Two boxes 100 cm wide spawned 40 cm apart once the clients are in step: the clients receive them while the solver pushes them apart. */
	const double Height = Fixture.GetHost().GetBodyHalfHeight() + 1.0;
	const double Width = 2.0 * Fixture.GetHost().GetBodyHalfHeight();
	const FNetPhysBodyId Left = Stand.SpawnBody(TEXT("Left"), WorldStand::MakeBodyParams(FVector(0.0, 0.0, Height)));
	const FNetPhysBodyId Right = Stand.SpawnBody(TEXT("Right"), WorldStand::MakeBodyParams(FVector(40.0, 0.0, Height)));
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(180);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow LeftRow;
	FNetPhysStateRow RightRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Left, LeftRow) && Stand.FindLatest(FWorldStand::ServerWorld, Right, RightRow);
	const double ApartCm = FVector::Dist(LeftRow.Position, RightRow.Position);
	Stand.AddValue(TEXT("ServerApartCm"), ApartCm);
	Stand.Check(TEXT("4"), bFound && ApartCm >= Width - 1.0, FString::Printf(TEXT("the server's two boxes, spawned 40 cm apart, rest %.3f cm apart; at least their width of %.0f cm expected, within 1 cm"), ApartCm, Width));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::SlideBoxes(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Two boxes that differ in the friction of their surface alone, given the same speed along the floor. */
	const double Height = Host.GetBodyHalfHeight() + 1.0;
	const float LowFriction = 0.2f;
	const float HighFriction = 1.0f;
	FNetPhysBodyParams LowParams = WorldStand::MakeBodyParams(FVector(0.0, -200.0, Height));
	LowParams.bHasMaterial = true;
	LowParams.Friction = LowFriction;
	FNetPhysBodyParams HighParams = WorldStand::MakeBodyParams(FVector(0.0, 200.0, Height));
	HighParams.bHasMaterial = true;
	HighParams.Friction = HighFriction;
	const FNetPhysBodyId Low = Stand.SpawnBody(TEXT("LowFriction"), LowParams);
	const FNetPhysBodyId High = Stand.SpawnBody(TEXT("HighFriction"), HighParams);
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	const double Speed = 600.0;
	Host.AddBodyImpulse(Low, FWorldStand::ServerWorld, FVector(Speed, 0.0, 0.0));
	Host.AddBodyImpulse(High, FWorldStand::ServerWorld, FVector(Speed, 0.0, 0.0));
	Stand.Tick(180);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow LowRow;
	FNetPhysStateRow HighRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Low, LowRow) && Stand.FindLatest(FWorldStand::ServerWorld, High, HighRow);
	Stand.AddValue(TEXT("ServerSlideCm.LowFriction"), LowRow.Position.X);
	Stand.AddValue(TEXT("ServerSlideCm.HighFriction"), HighRow.Position.X);
	Stand.Check(TEXT("4"), bFound && HighRow.Position.X >= 20.0 && LowRow.Position.X >= 1.3 * HighRow.Position.X,
		FString::Printf(TEXT("pushed at %.0f cm/s the server's box with friction %.1f slid %.2f cm and the one with friction %.1f slid %.2f cm; the first expected at least 1.3 times as far as the second, and the second at least 20 cm"),
			Speed, LowFriction, LowRow.Position.X, HighFriction, HighRow.Position.X));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::BounceBoxes(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp() || !Stand.Begin())
	{
		return;
	}
	/** Two boxes that differ in the restitution of their surface alone, dropped from high enough to land faster than the speed below which the solver takes no restitution. */
	const double RestHeight = Fixture.GetHost().GetBodyHalfHeight();
	const double DropHeight = 1250.0;
	const float LowRestitution = 0.0f;
	const float HighRestitution = 0.9f;
	FNetPhysBodyParams LowParams = WorldStand::MakeBodyParams(FVector(0.0, -200.0, DropHeight));
	LowParams.bHasMaterial = true;
	LowParams.Restitution = LowRestitution;
	FNetPhysBodyParams HighParams = WorldStand::MakeBodyParams(FVector(0.0, 200.0, DropHeight));
	HighParams.bHasMaterial = true;
	HighParams.Restitution = HighRestitution;
	const FNetPhysBodyId Low = Stand.SpawnBody(TEXT("LowRestitution"), LowParams);
	const FNetPhysBodyId High = Stand.SpawnBody(TEXT("HighRestitution"), HighParams);
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(330);
	Stand.JudgeServerAtRest();

	const double LowReboundCm = MeasureServerReboundCm(Low, Stand.GetBaseServerFrame(), RestHeight);
	const double HighReboundCm = MeasureServerReboundCm(High, Stand.GetBaseServerFrame(), RestHeight);
	Stand.AddValue(TEXT("ServerReboundCm.LowRestitution"), LowReboundCm);
	Stand.AddValue(TEXT("ServerReboundCm.HighRestitution"), HighReboundCm);
	Stand.Check(TEXT("4"), HighReboundCm >= LowReboundCm + 50.0,
		FString::Printf(TEXT("dropped from %.0f cm the server's box with restitution %.1f rose %.2f cm again and the one with restitution %.1f rose %.2f cm; the second expected at least 50 cm higher than the first"),
			DropHeight, LowRestitution, LowReboundCm, HighRestitution, HighReboundCm));
	Stand.JudgeClientsAgree();
}

double FNetPhysScenarioWorldSpec::MeasureServerReboundCm(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, double RestHeight) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FWorldStand::ServerWorld, Body.Index);
	bool bHasRisen = false;
	double MaxHeight = RestHeight;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(FWorldStand::ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			bHasRisen |= Row.LinearVelocity.Z > 1.0;
			MaxHeight = bHasRisen ? FMath::Max(MaxHeight, Row.Position.Z) : MaxHeight;
		}
	}
	return MaxHeight - RestHeight;
}

void FNetPhysScenarioWorldSpec::StackBoxes(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp() || !Stand.Begin())
	{
		return;
	}
	/** Five boxes spawned above each other with gaps once the clients are in step: the clients receive a stack that is still coming down. */
	const double Size = 2.0 * Fixture.GetHost().GetBodyHalfHeight();
	const double Gap = 5.0;
	constexpr int32 NumBoxes = 5;
	FNetPhysBodyId Boxes[NumBoxes];
	for (int32 BoxIndex = 0; BoxIndex < NumBoxes; ++BoxIndex)
	{
		Boxes[BoxIndex] = Stand.SpawnBody(*FString::Printf(TEXT("Box%d"), BoxIndex), WorldStand::MakeBodyParams(FVector(0.0, 0.0, 0.5 * Size + Gap + BoxIndex * (Size + Gap))));
	}
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(300);
	Stand.JudgeServerAtRest();

	double MaxDriftCm = 0.0;
	double MaxHeightErrorCm = 0.0;
	int32 NumFound = 0;
	for (int32 BoxIndex = 0; BoxIndex < NumBoxes; ++BoxIndex)
	{
		FNetPhysStateRow Row;
		if (Stand.FindLatest(FWorldStand::ServerWorld, Boxes[BoxIndex], Row))
		{
			++NumFound;
			MaxDriftCm = FMath::Max(MaxDriftCm, Row.Position.Size2D());
			MaxHeightErrorCm = FMath::Max(MaxHeightErrorCm, FMath::Abs(Row.Position.Z - (0.5 * Size + BoxIndex * Size)));
		}
	}
	Stand.AddValue(TEXT("ServerStackDriftCm"), MaxDriftCm);
	Stand.AddValue(TEXT("ServerStackHeightErrorCm"), MaxHeightErrorCm);
	/** Taken from the first clean run at 1.5 times the measured 0.82 cm and 1.02 cm. */
	const double DriftCeilingCm = 1.25;
	const double HeightCeilingCm = 1.55;
	Stand.Check(TEXT("4"), NumFound == NumBoxes && MaxDriftCm <= DriftCeilingCm && MaxHeightErrorCm <= HeightCeilingCm,
		FString::Printf(TEXT("10 s after the server's %d boxes came down on each other the one furthest out is %.4f cm off the stack's axis (ceiling %.2f cm) and the one furthest off its height in the stack is %.4f cm off (ceiling %.2f cm)"),
			NumBoxes, MaxDriftCm, DriftCeilingCm, MaxHeightErrorCm, HeightCeilingCm));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::PileSpheres(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp() || !Stand.Begin())
	{
		return;
	}
	/** Four spheres in a square that touch and a fifth resting in the hollow between them, spawned once the clients are in step; damping lets a sphere that rolls come to rest. */
	const double Radius = Fixture.GetHost().GetBodyHalfHeight();
	const double TopHeight = Radius + 1.0 + FMath::Sqrt(2.0) * Radius;
	const FVector Places[] = { FVector(-Radius, -Radius, Radius + 1.0), FVector(Radius, -Radius, Radius + 1.0), FVector(-Radius, Radius, Radius + 1.0), FVector(Radius, Radius, Radius + 1.0), FVector(0.0, 0.0, TopHeight + 1.0) };
	FNetPhysBodyId Spheres[UE_ARRAY_COUNT(Places)];
	for (int32 SphereIndex = 0; SphereIndex < UE_ARRAY_COUNT(Places); ++SphereIndex)
	{
		FNetPhysBodyParams Params = WorldStand::MakeBodyParams(Places[SphereIndex]);
		Params.Shape = ENetPhysBodyShape::Sphere;
		Params.LinearDamping = 0.2f;
		Params.AngularDamping = 0.5f;
		Spheres[SphereIndex] = Stand.SpawnBody(SphereIndex == UE_ARRAY_COUNT(Places) - 1 ? TEXT("Top") : *FString::Printf(TEXT("Base%d"), SphereIndex), Params);
	}
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(300);
	Stand.JudgeServerAtRest();

	double MaxDriftCm = 0.0;
	FNetPhysStateRow TopRow;
	for (int32 SphereIndex = 0; SphereIndex < UE_ARRAY_COUNT(Places); ++SphereIndex)
	{
		FNetPhysStateRow Row;
		if (Stand.FindLatest(FWorldStand::ServerWorld, Spheres[SphereIndex], Row))
		{
			MaxDriftCm = FMath::Max(MaxDriftCm, FVector::Dist2D(Row.Position, Places[SphereIndex]));
			TopRow = SphereIndex == UE_ARRAY_COUNT(Places) - 1 ? Row : TopRow;
		}
	}
	Stand.AddValue(TEXT("ServerPileDriftCm"), MaxDriftCm);
	Stand.AddValue(TEXT("ServerTopHeight"), TopRow.Position.Z);
	/** Taken from the first clean run at 1.5 times the measured 0.033 cm: friction holds the pile. */
	const double DriftCeilingCm = 0.05;
	const double IdealTopHeight = Radius + FMath::Sqrt(2.0) * Radius;
	Stand.Check(TEXT("4"), MaxDriftCm <= DriftCeilingCm && FMath::Abs(TopRow.Position.Z - IdealTopHeight) <= 1.0,
		FString::Printf(TEXT("10 s after the server's five spheres were piled the one furthest from its place is %.4f cm off sideways (ceiling %.2f cm) and the top one is at height %.3f cm; resting in the hollow at %.2f cm expected within 1 cm"),
			MaxDriftCm, DriftCeilingCm, TopRow.Position.Z, IdealTopHeight));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldSpec::LandOnTerrain(FWorldStand& Stand, UE::NetPhysics::Tests::ENetPhysBodyShape Shape, UE::NetPhysics::Tests::ENetPhysTerrain Terrain)
{
	using namespace UE::NetPhysics::Tests;

	/** The terrain is the only ground: a shallow bowl whose lowest point is at the origin. */
	Stand.bHasFloor = false;
	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnTerrain(Terrain, FVector::ZeroVector);
	if (!Stand.Begin())
	{
		return;
	}
	/** Spawned above the slope 3 m from the lowest point once the clients are in step; a ball is damped about as much as lets it roll to the lowest point without swinging past it for long. */
	const double HalfHeight = Host.GetBodyHalfHeight();
	const FVector2D Place(300.0, 0.0);
	FNetPhysBodyParams Params = WorldStand::MakeBodyParams(FVector(Place.X, Place.Y, Host.GetTerrainHeight(Place.X, Place.Y) + 300.0));
	Params.Shape = Shape;
	if (Shape == ENetPhysBodyShape::Sphere)
	{
		Params.LinearDamping = 1.0f;
	}
	const FNetPhysBodyId Body = Stand.SpawnBody(TEXT("Body"), Params);
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(Shape == ENetPhysBodyShape::Sphere ? 600 : 180);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Body, ServerRow);
	const double AboveSurfaceCm = ServerRow.Position.Z - Host.GetTerrainHeight(ServerRow.Position.X, ServerRow.Position.Y);
	Stand.AddValue(TEXT("ServerAboveSurfaceCm"), AboveSurfaceCm);
	Stand.AddValue(TEXT("ServerFromLowestPointCm"), ServerRow.Position.Size2D());
	/** A box on a slope has its centre a little higher above the surface below it than on the flat. */
	Stand.Check(TEXT("4"), bFound && AboveSurfaceCm >= HalfHeight - 3.0 && AboveSurfaceCm <= HalfHeight + 10.0,
		FString::Printf(TEXT("the server's body rests %.2f cm above the surface of the terrain below it; resting on it expected, between %.1f cm and %.1f cm"), AboveSurfaceCm, HalfHeight - 3.0, HalfHeight + 10.0));
	if (Stand.DoClientsPredict())
	{
		/** The turn is taken from the first clean run at 1.5 times the measured 1.26 degrees of a cube at rest on a slope. */
		if (RestRule::IsJudgedHere(Stand.GetStandId()))
		{
			Stand.JudgeClientsAgree(RestRule::RestCm, 1.9);
		}
	}
	else
	{
		Stand.JudgeClientsAgree();
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
