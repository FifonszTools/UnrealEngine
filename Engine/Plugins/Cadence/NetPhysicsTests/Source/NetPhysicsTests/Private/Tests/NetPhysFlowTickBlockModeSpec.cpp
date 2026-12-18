// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysPacing.h"
#include "NetPhysTestSpec.h"
#include "NetPhysTickRows.h"
#include "ServerPhysicsCatchUpSubsystem.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Tick, a hitch under both async physics pacings: what a client lost is won back by time dilation and what the server lost by its catch-up, within three seconds and with no tick offset reassigned. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickBlockModeSpec, "Flow.Tick", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunClientHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing);
	void RunServerHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing);
	/** Ticks until the owner's lead is within a frame of its target, for at most MaxMeasuredFrames; checks Id: it took no more than MaxRecoverFrames. */
	void CheckLeadRecovers(const FString& Id);
	/** Checks Id: the owner's tick offset was not reassigned since FromEngineFrame. */
	void CheckNoReassignment(const FString& Id, int32 FromEngineFrame);
	static FString MakeId(const TCHAR* CaseId, const TCHAR* Suffix);

	static constexpr int32 OwnerClient = 0;
	/** The baseline pins the tick offset buffer at 90 ms. */
	static constexpr float BufferSeconds = 0.09f;
	/** Stated before the first run: three seconds for the lead to be back within a frame of its target. */
	static constexpr int32 MaxRecoverFrames = 90;
	/** How long a case goes on measuring a recovery that took longer, so the pending reason has the number. */
	static constexpr int32 MaxMeasuredFrames = 600;
	/** The step cap of the baseline: the most physics steps one game tick runs when the game thread does not wait for them. */
	static constexpr int32 MaxStepsPerTick = 3;
	/** The longest frame a world passes on to its physics, in steps of the baseline's 30 Hz: the engine's clamp of the frame time at 0.4 s. */
	static constexpr int32 WorldClampSteps = 12;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickBlockModeSpec)

void FNetPhysFlowTickBlockModeSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using Pacing::EPacing;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TCK-19a Client hitch 0.4 s that drops steps is won back by time dilation in 3 s, async physics not blocking"), [this, Context]()
		{
			RunClientHitch(Context, TEXT("TCK-19a"), EPacing::NotBlocking);
		});

		Case(TEXT("TCK-19b Client hitch 0.4 s drops no step, async physics blocking"), [this, Context]()
		{
			RunClientHitch(Context, TEXT("TCK-19b"), EPacing::Blocking);
		});

		Case(TEXT("TCK-19c Server hitch 0.6 s is repaid by the server catch-up in 3 s, async physics not blocking"), [this, Context]()
		{
			RunServerHitch(Context, TEXT("TCK-19c"), EPacing::NotBlocking);
		});

		Case(TEXT("TCK-19d Server hitch 0.6 s is repaid by the server catch-up in 3 s, async physics blocking"), [this, Context]()
		{
			RunServerHitch(Context, TEXT("TCK-19d"), EPacing::Blocking);
		});
	});
}

FString FNetPhysFlowTickBlockModeSpec::MakeId(const TCHAR* CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), CaseId, Suffix);
}

void FNetPhysFlowTickBlockModeSpec::CheckLeadRecovers(const FString& Id)
{
	using namespace UE::NetPhysics::Tests;

	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const int32 FramesToRecover = TickRows::TickUntilLeadIsOnTarget(Fixture, OwnerClient, LagFrames, BufferSeconds, 1, MaxMeasuredFrames);
	LogValue(TEXT("FramesToRecoverLead"), FramesToRecover);
	LogValue(TEXT("LeadWhenRecovered"), TickRows::GetLead(Fixture, OwnerClient));
	Check(*Id, FramesToRecover != INDEX_NONE && FramesToRecover <= MaxRecoverFrames,
		FString::Printf(TEXT("after the hitch the owner's lead is back within a frame of its target of %d after %d frames (-1: not within %d); at most %d frames expected, and the lead is %d now"),
			TickRows::GetTargetLead(Fixture, OwnerClient, LagFrames, BufferSeconds), FramesToRecover, MaxMeasuredFrames, MaxRecoverFrames, TickRows::GetLead(Fixture, OwnerClient)));
}

void FNetPhysFlowTickBlockModeSpec::CheckNoReassignment(const FString& Id, int32 FromEngineFrame)
{
	using namespace UE::NetPhysics::Tests;

	const int32 NumOffsetChanges = TickRows::CountOffsetChanges(Fixture, OwnerClient, FromEngineFrame + 1, Fixture.GetEngineFrame());
	LogValue(TEXT("OffsetChanges"), NumOffsetChanges);
	Check(*Id, NumOffsetChanges == 0, FString::Printf(TEXT("the owner's tick offset was reassigned %d times from the hitch to %d frames after it; none expected: the error is under the 2 s that reassign at once"), NumOffsetChanges, Fixture.GetEngineFrame() - FromEngineFrame));
}

void FNetPhysFlowTickBlockModeSpec::RunClientHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Pacing::Apply(Options, AsyncPacing);
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return;
	}
	Fixture.TickFrames(90);
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const int32 TargetLead = TickRows::GetTargetLead(Fixture, OwnerClient, LagFrames, BufferSeconds);
	const int32 LeadBefore = TickRows::GetLead(Fixture, OwnerClient);
	const int32 StartFrame = Fixture.GetEngineFrame();

	/** Twelve frames in one on the owner: twelve steps of time, all of which the world passes on to its physics. */
	const int32 HitchFrames = 12;
	TickRows::TickHitch(Fixture, OwnerWorld, HitchFrames);
	const int32 HitchSteps = TickRows::GetStepsInFrame(Fixture, OwnerWorld, Fixture.GetEngineFrame());
	const int32 LeadAfter = TickRows::GetLead(Fixture, OwnerClient);
	LogValue(TEXT("TargetLead"), TargetLead);
	LogValue(TEXT("LeadBeforeHitch"), LeadBefore);
	LogValue(TEXT("LeadAfterHitch"), LeadAfter);
	LogValue(TEXT("OwnerStepsInHitchFrame"), HitchSteps);
	const bool bBlocking = AsyncPacing == Pacing::EPacing::Blocking;
	/** Twelve steps of time are a hair under twelve steps in single precision: the frame may run eleven and leave the twelfth to the next. */
	const int32 ExpectedSteps = bBlocking ? HitchFrames : MaxStepsPerTick;
	const bool bStepsAsExpected = bBlocking ? (HitchSteps == ExpectedSteps || HitchSteps == ExpectedSteps - 1) : HitchSteps == ExpectedSteps;
	if (!Check(*MakeId(CaseId, TEXT("Script")), FMath::Abs(LeadBefore - TargetLead) <= 1 && bStepsAsExpected && LeadAfter == LeadBefore - (HitchFrames - HitchSteps),
		FString::Printf(TEXT("before the hitch the owner's lead is %d (target %d); its frame of %d steps of time ran %d steps and left the lead at %d; with %s expected: on target, %d steps%s, and the lead lower by the steps not run"),
			LeadBefore, TargetLead, HitchFrames, HitchSteps, LeadAfter, Pacing::GetName(AsyncPacing), ExpectedSteps, bBlocking ? TEXT(" or one less") : TEXT(""))))
	{
		return;
	}

	CheckLeadRecovers(MakeId(CaseId, TEXT("1")));
	Fixture.TickFrames(60);
	CheckNoReassignment(MakeId(CaseId, TEXT("2")), StartFrame);
	float MinScale = 1.0f;
	float MaxScale = 1.0f;
	TickRows::MeasureScale(Fixture, OwnerWorld, StartFrame + 1, Fixture.GetEngineFrame(), MinScale, MaxScale);
	LogValue(TEXT("OwnerMinTimeScale"), MinScale);
	LogValue(TEXT("OwnerMaxTimeScale"), MaxScale);
	if (!bBlocking)
	{
		Check(*MakeId(CaseId, TEXT("3")), MaxScale > 1.0f, FString::Printf(TEXT("while it was behind, the owner's physics time ran at up to %.4f of real time; above 1 expected: time dilation wins the dropped steps back"), MaxScale));
	}
	TickRows::AddClientRowsToHash(Fixture, RecorderHash, OwnerClient, StartFrame);
}

void FNetPhysFlowTickBlockModeSpec::RunServerHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Pacing::Apply(Options, AsyncPacing);
	/** The catch-up reads the application's delta time, which a process of its own has per world. */
	Options.Worlds.bSetAppDeltaTime = true;
	Options.CVars.Add({ TEXT("p.ServerCatchUp.Enabled"), TEXT("1") });
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return;
	}
	Fixture.TickFrames(90);
	const int32 ServerFrameBeforeHitch = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const UWorld* ServerWorld = Fixture.GetServerWorld();
	const UServerPhysicsCatchUpSubsystem* CatchUp = ServerWorld ? ServerWorld->GetSubsystem<UServerPhysicsCatchUpSubsystem>() : nullptr;
	if (!Check(TEXT("Setup.CatchUp"), CatchUp != nullptr && CatchUp->GetDebtSeconds() == 0.0 && !CatchUp->IsLockedDown(), TEXT("the server world has a catch-up subsystem that holds no debt after 3 s of steady frames")))
	{
		return;
	}
	CA_ASSUME(CatchUp != nullptr);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const double StepSeconds = static_cast<double>(Fixture.GetStepSeconds());
	const int32 TargetLead = TickRows::GetTargetLead(Fixture, OwnerClient, LagFrames, BufferSeconds);
	const int32 LeadBefore = TickRows::GetLead(Fixture, OwnerClient);
	const int32 StartFrame = Fixture.GetEngineFrame();

	/** Eighteen frames in one on the server: 0.6 s, of which the world passes 0.4 s on to its physics. */
	const int32 HitchFrames = 18;
	TickRows::TickHitch(Fixture, FNetPhysFixture::ServerWorldIndex, HitchFrames);
	const int32 HitchEndFrame = Fixture.GetEngineFrame();
	const int32 HitchSteps = TickRows::GetStepsInFrame(Fixture, FNetPhysFixture::ServerWorldIndex, HitchEndFrame);
	const int32 DroppedSteps = HitchFrames - HitchSteps;
	const double DebtAfterHitch = CatchUp->GetDebtSeconds();
	const int32 LeadAfter = TickRows::GetLead(Fixture, OwnerClient);
	LogValue(TEXT("TargetLead"), TargetLead);
	LogValue(TEXT("LeadBeforeHitch"), LeadBefore);
	LogValue(TEXT("LeadAfterHitch"), LeadAfter);
	LogValue(TEXT("ServerStepsInHitchFrame"), HitchSteps);
	LogValue(TEXT("ServerStepsDropped"), DroppedSteps);
	LogValue(TEXT("DebtAfterHitchMs"), DebtAfterHitch * 1000.0);
	const bool bBlocking = AsyncPacing == Pacing::EPacing::Blocking;
	/** The clamped 0.4 s are a hair under twelve steps in single precision: the frame may run eleven and leave the twelfth to the next. */
	const int32 ExpectedSteps = bBlocking ? WorldClampSteps : MaxStepsPerTick;
	const bool bStepsAsExpected = bBlocking ? (HitchSteps == ExpectedSteps || HitchSteps == ExpectedSteps - 1) : HitchSteps == ExpectedSteps;
	if (!Check(*MakeId(CaseId, TEXT("Script")), FMath::Abs(LeadBefore - TargetLead) <= 1 && bStepsAsExpected && LeadAfter == LeadBefore + DroppedSteps,
		FString::Printf(TEXT("before the hitch the owner's lead is %d (target %d); the server's frame of %d steps of time ran %d steps and left the lead at %d; with %s expected: on target, %d steps%s, and the lead higher by the steps not run"),
			LeadBefore, TargetLead, HitchFrames, HitchSteps, LeadAfter, Pacing::GetName(AsyncPacing), ExpectedSteps, bBlocking ? TEXT(" or one less") : TEXT(""))))
	{
		return;
	}
	const double DroppedSeconds = static_cast<double>(HitchFrames - ExpectedSteps) * StepSeconds;
	Check(*MakeId(CaseId, TEXT("1")), FMath::Abs(DebtAfterHitch - DroppedSeconds) <= 0.001,
		FString::Printf(TEXT("after a server frame of %.0f ms of which %d steps ran, the server's catch-up holds a debt of %.3f ms; the %.3f ms the server did not simulate expected"), static_cast<double>(HitchFrames) * StepSeconds * 1000.0, HitchSteps, DebtAfterHitch * 1000.0, DroppedSeconds * 1000.0));

	int32 FramesToRecover = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < MaxRecoverFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		if (FramesToRecover == INDEX_NONE && FMath::Abs(TickRows::GetLead(Fixture, OwnerClient) - TargetLead) <= 1)
		{
			FramesToRecover = FrameIndex + 1;
		}
	}
	/** Repaid: from before the hitch to three seconds after it the server has run a step for every frame of time; the catch-up leaves a quarter of a step per frame with debt to the clients' dilation, so one step less counts. */
	const int32 NumStepsOwed = HitchFrames + MaxRecoverFrames - (Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - ServerFrameBeforeHitch);
	const int32 LeadAtEnd = TickRows::GetLead(Fixture, OwnerClient);
	LogValue(TEXT("ServerStepsOwedAfter3Seconds"), NumStepsOwed);
	LogValue(TEXT("DebtAfter3SecondsMs"), CatchUp->GetDebtSeconds() * 1000.0);
	LogValue(TEXT("LeadAfter3Seconds"), LeadAtEnd);
	Check(*MakeId(CaseId, TEXT("2")), NumStepsOwed >= 0 && NumStepsOwed <= 1 && CatchUp->GetDebtSeconds() == 0.0,
		FString::Printf(TEXT("%d frames after its hitch the server is %d steps short of one step per frame of time since before the hitch and holds a debt of %.3f ms; at most one step short and no debt expected: the dropped time is repaid"), MaxRecoverFrames, NumStepsOwed, CatchUp->GetDebtSeconds() * 1000.0));
	int32 FramesMeasured = FramesToRecover;
	if (FramesMeasured == INDEX_NONE)
	{
		const int32 MoreFrames = TickRows::TickUntilLeadIsOnTarget(Fixture, OwnerClient, LagFrames, BufferSeconds, 1, MaxMeasuredFrames - MaxRecoverFrames);
		FramesMeasured = MoreFrames == INDEX_NONE ? INDEX_NONE : MaxRecoverFrames + MoreFrames;
	}
	LogValue(TEXT("FramesToRecoverLead"), FramesMeasured);
	Check(*MakeId(CaseId, TEXT("3")), FramesToRecover != INDEX_NONE,
		FString::Printf(TEXT("after the server's hitch the owner's lead is back within a frame of its target of %d after %d frames (-1: not within %d); at most %d frames expected, and the lead was %d after %d frames"), TargetLead, FramesMeasured, MaxMeasuredFrames, MaxRecoverFrames, LeadAtEnd, MaxRecoverFrames));
	Fixture.TickFrames(60);
	CheckNoReassignment(MakeId(CaseId, TEXT("4")), StartFrame);
	float MinScale = 1.0f;
	float MaxScale = 1.0f;
	TickRows::MeasureScale(Fixture, FNetPhysFixture::ServerWorldIndex, HitchEndFrame, Fixture.GetEngineFrame(), MinScale, MaxScale);
	LogValue(TEXT("ServerMaxTimeScale"), MaxScale);
	TickRows::MeasureScale(Fixture, FNetPhysFixture::GetClientWorldIndex(OwnerClient), HitchEndFrame, Fixture.GetEngineFrame(), MinScale, MaxScale);
	LogValue(TEXT("OwnerMinTimeScale"), MinScale);
	TickRows::AddClientRowsToHash(Fixture, RecorderHash, OwnerClient, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
