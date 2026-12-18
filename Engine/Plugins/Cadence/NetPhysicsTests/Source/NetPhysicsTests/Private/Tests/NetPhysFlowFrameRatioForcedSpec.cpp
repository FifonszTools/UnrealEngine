// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcRows.h"
#include "NetPhysPacing.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, forced resimulations: an owner at ratio 2 that resimulates every second step of its own for ten seconds stays where the server is. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioForcedSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** One fixture of FRT-42a: a drifting body and a stack of three, the owner resimulating every second step of its own. Fills OutMaxErrorCm with the owner's largest distance from the server per body (the drifting one, then the stack from the bottom); false when the fixture could not run it. */
	bool RunBodiesScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::Pacing::EPacing PacingMode, int32 ClientRatio, float ServerStepSeconds, double OutMaxErrorCm[4], int32& OutNumResims);
	/** FRT-42a judges the drifting body, FRT-42as the stack, which it also runs with every machine at the owner's step for the report. */
	void RunForcedResimsOnBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::Pacing::EPacing PacingMode, bool bJudgeStack);
	/** FRT-42 for a pawn with a held move: HeldMove of 0.2 leaves it at rest on the floor, 1 drives it one way for a second and the other way for the next. */
	void RunForcedResimsOnPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::Pacing::EPacing PacingMode, float HeldMove, double ToleranceCm);

	/** FRT-42g: a body in free fall for five seconds, the owner resimulating every second step of its own. */
	void RunForcedResimsOnFall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 Ratio = 2;
	/** Characterization: how far a ratio-2 client's first belief of a body in free fall is from the server's before a correction (FRT-27d measured 15.47 cm: the arithmetic of the longer step, not a defect). */
	static constexpr double FallDriftCm = 15.5;
	/** Local frames back a resimulation is asked from: far enough that the server's states of the first of them are there. */
	static constexpr int32 DepthWithTargets = 6;
	static constexpr int32 NumRequests = 75;
	/** Characterization: how far the owner's pawn is from the server's while a force under the floor's friction is held on it: 2.43 cm and 2.53 cm under the two pacings in the first clean run, times 1.5. */
	static constexpr double HeldPawnToleranceCm = 3.8;
	/** Characterization: the same for a pawn the move drives: 9.55 cm in the first clean run, times 1.5. */
	static constexpr double DrivenPawnToleranceCm = 14.5;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioForcedSpec)

void FNetPhysFlowFrameRatioForcedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-42a Forced resims every 2 local frames at ratio 2: free body"), [this, Context]()
		{
			RunForcedResimsOnBodies(Context, TEXT("FRT-42a"), Pacing::EPacing::NotBlocking, /*bJudgeStack*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-42as Forced resims every 2 local frames at ratio 2: stack"), [this, Context]()
		{
			RunForcedResimsOnBodies(Context, TEXT("FRT-42as"), Pacing::EPacing::NotBlocking, /*bJudgeStack*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-42ab Forced resims every 2 local frames at ratio 2: free body, async physics blocking"), [this, Context]()
		{
			RunForcedResimsOnBodies(Context, TEXT("FRT-42ab"), Pacing::EPacing::Blocking, /*bJudgeStack*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-42abs Forced resims every 2 local frames at ratio 2: stack, async physics blocking"), [this, Context]()
		{
			RunForcedResimsOnBodies(Context, TEXT("FRT-42abs"), Pacing::EPacing::Blocking, /*bJudgeStack*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-42b Forced resims every 2 local frames at ratio 2: pawn with a held input"), [this, Context]()
		{
			RunForcedResimsOnPawn(Context, TEXT("FRT-42b"), Pacing::EPacing::NotBlocking, 0.2f, HeldPawnToleranceCm);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-42bb Forced resims every 2 local frames at ratio 2: pawn with a held input, async physics blocking"), [this, Context]()
		{
			RunForcedResimsOnPawn(Context, TEXT("FRT-42bb"), Pacing::EPacing::Blocking, 0.2f, HeldPawnToleranceCm);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-42g Forced resims every 2 local frames at ratio 2: body in free fall"), [this, Context]()
		{
			RunForcedResimsOnFall(Context);
		}, ENetPhysHostCapability::Body);

		/** Characterization: a pawn that accelerates leaves the server's by the step length alone, up to the distance a correction starts at. */
		Case(TEXT("FRT-42c Forced resims every 2 local frames at ratio 2: pawn driven to and fro"), [this, Context]()
		{
			RunForcedResimsOnPawn(Context, TEXT("FRT-42c"), Pacing::EPacing::NotBlocking, 1.0f, DrivenPawnToleranceCm);
		}, ENetPhysHostCapability::Pawn);
	});
}

bool FNetPhysFlowFrameRatioForcedSpec::RunBodiesScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::Pacing::EPacing PacingMode, int32 ClientRatio, float ServerStepSeconds, double OutMaxErrorCm[4], int32& OutNumResims)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.AsyncFixedTimeStepSize = ServerStepSeconds;
	Pacing::Apply(Options, PacingMode);
	if (!FrameRatioRows::SetUp(*this, Options, ClientRatio, ClientRatio))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	constexpr int32 NumBodies = 4;
	FNetPhysBodyId Bodies[NumBodies];
	/** A body nothing acts on, drifting above the floor, and three boxes at rest on each other. */
	FNetPhysBodyParams FreeParams;
	FreeParams.Location = FVector(-2000.0, -1000.0, 500.0);
	FreeParams.bEnableGravity = false;
	FreeParams.LinearDamping = 0.0f;
	FreeParams.LinearVelocity = FVector(120.0, 30.0, 0.0);
	Bodies[0] = Host.SpawnBody(FreeParams);
	for (int32 BoxIndex = 0; BoxIndex < 3; ++BoxIndex)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.Location = FVector(0.0, 1000.0, Host.GetBodyHalfHeight() + 1.0 + BoxIndex * (2.0 * Host.GetBodyHalfHeight() + 0.5));
		Bodies[1 + BoxIndex] = Host.SpawnBody(BoxParams);
	}
	const int32 NumSettleSteps = FMath::RoundToInt32(4.0f / ServerStepSeconds);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(NumSettleSteps))
	{
		return false;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	/** A request every second step of the owner; an engine frame is one step of the server. */
	const int32 FramesPerRequest = 2 * ClientRatio;
	for (int32 RequestIndex = 0; RequestIndex < NumRequests; ++RequestIndex)
	{
		Fixture.RequestResim(Bodies[RequestIndex % NumBodies], OwnerClient, DepthWithTargets);
		Fixture.TickFrames(FramesPerRequest);
	}
	Fixture.TickPhysicsFrames(FMath::RoundToInt32(2.0f / ServerStepSeconds));
	OutNumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Bodies[0].Index);
	bool bCompared = true;
	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		int32 NumFramesCompared = 0;
		OutMaxErrorCm[BodyIndex] = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Bodies[BodyIndex].Index, BaseFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
		bCompared &= NumFramesCompared > NumRequests;
	}
	Recorder.AddRowsToHash(RecorderHash, BaseFrame);
	return Check(TEXT("FRT-42.Script"), bCompared, FString::Printf(TEXT("the owner and the server share more than %d frames of every body"), NumRequests));
}

void FNetPhysFlowFrameRatioForcedSpec::RunForcedResimsOnBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::Pacing::EPacing PacingMode, bool bJudgeStack)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* BodyNames[4] = { TEXT("Free"), TEXT("StackBottom"), TEXT("StackMiddle"), TEXT("StackTop") };
	const float ServerStepSeconds = 1.0f / 30.0f;
	double MaxErrorCm[4] = { 0.0, 0.0, 0.0, 0.0 };
	int32 NumResims = 0;
	if (!RunBodiesScene(Context, PacingMode, Ratio, ServerStepSeconds, MaxErrorCm, NumResims))
	{
		return;
	}
	LogValue(TEXT("Resims"), NumResims);
	for (int32 BodyIndex = 0; BodyIndex < 4; ++BodyIndex)
	{
		LogValue(*FString::Printf(TEXT("MaxErrorCm.%s"), BodyNames[BodyIndex]), MaxErrorCm[BodyIndex]);
	}
	Check(*FString::Printf(TEXT("%s.Resims"), Id), NumResims >= NumRequests - 5 && NumResims <= NumRequests + 5, FString::Printf(TEXT("%d requests two local frames apart gave %d resimulations on the owner (%d, give or take 5, expected)"), NumRequests, NumResims, NumRequests));

	/** The 2 cm of the rest rule: nothing accelerates these bodies, so a step of any length predicts them. */
	const int32 FirstJudged = bJudgeStack ? 1 : 0;
	const int32 EndJudged = bJudgeStack ? 4 : 1;
	for (int32 BodyIndex = FirstJudged; BodyIndex < EndJudged; ++BodyIndex)
	{
		Check(*FString::Printf(TEXT("%s.%s"), Id, BodyNames[BodyIndex]), MaxErrorCm[BodyIndex] <= RestRule::RestCm,
			FString::Printf(TEXT("the owner's last belief of the %s body is at most %.3f cm from the server's at the same server frame over the ten seconds; at most %.1f cm expected"), BodyNames[BodyIndex], MaxErrorCm[BodyIndex], RestRule::RestCm));
	}
	if (!bJudgeStack)
	{
		return;
	}

	/** For the report: the same stack with every machine at the owner's step and no ratio, so what the step length does alone shows beside what the ratio does. */
	Fixture.TearDown();
	double ReferenceErrorCm[4] = { 0.0, 0.0, 0.0, 0.0 };
	int32 NumReferenceResims = 0;
	if (RunBodiesScene(Context, PacingMode, 1, static_cast<float>(Ratio) * ServerStepSeconds, ReferenceErrorCm, NumReferenceResims))
	{
		LogValue(TEXT("ResimsAtOwnerStepOnEveryMachine"), NumReferenceResims);
		for (int32 BodyIndex = 1; BodyIndex < 4; ++BodyIndex)
		{
			LogValue(*FString::Printf(TEXT("MaxErrorCmAtOwnerStepOnEveryMachine.%s"), BodyNames[BodyIndex]), ReferenceErrorCm[BodyIndex]);
		}
	}
}

void FNetPhysFlowFrameRatioForcedSpec::RunForcedResimsOnPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::Pacing::EPacing PacingMode, float HeldMove, double ToleranceCm)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Pacing::Apply(Options, PacingMode);
	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** The move is held one way for a second and the other way for the next. */
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	LogValue(TEXT("ResimsBefore"), NumResimsBefore);
	for (int32 RequestIndex = 0; RequestIndex < NumRequests; ++RequestIndex)
	{
		Host.SetPawnMoveInput(Pawn, FVector2D(((RequestIndex * 2 * Ratio / 30) % 2) == 0 ? HeldMove : -HeldMove, 0.0));
		Fixture.RequestResim(Pawn, OwnerClient, DepthWithTargets);
		Fixture.TickFrames(2 * Ratio);
	}
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("Resims"), NumResims);
	Check(*FString::Printf(TEXT("%s.Resims"), Id), NumResims >= NumRequests - 5, FString::Printf(TEXT("%d requests two local frames apart gave %d resimulations on the owner (at least %d expected)"), NumRequests, NumResims, NumRequests - 5));

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Pawn.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, BaseFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	int32 NumFirstFramesCompared = 0;
	const double FirstBeliefErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, BaseFrame, LatestServerFrame, ENetPhysPass::First, NumFirstFramesCompared);
	FNetPhysStateRow FirstRow;
	FNetPhysStateRow FarRow;
	double TravelCm = 0.0;
	if (Recorder.FindState(ServerWorld, Pawn.Index, BaseFrame, ENetPhysPass::Last, FirstRow) && Recorder.FindState(ServerWorld, Pawn.Index, BaseFrame + 30, ENetPhysPass::Last, FarRow))
	{
		TravelCm = FVector::Dist(FirstRow.Position, FarRow.Position);
	}
	int32 NumRestFrames = 0;
	const double RestErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Pawn.Index, 10, NumRestFrames);
	LogValue(TEXT("MaxErrorCm"), ErrorCm);
	LogValue(TEXT("MaxFirstBeliefErrorCm"), FirstBeliefErrorCm);
	LogValue(TEXT("TravelCm"), TravelCm);
	LogValue(TEXT("RestErrorCm"), RestErrorCm);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumFramesCompared > 150 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("over %d of its frames the owner's last belief of the pawn, which the server moved %.1f cm in its first second, is at most %.3f cm from the server's at the same server frame; at most %.1f cm expected"), NumFramesCompared, TravelCm, ErrorCm, ToleranceCm));
	Check(*FString::Printf(TEXT("%s.2"), Id), NumRestFrames == 10 && RestErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("three seconds after the move was let go the owner has the pawn at most %.4f cm from the server's on its last %d local frames; at most %.1f cm expected at rest"), RestErrorCm, NumRestFrames, RestRule::RestCm));
	Recorder.AddRowsToHash(RecorderHash, BaseFrame);
}

void FNetPhysFlowFrameRatioForcedSpec::RunForcedResimsOnFall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Hung far above anything until the script lets it fall. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 30000.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 20;
	FNetPhysScriptedForce Fall;
	Fall.BodyIndex = Body.Index;
	Fall.Acceleration = FVector(0.0, 0.0, -980.0);
	Fall.StartServerFrame = ScriptStartFrame;
	Recorder.AddScriptedForce(Fall);
	Fixture.TickFrames(30);

	/** Five seconds of fall, a request every second step of the owner. */
	constexpr int32 NumFallRequests = 37;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	for (int32 RequestIndex = 0; RequestIndex < NumFallRequests; ++RequestIndex)
	{
		Fixture.RequestResim(Body, OwnerClient, DepthWithTargets);
		Fixture.TickFrames(2 * Ratio);
	}
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumFramesCompared = 0;
	int32 NumFirstFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ScriptStartFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	const double FirstBeliefErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ScriptStartFrame, LatestServerFrame, ENetPhysPass::First, NumFirstFramesCompared);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("MaxErrorCm"), ErrorCm);
	LogValue(TEXT("MaxFirstBeliefErrorCm"), FirstBeliefErrorCm);
	LogValue(TEXT("FramesCompared"), NumFramesCompared);
	Check(TEXT("FRT-42g.Resims"), NumResims >= NumFallRequests - 5, FString::Printf(TEXT("%d requests two local frames apart gave %d resimulations on the owner (at least %d expected)"), NumFallRequests, NumResims, NumFallRequests - 5));
	Check(TEXT("FRT-42g.1"), NumFramesCompared > NumFallRequests && ErrorCm <= FallDriftCm,
		FString::Printf(TEXT("over %d of its frames the owner's last belief of the falling body is at most %.3f cm from the server's at the same server frame (first belief %.3f cm); at most %.1f cm expected, what the longer step costs a fall without forced resimulations"), NumFramesCompared, ErrorCm, FirstBeliefErrorCm, FallDriftCm));
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
