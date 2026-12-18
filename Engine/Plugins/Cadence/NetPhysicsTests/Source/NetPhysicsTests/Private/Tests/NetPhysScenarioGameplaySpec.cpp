// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysScenarioGameplayStand.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Gameplay, the action patterns of the gameplay tutorial: a teleport pad and a shot at a body, the whole flow from the trigger to what a second client sees. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplaySpec, "Scenario.Gameplay", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a teleport pad case judges of one run of the scene. */
	enum class EPadJudge : uint8
	{
		/** Everything the row states. */
		All,
		/** The scene and where it ends, without the frame the clients teleport on. */
		Convergence,
		/** The frame the clients teleport on alone. */
		Frame,
	};
	/** The pad sends the pawn away DelaySeconds after the server saw the pawn on it. */
	void RunTeleportPad(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, float DelaySeconds, EPadJudge Judge);

	enum class EShot : uint8
	{
		/** The server's simulation makes the shot the owner proposed. */
		Accepted,
		/** The server's simulation makes no shot. */
		Rejected,
		/** The server's simulation makes a weaker shot. */
		Adjusted,
	};
	/** bResimAllowed false runs the scene with p.Resim.ForceSkipResim 1: the control of the rejected shot. */
	void RunShot(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EShot Shot, bool bResimAllowed = true);

	static constexpr int32 OwnerTag = 1;
	static constexpr int32 ServerTag = 2;
	/** The change of velocity a shot gives the body it hits, in cm/s. */
	static constexpr float ShotKick = 300.0f;
	static constexpr float AdjustedShotKick = 150.0f;
	/** How far the push a step shows may be under the push the action gives. */
	static constexpr double FrictionPerStep = 1.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplaySpec)

void FNetPhysScenarioGameplaySpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SC-GPL-01a Teleport pad whose delay covers the lead of the clients"), [this, Context]()
		{
			RunTeleportPad(Context, TEXT("SC-GPL-01a"), 0.5f, EPadJudge::All);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-01b Teleport pad with a delay of 0.3 s converges"), [this, Context]()
		{
			RunTeleportPad(Context, TEXT("SC-GPL-01b"), 0.3f, EPadJudge::Convergence);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-01c Teleport pad with a delay of 0.3 s teleports on the same server frame everywhere"), [this, Context]()
		{
			RunTeleportPad(Context, TEXT("SC-GPL-01c"), 0.3f, EPadJudge::Frame);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-03 Shot at a body, client-authoritative"), [this, Context]()
		{
			RunShot(Context, TEXT("SC-GPL-03"), EShot::Accepted);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-04a Shot at a body the server rejects"), [this, Context]()
		{
			RunShot(Context, TEXT("SC-GPL-04a"), EShot::Rejected);
		}, ENetPhysHostCapability::Pawn);

		Control(TEXT("SC-GPL-04a"), { TEXT("SC-GPL-04a.3") }, [this, Context]()
		{
			RunShot(Context, TEXT("SC-GPL-04a"), EShot::Rejected, /*bResimAllowed*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-04b Shot at a body the server adjusts"), [this, Context]()
		{
			RunShot(Context, TEXT("SC-GPL-04b"), EShot::Adjusted);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysScenarioGameplaySpec::RunTeleportPad(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, float DelaySeconds, EPadJudge Judge)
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
	if (!Scene.Finish())
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	/** The pad begins 150 cm ahead of the pawn and sends it 10 m on and 6 m to the side. */
	const double PadX = 150.0;
	const FVector Destination(1000.0, 600.0, RestZ);

	/** The pad is game code of the server: it sees the pawn on it on the game thread and schedules the teleport with a delay, as an action of the pawn whose source is the pad. */
	FNetPhysActionRequest Teleport = ActRows::MakeRequest(ActRows::EStyle::Authority, OwnerTag);
	Teleport.Type = ENetPhysActionType::Respawn;
	Teleport.RespawnLocation = Destination;
	Teleport.Timing = ENetPhysActionTiming::Delay;
	Teleport.DelaySeconds = DelaySeconds;
	Teleport.Source = ENetPhysActionSource::LevelObject;
	Teleport.bReliable = true;

	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(0.6, 0.0));
	int32 OverlapFrame = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < 75; ++FrameIndex)
	{
		FNetPhysStateRow ServerRow;
		if (OverlapFrame == INDEX_NONE && FindLatestState(Recorder, ServerWorld, Pawn, ServerRow) && ServerRow.Position.X >= PadX)
		{
			OverlapFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
			Host.EnqueuePawnAction(Pawn, ServerWorld, Teleport);
		}
		Scenario.Tick(1);
	}
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Scenario.EndPhase();

	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysActionRow* ServerApply = ActRows::Find(ServerLog.Applied, OwnerTag, 0);
	const int32 TeleportFrame = ServerApply ? ServerApply->ServerFrame : INDEX_NONE;
	const FApplies ServerApplies = CountApplies(ServerLog.Applied, OwnerTag, TeleportFrame);
	FNetPhysStateRow ServerAfterRow;
	const bool bServerRow = TeleportFrame != INDEX_NONE && Recorder.FindState(ServerWorld, Pawn.Index, TeleportFrame + 1, ENetPhysPass::Last, ServerAfterRow);
	const double ServerOffCm = bServerRow ? FVector::Dist2D(ServerAfterRow.Position, Destination) : -1.0;
	LogValue(TEXT("OverlapFrame"), OverlapFrame - StartFrame);
	LogValue(TEXT("TeleportFrame"), TeleportFrame - StartFrame);
	LogValue(TEXT("TeleportDelayFrames"), TeleportFrame - OverlapFrame);
	LogValue(TEXT("ServerOffDestinationCm"), ServerOffCm);
	ActRows::LogRows(Fixture, Pawn, StartFrame);
	if (!Scene.Check(TEXT("Script"), OverlapFrame != INDEX_NONE && ServerApplies.Num == 1 && ServerApplies.NumForward == 1 && bServerRow && ServerOffCm <= 5.0,
		FString::Printf(TEXT("the server saw the pawn on the pad before script frame %d, applied the teleport: %s, and has the pawn %.2f cm from the destination one frame later (one apply and at most 5 cm expected)"), OverlapFrame - StartFrame, *DescribeApplies(ServerApplies, StartFrame), ServerOffCm)))
	{
		return;
	}

	if (Judge != EPadJudge::Convergence)
	{
		bool bOnceOnFrame = true;
		bool bAtDestination = true;
		FString Applied;
		FString Places;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			const FNetPhysPawnActionLog ClientLog = Host.GetPawnActionLog(Pawn, WorldIndex);
			const FApplies ClientApplies = CountApplies(ClientLog.Applied, OwnerTag, TeleportFrame);
			bOnceOnFrame &= ClientApplies.IsOnceOnFrame();
			Applied += FString::Printf(TEXT(" client %d: %s;"), ClientIndex, *DescribeApplies(ClientApplies, StartFrame));
			FNetPhysStateRow FirstRow;
			const bool bRow = Recorder.FindState(WorldIndex, Pawn.Index, TeleportFrame + 1, ENetPhysPass::First, FirstRow);
			const double OffCm = bRow ? FVector::Dist2D(FirstRow.Position, Destination) : -1.0;
			bAtDestination &= bRow && OffCm <= 5.0;
			Places += FString::Printf(TEXT(" client %d: %.2f cm;"), ClientIndex, OffCm);
			LogValue(*FString::Printf(TEXT("Client%d.Applies"), ClientIndex), ClientApplies.Num);
			LogValue(*FString::Printf(TEXT("Client%d.AppliesOnFrame"), ClientIndex), ClientApplies.NumOnFrame);
			LogValue(*FString::Printf(TEXT("Client%d.FirstBeliefOffDestinationCm"), ClientIndex), OffCm);
			LogValue(*FString::Printf(TEXT("Client%d.Resims"), ClientIndex), Scene.NumResims(WorldIndex));
		}
		Scene.Check(TEXT("1"), bOnceOnFrame, FString::Printf(TEXT("the server teleported the pawn on script frame %d; every client applies the teleport on that frame, never twice in one pass:%s"), TeleportFrame - StartFrame, *Applied));
		Scene.Check(TEXT("2"), bAtDestination, FString::Printf(TEXT("the first time a client simulated the frame after the teleport it had the pawn this far from the destination:%s (at most 5 cm expected: the teleport is on the same server frame everywhere)"), *Places));
	}
	if (Judge != EPadJudge::Frame)
	{
		Scenario.CheckConverged(*Scene.Id(TEXT("3")), ConvergedCm);
		Scene.Judge(Scenario);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, StartFrame);
}

void FNetPhysScenarioGameplaySpec::RunShot(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EShot Shot, bool bResimAllowed)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bResimAllowed)
	{
		Options.CVars.Add({ TEXT("p.Resim.ForceSkipResim"), TEXT("1") });
	}
	if (!Scene.SetUp(Options, /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Scene.SpawnPawn(FVector(0.0, 0.0, RestZ));
	/** The body the shot hits, 1 m in front of the pawn. */
	const FVector TargetRest(200.0, 0.0, RestZ);
	const FNetPhysBodyId Target = Scene.SpawnBox(TargetRest, 50.0f);
	if (!Scene.Finish())
	{
		return;
	}
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnActionOtherBody(Pawn, WorldIndex, Target);
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Target, TEXT("Target"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysStateRow TargetRestRow;
	FindLatestState(Recorder, ServerWorld, Target, TargetRestRow);

	/** The owner shoots on its game thread: a proposed action of its pawn that pushes the body, predicted on the step it runs next. */
	Scenario.BeginPhase(TEXT("press"));
	const int32 ShotFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest OwnerShot = ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, OwnerTag, 1.0f, ShotKick);
	OwnerShot.bKicksOtherBody = true;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerShot);
	if (Shot != EShot::Rejected)
	{
		/** The server's simulation makes its own shot for the frame; a value 4 away from the proposal's is no match, so the server's weaker shot stands. */
		FNetPhysActionRequest ServerShot = ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, ServerTag, Shot == EShot::Adjusted ? 5.0f : 1.0f, Shot == EShot::Adjusted ? AdjustedShotKick : ShotKick);
		ServerShot.bKicksOtherBody = true;
		Host.EnqueuePawnAction(Pawn, ServerWorld, ActRows::ProducedBySimulation(ServerShot, ShotFrame));
	}
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Scenario.EndPhase();

	const FNetPhysPawnActionLog OwnerLog = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog ObserverLog = Host.GetPawnActionLog(Pawn, ObserverWorld);
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Target.Index);
	ActRows::LogRows(Fixture, Pawn, StartFrame);

	const FApplies OwnerApplies = CountApplies(OwnerLog.Applied, OwnerTag, ShotFrame);
	FVector OwnerGain = FVector::ZeroVector;
	const bool bOwnerGain = MeasureVelocityGain(Recorder, OwnerWorld, Target, ShotFrame, ENetPhysPass::First, OwnerGain);
	const double OwnerPredictedCm = MeasureMaxDistanceFrom(Recorder, OwnerWorld, Target, TargetRestRow.Position, ShotFrame, ShotFrame + 10, ENetPhysPass::First);
	LogValue(TEXT("ShotFrame"), ShotFrame - StartFrame);
	LogValue(TEXT("OwnerForwardApplies"), OwnerApplies.NumForward);
	LogValue(TEXT("OwnerApplies"), OwnerApplies.Num);
	LogValue(TEXT("OwnerTargetGain"), OwnerGain.X);
	LogValue(TEXT("OwnerTargetPredictedCm"), OwnerPredictedCm);
	LogValue(TEXT("OwnerResims"), Scene.NumResims(OwnerWorld));
	LogValue(TEXT("ObserverResims"), Scene.NumResims(ObserverWorld));
	LogValue(TEXT("ObserverApplies"), ObserverLog.Applied.Num());
	Scene.Check(TEXT("1"), OwnerApplies.NumForward == 1 && OwnerApplies.IsOnceOnFrame() && bOwnerGain && OwnerGain.X >= ShotKick - FrictionPerStep && OwnerGain.X <= ShotKick + 1.0,
		FString::Printf(TEXT("the owner shot before the step of script frame %d and applied the shot: %s; that step gave its body %.1f cm/s (once, on that step, and %.0f cm/s expected)"), ShotFrame - StartFrame, *DescribeApplies(OwnerApplies, StartFrame), OwnerGain.X, ShotKick));

	const int32 NumServerApplies = ServerLog.Applied.Num();
	const FNetPhysActionRow ServerRow = NumServerApplies > 0 ? ServerLog.Applied[0] : FNetPhysActionRow();
	FVector ServerGain = FVector::ZeroVector;
	const bool bServerGain = MeasureVelocityGain(Recorder, ServerWorld, Target, ShotFrame, ENetPhysPass::Last, ServerGain);
	const double ServerMovedCm = MeasureMaxDistanceFrom(Recorder, ServerWorld, Target, TargetRestRow.Position, StartFrame, LastFrame, ENetPhysPass::Last);
	LogValue(TEXT("ServerApplies"), NumServerApplies);
	LogValue(TEXT("ServerAppliedTag"), ServerRow.Tag);
	LogValue(TEXT("ServerAppliedValue"), ServerRow.Value);
	LogValue(TEXT("ServerTargetGain"), ServerGain.X);
	LogValue(TEXT("ServerTargetMovedCm"), ServerMovedCm);
	if (Shot == EShot::Rejected)
	{
		Scene.Check(TEXT("Script"), OwnerPredictedCm >= 20.0, FString::Printf(TEXT("the owner's first simulation moved the body %.1f cm in the 10 frames after its shot (20 cm or more expected: the shot is predicted)"), OwnerPredictedCm));
		Scene.Check(TEXT("2"), NumServerApplies == 0 && ServerMovedCm <= 0.5, FString::Printf(TEXT("the server, whose simulation made no shot, applied %d actions and its body moved %.3f cm (none and no move expected)"), NumServerApplies, ServerMovedCm));
	}
	else
	{
		const float ExpectedValue = Shot == EShot::Adjusted ? 5.0f : 1.0f;
		const double ExpectedKick = Shot == EShot::Adjusted ? AdjustedShotKick : ShotKick;
		Scene.Check(TEXT("2"), NumServerApplies == 1 && ServerRow.ServerFrame == ShotFrame && ServerRow.Value == ExpectedValue && bServerGain && ServerGain.X >= ExpectedKick - FrictionPerStep && ServerGain.X <= ExpectedKick + 1.0,
			FString::Printf(TEXT("the server applied %d actions, the first on script frame %d with value %.1f and the payload of tag %d, and that step gave its body %.1f cm/s (one action on script frame %d, the frame the owner proposed, with value %.1f and %.0f cm/s expected)"),
				NumServerApplies, ServerRow.ServerFrame - StartFrame, ServerRow.Value, ServerRow.Tag, ServerGain.X, ShotFrame - StartFrame, ExpectedValue, ExpectedKick));
	}

	/** Where the owner ends is where the server's result is: the convergence of the scene. */
	Scenario.CheckConverged(*Scene.Id(TEXT("3")), ConvergedCm);
	if (bResimAllowed)
	{
		Scene.Judge(Scenario);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
