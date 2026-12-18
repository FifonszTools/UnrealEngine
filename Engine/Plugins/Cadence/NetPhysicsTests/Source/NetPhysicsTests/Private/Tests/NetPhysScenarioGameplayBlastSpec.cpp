// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysScenarioGameplayStand.h"
#include "NetPhysScenarioParity.h"
#include "NetPhysTestGameplayTypes.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Gameplay, explosions: one the server alone decides over twenty bodies, and the predicted one of a pooled grenade that is launched by an action on a frame. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayBlastSpec, "Scenario.Gameplay", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a case judges of one run of a scene. */
	enum class EJudge : uint8
	{
		/** Everything the row states. */
		All,
		/** The scene and where it ends, without the frame the clients apply the action on. */
		Convergence,
		/** The frame the clients apply the action on alone. */
		Frame,
		/** What the first simulation of the frame on the clients had, alone. */
		FirstSimulation,
	};
	/** The server schedules the explosion DelaySeconds ahead; 0: as an immediate action. */
	void RunExplosion(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, float DelaySeconds, EJudge Judge);
	void RunGrenade(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);
	/** How many of Bodies every client has within ToleranceCm of the server over the last 10 server frames; OutWorstCm is the largest distance met. */
	int32 CountConverged(const TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& Bodies, double ToleranceCm, double& OutWorstCm) const;

	static constexpr int32 LaunchTag = 1;
	static constexpr int32 ServerLaunchTag = 2;
	static constexpr int32 BlastTag = 7;
	static constexpr int32 NumBlastBodies = 20;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayBlastSpec)

void FNetPhysScenarioGameplayBlastSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SC-GPL-05a Server-authoritative explosion over 20 bodies, scheduled ahead of the clients"), [this, Context]()
		{
			RunExplosion(Context, TEXT("SC-GPL-05a"), 0.5f, EJudge::All);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-05b Server-authoritative explosion over 20 bodies as an immediate action converges"), [this, Context]()
		{
			RunExplosion(Context, TEXT("SC-GPL-05b"), 0.0f, EJudge::Convergence);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-05c Server-authoritative explosion over 20 bodies as an immediate action is on the same server frame everywhere"), [this, Context]()
		{
			RunExplosion(Context, TEXT("SC-GPL-05c"), 0.0f, EJudge::Frame);
		}, ENetPhysHostCapability::Pawn);

		/** Characterization: a client hears of an immediate action after it simulated the frame and applies it by a resimulation, so its first simulation of the frame is without the action. */
		Case(TEXT("SC-GPL-05d Server-authoritative explosion over 20 bodies as an immediate action is not in a client's first simulation of the frame"), [this, Context]()
		{
			RunExplosion(Context, TEXT("SC-GPL-05d"), 0.0f, EJudge::FirstSimulation);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-08 Grenade from a pool, launched by an action on a frame, with a predicted explosion"), [this, Context]()
		{
			RunGrenade(Context, TEXT("SC-GPL-08"));
		}, ENetPhysHostCapability::Pawn);

		if (ScenarioParity::IsComparedDriver(Context))
		{
			Case(TEXT("SC-PAR-01d Grenade from a pool with a predicted explosion and the server trajectory is the one under Stock"), [this, Context]()
			{
				{
					/** The scene's own checks belong to the scene's case under each driver; here only the server's rows are compared. */
					FScopedUnjudgedChecks SceneNotJudged(*this);
					RunGrenade(ScenarioParity::MakeReferenceContext(Context), TEXT("SC-GPL-08"));
				}
				const TArray<FNetPhysScenarioTrajectoryRow> Reference = ScenarioParity::ReadServerRows(Fixture);
				Fixture.TearDown();
				{
					FScopedUnjudgedChecks SceneNotJudged(*this);
					RunGrenade(Context, TEXT("SC-GPL-08"));
				}
				const ScenarioParity::FParity Parity = ScenarioParity::CheckSameServerRows(*this, TEXT("SC-PAR-01d"), Context.Driver, Reference, ScenarioParity::ReadServerRows(Fixture));
				LogValue(TEXT("ParityRowsCompared"), Parity.Best.NumRowsCompared);
				LogValue(TEXT("ParityFrameShift"), Parity.Best.FrameShift);
				LogValue(TEXT("ParityMaxDistanceCm"), Parity.Best.MaxDistanceCm);
				LogValue(TEXT("ParityMaxDistanceUnshiftedCm"), Parity.Unshifted.MaxDistanceCm);
			}, ENetPhysHostCapability::Pawn);
		}
	});
}

int32 FNetPhysScenarioGameplayBlastSpec::CountConverged(const TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& Bodies, double ToleranceCm, double& OutWorstCm) const
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	OutWorstCm = 0.0;
	int32 NumConverged = 0;
	for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
	{
		const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Bodies[BodyIndex].Index);
		double BodyWorstCm = 0.0;
		bool bCompared = true;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const double ErrorCm = MeasureErrorToServer(Recorder, FNetPhysFixture::GetClientWorldIndex(ClientIndex), Bodies[BodyIndex], LastFrame - 9, LastFrame, ENetPhysPass::Last);
			bCompared &= ErrorCm >= 0.0;
			BodyWorstCm = FMath::Max(BodyWorstCm, ErrorCm);
		}
		NumConverged += (bCompared && BodyWorstCm <= ToleranceCm) ? 1 : 0;
		OutWorstCm = FMath::Max(OutWorstCm, BodyWorstCm);
	}
	return NumConverged;
}

void FNetPhysScenarioGameplayBlastSpec::RunExplosion(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, float DelaySeconds, EJudge Judge)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The explosion is an action of a pawn that stands 8 m from it; twenty 50 cm boxes lie in two rings around its centre. */
	const FNetPhysBodyId Pawn = Scene.SpawnPawn(FVector(-800.0, 0.0, RestZ));
	const FVector BlastCenter(0.0, 0.0, 26.0);
	TArray<FNetPhysBodyId> Boxes;
	FNetPhysActionEffect Blast;
	Blast.Tag = BlastTag;
	Blast.Kind = ENetPhysActionEffect::Blast;
	Blast.Center = BlastCenter;
	Blast.Radius = 600.0f;
	Blast.Strength = 600.0f;
	for (int32 BoxIndex = 0; BoxIndex < NumBlastBodies; ++BoxIndex)
	{
		const bool bInner = BoxIndex < 8;
		const double Angle = 2.0 * UE_DOUBLE_PI * (bInner ? static_cast<double>(BoxIndex) / 8.0 : (static_cast<double>(BoxIndex - 8) + 0.5) / 12.0);
		const double Radius = bInner ? 150.0 : 300.0;
		Boxes.Add(Scene.SpawnBox(FVector(Radius * FMath::Cos(Angle), Radius * FMath::Sin(Angle), 26.0), 20.0f, FVector(25.0)));
		Blast.BodyIndices.Add(Boxes.Last().Index);
	}
	if (!Scene.Finish())
	{
		return;
	}
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnActionEffect(Pawn, WorldIndex, Blast);
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	const int32 TrackedBoxes[] = { 0, 4, 8, 14 };
	const TCHAR* TrackedLabels[] = { TEXT("Inner0"), TEXT("Inner4"), TEXT("Outer0"), TEXT("Outer6") };
	for (int32 TrackedIndex = 0; TrackedIndex < UE_ARRAY_COUNT(TrackedBoxes); ++TrackedIndex)
	{
		Scenario.Track(Boxes[TrackedBoxes[TrackedIndex]], TrackedLabels[TrackedIndex]);
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** The server alone decides: an authority action no client predicts. */
	Scenario.BeginPhase(TEXT("press"));
	FNetPhysActionRequest Explosion = ActRows::MakeRequest(ActRows::EStyle::Authority, BlastTag);
	Explosion.Source = ENetPhysActionSource::LevelObject;
	Explosion.bReliable = true;
	if (DelaySeconds > 0.0f)
	{
		Explosion.Timing = ENetPhysActionTiming::Delay;
		Explosion.DelaySeconds = DelaySeconds;
	}
	Host.EnqueuePawnAction(Pawn, ServerWorld, Explosion);
	Scenario.Tick(45);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(120);
	Scenario.EndPhase();

	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysActionRow* ServerApply = ActRows::Find(ServerLog.Applied, BlastTag, 0);
	const int32 BlastFrame = ServerApply ? ServerApply->ServerFrame : INDEX_NONE;
	const FApplies ServerApplies = CountApplies(ServerLog.Applied, BlastTag, BlastFrame);
	int32 NumServerPushed = 0;
	for (int32 BoxIndex = 0; BoxIndex < Boxes.Num(); ++BoxIndex)
	{
		FVector Gain = FVector::ZeroVector;
		NumServerPushed += (BlastFrame != INDEX_NONE && MeasureVelocityGain(Recorder, ServerWorld, Boxes[BoxIndex], BlastFrame, ENetPhysPass::Last, Gain) && Gain.Size2D() >= 200.0) ? 1 : 0;
	}
	LogValue(TEXT("BlastFrame"), BlastFrame - StartFrame);
	LogValue(TEXT("ServerBodiesPushed"), NumServerPushed);
	ActRows::LogRows(Fixture, Pawn, StartFrame);
	if (!Scene.Check(TEXT("Script"), ServerApplies.Num == 1 && ServerApplies.NumForward == 1 && NumServerPushed == NumBlastBodies,
		FString::Printf(TEXT("the server applied the explosion: %s, and the step gave %d of %d bodies 200 cm/s or more (one apply and every body expected)"), *DescribeApplies(ServerApplies, StartFrame), NumServerPushed, NumBlastBodies)))
	{
		return;
	}

	if (Judge != EJudge::Convergence)
	{
		bool bOnceOnFrame = true;
		int32 NumBodiesOnFrame = 0;
		FString Applied;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			const FNetPhysPawnActionLog ClientLog = Host.GetPawnActionLog(Pawn, WorldIndex);
			const FApplies ClientApplies = CountApplies(ClientLog.Applied, BlastTag, BlastFrame);
			bOnceOnFrame &= ClientApplies.IsOnceOnFrame();
			Applied += FString::Printf(TEXT(" client %d: %s;"), ClientIndex, *DescribeApplies(ClientApplies, StartFrame));
			int32 NumClientBodiesOnFrame = 0;
			for (int32 BoxIndex = 0; BoxIndex < Boxes.Num(); ++BoxIndex)
			{
				FVector ServerGain = FVector::ZeroVector;
				FVector ClientGain = FVector::ZeroVector;
				const bool bMeasured = MeasureVelocityGain(Recorder, ServerWorld, Boxes[BoxIndex], BlastFrame, ENetPhysPass::Last, ServerGain) && MeasureVelocityGain(Recorder, WorldIndex, Boxes[BoxIndex], BlastFrame, ENetPhysPass::First, ClientGain);
				NumClientBodiesOnFrame += (bMeasured && FVector::Dist(ServerGain, ClientGain) <= 1.0) ? 1 : 0;
			}
			NumBodiesOnFrame += NumClientBodiesOnFrame;
			LogValue(*FString::Printf(TEXT("Client%d.Applies"), ClientIndex), ClientApplies.Num);
			LogValue(*FString::Printf(TEXT("Client%d.AppliesOnFrame"), ClientIndex), ClientApplies.NumOnFrame);
			LogValue(*FString::Printf(TEXT("Client%d.BodiesPushedOnFrameInFirstPass"), ClientIndex), NumClientBodiesOnFrame);
			LogValue(*FString::Printf(TEXT("Client%d.Resims"), ClientIndex), Scene.NumResims(WorldIndex));
		}
		if (Judge == EJudge::FirstSimulation)
		{
			Scene.Check(TEXT("1"), NumBodiesOnFrame == 0,
				FString::Printf(TEXT("pinned: the first time the clients simulated script frame %d it gave %d of %d bodies the push the server's step gave them (none: the action arrived after the frame, and the resimulation it starts applies it)"), BlastFrame - StartFrame, NumBodiesOnFrame, NumBlastBodies * Fixture.NumClients()));
		}
		else
		{
			Scene.Check(TEXT("1"), bOnceOnFrame, FString::Printf(TEXT("the server applied the explosion on script frame %d; every client applies it on that frame, never twice in one pass:%s"), BlastFrame - StartFrame, *Applied));
		}
		if (Judge == EJudge::All)
		{
			Scene.Check(TEXT("2"), NumBodiesOnFrame == NumBlastBodies * Fixture.NumClients(),
				FString::Printf(TEXT("the first time the clients simulated script frame %d it gave %d of %d bodies the push the server's step gave them, within 1 cm/s (every body on both clients expected: the same frame everywhere)"), BlastFrame - StartFrame, NumBodiesOnFrame, NumBlastBodies * Fixture.NumClients()));
		}
	}
	if (Judge != EJudge::Frame && Judge != EJudge::FirstSimulation)
	{
		double WorstCm = 0.0;
		const int32 NumConverged = CountConverged(Boxes, ConvergedCm, WorstCm);
		LogValue(TEXT("BodiesConverged"), NumConverged);
		LogValue(TEXT("WorstRestDistanceCm"), WorstCm);
		Scene.Check(TEXT("3"), NumConverged == NumBlastBodies, FString::Printf(TEXT("%d of %d bodies are within %.0f cm of the server's on both clients over the last 10 server frames, the worst %.2f cm away (all expected)"), NumConverged, NumBlastBodies, ConvergedCm, WorstCm));
		Scene.Judge(Scenario);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, StartFrame);
}

void FNetPhysScenarioGameplayBlastSpec::RunGrenade(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Scene.SpawnPawn(FVector(0.0, 0.0, RestZ));
	/** The pool is one grenade that exists from the start, kept at the muzzle with its simulation off: the pawn does not move, so its next use begins where it waits. */
	const FVector Muzzle(120.0, 0.0, 150.0);
	FNetPhysBodyParams GrenadeParams;
	GrenadeParams.Location = Muzzle;
	GrenadeParams.HalfExtent = FVector(10.0);
	GrenadeParams.MassKg = 5.0f;
	GrenadeParams.bSimulatePhysics = false;
	const FNetPhysBodyId Grenade = Host.SpawnBody(GrenadeParams);
	TArray<FNetPhysBodyId> Targets;
	Targets.Add(Scene.SpawnBox(FVector(650.0, 0.0, 26.0), 20.0f, FVector(25.0)));
	Targets.Add(Scene.SpawnBox(FVector(560.0, 140.0, 26.0), 20.0f, FVector(25.0)));
	Targets.Add(Scene.SpawnBox(FVector(560.0, -140.0, 26.0), 20.0f, FVector(25.0)));
	if (!Scene.Finish())
	{
		return;
	}
	/** The explosion pushes the targets away from where the grenade is on the step it goes off. */
	FNetPhysActionEffect Blast;
	Blast.Tag = BlastTag;
	Blast.Kind = ENetPhysActionEffect::Blast;
	Blast.CenterBodyIndex = Grenade.Index;
	Blast.Radius = 500.0f;
	Blast.Strength = 500.0f;
	for (int32 TargetIndex = 0; TargetIndex < Targets.Num(); ++TargetIndex)
	{
		Blast.BodyIndices.Add(Targets[TargetIndex].Index);
	}
	bool bPooledEverywhere = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnActionOtherBody(Pawn, WorldIndex, Grenade);
		Host.SetPawnActionEffect(Pawn, WorldIndex, Blast);
		bPooledEverywhere &= Host.DoesBodyExist(Grenade, WorldIndex);
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Grenade, TEXT("Grenade"));
	Scenario.Track(Targets[0], TEXT("Target0"));
	Scenario.Track(Targets[1], TEXT("Target1"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumBodiesBefore = Host.NumBodies();
	const float LaunchKick = 600.0f;
	const int32 LaunchLeadFrames = 3;
	const int32 FuseFrames = 30;

	/** The owner throws: it proposes the launch for a frame a little ahead, takes the grenade out of the pool on that frame, and its simulation sets the explosion off a fixed number of frames later. */
	Scenario.BeginPhase(TEXT("press"));
	const int32 LaunchFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + LaunchLeadFrames;
	const int32 BlastFrame = LaunchFrame + FuseFrames;
	FNetPhysActionRequest Launch = ActRows::AtFrame(ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, LaunchTag, 1.0f, LaunchKick), LaunchFrame);
	Launch.bKicksOtherBody = true;
	const FNetPhysActionRequest Fuse = ActRows::ProducedBySimulation(ActRows::MakeRequest(ActRows::EStyle::PredictedAutonomousOnly, BlastTag), BlastFrame);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Launch);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Fuse);
	Scene.At(OwnerWorld, LaunchFrame, [this, Grenade]()
	{
		Fixture.GetHost().SetBodySimulatePhysics(Grenade, OwnerWorld, true);
	});
	/** The server's game code acts when the proposal reaches it: its simulation makes the launch and the fuse for the same frames and takes its grenade out of the pool on the launch frame. */
	int32 ProposalFrame = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < 60; ++FrameIndex)
	{
		if (ProposalFrame == INDEX_NONE && ActRows::Count(Host.GetPawnActionLog(Pawn, ServerWorld).Received, LaunchTag) > 0)
		{
			ProposalFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
			FNetPhysActionRequest ServerLaunch = ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, ServerLaunchTag, 1.0f, LaunchKick);
			ServerLaunch.bKicksOtherBody = true;
			Host.EnqueuePawnAction(Pawn, ServerWorld, ActRows::ProducedBySimulation(ServerLaunch, LaunchFrame));
			Host.EnqueuePawnAction(Pawn, ServerWorld, Fuse);
			Scene.At(ServerWorld, LaunchFrame, [this, Grenade]()
			{
				Fixture.GetHost().SetBodySimulatePhysics(Grenade, ServerWorld, true);
			});
		}
		Scene.Tick(Scenario, 1);
	}
	Scenario.BeginPhase(TEXT("tail"));
	Scene.Tick(Scenario, 120);
	Scenario.EndPhase();

	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog OwnerLog = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog ObserverLog = Host.GetPawnActionLog(Pawn, ObserverWorld);
	ActRows::LogRows(Fixture, Pawn, StartFrame);
	FVector ServerLaunchGain = FVector::ZeroVector;
	const bool bServerLaunched = MeasureVelocityGain(Recorder, ServerWorld, Grenade, LaunchFrame, ENetPhysPass::Last, ServerLaunchGain) && ServerLaunchGain.X >= LaunchKick - 5.0;
	const double ServerFlewCm = MeasureMaxDistanceFrom(Recorder, ServerWorld, Grenade, Muzzle, LaunchFrame, BlastFrame, ENetPhysPass::Last);
	const int32 NumServerLaunches = ActRows::Count(ServerLog.Applied, LaunchTag) + ActRows::Count(ServerLog.Applied, ServerLaunchTag);
	LogValue(TEXT("LaunchFrame"), LaunchFrame - StartFrame);
	LogValue(TEXT("BlastFrame"), BlastFrame - StartFrame);
	LogValue(TEXT("ProposalFrame"), ProposalFrame - StartFrame);
	LogValue(TEXT("ServerLaunchGain"), ServerLaunchGain.X);
	LogValue(TEXT("ServerFlewCm"), ServerFlewCm);
	LogValue(TEXT("ActionsRunLate"), Scene.GetNumActionsRunLate());
	LogValue(TEXT("OwnerResims"), Scene.NumResims(OwnerWorld));
	LogValue(TEXT("ObserverResims"), Scene.NumResims(ObserverWorld));
	if (!Scene.Check(TEXT("Script"), bPooledEverywhere && ProposalFrame != INDEX_NONE && ProposalFrame < LaunchFrame && Scene.GetNumActionsRunLate() == 0 && NumServerLaunches == 1 && bServerLaunched && ServerFlewCm >= 300.0,
		FString::Printf(TEXT("the pooled grenade %s in every world before the throw; the proposal reached the server before script frame %d and the launch is for script frame %d; the server applied %d launches, that step gave its grenade %.1f cm/s and it flew %.1f cm before the fuse ran out (one launch of %.0f cm/s and 300 cm or more expected)"),
			bPooledEverywhere ? TEXT("existed") : TEXT("did not exist"), ProposalFrame - StartFrame, LaunchFrame - StartFrame, NumServerLaunches, ServerLaunchGain.X, ServerFlewCm, LaunchKick)))
	{
		return;
	}

	/** No spawn under prediction: no body was made for the throw, and the owner's first simulation of the launch frame has the grenade that was there all along on its way. */
	FVector OwnerLaunchGain = FVector::ZeroVector;
	const bool bOwnerLaunched = MeasureVelocityGain(Recorder, OwnerWorld, Grenade, LaunchFrame, ENetPhysPass::First, OwnerLaunchGain);
	const FApplies OwnerLaunches = CountApplies(OwnerLog.Applied, LaunchTag, LaunchFrame);
	LogValue(TEXT("OwnerLaunchGain"), OwnerLaunchGain.X);
	LogValue(TEXT("BodiesSpawned"), Host.NumBodies() - NumBodiesBefore);
	Scene.Check(TEXT("1"), Host.NumBodies() == NumBodiesBefore && OwnerLaunches.NumForward == 1 && OwnerLaunches.IsOnceOnFrame() && bOwnerLaunched && FMath::Abs(OwnerLaunchGain.X - ServerLaunchGain.X) <= 1.0,
		FString::Printf(TEXT("the throw spawned %d bodies; the owner applied the launch: %s, and its first simulation of that step gave the grenade %.1f cm/s where the server's gave %.1f (no body spawned, one launch on script frame %d and the server's push within 1 cm/s expected)"),
			Host.NumBodies() - NumBodiesBefore, *DescribeApplies(OwnerLaunches, StartFrame), OwnerLaunchGain.X, ServerLaunchGain.X, LaunchFrame - StartFrame));

	const FApplies ServerBlasts = CountApplies(ServerLog.Applied, BlastTag, BlastFrame);
	const FApplies OwnerBlasts = CountApplies(OwnerLog.Applied, BlastTag, BlastFrame);
	const FApplies ObserverBlasts = CountApplies(ObserverLog.Applied, BlastTag, BlastFrame);
	int32 NumTargetsPushedOnce = 0;
	double WorstGainDifference = 0.0;
	for (int32 TargetIndex = 0; TargetIndex < Targets.Num(); ++TargetIndex)
	{
		FVector ServerGain = FVector::ZeroVector;
		FVector OwnerGain = FVector::ZeroVector;
		const bool bMeasured = MeasureVelocityGain(Recorder, ServerWorld, Targets[TargetIndex], BlastFrame, ENetPhysPass::Last, ServerGain) && MeasureVelocityGain(Recorder, OwnerWorld, Targets[TargetIndex], BlastFrame, ENetPhysPass::First, OwnerGain);
		const double Difference = bMeasured ? FVector::Dist(ServerGain, OwnerGain) : 1000.0;
		WorstGainDifference = FMath::Max(WorstGainDifference, Difference);
		NumTargetsPushedOnce += (bMeasured && ServerGain.Size() >= 20.0 && Difference <= 5.0) ? 1 : 0;
		LogValue(*FString::Printf(TEXT("Target%d.ServerGain"), TargetIndex), ServerGain.Size());
	}
	LogValue(TEXT("OwnerBlastApplies"), OwnerBlasts.Num);
	LogValue(TEXT("ObserverBlastApplies"), ObserverBlasts.Num);
	LogValue(TEXT("WorstTargetGainDifference"), WorstGainDifference);
	Scene.Check(TEXT("2"), ServerBlasts.Num == 1 && ServerBlasts.NumOnFrame == 1 && OwnerBlasts.NumForward == 1 && OwnerBlasts.IsOnceOnFrame() && ObserverBlasts.NumOnFrame == ObserverBlasts.Num && ObserverBlasts.MaxInOnePass <= 1 && NumTargetsPushedOnce == Targets.Num(),
		FString::Printf(TEXT("the fuse runs out on script frame %d; the server applied the explosion: %s; the owner: %s; the observer: %s; %d of %d targets got a push of 20 cm/s or more on the server and the same push, within 5 cm/s, in the owner's first simulation of that step (one explosion on that frame on the server and on the owner, none off it on the observer, every target expected)"),
			BlastFrame - StartFrame, *DescribeApplies(ServerBlasts, StartFrame), *DescribeApplies(OwnerBlasts, StartFrame), *DescribeApplies(ObserverBlasts, StartFrame), NumTargetsPushedOnce, Targets.Num()));
	Scenario.CheckConverged(*Scene.Id(TEXT("3")), ConvergedCm);
	double WorstCm = 0.0;
	const int32 NumConverged = CountConverged(Targets, ConvergedCm, WorstCm);
	Scene.Check(TEXT("4"), NumConverged == Targets.Num(), FString::Printf(TEXT("%d of %d targets are within %.0f cm of the server's on both clients over the last 10 server frames, the worst %.2f cm away (all expected)"), NumConverged, Targets.Num(), ConvergedCm, WorstCm));
	Scene.Judge(Scenario);
	/** The first state a client gets of the grenade once it simulates carries no server frame and is applied by the measured ping, which is wall clock: the clients' rows of the grenade do not repeat. */
	const int32 BodiesNotHashedOnClients[] = { Grenade.Index };
	Recorder.AddRowsToHash(RecorderHash, StartFrame, BodiesNotHashedOnClients);
	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
