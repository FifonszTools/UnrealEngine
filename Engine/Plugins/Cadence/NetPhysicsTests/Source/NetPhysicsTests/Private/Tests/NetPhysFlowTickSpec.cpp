// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/WorldSettings.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Tick: the tick offset between a client's physics frames and the server's, the lead it gives the client, and the time dilation that holds it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickSpec, "Flow.Tick", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** TCK-01 with the handshake as given; its control runs it with the handshake off. */
	void RunConnect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bHandshake);
	void RunSteady(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TCK-03 judges the dilation under a drifting clock; TCK-03b judges that the offset holds through it. */
	void RunClockDrift(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeOffset);
	void RunLagChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 HitchWorld);
	void RunHandshakeLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bOwnerClockFast, bool bServerHitches);
	void RunFrameRate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 TicksPerFrame, int32 FramePeriod);
	void RunExternallyDrivenOffset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHandshakeOffBeforeSync(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHandshakeOffAfterSync(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunStepCap(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunZeroDelta(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunPause(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOffsetChangeWithDataInFlight(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunTimeDilationRamp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Judges the end of a disturbance of the clocks: the lead back on target, the offset reassigned at most once, inputs arriving, and never more steps in a frame than the cap. */
	void CheckClocksRecovered(const TCHAR* IdPrefix, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 StartFrame, const TCHAR* What);
	/** The most physics steps one world ran in one fixture frame over the fixture ticks [FromEngineFrame, ToEngineFrame]. */
	int32 MeasureMaxStepsPerFrame(int32 WorldIndex, int32 FromEngineFrame, int32 ToEngineFrame) const;

	/** Sets the fixture up and ticks until every client has its offset. */
	bool SetUpSynced(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	/** Sets the fixture up with a floor and a pawn the owner controls, synced and replicated. An invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpPawn(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	/** NumFrames engine frames in which one world ticks only on the last, with all of their time at once: a hitch of that world. */
	void TickHitch(int32 HitchWorld, int32 NumFrames, UE::NetPhysics::Tests::FNetPhysBodyId Pawn);
	/** Ticks NumFrames engine frames, giving the pawn another move input on every frame. */
	void TickWithChangingInput(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumFrames);
	/** Checks that every input the server applied on the last NumFrames server frames is the one the owner built for that frame. */
	bool CheckInputsArrive(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumFrames, const TCHAR* When);

	/** How far the client is ahead of the server now, in server frames. */
	int32 GetLead(int32 ClientIndex) const;
	/** The lead the server steers the client to now: the frames a packet of the client is held back plus the server's buffer for it. */
	int32 GetTargetLead(int32 ClientIndex, int32 UplinkLagFrames) const;
	/** Ticks until the lead of the client is within Tolerance of its target; returns the frames it took, INDEX_NONE after MaxFrames. */
	int32 TickUntilLeadIsOnTarget(int32 ClientIndex, int32 UplinkLagFrames, int32 Tolerance, int32 MaxFrames);
	float GetScale(int32 ClientIndex) const;
	/** Rows of the owner from FirstRow on whose server frame from the engine differs from local step plus the controller's offset. */
	int32 CountGameThreadMismatches(int32 FirstRow) const;
	/** Fixture ticks in [FromEngineFrame, ToEngineFrame] after which the client's tick offset differed from the tick before, or was unassigned. */
	int32 CountOffsetChanges(int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame) const;
	/** The smallest and largest lead of the client over the server, in server frames, over the fixture ticks [FromEngineFrame, ToEngineFrame]. */
	void MeasureLead(int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame, int32& OutMinLead, int32& OutMaxLead) const;
	/** The smallest and largest delta time scale of the client's scene over the fixture ticks [FromEngineFrame, ToEngineFrame]. */
	void MeasureScale(int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame, float& OutMinScale, float& OutMaxScale) const;
	/** Feeds the lead and the scale of a client over the fixture ticks from FromEngineFrame on into the recorder hash. */
	void AddClientRowsToRecorderHash(int32 ClientIndex, int32 FromEngineFrame);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	/** The baseline pins the handshake interval at 100 ms and the buffer at 90 ms. */
	static constexpr float HandshakeIntervalSeconds = 0.1f;
	static constexpr float BufferSeconds = 0.09f;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickSpec)

void FNetPhysFlowTickSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TCK-01 Connect"), [this, Context]()
		{
			RunConnect(Context, /*bHandshake*/ true);
		});

		Control(TEXT("TCK-01"), { TEXT("TCK-01.1") }, [this, Context]()
		{
			RunConnect(Context, /*bHandshake*/ false);
		});

		Case(TEXT("TCK-02 Steady 30 s"), [this, Context]()
		{
			RunSteady(Context);
		});

		Case(TEXT("TCK-03 Client clock 5 percent fast, then slow"), [this, Context]()
		{
			RunClockDrift(Context, /*bJudgeOffset*/ false);
		});

		Case(TEXT("TCK-03b The offset holds while the client clock drifts"), [this, Context]()
		{
			RunClockDrift(Context, /*bJudgeOffset*/ true);
		});

		Case(TEXT("TCK-06 Handshake RPCs dropped for 2 s"), [this, Context]()
		{
			RunHandshakeLoss(Context);
		});

		Case(TEXT("TCK-07 Late joiner"), [this, Context]()
		{
			RunLateJoiner(Context, /*bOwnerClockFast*/ false, /*bServerHitches*/ false);
		});

		Case(TEXT("TCK-07b Late joiner while another client is dilated"), [this, Context]()
		{
			RunLateJoiner(Context, /*bOwnerClockFast*/ true, /*bServerHitches*/ false);
		});

		Case(TEXT("TCK-07c Late joiner while the server hitches"), [this, Context]()
		{
			RunLateJoiner(Context, /*bOwnerClockFast*/ false, /*bServerHitches*/ true);
		});

		Case(TEXT("TCK-12 Externally driven offset"), [this, Context]()
		{
			RunExternallyDrivenOffset(Context);
		});

		Case(TEXT("TCK-15b Handshake turned off after the first sync"), [this, Context]()
		{
			RunHandshakeOffAfterSync(Context);
		});

		Case(TEXT("TCK-17 A client frame needing 5 steps"), [this, Context]()
		{
			RunStepCap(Context);
		});

	});

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TCK-04 Lag changes 3 to 8 frames and back"), [this, Context]()
		{
			RunLagChange(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-05 Client hitch 0.4 s"), [this, Context]()
		{
			RunHitch(Context, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-05b Server hitch 0.4 s"), [this, Context]()
		{
			RunHitch(Context, FNetPhysFixture::ServerWorldIndex);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-08 Client at 30 frames per second"), [this, Context]()
		{
			RunFrameRate(Context, /*TicksPerFrame*/ 1, /*FramePeriod*/ 1);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-08b Client at 60 frames per second"), [this, Context]()
		{
			RunFrameRate(Context, /*TicksPerFrame*/ 2, /*FramePeriod*/ 1);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-08c Client at 15 frames per second"), [this, Context]()
		{
			RunFrameRate(Context, /*TicksPerFrame*/ 1, /*FramePeriod*/ 2);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-15 Handshake off before the first sync"), [this, Context]()
		{
			RunHandshakeOffBeforeSync(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-13 Offset changes while data is in flight"), [this, Context]()
		{
			RunOffsetChangeWithDataInFlight(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("TCK-16 World paused and resumed"), [this, Context]()
		{
			RunPause(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-16b Global time dilation ramped down to 0.05 and back"), [this, Context]()
		{
			RunTimeDilationRamp(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("TCK-18 A world tick with delta 0"), [this, Context]()
		{
			RunZeroDelta(Context);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowTickSpec::SetUpSynced(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	return Fixture.SetUp(*this, Options) && Fixture.TickUntilSynced();
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysFlowTickSpec::SetUpPawn(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return FNetPhysBodyId();
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return FNetPhysBodyId();
	}
	return Pawn;
}

void FNetPhysFlowTickSpec::TickHitch(int32 HitchWorld, int32 NumFrames, UE::NetPhysics::Tests::FNetPhysBodyId Pawn)
{
	const float FrameSeconds = Fixture.GetFrameSeconds(HitchWorld);
	Fixture.SetTickCadence(HitchWorld, 0, 1);
	TickWithChangingInput(Pawn, NumFrames - 1);
	Fixture.SetTickCadence(HitchWorld, 1, 1);
	Fixture.SetFrameSeconds(HitchWorld, FrameSeconds * static_cast<float>(NumFrames));
	TickWithChangingInput(Pawn, 1);
	Fixture.SetFrameSeconds(HitchWorld, FrameSeconds);
}

void FNetPhysFlowTickSpec::TickWithChangingInput(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumFrames)
{
	if (!Pawn.IsValid())
	{
		Fixture.TickFrames(NumFrames);
		return;
	}
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		/** Pairs of opposite moves whose size changes from pair to pair: no two frames in a row carry the same value and the pawn stays where it is. */
		const int32 Frame = Fixture.GetEngineFrame();
		const float Size = 0.25f + 0.125f * static_cast<float>((Frame / 2) % 5);
		Fixture.GetHost().SetPawnMoveInput(Pawn, FVector2D((Frame % 2) == 0 ? Size : -Size, 0.0));
		Fixture.TickFrames(1);
	}
}

bool FNetPhysFlowTickSpec::CheckInputsArrive(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumFrames, const TCHAR* When)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	const int32 FromFrame = ToFrame - NumFrames + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FromFrame, ToFrame);
	UE_LOGF(LogNetPhysicsTests, Display, "Inputs Path=%ls When=%ls From=%d To=%d ServerFrames=%d Equal=%d Different=%d WithoutOwnerInput=%d NotReceived=%d FirstDifferent=%d",
		*GetTestFullName(), When, FromFrame, ToFrame, Comparison.NumServerFrames, Comparison.NumEqual, Comparison.NumDifferent, Comparison.NumWithoutOwnerInput, Comparison.NumNotReceived, Comparison.FirstDifferentServerFrame);
	RecorderHash.Add(Comparison.NumServerFrames);
	RecorderHash.Add(Comparison.NumEqual);
	return Check(Id, Comparison.NumServerFrames == NumFrames && Comparison.NumEqual == NumFrames,
		FString::Printf(TEXT("%s, server frames %d to %d: the server applied an input on %d frames and %d of them are the input the owner built for that frame (%d another value, first at frame %d; %d the owner built nothing for)"),
			When, FromFrame, ToFrame, Comparison.NumServerFrames, Comparison.NumEqual, Comparison.NumDifferent, Comparison.FirstDifferentServerFrame, Comparison.NumWithoutOwnerInput));
}

int32 FNetPhysFlowTickSpec::GetLead(int32 ClientIndex) const
{
	using namespace UE::NetPhysics::Tests;

	return Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(ClientIndex)) - Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
}

int32 FNetPhysFlowTickSpec::GetTargetLead(int32 ClientIndex, int32 UplinkLagFrames) const
{
	const APlayerController* ServerController = Fixture.GetServerPlayerController(ClientIndex);
	const float BufferMilliseconds = ServerController ? ServerController->GetTickOffsetBufferTime() : BufferSeconds * 1000.0f;
	/** One frame on top of the lag: what the client sends in its tick the server reads in its next, since the server ticks first in a frame. */
	return UplinkLagFrames + 1 + FMath::CeilToInt32((BufferMilliseconds * 0.001f) / Fixture.GetStepSeconds());
}

int32 FNetPhysFlowTickSpec::TickUntilLeadIsOnTarget(int32 ClientIndex, int32 UplinkLagFrames, int32 Tolerance, int32 MaxFrames)
{
	const int32 StartFrame = Fixture.GetEngineFrame();
	const bool bOnTarget = Fixture.TickUntil([this, ClientIndex, UplinkLagFrames, Tolerance]()
	{
		return FMath::Abs(GetLead(ClientIndex) - GetTargetLead(ClientIndex, UplinkLagFrames)) <= Tolerance;
	}, MaxFrames);
	return bOnTarget ? Fixture.GetEngineFrame() - StartFrame : INDEX_NONE;
}

float FNetPhysFlowTickSpec::GetScale(int32 ClientIndex) const
{
	return UE::NetPhysics::Tests::FNetPhysFrameReader::ReadGameThread(Fixture.GetClientWorld(ClientIndex), Fixture.GetEngineFrame()).DeltaTimeScale;
}

void FNetPhysFlowTickSpec::RunConnect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bHandshake)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bHandshake)
	{
		Options.CVars.Add({ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("0") });
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	LogValue(TEXT("TickOffsetAssignedDuringConnect"), Fixture.WasTickOffsetAssignedDuringConnect() ? 1.0 : 0.0);

	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const int32 IntervalFrames = FMath::CeilToInt32(HandshakeIntervalSeconds / Fixture.GetStepSeconds());
	const int32 BufferFrames = FMath::CeilToInt32(BufferSeconds / Fixture.GetStepSeconds());

	/** The owner asks after one interval, the question and the answer each travel the lag, and five frames are slack. */
	const int32 MaxAssignFrames = IntervalFrames + 2 * LagFrames + 5;
	const bool bAssigned = Fixture.TickUntil([this]() { return Fixture.IsTickOffsetAssigned(OwnerClient); }, MaxAssignFrames);
	LogValue(TEXT("AssignFrames"), Fixture.GetEngineFrame());
	LogValue(TEXT("MaxAssignFrames"), MaxAssignFrames);
	if (!Check(TEXT("TCK-01.1"), bAssigned, FString::Printf(TEXT("the owner's tick offset was not assigned within %d engine frames of the first fixture tick"), MaxAssignFrames)))
	{
		return;
	}

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 AssignFrame = Fixture.GetEngineFrame();
	const int32 FirstRow = Fixture.GetFrames().NumGameThreadFrames(OwnerWorld) - 1;
	const int32 NumFramesAfterAssign = 120;
	Fixture.TickFrames(NumFramesAfterAssign);

	const int32 NumGameThreadMismatches = CountGameThreadMismatches(FirstRow);
	Check(TEXT("TCK-01.2"), NumGameThreadMismatches == 0, FString::Printf(TEXT("game thread: the engine's upcoming server frame differs from local step plus tick offset on %d of %d frames"), NumGameThreadMismatches, NumFramesAfterAssign + 1));

	int32 NumStepsCompared = 0;
	const int32 NumPhysicsThreadMismatches = Fixture.GetFrames().CountPhysicsThreadMismatches(OwnerWorld, FirstRow, NumStepsCompared);
	LogValue(TEXT("PhysicsThreadStepsCompared"), NumStepsCompared);
	Check(TEXT("TCK-01.2"), NumPhysicsThreadMismatches == 0 && NumStepsCompared >= NumFramesAfterAssign / 2,
		FString::Printf(TEXT("physics thread: local frame plus tick offset differs from the server frame the game thread gave the step on %d of %d steps"), NumPhysicsThreadMismatches, NumStepsCompared));

	/** Expected lead: what the owner sent took the lag and one frame to arrive, and the server adds the buffer on top of its own frame. */
	const int32 ExpectedLead = LagFrames + 1 + BufferFrames;
	const int32 LeadTolerance = 0;
	int32 MinLead = 0;
	int32 MaxLead = 0;
	MeasureLead(OwnerClient, AssignFrame, Fixture.GetEngineFrame(), MinLead, MaxLead);
	LogValue(TEXT("LeadLagFrames"), LagFrames);
	LogValue(TEXT("LeadBufferFrames"), BufferFrames);
	LogValue(TEXT("LeadMin"), MinLead);
	LogValue(TEXT("LeadMax"), MaxLead);
	Check(TEXT("TCK-01.3"), MinLead >= ExpectedLead - LeadTolerance && MaxLead <= ExpectedLead + LeadTolerance,
		FString::Printf(TEXT("the owner leads the server by %d to %d server frames, expected %d (lag %d + 1 + buffer %d) within %d"), MinLead, MaxLead, ExpectedLead, LagFrames, BufferFrames, LeadTolerance));

	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, AssignFrame + 1, Fixture.GetEngineFrame());
	Check(TEXT("TCK-01.4"), NumOffsetChanges == 0, FString::Printf(TEXT("the owner's tick offset changed on %d of the %d frames after it was assigned"), NumOffsetChanges, NumFramesAfterAssign));

	AddClientRowsToRecorderHash(OwnerClient, AssignFrame);
}

void FNetPhysFlowTickSpec::RunSteady(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpSynced(MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 SyncedFrame = Fixture.GetEngineFrame();
	const int32 SettleFrames = 30;
	const int32 NumFrames = 900;
	Fixture.TickFrames(SettleFrames + NumFrames);
	const int32 FromFrame = SyncedFrame + SettleFrames;
	const int32 ToFrame = Fixture.GetEngineFrame();

	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 NumOffsetChanges = CountOffsetChanges(ClientIndex, SyncedFrame + 1, ToFrame);
		Check(TEXT("TCK-02.1"), NumOffsetChanges == 0, FString::Printf(TEXT("client %d: the tick offset changed %d times in %d frames of steady running"), ClientIndex, NumOffsetChanges, ToFrame - SyncedFrame));

		float MinScale = 0.0f;
		float MaxScale = 0.0f;
		MeasureScale(ClientIndex, FromFrame, ToFrame, MinScale, MaxScale);
		Check(TEXT("TCK-02.2"), MinScale == 1.0f && MaxScale == 1.0f, FString::Printf(TEXT("client %d: the delta time scale ran from %.5f to %.5f over the last %d frames, expected 1 throughout"), ClientIndex, MinScale, MaxScale, NumFrames));

		int32 MinLead = 0;
		int32 MaxLead = 0;
		MeasureLead(ClientIndex, FromFrame, ToFrame, MinLead, MaxLead);
		const int32 TargetLead = GetTargetLead(ClientIndex, static_cast<int32>(Fixture.GetLagFrames()));
		Check(TEXT("TCK-02.3"), MinLead == MaxLead && MinLead == TargetLead, FString::Printf(TEXT("client %d: the lead ran from %d to %d server frames over the last %d frames, expected %d throughout"), ClientIndex, MinLead, MaxLead, NumFrames, TargetLead));
		AddClientRowsToRecorderHash(ClientIndex, SyncedFrame);
	}
}

void FNetPhysFlowTickSpec::RunClockDrift(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeOffset)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpSynced(MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const float StepSeconds = Fixture.GetStepSeconds();
	Fixture.TickFrames(60);
	const int32 TargetLead = GetTargetLead(OwnerClient, LagFrames);
	const int32 StartFrame = Fixture.GetEngineFrame();

	/** Ten seconds each: the owner's clock 5 percent fast, nominal, 5 percent slow, nominal. */
	const int32 PhaseFrames = 300;
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * 1.05f);
	Fixture.TickFrames(PhaseFrames);
	const int32 FastEndFrame = Fixture.GetEngineFrame();
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds);
	Fixture.TickFrames(PhaseFrames);
	const int32 FirstNominalEndFrame = Fixture.GetEngineFrame();
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * 0.95f);
	Fixture.TickFrames(PhaseFrames);
	const int32 SlowEndFrame = Fixture.GetEngineFrame();
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds);
	Fixture.TickFrames(PhaseFrames);
	const int32 EndFrame = Fixture.GetEngineFrame();

	if (bJudgeOffset)
	{
		const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, EndFrame);
		LogValue(TEXT("OffsetChanges"), NumOffsetChanges);
		Check(TEXT("TCK-03b.1"), NumOffsetChanges == 0, FString::Printf(TEXT("the owner's tick offset was reassigned %d times while its clock drifted by 5 percent, which the dilation range of 25 percent covers; expected to hold"), NumOffsetChanges));
		AddClientRowsToRecorderHash(OwnerClient, StartFrame);
		return;
	}

	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	MeasureScale(OwnerClient, StartFrame, EndFrame, MinScale, MaxScale);
	LogValue(TEXT("ScaleMin"), MinScale);
	LogValue(TEXT("ScaleMax"), MaxScale);
	Check(TEXT("TCK-03.1"), MinScale >= 0.75f && MaxScale <= 1.25f, FString::Printf(TEXT("the owner's delta time scale ran from %.5f to %.5f, expected inside 0.75 to 1.25"), MinScale, MaxScale));

	/** A clock 5 percent fast needs a scale of 0.952 to stand still, which is more than the correction for one frame of error (0.976). */
	float FastMinScale = 0.0f;
	float FastMaxScale = 0.0f;
	MeasureScale(OwnerClient, StartFrame + 30, FastEndFrame, FastMinScale, FastMaxScale);
	float SlowMinScale = 0.0f;
	float SlowMaxScale = 0.0f;
	MeasureScale(OwnerClient, FirstNominalEndFrame + 30, SlowEndFrame, SlowMinScale, SlowMaxScale);
	LogValue(TEXT("FastScaleMin"), FastMinScale);
	LogValue(TEXT("FastScaleMax"), FastMaxScale);
	LogValue(TEXT("SlowScaleMin"), SlowMinScale);
	LogValue(TEXT("SlowScaleMax"), SlowMaxScale);
	Check(TEXT("TCK-03.2"), FastMinScale < 0.976f && FastMaxScale <= 1.0f && SlowMaxScale > 1.024f && SlowMinScale >= 1.0f,
		FString::Printf(TEXT("the scale ran from %.5f to %.5f while the clock was fast (expected below 0.976 and never above 1) and from %.5f to %.5f while it was slow (expected above 1.024 and never below 1)"), FastMinScale, FastMaxScale, SlowMinScale, SlowMaxScale));

	/** The dilation holds the lead: the error it needs to produce the standing correction is two or three frames. */
	const int32 MaxLeadError = 4;
	int32 FastMinLead = 0;
	int32 FastMaxLead = 0;
	MeasureLead(OwnerClient, StartFrame, FastEndFrame, FastMinLead, FastMaxLead);
	int32 SlowMinLead = 0;
	int32 SlowMaxLead = 0;
	MeasureLead(OwnerClient, FirstNominalEndFrame, SlowEndFrame, SlowMinLead, SlowMaxLead);
	LogValue(TEXT("TargetLead"), TargetLead);
	LogValue(TEXT("FastLeadMin"), FastMinLead);
	LogValue(TEXT("FastLeadMax"), FastMaxLead);
	LogValue(TEXT("SlowLeadMin"), SlowMinLead);
	LogValue(TEXT("SlowLeadMax"), SlowMaxLead);
	Check(TEXT("TCK-03.3"), FastMaxLead <= TargetLead + MaxLeadError && FastMinLead >= TargetLead - 1 && SlowMinLead >= TargetLead - MaxLeadError && SlowMaxLead <= TargetLead + 1,
		FString::Printf(TEXT("the lead ran from %d to %d while the clock was fast and from %d to %d while it was slow; target %d, at most %d frames of error towards the drift expected"), FastMinLead, FastMaxLead, SlowMinLead, SlowMaxLead, TargetLead, MaxLeadError));

	/** Back on a nominal clock the error decays to none and the scale to 1. */
	int32 EndMinLead = 0;
	int32 EndMaxLead = 0;
	MeasureLead(OwnerClient, EndFrame - 60, EndFrame, EndMinLead, EndMaxLead);
	float EndMinScale = 0.0f;
	float EndMaxScale = 0.0f;
	MeasureScale(OwnerClient, EndFrame - 60, EndFrame, EndMinScale, EndMaxScale);
	Check(TEXT("TCK-03.4"), EndMinLead == TargetLead && EndMaxLead == TargetLead && EndMinScale == 1.0f && EndMaxScale == 1.0f,
		FString::Printf(TEXT("over the last 60 frames, on a nominal clock again, the lead ran from %d to %d (expected %d) and the scale from %.5f to %.5f (expected 1)"), EndMinLead, EndMaxLead, TargetLead, EndMinScale, EndMaxScale));

	LogValue(TEXT("OffsetChanges"), CountOffsetChanges(OwnerClient, StartFrame + 1, EndFrame));
	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

void FNetPhysFlowTickSpec::RunLagChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context));
	if (!Pawn.IsValid())
	{
		return;
	}
	const int32 LowLag = static_cast<int32>(Fixture.GetLagFrames());
	const int32 HighLag = 8;
	const int32 MaxFollowFrames = 300;
	const int32 JudgedFrames = 60;
	TickWithChangingInput(Pawn, 90);
	const int32 StartFrame = Fixture.GetEngineFrame();
	CheckInputsArrive(TEXT("TCK-04.1"), Pawn, JudgedFrames, TEXT("before the lag changes"));

	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Fixture.SetLagFrames(WorldIndex, static_cast<uint32>(HighLag));
	}
	const int32 FramesToHighLead = TickUntilLeadIsOnTarget(OwnerClient, HighLag, 1, MaxFollowFrames);
	LogValue(TEXT("FramesToFollowUp"), FramesToHighLead);
	Check(TEXT("TCK-04.2"), FramesToHighLead != INDEX_NONE, FString::Printf(TEXT("after the lag went from %d to %d frames the owner's lead is %d, target %d, after %d frames"), LowLag, HighLag, GetLead(OwnerClient), GetTargetLead(OwnerClient, HighLag), MaxFollowFrames));
	TickWithChangingInput(Pawn, 30 + JudgedFrames);
	LogValue(TEXT("LeadAtHighLag"), GetLead(OwnerClient));
	LogValue(TEXT("TargetLeadAtHighLag"), GetTargetLead(OwnerClient, HighLag));
	CheckInputsArrive(TEXT("TCK-04.3"), Pawn, JudgedFrames, TEXT("at the higher lag, after the lead followed"));

	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Fixture.SetLagFrames(WorldIndex, static_cast<uint32>(LowLag));
	}
	const int32 FramesToLowLead = TickUntilLeadIsOnTarget(OwnerClient, LowLag, 1, MaxFollowFrames);
	LogValue(TEXT("FramesToFollowDown"), FramesToLowLead);
	Check(TEXT("TCK-04.4"), FramesToLowLead != INDEX_NONE, FString::Printf(TEXT("after the lag went back from %d to %d frames the owner's lead is %d, target %d, after %d frames"), HighLag, LowLag, GetLead(OwnerClient), GetTargetLead(OwnerClient, LowLag), MaxFollowFrames));
	TickWithChangingInput(Pawn, 30 + JudgedFrames);
	LogValue(TEXT("LeadAtLowLag"), GetLead(OwnerClient));
	LogValue(TEXT("TargetLeadAtLowLag"), GetTargetLead(OwnerClient, LowLag));
	CheckInputsArrive(TEXT("TCK-04.5"), Pawn, JudgedFrames, TEXT("back at the lower lag, after the lead followed"));

	LogValue(TEXT("OffsetChanges"), CountOffsetChanges(OwnerClient, StartFrame + 1, Fixture.GetEngineFrame()));
	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

void FNetPhysFlowTickSpec::RunHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 HitchWorld)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context));
	if (!Pawn.IsValid())
	{
		return;
	}
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	TickWithChangingInput(Pawn, 90);
	const int32 StartFrame = Fixture.GetEngineFrame();
	const int32 LeadBefore = GetLead(OwnerClient);

	/** Twelve frames in one on one world: twelve steps of time, of which the step cap lets through three, so that world ends nine frames behind the others. */
	const int32 HitchFrames = 12;
	const bool bServerHitch = HitchWorld == FNetPhysFixture::ServerWorldIndex;
	TickHitch(HitchWorld, HitchFrames, Pawn);
	const int32 LeadAfter = GetLead(OwnerClient);
	LogValue(TEXT("LeadBeforeHitch"), LeadBefore);
	LogValue(TEXT("LeadAfterHitch"), LeadAfter);
	Check(TEXT("TCK-05.Script"), LeadAfter == LeadBefore + (bServerHitch ? 9 : -9), FString::Printf(TEXT("the hitch moved the owner's lead from %d to %d, nine frames %s expected"), LeadBefore, LeadAfter, bServerHitch ? TEXT("more") : TEXT("less")));

	/** The error is under the 2 s that reassign at once; the dilation has 5 s to take it out before the offset is reassigned. */
	const int32 MaxRecoverFrames = 300;
	const int32 FramesToRecover = TickUntilLeadIsOnTarget(OwnerClient, LagFrames, 0, MaxRecoverFrames);
	LogValue(TEXT("FramesToRecover"), FramesToRecover);
	Check(TEXT("TCK-05.1"), FramesToRecover != INDEX_NONE, FString::Printf(TEXT("%d frames after the hitch the owner's lead is %d, target %d"), MaxRecoverFrames, GetLead(OwnerClient), GetTargetLead(OwnerClient, LagFrames)));

	const int32 JudgedFrames = 60;
	TickWithChangingInput(Pawn, 30 + JudgedFrames);
	CheckInputsArrive(TEXT("TCK-05.2"), Pawn, JudgedFrames, TEXT("after the lead recovered from the hitch"));

	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, Fixture.GetEngineFrame());
	LogValue(TEXT("OffsetChanges"), NumOffsetChanges);
	Check(TEXT("TCK-05.3"), NumOffsetChanges == 0, FString::Printf(TEXT("the owner's tick offset was reassigned %d times after a hitch of 0.4 s, under the correction limit of 2 s; expected the dilation to recover it"), NumOffsetChanges));

	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

void FNetPhysFlowTickSpec::RunHandshakeLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const int32 SilentFrames = 60;
	const int32 MaxAssignFrames = FMath::CeilToInt32(HandshakeIntervalSeconds / Fixture.GetStepSeconds()) + 2 * LagFrames + 5;

	/** Before the first sync: nothing the owner sends arrives for 2 s. */
	Fixture.SetDropPackets(OwnerWorld, true);
	Fixture.TickFrames(SilentFrames);
	Check(TEXT("TCK-06.1"), !Fixture.IsTickOffsetAssigned(OwnerClient), TEXT("the owner has no tick offset while everything it sends is lost"));
	Fixture.SetDropPackets(OwnerWorld, false);
	const bool bAssigned = Fixture.TickUntil([this]() { return Fixture.IsTickOffsetAssigned(OwnerClient); }, MaxAssignFrames);
	LogValue(TEXT("AssignFramesAfterResume"), Fixture.GetEngineFrame() - SilentFrames);
	if (!Check(TEXT("TCK-06.2"), bAssigned, FString::Printf(TEXT("the owner's tick offset was not assigned within %d engine frames of the packets resuming"), MaxAssignFrames)))
	{
		return;
	}
	Fixture.TickFrames(60);
	const int32 TargetLead = GetTargetLead(OwnerClient, LagFrames);
	Check(TEXT("TCK-06.3"), GetLead(OwnerClient) == TargetLead, FString::Printf(TEXT("after the first sync the owner leads by %d server frames, expected %d"), GetLead(OwnerClient), TargetLead));

	/** In steady state: 2 s of silence both ways, then the lead and the scale are what they were. */
	const int32 SteadyFrame = Fixture.GetEngineFrame();
	Fixture.SetDropPackets(OwnerWorld, true);
	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, true);
	Fixture.TickFrames(SilentFrames);
	Fixture.SetDropPackets(OwnerWorld, false);
	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, false);
	Fixture.TickFrames(90);
	const int32 EndFrame = Fixture.GetEngineFrame();
	int32 MinLead = 0;
	int32 MaxLead = 0;
	MeasureLead(OwnerClient, EndFrame - 30, EndFrame, MinLead, MaxLead);
	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	MeasureScale(OwnerClient, EndFrame - 30, EndFrame, MinScale, MaxScale);
	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, SteadyFrame + 1, EndFrame);
	Check(TEXT("TCK-06.4"), MinLead == TargetLead && MaxLead == TargetLead && MinScale == 1.0f && MaxScale == 1.0f && NumOffsetChanges == 0,
		FString::Printf(TEXT("after 2 s of silence in steady state the lead runs from %d to %d (expected %d), the scale from %.5f to %.5f (expected 1) and the offset changed %d times (expected none)"), MinLead, MaxLead, TargetLead, MinScale, MaxScale, NumOffsetChanges));

	AddClientRowsToRecorderHash(OwnerClient, SilentFrames);
}

void FNetPhysFlowTickSpec::RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bOwnerClockFast, bool bServerHitches)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpSynced(MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const float StepSeconds = Fixture.GetStepSeconds();
	Fixture.TickFrames(60);
	if (bOwnerClockFast)
	{
		Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * 1.05f);
		Fixture.TickFrames(60);
		Check(TEXT("TCK-07.Script"), GetScale(OwnerClient) != 1.0f, TEXT("the owner's delta time scale is not 1 when the late joiner connects"));
	}
	const int32 BeforeJoinFrame = Fixture.GetEngineFrame();
	const int32 ObserverOffsetBefore = Fixture.GetClientPlayerController(ObserverClient)->GetNetworkPhysicsTickOffset();
	const int32 OwnerOffsetBefore = Fixture.GetClientPlayerController(OwnerClient)->GetNetworkPhysicsTickOffset();

	if (bServerHitches)
	{
		/** The server ticks every fourth frame with four frames of time while the client joins: four steps each time, of which the cap lets through three. */
		Fixture.SetFrameSeconds(FNetPhysFixture::ServerWorldIndex, StepSeconds * 4.0f);
		Fixture.SetTickCadence(FNetPhysFixture::ServerWorldIndex, 1, 4);
	}
	const int32 JoinerClient = Fixture.AddClient();
	Fixture.SetFrameSeconds(FNetPhysFixture::ServerWorldIndex, StepSeconds);
	Fixture.SetTickCadence(FNetPhysFixture::ServerWorldIndex, 1, 1);
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 ConnectedFrame = Fixture.GetEngineFrame();
	LogValue(TEXT("ConnectFrames"), ConnectedFrame - BeforeJoinFrame);

	const int32 MaxAssignFrames = FMath::CeilToInt32(HandshakeIntervalSeconds / StepSeconds) + 2 * LagFrames + 5;
	const bool bAssigned = Fixture.IsTickOffsetAssigned(JoinerClient) || Fixture.TickUntil([this, JoinerClient]() { return Fixture.IsTickOffsetAssigned(JoinerClient); }, MaxAssignFrames);
	LogValue(TEXT("AssignFramesAfterConnect"), Fixture.GetEngineFrame() - ConnectedFrame);
	if (!Check(TEXT("TCK-07.1"), bAssigned, FString::Printf(TEXT("the late joiner's tick offset was not assigned within %d engine frames of its connect"), MaxAssignFrames)))
	{
		return;
	}
	const int32 AssignedFrame = Fixture.GetEngineFrame();
	Fixture.TickFrames(bServerHitches ? 450 : 120);
	const int32 EndFrame = Fixture.GetEngineFrame();

	int32 MinLead = 0;
	int32 MaxLead = 0;
	MeasureLead(JoinerClient, EndFrame - 60, EndFrame, MinLead, MaxLead);
	const int32 TargetLead = GetTargetLead(JoinerClient, LagFrames);
	LogValue(TEXT("JoinerLeadMin"), MinLead);
	LogValue(TEXT("JoinerLeadMax"), MaxLead);
	Check(TEXT("TCK-07.2"), MinLead == TargetLead && MaxLead == TargetLead, FString::Printf(TEXT("the late joiner leads the server by %d to %d server frames over the last 60 frames, expected %d"), MinLead, MaxLead, TargetLead));

	int32 NumStepsCompared = 0;
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const int32 NumPhysicsThreadMismatches = Fixture.GetFrames().CountPhysicsThreadMismatches(JoinerWorld, Fixture.GetFrames().FindGameThreadRow(JoinerWorld, AssignedFrame), NumStepsCompared);
	Check(TEXT("TCK-07.3"), NumPhysicsThreadMismatches == 0 && NumStepsCompared >= 60, FString::Printf(TEXT("late joiner, physics thread: local frame plus tick offset differs from the server frame the game thread gave the step on %d of %d steps"), NumPhysicsThreadMismatches, NumStepsCompared));

	const int32 ObserverOffsetAfter = Fixture.GetClientPlayerController(ObserverClient)->GetNetworkPhysicsTickOffset();
	const int32 OwnerOffsetAfter = Fixture.GetClientPlayerController(OwnerClient)->GetNetworkPhysicsTickOffset();
	LogValue(TEXT("ObserverOffsetMoved"), ObserverOffsetAfter - ObserverOffsetBefore);
	LogValue(TEXT("OwnerOffsetMoved"), OwnerOffsetAfter - OwnerOffsetBefore);
	if (!bServerHitches)
	{
		/** A server hitch moves every client's lead by itself; the run without one shows that the join does not. */
		Check(TEXT("TCK-07.4"), ObserverOffsetAfter == ObserverOffsetBefore && (bOwnerClockFast || OwnerOffsetAfter == OwnerOffsetBefore),
			FString::Printf(TEXT("the join moved the tick offset of a client that was already there (owner %d to %d, observer %d to %d)"), OwnerOffsetBefore, OwnerOffsetAfter, ObserverOffsetBefore, ObserverOffsetAfter));
	}

	AddClientRowsToRecorderHash(JoinerClient, AssignedFrame);
	AddClientRowsToRecorderHash(ObserverClient, BeforeJoinFrame);
}

void FNetPhysFlowTickSpec::RunFrameRate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 TicksPerFrame, int32 FramePeriod)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context));
	if (!Pawn.IsValid())
	{
		return;
	}
	/** The owner's frames take FramePeriod / TicksPerFrame of a step and its clock keeps the server's rate; its packets are held about as long as before. */
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const float StepSeconds = Fixture.GetStepSeconds();
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * static_cast<float>(FramePeriod) / static_cast<float>(TicksPerFrame));
	Fixture.SetTickCadence(OwnerWorld, TicksPerFrame, FramePeriod);
	Fixture.SetLagFrames(OwnerWorld, static_cast<uint32>(FMath::CeilToInt32(static_cast<float>(LagFrames * TicksPerFrame) / static_cast<float>(FramePeriod))));

	const int32 SettleFrames = 300;
	TickWithChangingInput(Pawn, SettleFrames);
	const int32 StartFrame = Fixture.GetEngineFrame();
	const int32 NumFrames = 300;
	TickWithChangingInput(Pawn, NumFrames);
	const int32 EndFrame = Fixture.GetEngineFrame();

	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, EndFrame);
	Check(TEXT("TCK-08.1"), NumOffsetChanges == 0, FString::Printf(TEXT("the owner's tick offset changed %d times in %d frames at %d ticks every %d engine frames"), NumOffsetChanges, NumFrames, TicksPerFrame, FramePeriod));

	int32 MinLead = 0;
	int32 MaxLead = 0;
	MeasureLead(OwnerClient, StartFrame, EndFrame, MinLead, MaxLead);
	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	MeasureScale(OwnerClient, StartFrame, EndFrame, MinScale, MaxScale);
	LogValue(TEXT("LeadMin"), MinLead);
	LogValue(TEXT("LeadMax"), MaxLead);
	LogValue(TEXT("ScaleMin"), MinScale);
	LogValue(TEXT("ScaleMax"), MaxScale);
	LogValue(TEXT("TargetLead"), GetTargetLead(OwnerClient, LagFrames));

	/** One input per physics step reaches the server in time: every step the server ran applied the input the owner built for that frame. */
	CheckInputsArrive(TEXT("TCK-08.2"), Pawn, NumFrames - 30, TEXT("at the owner's frame rate"));

	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

void FNetPhysFlowTickSpec::RunExternallyDrivenOffset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpSynced(MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const float StepSeconds = Fixture.GetStepSeconds();
	APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	Fixture.TickFrames(60);
	const int32 TargetLead = GetTargetLead(OwnerClient, LagFrames);

	/** A fast clock first, so the stock dilation holds a scale that is not 1 when the claim is made. */
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * 1.05f);
	Fixture.TickFrames(60);
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds);
	const float ScaleBeforeClaim = GetScale(OwnerClient);
	OwnerController->SetNetworkPhysicsTickOffsetExternallyDriven(true);
	const float ScaleAtClaim = GetScale(OwnerClient);
	Check(TEXT("TCK-12.1"), ScaleBeforeClaim != 1.0f && ScaleAtClaim == 1.0f, FString::Printf(TEXT("the claim resets the scene's delta time scale to 1 (%.5f before the claim, %.5f after)"), ScaleBeforeClaim, ScaleAtClaim));

	/** An offset seven frames from the stock one, held for longer than the 5 s after which the stock handshake would reassign. */
	const int32 StockOffset = OwnerController->GetNetworkPhysicsTickOffset();
	const int32 DrivenOffset = StockOffset + 7;
	OwnerController->SetNetworkPhysicsTickOffset(DrivenOffset, true, Fixture.GetClientWorld(OwnerClient)->GetTimeSeconds());
	const int32 ClaimFrame = Fixture.GetEngineFrame();
	Fixture.TickFrames(1);
	const int32 ClaimRow = Fixture.GetFrames().NumGameThreadFrames(OwnerWorld) - 1;
	Fixture.TickFrames(240);
	const int32 ReleaseFrame = Fixture.GetEngineFrame();

	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, ClaimFrame + 2, ReleaseFrame);
	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	MeasureScale(OwnerClient, ClaimFrame + 1, ReleaseFrame, MinScale, MaxScale);
	Check(TEXT("TCK-12.2"), OwnerController->GetNetworkPhysicsTickOffset() == DrivenOffset && NumOffsetChanges == 0 && MinScale == 1.0f && MaxScale == 1.0f,
		FString::Printf(TEXT("while claimed for 8 s the offset is %d (driven %d), changed %d times, and the scale ran from %.5f to %.5f; expected the driven offset and a scale of 1 throughout"), OwnerController->GetNetworkPhysicsTickOffset(), DrivenOffset, NumOffsetChanges, MinScale, MaxScale));

	const int32 NumGameThreadMismatches = CountGameThreadMismatches(ClaimRow);
	int32 NumStepsCompared = 0;
	const int32 NumPhysicsThreadMismatches = Fixture.GetFrames().CountPhysicsThreadMismatches(OwnerWorld, ClaimRow, NumStepsCompared);
	const int32 LastStepRow = Fixture.GetFrames().NumPhysicsThreadSteps(OwnerWorld) - 1;
	const int32 PhysicsThreadOffset = Fixture.GetFrames().GetPhysicsThreadStep(OwnerWorld, LastStepRow).TickOffset;
	Check(TEXT("TCK-12.3"), NumGameThreadMismatches == 0 && NumPhysicsThreadMismatches == 0 && NumStepsCompared >= 120 && PhysicsThreadOffset == DrivenOffset,
		FString::Printf(TEXT("every reader follows the driven offset: %d game thread mismatches, %d physics thread mismatches over %d steps, physics thread offset %d (driven %d)"), NumGameThreadMismatches, NumPhysicsThreadMismatches, NumStepsCompared, PhysicsThreadOffset, DrivenOffset));

	/** Released, the stock handshake finds the client seven frames ahead and brings the lead back. */
	OwnerController->SetNetworkPhysicsTickOffsetExternallyDriven(false);
	const int32 FramesToRecover = TickUntilLeadIsOnTarget(OwnerClient, LagFrames, 0, 450);
	LogValue(TEXT("FramesToRecoverAfterRelease"), FramesToRecover);
	/** The lead can land one frame off first; the last frame of error takes the dilation 42 frames. */
	Fixture.TickFrames(150);
	float EndMinScale = 0.0f;
	float EndMaxScale = 0.0f;
	MeasureScale(OwnerClient, Fixture.GetEngineFrame() - 30, Fixture.GetEngineFrame(), EndMinScale, EndMaxScale);
	Check(TEXT("TCK-12.4"), FramesToRecover != INDEX_NONE && GetLead(OwnerClient) == TargetLead && EndMinScale == 1.0f && EndMaxScale == 1.0f,
		FString::Printf(TEXT("after the release the lead is %d (expected %d) and the scale runs from %.5f to %.5f (expected 1)"), GetLead(OwnerClient), TargetLead, EndMinScale, EndMaxScale));

	AddClientRowsToRecorderHash(OwnerClient, ClaimFrame);
}

void FNetPhysFlowTickSpec::RunHandshakeOffBeforeSync(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}
	Fixture.ResetStatusSummaries();
	TickWithChangingInput(Pawn, 150);

	Check(TEXT("TCK-15.1"), !Fixture.IsTickOffsetAssigned(OwnerClient) && !Fixture.IsTickOffsetAssigned(ObserverClient), TEXT("no client has a tick offset 5 s after the pawn was possessed with the handshake off"));

	/** Without an offset the owner sends no input: nothing the server applies carries a move. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex);
	int32 NumServerInputs = 0;
	int32 NumServerInputsWithMove = 0;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		NumServerInputs += Row.Kind == ENetPhysPawnCallback::ApplyInput ? 1 : 0;
		NumServerInputsWithMove += (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.Value != 0.0f) ? 1 : 0;
	}
	LogValue(TEXT("ServerInputsApplied"), NumServerInputs);
	Check(TEXT("TCK-15.2"), NumServerInputsWithMove == 0, FString::Printf(TEXT("the server applied %d inputs with a move in them although the owner has no tick offset to send inputs under"), NumServerInputsWithMove));

	/** The owner's status for the pawn names why Resimulation does not run. */
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Pawn, OwnerClient);
	LogValue(TEXT("OwnerPolls"), Summary.NumPolls);
	LogValue(TEXT("OwnerPollsWithTarget"), Summary.NumPollsWithTarget);
	LogValue(TEXT("OwnerFallbackReasonsSeen"), Summary.FallbackReasonsSeen);
	LogValue(TEXT("OwnerEffectiveModesSeen"), Summary.EffectiveModesSeen);
	const uint32 NoneReasonBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None);
	Check(TEXT("TCK-15.3"), Summary.NumPollsWithTarget > 0 && (Summary.FallbackReasonsSeen & ~NoneReasonBit) != 0 && (Summary.FallbackReasonsSeen & NoneReasonBit) == 0,
		FString::Printf(TEXT("the owner's status for the pawn had a target on %d of %d polls and showed the fallback reasons 0x%x; expected a target with a fallback reason on every poll"), Summary.NumPollsWithTarget, Summary.NumPolls, Summary.FallbackReasonsSeen));

	RecorderHash.Add(NumServerInputsWithMove);
	RecorderHash.Add(static_cast<int32>(Summary.FallbackReasonsSeen));
}

void FNetPhysFlowTickSpec::RunHandshakeOffAfterSync(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpSynced(MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const float StepSeconds = Fixture.GetStepSeconds();
	Fixture.TickFrames(60);
	const int32 LeadBefore = GetLead(OwnerClient);
	const int32 StartFrame = Fixture.GetEngineFrame();

	/** The variable is process-wide, so both clients stop reporting; only the owner's clock drifts. */
	Fixture.GetSettings().SetInt(TEXT("np2.TickOffsetUpdateIntervalTime"), 0);
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * 1.05f);
	const int32 NumFrames = 300;
	Fixture.TickFrames(NumFrames);
	const int32 EndFrame = Fixture.GetEngineFrame();

	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, EndFrame);
	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	MeasureScale(OwnerClient, StartFrame + 30, EndFrame, MinScale, MaxScale);
	const int32 LeadAfter = GetLead(OwnerClient);
	LogValue(TEXT("LeadBefore"), LeadBefore);
	LogValue(TEXT("LeadAfter"), LeadAfter);
	/** Pinned: with the handshake off the offset freezes and nothing corrects the drift, 15 frames in 10 s at 5 percent. */
	Check(TEXT("TCK-15b.1"), NumOffsetChanges == 0 && Fixture.IsTickOffsetAssigned(OwnerClient), FString::Printf(TEXT("the frozen offset changed %d times"), NumOffsetChanges));
	Check(TEXT("TCK-15b.2"), LeadAfter - LeadBefore >= 13 && LeadAfter - LeadBefore <= 16 && MinScale == MaxScale,
		FString::Printf(TEXT("the lead drifted from %d to %d in %d frames at a clock 5 percent fast (14 to 15 frames expected with nothing correcting it) and the scale ran from %.5f to %.5f (expected to stand still)"), LeadBefore, LeadAfter, NumFrames, MinScale, MaxScale));

	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

void FNetPhysFlowTickSpec::RunStepCap(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpSynced(MakeFixtureOptions(Context)))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	Fixture.TickFrames(60);
	const int32 TargetLead = GetTargetLead(OwnerClient, LagFrames);
	const int32 StartFrame = Fixture.GetEngineFrame();
	const int32 SolverFrameBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(OwnerClient));
	const int32 LeadBefore = GetLead(OwnerClient);

	/** Five frames in one for the owner, with no step pending: five steps of time, of which the cap of three steps per game tick lets three through. */
	TickHitch(OwnerWorld, 5, FNetPhysBodyId());
	const int32 StepsRun = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(OwnerClient)) - SolverFrameBefore;
	const int32 LeadAfter = GetLead(OwnerClient);
	LogValue(TEXT("StepsRunInLongFrame"), StepsRun);
	LogValue(TEXT("LeadBefore"), LeadBefore);
	LogValue(TEXT("LeadAfter"), LeadAfter);
	Check(TEXT("TCK-17.1"), StepsRun == 3 && LeadAfter == LeadBefore - 2, FString::Printf(TEXT("a frame of five steps of time ran %d steps (three expected under the cap) and moved the lead from %d to %d (two less expected: the two dropped steps)"), StepsRun, LeadBefore, LeadAfter));

	/** The owner is two frames behind where the server wants it; the dilation speeds it up until it is back. */
	const int32 FramesToRecover = TickUntilLeadIsOnTarget(OwnerClient, LagFrames, 0, 300);
	LogValue(TEXT("FramesToRecover"), FramesToRecover);
	Fixture.TickFrames(60);
	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	MeasureScale(OwnerClient, StartFrame, Fixture.GetEngineFrame(), MinScale, MaxScale);
	LogValue(TEXT("ScaleMin"), MinScale);
	LogValue(TEXT("ScaleMax"), MaxScale);
	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, Fixture.GetEngineFrame());
	Check(TEXT("TCK-17.2"), FramesToRecover != INDEX_NONE && GetLead(OwnerClient) == TargetLead && MaxScale > 1.0f && NumOffsetChanges == 0,
		FString::Printf(TEXT("after the long frame the lead is %d (expected %d), the scale went up to %.5f (expected above 1 while recovering) and the offset changed %d times (expected none)"), GetLead(OwnerClient), TargetLead, MaxScale, NumOffsetChanges));

	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

void FNetPhysFlowTickSpec::RunZeroDelta(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A body that drifts at about 300 cm/s with no gravity and nothing to touch: every full step moves it about as far as the step before. */
	const double Speed = 300.0;
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 500.0);
	BodyParams.LinearVelocity = FVector(Speed, 0.0, 0.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const float StepSeconds = Fixture.GetStepSeconds();
	const int32 StartFrame = Fixture.GetEngineFrame();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 SolverFrameBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(OwnerClient));
	const int32 ZeroStepServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumStepRowsBefore = Fixture.GetFrames().NumPhysicsThreadSteps(OwnerWorld);

	Fixture.SetFrameSeconds(OwnerWorld, 0.0f);
	Fixture.TickFrames(1);
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds);
	const int32 StepsRun = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(OwnerClient)) - SolverFrameBefore;
	const int32 StepRowsAdded = Fixture.GetFrames().NumPhysicsThreadSteps(OwnerWorld) - NumStepRowsBefore;
	Fixture.TickFrames(2);

	/** What the owner's body moved over the step of the zero-delta tick and over the step before it, as the owner first simulated them. */
	FNetPhysStateRow Earlier;
	FNetPhysStateRow Before;
	FNetPhysStateRow After;
	const bool bHasRows = Recorder.FindState(OwnerWorld, Body.Index, ZeroStepServerFrame - 1, ENetPhysPass::First, Earlier) && Recorder.FindState(OwnerWorld, Body.Index, ZeroStepServerFrame, ENetPhysPass::First, Before)
		&& Recorder.FindState(OwnerWorld, Body.Index, ZeroStepServerFrame + 1, ENetPhysPass::First, After);
	const double MovedCm = After.Position.X - Before.Position.X;
	const double MovedStepBeforeCm = Before.Position.X - Earlier.Position.X;
	LogValue(TEXT("StepsRunInZeroDeltaTick"), StepsRun);
	LogValue(TEXT("StepCallbacksInZeroDeltaTick"), StepRowsAdded);
	LogValue(TEXT("MovedInZeroDeltaStepCm"), MovedCm);
	LogValue(TEXT("MovedInStepBeforeCm"), MovedStepBeforeCm);

	/** Characterization: a tick that passes no time flushes the solver with one step, and that step is a full fixed step with its callbacks, so the frame number stays one step of time. */
	Check(TEXT("TCK-18.1"), StepsRun == 1 && StepRowsAdded == 1 && bHasRows && MovedStepBeforeCm > 5.0 && FMath::IsNearlyEqual(MovedCm, MovedStepBeforeCm, 0.01 * MovedStepBeforeCm),
		FString::Printf(TEXT("a world tick with delta 0 advanced the owner's solver by %d frames (%d with their step callbacks) and moved a drifting body by %.3f cm in that frame, against %.3f cm in the step before; pinned: one full step"), StepsRun, StepRowsAdded, MovedCm, MovedStepBeforeCm));

	/** The flush step stands where the step of a frame of normal length would have stood, so in frames the owner is where it was; the step of time it did not have is invisible to the handshake. */
	const int32 LeadAfterZeroTick = GetLead(OwnerClient);
	Fixture.TickFrames(150);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, Fixture.GetEngineFrame());
	const int32 TargetLead = GetTargetLead(OwnerClient, static_cast<int32>(Fixture.GetLagFrames()));
	LogValue(TEXT("OwnerResimsAfter"), NumResims);
	LogValue(TEXT("LeadAfterZeroTick"), LeadAfterZeroTick);
	LogValue(TEXT("LeadAtEnd"), GetLead(OwnerClient));
	Check(TEXT("TCK-18.2"), LeadAfterZeroTick == TargetLead && GetLead(OwnerClient) == TargetLead && NumResims == 0 && NumOffsetChanges == 0,
		FString::Printf(TEXT("after one tick with delta 0 the owner's lead is %d and %d at the end (target %d, pinned: unchanged), it resimulated %d times and its tick offset changed %d times (expected neither)"), LeadAfterZeroTick, GetLead(OwnerClient), TargetLead, NumResims, NumOffsetChanges));

	RecorderHash.Add(StepsRun);
	RecorderHash.Add(StepRowsAdded);
	Recorder.AddRowsToHash(RecorderHash, ZeroStepServerFrame);
}

void FNetPhysFlowTickSpec::RunOffsetChangeWithDataInFlight(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A body that drifts at about 300 cm/s with no gravity: three frames of offset are about 30 cm of it. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 500.0);
	BodyParams.LinearVelocity = FVector(300.0, 0.0, 0.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	LogValue(TEXT("OwnerResimsBeforeChange"), NumResimsBefore);

	/** The owner's offset moves by three frames while states stamped under the old mapping are still on their way; the claim keeps the stock handshake from moving it back. */
	APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	const int32 OffsetShift = 3;
	OwnerController->SetNetworkPhysicsTickOffsetExternallyDriven(true);
	OwnerController->SetNetworkPhysicsTickOffset(OwnerController->GetNetworkPhysicsTickOffset() + OffsetShift, true, Fixture.GetClientWorld(OwnerClient)->GetTimeSeconds());
	Fixture.TickFrames(1);
	const int32 ChangeFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.TickFrames(90);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerResimsAfterChange"), NumResims);
	/** Characterization: a state keeps the offset it was received under for its resimulation request while the compare uses the live one, so every state in flight at the change asks for a correction of its own. */
	const int32 MaxResims = static_cast<int32>(Fixture.GetLagFrames()) + 1;
	Check(TEXT("TCK-13.1"), NumResims >= 1 && NumResims <= MaxResims, FString::Printf(TEXT("the owner resimulated %d times in 3 s after its tick offset moved by %d frames; at least one and at most one per state in flight (%d) expected, not a run of them"), NumResims, OffsetShift, MaxResims));

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, ChangeFrame + 30, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("OwnerErrorAfterChangeCm"), ErrorCm);
	LogValue(TEXT("FramesCompared"), NumFramesCompared);
	Check(TEXT("TCK-13.2"), NumFramesCompared >= 20 && ErrorCm <= 2.0, FString::Printf(TEXT("from one second after the change the owner's body is at most %.3f cm from the server's at the same server frame over %d frames; tolerance 2 cm: received states map to the local frame of the new offset"), ErrorCm, NumFramesCompared));

	int32 NumStepsCompared = 0;
	const int32 NumPhysicsThreadMismatches = Fixture.GetFrames().CountPhysicsThreadMismatches(OwnerWorld, Fixture.GetFrames().FindGameThreadRow(OwnerWorld, Fixture.GetEngineFrame() - 60), NumStepsCompared);
	Check(TEXT("TCK-13.3"), NumPhysicsThreadMismatches == 0 && NumStepsCompared >= 30, FString::Printf(TEXT("after the change the physics thread's local frame plus offset differs from the server frame the game thread gave the step on %d of %d steps"), NumPhysicsThreadMismatches, NumStepsCompared));

	Recorder.AddRowsToHash(RecorderHash, ChangeFrame);
}

void FNetPhysFlowTickSpec::RunPause(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context));
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithChangingInput(Pawn, 90);
	const int32 StartFrame = Fixture.GetEngineFrame();

	/** The server pauses for the owner's player; the pause replicates and reaches the clients a lag later. */
	APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	bool bPaused = false;
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture.GetServerWorld());
		bPaused = ServerController != nullptr && ServerController->SetPause(true);
	}
	TickWithChangingInput(Pawn, 30);
	const int32 ServerFrameWhilePaused = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld());
	const int32 OwnerFrameWhilePaused = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(OwnerClient));
	TickWithChangingInput(Pawn, 60);
	const int32 ServerStepsWhilePaused = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld()) - ServerFrameWhilePaused;
	const int32 OwnerStepsWhilePaused = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(OwnerClient)) - OwnerFrameWhilePaused;
	LogValue(TEXT("ServerStepsWhilePaused"), ServerStepsWhilePaused);
	LogValue(TEXT("OwnerStepsWhilePaused"), OwnerStepsWhilePaused);
	Check(TEXT("TCK-16.Script"), bPaused && ServerStepsWhilePaused == 0 && OwnerStepsWhilePaused == 0, FString::Printf(TEXT("the pause took (%d) and over 60 paused frames the server ran %d physics steps and the owner %d; none expected"), bPaused ? 1 : 0, ServerStepsWhilePaused, OwnerStepsWhilePaused));
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture.GetServerWorld());
		if (ServerController != nullptr)
		{
			ServerController->SetPause(false);
		}
	}
	CheckClocksRecovered(TEXT("TCK-16"), Pawn, StartFrame, TEXT("after a pause of 3 s"));
}

void FNetPhysFlowTickSpec::RunTimeDilationRamp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyId Pawn = SetUpPawn(MakeFixtureOptions(Context));
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithChangingInput(Pawn, 90);
	const int32 StartFrame = Fixture.GetEngineFrame();
	AWorldSettings* ServerSettings = Fixture.GetServerWorld()->GetWorldSettings();

	/** Slow motion set on the server, another value every frame for 2 s down to 0.05, held for 2 s, then back to 1 at once; it replicates and reaches the clients a lag later. */
	const int32 RampFrames = 60;
	for (int32 Frame = 1; Frame <= RampFrames; ++Frame)
	{
		ServerSettings->SetTimeDilation(FMath::Lerp(1.0f, 0.05f, static_cast<float>(Frame) / static_cast<float>(RampFrames)));
		TickWithChangingInput(Pawn, 1);
	}
	const int32 ServerFrameAtHold = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld());
	TickWithChangingInput(Pawn, 60);
	const int32 ServerStepsInHold = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld()) - ServerFrameAtHold;
	LogValue(TEXT("ServerStepsIn60FramesAtDilation005"), ServerStepsInHold);
	Check(TEXT("TCK-16b.Script"), ServerStepsInHold >= 2 && ServerStepsInHold <= 4, FString::Printf(TEXT("at a time dilation of 0.05 the server ran %d physics steps in 60 frames; 3 expected"), ServerStepsInHold));
	ServerSettings->SetTimeDilation(1.0f);
	CheckClocksRecovered(TEXT("TCK-16b"), Pawn, StartFrame, TEXT("after a slow-motion ramp to 0.05 and back"));
}

void FNetPhysFlowTickSpec::CheckClocksRecovered(const TCHAR* IdPrefix, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 StartFrame, const TCHAR* What)
{
	using namespace UE::NetPhysics::Tests;

	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	/** Ten seconds: enough for the dilation to take out an error of a few frames, and for one reassignment by the 5 s timer if it does not. */
	TickWithChangingInput(Pawn, 300);
	const int32 EndFrame = Fixture.GetEngineFrame();
	const int32 TargetLead = GetTargetLead(OwnerClient, LagFrames);
	int32 MinLead = 0;
	int32 MaxLead = 0;
	MeasureLead(OwnerClient, EndFrame - 30, EndFrame, MinLead, MaxLead);
	const int32 NumOffsetChanges = CountOffsetChanges(OwnerClient, StartFrame + 1, EndFrame);
	LogValue(TEXT("OffsetChanges"), NumOffsetChanges);
	LogValue(TEXT("LeadMinAtEnd"), MinLead);
	LogValue(TEXT("LeadMaxAtEnd"), MaxLead);
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), MinLead == TargetLead && MaxLead == TargetLead && NumOffsetChanges <= 1,
		FString::Printf(TEXT("%s the owner's lead runs from %d to %d over the last 30 frames (target %d) and its tick offset was reassigned %d times (at most once expected)"), What, MinLead, MaxLead, TargetLead, NumOffsetChanges));

	CheckInputsArrive(*FString::Printf(TEXT("%s.2"), IdPrefix), Pawn, 60, What);

	const int32 MaxOwnerSteps = MeasureMaxStepsPerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient), StartFrame, EndFrame);
	const int32 MaxServerSteps = MeasureMaxStepsPerFrame(FNetPhysFixture::ServerWorldIndex, StartFrame, EndFrame);
	LogValue(TEXT("MaxOwnerStepsPerFrame"), MaxOwnerSteps);
	LogValue(TEXT("MaxServerStepsPerFrame"), MaxServerSteps);
	Check(*FString::Printf(TEXT("%s.3"), IdPrefix), MaxOwnerSteps <= 3 && MaxServerSteps <= 3, FString::Printf(TEXT("%s the owner ran up to %d physics steps in one frame and the server up to %d; never more than the cap of 3 expected"), What, MaxOwnerSteps, MaxServerSteps));

	AddClientRowsToRecorderHash(OwnerClient, StartFrame);
}

int32 FNetPhysFlowTickSpec::MeasureMaxStepsPerFrame(int32 WorldIndex, int32 FromEngineFrame, int32 ToEngineFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	int32 MaxSteps = 0;
	for (int32 EngineFrame = FromEngineFrame + 1; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 Row = Frames.FindGameThreadRow(WorldIndex, EngineFrame);
		if (Row < 1)
		{
			continue;
		}
		MaxSteps = FMath::Max(MaxSteps, Frames.GetGameThreadFrame(WorldIndex, Row).SolverFrame - Frames.GetGameThreadFrame(WorldIndex, Row - 1).SolverFrame);
	}
	return MaxSteps;
}

int32 FNetPhysFlowTickSpec::CountGameThreadMismatches(int32 FirstRow) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	int32 NumMismatches = 0;
	for (int32 Row = FirstRow; Row < Frames.NumGameThreadFrames(OwnerWorld); ++Row)
	{
		const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(OwnerWorld, Row);
		NumMismatches += (Frame.UpcomingServerFrame != Frame.NextStep + Frame.TickOffset) ? 1 : 0;
	}
	return NumMismatches;
}

int32 FNetPhysFlowTickSpec::CountOffsetChanges(int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	int32 NumChanges = 0;
	for (int32 EngineFrame = FromEngineFrame; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 Row = Frames.FindGameThreadRow(ClientWorld, EngineFrame);
		if (Row < 1)
		{
			continue;
		}
		const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(ClientWorld, Row);
		const FNetPhysGameThreadFrame Previous = Frames.GetGameThreadFrame(ClientWorld, Row - 1);
		NumChanges += (Frame.TickOffset != Previous.TickOffset || !Frame.bTickOffsetAssigned) ? 1 : 0;
	}
	return NumChanges;
}

void FNetPhysFlowTickSpec::MeasureLead(int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame, int32& OutMinLead, int32& OutMaxLead) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	OutMinLead = MAX_int32;
	OutMaxLead = MIN_int32;
	for (int32 EngineFrame = FromEngineFrame; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 ClientRow = Frames.FindGameThreadRow(ClientWorld, EngineFrame);
		const int32 ServerRow = Frames.FindGameThreadRow(FNetPhysFixture::ServerWorldIndex, EngineFrame);
		if (ClientRow == INDEX_NONE || ServerRow == INDEX_NONE)
		{
			continue;
		}
		const FNetPhysGameThreadFrame Client = Frames.GetGameThreadFrame(ClientWorld, ClientRow);
		const FNetPhysGameThreadFrame Server = Frames.GetGameThreadFrame(FNetPhysFixture::ServerWorldIndex, ServerRow);
		const int32 Lead = Client.SolverFrame + Client.TickOffset - Server.SolverFrame;
		OutMinLead = FMath::Min(OutMinLead, Lead);
		OutMaxLead = FMath::Max(OutMaxLead, Lead);
	}
}

void FNetPhysFlowTickSpec::MeasureScale(int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame, float& OutMinScale, float& OutMaxScale) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	OutMinScale = TNumericLimits<float>::Max();
	OutMaxScale = TNumericLimits<float>::Lowest();
	for (int32 EngineFrame = FromEngineFrame; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 Row = Frames.FindGameThreadRow(ClientWorld, EngineFrame);
		if (Row == INDEX_NONE)
		{
			continue;
		}
		const float Scale = Frames.GetGameThreadFrame(ClientWorld, Row).DeltaTimeScale;
		OutMinScale = FMath::Min(OutMinScale, Scale);
		OutMaxScale = FMath::Max(OutMaxScale, Scale);
	}
}

void FNetPhysFlowTickSpec::AddClientRowsToRecorderHash(int32 ClientIndex, int32 FromEngineFrame)
{
	using namespace UE::NetPhysics::Tests;

	/** Frames relative to the first row: where the solvers stand when the fixture starts depends on the connect, not on the case. */
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const int32 FirstClientRow = Frames.FindGameThreadRow(ClientWorld, FromEngineFrame);
	const int32 FirstServerRow = Frames.FindGameThreadRow(FNetPhysFixture::ServerWorldIndex, FromEngineFrame);
	if (FirstClientRow == INDEX_NONE || FirstServerRow == INDEX_NONE)
	{
		return;
	}
	const FNetPhysGameThreadFrame FirstClient = Frames.GetGameThreadFrame(ClientWorld, FirstClientRow);
	const FNetPhysGameThreadFrame FirstServer = Frames.GetGameThreadFrame(FNetPhysFixture::ServerWorldIndex, FirstServerRow);
	const int32 NumRows = Frames.NumGameThreadFrames(ClientWorld) - FirstClientRow;
	for (int32 Index = 0; Index < NumRows; ++Index)
	{
		const FNetPhysGameThreadFrame Client = Frames.GetGameThreadFrame(ClientWorld, FirstClientRow + Index);
		const FNetPhysGameThreadFrame Server = Frames.GetGameThreadFrame(FNetPhysFixture::ServerWorldIndex, FirstServerRow + Index);
		RecorderHash.Add(Client.EngineFrame - FirstClient.EngineFrame);
		RecorderHash.Add(Client.SolverFrame - FirstClient.SolverFrame);
		RecorderHash.Add(Server.SolverFrame - FirstServer.SolverFrame);
		RecorderHash.Add(Client.SolverFrame + Client.TickOffset - Server.SolverFrame);
		RecorderHash.Add(static_cast<double>(Client.DeltaTimeScale));
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
