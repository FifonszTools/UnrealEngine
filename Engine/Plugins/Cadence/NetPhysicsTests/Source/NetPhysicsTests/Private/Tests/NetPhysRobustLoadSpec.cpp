// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysRestRule.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, a client too slow to resimulate: every resimulated step of the owner is made to take real time, and the engine's real-time guard has to hold resimulations back. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustLoadSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** One resimulation of the owner and the real time around the fixture frame it ran in. */
	struct FTimedResim
	{
		double SecondsBeforeFrame = 0.0;
		double SecondsAfterFrame = 0.0;
		/** The real time the resimulation itself took, as the recorder measured it. */
		double ResimSeconds = 0.0;
	};

	void RunSlowClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bGuard);
	/** Moves the pawn aside on its owner every DisplaceEveryFrames frames, NumDisplacements times, and notes every resimulation of the owner with the real time around its frame. */
	void TickWithDisplacements(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumDisplacements, TArray<FTimedResim>& OutResims);

	static constexpr int32 DisplaceEveryFrames = 15;
	static constexpr double DisplacementCm = 50.0;
	/** The real time each resimulated step of the loaded stretch sleeps: nine steps of it are eight times the step the guard allows a resimulation. */
	static constexpr float SlowStepSeconds = 0.03f;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustLoadSpec)

void FNetPhysRobustLoadSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		/** This case depends on real time by design: the guard it is about reads the clock. Its margins are wide and stated in the checks. */
		Case(TEXT("ROB-07 A client too slow to resimulate in a frame.ByBehaviour"), [this, Context]()
		{
			RunSlowClient(Context, /*bGuard*/ true);
		}, ENetPhysHostCapability::Pawn);

		/** Without the guard every divergence is resimulated at once, however long the one before took. */
		Control(TEXT("ROB-07"), { TEXT("ROB-07.1") }, [this, Context]()
		{
			RunSlowClient(Context, /*bGuard*/ false);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysRobustLoadSpec::TickWithDisplacements(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumDisplacements, TArray<FTimedResim>& OutResims)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(RobustScenes::OwnerClient);
	for (int32 Frame = 0; Frame < NumDisplacements * DisplaceEveryFrames; ++Frame)
	{
		if (Frame % DisplaceEveryFrames == 0)
		{
			Fixture.DisplaceOnClient(Pawn, RobustScenes::OwnerClient, FVector(0.0, DisplacementCm, 0.0));
		}
		const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
		const double SecondsBefore = FPlatformTime::Seconds();
		Fixture.TickFrames(1);
		const double SecondsAfter = FPlatformTime::Seconds();
		for (int32 ResimIndex = NumResimsBefore; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
		{
			FTimedResim& Timed = OutResims.AddDefaulted_GetRef();
			Timed.SecondsBeforeFrame = SecondsBefore;
			Timed.SecondsAfterFrame = SecondsAfter;
		}
	}
}

void FNetPhysRobustLoadSpec::RunSlowClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bGuard)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.GuardFromPerformanceCollapse"), bGuard ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(-2000.0, 0.0, RobustScenes::RestZ);
	PawnParams.OwnerClient = RobustScenes::OwnerClient;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!RobustScenes::Private::FinishSetUp(Fixture, *this, Pawn))
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(RobustScenes::OwnerClient);
	const double StepSeconds = static_cast<double>(Fixture.GetStepSeconds());
	Host.SetPawnMoveInput(Pawn, FVector2D(0.5, 0.0));
	Fixture.TickFrames(30);

	/** Before the load: four divergences, a quarter of a second apart, each corrected by its own resimulation. */
	static constexpr int32 NumQuietDisplacements = 4;
	TArray<FTimedResim> QuietResims;
	TickWithDisplacements(Pawn, NumQuietDisplacements, QuietResims);

	/** The load: for three seconds every resimulated step of the owner sleeps, and the divergences go on. */
	static constexpr int32 NumLoadedDisplacements = 6;
	const int32 LoadFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 20;
	const int32 LoadToFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + NumLoadedDisplacements * DisplaceEveryFrames;
	for (int32 ServerFrame = LoadFromFrame; ServerFrame < LoadToFrame; ++ServerFrame)
	{
		FNetPhysScriptedAction SlowStep;
		SlowStep.WorldIndex = OwnerWorld;
		SlowStep.BodyIndex = Pawn.Index;
		SlowStep.ServerFrame = ServerFrame;
		SlowStep.bDuringResim = true;
		SlowStep.SleepSeconds = SlowStepSeconds;
		Recorder.AddScriptedAction(SlowStep);
	}
	const int32 FirstLoadedResim = Recorder.NumResims(OwnerWorld);
	const double LoadStartSeconds = FPlatformTime::Seconds();
	TArray<FTimedResim> LoadedResims;
	TickWithDisplacements(Pawn, NumLoadedDisplacements, LoadedResims);
	const double LoadSeconds = FPlatformTime::Seconds() - LoadStartSeconds;
	double LoadedResimSeconds = 0.0;
	double LongestLoadedResimSeconds = 0.0;
	for (int32 Index = 0; Index < LoadedResims.Num(); ++Index)
	{
		LoadedResims[Index].ResimSeconds = Recorder.GetResim(OwnerWorld, FirstLoadedResim + Index).Seconds;
		LoadedResimSeconds += LoadedResims[Index].ResimSeconds;
		LongestLoadedResimSeconds = FMath::Max(LongestLoadedResimSeconds, LoadedResims[Index].ResimSeconds);
	}
	/** After a resimulation that took T the guard refuses the next for T less one step of real time; the gap is read around whole fixture frames, so half of that is asked for. */
	int32 NumPairs = 0;
	int32 NumPairsTooClose = 0;
	double SmallestGapShare = TNumericLimits<double>::Max();
	for (int32 Index = 0; Index + 1 < LoadedResims.Num(); ++Index)
	{
		const double GuardSeconds = LoadedResims[Index].ResimSeconds - StepSeconds;
		if (GuardSeconds > StepSeconds)
		{
			const double GapSeconds = LoadedResims[Index + 1].SecondsBeforeFrame - LoadedResims[Index].SecondsAfterFrame;
			++NumPairs;
			NumPairsTooClose += GapSeconds >= 0.5 * GuardSeconds ? 0 : 1;
			SmallestGapShare = FMath::Min(SmallestGapShare, GapSeconds / GuardSeconds);
		}
	}

	/** The load ends. Once as much real time has passed since the last resimulation as the slowest one took, three more divergences are each corrected at once. */
	double LastResimEndSeconds = FPlatformTime::Seconds();
	double SlowestResimSeconds = LongestLoadedResimSeconds;
	int32 NumResimsSeen = Recorder.NumResims(OwnerWorld);
	int32 NumRecoverFrames = 0;
	while (NumRecoverFrames < 600 && (NumRecoverFrames < 45 || FPlatformTime::Seconds() - LastResimEndSeconds < SlowestResimSeconds + 0.1))
	{
		Fixture.TickFrames(1);
		++NumRecoverFrames;
		if (Recorder.NumResims(OwnerWorld) > NumResimsSeen)
		{
			/** A request the guard held back is served here, slow steps and all: the wait starts again from its end. */
			NumResimsSeen = Recorder.NumResims(OwnerWorld);
			LastResimEndSeconds = FPlatformTime::Seconds();
			SlowestResimSeconds = FMath::Max(SlowestResimSeconds, Recorder.GetResim(OwnerWorld, NumResimsSeen - 1).Seconds);
		}
	}
	const int32 NumResimsWhileRecovering = Recorder.NumResims(OwnerWorld) - FirstLoadedResim - LoadedResims.Num();
	static constexpr int32 NumLateDisplacements = 3;
	TArray<FTimedResim> LateResims;
	TickWithDisplacements(Pawn, NumLateDisplacements, LateResims);
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickFrames(120);

	const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	int32 NumFramesCompared = 0;
	const double RestErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared);
	const double ResimShare = LoadSeconds > 0.0 ? LoadedResimSeconds / LoadSeconds : 0.0;
	LogValue(TEXT("QuietResims"), QuietResims.Num());
	LogValue(TEXT("LoadedResims"), LoadedResims.Num());
	LogValue(TEXT("LoadedDisplacements"), NumLoadedDisplacements);
	LogValue(TEXT("LoadedPairsJudged"), NumPairs);
	LogValue(TEXT("LoadedPairsTooClose"), NumPairsTooClose);
	LogValue(TEXT("SmallestGapShareOfGuardTime"), NumPairs > 0 ? SmallestGapShare : -1.0);
	LogValue(TEXT("LoadWallSeconds"), LoadSeconds);
	LogValue(TEXT("LoadedResimWallSeconds"), LoadedResimSeconds);
	LogValue(TEXT("LongestLoadedResimWallSeconds"), LongestLoadedResimSeconds);
	LogValue(TEXT("ResimShareOfLoadWallTime"), ResimShare);
	LogValue(TEXT("ResimsWhileRecovering"), NumResimsWhileRecovering);
	LogValue(TEXT("RecoverFrames"), NumRecoverFrames);
	LogValue(TEXT("LateResims"), LateResims.Num());
	LogValue(TEXT("RestErrorCm"), RestErrorCm);

	if (!Check(TEXT("ROB-07.Script"), QuietResims.Num() == NumQuietDisplacements && LoadedResims.Num() >= 1 && LongestLoadedResimSeconds > 4.0 * StepSeconds,
		FString::Printf(TEXT("before the load the owner resimulated %d times for %d divergences (once each expected); under the load it resimulated %d times and the longest took %.0f ms (at least one of more than %.0f ms expected: the load is there)"), QuietResims.Num(), NumQuietDisplacements, LoadedResims.Num(), 1000.0 * LongestLoadedResimSeconds, 4000.0 * StepSeconds)))
	{
		return;
	}
	Check(TEXT("ROB-07.1"), LoadedResims.Num() < NumLoadedDisplacements && NumPairsTooClose == 0,
		FString::Printf(TEXT("under the load the owner resimulated %d times for %d divergences (fewer expected: the guard holds resimulations back), and of %d resimulations in a row %d began sooner than half the real time the guard asks for after the one before (none expected; the smallest gap is %.2f of that time)"), LoadedResims.Num(), NumLoadedDisplacements, NumPairs, NumPairsTooClose, NumPairs > 0 ? SmallestGapShare : -1.0));
	Check(TEXT("ROB-07.2"), LateResims.Num() == NumLateDisplacements && NumFramesCompared == RobustScenes::NumConvergedFrames,
		FString::Printf(TEXT("after the load the owner resimulated %d times for %d more divergences (once each expected) and has %d of the server's last %d frames"), LateResims.Num(), NumLateDisplacements, NumFramesCompared, RobustScenes::NumConvergedFrames));
	/** Where under the correction threshold the pawn rests follows the clock here, so it is held to the threshold; the control, which is about the guard alone, leaves it out. */
	if (bGuard)
	{
		Check(TEXT("ROB-07.5"), RestErrorCm <= RestRule::ThresholdCm,
			FString::Printf(TEXT("after the load and its corrections the owner rests %.3f cm from the server over the last %d server frames (bound %.1f cm)"), RestErrorCm, RobustScenes::NumConvergedFrames, RestRule::ThresholdCm));
	}
	Check(TEXT("ROB-07.3"), LoadedResims.Num() + NumResimsWhileRecovering <= NumLoadedDisplacements,
		FString::Printf(TEXT("the load's %d divergences were served by %d resimulations under it and %d after it (no more than one each expected)"), NumLoadedDisplacements, LoadedResims.Num(), NumResimsWhileRecovering));
	if (bGuard)
	{
		/** No runaway: two resimulations with the guard's wait between them take two thirds of the clock at most; three quarters is the bound. Without the guard the share is the load's own and is not judged. */
		Check(TEXT("ROB-07.4"), ResimShare <= 0.75,
			FString::Printf(TEXT("under the load resimulations took %.2f of the real time (at most 0.75 expected)"), ResimShare));
	}
	RecorderHash.Add(QuietResims.Num());
	RecorderHash.Add(LateResims.Num());
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
