// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysScenarioWorldStand.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.World, mode manager: one scene whose every body is switched from mode to mode at runtime on every machine, with and without the replication LOD override. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldModesSpec, "Scenario.World", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	using FWorldStand = UE::NetPhysics::Tests::WorldStand::FWorldStand;

	void RunModeManager(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, bool bLodOverride);
	void RunBubbleScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, bool bBubble);
	/** The furthest any row of the body in any world is from where that world had it on FromServerFrame, in cm. */
	double MeasureMaxExcursion(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame) const;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldModesSpec)

void FNetPhysScenarioWorldModesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("SC-WLD-08a Mode switched for every actor at runtime"), [this, Context]()
		{
			RunModeManager(Context, TEXT("SC-WLD-08a"), /*bLodOverride*/ false);
		}, Needs);

		Case(TEXT("SC-WLD-08b Mode switched for every actor at runtime with the replication LOD override on"), [this, Context]()
		{
			RunModeManager(Context, TEXT("SC-WLD-08b"), /*bLodOverride*/ true);
		}, Needs);

		Case(TEXT("SC-WLD-09a Bubble resimulation scene"), [this, Context]()
		{
			RunBubbleScene(Context, TEXT("SC-WLD-09a"), /*bBubble*/ true);
		}, Needs | ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-WLD-09a")))
		{
			Case(TEXT("SC-WLD-09ar Bubble resimulation scene, every body rests where the server has it"), [this, Context]()
			{
				RunBubbleScene(Context, TEXT("SC-WLD-09ar"), /*bBubble*/ true);
			}, Needs | ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-WLD-09b The scene with bubble resimulation off"), [this, Context]()
		{
			RunBubbleScene(Context, TEXT("SC-WLD-09b"), /*bBubble*/ false);
		}, Needs | ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-WLD-09b")))
		{
			Case(TEXT("SC-WLD-09br The scene with bubble resimulation off, every body rests where the server has it"), [this, Context]()
			{
				RunBubbleScene(Context, TEXT("SC-WLD-09br"), /*bBubble*/ false);
			}, Needs | ENetPhysHostCapability::Pawn);
		}
	});
}

void FNetPhysScenarioWorldModesSpec::RunModeManager(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, bool bLodOverride)
{
	using namespace UE::NetPhysics::Tests;

	/** The bodies start in Default, the mode an actor has until something sets another. */
	FWorldStand Stand(*this, Fixture, StandId, EPhysicsReplicationMode::Default);
	Stand.Options = MakeFixtureOptions(Context);
	if (bLodOverride)
	{
		Stand.Options.CVars.Add({ TEXT("p.ReplicationLOD.OverrideEnabled"), TEXT("1") });
	}
	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const double Height = Host.GetBodyHalfHeight() + 1.0;
	Stand.SpawnBody(TEXT("BoxA"), WorldStand::MakeBodyParams(FVector(0.0, -300.0, Height)));
	Stand.SpawnBody(TEXT("BoxB"), WorldStand::MakeBodyParams(FVector(0.0, 0.0, Height)));
	Stand.SpawnBody(TEXT("BoxC"), WorldStand::MakeBodyParams(FVector(0.0, 300.0, Height)));
	FNetPhysBodyParams FloatingParams = WorldStand::MakeBodyParams(FVector(0.0, 600.0, 300.0));
	FloatingParams.bEnableGravity = false;
	FloatingParams.LinearDamping = 3.0f;
	FloatingParams.AngularDamping = 3.0f;
	Stand.SpawnBody(TEXT("Floating"), FloatingParams);
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	const EPhysicsReplicationMode Phases[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::Default };
	for (int32 PhaseIndex = 0; PhaseIndex < UE_ARRAY_COUNT(Phases); ++PhaseIndex)
	{
		const EPhysicsReplicationMode PhaseMode = Phases[PhaseIndex];
		const FString PhaseName = FString::Printf(TEXT("%d.%s"), PhaseIndex, WorldStand::GetModeName(PhaseMode));
		/** With the LOD on and no focal body every target with a server frame is interpolated, so a Resimulation body is not predicted. */
		const bool bRunsAsRequested = !(bLodOverride && PhaseMode == EPhysicsReplicationMode::Resimulation);
		const EPhysicsReplicationMode ExpectedEffectiveMode = bRunsAsRequested ? PhaseMode : EPhysicsReplicationMode::PredictiveInterpolation;
		if (PhaseIndex > 0)
		{
			Stand.SwitchMode(PhaseMode, ExpectedEffectiveMode == EPhysicsReplicationMode::Resimulation);
		}
		Stand.Tick(30);
		Fixture.ResetStatusSummaries();
		TArray<int32, TInlineAllocator<4>> NumResimsBefore;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			NumResimsBefore.Add(Stand.CountResims(ClientIndex));
		}

		/** The server alone pushes every body, back and forth from phase to phase. */
		const FVector PushVelocity((PhaseIndex % 2 == 0) ? 400.0 : -400.0, 0.0, 0.0);
		for (int32 BodyIndex = 0; BodyIndex < Stand.NumBodies(); ++BodyIndex)
		{
			Host.AddBodyImpulse(Stand.GetBody(BodyIndex), FWorldStand::ServerWorld, PushVelocity);
		}
		Stand.Tick(150);
		Stand.ValueTag = PhaseName;
		Stand.JudgeServerAtRest(*FString::Printf(TEXT("2.%s"), *PhaseName));
		Stand.JudgeClientsAgree(*FString::Printf(TEXT("3.%s"), *PhaseName));

		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const TCHAR* ClientName = FWorldStand::GetClientName(ClientIndex);
			int32 NumAsExpected = 0;
			uint32 ModesSeen = 0;
			uint32 ReasonsSeen = 0;
			for (int32 BodyIndex = 0; BodyIndex < Stand.NumBodies(); ++BodyIndex)
			{
				const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Stand.GetBody(BodyIndex), ClientIndex);
				const bool bModeAsExpected = Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(ExpectedEffectiveMode) && Summary.Last.RequestedMode == PhaseMode;
				const uint32 ExpectedReasons = 1u << static_cast<uint32>(bRunsAsRequested ? EPhysicsReplicationFallbackReason::None : EPhysicsReplicationFallbackReason::ReplicationLOD);
				NumAsExpected += (bModeAsExpected && Summary.FallbackReasonsSeen == ExpectedReasons) ? 1 : 0;
				ModesSeen |= Summary.EffectiveModesSeen;
				ReasonsSeen |= Summary.FallbackReasonsSeen;
			}
			Check(*FString::Printf(TEXT("%s.4.%s.%s"), StandId, *PhaseName, ClientName), NumAsExpected == Stand.NumBodies(),
				FString::Printf(TEXT("%d of %d bodies on the %s were requested as %s and ran as %s alone whenever they had a target, %s; effective modes seen 0x%x, fallback reasons seen 0x%x"), NumAsExpected, Stand.NumBodies(), ClientName,
					WorldStand::GetModeName(PhaseMode), WorldStand::GetModeName(ExpectedEffectiveMode), bRunsAsRequested ? TEXT("with no fallback") : TEXT("with the replication LOD as the only reason"), ModesSeen, ReasonsSeen));

			const int32 NumResims = Stand.CountResims(ClientIndex) - NumResimsBefore[ClientIndex];
			LogValue(*FString::Printf(TEXT("Resims.%s.%s"), *PhaseName, ClientName), NumResims);
			const bool bExpectsResims = ExpectedEffectiveMode == EPhysicsReplicationMode::Resimulation;
			Check(*FString::Printf(TEXT("%s.5.%s.%s"), StandId, *PhaseName, ClientName), bExpectsResims ? NumResims >= 1 : NumResims == 0,
				FString::Printf(TEXT("the %s resimulated %d times while its bodies ran as %s and the server pushed them; %s expected"), ClientName, NumResims, WorldStand::GetModeName(ExpectedEffectiveMode), bExpectsResims ? TEXT("at least one") : TEXT("none")));
		}
	}

	Stand.ValueTag.Reset();
	Stand.Finish(RecorderHash);
	for (int32 ValueIndex = 0; ValueIndex < Stand.NumValues(); ++ValueIndex)
	{
		LogValue(*Stand.GetValue(ValueIndex).Key, Stand.GetValue(ValueIndex).Value);
	}
}

double FNetPhysScenarioWorldModesSpec::MeasureMaxExcursion(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	double MaxExcursionCm = 0.0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
		FNetPhysStateRow StartRow;
		if (!Recorder.FindState(WorldIndex, Body.Index, FromServerFrame, ENetPhysPass::First, StartRow))
		{
			return TNumericLimits<double>::Max();
		}
		for (int32 ServerFrame = FromServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
		{
			FNetPhysStateRow FirstRow;
			FNetPhysStateRow LastRow;
			if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, FirstRow) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, LastRow))
			{
				MaxExcursionCm = FMath::Max3(MaxExcursionCm, FVector::Dist(FirstRow.Position, StartRow.Position), FVector::Dist(LastRow.Position, StartRow.Position));
			}
		}
	}
	return MaxExcursionCm;
}

void FNetPhysScenarioWorldModesSpec::RunBubbleScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, bool bBubble)
{
	using namespace UE::NetPhysics::Tests;

	FWorldStand Stand(*this, Fixture, StandId, EPhysicsReplicationMode::Resimulation);
	Stand.Options = MakeFixtureOptions(Context);
	Stand.Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.Enable"), bBubble ? TEXT("1") : TEXT("0") });
	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	constexpr int32 OwnerClient = 0;
	const double Height = Host.GetBodyHalfHeight() + 1.0;

	/** A pawn with a row of light boxes in its way, and a stack and a lone box 30 m off that nothing touches. */
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Height), OwnerClient);
	Stand.AddBody(TEXT("Pawn"), Pawn);
	TArray<FNetPhysBodyId> NearBoxes;
	for (int32 BoxIndex = 0; BoxIndex < 3; ++BoxIndex)
	{
		FNetPhysBodyParams Params = WorldStand::MakeBodyParams(FVector(160.0 + 110.0 * BoxIndex, 0.0, Height));
		Params.MassKg = 20.0f;
		NearBoxes.Add(Stand.SpawnBody(*FString::Printf(TEXT("Near%d"), BoxIndex), Params));
	}
	const FVector FarPlaces[] = { FVector(0.0, 3000.0, Height), FVector(0.0, 3000.0, Height + 101.0), FVector(0.0, 3000.0, Height + 202.0), FVector(600.0, 3000.0, Height) };
	FNetPhysBodyId FarBoxes[UE_ARRAY_COUNT(FarPlaces)];
	for (int32 BoxIndex = 0; BoxIndex < UE_ARRAY_COUNT(FarPlaces); ++BoxIndex)
	{
		FarBoxes[BoxIndex] = Stand.SpawnBody(*FString::Printf(TEXT("Far%d"), BoxIndex), WorldStand::MakeBodyParams(FarPlaces[BoxIndex]));
	}
	if (!Stand.Begin(60))
	{
		return;
	}
	const bool bControlled = Host.IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Stand.Check(TEXT("Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	FNetPhysStateRow NearStartRow;
	Stand.FindLatest(FWorldStand::ServerWorld, NearBoxes[0], NearStartRow);
	/** A frame every world has simulated: the clients run ahead of the server. */
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FWorldStand::ServerWorld) - 1;

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(NearBoxes[0], TEXT("Near0"));
	Scenario.Track(NearBoxes[2], TEXT("Near2"));
	Scenario.Track(FarBoxes[2], TEXT("FarTop"));
	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(0.6, 0.0));
	Scenario.Tick(15);
	Scenario.BeginPhase(TEXT("steady"));
	Scenario.Tick(45);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Scenario.Tick(15);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(180);
	Scenario.EndPhase();
	Stand.JudgeServerAtRest();

	FNetPhysStateRow NearEndRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, NearBoxes[0], NearEndRow);
	const double PushedCm = NearEndRow.Position.X - NearStartRow.Position.X;
	Stand.AddValue(TEXT("ServerPushedCm"), PushedCm);
	Stand.Check(TEXT("4"), bFound && PushedCm >= 50.0, FString::Printf(TEXT("on the server the pawn pushed the first box of the row %.2f cm; at least 50 cm expected"), PushedCm));
	/** The turn is taken from the first clean run at 1.5 times the measured 3.08 degrees. */
	const double SceneToleranceDegrees = 4.6;
	if (RestRule::IsJudgedHere(StandId))
	{
		Stand.JudgeClientsAgree(RestRule::RestCm, SceneToleranceDegrees);
	}

	/** What the scene is for: a resimulation for the pawn and the boxes it pushes leaves the bodies far away where they are. */
	double MaxFarExcursionCm = 0.0;
	for (int32 BoxIndex = 0; BoxIndex < UE_ARRAY_COUNT(FarPlaces); ++BoxIndex)
	{
		MaxFarExcursionCm = FMath::Max(MaxFarExcursionCm, MeasureMaxExcursion(FarBoxes[BoxIndex], StartFrame));
	}
	Stand.AddValue(TEXT("FarExcursionCm"), MaxFarExcursionCm);
	/** The first clean run measured 0: a body asleep far away does not move at all, with the bubble on or off. */
	const double FarExcursionCeilingCm = 0.001;
	Stand.Check(TEXT("5"), MaxFarExcursionCm <= FarExcursionCeilingCm,
		FString::Printf(TEXT("the far body that strayed most was %.5f cm from where its world had it when the scene began, in any world's first or last simulation of any frame of the scene; ceiling %.3f cm"), MaxFarExcursionCm, FarExcursionCeilingCm));

	int32 NumResims = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		NumResims += Stand.CountResims(ClientIndex);
	}
	Stand.Check(TEXT("6"), NumResims >= 1, FString::Printf(TEXT("the clients resimulated %d times over the scene; at least once expected, or the scene shows nothing of resimulation"), NumResims));

	Stand.Finish(RecorderHash);
	for (int32 ValueIndex = 0; ValueIndex < Stand.NumValues(); ++ValueIndex)
	{
		LogValue(*Stand.GetValue(ValueIndex).Key, Stand.GetValue(ValueIndex).Value);
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
