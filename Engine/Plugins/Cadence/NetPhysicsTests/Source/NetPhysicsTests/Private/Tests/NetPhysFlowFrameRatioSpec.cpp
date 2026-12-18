// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysTestFrames.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSafeTypes.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"
#include "Physics/NetworkPhysicsComponent.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, set-up and frames: a client that steps its physics once per several server steps, beside a server and clients that do not. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** FRT-01's scene on one fixture: a resting body every world has and a body the server alone has, thrown by a script. Fills OutThrownRows with the server's rows of the thrown body from the script's first frame on; false when the fixture could not run it. */
	bool RunSelfTestScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 OwnerRatio, bool bJudge, bool bLeaveRatioAfterTick, TArray<UE::NetPhysics::Tests::FNetPhysStateRow>& OutThrownRows);
	/** FRT-01 with the fixture as it is; its control leaves the ratio of the world that ticked last in place. */
	void RunSelfTest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bLeaveRatioAfterTick);
	void RunConnect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 Phase);
	void RunProcessWideRatio(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-07b: a force stamped with one of its own frames, on a server whose process reads a ratio of 2. */
	void RunProcessWideRatioForce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunRatioAboveMaximum();

	static constexpr int32 SelfTestScriptFrames = 100;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioSpec)

void FNetPhysFlowFrameRatioSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-01 A fixture with the owner at ratio 2 beside a server and an observer at 1"), [this, Context]()
		{
			RunSelfTest(Context, /*bLeaveRatioAfterTick*/ false);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("FRT-01"), { TEXT("FRT-01.1"), TEXT("FRT-01.2"), TEXT("FRT-01.4"), TEXT("FRT-01.5") }, [this, Context]()
		{
			RunSelfTest(Context, /*bLeaveRatioAfterTick*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-07b A process-wide ratio of 2 halves a timestamped force on the server"), [this, Context]()
		{
			RunProcessWideRatioForce(Context);
		}, ENetPhysHostCapability::Body);
	});

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-02a Connect at ratio 2, ticking on the even engine frames"), [this, Context]()
		{
			RunConnect(Context, TEXT("FRT-02a"), 2, 0);
		});

		Case(TEXT("FRT-02b Connect at ratio 2, ticking on the odd engine frames"), [this, Context]()
		{
			RunConnect(Context, TEXT("FRT-02b"), 2, 1);
		});

		Case(TEXT("FRT-02c Connect at ratio 3"), [this, Context]()
		{
			RunConnect(Context, TEXT("FRT-02c"), 3, 2);
		});

		Case(TEXT("FRT-02d Connect at ratio 4"), [this, Context]()
		{
			RunConnect(Context, TEXT("FRT-02d"), 4, 1);
		});

		Case(TEXT("FRT-07 A process-wide ratio of 2 converts the frames of a server world"), [this, Context]()
		{
			RunProcessWideRatio(Context);
		});

		Case(TEXT("FRT-09 A ratio above the maximum is clamped and the settings scope puts the ratio back"), [this]()
		{
			RunRatioAboveMaximum();
		});
	});
}

bool FNetPhysFlowFrameRatioSpec::RunSelfTestScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 OwnerRatio, bool bJudge, bool bLeaveRatioAfterTick, TArray<UE::NetPhysics::Tests::FNetPhysStateRow>& OutThrownRows)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), OwnerRatio, 1))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams RestingParams;
	RestingParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId RestingBody = Host.SpawnBody(RestingParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const int32 SyncedRow = Fixture.GetFrames().NumGameThreadFrames(ServerWorld);
	Fixture.TickPhysicsFrames(30);

	/** The server alone has this body; it hangs until the script throws it along the floor. */
	FNetPhysBodyParams ThrownParams;
	ThrownParams.bServerOnly = true;
	ThrownParams.bEnableGravity = false;
	ThrownParams.Location = FVector(0.0, 600.0, 300.0 + Host.GetBodyHalfHeight());
	const FNetPhysBodyId ThrownBody = Host.SpawnBody(ThrownParams);
	Fixture.TickPhysicsFrames(4);

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 10;
	FNetPhysScriptedForce Throw;
	Throw.BodyIndex = ThrownBody.Index;
	Throw.Acceleration = FVector(300.0, 0.0, -980.0);
	Throw.StartServerFrame = ScriptStartFrame;
	Throw.EndServerFrame = ScriptStartFrame + 90;
	Throw.OnlyWorldIndex = ServerWorld;
	Recorder.AddScriptedForce(Throw);
	Fixture.TickPhysicsFrames(10 + SelfTestScriptFrames - 4);
	if (bLeaveRatioAfterTick)
	{
		Fixture.SetLeaveFrameRatioAfterTick(true);
	}
	Fixture.TickPhysicsFrames(4);

	for (int32 FrameIndex = 0; FrameIndex < SelfTestScriptFrames; ++FrameIndex)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(ServerWorld, ThrownBody.Index, ScriptStartFrame + FrameIndex, ENetPhysPass::Last, Row))
		{
			OutThrownRows.Add(Row);
		}
	}
	if (!bJudge)
	{
		return true;
	}

	const int32 WorldRatios[] = { 1, OwnerRatio, 1 };
	const TCHAR* WorldNames[] = { TEXT("server"), TEXT("owner"), TEXT("observer") };

	/** The game thread, as each tick of a world began and ended. */
	bool bGameThreadReadsOwnRatio = true;
	FString GameThreadText;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const FNetPhysFrameRatioReads Reads = Fixture.GetFrameRatioReads(WorldIndex);
		bGameThreadReadsOwnRatio &= Reads.NumReads > 0 && Reads.NumOtherThanWorldRatio == 0;
		GameThreadText += FString::Printf(TEXT(" [%s: %d reads, %d not %d, last %d]"), WorldNames[WorldIndex], Reads.NumReads, Reads.NumOtherThanWorldRatio, WorldRatios[WorldIndex], Reads.LastRatioRead);
	}
	Check(TEXT("FRT-01.1"), bGameThreadReadsOwnRatio, FString::Printf(TEXT("on the game thread the engine's frame ratio is the world's own as every tick of that world begins and ends:%s"), *GameThreadText));

	/** The physics thread, as each step of a world began. */
	bool bPhysicsThreadReadsOwnRatio = true;
	FString PhysicsThreadText;
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const int32 NumSteps = Frames.NumPhysicsThreadSteps(WorldIndex);
		int32 NumOtherRatio = 0;
		for (int32 StepIndex = 0; StepIndex < NumSteps; ++StepIndex)
		{
			NumOtherRatio += Frames.GetPhysicsThreadStep(WorldIndex, StepIndex).FrameRatio != WorldRatios[WorldIndex] ? 1 : 0;
		}
		bPhysicsThreadReadsOwnRatio &= NumSteps > 0 && NumOtherRatio == 0;
		PhysicsThreadText += FString::Printf(TEXT(" [%s: %d steps, %d not %d]"), WorldNames[WorldIndex], NumSteps, NumOtherRatio, WorldRatios[WorldIndex]);
	}
	Check(TEXT("FRT-01.2"), bPhysicsThreadReadsOwnRatio, FString::Printf(TEXT("on the physics thread the engine's frame ratio is the world's own as every step of that world begins:%s"), *PhysicsThreadText));

	/** The step each world's solver takes, and the server frames a slower world has rows on. */
	bool bStepsAsAsked = true;
	FString StepText;
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, RestingBody.Index);
	const int32 NumFramesJudged = 60;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const int32 Ratio = WorldRatios[WorldIndex];
		const float ExpectedStepSeconds = static_cast<float>(Ratio) * Fixture.GetStepSeconds();
		int32 NumRows = 0;
		int32 NumRowsOffStep = 0;
		int32 NumRowsOffFrame = 0;
		for (int32 ServerFrame = LastServerFrame - NumFramesJudged + 1; ServerFrame <= LastServerFrame; ++ServerFrame)
		{
			FNetPhysStateRow Row;
			if (!Recorder.FindState(WorldIndex, RestingBody.Index, ServerFrame, ENetPhysPass::First, Row))
			{
				continue;
			}
			++NumRows;
			NumRowsOffStep += FMath::IsNearlyEqual(Row.StepSeconds, ExpectedStepSeconds, 1.e-6f) ? 0 : 1;
			NumRowsOffFrame += Fixture.LocalToServerFrame(WorldIndex, Row.LocalFrame) != ServerFrame ? 1 : 0;
		}
		bStepsAsAsked &= NumRows == NumFramesJudged / Ratio && NumRowsOffStep == 0 && NumRowsOffFrame == 0;
		StepText += FString::Printf(TEXT(" [%s: %d rows, expected %d; %d not of %.5f s; %d not on the first server frame of their local frame]"), WorldNames[WorldIndex], NumRows, NumFramesJudged / Ratio, NumRowsOffStep, ExpectedStepSeconds, NumRowsOffFrame);
	}
	Check(TEXT("FRT-01.3"), bStepsAsAsked, FString::Printf(TEXT("over the last %d server frames each world steps once per ratio server frames with a step of ratio server steps:%s"), NumFramesJudged, *StepText));

	/** The rewind callback, the tick offsets, and the engine's own frame conversion against the fixture's. */
	bool bFramesAgree = true;
	FString FrameText;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const bool bHasCallback = FNetPhysFixture::HasRewindCallback(Fixture.GetWorld(WorldIndex));
		const bool bHasOffset = WorldIndex == ServerWorld || Fixture.IsTickOffsetAssigned(WorldIndex - 1);
		int32 NumGameThreadMismatches = 0;
		for (int32 Row = SyncedRow; Row < Frames.NumGameThreadFrames(WorldIndex); ++Row)
		{
			const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(WorldIndex, Row);
			NumGameThreadMismatches += (Frame.UpcomingServerFrame != Frame.NextStep * WorldRatios[WorldIndex] + Frame.TickOffset) ? 1 : 0;
		}
		int32 NumStepsCompared = 0;
		const int32 NumPhysicsThreadMismatches = Frames.CountPhysicsThreadMismatches(WorldIndex, SyncedRow, NumStepsCompared);
		bFramesAgree &= bHasCallback && bHasOffset && NumGameThreadMismatches == 0 && NumPhysicsThreadMismatches == 0 && NumStepsCompared > 0;
		FrameText += FString::Printf(TEXT(" [%s: rewind callback %d, tick offset %d, %d game thread rows and %d of %d steps off]"), WorldNames[WorldIndex], bHasCallback ? 1 : 0, bHasOffset ? 1 : 0, NumGameThreadMismatches, NumPhysicsThreadMismatches, NumStepsCompared);
	}
	Check(TEXT("FRT-01.4"), bFramesAgree, FString::Printf(TEXT("every world has its rewind callback and its tick offset, and the engine's upcoming server frame is local step times ratio plus tick offset on the game thread and on the physics thread:%s"), *FrameText));

	const int32 RatioBetweenTicks = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
	Check(TEXT("FRT-01.5"), RatioBetweenTicks == 1, FString::Printf(TEXT("between two ticks the engine's frame ratio is %d, expected 1"), RatioBetweenTicks));

	LogValue(TEXT("OwnerTickOffset"), Fixture.GetTickOffset(OwnerWorld));
	LogValue(TEXT("OwnerSteps"), Frames.NumPhysicsThreadSteps(OwnerWorld));
	LogValue(TEXT("ServerSteps"), Frames.NumPhysicsThreadSteps(ServerWorld));
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
	return true;
}

void FNetPhysFlowFrameRatioSpec::RunSelfTest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bLeaveRatioAfterTick)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysStateRow> ReferenceRows;
	if (!RunSelfTestScene(Context, 1, /*bJudge*/ false, /*bLeaveRatioAfterTick*/ false, ReferenceRows))
	{
		return;
	}
	Fixture.TearDown();

	TArray<FNetPhysStateRow> ThrownRows;
	if (!RunSelfTestScene(Context, 2, /*bJudge*/ true, bLeaveRatioAfterTick, ThrownRows))
	{
		return;
	}

	int32 NumRowsDifferent = 0;
	double TravelledCm = 0.0;
	const int32 NumRowsCompared = FMath::Min(ReferenceRows.Num(), ThrownRows.Num());
	for (int32 RowIndex = 0; RowIndex < NumRowsCompared; ++RowIndex)
	{
		const FNetPhysStateRow& Reference = ReferenceRows[RowIndex];
		const FNetPhysStateRow& Row = ThrownRows[RowIndex];
		NumRowsDifferent += (Reference.Position != Row.Position || Reference.LinearVelocity != Row.LinearVelocity || Reference.StepSeconds != Row.StepSeconds) ? 1 : 0;
		TravelledCm = FVector::Dist(ThrownRows[0].Position, Row.Position);
	}
	LogValue(TEXT("ThrownTravelledCm"), TravelledCm);
	Check(TEXT("FRT-01.6"), ReferenceRows.Num() == SelfTestScriptFrames && ThrownRows.Num() == SelfTestScriptFrames && NumRowsDifferent == 0 && TravelledCm > 100.0,
		FString::Printf(TEXT("the server's %d rows of a body it alone has, thrown %.1f cm by a script, differ on %d frames from its %d rows with every client at ratio 1; expected %d rows each and no difference"),
			ThrownRows.Num(), TravelledCm, NumRowsDifferent, ReferenceRows.Num(), SelfTestScriptFrames));
}

void FNetPhysFlowFrameRatioSpec::RunConnect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 Phase)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	Fixture.SetTickCadencePhase(OwnerWorld, Phase);
	const int32 PredictedRemainder = PredictOffsetRemainder(Fixture, Ratio, Phase);
	LogValue(TEXT("TickOffsetAssignedDuringConnect"), Fixture.WasTickOffsetAssignedDuringConnect() ? 1.0 : 0.0);

	const int32 ServerLagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const int32 ClientLagFrames = GetClientLagTicks(Fixture, Ratio) * Ratio;
	const int32 IntervalTicks = FMath::CeilToInt32(HandshakeIntervalSeconds / Fixture.GetWorldStepSeconds(OwnerWorld));
	const int32 BufferFrames = GetBufferFrames(Fixture);

	/** The owner asks after one interval of its own ticks, the question travels the owner's lag and the answer the server's, and five frames and one tick of the owner are slack. */
	const int32 MaxAssignFrames = (IntervalTicks + 1) * Ratio + ClientLagFrames + ServerLagFrames + 5;
	const bool bAssigned = Fixture.TickUntil([this]() { return Fixture.IsTickOffsetAssigned(FrameRatioRows::OwnerClient); }, MaxAssignFrames);
	LogValue(TEXT("AssignFrames"), Fixture.GetEngineFrame());
	LogValue(TEXT("MaxAssignFrames"), MaxAssignFrames);
	if (!Check(*FString::Printf(TEXT("%s.1"), Id), bAssigned, FString::Printf(TEXT("the owner's tick offset was not assigned within %d engine frames of the first fixture tick"), MaxAssignFrames)))
	{
		return;
	}

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 AssignFrame = Fixture.GetEngineFrame();
	const int32 FirstRow = Frames.NumGameThreadFrames(OwnerWorld) - 1;
	const int32 NumFramesAfterAssign = 120;
	Fixture.TickFrames(NumFramesAfterAssign);

	int32 NumGameThreadMismatches = 0;
	int32 NumOffsetChanges = 0;
	int32 MinLead = MAX_int32;
	int32 MaxLead = MIN_int32;
	float MinScale = TNumericLimits<float>::Max();
	float MaxScale = TNumericLimits<float>::Lowest();
	for (int32 Row = FirstRow; Row < Frames.NumGameThreadFrames(OwnerWorld); ++Row)
	{
		const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(OwnerWorld, Row);
		NumGameThreadMismatches += (Frame.UpcomingServerFrame != Frame.NextStep * Ratio + Frame.TickOffset) ? 1 : 0;
		NumOffsetChanges += (Row > FirstRow && Frame.TickOffset != Frames.GetGameThreadFrame(OwnerWorld, Row - 1).TickOffset) ? 1 : 0;
		const int32 ServerRow = Frames.FindGameThreadRow(ServerWorld, Frame.EngineFrame);
		if (ServerRow != INDEX_NONE)
		{
			const int32 Lead = Frame.SolverFrame * Ratio + Frame.TickOffset - Frames.GetGameThreadFrame(ServerWorld, ServerRow).SolverFrame;
			MinLead = FMath::Min(MinLead, Lead);
			MaxLead = FMath::Max(MaxLead, Lead);
		}
		MinScale = FMath::Min(MinScale, Frame.DeltaTimeScale);
		MaxScale = FMath::Max(MaxScale, Frame.DeltaTimeScale);
	}
	Check(*FString::Printf(TEXT("%s.2"), Id), NumGameThreadMismatches == 0, FString::Printf(TEXT("game thread: the engine's upcoming server frame differs from local step times %d plus tick offset on %d of %d frames"), Ratio, NumGameThreadMismatches, NumFramesAfterAssign + 1));

	int32 NumStepsCompared = 0;
	const int32 NumPhysicsThreadMismatches = Frames.CountPhysicsThreadMismatches(OwnerWorld, FirstRow, NumStepsCompared);
	LogValue(TEXT("PhysicsThreadStepsCompared"), NumStepsCompared);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumPhysicsThreadMismatches == 0 && NumStepsCompared >= NumFramesAfterAssign / Ratio / 2,
		FString::Printf(TEXT("physics thread: local frame times %d plus tick offset differs from the server frame the game thread gave the step on %d of %d steps"), Ratio, NumPhysicsThreadMismatches, NumStepsCompared));

	/** Right after a tick of the owner its lead is the owner's lag, the buffer and one step of its own; it falls by one for every server frame until the owner ticks again. */
	const int32 ExpectedMinLead = ClientLagFrames + 1 + BufferFrames;
	const int32 ExpectedMaxLead = ExpectedMinLead + Ratio - 1;
	LogValue(TEXT("LeadLagFrames"), ClientLagFrames);
	LogValue(TEXT("LeadBufferFrames"), BufferFrames);
	LogValue(TEXT("LeadMin"), MinLead);
	LogValue(TEXT("LeadMax"), MaxLead);
	Check(*FString::Printf(TEXT("%s.3"), Id), MinLead == ExpectedMinLead && MaxLead == ExpectedMaxLead,
		FString::Printf(TEXT("the owner leads the server by %d to %d server frames, expected %d (lag %d + 1 + buffer %d) to %d (ratio %d - 1 more)"), MinLead, MaxLead, ExpectedMinLead, ClientLagFrames, BufferFrames, ExpectedMaxLead, Ratio));

	const int32 TickOffset = Fixture.GetTickOffset(OwnerWorld);
	const int32 Remainder = GetOffsetRemainder(Fixture, OwnerClient);
	LogValue(TEXT("OffsetRemainder"), Remainder);
	LogValue(TEXT("OffsetChanges"), NumOffsetChanges);
	LogValue(TEXT("ScaleMin"), MinScale);
	LogValue(TEXT("ScaleMax"), MaxScale);
	Check(*FString::Printf(TEXT("%s.4"), Id), Remainder == PredictedRemainder,
		FString::Printf(TEXT("the owner's tick offset %d leaves %d modulo %d; ticking on the engine frames of phase %d it was to leave %d: the server frames that start a local frame are the ones the client's ticks select"), TickOffset, Remainder, Ratio, Phase, PredictedRemainder));

	const FNetPhysGameThreadFrame FirstOwner = Frames.GetGameThreadFrame(OwnerWorld, FirstRow);
	const int32 FirstServerRow = Frames.FindGameThreadRow(ServerWorld, FirstOwner.EngineFrame);
	const FNetPhysGameThreadFrame FirstServer = Frames.GetGameThreadFrame(ServerWorld, FMath::Max(FirstServerRow, 0));
	for (int32 Row = FirstRow; Row < Frames.NumGameThreadFrames(OwnerWorld); ++Row)
	{
		const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(OwnerWorld, Row);
		const int32 ServerRow = Frames.FindGameThreadRow(ServerWorld, Frame.EngineFrame);
		const FNetPhysGameThreadFrame Server = Frames.GetGameThreadFrame(ServerWorld, FMath::Max(ServerRow, 0));
		RecorderHash.Add(Frame.EngineFrame - AssignFrame);
		RecorderHash.Add(Frame.SolverFrame - FirstOwner.SolverFrame);
		RecorderHash.Add(Server.SolverFrame - FirstServer.SolverFrame);
		RecorderHash.Add(Frame.SolverFrame * Ratio + Frame.TickOffset - Server.SolverFrame);
		RecorderHash.Add(static_cast<double>(Frame.DeltaTimeScale));
	}
}

void FNetPhysFlowFrameRatioSpec::RunProcessWideRatio(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** A server world alone: no client asks it for anything. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.NumClients = 0;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	Fixture.TickFrames(10);
	const FNetPhysGameThreadFrame Before = FNetPhysFrameReader::ReadGameThread(Fixture.GetServerWorld(), Fixture.GetEngineFrame());

	/** The one value of the process, as a listen server or a play-in-editor session with a slower client has it. */
	Fixture.GetSettings().SetFrameRatio(2);
	Fixture.TickFrames(10);
	const FNetPhysGameThreadFrame After = FNetPhysFrameReader::ReadGameThread(Fixture.GetServerWorld(), Fixture.GetEngineFrame());
	const int32 StepsWithRatio = After.NextStep - Before.NextStep;
	LogValue(TEXT("ServerNextStep"), After.NextStep);
	LogValue(TEXT("ServerUpcomingServerFrame"), After.UpcomingServerFrame);

	/** Characterization: nothing keeps the ratio from the server's own frames; the server world answers twice its step for its upcoming server frame and goes on stepping once per frame. */
	Check(TEXT("FRT-07.1"), Before.NextStep > 0 && Before.UpcomingServerFrame == Before.NextStep && After.UpcomingServerFrame == 2 * After.NextStep && StepsWithRatio == 10,
		FString::Printf(TEXT("the server world's upcoming server frame is %d at local step %d with the process at ratio 1 (the step expected), and %d at local step %d with the process at ratio 2 (pinned: twice the step), %d steps later (10 expected)"),
			Before.UpcomingServerFrame, Before.NextStep, After.UpcomingServerFrame, After.NextStep, StepsWithRatio));

	RecorderHash.Add(After.UpcomingServerFrame - 2 * After.NextStep);
	RecorderHash.Add(StepsWithRatio);
}

void FNetPhysFlowFrameRatioSpec::RunProcessWideRatioForce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** Every world at the server's step, as a listen server or a play-in-editor session has them; the ratio is set for the whole process below. */
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.PrepareBodyCommands();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return;
	}
	/** The clients stay connected, so the server has a player controller to schedule the command with, and hear and say nothing from here on: the server world alone is judged. */
	for (int32 WorldIndex = OwnerWorld; WorldIndex <= ObserverWorld; ++WorldIndex)
	{
		Fixture.SetDropPackets(WorldIndex, true);
		Fixture.SetDropIncomingPackets(WorldIndex, true);
	}
	Fixture.GetSettings().SetFrameRatio(2);
	Fixture.TickFrames(4);

	/** The server world's own steps: the recorder stamps its rows with them, and the server schedules a stamped command on the step of that number. */
	const int32 BaseStep = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ForceStep = BaseStep + 12;
	const FVector Acceleration(300.0, 0.0, 0.0);
	const double StepChange = Acceleration.X * static_cast<double>(Fixture.GetStepSeconds());
	FNetPhysBodyCommand Command;
	Command.ServerFrame = ForceStep;
	Command.Force = Acceleration;
	Host.SendBodyCommand(Body, Command);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	int32 NumStepsWithChange = 0;
	int32 FirstChangeStep = INDEX_NONE;
	double TotalChange = 0.0;
	for (int32 Step = BaseStep; Step < BaseStep + 38; ++Step)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Recorder.FindState(ServerWorld, Body.Index, Step, ENetPhysPass::First, Row) && Recorder.FindState(ServerWorld, Body.Index, Step + 1, ENetPhysPass::First, NextRow))
		{
			const double Change = NextRow.LinearVelocity.X - Row.LinearVelocity.X;
			if (FMath::Abs(Change) > 0.001 * StepChange)
			{
				++NumStepsWithChange;
				FirstChangeStep = FirstChangeStep == INDEX_NONE ? Step : FirstChangeStep;
				TotalChange += Change;
			}
		}
	}
	LogValue(TEXT("StepsWithChange"), NumStepsWithChange);
	LogValue(TEXT("ChangeStepAfterBase"), FirstChangeStep == INDEX_NONE ? -1 : FirstChangeStep - BaseStep);
	LogValue(TEXT("VelocityChange"), TotalChange);
	LogValue(TEXT("VelocityChangeOfOneServerStep"), StepChange);

	/** Characterization: the server runs the force on the step it is stamped for and scales it by the ratio a client was to have. */
	Check(TEXT("FRT-07b.1"), NumStepsWithChange == 1 && FirstChangeStep == ForceStep && FMath::IsNearlyEqual(TotalChange, 0.5 * StepChange, 0.001 * StepChange),
		FString::Printf(TEXT("with the process at ratio 2 a force the server stamps for its step %+d from the send changes the server body's velocity on %d steps, first on step %+d from the send, by %.5f in all; pinned: on that one step, by %.5f, half of what one server step of the force gives"),
			ForceStep - BaseStep, NumStepsWithChange, FirstChangeStep == INDEX_NONE ? -1 : FirstChangeStep - BaseStep, TotalChange, 0.5 * StepChange));
	RecorderHash.Add(NumStepsWithChange);
	RecorderHash.Add(FirstChangeStep == INDEX_NONE ? -1 : FirstChangeStep - BaseStep);
	RecorderHash.Add(TotalChange);
}

void FNetPhysFlowFrameRatioSpec::RunRatioAboveMaximum()
{
	using namespace UE::NetPhysics::Tests;

	ActRows::ExpectEnsureReports(*this, { TEXT("is above the supported maximum") });
	const int32 MaxRatio = UE::NetworkPhysicsUtils::MaxNetworkPhysicsFrameRatio;
	const int32 RatioBefore = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
	int32 RatioAfterSixteen = 0;
	int32 RatioAfterThousand = 0;
	int32 RatioAfterMaximum = 0;
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(MaxRatio);
		RatioAfterMaximum = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
		Settings.SetFrameRatio(MaxRatio + 1);
		RatioAfterSixteen = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
		Settings.SetFrameRatio(1000);
		RatioAfterThousand = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
	}
	const int32 RatioAfterScope = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();

	Check(TEXT("FRT-09.1"), RatioAfterMaximum == 15 && RatioAfterMaximum == MaxRatio && RatioAfterSixteen == MaxRatio && RatioAfterThousand == MaxRatio,
		FString::Printf(TEXT("the largest ratio is %d (15 expected); set to it the ratio reads %d, set to one more %d, set to 1000 %d; expected the largest each time"), MaxRatio, RatioAfterMaximum, RatioAfterSixteen, RatioAfterThousand));
	Check(TEXT("FRT-09.2"), RatioAfterScope == RatioBefore, FString::Printf(TEXT("after the settings scope the ratio reads %d, as before it (%d)"), RatioAfterScope, RatioBefore));

	RecorderHash.Add(RatioAfterSixteen);
	RecorderHash.Add(RatioAfterThousand);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
