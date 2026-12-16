// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.Tests.Coalescing: a resim forced to coalesce integrates the same motion as one that resims frame by frame, never steps across a var payload, folds nothing inside the
// frame budget and everything past it under the time cap, waits a frame when it cannot fit, and does nothing when off.

#include "CadencePerfSources.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::CoalescingSpec
{
	/** What one run gathers: N moving synthetic sources on the client fed a matching server transform every FeedInterval ticks from Depth ticks back, each at its slot's own instant; with bOpaque a var payload lands at that slot too and an older transform lands eight ticks before it, so the resim runs across the payload. */
	struct FRunResult
	{
		TArray<double> FinalX;
		uint64 CoalescedFrames = 0;
		uint64 ResimFrames = 0;
		uint64 Resims = 0;
		int32 LargestGroup = 0;
		/** Var payload landing frames the resim across them left stale: a group stepped over a boundary and could not interpolate its capture. */
		int32 StaleBoundaries = 0;
		int32 Boundaries = 0;
		/** The cache's own count of captures a group marked stale though a state or a timeout correction had landed in them. */
		uint64 BoundaryCapturesMarkedStale = 0;
		/** The largest group of the run in recorded seconds, the frames folded because of the frame budget, the resims that waited for it, and the steps of the last resim that folded anything (a plain frame is 1). */
		double LargestGroupSeconds = 0.0;
		uint64 CoalescedByBudgetFrames = 0;
		uint64 DeferredForBudget = 0;
		TArray<int32> LastGroups;
		double StepSeconds = 0.0;
		/** The deepest resim of the run in frames, and the groups that ended at a landed state. */
		int32 DeepestResim = 0;
		uint64 CutAtBoundary = 0;
		/** Groups the time cap cut, and what ended each step of the last resim that folded anything. */
		uint64 CutAtTimeCap = 0;
		/** Captures a coalesced step passed over that got interpolated predictions, the source slots written for them, and the captures of the run's last 40 frames still stale when it ended. */
		uint64 CapturesInterpolated = 0;
		uint64 SlotsInterpolated = 0;
		int32 StaleCapturesAtEnd = 0;
		FString LastCuts;
		/** Staggered runs: how far each set (landing oldest, in between, newest) is from the server's truth mid-run and at the end, in cm. */
		double TruthErrorMidRunCm[3] = { 0.0, 0.0, 0.0 };
		/** Ticks, from the first feed on, that each set was more than a cm off the truth after the tick's resim. */
		int32 TicksOffTruth[3] = { 0, 0, 0 };
		/** Corrected-var runs: sources that hold the server's var at the end, and their captures of the last 30 frames that do not. */
		/** Staggered runs: the largest distance, in a capture the group ending before the in-between set's landing passed over, between what that set holds there and what it predicted before the landing's correction; negative when none was read. */
		double InsideGroupErrorCm = -1.0;
		int32 SourcesHoldingVar = 0;
		int32 CapturesWithoutVar = 0;
		double TruthErrorAtEndCm[3] = { 0.0, 0.0, 0.0 };
	};
}

/** The coalesced resim against the frame-by-frame one on linear motion, where the summed dt must integrate to the same place: a group that dropped a frame or stepped one twice shows as a position difference; a group across a var payload shows in the cache's count of landed captures a group marked stale. */
BEGIN_DEFINE_SPEC(FCadenceCoalescingSpec, "Cadence.Tests.Coalescing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::FPerfSourceSet Sources;
	/** With StaggerDepths set, two more source sets land their states that many ticks back while the first lands Depth back, all from the truth of a Reference set no state ever lands on; the truth moves TruthOffsetCm further ahead of it at every feed, so every set diverges at every landing. */
	UE::Cadence::Tests::FPerfSourceSet Reference;
	UE::Cadence::Tests::FPerfSourceSet MidSources;
	UE::Cadence::Tests::FPerfSourceSet NewSources;
	TArray<int32> StaggerDepths;
	double TruthOffsetCm = 0.0;
	double CurrentTruthOffsetCm = 0.0;
	/** The in-between landing goes to the set that also lands newest, so that set has two landings past the rewind slot and the older is superseded; the in-between set then gets none. */
	bool bStaggerOntoNewest = false;
	/** With a tick set here the sources carry an opaque state and the server corrects it to CorrectedVar once, on that tick, Depth ticks back; nothing else ever lands on it. */
	int32 VarCorrectionTick = INDEX_NONE;
	const FVector CorrectedVar = FVector(0.0, 0.0, 7.0);
	/** The sources carry an opaque state though no run setting asks for one. */
	bool bSourcesWithOpaque = false;
	/** A further set the resims play back rather than recompute, beside the first and never fed. */
	bool bWithPlayedBackSet = false;
	UE::Cadence::Tests::FPerfSourceSet PlayedBackSources;
	/** A further set a spec creates itself, later than the others. */
	UE::Cadence::Tests::FPerfSourceSet LateSources;

	void ReadTruthErrors(double* OutCm) const
	{
		TArray<double> Truth;
		Reference.ReadLocations(Truth);
		const UE::Cadence::Tests::FPerfSourceSet* Sets[3] = { &Sources, &MidSources, &NewSources };
		for (int32 Set = 0; Set < 3; ++Set)
		{
			TArray<double> X;
			Sets[Set]->ReadLocations(X);
			OutCm[Set] = 0.0;
			for (int32 Index = 0; Index < X.Num() && Index < Truth.Num(); ++Index)
			{
				OutCm[Set] = FMath::Max(OutCm[Set], FMath::Abs(X[Index] - (Truth[Index] + CurrentTruthOffsetCm)));
			}
		}
	}
	TArray<int64> ServerStamps;
	/** A test's own cvars, applied after the run's standard ones (the forced budget among them). */
	TFunction<void(UE::Cadence::Tests::FScopedCVars&)> ConfigureCVars;

	int64 StampAgo(int32 Ticks) const
	{
		const int32 Index = ServerStamps.Num() - 1 - Ticks;
		return ServerStamps.IsValidIndex(Index) ? ServerStamps[Index] : 0;
	}

	bool Run(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bCoalesce, bool bOpaque, int32 NumSources, int32 Depth, int32 FeedInterval, int32 Ticks, UE::Cadence::Tests::Private::CoalescingSpec::FRunResult& OutResult)
	{
		using namespace UE::Cadence::Tests;
		ServerStamps.Reset();
		Fixture.LagFrames = 3;
		Fixture.FrameTimes.Reset(Mode);
		FFixtureOptions Options;
		Options.CadenceMode = ECadenceMode::VariableTick;
		if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilEngaged(300))
		{
			AddError(TEXT("Cadence did not engage on both sides within 300 ticks"));
			return false;
		}
		/** The resim steps by the recorded world delta, as the forward tick did: with the physics clock, the client's dilation would make the resim re-derive every frame a little differently from the forward pass, and a capture a group stepped over would feed that difference back as server state. */
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 0);
		/** Matching server states resim rather than skip, so the two runs resim the same frames and the server states restore what the prediction already holds. */
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("0"));
		/** Every resim past the accurate head coalesces as far as the time cap allows, or none does; a test's own settings come after. */
		/** Two accurate head frames, the shape the tests judge (the default is one). */
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 2);
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), bCoalesce ? 1 : 0);
		Fixture.CVars.SetString(TEXT("cadence.Resim.Coalescing.BudgetMultiplier"), TEXT("0.000001"));
		/** Three physics steps of recorded time per group, the cap the shape tests judge against. */
		Fixture.CVars.SetString(TEXT("cadence.Resim.Coalescing.MaxStepMs"), *FString::Printf(TEXT("%.3f"), 3.0 * UCadenceSubsystem::GetPhysicsStepSeconds(Fixture.ClientContext.World) * 1000.0));
		/** The budget decides here, whatever a coalesced test pass (CADENCE_COALESCE_PASS) set on the fixture. */
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), 0);
		/** Stage 1: the shape and budget tests judge the cuts; the stage's own cases set it. */
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Stage"), 1);
		if (ConfigureCVars)
		{
			ConfigureCVars(Fixture.CVars);
		}
		OutResult.StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(Fixture.ClientContext.World);
		if (!Sources.Create(Fixture.ClientContext.World, NumSources, 30.0, bOpaque || bSourcesWithOpaque || VarCorrectionTick != INDEX_NONE))
		{
			AddError(TEXT("Could not create the tracked sources on the client"));
			return false;
		}
		if (bWithPlayedBackSet && !PlayedBackSources.Create(Fixture.ClientContext.World, NumSources, 30.0, /*bWithOpaque*/ false, /*bPlayedBack*/ true))
		{
			AddError(TEXT("Could not create the played-back sources on the client"));
			return false;
		}
		const bool bStaggered = StaggerDepths.Num() == 2;
		if (bStaggered && !(Reference.Create(Fixture.ClientContext.World, NumSources, 30.0) && MidSources.Create(Fixture.ClientContext.World, NumSources, 30.0) && NewSources.Create(Fixture.ClientContext.World, NumSources, 30.0)))
		{
			AddError(TEXT("Could not create the staggered sources on the client"));
			return false;
		}
		const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
		const UCadenceSubsystem* ServerCadence = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
		const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (ClientCadence == nullptr || ServerCadence == nullptr || Cache == nullptr)
		{
			AddError(TEXT("No Cadence subsystem and state cache on both sides"));
			return false;
		}
		const uint64 CoalescedBefore = ClientCadence->GetDriverStats().TotalCoalescedFrames;
		const uint64 CoalescedByBudgetBefore = ClientCadence->GetDriverStats().TotalCoalescedByBudgetFrames;
		const uint64 DeferredForBudgetBefore = ClientCadence->GetDriverStats().TotalResimDeferredForBudget;
		const uint64 ResimFramesBefore = ClientCadence->GetDriverStats().TotalGTResimFrames;
		const uint64 ResimsBefore = ClientCadence->GetDriverStats().TotalGameThreadResims;
		const uint64 BoundaryStaleBefore = Cache->GetCounters().NumBoundaryCapturesMarkedStale;
		const uint64 CutAtBoundaryBefore = ClientCadence->GetDriverStats().TotalGroupsCutAtBoundary;
		const uint64 CutAtTimeCapBefore = ClientCadence->GetDriverStats().TotalGroupsCutAtTimeCap;
		const uint64 CapturesInterpolatedBefore = Cache->GetCounters().NumCapturesInterpolated;
		const uint64 SlotsInterpolatedBefore = Cache->GetCounters().NumSlotsInterpolated;

		uint64 LastBoundaryFrame = TNumericLimits<uint64>::Max();
		bool bLastBoundaryStaleBefore = false;
		/** The captures the last staggered feed's oldest and in-between states landed in, and the truth's offset before that feed. */
		uint64 FeedRewindFrame = TNumericLimits<uint64>::Max();
		uint64 FeedMidFrame = TNumericLimits<uint64>::Max();
		double OffsetBeforeFeedCm = 0.0;
		for (int32 Tick = 0; Tick < Ticks; ++Tick)
		{
			Fixture.Tick(1);
			ServerStamps.Add(ServerCadence->GetReplicatedStateFrame(nullptr));
			/** The feed's resim ran this tick: the captures between the two landings were passed over by the group that ended before the in-between set's, and hold what that set predicted before this feed corrected it. */
			if (FeedRewindFrame != TNumericLimits<uint64>::Max() && FeedMidFrame != TNumericLimits<uint64>::Max())
			{
				for (uint64 Frame = FeedRewindFrame + 1; Frame < FeedMidFrame; ++Frame)
				{
					OutResult.InsideGroupErrorCm = FMath::Max(OutResult.InsideGroupErrorCm, MidSources.MaxCachedErrorFrom(Reference, Frame, OffsetBeforeFeedCm));
				}
			}
			FeedRewindFrame = TNumericLimits<uint64>::Max();
			if (bStaggered && CurrentTruthOffsetCm > 0.0)
			{
				double ErrorsCm[3];
				ReadTruthErrors(ErrorsCm);
				for (int32 Set = 0; Set < 3; ++Set)
				{
					OutResult.TicksOffTruth[Set] += (ErrorsCm[Set] > 1.0) ? 1 : 0;
				}
			}
			/** Between two feeds, a few ticks after the last one's resim. */
			if (bStaggered && Tick == Ticks / 2 + 7)
			{
				ReadTruthErrors(OutResult.TruthErrorMidRunCm);
			}
			/** The resim from the older transform ran across the payload's capture this tick: it may not have marked it stale (a mark left by an earlier resim, before the payload landed, is not this one's). */
			if (LastBoundaryFrame != TNumericLimits<uint64>::Max())
			{
				++OutResult.Boundaries;
				OutResult.StaleBoundaries += (!bLastBoundaryStaleBefore && Cache->IsCaptureStale(LastBoundaryFrame)) ? 1 : 0;
				LastBoundaryFrame = TNumericLimits<uint64>::Max();
			}
			if (Tick == VarCorrectionTick && Sources.FeedServerOpaqueVelocity(StampAgo(Depth), CorrectedVar) == 0)
			{
				AddError(TEXT("The server's var correction did not land"));
			}
			if (Tick % FeedInterval == 0)
			{
				const int64 Stamp = StampAgo(Depth);
				uint64 LocalFrame = 0;
				if (bOpaque && Cache->MapServerFrameToLocal(Stamp, LocalFrame))
				{
					LastBoundaryFrame = Cache->SnapToCaptureFrame(LocalFrame);
					bLastBoundaryStaleBefore = Cache->IsCaptureStale(LastBoundaryFrame);
				}
				if (bStaggered)
				{
					/** Once the deepest landing has a stamp, every feed lands a state on all three sets, each that feed's step further from the prediction. */
					if (Stamp > 0)
					{
						/** From the second feed on the in-between set is on the truth the feed before left. */
						uint64 RewindFrame = 0;
						uint64 MidFrame = 0;
						if (!bStaggerOntoNewest && CurrentTruthOffsetCm > 0.0 && Cache->MapServerFrameToLocal(Stamp, RewindFrame) && Cache->MapServerFrameToLocal(StampAgo(StaggerDepths[0]), MidFrame))
						{
							FeedRewindFrame = Cache->SnapToCaptureFrame(RewindFrame);
							FeedMidFrame = Cache->SnapToCaptureFrame(MidFrame);
							OffsetBeforeFeedCm = CurrentTruthOffsetCm;
						}
						CurrentTruthOffsetCm += TruthOffsetCm;
						Sources.FeedServerStateFrom(Reference, Stamp, CurrentTruthOffsetCm, /*bAtSlotInstant*/ true);
						(bStaggerOntoNewest ? NewSources : MidSources).FeedServerStateFrom(Reference, StampAgo(StaggerDepths[0]), CurrentTruthOffsetCm, /*bAtSlotInstant*/ true);
						NewSources.FeedServerStateFrom(Reference, StampAgo(StaggerDepths[1]), CurrentTruthOffsetCm, /*bAtSlotInstant*/ true);
					}
				}
				else
				{
					Sources.FeedServerState(Stamp, 0.0, /*bAtSlotInstant*/ true);
				}
				if (bOpaque)
				{
					if (Sources.FeedServerOpaque(Stamp) == 0)
					{
						LastBoundaryFrame = TNumericLimits<uint64>::Max();
					}
					Sources.FeedServerState(StampAgo(Depth + FeedInterval), 0.0, /*bAtSlotInstant*/ true);
				}
			}
			OutResult.LargestGroup = FMath::Max(OutResult.LargestGroup, ClientCadence->GetDriverStats().LastCoalesceMultiplier);
			OutResult.DeepestResim = FMath::Max(OutResult.DeepestResim, ClientCadence->GetDriverStats().LastResimSpanFrames);
			OutResult.LargestGroupSeconds = FMath::Max(OutResult.LargestGroupSeconds, ClientCadence->GetDriverStats().LastCoalesceStepSeconds);
			if (ClientCadence->GetDriverStats().LastCoalesceMultiplier > 1)
			{
				OutResult.LastGroups = TArray<int32>(ClientCadence->GetDriverStats().LastResimGroupFrames);
				OutResult.LastCuts.Reset();
				for (const TCHAR Cut : ClientCadence->GetDriverStats().LastResimGroupCuts)
				{
					OutResult.LastCuts.AppendChar(Cut);
				}
			}
		}
		OutResult.CoalescedFrames = ClientCadence->GetDriverStats().TotalCoalescedFrames - CoalescedBefore;
		OutResult.CoalescedByBudgetFrames = ClientCadence->GetDriverStats().TotalCoalescedByBudgetFrames - CoalescedByBudgetBefore;
		OutResult.DeferredForBudget = ClientCadence->GetDriverStats().TotalResimDeferredForBudget - DeferredForBudgetBefore;
		OutResult.ResimFrames = ClientCadence->GetDriverStats().TotalGTResimFrames - ResimFramesBefore;
		OutResult.Resims = ClientCadence->GetDriverStats().TotalGameThreadResims - ResimsBefore;
		OutResult.BoundaryCapturesMarkedStale = Cache->GetCounters().NumBoundaryCapturesMarkedStale - BoundaryStaleBefore;
		OutResult.CutAtBoundary = ClientCadence->GetDriverStats().TotalGroupsCutAtBoundary - CutAtBoundaryBefore;
		OutResult.CutAtTimeCap = ClientCadence->GetDriverStats().TotalGroupsCutAtTimeCap - CutAtTimeCapBefore;
		OutResult.CapturesInterpolated = Cache->GetCounters().NumCapturesInterpolated - CapturesInterpolatedBefore;
		OutResult.SlotsInterpolated = Cache->GetCounters().NumSlotsInterpolated - SlotsInterpolatedBefore;
		const uint64 HeadFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
		for (uint64 Frame = (HeadFrame > 40) ? HeadFrame - 40 : 0; Frame <= HeadFrame; ++Frame)
		{
			OutResult.StaleCapturesAtEnd += Cache->IsCaptureStale(Frame) ? 1 : 0;
		}

		Sources.ReadLocations(OutResult.FinalX);
		if (bStaggered)
		{
			ReadTruthErrors(OutResult.TruthErrorAtEndCm);
		}
		if (VarCorrectionTick != INDEX_NONE)
		{
			OutResult.SourcesHoldingVar = Sources.CountHoldingVelocity(CorrectedVar, (HeadFrame > 30) ? HeadFrame - 30 : 0, HeadFrame, OutResult.CapturesWithoutVar);
		}
		return true;
	}

	void Finish()
	{
		Sources.Destroy();
		PlayedBackSources.Destroy();
		LateSources.Destroy();
		bSourcesWithOpaque = false;
		bWithPlayedBackSet = false;
		Reference.Destroy();
		MidSources.Destroy();
		NewSources.Destroy();
		StaggerDepths.Reset();
		TruthOffsetCm = 0.0;
		CurrentTruthOffsetCm = 0.0;
		bStaggerOntoNewest = false;
		VarCorrectionTick = INDEX_NONE;
		Fixture.TearDown();
		ConfigureCVars = nullptr;
	}

	static double LargestDifference(const TArray<double>& A, const TArray<double>& B)
	{
		double MaxDiff = 0.0;
		for (int32 Index = 0; Index < A.Num() && Index < B.Num(); ++Index)
		{
			MaxDiff = FMath::Max(MaxDiff, FMath::Abs(A[Index] - B[Index]));
		}
		return MaxDiff;
	}
END_DEFINE_SPEC(FCadenceCoalescingSpec)

void FCadenceCoalescingSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::CoalescingSpec;

	AfterEach([this]()
	{
		Finish();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));
		It(*(TEXT("a forced coalesced resim integrates the same motion as the frame-by-frame resim") + Suffix), [this, Mode]()
		{
			FRunResult Coalesced;
			if (!Run(Mode, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Coalesced))
			{
				return;
			}
			Finish();
			FRunResult Plain;
			if (!Run(Mode, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 8, 300, Plain))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the forced resims coalesced frames (%llu of %llu resimulated, %llu resims)"), static_cast<unsigned long long>(Coalesced.CoalescedFrames), static_cast<unsigned long long>(Coalesced.ResimFrames), static_cast<unsigned long long>(Coalesced.Resims)), Coalesced.CoalescedFrames > 0);
			TestTrue(FString::Printf(TEXT("the coalesced run resimulated fewer frames (%llu) than the plain one (%llu)"), static_cast<unsigned long long>(Coalesced.ResimFrames), static_cast<unsigned long long>(Plain.ResimFrames)), Coalesced.ResimFrames < Plain.ResimFrames);
			TestTrue(FString::Printf(TEXT("no group held more than three physics steps of recorded time (%.4f s of %.4f, largest %d frames)"), Coalesced.LargestGroupSeconds, 3.0 * Coalesced.StepSeconds, Coalesced.LargestGroup), Coalesced.LargestGroupSeconds <= 3.0 * Coalesced.StepSeconds + 1e-6);
			TestEqual(TEXT("the plain run coalesced nothing"), static_cast<int64>(Plain.CoalescedFrames), static_cast<int64>(0));
			TestEqual(TEXT("both runs kept every source"), Coalesced.FinalX.Num(), Plain.FinalX.Num());
			double MaxDiff = 0.0;
			for (int32 Index = 0; Index < Coalesced.FinalX.Num() && Index < Plain.FinalX.Num(); ++Index)
			{
				MaxDiff = FMath::Max(MaxDiff, FMath::Abs(Coalesced.FinalX[Index] - Plain.FinalX[Index]));
			}
			/** Linear motion at 30 cm/s with server states that agree, at their slots' own instants: a frame dropped or doubled is 0.3 cm and more; the float rounding of positions near 10 m, summed over different groups, stays under 0.1 cm. */
			TestTrue(FString::Printf(TEXT("the coalesced run ends where the plain one does (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
			TestEqual(TEXT("no group stepped across a landed transform"), static_cast<int64>(Coalesced.BoundaryCapturesMarkedStale), static_cast<int64>(0));
		});
	}

	It(*FString::Printf(TEXT("a forced coalesced resim never steps across a var payload (%s)"), FFrameTimes::Name(FFrameTimes::EMode::VariableFast)), [this]()
	{
		FRunResult Coalesced;
		if (!Run(FFrameTimes::EMode::VariableFast, /*bCoalesce*/ true, /*bOpaque*/ true, 10, 16, 8, 300, Coalesced))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("the forced resims coalesced frames (%llu of %llu resimulated)"), static_cast<unsigned long long>(Coalesced.CoalescedFrames), static_cast<unsigned long long>(Coalesced.ResimFrames)), Coalesced.CoalescedFrames > 0);
		TestTrue(FString::Printf(TEXT("var payloads landed (%d)"), Coalesced.Boundaries), Coalesced.Boundaries > 0);
		TestEqual(FString::Printf(TEXT("the resims across the var payloads recaptured their captures, never stepped over them (%d of %d marked stale)"), Coalesced.StaleBoundaries, Coalesced.Boundaries), Coalesced.StaleBoundaries, 0);
		/** The cache's counter sees every mark, including one the interpolation undid and one on a capture that was stale before the payload landed, which the transition above cannot. */
		TestEqual(TEXT("no group stepped across a landed payload or transform"), static_cast<int64>(Coalesced.BoundaryCapturesMarkedStale), static_cast<int64>(0));
	});

	It(TEXT("a forced coalesced resim never steps across a var payload, ends its groups before the payloads, and the sources end where the plain run's do (variable tick independent)"), [this]()
	{
		/** No accurate head: the resim's first frame ends in the payload's capture, so only a sized first step has the payload ahead of it. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 0);
		};
		FRunResult Folded;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ true, 10, 16, 8, 300, Folded))
		{
			return;
		}
		Finish();
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ true, 10, 16, 8, 300, Plain))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("var payloads landed (%d)"), Folded.Boundaries), Folded.Boundaries > 0);
		TestEqual(FString::Printf(TEXT("the resims across the var payloads recaptured their captures, never stepped over them (%d of %d marked stale)"), Folded.StaleBoundaries, Folded.Boundaries), Folded.StaleBoundaries, 0);
		/** The cache's counter sees every mark, including one the interpolation undid and one on a capture that was stale before the payload landed, which the transition above cannot. */
		TestEqual(TEXT("no group stepped across a landed payload or transform"), Folded.BoundaryCapturesMarkedStale, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("groups ended at the payloads (%llu)"), static_cast<unsigned long long>(Folded.CutAtBoundary)), Folded.CutAtBoundary > 0);
		TestTrue(FString::Printf(TEXT("the resims folded frames (%llu)"), static_cast<unsigned long long>(Folded.CoalescedFrames)), Folded.CoalescedFrames > 0);
		const double MaxDiff = LargestDifference(Folded.FinalX, Plain.FinalX);
		TestTrue(FString::Printf(TEXT("the sources end where the plain run's do (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
	});

	It(TEXT("server states that land at different captures inside the span one resim folds each reach their object: sets landing 16, 11 and 6 ticks back all end on the server's truth, as frame by frame (variable tick independent)"), [this]()
	{
		auto Configure = [this]()
		{
			StaggerDepths = { 11, 6 };
			TruthOffsetCm = 5.0;
			ConfigureCVars = [](FScopedCVars& CVars)
			{
				CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 0);
				CVars.SetString(TEXT("cadence.Resim.Coalescing.MaxStepMs"), TEXT("0"));
			};
		};
		Configure();
		FRunResult Folded;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Folded))
		{
			return;
		}
		Finish();
		Configure();
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 8, 300, Plain))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("STAGGEREDTICKS|offTruth=%d,%d,%d|plainOffTruth=%d,%d,%d"), Folded.TicksOffTruth[0], Folded.TicksOffTruth[1], Folded.TicksOffTruth[2], Plain.TicksOffTruth[0], Plain.TicksOffTruth[1], Plain.TicksOffTruth[2]));
		AddInfo(FString::Printf(TEXT("STAGGERED|midRun=%.3f,%.3f,%.3f|end=%.3f,%.3f,%.3f|plainMidRun=%.3f,%.3f,%.3f|plainEnd=%.3f,%.3f,%.3f|steps=%llu|plainSteps=%llu|resims=%llu|plainResims=%llu|cutLanded=%llu|groups=%d|cuts=%s"),
			Folded.TruthErrorMidRunCm[0], Folded.TruthErrorMidRunCm[1], Folded.TruthErrorMidRunCm[2], Folded.TruthErrorAtEndCm[0], Folded.TruthErrorAtEndCm[1], Folded.TruthErrorAtEndCm[2],
			Plain.TruthErrorMidRunCm[0], Plain.TruthErrorMidRunCm[1], Plain.TruthErrorMidRunCm[2], Plain.TruthErrorAtEndCm[0], Plain.TruthErrorAtEndCm[1], Plain.TruthErrorAtEndCm[2],
			static_cast<unsigned long long>(Folded.ResimFrames), static_cast<unsigned long long>(Plain.ResimFrames), static_cast<unsigned long long>(Folded.Resims), static_cast<unsigned long long>(Plain.Resims),
			static_cast<unsigned long long>(Folded.CutAtBoundary), Folded.LastGroups.Num(), *Folded.LastCuts));
		TestTrue(FString::Printf(TEXT("the resims folded frames (%llu) and took fewer steps than frame by frame (%llu vs %llu)"), static_cast<unsigned long long>(Folded.CoalescedFrames), static_cast<unsigned long long>(Folded.ResimFrames), static_cast<unsigned long long>(Plain.ResimFrames)), Folded.CoalescedFrames > 0 && Folded.ResimFrames < Plain.ResimFrames);
		AddInfo(FString::Printf(TEXT("STAGGEREDINSIDE|insideGroup=%.3f|plainInsideGroup=%.3f"), Folded.InsideGroupErrorCm, Plain.InsideGroupErrorCm));
		/** The group's own prediction, not a blend towards the state the recapture at its end restores: a state landing late in such a capture is judged against what the client predicted there. */
		TestTrue(FString::Printf(TEXT("a capture the group ending before a landing passed over holds the prediction the step made (%.3f cm from it, frame by frame %.3f)"), Folded.InsideGroupErrorCm, Plain.InsideGroupErrorCm), Folded.InsideGroupErrorCm >= 0.0 && Folded.InsideGroupErrorCm < 0.1 && Plain.InsideGroupErrorCm < 0.1);
		static const TCHAR* SetNames[3] = { TEXT("oldest"), TEXT("in between"), TEXT("newest") };
		for (int32 Set = 0; Set < 3; ++Set)
		{
			/** Every feed moves the truth 5 cm from where the sets are: a state that did not reach its object shows as that, until its next landing. */
			TestTrue(FString::Printf(TEXT("frame by frame, the set landing %s is on the server's truth mid-run and at the end (%.3f, %.3f cm)"), SetNames[Set], Plain.TruthErrorMidRunCm[Set], Plain.TruthErrorAtEndCm[Set]), Plain.TruthErrorMidRunCm[Set] < 0.1 && Plain.TruthErrorAtEndCm[Set] < 0.1);
			TestTrue(FString::Printf(TEXT("folded, the set landing %s is off the truth for no more ticks than frame by frame (%d vs %d)"), SetNames[Set], Folded.TicksOffTruth[Set], Plain.TicksOffTruth[Set]), Folded.TicksOffTruth[Set] <= Plain.TicksOffTruth[Set] + 1);
			TestTrue(FString::Printf(TEXT("folded, the set landing %s is on the server's truth mid-run and at the end (%.3f, %.3f cm)"), SetNames[Set], Folded.TruthErrorMidRunCm[Set], Folded.TruthErrorAtEndCm[Set]), Folded.TruthErrorMidRunCm[Set] < 0.1 && Folded.TruthErrorAtEndCm[Set] < 0.1);
		}
	});

	It(TEXT("the captures a forced group passes over get interpolated predictions and stay usable (variable tick independent)"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), 4);
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceIgnoreCuts"), 31);
		};
		FRunResult Interpolated;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Interpolated))
		{
			return;
		}
		Finish();
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 8, 300, Plain))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("INTERPOLATED|captures=%llu|slots=%llu|staleAtEnd=%d|steps=%llu|depth=%d|plainDepth=%d|diff=%.4f"),
			static_cast<unsigned long long>(Interpolated.CapturesInterpolated), static_cast<unsigned long long>(Interpolated.SlotsInterpolated), Interpolated.StaleCapturesAtEnd,
			static_cast<unsigned long long>(Interpolated.ResimFrames), Interpolated.DeepestResim, Plain.DeepestResim,
			LargestDifference(Interpolated.FinalX, Plain.FinalX)));
		TestTrue(FString::Printf(TEXT("the groups folded frames (%llu)"), static_cast<unsigned long long>(Interpolated.CoalescedFrames)), Interpolated.CoalescedFrames > 0);
		TestTrue(FString::Printf(TEXT("captures the groups passed over were interpolated (%llu captures, %llu slots)"), static_cast<unsigned long long>(Interpolated.CapturesInterpolated), static_cast<unsigned long long>(Interpolated.SlotsInterpolated)), Interpolated.CapturesInterpolated > 0 && Interpolated.SlotsInterpolated >= Interpolated.CapturesInterpolated);
		TestEqual(TEXT("and none of the last 40 frames holds a stale capture"), Interpolated.StaleCapturesAtEnd, 0);
		/** Linear motion interpolates exactly, so a resim that starts from an interpolated capture ends where the frame-by-frame one does. */
		const double MaxDiff = LargestDifference(Interpolated.FinalX, Plain.FinalX);
		TestTrue(FString::Printf(TEXT("the sources end where the plain run's do (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
	});

	It(TEXT("with interpolated captures, no time cap and no accurate head, payloads landing every tick resim from their own captures: the depth stays at the plain run's (variable tick independent)"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 0);
			CVars.SetString(TEXT("cadence.Resim.Coalescing.MaxStepMs"), TEXT("0"));
		};
		FRunResult Interpolated;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ true, 10, 16, 1, 300, Interpolated))
		{
			return;
		}
		Finish();
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ true, 10, 16, 1, 300, Plain))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("INTERPOLATEDLANDINGS|captures=%llu|steps=%llu|plainSteps=%llu|resims=%llu|depth=%d|plainDepth=%d|staleAtEnd=%d|diff=%.4f|groups=%d|cuts=%s"),
			static_cast<unsigned long long>(Interpolated.CapturesInterpolated), static_cast<unsigned long long>(Interpolated.ResimFrames), static_cast<unsigned long long>(Plain.ResimFrames),
			static_cast<unsigned long long>(Interpolated.Resims), Interpolated.DeepestResim, Plain.DeepestResim,
			Interpolated.StaleCapturesAtEnd, LargestDifference(Interpolated.FinalX, Plain.FinalX), Interpolated.LastGroups.Num(), *Interpolated.LastCuts));
		TestTrue(FString::Printf(TEXT("captures were interpolated (%llu)"), static_cast<unsigned long long>(Interpolated.CapturesInterpolated)), Interpolated.CapturesInterpolated > 0);
		/** A landing in a capture a group passed over resims from that capture, not from the group's start, so the depth does not grow with the groups. */
		TestTrue(FString::Printf(TEXT("the deepest resim spanned %d frames, the plain run's %d"), Interpolated.DeepestResim, Plain.DeepestResim), Interpolated.DeepestResim <= Plain.DeepestResim + 2);
		const double MaxDiff = LargestDifference(Interpolated.FinalX, Plain.FinalX);
		TestTrue(FString::Printf(TEXT("the sources end near where the plain run's do (largest difference %.4f cm)"), MaxDiff), MaxDiff < 1.0);
	});

	It(TEXT("a landing a newer one of the same object superseded ends a group like any other, and the object still ends on the server's truth: one set landing 11 and 6 ticks back beside one landing 16 back (variable tick independent)"), [this]()
	{
		StaggerDepths = { 11, 6 };
		TruthOffsetCm = 5.0;
		bStaggerOntoNewest = true;
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 0);
			CVars.SetString(TEXT("cadence.Resim.Coalescing.MaxStepMs"), TEXT("0"));
		};
		FRunResult Superseded;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Superseded))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("SUPERSEDED|offTruth=%d,%d|end=%.3f,%.3f|steps=%llu|foldedOverLanded=%llu|cuts=%s"),
			Superseded.TicksOffTruth[0], Superseded.TicksOffTruth[2], Superseded.TruthErrorAtEndCm[0], Superseded.TruthErrorAtEndCm[2], static_cast<unsigned long long>(Superseded.ResimFrames),
			static_cast<unsigned long long>(Superseded.BoundaryCapturesMarkedStale), *Superseded.LastCuts));
		/** The frame a state landed in is a step of its own: a group ends before each landing and folds over none. */
		TestEqual(TEXT("captures with a landing in them that a group folded over"), Superseded.BoundaryCapturesMarkedStale, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("the set landing oldest stays on the truth (%d ticks off, %.3f cm at the end)"), Superseded.TicksOffTruth[0], Superseded.TruthErrorAtEndCm[0]), Superseded.TicksOffTruth[0] == 0 && Superseded.TruthErrorAtEndCm[0] < 0.1);
		TestTrue(FString::Printf(TEXT("the set with the superseded landing stays on the truth (%d ticks off, %.3f cm at the end)"), Superseded.TicksOffTruth[2], Superseded.TruthErrorAtEndCm[2]), Superseded.TicksOffTruth[2] == 0 && Superseded.TruthErrorAtEndCm[2] < 0.1);
	});

	It(TEXT("the state cache's folded-group calls rewrite each channel a passed-over slot predicts, leave a played-back source's ring alone, and keep a capture that was stale before the step stale while a tracked source in it was left out (variable tick independent)"), [this]()
	{
		/** Worlds and sources as any run sets them up, resimulated frame by frame; the cache's folded-group calls are then made directly, as a coalesced step makes them. */
		bSourcesWithOpaque = true;
		bWithPlayedBackSet = true;
		FRunResult Setup;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 8, 40, Setup))
		{
			return;
		}
		if (!LateSources.Create(Fixture.ClientContext.World, 10, 30.0))
		{
			AddError(TEXT("Could not create the late sources on the client"));
			return;
		}
		Fixture.Tick(12);
		UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
		/** The folded frames: the step passes over the captures after the first up to the last and ends in the one after it. */
		const uint64 First = Head - 6;
		const uint64 Last = Head - 2;
		auto CountStale = [Cache, First, Last]()
		{
			int32 Num = 0;
			for (uint64 Frame = First + 1; Frame <= Last; ++Frame)
			{
				Num += Cache->IsCaptureStale(Frame) ? 1 : 0;
			}
			return Num;
		};
		auto FrameDt = [](uint64) { return 1.0 / 60.0; };
		auto FoldOver = [Cache, First, Last, &FrameDt](const TArray<UObject*>& Objects)
		{
			Cache->BeginFoldedGroup(Objects, First, Last + 1);
			Cache->MarkCapturesStale(First + 1, Last);
			Cache->InterpolateFoldedCaptures(First, Last, FrameDt);
		};
		TArray<UObject*> Predicted;
		Sources.GetObjects(Predicted);
		TArray<UObject*> PredictedAndPlayedBack = Predicted;
		PlayedBackSources.GetObjects(PredictedAndPlayedBack);
		TArray<UObject*> Everything = PredictedAndPlayedBack;
		LateSources.GetObjects(Everything);
		if (!TestEqual(TEXT("no capture of the range is stale after frame-by-frame resims"), CountStale(), 0))
		{
			return;
		}

		/** A step over captures that were usable: the late sources it leaves out do not hold them back, and the played-back sources get no slot written. */
		const uint64 SlotsBefore = Cache->GetCounters().NumSlotsInterpolated;
		Cache->BeginFoldedGroup(PredictedAndPlayedBack, First, Last + 1);
		Cache->MarkCapturesStale(First + 1, Last);
		const int32 NumPassedOver = CountStale();
		Cache->InterpolateFoldedCaptures(First, Last, FrameDt);
		const uint64 SlotsWritten = Cache->GetCounters().NumSlotsInterpolated - SlotsBefore;
		TestTrue(FString::Printf(TEXT("the step passed over captures (%d)"), NumPassedOver), NumPassedOver > 0);
		TestEqual(TEXT("the captures are usable again, the sources the step left out notwithstanding"), CountStale(), 0);
		TestEqual(TEXT("a slot was written for each predicted source in each capture, none for a played-back one"), SlotsWritten, static_cast<uint64>(NumPassedOver) * static_cast<uint64>(Sources.Num()));

		/** A var landed in a passed-over slot: the summary beside it is the step's to rewrite, the var stays the server's. */
		UCadencePerfTrackedObject* Moved = Predicted.IsEmpty() ? nullptr : Cast<UCadencePerfTrackedObject>(Predicted[0]);
		if (Moved == nullptr)
		{
			AddError(TEXT("The first tracked source is no perf object"));
			return;
		}
		const uint64 LandedFrame = Cache->SnapToCaptureFrame(First + 1);
		const TConstArrayView<uint8> VarBytes(reinterpret_cast<const uint8*>(&CorrectedVar), sizeof(FVector));
		if (!TestTrue(TEXT("the first passed-over frame is a capture and takes the server's var"), LandedFrame == First + 1 && Cache->TryConsumeAuthoritativeOpaqueState(Moved, LandedFrame, VarBytes)))
		{
			return;
		}
		Moved->Location.X += 1000.0;
		FoldOver(PredictedAndPlayedBack);
		FCadenceBodyState Rewritten;
		TArray<uint8> KeptVar;
		const bool bRead = Cache->ReadCachedState(Moved, LandedFrame, Rewritten) && Cache->ReadOpaqueState(Moved, LandedFrame, KeptVar);
		TestTrue(FString::Printf(TEXT("the summary beside the landed var was rewritten from the step (%.1f cm from the object)"), bRead ? FMath::Abs(Rewritten.X.X - Moved->Location.X) : -1.0), bRead && FMath::Abs(Rewritten.X.X - Moved->Location.X) < 0.1);
		TestTrue(TEXT("the landed var is still the server's"), bRead && KeptVar.Num() == VarBytes.Num() && FMemory::Memcmp(KeptVar.GetData(), VarBytes.GetData(), VarBytes.Num()) == 0);
		TestEqual(TEXT("and the captures are usable"), CountStale(), 0);

		/** Captures an earlier step left stale: a step that leaves tracked sources out does not make them usable, one that takes every source does. */
		Cache->MarkCapturesStale(First + 1, Last);
		FoldOver(PredictedAndPlayedBack);
		TestEqual(TEXT("captures stale before the step stay stale while the late sources are left out"), CountStale(), NumPassedOver);
		FoldOver(Everything);
		TestEqual(TEXT("and are usable once a step takes every tracked source"), CountStale(), 0);

		/** A source the step recomputes but cannot read at its start has nothing to interpolate from: its slots keep what no resim recomputed, so the captures stay stale, as they do when its end cannot be read. */
		Sources.SetUnreadable(true);
		Cache->BeginFoldedGroup(Everything, First, Last + 1);
		Sources.SetUnreadable(false);
		Cache->MarkCapturesStale(First + 1, Last);
		Cache->InterpolateFoldedCaptures(First, Last, FrameDt);
		TestEqual(TEXT("captures stay stale when sources could not be read at the step's start"), CountStale(), NumPassedOver);
		FoldOver(Everything);
		TestEqual(TEXT("and are usable again after a step that could read them"), CountStale(), 0);

		/** A source that was played back when the step began and took a predicted write during it is the resim's to recompute from then on: its slots were left alone, so the captures stay stale. */
		Cache->BeginFoldedGroup(Everything, First, Last + 1);
		PlayedBackSources.SetPlayedBack(false);
		Cache->MarkCapturesStale(First + 1, Last);
		Cache->InterpolateFoldedCaptures(First, Last, FrameDt);
		TestEqual(TEXT("captures stay stale when a played-back source took a predicted write during the step"), CountStale(), NumPassedOver);
		PlayedBackSources.SetPlayedBack(true);
		FoldOver(Everything);
		TestEqual(TEXT("and are usable again once the source is played back as the step began"), CountStale(), 0);
	});

	It(TEXT("a var the server corrected once stays corrected while later resims start from captures a coalesced step passed over, and with cadence.Resim.Coalescing.InterpolatedOpaque 0 those captures give the old value back (variable tick independent)"), [this]()
	{
		auto Configure = [this](int32 OpaquePolicy)
		{
			VarCorrectionTick = 100;
			ConfigureCVars = [OpaquePolicy](FScopedCVars& CVars)
			{
				CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), 3);
				CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceIgnoreCuts"), 16);
				CVars.SetInt(TEXT("cadence.Resim.Coalescing.InterpolatedOpaque"), OpaquePolicy);
			};
		};
		/** Feeds every 7 ticks against groups of 3: the rewind frames walk through every phase of the groups, so resims start from passed-over captures. */
		Configure(2);
		FRunResult Kept;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 7, 300, Kept))
		{
			return;
		}
		Finish();
		Configure(0);
		FRunResult Forward;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 7, 300, Forward))
		{
			return;
		}
		Finish();
		Configure(2);
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 7, 300, Plain))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("CORRECTEDVAR|holding=%d|capturesWithout=%d|forwardHolding=%d|forwardCapturesWithout=%d|plainHolding=%d|plainCapturesWithout=%d|interpolated=%llu"),
			Kept.SourcesHoldingVar, Kept.CapturesWithoutVar, Forward.SourcesHoldingVar, Forward.CapturesWithoutVar, Plain.SourcesHoldingVar, Plain.CapturesWithoutVar, static_cast<unsigned long long>(Kept.CapturesInterpolated)));
		TestEqual(TEXT("frame by frame, every source holds the server's var at the end"), Plain.SourcesHoldingVar, 10);
		TestTrue(FString::Printf(TEXT("captures were interpolated (%llu)"), static_cast<unsigned long long>(Kept.CapturesInterpolated)), Kept.CapturesInterpolated > 0);
		TestEqual(TEXT("coalesced, every source holds the server's var at the end"), Kept.SourcesHoldingVar, 10);
		TestEqual(TEXT("and none of its captures of the last 30 frames holds another value"), Kept.CapturesWithoutVar, 0);
		TestTrue(FString::Printf(TEXT("with the forward pass's opaque state kept in every passed-over capture, sources lose the var (%d of 10 hold it)"), Forward.SourcesHoldingVar), Forward.SourcesHoldingVar < 10);
	});

	It(TEXT("cadence.Resim.Coalescing.ForceGroupFrames -1 asks for the whole resim as one step: the time cap still cuts it, and ForceIgnoreCuts 31 removes every cut (variable tick independent)"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), -1);
		};
		FRunResult Capped;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Capped))
		{
			return;
		}
		Finish();
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), -1);
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceIgnoreCuts"), 31);
		};
		FRunResult Whole;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Whole))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("with the cap, no group stands for more than it (%.4f s of %.4f) and it cut groups (%llu)"), Capped.LargestGroupSeconds, 3.0 * Capped.StepSeconds, static_cast<unsigned long long>(Capped.CutAtTimeCap)), Capped.LargestGroupSeconds <= 3.0 * Capped.StepSeconds + 1.0e-6 && Capped.CutAtTimeCap > 0);
		TestTrue(FString::Printf(TEXT("the capped steps name the time cap (%s)"), *Capped.LastCuts), Capped.LastCuts.Contains(TEXT("T")));
		TestEqual(TEXT("without the cap nothing was cut by it"), Whole.CutAtTimeCap, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("without the cap a group stands for more than it (%.4f s)"), Whole.LargestGroupSeconds), Whole.LargestGroupSeconds > 3.0 * Whole.StepSeconds);
		TestTrue(FString::Printf(TEXT("every cut ignored, a resim is one step (%d steps, %s)"), Whole.LastGroups.Num(), *Whole.LastCuts), Whole.LastGroups.Num() == 1 && Whole.LastCuts == TEXT("H"));
		const double MaxDiff = LargestDifference(Whole.FinalX, Capped.FinalX);
		TestTrue(FString::Printf(TEXT("linear motion ends in the same place either way (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
	});

	It(TEXT("cadence.Resim.Coalescing.ForceIgnoreCuts 1 lets a forced group step across a var payload, which no forced group does without it (variable tick independent)"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), 4);
		};
		FRunResult Cut;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ true, 10, 16, 8, 300, Cut))
		{
			return;
		}
		Finish();
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), 4);
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceIgnoreCuts"), 1);
		};
		FRunResult Ignored;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ true, 10, 16, 8, 300, Ignored))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("payloads landed in both runs (%d, %d)"), Cut.Boundaries, Ignored.Boundaries), Cut.Boundaries > 0 && Ignored.Boundaries > 0);
		TestEqual(TEXT("with the cut no group stepped over a landed capture"), Cut.BoundaryCapturesMarkedStale, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("the cut ended groups at landed states (%llu)"), static_cast<unsigned long long>(Cut.CutAtBoundary)), Cut.CutAtBoundary > 0);
		TestTrue(FString::Printf(TEXT("without it groups stepped over landed captures (%llu)"), static_cast<unsigned long long>(Ignored.BoundaryCapturesMarkedStale)), Ignored.BoundaryCapturesMarkedStale > 0);
		TestTrue(FString::Printf(TEXT("and fewer were cut at one (%llu)"), static_cast<unsigned long long>(Ignored.CutAtBoundary)), Ignored.CutAtBoundary < Cut.CutAtBoundary);
	});

	It(TEXT("with cadence.Resim.Coalescing.AccurateHeadFrames 0 no step of a forced coalesced resim is a plain head frame: the first is sized and ends at the landed state, the next is already a group (variable tick independent)"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 0);
		};
		FRunResult Headless;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Headless))
		{
			return;
		}
		Finish();
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 8, 300, Plain))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("a resim coalesced (steps of the last one that did: %d, ended by %s)"), Headless.LastGroups.Num(), *Headless.LastCuts), Headless.LastGroups.Num() >= 2);
		if (Headless.LastGroups.Num() >= 2)
		{
			/** The resim starts a capture before the landed state and the frame that ends in that capture is a step of its own: sized, it is cut at the landing (L) where a plain head frame reads H. */
			TestTrue(FString::Printf(TEXT("the first step was sized and ended at the landed state (%d frame, ended by %s)"), Headless.LastGroups[0], *Headless.LastCuts), Headless.LastGroups[0] == 1 && Headless.LastCuts.StartsWith(TEXT("L")));
			TestTrue(FString::Printf(TEXT("the step after it folded frames (%d)"), Headless.LastGroups[1]), Headless.LastGroups[1] > 1);
		}
		const double MaxDiff = LargestDifference(Headless.FinalX, Plain.FinalX);
		TestTrue(FString::Printf(TEXT("the sources end where the plain run's do (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
	});

	It(TEXT("a forced coalesced resim runs its accurate head frame by frame and folds the rest under the time cap (variable tick independent)"), [this]()
	{
		FRunResult Coalesced;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Coalesced))
		{
			return;
		}
		FString Shape;
		int32 Largest = 0;
		for (const int32 Group : Coalesced.LastGroups)
		{
			Shape += FString::Printf(TEXT("%d "), Group);
			Largest = FMath::Max(Largest, Group);
		}
		TestTrue(FString::Printf(TEXT("a resim coalesced (steps of the last one that did: %s)"), *Shape), Coalesced.LastGroups.Num() >= 3);
		if (Coalesced.LastGroups.Num() >= 3)
		{
			/** cadence.Resim.Coalescing.AccurateHeadFrames, 2 in every run of this spec: the first two steps are plain frames, the second one's cost sizes the first group. */
			TestEqual(TEXT("the first frame resimulated alone"), Coalesced.LastGroups[0], 1);
			TestEqual(TEXT("the second frame resimulated alone"), Coalesced.LastGroups[1], 1);
			TestTrue(FString::Printf(TEXT("a later step folded frames (largest %d)"), Largest), Largest > 1);
		}
		TestTrue(FString::Printf(TEXT("no group held more than three physics steps of recorded time (%.4f s of %.4f)"), Coalesced.LargestGroupSeconds, 3.0 * Coalesced.StepSeconds), Coalesced.LargestGroupSeconds <= 3.0 * Coalesced.StepSeconds + 1e-6);
	});

	It(TEXT("a resim inside the frame budget folds nothing and one past it folds because of the budget (variable tick independent)"), [this]()
	{
		/** A budget no resim reaches: the frame's own multiplier is turned back to 1 so only the frame budget decides. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Resim.Coalescing.BudgetMultiplier"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Perf.FrameBudgetMs"), TEXT("100000"));
		};
		FRunResult Roomy;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Roomy))
		{
			return;
		}
		Finish();
		/** No room at all, and no waiting: every step past the accurate head folds what the time cap allows, because of the budget. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Resim.Coalescing.BudgetMultiplier"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Perf.FrameBudgetMs"), TEXT("0.001"));
			CVars.SetString(TEXT("cadence.Perf.BudgetReserveMs"), TEXT("0"));
			CVars.SetString(TEXT("cadence.Perf.ResimFloorMs"), TEXT("0"));
			CVars.SetString(TEXT("cadence.Perf.MaxBudgetDeferFrames"), TEXT("0"));
		};
		FRunResult Tight;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Tight))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("inside the budget the resims ran (%llu) and folded nothing (%llu frames)"), static_cast<unsigned long long>(Roomy.Resims), static_cast<unsigned long long>(Roomy.CoalescedFrames)), Roomy.Resims > 0 && Roomy.CoalescedFrames == 0);
		TestTrue(FString::Printf(TEXT("past the budget the resims ran (%llu) and folded frames because of it (%llu of %llu folded)"), static_cast<unsigned long long>(Tight.Resims), static_cast<unsigned long long>(Tight.CoalescedByBudgetFrames), static_cast<unsigned long long>(Tight.CoalescedFrames)), Tight.Resims > 0 && Tight.CoalescedByBudgetFrames > 0 && Tight.CoalescedByBudgetFrames == Tight.CoalescedFrames);
		TestEqual(TEXT("no resim waited for the budget with no waits allowed"), static_cast<int64>(Tight.DeferredForBudget), static_cast<int64>(0));
		const double MaxDiff = LargestDifference(Roomy.FinalX, Tight.FinalX);
		TestTrue(FString::Printf(TEXT("the sources end where the roomy run's do (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
	});

	It(TEXT("a resim that cannot fit the frame budget waits a frame and a later frame serves it (variable tick independent)"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Resim.Coalescing.BudgetMultiplier"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Perf.FrameBudgetMs"), TEXT("0.001"));
			CVars.SetString(TEXT("cadence.Perf.BudgetReserveMs"), TEXT("0"));
			CVars.SetString(TEXT("cadence.Perf.ResimFloorMs"), TEXT("0"));
			CVars.SetString(TEXT("cadence.Perf.MaxBudgetDeferFrames"), TEXT("2"));
		};
		FRunResult Waiting;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ true, /*bOpaque*/ false, 10, 16, 8, 300, Waiting))
		{
			return;
		}
		Finish();
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bCoalesce*/ false, /*bOpaque*/ false, 10, 16, 8, 300, Plain))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("resims waited for the budget (%llu waits)"), static_cast<unsigned long long>(Waiting.DeferredForBudget)), Waiting.DeferredForBudget > 0);
		TestTrue(FString::Printf(TEXT("the waits were served within two frames (%llu resims ran, %llu waits)"), static_cast<unsigned long long>(Waiting.Resims), static_cast<unsigned long long>(Waiting.DeferredForBudget)), Waiting.Resims > 0 && Waiting.DeferredForBudget <= 2 * Waiting.Resims);
		const double MaxDiff = LargestDifference(Waiting.FinalX, Plain.FinalX);
		/** A wait re-queues the divergence at its object's newest server state: nothing is lost, the sources end where the plain run's do. */
		TestTrue(FString::Printf(TEXT("the sources end where the plain run's do (largest difference %.4f cm)"), MaxDiff), MaxDiff < 0.1);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
