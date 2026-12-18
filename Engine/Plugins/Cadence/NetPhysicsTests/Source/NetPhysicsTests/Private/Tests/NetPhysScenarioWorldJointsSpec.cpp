// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysScenarioWorldStand.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.World, constraints and ragdolls: a joint that breaks, a joint that drives its body, and a skeletal mesh with a physics asset dropped, shot at a thin platform and thrown. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldJointsSpec, "Scenario.World", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	NETPHYS_WORLD_STAND_SPEC_MEMBERS()

	/** bJudgeReport false: the break as the bodies show it; true: the break as the joint of every machine reports it to its game thread. */
	void BreakJoint(FWorldStand& Stand, bool bJudgeReport);
	void DriveJoint(FWorldStand& Stand);
	void DropRagdoll(FWorldStand& Stand);
	void DropRagdollOnPlatform(FWorldStand& Stand, bool bUseCCD);
	void ThrowRagdoll(FWorldStand& Stand);
	/** The first server frame from FromServerFrame on at which a world has the body further than DistanceCm from Start, as it believes it now; INDEX_NONE without one. */
	int32 FindFirstFrameAway(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, const FVector& Start, double DistanceCm, int32 FromServerFrame) const;

	/** The manual case of the ragdoll stand states its tolerance per axis: a client value within 100 units of the server's on each of X, Y and Z. */
	static constexpr double RagdollToleranceCm = 100.0;
	/** Taken from the first clean run at 1.5 times the worst measured: the root body 88 degrees from the server's, with limbs that are not replicated. */
	static constexpr double RagdollToleranceDegrees = 132.0;
	/** From the same run at 1.5 times the worst measured: 10 s on the root body of the server's ragdoll still moves at 68 cm/s and turns at 68 deg/s. */
	static constexpr double RagdollQuietSpeed = 102.0;
	static constexpr double RagdollQuietAngularSpeed = 102.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldJointsSpec)

NETPHYS_DEFINE_WORLD_STAND_SPEC_MEMBERS(FNetPhysScenarioWorldJointsSpec)

void FNetPhysScenarioWorldJointsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineStand(Context, TEXT("SC-WLD-01a"), TEXT("Ragdoll dropped under gravity"), [this](FWorldStand& Stand) { DropRagdoll(Stand); });
		DefineStand(Context, TEXT("SC-WLD-01b"), TEXT("Ragdoll onto a thin platform, CCD off"), [this](FWorldStand& Stand) { DropRagdollOnPlatform(Stand, /*bUseCCD*/ false); });
		DefineStand(Context, TEXT("SC-WLD-01c"), TEXT("Ragdoll onto a thin platform, CCD on"), [this](FWorldStand& Stand) { DropRagdollOnPlatform(Stand, /*bUseCCD*/ true); });
		DefineStand(Context, TEXT("SC-WLD-01d"), TEXT("Ragdoll thrown"), [this](FWorldStand& Stand) { ThrowRagdoll(Stand); });
		DefineStand(Context, TEXT("SC-WLD-07a"), TEXT("Constraint that breaks"), [this](FWorldStand& Stand) { BreakJoint(Stand, /*bJudgeReport*/ false); });
		DefineStand(Context, TEXT("SC-WLD-07c"), TEXT("Constraint that breaks is reported broken on every machine"), [this](FWorldStand& Stand) { BreakJoint(Stand, /*bJudgeReport*/ true); });
		DefineStand(Context, TEXT("SC-WLD-07b"), TEXT("Constraint that drives its body"), [this](FWorldStand& Stand) { DriveJoint(Stand); });
	});
}

int32 FNetPhysScenarioWorldJointsSpec::FindFirstFrameAway(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, const FVector& Start, double DistanceCm, int32 FromServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, Row) && FVector::Dist(Row.Position, Start) > DistanceCm)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

void FNetPhysScenarioWorldJointsSpec::BreakJoint(FWorldStand& Stand, bool bJudgeReport)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A box in the air with no gravity of its own, awake: the stand weighs it down with a force every world applies from the same server frame, once every world has the joint that holds it. */
	const FVector Start(0.0, 0.0, 400.0);
	FNetPhysBodyParams BoxParams = WorldStand::MakeBodyParams(Start);
	BoxParams.bEnableGravity = false;
	BoxParams.bAllowSleep = false;
	const FNetPhysBodyId Box = Stand.SpawnBody(TEXT("Box"), BoxParams);
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	/** The joint holds the box to the world and breaks at ten times its weight; every machine has the joint, as a map would. */
	FNetPhysJointParams JointParams;
	JointParams.Body = Box;
	JointParams.Location = Start;
	JointParams.LinearBreakForce = 1000000.0f;
	int32 NumJoints = 0;
	int32 LatestUpcomingFrame = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumJoints += Host.AddJoint(WorldIndex, JointParams) == 0 ? 1 : 0;
		LatestUpcomingFrame = FMath::Max(LatestUpcomingFrame, Fixture.GetUpcomingServerFrame(WorldIndex));
	}
	if (!Stand.Check(TEXT("Joint"), NumJoints == Fixture.NumWorlds(), FString::Printf(TEXT("%d of %d worlds made the joint"), NumJoints, Fixture.NumWorlds())))
	{
		return;
	}
	FNetPhysScriptedForce Weight;
	Weight.BodyIndex = Box.Index;
	Weight.Acceleration = FVector(0.0, 0.0, -980.0);
	Weight.StartServerFrame = LatestUpcomingFrame + 5;
	Fixture.GetRecorder().AddScriptedForce(Weight);
	Stand.Tick(60);

	FNetPhysStateRow HeldRow;
	const bool bHeldFound = Stand.FindLatest(FWorldStand::ServerWorld, Box, HeldRow);
	int32 NumBrokenEarly = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumBrokenEarly += Host.IsJointBroken(WorldIndex, 0) ? 1 : 0;
	}
	const double HeldOffCm = FVector::Dist(HeldRow.Position, Start);
	Stand.AddValue(TEXT("ServerHeldOffCm"), HeldOffCm);
	Stand.Check(TEXT("4"), bHeldFound && HeldOffCm <= 2.0 && NumBrokenEarly == 0,
		FString::Printf(TEXT("under its weight the server's box hangs %.3f cm from where the joint holds it (at most 2 cm expected) and %d of %d joints broke (none expected)"), HeldOffCm, NumBrokenEarly, Fixture.NumWorlds()));

	/** The server alone knocks the box down hard enough to break its joint; the weight then takes the box to the floor. */
	const double KnockSpeed = 3000.0;
	const int32 KnockFrame = Fixture.GetUpcomingServerFrame(FWorldStand::ServerWorld);
	Host.AddBodyImpulse(Box, FWorldStand::ServerWorld, FVector(0.0, 0.0, -KnockSpeed));
	Stand.Tick(240);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Box, ServerRow);
	const bool bServerBroke = Host.IsJointBroken(FWorldStand::ServerWorld, 0);
	const double FloorHeight = Host.GetBodyHalfHeight();
	Stand.AddValue(TEXT("ServerRestHeight"), ServerRow.Position.Z);
	Stand.Check(TEXT("5"), bFound && bServerBroke && ServerRow.Position.Z <= FloorHeight + 2.0,
		FString::Printf(TEXT("knocked down at %.0f cm/s the server's joint %s and its box rests at height %.2f cm; broken and on the floor at %.0f cm within 2 cm expected"), KnockSpeed, bServerBroke ? TEXT("broke") : TEXT("held"), ServerRow.Position.Z, FloorHeight));

	int32 NumClientJointsBroken = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		NumClientJointsBroken += Host.IsJointBroken(FNetPhysFixture::GetClientWorldIndex(ClientIndex), 0) ? 1 : 0;
	}
	Stand.AddValue(TEXT("ClientJointsReportedBroken"), NumClientJointsBroken);
	if (bJudgeReport)
	{
		Stand.Check(TEXT("6"), NumClientJointsBroken == Fixture.NumClients(), FString::Printf(TEXT("%d of %d clients' joints report to their game thread that they broke, after the server's did and the clients' boxes fell; all expected"), NumClientJointsBroken, Fixture.NumClients()));
		return;
	}

	/** The frame a world's box is first clear of the joint, by twice what a resimulation leaves uncorrected, tells when its joint let go. */
	const double ClearCm = 20.0;
	const int32 ServerBreakFrame = FindFirstFrameAway(FWorldStand::ServerWorld, Box, Start, ClearCm, KnockFrame);
	const int32 ServerRelativeFrame = ServerBreakFrame == INDEX_NONE ? -1 : ServerBreakFrame - KnockFrame;
	Stand.AddValue(TEXT("ServerBreakFrame"), ServerRelativeFrame);
	int32 NumClientsOnServerFrame = 0;
	FString ClientFrames;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 ClientBreakFrame = FindFirstFrameAway(FNetPhysFixture::GetClientWorldIndex(ClientIndex), Box, Start, ClearCm, KnockFrame);
		const int32 RelativeFrame = ClientBreakFrame == INDEX_NONE ? -1 : ClientBreakFrame - KnockFrame;
		Stand.AddValue(FString::Printf(TEXT("BreakFrame.%s"), FWorldStand::GetClientName(ClientIndex)), RelativeFrame);
		NumClientsOnServerFrame += (ClientBreakFrame != INDEX_NONE && ClientBreakFrame == ServerBreakFrame) ? 1 : 0;
		ClientFrames += FString::Printf(TEXT(" %d"), RelativeFrame);
	}
	if (Stand.DoClientsPredict())
	{
		Stand.Check(TEXT("7"), ServerBreakFrame != INDEX_NONE && NumClientsOnServerFrame == Fixture.NumClients(),
			FString::Printf(TEXT("the server's box was %.0f cm clear of the joint on frame %d after the knock and the clients' on frames%s (-1: never); the same server frame expected on every machine"), ClearCm, ServerRelativeFrame, *ClientFrames));
	}
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldJointsSpec::DriveJoint(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FVector Start(0.0, 0.0, 300.0);
	FNetPhysBodyParams BoxParams = WorldStand::MakeBodyParams(Start);
	BoxParams.bEnableGravity = false;
	/** Awake when the joint is made, as a body is when a map with the joint begins play. */
	BoxParams.bAllowSleep = false;
	const FNetPhysBodyId Box = Stand.SpawnBody(TEXT("Box"), BoxParams);
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	/** A floating box on a joint to the world that lets it slide along X and drives it 200 cm along, as a spring damped to settle without swinging; every machine has the joint. */
	FNetPhysJointParams JointParams;
	JointParams.Body = Box;
	JointParams.Location = Start;
	JointParams.bDriveAlongX = true;
	JointParams.DriveOffset = 200.0f;
	JointParams.DriveStiffness = 30.0f;
	JointParams.DriveDamping = 11.0f;
	int32 NumJoints = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumJoints += Host.AddJoint(WorldIndex, JointParams) == 0 ? 1 : 0;
	}
	if (!Stand.Check(TEXT("Joint"), NumJoints == Fixture.NumWorlds(), FString::Printf(TEXT("%d of %d worlds made the joint"), NumJoints, Fixture.NumWorlds())))
	{
		return;
	}
	Stand.Tick(240);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Box, ServerRow);
	const double DrivenCm = FMath::Abs(ServerRow.Position.X - Start.X);
	const double OffAxisCm = FVector2D(ServerRow.Position.Y - Start.Y, ServerRow.Position.Z - Start.Z).Size();
	Stand.AddValue(TEXT("ServerDrivenX"), ServerRow.Position.X - Start.X);
	Stand.AddValue(TEXT("ServerOffAxisCm"), OffAxisCm);
	Stand.Check(TEXT("4"), bFound && FMath::Abs(DrivenCm - JointParams.DriveOffset) <= 5.0 && OffAxisCm <= 2.0,
		FString::Printf(TEXT("the server's box was driven %.2f cm along X and is %.3f cm off that axis; %.0f cm within 5 cm and at most 2 cm off the axis expected"), DrivenCm, OffAxisCm, JointParams.DriveOffset));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldJointsSpec::DropRagdoll(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp() || !Stand.Begin())
	{
		return;
	}
	/** Spawned standing in the air once the clients are in step: they receive a ragdoll that is falling. */
	FNetPhysBodyParams Params = WorldStand::MakeBodyParams(FVector(0.0, 0.0, 150.0));
	Params.Shape = ENetPhysBodyShape::Ragdoll;
	const FNetPhysBodyId Ragdoll = Stand.SpawnBody(TEXT("Ragdoll"), Params);
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(300);
	Stand.JudgeServerAtRest(TEXT("2"), RagdollQuietSpeed, RagdollQuietAngularSpeed);

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Ragdoll, ServerRow);
	Stand.AddValue(TEXT("ServerRootRestHeight"), ServerRow.Position.Z);
	Stand.Check(TEXT("4"), bFound && ServerRow.Position.Z >= 0.0 && ServerRow.Position.Z <= 60.0,
		FString::Printf(TEXT("the root body of the server's ragdoll rests at height %.2f cm; lying on the floor expected, between 0 and 60 cm"), ServerRow.Position.Z));
	Stand.JudgeClientsAgree(RagdollToleranceCm, RagdollToleranceDegrees, TEXT("3"), /*bClientsMustRest*/ false, /*bPositionPerAxis*/ true);
}

void FNetPhysScenarioWorldJointsSpec::DropRagdollOnPlatform(FWorldStand& Stand, bool bUseCCD)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	/** A platform 10 cm thick, 3 m above the floor. */
	const double PlatformHeight = 300.0;
	FNetPhysBodyParams PlatformParams = WorldStand::MakeBodyParams(FVector(0.0, 0.0, PlatformHeight));
	PlatformParams.HalfExtent = FVector(200.0, 200.0, 5.0);
	Stand.SpawnProp(PlatformParams);
	if (!Stand.Begin())
	{
		return;
	}
	/** Spawned above the platform moving down at 2500 cm/s, more than 80 cm a step: without CCD its bodies step over the platform, and the floor below is thick enough to catch them. */
	const double Speed = 2500.0;
	FNetPhysBodyParams Params = WorldStand::MakeBodyParams(FVector(0.0, 0.0, PlatformHeight + 400.0));
	Params.Shape = ENetPhysBodyShape::Ragdoll;
	Params.bUseCCD = bUseCCD;
	Params.LinearVelocity = FVector(0.0, 0.0, -Speed);
	const FNetPhysBodyId Ragdoll = Stand.SpawnBody(TEXT("Ragdoll"), Params);
	if (!Stand.WaitForBodies())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	Stand.Tick(300);
	Stand.JudgeServerAtRest(TEXT("2"), RagdollQuietSpeed, RagdollQuietAngularSpeed);

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Ragdoll, ServerRow);
	const bool bServerOnPlatform = ServerRow.Position.Z > PlatformHeight;
	Stand.AddValue(TEXT("ServerRootRestHeight"), ServerRow.Position.Z);
	Stand.Check(TEXT("4"), bFound && bServerOnPlatform == bUseCCD,
		FString::Printf(TEXT("the root body of the server's ragdoll, moving down at %.0f cm/s with CCD %s, rests at height %.2f cm, %s the platform at %.0f cm; %s expected"), Speed, bUseCCD ? TEXT("on") : TEXT("off"), ServerRow.Position.Z,
			bServerOnPlatform ? TEXT("above") : TEXT("below"), PlatformHeight, bUseCCD ? TEXT("stopped by the platform") : TEXT("through the platform")));

	int32 NumClientsOnServerSide = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		FNetPhysStateRow ClientRow;
		const bool bClientFound = Stand.FindLatest(FNetPhysFixture::GetClientWorldIndex(ClientIndex), Ragdoll, ClientRow);
		Stand.AddValue(FString::Printf(TEXT("RootRestHeight.%s"), FWorldStand::GetClientName(ClientIndex)), ClientRow.Position.Z);
		NumClientsOnServerSide += (bClientFound && (ClientRow.Position.Z > PlatformHeight) == bServerOnPlatform) ? 1 : 0;
	}
	Stand.Check(TEXT("5"), bFound && NumClientsOnServerSide == Fixture.NumClients(),
		FString::Printf(TEXT("%d of %d clients have the root body on the side of the platform the server has it on (%s)"), NumClientsOnServerSide, Fixture.NumClients(), bServerOnPlatform ? TEXT("above") : TEXT("below")));
	Stand.JudgeClientsAgree(RagdollToleranceCm, RagdollToleranceDegrees, TEXT("3"), /*bClientsMustRest*/ false, /*bPositionPerAxis*/ true);
}

void FNetPhysScenarioWorldJointsSpec::ThrowRagdoll(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Spawned standing on the floor, it has collapsed and lies still by the time the clients are in step. */
	FNetPhysBodyParams Params = WorldStand::MakeBodyParams(FVector(0.0, 0.0, 5.0));
	Params.Shape = ENetPhysBodyShape::Ragdoll;
	const FNetPhysBodyId Ragdoll = Stand.SpawnBody(TEXT("Ragdoll"), Params);
	if (!Stand.Begin(90))
	{
		return;
	}
	Stand.JudgeBodiesSimulate();
	FNetPhysStateRow StartRow;
	Stand.FindLatest(FWorldStand::ServerWorld, Ragdoll, StartRow);

	/** The throw is a velocity the server alone gives every body of the ragdoll. */
	FNetPhysBodyPush Throw;
	Throw.Kind = ENetPhysBodyPush::Impulse;
	Throw.Vector = FVector(300.0, 0.0, 600.0);
	Host.PushBody(Ragdoll, FWorldStand::ServerWorld, Throw);
	Stand.Tick(300);
	Stand.JudgeServerAtRest(TEXT("2"), RagdollQuietSpeed, RagdollQuietAngularSpeed);

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Ragdoll, ServerRow);
	const double ThrownCm = FVector::Dist2D(ServerRow.Position, StartRow.Position);
	Stand.AddValue(TEXT("ServerThrownCm"), ThrownCm);
	Stand.Check(TEXT("4"), bFound && ThrownCm >= 150.0, FString::Printf(TEXT("the root body of the server's ragdoll came to rest %.2f cm from where it lay when it was thrown at %.0f cm/s forward and %.0f cm/s up; at least 150 cm expected"), ThrownCm, Throw.Vector.X, Throw.Vector.Z));
	Stand.JudgeClientsAgree(RagdollToleranceCm, RagdollToleranceDegrees, TEXT("3"), /*bClientsMustRest*/ false, /*bPositionPerAxis*/ true);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
