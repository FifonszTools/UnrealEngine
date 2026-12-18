// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/ChaosScene.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathDilation
{
	/** The time dilation console variables of a block of reports, at the values the fixture baseline pins. */
	struct FDilationSettings
	{
		float Amount = 0.025f;
		bool bEscalation = true;
		float EscalationDecay = 0.05f;
		float EscalationDecayMax = 0.5f;
		float Min = 0.75f;
		float Max = 1.25f;
	};

	/** The scale the server answers a report with whose predicted frame is Offset frames past the server's target frame. */
	static float GetExpectedDilation(int32 Offset, const FDilationSettings& Settings)
	{
		const int32 UsedOffset = Settings.bEscalation ? Offset : FMath::Clamp(Offset, -1, 1);
		const float Decay = FMath::Clamp(1.0f - Settings.EscalationDecay * static_cast<float>(FMath::Abs(UsedOffset)), Settings.EscalationDecayMax, 1.0f);
		return FMath::Clamp(1.0f + Settings.Amount * static_cast<float>(-UsedOffset) * Decay, Settings.Min, Settings.Max);
	}

	/** One report of a dilation table: the offset of its predicted frame and the scale worked out by hand for the settings of its block. */
	struct FDilationRow
	{
		int32 Offset = 0;
		float Scale = 1.0f;
	};

	/** One report of a size limit table: the offset of its predicted frame and whether the server has to set the offset up again. */
	struct FSizeLimitRow
	{
		int32 Offset = 0;
		bool bSetup = false;
	};

	/** What one crafted report did to the owner, read after the replies had time to arrive. */
	struct FReportResult
	{
		bool bSent = false;
		int32 EngineFrame = INDEX_NONE;
		double ServerSeconds = 0.0;
		int32 TargetFrame = INDEX_NONE;
		/** The tick offset a set-up reply to this report gives the owner. */
		int32 OffsetOnSetup = 0;
		int32 OffsetBefore = 0;
		int32 Offset = 0;
		bool bAssigned = false;
		float Scale = 0.0f;
		/** Fixture ticks until the owner's scene scale was written, INDEX_NONE when no dilation reply arrived. */
		int32 AckFrames = INDEX_NONE;
		/** Fixture ticks until the owner's offset was set up, INDEX_NONE when no set-up reply arrived. */
		int32 SetupFrames = INDEX_NONE;
	};
}

/** Unit.Math: the time dilation and the offset set-up the server answers a client's physics timestamp report with. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathDilationSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up with the clients' own reports off, so every report the server gets is one the case crafted. */
	bool SetUpWithoutClientReports();
	/** The above, then the two reports a connecting client sends: one without a predicted frame and one on target. Checks under Id that both sides hold the offset. */
	bool SetUpAssigned(const TCHAR* Id);
	/** The frame the server steers the owner to now: its upcoming frame plus its buffer for the owner, in frames. */
	int32 GetTargetFrame() const;
	/** Hands the server's controller of the owner one report and ticks until its replies have arrived. */
	UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult SendReport(int32 PredictedServerFrame, int32 LocalFrame);
	/** A report whose predicted frame is Offset frames past the target frame, with a local frame that makes a set-up reply recognisable. */
	UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult ReportOffset(int32 Offset);
	/** Checks under Id that a report was answered with ExpectedScale and, as bExpectSetup says, with or without a new offset. */
	bool CheckReport(const TCHAR* Id, const UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult& Result, int32 Offset, bool bExpectSetup, float ExpectedScale);
	/** Sets the dilation console variables, sends a report on target and then one per row, checking each scale under Id. */
	bool RunDilationRows(const TCHAR* Id, const UE::NetPhysics::Tests::Private::UnitMathDilation::FDilationSettings& Settings, TConstArrayView<UE::NetPhysics::Tests::Private::UnitMathDilation::FDilationRow> Rows);
	/** Sets the size limit, sends a report on target and then one per row, checking under Id that the offset is set up again exactly where the row says. */
	bool RunSizeLimitRows(const TCHAR* Id, int32 SizeLimitMilliseconds, TConstArrayView<UE::NetPhysics::Tests::Private::UnitMathDilation::FSizeLimitRow> Rows);
	/** Ticks until the fixture has run NumFrames engine frames since the report of Result was handed over. */
	void TickUntilFramesSince(const UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult& Result, int32 NumFrames);

	static constexpr int32 OwnerClient = 0;
	/** The lag of a reply plus the tick that sends it, the tick that reads it and three ticks of slack. */
	static constexpr int32 ReplyFrames = 8;
	/** No crafted frame is negative from this server frame on. */
	static constexpr int32 MinServerFrame = 128;
	/** Written to the owner's scene before a report: outside every dilation range a case sets, so a scale read afterwards is the reply to that report. */
	static constexpr float SentinelScale = 1.5f;
	static constexpr float ScaleTolerance = 1.0e-5f;

	int32 NextOffsetOnSetup = 40;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathDilationSpec)

void FNetPhysUnitMathDilationSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathDilation;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-04 No time dilation before a valid predicted frame.ByBehaviour"), [this]()
	{
		if (!SetUpWithoutClientReports())
		{
			return;
		}
		APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
		APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
		if (!Check(TEXT("U-MAT-04.1"), ServerController != nullptr && OwnerController != nullptr && !ServerController->GetNetworkPhysicsTickOffsetAssigned() && !OwnerController->GetNetworkPhysicsTickOffsetAssigned(),
			TEXT("with the clients' reports off neither the server's controller of the owner nor the owner's own has a tick offset assigned")))
		{
			return;
		}
		CA_ASSUME(ServerController != nullptr && OwnerController != nullptr);

		/** A client without an offset reports no predicted frame: the server sets the offset up and sends no dilation. */
		const int32 FirstOffset = NextOffsetOnSetup++;
		const FReportResult First = SendReport(INDEX_NONE, GetTargetFrame() - FirstOffset);
		LogValue(TEXT("FirstSetupFrames"), First.SetupFrames);
		Check(TEXT("U-MAT-04.2"), First.SetupFrames != INDEX_NONE && First.bAssigned && First.Offset == FirstOffset,
			FString::Printf(TEXT("a report without a predicted frame: the owner's offset is %d (assigned %d, set-up reply after %d ticks), expected the target frame %d minus the reported local frame, %d"),
				First.Offset, First.bAssigned ? 1 : 0, First.SetupFrames, First.TargetFrame, FirstOffset));
		Check(TEXT("U-MAT-04.3"), First.AckFrames == INDEX_NONE && !ServerController->GetNetworkPhysicsTickOffsetAssigned(),
			FString::Printf(TEXT("a report without a predicted frame: a dilation reply wrote the owner's scale after %d ticks (scale %.6f) and the server's controller is assigned %d; expected no dilation and an unassigned server side"),
				First.AckFrames, First.Scale, ServerController->GetNetworkPhysicsTickOffsetAssigned() ? 1 : 0));

		/** Until a predicted frame arrives every report is answered with another set-up. */
		const int32 SecondOffset = NextOffsetOnSetup++;
		const FReportResult Second = SendReport(INDEX_NONE, GetTargetFrame() - SecondOffset);
		Check(TEXT("U-MAT-04.4"), Second.SetupFrames != INDEX_NONE && Second.Offset == SecondOffset && Second.AckFrames == INDEX_NONE,
			FString::Printf(TEXT("a second report without a predicted frame: the owner's offset is %d (set-up reply after %d ticks, dilation reply after %d ticks), expected another set-up to %d and no dilation"),
				Second.Offset, Second.SetupFrames, Second.AckFrames, SecondOffset));

		/** The first valid predicted frame assigns the server side: from here a report is answered with a dilation. */
		const FReportResult Third = ReportOffset(-3);
		const float ExpectedScale = GetExpectedDilation(-3, FDilationSettings());
		LogValue(TEXT("FirstAckFrames"), Third.AckFrames);
		LogValue(TEXT("FirstAckScale"), Third.Scale);
		Check(TEXT("U-MAT-04.5"), ServerController->GetNetworkPhysicsTickOffsetAssigned() && FMath::IsNearlyEqual(ExpectedScale, 1.06375f, ScaleTolerance),
			FString::Printf(TEXT("after a report with a predicted frame the server's controller is assigned %d; the formula gives %.6f for offset -3 at the baseline values, 1.06375 by hand"),
				ServerController->GetNetworkPhysicsTickOffsetAssigned() ? 1 : 0, ExpectedScale));
		CheckReport(TEXT("U-MAT-04.6"), Third, -3, /*bExpectSetup*/ false, ExpectedScale);
	});

	Case(TEXT("U-MAT-04 Time dilation per offset at the default settings.ByBehaviour"), [this]()
	{
		if (!SetUpAssigned(TEXT("U-MAT-04.7")))
		{
			return;
		}
		/** The client is behind its target: the server speeds it up. The last row is past the clamp. */
		static const FDilationRow BehindRows[] = { { -1, 1.02375f }, { -2, 1.045f }, { -4, 1.08f }, { -10, 1.125f }, { -20, 1.25f }, { -30, 1.25f } };
		/** The client is ahead of its target: the server slows it down. The last row is past the clamp. */
		static const FDilationRow AheadRows[] = { { 1, 0.97625f }, { 2, 0.955f }, { 4, 0.92f }, { 10, 0.875f }, { 20, 0.75f }, { 30, 0.75f } };
		if (RunDilationRows(TEXT("U-MAT-04.8"), FDilationSettings(), BehindRows))
		{
			RunDilationRows(TEXT("U-MAT-04.9"), FDilationSettings(), AheadRows);
		}
	});

	Case(TEXT("U-MAT-04 Time dilation escalation decay and clamps.ByBehaviour"), [this]()
	{
		if (!SetUpAssigned(TEXT("U-MAT-04.10")))
		{
			return;
		}

		/** Escalation off: the offset counts as one frame whatever its size. */
		FDilationSettings NoEscalation;
		NoEscalation.bEscalation = false;
		static const FDilationRow NoEscalationRows[] = { { -1, 1.02375f }, { 1, 0.97625f }, { -5, 1.02375f }, { 5, 0.97625f }, { -30, 1.02375f }, { 30, 0.97625f } };
		bool bSent = RunDilationRows(TEXT("U-MAT-04.11"), NoEscalation, NoEscalationRows);

		FDilationSettings DoubleAmount;
		DoubleAmount.Amount = 0.05f;
		static const FDilationRow DoubleAmountRows[] = { { -2, 1.09f }, { 2, 0.91f }, { -4, 1.16f }, { 4, 0.84f }, { -10, 1.25f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.12"), DoubleAmount, DoubleAmountRows);

		/** Amount 0 switches the dilation off: the reply still comes and carries 1. */
		FDilationSettings NoAmount;
		NoAmount.Amount = 0.0f;
		static const FDilationRow NoAmountRows[] = { { -4, 1.0f }, { 10, 1.0f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.13"), NoAmount, NoAmountRows);

		/** Decay 0: the escalation is linear in the offset up to the clamps. */
		FDilationSettings NoDecay;
		NoDecay.EscalationDecay = 0.0f;
		static const FDilationRow NoDecayRows[] = { { -4, 1.1f }, { 8, 0.8f }, { -12, 1.25f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.14"), NoDecay, NoDecayRows);

		/** Decay 0.1: the decay factor is 0.6 at four frames and held at its floor of 0.5 from five frames on. */
		FDilationSettings DoubleDecay;
		DoubleDecay.EscalationDecay = 0.1f;
		static const FDilationRow DoubleDecayRows[] = { { -4, 1.06f }, { -8, 1.1f }, { 8, 0.9f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.15"), DoubleDecay, DoubleDecayRows);

		/** A decay floor of 0.8 is reached at four frames; a floor of 1 leaves no decay. */
		FDilationSettings HighDecayFloor;
		HighDecayFloor.EscalationDecayMax = 0.8f;
		static const FDilationRow HighDecayFloorRows[] = { { -2, 1.045f }, { -10, 1.2f }, { 10, 0.8f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.16"), HighDecayFloor, HighDecayFloorRows);

		FDilationSettings NoDecayFloor;
		NoDecayFloor.EscalationDecayMax = 1.0f;
		static const FDilationRow NoDecayFloorRows[] = { { -4, 1.1f }, { 6, 0.85f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.17"), NoDecayFloor, NoDecayFloorRows);

		/** A narrower range: values inside it pass, values outside it land on the bound. */
		FDilationSettings NarrowRange;
		NarrowRange.Min = 0.9f;
		NarrowRange.Max = 1.1f;
		static const FDilationRow NarrowRangeRows[] = { { -2, 1.045f }, { 2, 0.955f }, { -10, 1.1f }, { 10, 0.9f } };
		bSent = bSent && RunDilationRows(TEXT("U-MAT-04.18"), NarrowRange, NarrowRangeRows);
	});

	Case(TEXT("U-MAT-04 Offset re-setup by the size limit.ByBehaviour"), [this]()
	{
		if (!SetUpAssigned(TEXT("U-MAT-04.19")))
		{
			return;
		}
		/** The baseline limit of 2000 ms is 60 frames of 1/30 s: 59 frames are inside it, 61 past it, on either side of the target. */
		static const FSizeLimitRow BaselineRows[] = { { -59, false }, { 59, false }, { -61, true }, { 61, true } };
		/** A limit of 450 ms lies between 13 frames (433 ms) and 14 frames (467 ms). */
		static const FSizeLimitRow ShortLimitRows[] = { { -13, false }, { 13, false }, { -14, true }, { 14, true } };
		if (RunSizeLimitRows(TEXT("U-MAT-04.20"), 2000, BaselineRows))
		{
			RunSizeLimitRows(TEXT("U-MAT-04.21"), 450, ShortLimitRows);
		}
	});

	Case(TEXT("U-MAT-04 Offset re-setup by the time limit.ByBehaviour"), [this]()
	{
		if (!SetUpAssigned(TEXT("U-MAT-04.22")))
		{
			return;
		}
		const float StepSeconds = Fixture.GetStepSeconds();
		const float TwoBehindScale = GetExpectedDilation(-2, FDilationSettings());

		/** The baseline limit is 5000 ms since the last report on target: a report two frames off after 4.5 s is dilated, after 5.5 s the offset is set up again. */
		const FReportResult OnTarget = ReportOffset(0);
		CheckReport(TEXT("U-MAT-04.23"), OnTarget, 0, /*bExpectSetup*/ false, 1.0f);
		TickUntilFramesSince(OnTarget, 135);
		const FReportResult BeforeLimit = ReportOffset(-2);
		LogValue(TEXT("SecondsOffTargetBeforeLimit"), BeforeLimit.ServerSeconds - OnTarget.ServerSeconds);
		Check(TEXT("U-MAT-04.24"), 135.0f * StepSeconds < 5.0f, FString::Printf(TEXT("135 frames of %.6f s are below the 5 s limit"), StepSeconds));
		CheckReport(TEXT("U-MAT-04.25"), BeforeLimit, -2, /*bExpectSetup*/ false, TwoBehindScale);
		TickUntilFramesSince(OnTarget, 165);
		const FReportResult PastLimit = ReportOffset(-2);
		LogValue(TEXT("SecondsOffTargetPastLimit"), PastLimit.ServerSeconds - OnTarget.ServerSeconds);
		Check(TEXT("U-MAT-04.26"), 165.0f * StepSeconds > 5.0f, FString::Printf(TEXT("165 frames of %.6f s are above the 5 s limit"), StepSeconds));
		CheckReport(TEXT("U-MAT-04.27"), PastLimit, -2, /*bExpectSetup*/ true, 1.0f);

		/** The set-up restarts the time: the next report off target is dilated again, and 5.5 s after the set-up the offset is set up once more. */
		const FReportResult AfterSetup = ReportOffset(-2);
		CheckReport(TEXT("U-MAT-04.28"), AfterSetup, -2, /*bExpectSetup*/ false, TwoBehindScale);
		TickUntilFramesSince(PastLimit, 165);
		const FReportResult PastLimitAgain = ReportOffset(3);
		LogValue(TEXT("SecondsSinceSetupPastLimit"), PastLimitAgain.ServerSeconds - PastLimit.ServerSeconds);
		CheckReport(TEXT("U-MAT-04.29"), PastLimitAgain, 3, /*bExpectSetup*/ true, 1.0f);

		/** A limit of 1000 ms: a report on target in between restarts the time, so 0.8 s after it the client is dilated although 1.9 s have passed since the first. */
		const bool bLimitSet = Fixture.GetSettings().SetInt(TEXT("np2.TickOffsetCorrectionTimeLimit"), 1000);
		Check(TEXT("U-MAT-04.30"), bLimitSet && 24.0f * StepSeconds < 1.0f && 36.0f * StepSeconds > 1.0f, FString::Printf(TEXT("the time limit is set to 1000 ms (%d), which lies between 24 and 36 frames of %.6f s"), bLimitSet ? 1 : 0, StepSeconds));
		const FReportResult ShortOnTarget = ReportOffset(0);
		CheckReport(TEXT("U-MAT-04.31"), ShortOnTarget, 0, /*bExpectSetup*/ false, 1.0f);
		TickUntilFramesSince(ShortOnTarget, 24);
		const FReportResult ShortBeforeLimit = ReportOffset(-2);
		CheckReport(TEXT("U-MAT-04.32"), ShortBeforeLimit, -2, /*bExpectSetup*/ false, TwoBehindScale);
		const FReportResult Restart = ReportOffset(0);
		LogValue(TEXT("SecondsBeforeRestart"), Restart.ServerSeconds - ShortOnTarget.ServerSeconds);
		CheckReport(TEXT("U-MAT-04.33"), Restart, 0, /*bExpectSetup*/ false, 1.0f);
		TickUntilFramesSince(Restart, 24);
		const FReportResult AfterRestart = ReportOffset(-2);
		LogValue(TEXT("SecondsSinceFirstOnTarget"), AfterRestart.ServerSeconds - ShortOnTarget.ServerSeconds);
		CheckReport(TEXT("U-MAT-04.34"), AfterRestart, -2, /*bExpectSetup*/ false, TwoBehindScale);
		TickUntilFramesSince(Restart, 36);
		const FReportResult ShortPastLimit = ReportOffset(-2);
		LogValue(TEXT("SecondsSinceRestartPastLimit"), ShortPastLimit.ServerSeconds - Restart.ServerSeconds);
		CheckReport(TEXT("U-MAT-04.35"), ShortPastLimit, -2, /*bExpectSetup*/ true, 1.0f);
	});
}

bool FNetPhysUnitMathDilationSpec::SetUpWithoutClientReports()
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(FNetPhysCaseContext());
	Options.CVars.Add({ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	NextOffsetOnSetup = 40;
	const UWorld* ServerWorld = Fixture.GetServerWorld();
	if (FNetPhysFixture::GetSolverFrame(ServerWorld) < MinServerFrame)
	{
		Fixture.TickUntil([ServerWorld]() { return FNetPhysFixture::GetSolverFrame(ServerWorld) >= MinServerFrame; }, 4 * MinServerFrame);
	}
	return true;
}

bool FNetPhysUnitMathDilationSpec::SetUpAssigned(const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathDilation;

	if (!SetUpWithoutClientReports())
	{
		return false;
	}
	APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	if (!Check(Id, ServerController != nullptr && OwnerController != nullptr, TEXT("the owner has a player controller in its own world and in the server's")))
	{
		return false;
	}
	CA_ASSUME(ServerController != nullptr && OwnerController != nullptr);
	const int32 FirstOffset = NextOffsetOnSetup++;
	const FReportResult First = SendReport(INDEX_NONE, GetTargetFrame() - FirstOffset);
	const FReportResult OnTarget = ReportOffset(0);
	const bool bAssigned = First.SetupFrames != INDEX_NONE && OnTarget.bAssigned && OnTarget.Offset == FirstOffset && ServerController->GetNetworkPhysicsTickOffsetAssigned();
	const bool bOnTargetAnswered = OnTarget.AckFrames != INDEX_NONE && OnTarget.SetupFrames == INDEX_NONE && FMath::IsNearlyEqual(OnTarget.Scale, 1.0f, ScaleTolerance);
	return Check(Id, bAssigned && bOnTargetAnswered,
		FString::Printf(TEXT("the crafted handshake: the owner's offset is %d (expected %d, assigned %d, set-up reply after %d ticks), the server side is assigned %d, and the report on target was answered with scale %.6f after %d ticks (expected 1)"),
			OnTarget.Offset, FirstOffset, OnTarget.bAssigned ? 1 : 0, First.SetupFrames, ServerController->GetNetworkPhysicsTickOffsetAssigned() ? 1 : 0, OnTarget.Scale, OnTarget.AckFrames));
}

int32 FNetPhysUnitMathDilationSpec::GetTargetFrame() const
{
	APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	if (ServerController == nullptr)
	{
		return INDEX_NONE;
	}
	const int32 BufferFrames = FMath::CeilToInt32((ServerController->GetTickOffsetBufferTime() * 0.001f) / Fixture.GetStepSeconds());
	return ServerController->GetPhysicsTimestamp().ServerFrame + BufferFrames;
}

UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult FNetPhysUnitMathDilationSpec::SendReport(int32 PredictedServerFrame, int32 LocalFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathDilation;

	FReportResult Result;
	APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	UWorld* ServerWorld = Fixture.GetServerWorld();
	UWorld* OwnerWorld = Fixture.GetClientWorld(OwnerClient);
	FPhysScene* OwnerScene = OwnerWorld ? OwnerWorld->GetPhysicsScene() : nullptr;
	if (ServerController == nullptr || OwnerController == nullptr || ServerWorld == nullptr || OwnerScene == nullptr)
	{
		return Result;
	}
	Result.bSent = true;
	Result.EngineFrame = Fixture.GetEngineFrame();
	Result.ServerSeconds = ServerWorld->GetTimeSeconds();
	Result.TargetFrame = GetTargetFrame();
	Result.OffsetOnSetup = Result.TargetFrame - LocalFrame;
	Result.OffsetBefore = OwnerController->GetNetworkPhysicsTickOffset();
	const double AssignedTimeBefore = OwnerController->GetNetworkPhysicsTickOffsetLastAssignedTime();
	const float ScaleBefore = OwnerScene->GetNetworkDeltaTimeScale();
	OwnerScene->SetNetworkDeltaTimeScale(SentinelScale);

	FAsyncPhysicsTimestamp Report;
	Report.ServerFrame = PredictedServerFrame;
	Report.LocalFrame = LocalFrame;
	{
		/** On the server's own controller the call runs the handler in place, as it does when the client's call arrives. */
		FNetPhysScopedGWorld ServerGWorld(ServerWorld);
		ServerController->ServerSendLatestAsyncPhysicsTimestamp(Report);
	}

	for (int32 Frame = 1; Frame <= ReplyFrames; ++Frame)
	{
		Fixture.TickFrames(1);
		if (Result.AckFrames == INDEX_NONE && OwnerScene->GetNetworkDeltaTimeScale() != SentinelScale)
		{
			Result.AckFrames = Frame;
		}
		if (Result.SetupFrames == INDEX_NONE && OwnerController->GetNetworkPhysicsTickOffsetLastAssignedTime() != AssignedTimeBefore)
		{
			Result.SetupFrames = Frame;
		}
	}
	Result.Scale = OwnerScene->GetNetworkDeltaTimeScale();
	Result.Offset = OwnerController->GetNetworkPhysicsTickOffset();
	Result.bAssigned = OwnerController->GetNetworkPhysicsTickOffsetAssigned();
	if (Result.AckFrames == INDEX_NONE)
	{
		OwnerScene->SetNetworkDeltaTimeScale(ScaleBefore);
	}
	return Result;
}

UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult FNetPhysUnitMathDilationSpec::ReportOffset(int32 Offset)
{
	const int32 TargetFrame = GetTargetFrame();
	const int32 OffsetOnSetup = NextOffsetOnSetup++;
	return SendReport(TargetFrame + Offset, TargetFrame - OffsetOnSetup);
}

bool FNetPhysUnitMathDilationSpec::CheckReport(const TCHAR* Id, const UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult& Result, int32 Offset, bool bExpectSetup, float ExpectedScale)
{
	const bool bScaleAsExpected = Result.AckFrames != INDEX_NONE && FMath::IsNearlyEqual(Result.Scale, ExpectedScale, ScaleTolerance);
	const bool bOffsetAsExpected = bExpectSetup
		? (Result.SetupFrames != INDEX_NONE && Result.Offset == Result.OffsetOnSetup)
		: (Result.SetupFrames == INDEX_NONE && Result.Offset == Result.OffsetBefore);
	return Check(Id, Result.bSent && bScaleAsExpected && bOffsetAsExpected,
		FString::Printf(TEXT("a report %d frames past the target frame %d: the owner's scale is %.6f (dilation reply after %d ticks), expected %.6f; the owner's offset went from %d to %d (set-up reply after %d ticks), expected %s"),
			Offset, Result.TargetFrame, Result.Scale, Result.AckFrames, ExpectedScale, Result.OffsetBefore, Result.Offset, Result.SetupFrames,
			bExpectSetup ? *FString::Printf(TEXT("a set-up to %d"), Result.OffsetOnSetup) : TEXT("no set-up")));
}

bool FNetPhysUnitMathDilationSpec::RunDilationRows(const TCHAR* Id, const UE::NetPhysics::Tests::Private::UnitMathDilation::FDilationSettings& Settings, TConstArrayView<UE::NetPhysics::Tests::Private::UnitMathDilation::FDilationRow> Rows)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathDilation;

	FScopedNetPhysicsSettings& CVars = Fixture.GetSettings();
	bool bSet = CVars.SetFloat(TEXT("np2.TimeDilationAmount"), Settings.Amount);
	bSet = CVars.SetInt(TEXT("np2.TimeDilationEscalation"), Settings.bEscalation ? 1 : 0) && bSet;
	bSet = CVars.SetFloat(TEXT("np2.TimeDilationEscalationDecay"), Settings.EscalationDecay) && bSet;
	bSet = CVars.SetFloat(TEXT("np2.TimeDilationEscalationDecayMax"), Settings.EscalationDecayMax) && bSet;
	bSet = CVars.SetFloat(TEXT("np2.TimeDilationMin"), Settings.Min) && bSet;
	bSet = CVars.SetFloat(TEXT("np2.TimeDilationMax"), Settings.Max) && bSet;
	if (!Check(Id, bSet, FString::Printf(TEXT("the dilation console variables could not be set: %s"), *FString::Join(CVars.GetErrors(), TEXT("; ")))))
	{
		return false;
	}

	/** A report on target restarts the server's time off target, so no row of the block reaches the time limit. */
	const FReportResult OnTarget = ReportOffset(0);
	if (!CheckReport(Id, OnTarget, 0, /*bExpectSetup*/ false, 1.0f) && !OnTarget.bSent)
	{
		return false;
	}
	for (const FDilationRow& Row : Rows)
	{
		const float FormulaScale = GetExpectedDilation(Row.Offset, Settings);
		Check(Id, FMath::IsNearlyEqual(FormulaScale, Row.Scale, ScaleTolerance),
			FString::Printf(TEXT("offset %d: the formula gives %.6f for the settings of the block and the table %.6f by hand"), Row.Offset, FormulaScale, Row.Scale));
		const FReportResult Result = ReportOffset(Row.Offset);
		LogValue(*FString::Printf(TEXT("%s.ScaleAtOffset%d"), Id, Row.Offset), Result.Scale);
		CheckReport(Id, Result, Row.Offset, /*bExpectSetup*/ false, FormulaScale);
	}
	return true;
}

bool FNetPhysUnitMathDilationSpec::RunSizeLimitRows(const TCHAR* Id, int32 SizeLimitMilliseconds, TConstArrayView<UE::NetPhysics::Tests::Private::UnitMathDilation::FSizeLimitRow> Rows)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathDilation;

	const bool bSet = Fixture.GetSettings().SetInt(TEXT("np2.TickOffsetCorrectionSizeTimeLimit"), SizeLimitMilliseconds);
	if (!Check(Id, bSet, FString::Printf(TEXT("the size limit could not be set to %d ms"), SizeLimitMilliseconds)))
	{
		return false;
	}
	const FReportResult OnTarget = ReportOffset(0);
	if (!CheckReport(Id, OnTarget, 0, /*bExpectSetup*/ false, 1.0f) && !OnTarget.bSent)
	{
		return false;
	}
	const float LimitSeconds = static_cast<float>(SizeLimitMilliseconds) * 0.001f;
	for (const FSizeLimitRow& Row : Rows)
	{
		/** The offset is set up again when the report is off target by more seconds than the limit. */
		const float OffTargetSeconds = static_cast<float>(FMath::Abs(Row.Offset)) * Fixture.GetStepSeconds();
		Check(Id, (OffTargetSeconds > LimitSeconds) == Row.bSetup,
			FString::Printf(TEXT("offset %d is %.4f s off target against a limit of %.4f s, and the table says set-up %d"), Row.Offset, OffTargetSeconds, LimitSeconds, Row.bSetup ? 1 : 0));
		const FReportResult Result = ReportOffset(Row.Offset);
		LogValue(*FString::Printf(TEXT("%s.ScaleAtOffset%d"), Id, Row.Offset), Result.Scale);
		LogValue(*FString::Printf(TEXT("%s.SetupFramesAtOffset%d"), Id, Row.Offset), Result.SetupFrames);
		/** A report that set the offset up carries the target frame from there on, so its dilation is 1. */
		CheckReport(Id, Result, Row.Offset, Row.bSetup, Row.bSetup ? 1.0f : GetExpectedDilation(Row.Offset, FDilationSettings()));
	}
	return true;
}

void FNetPhysUnitMathDilationSpec::TickUntilFramesSince(const UE::NetPhysics::Tests::Private::UnitMathDilation::FReportResult& Result, int32 NumFrames)
{
	Fixture.TickFrames(FMath::Max(0, Result.EngineFrame + NumFrames - Fixture.GetEngineFrame()));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
