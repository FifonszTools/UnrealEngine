// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Engine/EngineTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysScenarioPawnStand.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Pawn with two pawns: one per client colliding head-on, and a pawn the server drives beside a player's. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnMultiSpec, "Scenario.Pawn", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunHeadOn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	/** bJudgeSmoothness: the case holds what the clients draw of the bot against what the server draws, and nothing else; without it the case judges convergence and the ceilings. */
	void RunBot(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeSmoothness);
	/** The move the server writes for its pawn on one engine frame of the script: a swing forth and back over three seconds, as a bot that steers does. */
	static float GetBotMove(int32 ScriptFrame);

	static constexpr double HoldInput = 0.5;
	static constexpr int32 NumPressFrames = 30;
	static constexpr int32 NumSteadyFrames = 60;
	static constexpr int32 NumReleaseFrames = 30;
	static constexpr int32 NumTailFrames = 90;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnMultiSpec)

void FNetPhysScenarioPawnMultiSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysScenarioPawnMultiSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString HeadOnId = PawnStand::MakeCaseId(TEXT("SC-PWN-11"), Model);
	Case(PawnStand::MakeCaseName(HeadOnId, TEXT("Two pawns of two clients colliding head-on"), Model), [this, Context, HeadOnId, Model]()
	{
		RunHeadOn(Context, HeadOnId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString HeadOnRestId = PawnStand::MakeCaseId(TEXT("SC-PWN-11"), Model) + TEXT("r");
	if (RestRule::HasRestCaseOfItsOwn(HeadOnId))
	{
		Case(PawnStand::MakeCaseName(HeadOnRestId, TEXT("Two pawns of two clients colliding head-on, each pawn rests where the server has it"), Model), [this, Context, HeadOnRestId, Model]()
		{
			RunHeadOn(Context, HeadOnRestId, Model);
		}, ENetPhysHostCapability::Pawn);
	}

	const FString BotId = PawnStand::MakeCaseId(TEXT("SC-PWN-12"), Model);
	Case(PawnStand::MakeCaseName(BotId, TEXT("Server-controlled pawn beside a player pawn"), Model), [this, Context, BotId, Model]()
	{
		RunBot(Context, BotId, Model, /*bJudgeSmoothness*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString SmoothBotId = PawnStand::MakeCaseId(TEXT("SC-PWN-12b"), Model);
	Case(PawnStand::MakeCaseName(SmoothBotId, TEXT("Proxy motion of a server-controlled pawn is smooth on both clients"), Model), [this, Context, SmoothBotId, Model]()
	{
		RunBot(Context, SmoothBotId, Model, /*bJudgeSmoothness*/ true);
	}, ENetPhysHostCapability::Pawn);
}

void FNetPhysScenarioPawnMultiSpec::RunHeadOn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** 7 m between the faces: each pawn has driven a second and a half when they meet. */
	const FNetPhysBodyId PawnA = Host.SpawnPawn(PawnStand::MakePawnParams(Model, FVector(-400.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient));
	const FNetPhysBodyId PawnB = Host.SpawnPawn(PawnStand::MakePawnParams(Model, FVector(400.0, 0.0, PawnStand::RestZ), PawnStand::ObserverClient));
	const FNetPhysBodyId Pawns[] = { PawnA, PawnB };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 WorldA = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 WorldB = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(PawnA, TEXT("PawnA"));
	Scenario.Track(PawnB, TEXT("PawnB"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(PawnA);
	Trace.Track(PawnB);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 ResimsBeforeA = Recorder.NumResims(WorldA);
	const int32 ResimsBeforeB = Recorder.NumResims(WorldB);
	FNetPhysStateRow RestRowA;
	FNetPhysStateRow RestRowB;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, PawnA, RestRowA);
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, PawnB, RestRowB);

	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(PawnA, FVector2D(HoldInput, 0.0));
	Host.SetPawnMoveInput(PawnB, FVector2D(-HoldInput, 0.0));
	PawnStand::Tick(Scenario, Trace, Fixture, NumPressFrames);
	Scenario.BeginPhase(TEXT("steady"));
	PawnStand::Tick(Scenario, Trace, Fixture, NumSteadyFrames);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(PawnA, FVector2D::ZeroVector);
	Host.SetPawnMoveInput(PawnB, FVector2D::ZeroVector);
	PawnStand::Tick(Scenario, Trace, Fixture, NumReleaseFrames);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, NumTailFrames);
	Scenario.EndPhase();

	/** The collision on the server: the first step that took 100 cm/s off the first pawn's speed towards the second. */
	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, PawnA.Index);
	const int32 ServerHitFrame = PawnStand::FindVelocityChangeFrame(Recorder, FNetPhysFixture::ServerWorldIndex, PawnA, ENetPhysPass::Last, FVector::ForwardVector, -100.0, StartFrame, LastFrame);
	FNetPhysStateRow HitRowA;
	FNetPhysStateRow HitRowB;
	const bool bHasHitRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, PawnA.Index, ServerHitFrame + 1, ENetPhysPass::Last, HitRowA) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, PawnB.Index, ServerHitFrame + 1, ENetPhysPass::Last, HitRowB);
	const double HitGapCm = HitRowB.Position.X - HitRowA.Position.X;
	LogValue(TEXT("ServerHitFrame"), ServerHitFrame - StartFrame);
	LogValue(TEXT("ServerHitGapCm"), HitGapCm);
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), ServerHitFrame != INDEX_NONE && bHasHitRows && HitGapCm < 110.0, FString::Printf(TEXT("on the server the two pawns collided on script frame %d with their centres %.1f cm apart (a collision with the centres about 100 cm apart expected)"), ServerHitFrame - StartFrame, HitGapCm)))
	{
		return;
	}

	/** Each client predicts its own pawn: its first simulation moves the pawn on the frame the server does, and it holds the other pawn as a simulated proxy. */
	const int32 ServerMoveA = PawnStand::FindFirstMoveFrame(Recorder, FNetPhysFixture::ServerWorldIndex, PawnA, ENetPhysPass::Last, RestRowA.Position, 1.0, StartFrame, LastFrame);
	const int32 ServerMoveB = PawnStand::FindFirstMoveFrame(Recorder, FNetPhysFixture::ServerWorldIndex, PawnB, ENetPhysPass::Last, RestRowB.Position, 1.0, StartFrame, LastFrame);
	const int32 OwnMoveA = PawnStand::FindFirstMoveFrame(Recorder, WorldA, PawnA, ENetPhysPass::First, RestRowA.Position, 1.0, StartFrame, LastFrame);
	const int32 OwnMoveB = PawnStand::FindFirstMoveFrame(Recorder, WorldB, PawnB, ENetPhysPass::First, RestRowB.Position, 1.0, StartFrame, LastFrame);
	const ENetRole RoleOfAOnA = Host.GetPawnStatus(PawnA, WorldA).LocalRole;
	const ENetRole RoleOfBOnA = Host.GetPawnStatus(PawnB, WorldA).LocalRole;
	const ENetRole RoleOfAOnB = Host.GetPawnStatus(PawnA, WorldB).LocalRole;
	const ENetRole RoleOfBOnB = Host.GetPawnStatus(PawnB, WorldB).LocalRole;
	LogValue(TEXT("FirstPawnMoveFrameServer"), ServerMoveA - StartFrame);
	LogValue(TEXT("FirstPawnMoveFrameOwn"), OwnMoveA - StartFrame);
	LogValue(TEXT("SecondPawnMoveFrameServer"), ServerMoveB - StartFrame);
	LogValue(TEXT("SecondPawnMoveFrameOwn"), OwnMoveB - StartFrame);
	const bool bPredictsItself = ServerMoveA != INDEX_NONE && ServerMoveB != INDEX_NONE && OwnMoveA != INDEX_NONE && OwnMoveB != INDEX_NONE && FMath::Abs(OwnMoveA - ServerMoveA) <= 1 && FMath::Abs(OwnMoveB - ServerMoveB) <= 1;
	const bool bRoles = RoleOfAOnA == ROLE_AutonomousProxy && RoleOfBOnA == ROLE_SimulatedProxy && RoleOfAOnB == ROLE_SimulatedProxy && RoleOfBOnB == ROLE_AutonomousProxy;
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), bPredictsItself && bRoles,
		FString::Printf(TEXT("the first pawn started in its client's first simulation of script frame %d (server: %d) and the second in its client's of frame %d (server: %d), at most one frame apart expected; local roles of first and second pawn on the first client %d and %d, on the second %d and %d (autonomous 2 for its own, simulated 1 for the other expected)"),
			OwnMoveA - StartFrame, ServerMoveA - StartFrame, OwnMoveB - StartFrame, ServerMoveB - StartFrame, static_cast<int32>(RoleOfAOnA), static_cast<int32>(RoleOfBOnA), static_cast<int32>(RoleOfAOnB), static_cast<int32>(RoleOfBOnB)));
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("2"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}

	/** Reported: the resimulation rate of each client over the seven seconds of the script. */
	const double ScriptSeconds = static_cast<double>(NumPressFrames + NumSteadyFrames + NumReleaseFrames + NumTailFrames) * static_cast<double>(Fixture.GetStepSeconds());
	const int32 NumResimsA = Recorder.NumResims(WorldA) - ResimsBeforeA;
	const int32 NumResimsB = Recorder.NumResims(WorldB) - ResimsBeforeB;
	LogValue(TEXT("FirstClientResims"), NumResimsA);
	LogValue(TEXT("SecondClientResims"), NumResimsB);
	LogValue(TEXT("FirstClientResimsPerSecond"), static_cast<double>(NumResimsA) / ScriptSeconds);
	LogValue(TEXT("SecondClientResimsPerSecond"), static_cast<double>(NumResimsB) / ScriptSeconds);
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

float FNetPhysScenarioPawnMultiSpec::GetBotMove(int32 ScriptFrame)
{
	return ScriptFrame < NumPressFrames + NumSteadyFrames ? 0.6f * FMath::Sin(2.0f * UE_PI * static_cast<float>(ScriptFrame) / static_cast<float>(NumPressFrames + NumSteadyFrames)) : 0.0f;
}

void FNetPhysScenarioPawnMultiSpec::RunBot(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bJudgeSmoothness)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Player = Host.SpawnPawn(PawnStand::MakePawnParams(Model, FVector(-500.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient));
	/** Nobody possesses the bot: its network physics component relays the inputs the server writes. */
	FNetPhysPawnParams BotParams = PawnStand::MakePawnParams(Model, FVector(-500.0, 300.0, PawnStand::RestZ), INDEX_NONE);
	BotParams.bServerRelaysLocalInputs = true;
	const FNetPhysBodyId Bot = Host.SpawnPawn(BotParams);
	const FNetPhysBodyId Pawns[] = { Player };
	if (!Check(TEXT("Setup.Bot"), Bot.IsValid(), TEXT("the host spawned the pawn the server controls")) || !PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}
	const FNetPhysPawnStatus BotStatus = Host.GetPawnStatus(Bot, FNetPhysFixture::ServerWorldIndex);
	if (!Check(TEXT("Setup.Relay"), BotStatus.bIsRelayingLocalInputs && BotStatus.bIsLocallyControlled, TEXT("on the server the bot's network physics component relays local inputs and counts as locally controlled")))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Player, TEXT("Player"));
	Scenario.Track(Bot, TEXT("Bot"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Player);
	const int32 TracedBot = Trace.Track(Bot);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 OwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	FNetPhysStateRow BotRestRow;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Bot, BotRestRow);

	/** The phases and the samples of the trace each one covers; the server writes the bot's input before every frame. */
	static const TCHAR* const PhaseNames[] = { TEXT("press"), TEXT("steady"), TEXT("release"), TEXT("tail") };
	static const int32 PhaseFrames[] = { NumPressFrames, NumSteadyFrames, NumReleaseFrames, NumTailFrames };
	int32 PhaseFirstSamples[5] = { 0, 0, 0, 0, 0 };
	int32 ScriptFrame = 0;
	for (int32 PhaseIndex = 0; PhaseIndex < 4; ++PhaseIndex)
	{
		Scenario.BeginPhase(PhaseNames[PhaseIndex]);
		PhaseFirstSamples[PhaseIndex] = Trace.Num();
		Host.SetPawnMoveInput(Player, PhaseIndex < 2 ? FVector2D(HoldInput, 0.0) : FVector2D::ZeroVector);
		for (int32 FrameIndex = 0; FrameIndex < PhaseFrames[PhaseIndex]; ++FrameIndex)
		{
			Host.SetPawnMoveInputInWorld(Bot, FNetPhysFixture::ServerWorldIndex, FVector2D(GetBotMove(ScriptFrame), 0.0));
			PawnStand::Tick(Scenario, Trace, Fixture, 1);
			++ScriptFrame;
		}
	}
	PhaseFirstSamples[4] = Trace.Num();
	Scenario.EndPhase();

	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Bot.Index);
	double BotTravelCm = 0.0;
	for (int32 ServerFrame = StartFrame; ServerFrame <= LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow BotRow;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Bot.Index, ServerFrame, ENetPhysPass::Last, BotRow))
		{
			BotTravelCm = FMath::Max(BotTravelCm, FVector::Dist2D(BotRow.Position, BotRestRow.Position));
		}
	}
	LogValue(TEXT("ServerBotTravelCm"), BotTravelCm);
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), BotTravelCm > 100.0, FString::Printf(TEXT("on the server the bot got %.1f cm from where it rested (more than 100 cm expected)"), BotTravelCm)))
	{
		return;
	}

	/** Smooth: a client draws the bot with a speed that varies from frame to frame no more than 1.5 times what the server's own drawing of it varies, plus 5 cm/s. */
	bool bSmooth = true;
	FString SmoothText;
	const double FrameSeconds = static_cast<double>(Fixture.GetFrameSeconds(FNetPhysFixture::ServerWorldIndex));
	for (int32 PhaseIndex = 0; PhaseIndex < 4; ++PhaseIndex)
	{
		const double ServerSpread = Trace.MeasureSpeedSpread(FNetPhysFixture::ServerWorldIndex, TracedBot, PhaseFirstSamples[PhaseIndex], PhaseFirstSamples[PhaseIndex + 1], FrameSeconds);
		const double OwnerSpread = Scenario.GetMeasure(PhaseNames[PhaseIndex], TEXT("Bot"), PawnStand::OwnerClient, ENetPhysScenarioMeasure::DrawnSpeedSpread);
		const double ObserverSpread = Scenario.GetMeasure(PhaseNames[PhaseIndex], TEXT("Bot"), PawnStand::ObserverClient, ENetPhysScenarioMeasure::DrawnSpeedSpread);
		const double MaxSpread = 1.5 * ServerSpread + 5.0;
		bSmooth &= ServerSpread >= 0.0 && OwnerSpread >= 0.0 && ObserverSpread >= 0.0 && OwnerSpread <= MaxSpread && ObserverSpread <= MaxSpread;
		SmoothText += FString::Printf(TEXT(" %s %.1f / %.1f / %.1f;"), PhaseNames[PhaseIndex], ServerSpread, OwnerSpread, ObserverSpread);
		LogValue(*FString::Printf(TEXT("ServerBotSpeedSpread.%s"), PhaseNames[PhaseIndex]), ServerSpread);
		LogValue(*FString::Printf(TEXT("OwnerBotSpeedSpread.%s"), PhaseNames[PhaseIndex]), OwnerSpread);
		LogValue(*FString::Printf(TEXT("ObserverBotSpeedSpread.%s"), PhaseNames[PhaseIndex]), ObserverSpread);
	}
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld) - OwnerResimsBefore);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld) - ObserverResimsBefore);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	if (bJudgeSmoothness)
	{
		Check(*PawnStand::MakeId(CaseId, TEXT("1")), bSmooth, FString::Printf(TEXT("spread of the speed the bot is drawn with, in cm/s, on server / first client / second client per phase:%s (on each client at most 1.5 times the server's plus 5 cm/s expected)"), *SmoothText));
		return;
	}
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("1"))))
	{
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
