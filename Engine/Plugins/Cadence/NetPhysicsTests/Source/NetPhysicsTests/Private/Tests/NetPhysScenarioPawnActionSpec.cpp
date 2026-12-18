// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysScenarioPawnStand.h"
#include "NetPhysTestSafeTypes.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Pawn, things done to the pawn on one server frame: a jump as a networked action and as a scheduled solver command, and a respawn. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnActionSpec, "Scenario.Pawn", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Who makes the jump. */
	enum class EJump : uint8
	{
		/** The server enqueues an authority action for a frame 25 ahead: every machine has it before it simulates the frame. */
		ActionAhead,
		/** The owner predicts the action on a frame two ahead of its own and the server's simulation makes the same action on that frame. */
		ActionPredicted,
		/** The server sends every machine a solver command for a frame 25 ahead. */
		Command,
	};

	/** Who respawns the pawn. */
	enum class ERespawn : uint8
	{
		/** An authority action for a frame 25 ahead, whose handler teleports the body on every machine. */
		ActionAhead,
		/** An authority action for the server's next frame: the clients have simulated the frame when they hear of it. */
		ActionNow,
		/** The server teleports its pawn and a replicated property tells every client, which teleports its own copy when the property arrives. */
		Notify,
	};

	/** The steps of one world on which the pawn's speed along an axis jumped. */
	struct FJumpSteps
	{
		int32 Num = 0;
		int32 FirstServerFrame = INDEX_NONE;
	};

	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	/** bObserverAlone: the case holds the frame of the observer's jump against the server's, and nothing else. */
	void RunJump(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EJump Jump, bool bObserverAlone);
	/** Which of a respawn's checks a case holds. */
	enum class ERespawnJudge : uint8
	{
		/** Every check but the one another case of the same respawn holds alone. */
		Scene,
		/** The teleports the game threads drew, and nothing else. */
		DrawnAlone,
		/** The corrections of the owner's prediction, and nothing else. */
		FightAlone,
	};
	void RunRespawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, ERespawn Respawn, ERespawnJudge Judge);
	/** How many resimulations of one world from FirstHead on moved the pawn's head more than DistanceCm. */
	int32 CountCorrections(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 FirstHead, double DistanceCm) const;
	/** Logs every resimulation of one world from FirstResim on: its first frame relative to BaseServerFrame, its steps and how far it moved the pawn's head. */
	void LogResims(const TCHAR* Who, int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 FirstResim, int32 FirstHead, int32 BaseServerFrame);
	/** Counts the steps of [FromServerFrame, ToServerFrame) from which one world's last simulation raised the pawn's velocity along Axis by Change or more. */
	FJumpSteps FindJumpSteps(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, const FVector& Axis, double Change, int32 FromServerFrame, int32 ToServerFrame) const;

	static constexpr double HoldInput = 0.5;
	static constexpr int32 JumpTag = 41;
	static constexpr int32 NumFramesAhead = 25;
	/** The action's kick takes the pawn about 117 cm along the floor before friction stops it; the command's lifts it about 103 cm. */
	static constexpr float ActionKick = 400.0f;
	static constexpr double CommandJumpSpeed = 450.0;
	/** Farther than the pawn travels in one frame at any speed these scripts reach, in cm. */
	static constexpr double DrawnJumpCm = 150.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnActionSpec)

void FNetPhysScenarioPawnActionSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysScenarioPawnActionSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString ActionAheadId = PawnStand::MakeCaseId(TEXT("SC-PWN-04a"), Model);
	Case(PawnStand::MakeCaseName(ActionAheadId, TEXT("Jump as a networked action the server schedules ahead"), Model), [this, Context, ActionAheadId, Model]()
	{
		RunJump(Context, ActionAheadId, Model, EJump::ActionAhead, /*bObserverAlone*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString ActionPredictedId = PawnStand::MakeCaseId(TEXT("SC-PWN-04b"), Model);
	Case(PawnStand::MakeCaseName(ActionPredictedId, TEXT("Jump as a networked action the owner predicts"), Model), [this, Context, ActionPredictedId, Model]()
	{
		RunJump(Context, ActionPredictedId, Model, EJump::ActionPredicted, /*bObserverAlone*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString ObserverJumpId = PawnStand::MakeCaseId(TEXT("SC-PWN-04d"), Model);
	Case(PawnStand::MakeCaseName(ObserverJumpId, TEXT("The observer has a jump the owner predicted on the server's frame"), Model), [this, Context, ObserverJumpId, Model]()
	{
		RunJump(Context, ObserverJumpId, Model, EJump::ActionPredicted, /*bObserverAlone*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString CommandId = PawnStand::MakeCaseId(TEXT("SC-PWN-04c"), Model);
	Case(PawnStand::MakeCaseName(CommandId, TEXT("Jump as a scheduled solver command"), Model), [this, Context, CommandId, Model]()
	{
		RunJump(Context, CommandId, Model, EJump::Command, /*bObserverAlone*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString RespawnAheadId = PawnStand::MakeCaseId(TEXT("SC-PWN-10a"), Model);
	Case(PawnStand::MakeCaseName(RespawnAheadId, TEXT("Respawn by an authority action scheduled ahead"), Model), [this, Context, RespawnAheadId, Model]()
	{
		RunRespawn(Context, RespawnAheadId, Model, ERespawn::ActionAhead, ERespawnJudge::Scene);
	}, ENetPhysHostCapability::Pawn);

	const FString DrawnAheadId = PawnStand::MakeCaseId(TEXT("SC-PWN-10d"), Model);
	Case(PawnStand::MakeCaseName(DrawnAheadId, TEXT("A respawn by an authority action scheduled ahead is drawn as one teleport"), Model), [this, Context, DrawnAheadId, Model]()
	{
		RunRespawn(Context, DrawnAheadId, Model, ERespawn::ActionAhead, ERespawnJudge::DrawnAlone);
	}, ENetPhysHostCapability::Pawn);

	const FString RespawnNowId = PawnStand::MakeCaseId(TEXT("SC-PWN-10b"), Model);
	Case(PawnStand::MakeCaseName(RespawnNowId, TEXT("Respawn by an authority action for the server's next frame"), Model), [this, Context, RespawnNowId, Model]()
	{
		RunRespawn(Context, RespawnNowId, Model, ERespawn::ActionNow, ERespawnJudge::Scene);
	}, ENetPhysHostCapability::Pawn);

	const FString RespawnNotifyId = PawnStand::MakeCaseId(TEXT("SC-PWN-10c"), Model);
	Case(PawnStand::MakeCaseName(RespawnNotifyId, TEXT("Respawn by a replicated property whose notify teleports on the client"), Model), [this, Context, RespawnNotifyId, Model]()
	{
		RunRespawn(Context, RespawnNotifyId, Model, ERespawn::Notify, ERespawnJudge::Scene);
	}, ENetPhysHostCapability::Pawn);

	const FString RespawnNotifyRestId = PawnStand::MakeCaseId(TEXT("SC-PWN-10c"), Model) + TEXT("r");
	if (RestRule::HasRestCaseOfItsOwn(RespawnNotifyId))
	{
		Case(PawnStand::MakeCaseName(RespawnNotifyRestId, TEXT("Respawn by a replicated property whose notify teleports on the client, the pawn rests where the server has it"), Model), [this, Context, RespawnNotifyRestId, Model]()
		{
			RunRespawn(Context, RespawnNotifyRestId, Model, ERespawn::Notify, ERespawnJudge::Scene);
		}, ENetPhysHostCapability::Pawn);
	}

	const FString NotifyFightId = PawnStand::MakeCaseId(TEXT("SC-PWN-10e"), Model);
	Case(PawnStand::MakeCaseName(NotifyFightId, TEXT("A respawn the client carries out on a notify does not fight its prediction"), Model), [this, Context, NotifyFightId, Model]()
	{
		RunRespawn(Context, NotifyFightId, Model, ERespawn::Notify, ERespawnJudge::FightAlone);
	}, ENetPhysHostCapability::Pawn);
}

FNetPhysScenarioPawnActionSpec::FJumpSteps FNetPhysScenarioPawnActionSpec::FindJumpSteps(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, const FVector& Axis, double Change, int32 FromServerFrame, int32 ToServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FJumpSteps Steps;
	for (int32 ServerFrame = FromServerFrame; ServerFrame < ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(WorldIndex, Pawn.Index, ServerFrame, ENetPhysPass::Last, Row) && Recorder.FindState(WorldIndex, Pawn.Index, ServerFrame + 1, ENetPhysPass::Last, NextRow)
			&& FVector::DotProduct(NextRow.LinearVelocity - Row.LinearVelocity, Axis) >= Change)
		{
			++Steps.Num;
			Steps.FirstServerFrame = Steps.FirstServerFrame == INDEX_NONE ? ServerFrame : Steps.FirstServerFrame;
		}
	}
	return Steps;
}

void FNetPhysScenarioPawnActionSpec::LogResims(const TCHAR* Who, int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 FirstResim, int32 FirstHead, int32 BaseServerFrame)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResims = Recorder.NumResims(WorldIndex);
	const int32 NumHeads = Recorder.NumResimHeads(WorldIndex);
	for (int32 ResimIndex = FirstResim; ResimIndex < NumResims; ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
		const FString Prefix = FString::Printf(TEXT("%sResim%d"), Who, ResimIndex - FirstResim);
		LogValue(*(Prefix + TEXT(".StartFrame")), Resim.StartServerFrame - BaseServerFrame);
		LogValue(*(Prefix + TEXT(".Steps")), Resim.NumSteps);
		for (int32 HeadIndex = FirstHead; HeadIndex < NumHeads; ++HeadIndex)
		{
			const FNetPhysResimHeadRow Head = Recorder.GetResimHead(WorldIndex, HeadIndex);
			if (Head.ResimIndex == ResimIndex && Head.BodyIndex == Pawn.Index)
			{
				LogValue(*(Prefix + TEXT(".HeadCm")), FVector::Dist(Head.PositionAfter, Head.PositionBefore));
			}
		}
	}
}

void FNetPhysScenarioPawnActionSpec::RunJump(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, EJump Jump, bool bObserverAlone)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bCommand = Jump == EJump::Command;
	FNetPhysPawnParams Params = PawnStand::MakePawnParams(Model, FVector(0.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient);
	Params.Actions.bEnabled = !bCommand;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (bCommand)
	{
		/** What carries the command exists on every machine before the command is sent. */
		Host.PrepareBodyCommands();
	}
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
	FNetPhysStateRow RestRow;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, RestRow);

	Scenario.BeginPhase(TEXT("jump"));
	int32 JumpFrame = StartFrame + NumFramesAhead;
	int32 CommandIndex = INDEX_NONE;
	if (Jump == EJump::ActionAhead)
	{
		Host.EnqueuePawnAction(Pawn, FNetPhysFixture::ServerWorldIndex, ActRows::AtFrame(ActRows::MakeRequest(ActRows::EStyle::Authority, JumpTag, 1.0f, ActionKick), JumpFrame));
	}
	else if (Jump == EJump::ActionPredicted)
	{
		JumpFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 2;
		const FNetPhysActionRequest Request = ActRows::MakeRequest(ActRows::EStyle::Predicted, JumpTag, 1.0f, ActionKick);
		Host.EnqueuePawnAction(Pawn, OwnerWorld, ActRows::AtFrame(Request, JumpFrame));
		Host.EnqueuePawnAction(Pawn, FNetPhysFixture::ServerWorldIndex, ActRows::ProducedBySimulation(Request, JumpFrame));
	}
	else
	{
		FNetPhysBodyCommand Command;
		Command.ServerFrame = JumpFrame;
		Command.VelocityChange = FVector(0.0, 0.0, CommandJumpSpeed);
		CommandIndex = Host.SendBodyCommand(Pawn, Command);
	}
	PawnStand::Tick(Scenario, Trace, Fixture, 60);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, 90);
	Scenario.EndPhase();

	/** The jump as the bodies show it: the steps that raised the pawn's speed by half the jump or more, before a jump off the floor can have landed. */
	const FVector JumpAxis = bCommand ? FVector::UpVector : FVector::ForwardVector;
	const double JumpChange = 0.5 * (bCommand ? CommandJumpSpeed : static_cast<double>(ActionKick));
	const int32 LastJumpFrame = JumpFrame + 20;
	const FJumpSteps ServerSteps = FindJumpSteps(FNetPhysFixture::ServerWorldIndex, Pawn, JumpAxis, JumpChange, StartFrame, LastJumpFrame);
	const FJumpSteps OwnerSteps = FindJumpSteps(OwnerWorld, Pawn, JumpAxis, JumpChange, StartFrame, LastJumpFrame);
	const FJumpSteps ObserverSteps = FindJumpSteps(ObserverWorld, Pawn, JumpAxis, JumpChange, StartFrame, LastJumpFrame);
	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	double ServerReachCm = 0.0;
	for (int32 ServerFrame = StartFrame; ServerFrame <= LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			ServerReachCm = FMath::Max(ServerReachCm, FVector::DotProduct(Row.Position - RestRow.Position, JumpAxis));
		}
	}
	LogValue(TEXT("JumpFrame"), JumpFrame - StartFrame);
	LogValue(TEXT("ServerJumpSteps"), ServerSteps.Num);
	LogValue(TEXT("OwnerJumpSteps"), OwnerSteps.Num);
	LogValue(TEXT("ObserverJumpSteps"), ObserverSteps.Num);
	LogValue(TEXT("ServerJumpStepFrame"), ServerSteps.FirstServerFrame - StartFrame);
	LogValue(TEXT("OwnerJumpStepFrame"), OwnerSteps.FirstServerFrame - StartFrame);
	LogValue(TEXT("ObserverJumpStepFrame"), ObserverSteps.FirstServerFrame - StartFrame);
	LogValue(TEXT("ServerJumpReachCm"), ServerReachCm);
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), ServerSteps.Num == 1 && ServerReachCm > 80.0 && ServerReachCm < 150.0,
		FString::Printf(TEXT("on the server the pawn jumped on %d steps, the first on script frame %d, and got %.1f cm far (one jump of 80 to 150 cm expected)"), ServerSteps.Num, ServerSteps.FirstServerFrame - StartFrame, ServerReachCm)))
	{
		return;
	}
	if (bObserverAlone)
	{
		Check(*PawnStand::MakeId(CaseId, TEXT("1")), ObserverSteps.Num == 1 && ObserverSteps.FirstServerFrame == ServerSteps.FirstServerFrame,
			FString::Printf(TEXT("the pawn jumped on %d steps on the observer, the first on script frame %d; the server's one jump is on frame %d (the same server frame expected)"), ObserverSteps.Num, ObserverSteps.FirstServerFrame - StartFrame, ServerSteps.FirstServerFrame - StartFrame));
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	/** The frame of the observer's jump is another case's when the owner predicts the jump: an observer hears of it after it simulated the frame. */
	const bool bObserverOnFrame = Jump == EJump::ActionPredicted || ObserverSteps.FirstServerFrame == ServerSteps.FirstServerFrame;
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), OwnerSteps.Num == 1 && ObserverSteps.Num == 1 && OwnerSteps.FirstServerFrame == ServerSteps.FirstServerFrame && bObserverOnFrame,
		FString::Printf(TEXT("the pawn jumped on %d steps on the owner and %d on the observer, the first on script frames %d and %d; the server's one jump is on frame %d (one jump on each, on the server's frame, expected%s)"),
			OwnerSteps.Num, ObserverSteps.Num, OwnerSteps.FirstServerFrame - StartFrame, ObserverSteps.FirstServerFrame - StartFrame, ServerSteps.FirstServerFrame - StartFrame, Jump == EJump::ActionPredicted ? TEXT("; the observer's frame is judged by SC-PWN-04d") : TEXT("")));

	/** The jump as the game code ran it: the applies of the action, or the runs of the command, per machine. */
	int32 NumForward[3] = { 0, 0, 0 };
	int32 NumOffFrame[3] = { 0, 0, 0 };
	int32 NumAll[3] = { 0, 0, 0 };
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		if (bCommand)
		{
			const TArray<FNetPhysBodyCommandRun> Runs = Host.GetBodyCommandRuns(WorldIndex);
			for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
			{
				if (Runs[RunIndex].CommandIndex == CommandIndex)
				{
					++NumAll[WorldIndex];
					NumForward[WorldIndex] += Runs[RunIndex].bIsResim ? 0 : 1;
					NumOffFrame[WorldIndex] += Runs[RunIndex].ServerFrame == JumpFrame ? 0 : 1;
				}
			}
		}
		else
		{
			const FNetPhysPawnActionLog ActionLog = Host.GetPawnActionLog(Pawn, WorldIndex);
			for (int32 RowIndex = 0; RowIndex < ActionLog.Applied.Num(); ++RowIndex)
			{
				if (ActionLog.Applied[RowIndex].Tag == JumpTag)
				{
					++NumAll[WorldIndex];
					NumForward[WorldIndex] += ActionLog.Applied[RowIndex].bIsResim ? 0 : 1;
					NumOffFrame[WorldIndex] += ActionLog.Applied[RowIndex].ServerFrame == JumpFrame ? 0 : 1;
				}
			}
		}
	}
	LogValue(TEXT("ServerForwardRuns"), NumForward[FNetPhysFixture::ServerWorldIndex]);
	LogValue(TEXT("OwnerForwardRuns"), NumForward[OwnerWorld]);
	LogValue(TEXT("ObserverForwardRuns"), NumForward[ObserverWorld]);
	LogValue(TEXT("OwnerRuns"), NumAll[OwnerWorld]);
	LogValue(TEXT("ObserverRuns"), NumAll[ObserverWorld]);
	/** An observer hears of a jump the owner predicted after it simulated the frame: its body is corrected by the server's state, so its own run of the action is not asked for. */
	const bool bObserverRanForward = Jump == EJump::ActionPredicted ? NumForward[ObserverWorld] <= 1 : NumForward[ObserverWorld] == 1;
	Check(*PawnStand::MakeId(CaseId, TEXT("2")), NumForward[FNetPhysFixture::ServerWorldIndex] == 1 && NumForward[OwnerWorld] == 1 && bObserverRanForward && NumOffFrame[FNetPhysFixture::ServerWorldIndex] + NumOffFrame[OwnerWorld] + NumOffFrame[ObserverWorld] == 0,
		FString::Printf(TEXT("the jump ran in a forward step %d times on the server, %d on the owner and %d on the observer, and on another frame than script frame %d on %d, %d and %d of all runs (once on that frame expected on each)"),
			NumForward[FNetPhysFixture::ServerWorldIndex], NumForward[OwnerWorld], NumForward[ObserverWorld], JumpFrame - StartFrame, NumOffFrame[FNetPhysFixture::ServerWorldIndex], NumOffFrame[OwnerWorld], NumOffFrame[ObserverWorld]));
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld) - OwnerResimsBefore);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("3"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		RecorderHash.Add(NumForward[WorldIndex]);
		RecorderHash.Add(NumAll[WorldIndex]);
	}
}

int32 FNetPhysScenarioPawnActionSpec::CountCorrections(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 FirstHead, double DistanceCm) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumHeads = Recorder.NumResimHeads(WorldIndex);
	int32 NumCorrections = 0;
	for (int32 HeadIndex = FirstHead; HeadIndex < NumHeads; ++HeadIndex)
	{
		const FNetPhysResimHeadRow Head = Recorder.GetResimHead(WorldIndex, HeadIndex);
		NumCorrections += (Head.BodyIndex == Pawn.Index && FVector::Dist(Head.PositionAfter, Head.PositionBefore) > DistanceCm) ? 1 : 0;
	}
	return NumCorrections;
}

void FNetPhysScenarioPawnActionSpec::RunRespawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, ERespawn Respawn, ERespawnJudge Judge)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bNotify = Respawn == ERespawn::Notify;
	FNetPhysPawnParams Params = PawnStand::MakePawnParams(Model, FVector(-500.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient);
	Params.Actions.bEnabled = !bNotify;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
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
	const int32 TracedPawn = Trace.Track(Pawn);
	Trace.Sample(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	/** 8 m to the side of the line the pawn drives along, at its resting height. */
	const FVector RespawnLocation(-500.0, 800.0, PawnStand::RestZ);

	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(HoldInput, 0.0));
	PawnStand::Tick(Scenario, Trace, Fixture, 45);
	Scenario.BeginPhase(TEXT("respawn"));
	const int32 OrderFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 OwnerResimsAtOrder = Recorder.NumResims(OwnerWorld);
	const int32 OwnerHeadsAtOrder = Recorder.NumResimHeads(OwnerWorld);
	const int32 ObserverResimsAtOrder = Recorder.NumResims(ObserverWorld);
	const int32 ObserverHeadsAtOrder = Recorder.NumResimHeads(ObserverWorld);
	if (bNotify)
	{
		Host.RespawnBodyByNotify(Pawn, RespawnLocation);
	}
	else
	{
		FNetPhysActionRequest Request = ActRows::MakeRequest(ActRows::EStyle::Authority, JumpTag);
		Request.Type = ENetPhysActionType::Respawn;
		Request.RespawnLocation = RespawnLocation;
		Host.EnqueuePawnAction(Pawn, FNetPhysFixture::ServerWorldIndex, Respawn == ERespawn::ActionAhead ? ActRows::AtFrame(Request, OrderFrame + NumFramesAhead) : Request);
	}
	PawnStand::Tick(Scenario, Trace, Fixture, 45);
	const int32 OwnerResimsAfterRespawn = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsAfterRespawn = Recorder.NumResims(ObserverWorld);
	Scenario.BeginPhase(TEXT("after"));
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, 90);
	Scenario.EndPhase();

	/** The respawn on the server: one step ends more than 4 m from where it began, at the respawn place, with the velocity gone. */
	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	int32 NumServerTeleports = 0;
	int32 ServerTeleportFrame = INDEX_NONE;
	double LandingCm = -1.0;
	double LandingSpeed = -1.0;
	for (int32 ServerFrame = StartFrame; ServerFrame < LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ServerFrame, ENetPhysPass::Last, Row) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ServerFrame + 1, ENetPhysPass::Last, NextRow)
			&& FVector::Dist(Row.Position, NextRow.Position) > 400.0)
		{
			++NumServerTeleports;
			ServerTeleportFrame = ServerFrame;
			LandingCm = FVector::Dist(NextRow.Position, RespawnLocation);
			LandingSpeed = NextRow.LinearVelocity.Size();
		}
	}
	LogValue(TEXT("ServerTeleports"), NumServerTeleports);
	LogValue(TEXT("ServerTeleportFrame"), ServerTeleportFrame - OrderFrame);
	LogValue(TEXT("ServerLandingCm"), LandingCm);
	LogValue(TEXT("ServerLandingSpeed"), LandingSpeed);
	const int32 NumNotifies[3] = { bNotify ? Host.GetNumRespawnsByNotify(FNetPhysFixture::ServerWorldIndex) : 1, bNotify ? Host.GetNumRespawnsByNotify(OwnerWorld) : 1, bNotify ? Host.GetNumRespawnsByNotify(ObserverWorld) : 1 };
	const bool bScript = NumServerTeleports == 1 && LandingCm >= 0.0 && LandingCm <= 20.0 && LandingSpeed <= 100.0 && NumNotifies[0] == 1 && NumNotifies[1] == 1 && NumNotifies[2] == 1;
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bScript, FString::Printf(TEXT("on the server the pawn was teleported %d times, the last %d frames after the order, to %.1f cm from the respawn place with %.1f cm/s left; the order was carried out %d, %d and %d times on server, owner and observer (one teleport to the place with the velocity reset, carried out once on each, expected)"),
		NumServerTeleports, ServerTeleportFrame - OrderFrame, LandingCm, LandingSpeed, NumNotifies[0], NumNotifies[1], NumNotifies[2])))
	{
		return;
	}

	/** One teleport: every game thread draws the pawn 150 cm or more from where it drew it a frame before exactly once. */
	const int32 NumServerJumps = Trace.CountJumps(FNetPhysFixture::ServerWorldIndex, TracedPawn, 0, Trace.Num(), DrawnJumpCm);
	const int32 NumOwnerJumps = Trace.CountJumps(OwnerWorld, TracedPawn, 0, Trace.Num(), DrawnJumpCm);
	const int32 NumObserverJumps = Trace.CountJumps(ObserverWorld, TracedPawn, 0, Trace.Num(), DrawnJumpCm);
	double LargestDrawnStepsCm[3][2] = { { 0.0, 0.0 }, { 0.0, 0.0 }, { 0.0, 0.0 } };
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Trace.MeasureLargestSteps(WorldIndex, TracedPawn, LargestDrawnStepsCm[WorldIndex][0], LargestDrawnStepsCm[WorldIndex][1]);
	}
	LogValue(TEXT("ServerDrawnJumps"), NumServerJumps);
	LogValue(TEXT("OwnerDrawnJumps"), NumOwnerJumps);
	LogValue(TEXT("ObserverDrawnJumps"), NumObserverJumps);
	LogValue(TEXT("ServerLargestDrawnStepCm"), LargestDrawnStepsCm[FNetPhysFixture::ServerWorldIndex][0]);
	LogValue(TEXT("ServerSecondDrawnStepCm"), LargestDrawnStepsCm[FNetPhysFixture::ServerWorldIndex][1]);
	LogValue(TEXT("OwnerLargestDrawnStepCm"), LargestDrawnStepsCm[OwnerWorld][0]);
	LogValue(TEXT("OwnerSecondDrawnStepCm"), LargestDrawnStepsCm[OwnerWorld][1]);
	LogValue(TEXT("ObserverLargestDrawnStepCm"), LargestDrawnStepsCm[ObserverWorld][0]);
	LogValue(TEXT("ObserverSecondDrawnStepCm"), LargestDrawnStepsCm[ObserverWorld][1]);
	LogResims(TEXT("Owner"), OwnerWorld, Pawn, OwnerResimsAtOrder, OwnerHeadsAtOrder, OrderFrame);
	LogResims(TEXT("Observer"), ObserverWorld, Pawn, ObserverResimsAtOrder, ObserverHeadsAtOrder, OrderFrame);
	/** For an action scheduled ahead the count is another case's: SC-PWN-10d. */
	if (Judge == ERespawnJudge::DrawnAlone || (Judge == ERespawnJudge::Scene && Respawn != ERespawn::ActionAhead))
	{
		Check(*PawnStand::MakeId(CaseId, TEXT("1")), NumServerJumps == 1 && NumOwnerJumps == 1 && NumObserverJumps == 1,
			FString::Printf(TEXT("the pawn was drawn %.0f cm or more from where it was a frame before %d times on the server, %d on the owner and %d on the observer; the two largest steps drawn are %.1f and %.1f cm on the server, %.1f and %.1f cm on the owner, %.1f and %.1f cm on the observer (one teleport expected on each)"),
				DrawnJumpCm, NumServerJumps, NumOwnerJumps, NumObserverJumps, LargestDrawnStepsCm[0][0], LargestDrawnStepsCm[0][1], LargestDrawnStepsCm[1][0], LargestDrawnStepsCm[1][1], LargestDrawnStepsCm[2][0], LargestDrawnStepsCm[2][1]));
	}
	if (Judge == ERespawnJudge::DrawnAlone)
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}

	/** No fight with prediction: the owner is corrected for the respawn at most once, not at all when it applied the respawn itself on its frame, and from a second and a half after the order, with the direction still held, its prediction stands. */
	const int32 NumOwnerResimsAfter = Recorder.NumResims(OwnerWorld) - OwnerResimsAfterRespawn;
	const int32 NumObserverResimsAfter = Recorder.NumResims(ObserverWorld) - ObserverResimsAfterRespawn;
	const int32 NumOwnerCorrections = CountCorrections(OwnerWorld, Pawn, OwnerHeadsAtOrder, RestRule::ThresholdCm);
	const int32 MaxOwnerCorrections = Respawn == ERespawn::ActionAhead ? 0 : 1;
	LogValue(TEXT("OwnerCorrectionsFromOrder"), NumOwnerCorrections);
	const double OwnerHeadCm = FMath::Max3(Scenario.GetMeasure(TEXT("after"), TEXT("Pawn"), PawnStand::OwnerClient, ENetPhysScenarioMeasure::HeadCorrection),
		Scenario.GetMeasure(TEXT("release"), TEXT("Pawn"), PawnStand::OwnerClient, ENetPhysScenarioMeasure::HeadCorrection), Scenario.GetMeasure(TEXT("tail"), TEXT("Pawn"), PawnStand::OwnerClient, ENetPhysScenarioMeasure::HeadCorrection));
	LogValue(TEXT("OwnerResimsAfterRespawn"), NumOwnerResimsAfter);
	LogValue(TEXT("ObserverResimsAfterRespawn"), NumObserverResimsAfter);
	LogValue(TEXT("OwnerHeadCorrectionAfterRespawnCm"), OwnerHeadCm);
	/** For a respawn the client carries out on a notify the check is another case's: SC-PWN-10e. */
	if (Judge == ERespawnJudge::FightAlone || Respawn != ERespawn::Notify)
	{
		Check(*PawnStand::MakeId(CaseId, TEXT("2")), NumOwnerCorrections <= MaxOwnerCorrections && NumOwnerResimsAfter == 0,
			FString::Printf(TEXT("from the respawn order on %d resimulations moved the owner's pawn more than %.0f cm (at most %d expected), and the owner resimulated %d times from 45 frames after the order to the end, moving the pawn up to %.1f cm (none expected: its prediction is not fought)"),
				NumOwnerCorrections, RestRule::ThresholdCm, MaxOwnerCorrections, NumOwnerResimsAfter, OwnerHeadCm));
	}
	if (Judge == ERespawnJudge::FightAlone)
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("3"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
