// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.Tests.ResimSpread: a game-thread resim run in slices over several frames ends on the state the resim in one frame gives, keeps the head on its prediction
// in between, takes the slices its slice allowance asks for and no more than its limit allows, and ends a slice before the step that allowance cannot pay.

#include "CadencePerfSources.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::ResimSpreadSpec
{
	/** What one run gathers: N moving synthetic sources on the client, corrected from Depth ticks back by a server whose truth is a second set no state ever lands on, moved a step further at every feed so every landing diverges. */
	struct FRunResult
	{
		TArray<double> FinalX;
		TArray<double> FinalTruthX;
		/** After every tick: the largest and the smallest distance of the sources from the truth as the feeds so far left it, whether a ResimSpread was in flight, the slices run so far, the steps of the slice the tick ran and why that slice stopped. */
		TArray<double> ErrorPerTick;
		TArray<double> SmallestErrorPerTick;
		TArray<double> TruthOffsetPerTick;
		TArray<bool> InFlightPerTick;
		TArray<uint64> SlicesPerTick;
		TArray<int32> StepsPerTick;
		TArray<ECadenceResimSliceStop> StopPerTick;
		/** Why each slice of the run stopped, in order, read after every client frame: a fixture tick can hold several, and StopPerTick has only its last. */
		TArray<ECadenceResimSliceStop> StopsSeen;
		/** After every tick of a run that listens to the reports: the misprediction-timeout corrections reported so far. */
		TArray<int32> TimeoutCorrectionsPerTick;
		/** Of each completed resim, in order, read after every client frame: the slices it took, the engine frames it used, the most its limit allowed and why its last slice was the last. */
		TArray<int32> SlicesPerResim;
		TArray<int32> FramesPerResim;
		TArray<int32> AllowedPerResim;
		TArray<ECadenceResimSpreadFinish> FinishPerResim;
		uint64 Resims = 0;
		uint64 Steps = 0;
		uint64 CoalescedFrames = 0;
		uint64 Skipped = 0;
		uint64 ResimSpreads = 0;
		uint64 Slices = 0;
		uint64 Aborted = 0;
		uint64 LimitFinishes = 0;
		uint64 NoGainFinishes = 0;
		uint64 NotCheaper = 0;
		uint64 NotCheaperFinishes = 0;
		uint64 Absorbed = 0;
		uint64 Held = 0;
		uint64 CutAtFrameCap = 0;
		uint64 BudgetWaits = 0;
		uint64 AgedOut = 0;
		int32 MostSlices = 0;
		int32 MostStepsInSlice = 0;
		int32 DeepestResim = 0;
		int32 LargestGroup = 0;
		/** Ticks, from the first feed on, that ended with a ResimSpread in flight. */
		int32 TicksInFlight = 0;
		/** The limits every ResimSpread must hold, whatever the case: those the driver itself counted past its frames, and by the spec's own count after every client frame the most frames one was in flight past the frames allowed and the most seconds of frame time past its time limit and a frame. All 0. */
		uint64 PastLimit = 0;
		int32 MostFramesPastLimit = 0;
		double MostSecondsPastTimeLimit = 0.0;
		/** The most client frames a ResimSpread was seen in flight. */
		int32 MostFramesInFlight = 0;
	};
}

BEGIN_DEFINE_SPEC(FCadenceResimSpreadSpec, "Cadence.Tests.ResimSpread", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	/** The corrected set, and the server's truth: a set that moves the same and takes no state. */
	UE::Cadence::Tests::FPerfSourceSet Sources;
	UE::Cadence::Tests::FPerfSourceSet Reference;
	TArray<int64> ServerStamps;
	/** How far each feed moves the truth past the last, so every landing diverges; and where it stands. */
	double TruthStepCm = 10.0;
	double CurrentTruthOffsetCm = 0.0;
	/** Whether a feed carries its slot's own instant as its stamp, so no alignment step moves it; false leaves the server's stamp, which the resim aligns from. */
	bool bFeedAtSlotInstant = true;
	/** A test's own cvars, applied after the run's standard ones. */
	TFunction<void(UE::Cadence::Tests::FScopedCVars&)> ConfigureCVars;
	/** Called before every fixture tick of a run with the tick's index. */
	TFunction<void(int32)> BeforeTick;
	/** Called after every fixture tick of a run with the tick's index, before the run's own feed. */
	TFunction<void(int32)> AfterTick;
	/** With bListenToReports a run turns cadence.Debug.Reports on and keeps the client's resim reports and counts its misprediction-timeout corrections. */
	bool bListenToReports = false;
	TArray<FCadenceResimReport> ResimReports;
	int32 TimeoutCorrections = 0;
	FDelegateHandle ResimReportHandle;
	FDelegateHandle CorrectionReportHandle;
	/** Seconds the client's forward frame sleeps, outside any resim: a game thread that is slow on its own. */
	float ForwardSleepSeconds = 0.0f;
	FDelegateHandle ForwardSleepHandle;
	/** Whether the slow-client relaxation was engaged after any tick of the run. */
	bool bSawSlowMode = false;
	FDelegateHandle ClientFrameHandle;
	/** The run a client frame's sample goes to; null outside Run. */
	UE::Cadence::Tests::Private::ResimSpreadSpec::FRunResult* ActiveResult = nullptr;
	/** What the last client frame's sample saw: the resims and slices counted, and of the ResimSpread in flight its serial number, the frames it ended in flight, the frame time since its first slice and the longest of those frames. */
	uint64 SampledResims = 0;
	uint64 SampledSlices = 0;
	uint64 FlightSerial = 0;
	int32 FlightFrames = 0;
	double FlightSeconds = 0.0;
	double FlightLongestFrameSeconds = 0.0;
	/** Set by a case that stops forcing slices in flight: that flight is long past a time limit it never ran under, and is not held to it. */
	bool bForcedSlicesEndInFlight = false;
	/** A second corrected set and its truth, for a case that brings them to life in flight; and what its feed moved the truth by and how many states the cache took. */
	UE::Cadence::Tests::FPerfSourceSet Late;
	UE::Cadence::Tests::FPerfSourceSet LateReference;
	double LateOffsetCm = 0.0;
	int32 LateFed = 0;

	void StopListening()
	{
		UE::Cadence::Reports::OnResim().Remove(ResimReportHandle);
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionReportHandle);
		ResimReportHandle.Reset();
		CorrectionReportHandle.Reset();
		if (UCadenceSubsystem* ClientCadence = (Fixture.ClientContext.World != nullptr) ? Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>() : nullptr)
		{
			ClientCadence->OnForwardFrameComplete().Remove(ForwardSleepHandle);
			ClientCadence->OnForwardFrameComplete().Remove(ClientFrameHandle);
		}
		ForwardSleepHandle.Reset();
		ClientFrameHandle.Reset();
		ActiveResult = nullptr;
	}

	int64 StampAgo(int32 Ticks) const
	{
		const int32 Index = ServerStamps.Num() - 1 - Ticks;
		return ServerStamps.IsValidIndex(Index) ? ServerStamps[Index] : 0;
	}

	/** Lands the truth of Depth ticks back on the corrected set, a step further than the last feed left it. */
	void FeedTruth(int32 Depth)
	{
		const int64 Stamp = StampAgo(Depth);
		if (Stamp > 0)
		{
			CurrentTruthOffsetCm += TruthStepCm;
			Sources.FeedServerStateFrom(Reference, Stamp, CurrentTruthOffsetCm, bFeedAtSlotInstant);
		}
	}

	static double LargestDifference(const TArray<double>& A, const TArray<double>& B, double Offset = 0.0)
	{
		double MaxDiff = 0.0;
		for (int32 Index = 0; Index < A.Num() && Index < B.Num(); ++Index)
		{
			MaxDiff = FMath::Max(MaxDiff, FMath::Abs(A[Index] - (B[Index] + Offset)));
		}
		return MaxDiff;
	}

	static double SmallestDifference(const TArray<double>& A, const TArray<double>& B, double Offset = 0.0)
	{
		double MinDiff = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index < A.Num() && Index < B.Num(); ++Index)
		{
			MinDiff = FMath::Min(MinDiff, FMath::Abs(A[Index] - (B[Index] + Offset)));
		}
		return (MinDiff == TNumericLimits<double>::Max()) ? 0.0 : MinDiff;
	}

	/** Reads what the client frame before this one left: the resims that reached the head and the slices run, per client frame and not per fixture tick, and the spec's own count of how long a ResimSpread has been in flight against what it was allowed. FrameSeconds is the frame time since that frame. */
	void SampleClientFrame(const UCadenceSubsystem::FCadenceDriverStats& Stats, double FrameSeconds, UE::Cadence::Tests::Private::ResimSpreadSpec::FRunResult& Out)
	{
		if (Stats.TotalGameThreadResims > SampledResims)
		{
			SampledResims = Stats.TotalGameThreadResims;
			Out.SlicesPerResim.Add(Stats.LastResimSlices);
			Out.FramesPerResim.Add(Stats.LastResimSpreadFrames);
			Out.AllowedPerResim.Add(Stats.LastResimSpreadSlicesAllowed);
			Out.FinishPerResim.Add(Stats.LastResimSpreadFinish);
			Out.MostSlices = FMath::Max(Out.MostSlices, Stats.LastResimSlices);
			Out.DeepestResim = FMath::Max(Out.DeepestResim, Stats.LastResimSpanFrames);
		}
		if (Stats.LastSliceStop != ECadenceResimSliceStop::None)
		{
			Out.StopsSeen.Add(Stats.LastSliceStop);
		}
		if (Stats.TotalResimSlices > SampledSlices)
		{
			SampledSlices = Stats.TotalResimSlices;
			Out.MostStepsInSlice = FMath::Max(Out.MostStepsInSlice, Stats.LastResimGroupFrames.Num());
			Out.LargestGroup = FMath::Max(Out.LargestGroup, Stats.LastCoalesceMultiplier);
		}
		if (!Stats.bResimSpreadInFlight)
		{
			return;
		}
		if (Stats.ResimSpreadSerial != FlightSerial)
		{
			FlightSerial = Stats.ResimSpreadSerial;
			FlightFrames = 0;
			FlightSeconds = 0.0;
			FlightLongestFrameSeconds = 0.0;
		}
		/** It ended one more frame in flight, and the frame that has begun is one more it uses. */
		++FlightFrames;
		FlightSeconds += FrameSeconds;
		FlightLongestFrameSeconds = FMath::Max(FlightLongestFrameSeconds, FrameSeconds);
		Out.MostFramesInFlight = FMath::Max(Out.MostFramesInFlight, FlightFrames);
		Out.MostFramesPastLimit = FMath::Max(Out.MostFramesPastLimit, FlightFrames + 1 - Stats.ResimSpreadSlicesAllowed);
		/** The time limit binds unless it is off or the slices are forced, and from the frame past the ones a flight always has (MinFrames); a ResimSpread still in flight this long after its first slice has outlasted it by more than a frame. */
		const IConsoleVariable* MaxMs = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Resim.ResimSpread.MaxMs"));
		const IConsoleVariable* MinFrames = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Resim.ResimSpread.MinFrames"));
		const IConsoleVariable* ForceSlices = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Resim.ResimSpread.ForceSlices"));
		const bool bPastMinFrames = MinFrames == nullptr || FlightFrames + 1 > MinFrames->GetInt();
		if (MaxMs != nullptr && MaxMs->GetFloat() > 0.0f && bPastMinFrames && (ForceSlices == nullptr || ForceSlices->GetInt() <= 1) && !bForcedSlicesEndInFlight)
		{
			Out.MostSecondsPastTimeLimit = FMath::Max(Out.MostSecondsPastTimeLimit, FlightSeconds - static_cast<double>(MaxMs->GetFloat()) * 0.001 - FlightLongestFrameSeconds - 1e-4);
		}
	}

	/** Runs Ticks frames with a feed from Depth ticks back every FeedInterval ticks from tick FirstFeedTick on (FeedInterval 0: that one feed alone). */
	bool Run(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bResimSpread, int32 NumSources, int32 Depth, int32 FirstFeedTick, int32 FeedInterval, int32 Ticks, UE::Cadence::Tests::Private::ResimSpreadSpec::FRunResult& OutResult)
	{
		using namespace UE::Cadence::Tests;
		ServerStamps.Reset();
		CurrentTruthOffsetCm = 0.0;
		Fixture.LagFrames = 3;
		Fixture.FrameTimes.Reset(Mode);
		FFixtureOptions Options;
		Options.CadenceMode = ECadenceMode::VariableTick;
		if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilEngaged(300))
		{
			AddError(TEXT("Cadence did not engage on both sides within 300 ticks"));
			return false;
		}
		/** The resim steps by the recorded world delta, as the forward tick did, so a resimulated frame integrates what its forward frame did. */
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.StepWithPhysicsClock"), 0);
		/** Every landing resims: the runs compared resim the same frames. */
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("0"));
		Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), bResimSpread ? 1 : 0);
		Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 0);
		/** No folding unless a case asks for it, whatever a coalesced test pass set on the fixture. */
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 0);
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), 0);
		Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Stage"), 1);
		/** Every step counts the same on the wall budget, so the slice counts do not depend on the machine. */
		Fixture.CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("0.001"));
		Fixture.CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0"));
		if (ConfigureCVars)
		{
			ConfigureCVars(Fixture.CVars);
		}
		if (!Sources.Create(Fixture.ClientContext.World, NumSources, 30.0) || !Reference.Create(Fixture.ClientContext.World, NumSources, 30.0))
		{
			AddError(TEXT("Could not create the tracked sources on the client"));
			return false;
		}
		UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
		const UCadenceSubsystem* ServerCadence = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
		const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (ClientCadence == nullptr || ServerCadence == nullptr || Cache == nullptr)
		{
			AddError(TEXT("No Cadence subsystem and state cache on both sides"));
			return false;
		}
		if (bListenToReports)
		{
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			ResimReportHandle = UE::Cadence::Reports::OnResim().AddLambda([this, ClientWorld](const FCadenceResimReport& Report)
			{
				if (Report.World == ClientWorld && !Report.bSkipped)
				{
					ResimReports.Add(Report);
				}
			});
			CorrectionReportHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this, ClientWorld](const FCadenceCorrectionReport& Report)
			{
				TimeoutCorrections += (Report.World == ClientWorld && Report.bTimeoutCorrected) ? 1 : 0;
			});
		}
		if (ForwardSleepSeconds > 0.0f)
		{
			const float SleepSeconds = ForwardSleepSeconds;
			ForwardSleepHandle = ClientCadence->OnForwardFrameComplete().AddLambda([SleepSeconds]()
			{
				FPlatformProcess::Sleep(SleepSeconds);
			});
		}
		const UCadenceSubsystem::FCadenceDriverStats Before = ClientCadence->GetDriverStats();
		const uint64 AgedOutBefore = Cache->GetCounters().NumAgedOutCorrections;
		ActiveResult = &OutResult;
		SampledResims = Before.TotalGameThreadResims;
		SampledSlices = Before.TotalResimSlices;
		FlightSerial = Before.ResimSpreadSerial;
		FlightFrames = 0;
		FlightSeconds = 0.0;
		FlightLongestFrameSeconds = 0.0;
		/** After every client frame's forward tick and before its resim: what the frame before left is sampled. */
		ClientFrameHandle = ClientCadence->OnForwardFrameComplete().AddLambda([this, ClientCadence]()
		{
			if (ActiveResult != nullptr)
			{
				SampleClientFrame(ClientCadence->GetDriverStats(), static_cast<double>(Fixture.ClientContext.World->GetDeltaSeconds()), *ActiveResult);
			}
		});

		for (int32 Tick = 0; Tick < Ticks; ++Tick)
		{
			if (BeforeTick)
			{
				BeforeTick(Tick);
			}
			const UCadenceSubsystem::FCadenceDriverStats BeforeTickStats = ClientCadence->GetDriverStats();
			Fixture.Tick(1);
			ServerStamps.Add(ServerCadence->GetReplicatedStateFrame(nullptr));
			const UCadenceSubsystem::FCadenceDriverStats& Stats = ClientCadence->GetDriverStats();

			TArray<double> X;
			TArray<double> TruthX;
			Sources.ReadLocations(X);
			Reference.ReadLocations(TruthX);
			OutResult.ErrorPerTick.Add(LargestDifference(X, TruthX, CurrentTruthOffsetCm));
			OutResult.SmallestErrorPerTick.Add(SmallestDifference(X, TruthX, CurrentTruthOffsetCm));
			OutResult.TruthOffsetPerTick.Add(CurrentTruthOffsetCm);
			OutResult.InFlightPerTick.Add(Stats.bResimSpreadInFlight);
			OutResult.SlicesPerTick.Add(Stats.TotalResimSlices - Before.TotalResimSlices);
			const bool bSliceRan = Stats.TotalResimSlices > BeforeTickStats.TotalResimSlices;
			OutResult.StepsPerTick.Add(bSliceRan ? Stats.LastResimGroupFrames.Num() : 0);
			OutResult.StopPerTick.Add(Stats.LastSliceStop);
			OutResult.TicksInFlight += (Stats.bResimSpreadInFlight && Tick >= FirstFeedTick) ? 1 : 0;
			bSawSlowMode |= Stats.bSlowMode;
			OutResult.TimeoutCorrectionsPerTick.Add(TimeoutCorrections);

			if (AfterTick)
			{
				AfterTick(Tick);
			}
			const bool bFeed = (FeedInterval > 0) ? (Tick >= FirstFeedTick && (Tick - FirstFeedTick) % FeedInterval == 0) : (Tick == FirstFeedTick);
			if (bFeed)
			{
				FeedTruth(Depth);
			}
		}
		const UCadenceSubsystem::FCadenceDriverStats& After = ClientCadence->GetDriverStats();
		/** What the last client frame left, which no later frame's sample reads. */
		SampleClientFrame(After, 0.0, OutResult);
		ActiveResult = nullptr;
		OutResult.Resims = After.TotalGameThreadResims - Before.TotalGameThreadResims;
		OutResult.Steps = After.TotalGTResimFrames - Before.TotalGTResimFrames;
		OutResult.CoalescedFrames = After.TotalCoalescedFrames - Before.TotalCoalescedFrames;
		OutResult.Skipped = After.TotalSkippedGameThreadResims - Before.TotalSkippedGameThreadResims;
		OutResult.ResimSpreads = After.TotalResimSpreads - Before.TotalResimSpreads;
		OutResult.Slices = After.TotalResimSlices - Before.TotalResimSlices;
		OutResult.Aborted = After.TotalResimSpreadAborted - Before.TotalResimSpreadAborted;
		OutResult.LimitFinishes = After.TotalResimSpreadLimitFinishes - Before.TotalResimSpreadLimitFinishes;
		OutResult.NoGainFinishes = After.TotalResimSpreadNoGainFinishes - Before.TotalResimSpreadNoGainFinishes;
		OutResult.NotCheaper = After.TotalResimSpreadsNotCheaper - Before.TotalResimSpreadsNotCheaper;
		OutResult.NotCheaperFinishes = After.TotalResimSpreadNotCheaperFinishes - Before.TotalResimSpreadNotCheaperFinishes;
		OutResult.Absorbed = After.TotalTargetsAbsorbed - Before.TotalTargetsAbsorbed;
		OutResult.Held = After.TotalTargetsHeld - Before.TotalTargetsHeld;
		OutResult.CutAtFrameCap = After.TotalGroupsCutAtFrameCap - Before.TotalGroupsCutAtFrameCap;
		OutResult.BudgetWaits = (After.TotalResimDeferredForBudget - Before.TotalResimDeferredForBudget) + (After.TotalResimRejectedByGuard - Before.TotalResimRejectedByGuard);
		OutResult.AgedOut = Cache->GetCounters().NumAgedOutCorrections - AgedOutBefore;
		OutResult.PastLimit = After.TotalResimSpreadsPastLimit - Before.TotalResimSpreadsPastLimit;
		Sources.ReadLocations(OutResult.FinalX);
		Reference.ReadLocations(OutResult.FinalTruthX);
		CheckLimits(OutResult, bResimSpread);
		return true;
	}

	/** What holds for every run, whatever its case: no ResimSpread uses a frame more than its limit allowed, and none outlasts its time limit by more than a frame. */
	void CheckLimits(const UE::Cadence::Tests::Private::ResimSpreadSpec::FRunResult& Result, bool bResimSpread)
	{
		TestEqual(TEXT("limit: the driver counted no ResimSpread past the frames its limit allowed"), static_cast<int64>(Result.PastLimit), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("limit: no ResimSpread was seen in flight past the frames its limit allowed (%d frame(s) past)"), Result.MostFramesPastLimit), Result.MostFramesPastLimit <= 0);
		TestTrue(FString::Printf(TEXT("limit: no ResimSpread outlasted its time limit by more than a frame (%.1f ms past)"), Result.MostSecondsPastTimeLimit * 1000.0), Result.MostSecondsPastTimeLimit <= 0.0);
		int32 MostFramesOverAllowed = 0;
		for (int32 Index = 0; bResimSpread && Index < Result.FramesPerResim.Num(); ++Index)
		{
			MostFramesOverAllowed = FMath::Max(MostFramesOverAllowed, Result.FramesPerResim[Index] - Result.AllowedPerResim[Index]);
		}
		TestTrue(FString::Printf(TEXT("limit: no resim that reached the head used more frames than it was allowed (%d over)"), MostFramesOverAllowed), MostFramesOverAllowed <= 0);
	}

	void Finish()
	{
		StopListening();
		Sources.Destroy();
		Reference.Destroy();
		Late.Destroy();
		LateReference.Destroy();
		Fixture.TearDown();
		ConfigureCVars = nullptr;
		BeforeTick = nullptr;
		AfterTick = nullptr;
		bListenToReports = false;
		ResimReports.Reset();
		TimeoutCorrections = 0;
		ForwardSleepSeconds = 0.0f;
		bSawSlowMode = false;
		bForcedSlicesEndInFlight = false;
		LateOffsetCm = 0.0;
		LateFed = 0;
		TruthStepCm = 10.0;
		CurrentTruthOffsetCm = 0.0;
		bFeedAtSlotInstant = true;
	}

	FString Describe(const UE::Cadence::Tests::Private::ResimSpreadSpec::FRunResult& Result) const
	{
		return FString::Printf(TEXT("%llu resim(s), %llu of them ResimSpreads, %llu slice(s), %llu step(s), %llu frame(s) folded, most slices %d, most steps in a slice %d, deepest %d, most frames in flight %d; finished for the limit %llu, for no gain %llu, absorbed %llu, left for the judge %llu, dropped %llu"),
			static_cast<unsigned long long>(Result.Resims), static_cast<unsigned long long>(Result.ResimSpreads), static_cast<unsigned long long>(Result.Slices), static_cast<unsigned long long>(Result.Steps), static_cast<unsigned long long>(Result.CoalescedFrames),
			Result.MostSlices, Result.MostStepsInSlice, Result.DeepestResim, Result.MostFramesInFlight,
			static_cast<unsigned long long>(Result.LimitFinishes), static_cast<unsigned long long>(Result.NoGainFinishes),
			static_cast<unsigned long long>(Result.Absorbed), static_cast<unsigned long long>(Result.Held), static_cast<unsigned long long>(Result.Aborted));
	}

	/** The largest distance of the corrected set from the truth after tick Tick, per tick of the series, for a case's log. */
	static FString ErrorSeries(const UE::Cadence::Tests::Private::ResimSpreadSpec::FRunResult& Result, int32 FromTick, int32 ToTick)
	{
		FString Series;
		for (int32 Tick = FromTick; Tick < ToTick && Tick < Result.ErrorPerTick.Num(); ++Tick)
		{
			Series += FString::Printf(TEXT(" %d:%.2f%s"), Tick, Result.ErrorPerTick[Tick], Result.InFlightPerTick[Tick] ? TEXT("*") : TEXT(""));
		}
		return Series;
	}
END_DEFINE_SPEC(FCadenceResimSpreadSpec)

void FCadenceResimSpreadSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::ResimSpreadSpec;

	AfterEach([this]()
	{
		Finish();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));
		It(*(TEXT("a resim forced into 2, 3 and 4 slices ends on the state the resim in one frame gives") + Suffix), [this, Mode]()
		{
			FRunResult Plain;
			if (!Run(Mode, /*bResimSpread*/ false, 10, 12, 30, 20, 200, Plain))
			{
				return;
			}
			TestTrue(TEXT("the plain run resimulated"), Plain.Resims > 0 && Plain.ResimSpreads == 0);
			TestTrue(FString::Printf(TEXT("the plain run ends on the server's truth (%.4f cm off)"), LargestDifference(Plain.FinalX, Plain.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Plain.FinalX, Plain.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
			for (const int32 NumSlices : { 2, 3, 4 })
			{
				Finish();
				ConfigureCVars = [NumSlices](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), NumSlices); };
				FRunResult Sliced;
				if (!Run(Mode, /*bResimSpread*/ true, 10, 12, 30, 20, 200, Sliced))
				{
					return;
				}
				AddInfo(FString::Printf(TEXT("RESIMSPREAD|forced %d|%s"), NumSlices, *Describe(Sliced)));
				TestTrue(FString::Printf(TEXT("%d slices: every resim ran as a ResimSpread (%s)"), NumSlices, *Describe(Sliced)), Sliced.ResimSpreads > 0 && Sliced.ResimSpreads == Sliced.Resims);
				TestEqual(FString::Printf(TEXT("%d slices: none took more"), NumSlices), Sliced.MostSlices, NumSlices);
				/** Every resim, not the costliest alone. Where frames outrun the captures a slice runs on to the next one, so a resim may take a slice fewer there. */
				const int32 FewestSlices = Sliced.SlicesPerResim.IsEmpty() ? 0 : FMath::Min(Sliced.SlicesPerResim);
				TestTrue(FString::Printf(TEXT("%d slices: each resim took that many (the fewest took %d)"), NumSlices, FewestSlices), (Mode == FFrameTimes::EMode::VariableFast) ? FewestSlices >= 2 : FewestSlices == NumSlices);
				TestEqual(FString::Printf(TEXT("%d slices: as many corrections as the plain run"), NumSlices), static_cast<int64>(Sliced.Resims), static_cast<int64>(Plain.Resims));
				const double Difference = LargestDifference(Sliced.FinalX, Plain.FinalX);
				TestTrue(FString::Printf(TEXT("%d slices: the final state is the plain run's (%.4f cm apart)"), NumSlices, Difference), Difference < 0.01);
				TestEqual(FString::Printf(TEXT("%d slices: nothing dropped"), NumSlices), static_cast<int64>(Sliced.Aborted), static_cast<int64>(0));
			}
		});
	}

	It(TEXT("between slices the head keeps its prediction, and the correction shows when a slice reaches the head"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 3); };
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bResimSpread*/ true, 10, 12, 30, 0, 60, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|head|%s"), *Describe(Sliced)));
		TestEqual(TEXT("one ResimSpread ran"), static_cast<int64>(Sliced.ResimSpreads), static_cast<int64>(1));
		TestEqual(TEXT("two frames ended with it in flight"), Sliced.TicksInFlight, 2);
		int32 InFlightTicks = 0;
		for (int32 Tick = 31; Tick < Sliced.ErrorPerTick.Num(); ++Tick)
		{
			if (Sliced.InFlightPerTick[Tick])
			{
				++InFlightTicks;
				/** The truth moved by the feed's step and the head has not followed yet: every source stands where its prediction left it, the nearest as the farthest. */
				TestTrue(FString::Printf(TEXT("tick %d, in flight: every source is still a feed's step from the truth (%.4f to %.4f cm)"), Tick, Sliced.SmallestErrorPerTick[Tick], Sliced.ErrorPerTick[Tick]),
					FMath::IsNearlyEqual(Sliced.ErrorPerTick[Tick], TruthStepCm, 0.01) && FMath::IsNearlyEqual(Sliced.SmallestErrorPerTick[Tick], TruthStepCm, 0.01));
			}
			else if (InFlightTicks > 0)
			{
				TestTrue(FString::Printf(TEXT("tick %d, after the last slice: the head is on the truth (%.4f cm)"), Tick, Sliced.ErrorPerTick[Tick]), Sliced.ErrorPerTick[Tick] < 0.01);
			}
		}
		TestEqual(TEXT("the in-flight frames were seen"), InFlightTicks, 2);
	});

	It(TEXT("a ResimSpread resimulates every recorded frame once: the frames of the first slice's span and one more for each later slice"), [this]()
	{
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bResimSpread*/ false, 10, 12, 30, 0, 60, Plain))
		{
			return;
		}
		Finish();
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 3); };
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bResimSpread*/ true, 10, 12, 30, 0, 60, Sliced))
		{
			return;
		}
		TestEqual(TEXT("one resim each"), static_cast<int64>(Sliced.Resims), static_cast<int64>(Plain.Resims));
		TestEqual(TEXT("three slices"), Sliced.MostSlices, 3);
		TestEqual(TEXT("the head moved twice during the ResimSpread: two more frames than the plain resim"), Sliced.DeepestResim, Plain.DeepestResim + 2);
		TestEqual(TEXT("a step per frame, none folded and none run twice"), static_cast<int64>(Sliced.Steps), static_cast<int64>(Plain.Steps) + 2);
		TestEqual(TEXT("no frame folded"), static_cast<int64>(Sliced.CoalescedFrames), static_cast<int64>(0));
	});

	It(TEXT("a resim that fits its slice allowance runs in one frame, as with ResimSpread off"), [this]()
	{
		FRunResult Off;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ false, 10, 12, 30, 20, 150, Off))
		{
			return;
		}
		Finish();
		FRunResult On;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 20, 150, On))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|fits|%s"), *Describe(On)));
		TestEqual(TEXT("no ResimSpread"), static_cast<int64>(On.ResimSpreads), static_cast<int64>(0));
		TestEqual(TEXT("the same resims"), static_cast<int64>(On.Resims), static_cast<int64>(Off.Resims));
		TestEqual(TEXT("the same steps"), static_cast<int64>(On.Steps), static_cast<int64>(Off.Steps));
		TestTrue(TEXT("the same final state"), LargestDifference(On.FinalX, Off.FinalX) < 0.01);
	});

	It(TEXT("a resim over its slice allowance stays exact over the slices its cost needs, eight steps to a slice"), [this]()
	{
		/** 16.6 ms frames: a slice may spend 8.3 ms, a step counts 1 ms and the slice's own work 0.3 ms, so a slice pays for eight steps and the six slices that 100 ms allows hold a resim of some 24 frames exact. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.3"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		};
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 8, 30, 30, 150, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|exact|%s"), *Describe(Sliced)));
		TestTrue(FString::Printf(TEXT("the resims ran as ResimSpreads (%s)"), *Describe(Sliced)), Sliced.ResimSpreads > 0);
		TestEqual(TEXT("no slice ran more than eight steps"), Sliced.MostStepsInSlice, 8);
		TestEqual(TEXT("nothing folded: the slices allowed hold the resim exact"), static_cast<int64>(Sliced.CoalescedFrames), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("more than two slices and no more than the six that 100 ms allows (%d)"), Sliced.MostSlices), Sliced.MostSlices > 2 && Sliced.MostSlices <= 6);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a resim whose slices would cost a frame more than the resim folded into one frame runs in one frame"), [this]()
	{
		/** 16.6 ms frames: a slice may spend 8.3 ms and a step counts 1 ms. A slice's own work is 8 ms, 7.5 of it the head restore, so a slice of one step costs its frame 9 ms where the resim folded into one frame costs 0.5 ms and seven steps. */
		auto DearHeadRestore = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("8"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualHeadRestoreMs"), TEXT("7.5"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 1);
			CVars.SetString(TEXT("cadence.Resim.Coalescing.MaxStepMs"), TEXT("300"));
		};
		ConfigureCVars = [DearHeadRestore](FScopedCVars& CVars)
		{
			DearHeadRestore(CVars);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.OnlyWhenCheaper"), 0);
		};
		FRunResult Always;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 14, 30, 30, 150, Always))
		{
			return;
		}
		Finish();
		ConfigureCVars = [DearHeadRestore](FScopedCVars& CVars)
		{
			DearHeadRestore(CVars);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.OnlyWhenCheaper"), 1);
		};
		FRunResult Cheaper;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 14, 30, 30, 150, Cheaper))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|dear head restore|only when cheaper|%s; %llu refused|always|%s"), *Describe(Cheaper), static_cast<unsigned long long>(Cheaper.NotCheaper), *Describe(Always)));
		TestTrue(FString::Printf(TEXT("with the rule off the resims ran in slices (%s)"), *Describe(Always)), Always.ResimSpreads > 0 && Always.NotCheaper == 0);
		TestEqual(TEXT("with it on none did"), static_cast<int64>(Cheaper.ResimSpreads), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("the slices were refused for their cost (%llu)"), static_cast<unsigned long long>(Cheaper.NotCheaper)), Cheaper.NotCheaper > 0);
		TestTrue(TEXT("the one frame folded to fit"), Cheaper.CoalescedFrames > 0);
		TestTrue(FString::Printf(TEXT("into the steps its allowance pays past the rewind, seven at most (%d)"), Cheaper.MostStepsInSlice), Cheaper.MostStepsInSlice > 2 && Cheaper.MostStepsInSlice <= 7);
		TestEqual(TEXT("no resim was in flight over a frame"), Cheaper.TicksInFlight, 0);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Cheaper.FinalX, Cheaper.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Cheaper.FinalX, Cheaper.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("a resim whose slices cost a frame what the resim folded into one frame does runs in slices, which fold less"), [this]()
	{
		/** As the exact case, 0.1 ms of the slice's 0.3 ms being the head restore: a slice of eight steps costs 8.3 ms, the one frame 8.2 ms for the eight steps it would fold some 24 frames into. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.3"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualHeadRestoreMs"), TEXT("0.1"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.OnlyWhenCheaper"), 1);
		};
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 8, 30, 30, 150, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|same cost, less folding|%s"), *Describe(Sliced)));
		TestTrue(FString::Printf(TEXT("the resims ran as ResimSpreads (%s)"), *Describe(Sliced)), Sliced.ResimSpreads > 0);
		TestEqual(TEXT("none was refused for its cost"), static_cast<int64>(Sliced.NotCheaper + Sliced.NotCheaperFinishes), static_cast<int64>(0));
		TestEqual(TEXT("nothing folded"), static_cast<int64>(Sliced.CoalescedFrames), static_cast<int64>(0));
	});

	It(TEXT("on a fast client a resim its slices pay for stays exact, though its frames outnumber the captures a slice can end at"), [this]()
	{
		/** 2 to 5 ms frames: a slice may spend half a frame, a step counts 0.05 ms and the slice's own work 0.05 ms, so a slice pays for a few dozen steps and the slices that 100 ms allows hold a resim exact. Frames lie between two captures there; a slice that has to go on to one does so a frame at a time and folds none, there being no budget to stop the step after. The feeds are far enough apart for the misprediction timeout to correct in between, alike in both runs: the resims in one frame are what the ResimSpreads are compared with, not the truth. */
		auto Costly = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("0.05"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.05"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		};
		ConfigureCVars = Costly;
		bListenToReports = true;
		FRunResult Plain;
		if (!Run(FFrameTimes::EMode::VariableFast, /*bResimSpread*/ false, 10, 8, 30, 30, 150, Plain))
		{
			return;
		}
		const int32 PlainTimeouts = TimeoutCorrections;
		const double PlainError = LargestDifference(Plain.FinalX, Plain.FinalTruthX, CurrentTruthOffsetCm);
		Finish();
		ConfigureCVars = Costly;
		bListenToReports = true;
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::VariableFast, /*bResimSpread*/ true, 10, 8, 30, 30, 150, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|exact on a fast client|%s; %d timeout correction(s), %.3f cm off the truth|in one frame|%s; %d timeout correction(s), %.3f cm off the truth"),
			*Describe(Sliced), TimeoutCorrections, LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm), *Describe(Plain), PlainTimeouts, PlainError));
		TestEqual(TEXT("as many resims reached the head as in one frame"), static_cast<int64>(Sliced.Resims), static_cast<int64>(Plain.Resims));
		TestEqual(TEXT("and as many misprediction-timeout corrections were made"), TimeoutCorrections, PlainTimeouts);
		TestTrue(FString::Printf(TEXT("the resim ran as a ResimSpread over several slices (%s)"), *Describe(Sliced)), Sliced.ResimSpreads > 0 && Sliced.MostSlices > 1);
		TestEqual(TEXT("nothing folded: the slices allowed hold the resim exact"), static_cast<int64>(Sliced.CoalescedFrames), static_cast<int64>(0));
		const double Difference = LargestDifference(Sliced.FinalX, Plain.FinalX);
		TestTrue(FString::Printf(TEXT("the final state is the resim in one frame's (%.4f cm apart)"), Difference), Difference < 0.01);
	});

	It(TEXT("past the limit the slices fold: two frames allowed take two slices and coalesce"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("2"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("1"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.AccurateHeadFrames"), 1);
			CVars.SetString(TEXT("cadence.Resim.Coalescing.MaxStepMs"), TEXT("300"));
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), 2);
		};
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 14, 30, 30, 150, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|folds|%s"), *Describe(Sliced)));
		TestTrue(FString::Printf(TEXT("the resims ran as ResimSpreads (%s)"), *Describe(Sliced)), Sliced.ResimSpreads > 0);
		TestEqual(TEXT("no ResimSpread took more than the two frames allowed"), Sliced.MostSlices, 2);
		TestTrue(TEXT("frames were folded to fit"), Sliced.CoalescedFrames > 0);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("no coalesced step stands for more frames than cadence.Resim.Coalescing.MaxGroupFrames: a resim a little over its budget folds two frames a step, one far over folds the cap and runs the steps that leaves"), [this]()
	{
		/** A slice allowance of 8.3 ms and 2.5 ms a step, three steps a slice. Over six slices the resim's frames fold two to a step; over two they would fold four and more, which the cap of three does not let them. */
		auto Limits = [](FScopedCVars& CVars, int32 Slices, int32 MaxGroupFrames)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("2.5"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.MaxGroupFrames"), MaxGroupFrames);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), Slices);
			CVars.SetString(TEXT("cadence.Resim.ResimSpread.MaxMs"), TEXT("0"));
		};
		ConfigureCVars = [Limits](FScopedCVars& CVars) { Limits(CVars, 6, 3); };
		FRunResult Mild;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 40, 200, Mild))
		{
			return;
		}
		Finish();
		ConfigureCVars = [Limits](FScopedCVars& CVars) { Limits(CVars, 2, 0); };
		FRunResult Uncapped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 40, 200, Uncapped))
		{
			return;
		}
		Finish();
		ConfigureCVars = [Limits](FScopedCVars& CVars) { Limits(CVars, 2, 3); };
		FRunResult Capped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 40, 200, Capped))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|frame cap, six slices|largest group %d, cut at the cap %llu|%s"), Mild.LargestGroup, static_cast<unsigned long long>(Mild.CutAtFrameCap), *Describe(Mild)));
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|no frame cap, two slices|largest group %d, cut at the cap %llu|%s"), Uncapped.LargestGroup, static_cast<unsigned long long>(Uncapped.CutAtFrameCap), *Describe(Uncapped)));
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|frame cap, two slices|largest group %d, cut at the cap %llu|%s"), Capped.LargestGroup, static_cast<unsigned long long>(Capped.CutAtFrameCap), *Describe(Capped)));
		TestEqual(TEXT("a little over, the steps fold two frames"), Mild.LargestGroup, 2);
		TestEqual(TEXT("and the cap cuts nothing"), static_cast<int64>(Mild.CutAtFrameCap), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("far over and without a cap, a step folds more than three (%d)"), Uncapped.LargestGroup), Uncapped.LargestGroup > 3);
		TestEqual(TEXT("with the cap none folds more than three"), Capped.LargestGroup, 3);
		TestTrue(FString::Printf(TEXT("the cap cut groups (%llu)"), static_cast<unsigned long long>(Capped.CutAtFrameCap)), Capped.CutAtFrameCap > 0);
		TestTrue(FString::Printf(TEXT("and the resims ran the steps that left (%llu against %llu)"), static_cast<unsigned long long>(Capped.Steps), static_cast<unsigned long long>(Uncapped.Steps)), Capped.Steps > Uncapped.Steps);
		TestTrue(FString::Printf(TEXT("inside the two frames of their limit (%d)"), Capped.MostSlices), Capped.MostSlices <= 2);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Capped.FinalX, Capped.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Capped.FinalX, Capped.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("the frame clamp limits a fast client to three frames where the time limit alone gives it more"), [this]()
	{
		auto Costly = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		};
		ConfigureCVars = Costly;
		FRunResult ByTime;
		if (!Run(FFrameTimes::EMode::VariableFast, /*bResimSpread*/ true, 10, 20, 60, 60, 240, ByTime))
		{
			return;
		}
		Finish();
		ConfigureCVars = [Costly](FScopedCVars& CVars)
		{
			Costly(CVars);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), 3);
		};
		FRunResult Clamped;
		if (!Run(FFrameTimes::EMode::VariableFast, /*bResimSpread*/ true, 10, 20, 60, 60, 240, Clamped))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|time limit|%s"), *Describe(ByTime)));
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|frame clamp|%s"), *Describe(Clamped)));
		TestTrue(FString::Printf(TEXT("by time a ResimSpread takes more than three frames (%d)"), ByTime.MostSlices), ByTime.MostSlices > 3);
		TestTrue(FString::Printf(TEXT("with the clamp none takes more than three (%d)"), Clamped.MostSlices), Clamped.MostSlices > 1 && Clamped.MostSlices <= 3);
		TestTrue(TEXT("the clamp pays with folded frames"), Clamped.CoalescedFrames > ByTime.CoalescedFrames);
	});

	It(TEXT("a slice ends before the step its allowance cannot pay: three steps to a slice under a limit of eight frames"), [this]()
	{
		/** 16.6 ms frames: a slice may spend 8.3 ms and a step counts 2.5 ms, so a slice pays for three steps of a resim of some 16 frames. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("2.5"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), 8);
			CVars.SetString(TEXT("cadence.Resim.ResimSpread.MaxMs"), TEXT("0"));
		};
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 40, 200, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|three steps a slice|%s"), *Describe(Sliced)));
		TestTrue(FString::Printf(TEXT("the resims ran as ResimSpreads (%s)"), *Describe(Sliced)), Sliced.ResimSpreads > 0);
		TestEqual(TEXT("the fullest slice ran the three steps its allowance pays and no more"), Sliced.MostStepsInSlice, 3);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("the last slice runs through its allowance, so the ResimSpread ends inside its limit with the correction at the head"), [this]()
	{
		/** A slice allowance of 8.3 ms pays three steps of 2.5 ms, two frames are allowed and nothing folds: the last slice's steps do not fit its allowance. It runs them all the same. */
		TruthStepCm = 100.0;
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("2.5"));
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), 2);
			CVars.SetString(TEXT("cadence.Resim.ResimSpread.MaxMs"), TEXT("0"));
		};
		FRunResult Capped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 80, Capped))
		{
			return;
		}
		const double FinalError = LargestDifference(Capped.FinalX, Capped.FinalTruthX, CurrentTruthOffsetCm);
		/** The last slice runs in the tick after the last one that ended with the ResimSpread in flight. */
		const int32 LastSliceTick = Capped.InFlightPerTick.FindLast(true) + 1;
		const int32 LastSliceSteps = Capped.StepsPerTick.IsValidIndex(LastSliceTick) ? Capped.StepsPerTick[LastSliceTick] : 0;
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|last slice through its allowance|%s; %.3f cm off"), *Describe(Capped), FinalError));
		TestEqual(TEXT("one ResimSpread"), static_cast<int64>(Capped.ResimSpreads), static_cast<int64>(1));
		TestEqual(TEXT("it took the two frames of its limit and no more"), Capped.MostSlices, 2);
		TestTrue(FString::Printf(TEXT("its last slice ran more steps than the three its allowance pays (%d)"), LastSliceSteps), LastSliceSteps > 3);
		TestTrue(FString::Printf(TEXT("the correction is at the head, nothing of it lost (%.3f cm off)"), FinalError), FinalError < 0.05);
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableFast })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));
		It(*(TEXT("a slice allowance that pays for one step does not stall a ResimSpread: every correction reaches the head inside its limit") + Suffix), [this, Mode]()
		{
			/** A slice may spend 8.3 ms of a 16.6 ms frame, or 2 to 2.5 ms of a fast client's, and a step counts 5 ms there and 1.5 ms here: one step fits a slice. A slice that kept one frame, as many as the head moves, would hold a resim for seconds; each slice folds its share of the frames into its step, and a tick that gains nothing is followed by the last slice. */
			const TCHAR* StepMs = (Mode == FFrameTimes::EMode::VariableFast) ? TEXT("1.5") : TEXT("5");
			TruthStepCm = 100.0;
			ConfigureCVars = [StepMs](FScopedCVars& CVars)
			{
				CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), StepMs);
				CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			};
			FRunResult Saturated;
			if (!Run(Mode, /*bResimSpread*/ true, 10, 12, 30, 8, 150, Saturated))
			{
				return;
			}
			const double FinalError = LargestDifference(Saturated.FinalX, Saturated.FinalTruthX, CurrentTruthOffsetCm);
			AddInfo(FString::Printf(TEXT("RESIMSPREAD|one step fits a slice|%s; %.3f cm off at the end"), *Describe(Saturated), FinalError));
			/** Fifteen corrections were fed; one that lands while a ResimSpread is in flight joins it. */
			TestTrue(FString::Printf(TEXT("the corrections kept reaching the head (%llu resims)"), static_cast<unsigned long long>(Saturated.Resims)), Saturated.Resims >= 8);
			TestEqual(TEXT("each as a ResimSpread"), static_cast<int64>(Saturated.ResimSpreads), static_cast<int64>(Saturated.Resims));
			/** A slice a landed state cuts to one frame gains nothing on the head, and the slice after it is the last: the exception, where the resims in one frame would be the rule. */
			TestTrue(FString::Printf(TEXT("the resims were shared out over their slices: few ended for a tick that gained nothing (%llu of %llu)"), static_cast<unsigned long long>(Saturated.NoGainFinishes), static_cast<unsigned long long>(Saturated.Resims)), Saturated.NoGainFinishes * 3 <= Saturated.Resims);
			TestTrue(FString::Printf(TEXT("the longest was in flight for several frames (%d)"), Saturated.MostFramesInFlight), Saturated.MostFramesInFlight >= 3);
			TestEqual(TEXT("no ResimSpread was dropped"), static_cast<int64>(Saturated.Aborted), static_cast<int64>(0));
			TestTrue(FString::Printf(TEXT("the last correction is at the head (%.3f cm off, a feed's step being %.0f cm)"), FinalError, TruthStepCm), FinalError < 0.2 * TruthStepCm);
		});
	}

	It(TEXT("forced slices whose allowance pays for no step still resimulate to the head"), [this]()
	{
		/** 16.6 ms frames: a slice may spend 8.3 ms and a step counts 20, so no step is paid for, and every forced slice runs its steps all the same. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("20"));
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 3);
		};
		FRunResult NoBudget;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 60, NoBudget))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|forced, nothing paid for|%s"), *Describe(NoBudget)));
		TestEqual(TEXT("one ResimSpread ran"), static_cast<int64>(NoBudget.ResimSpreads), static_cast<int64>(1));
		TestEqual(TEXT("in its three slices"), NoBudget.MostSlices, 3);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(NoBudget.FinalX, NoBudget.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(NoBudget.FinalX, NoBudget.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("turning ResimSpread off in flight drops it, and the correction still reaches the head"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };
		/** The feed lands after tick 30, the first slice runs in tick 31: the switch goes off before tick 33, with two slices run. */
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 33)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), 0);
			}
		};
		FRunResult Dropped;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bResimSpread*/ true, 10, 12, 30, 0, 60, Dropped))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|dropped|%s"), *Describe(Dropped)));
		TestEqual(TEXT("the ResimSpread was dropped"), static_cast<int64>(Dropped.Aborted), static_cast<int64>(1));
		TestEqual(TEXT("its correction ran as a resim in one frame, not skipped"), static_cast<int64>(Dropped.Resims), static_cast<int64>(1));
		TestEqual(TEXT("nothing was skipped against the half-corrected history"), static_cast<int64>(Dropped.Skipped), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Dropped.FinalX, Dropped.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Dropped.FinalX, Dropped.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a state that lands past the resume slot during a ResimSpread joins it and is restored by the slice that gets there"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };
		/** After the first slice (tick 31) the server's truth of two ticks back lands, a step further on: a newer frame than the resume slot. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				FeedTruth(2);
			}
		};
		FRunResult Landed;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 44, Landed))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|landing ahead|%s"), *Describe(Landed)));
		FString Series;
		for (int32 Tick = 29; Tick < 42 && Tick < Landed.ErrorPerTick.Num(); ++Tick)
		{
			Series += FString::Printf(TEXT(" %d:%.2f%s"), Tick, Landed.ErrorPerTick[Tick], Landed.InFlightPerTick[Tick] ? TEXT("*") : TEXT(""));
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|landing ahead, cm from the truth per tick (* in flight)|%s"), *Series));
		TestTrue(FString::Printf(TEXT("the state joined the ResimSpread (%s)"), *Describe(Landed)), Landed.Absorbed >= 1);
		TestEqual(TEXT("nothing was left for a later judge"), static_cast<int64>(Landed.Held), static_cast<int64>(0));
		TestEqual(TEXT("one resim served both states"), static_cast<int64>(Landed.Resims), static_cast<int64>(1));
		TestEqual(TEXT("the ResimSpread in flight finished and was not started over"), static_cast<int64>(Landed.Aborted), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("the final state is the server's newest truth (%.4f cm off)"), LargestDifference(Landed.FinalX, Landed.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Landed.FinalX, Landed.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a state that lands behind the resume slot during a ResimSpread waits, and is served by a resim of its own afterwards"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };
		/** After the first slice (tick 31) the server's truth of ten ticks back lands, a step further on: three frames past the rewind slot and behind the seven the slice resimulated. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				FeedTruth(10);
			}
		};
		FRunResult Landed;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 44, Landed))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|landing behind|%s"), *Describe(Landed)));
		FString Series;
		for (int32 Tick = 29; Tick < 42 && Tick < Landed.ErrorPerTick.Num(); ++Tick)
		{
			Series += FString::Printf(TEXT(" %d:%.2f%s"), Tick, Landed.ErrorPerTick[Tick], Landed.InFlightPerTick[Tick] ? TEXT("*") : TEXT(""));
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|landing behind, cm from the truth per tick (* in flight)|%s"), *Series));
		TestTrue(FString::Printf(TEXT("the state was left on the queue (%s)"), *Describe(Landed)), Landed.Held >= 1);
		TestEqual(TEXT("it did not join the ResimSpread"), static_cast<int64>(Landed.Absorbed), static_cast<int64>(0));
		TestEqual(TEXT("the ResimSpread in flight finished and was not started over"), static_cast<int64>(Landed.Aborted), static_cast<int64>(0));
		TestEqual(TEXT("a second resim served the state that waited"), static_cast<int64>(Landed.Resims), static_cast<int64>(2));
		TestTrue(FString::Printf(TEXT("the final state is the server's newest truth (%.4f cm off)"), LargestDifference(Landed.FinalX, Landed.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Landed.FinalX, Landed.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a state left behind a ResimSpread is served from its object's newest state, not from the slot it waited at"), [this]()
	{
		/** Where the second resim rewinds to, in frames past the first one's rewind slot; INDEX_NONE without two resim reports. */
		auto SecondRewindOffset = [this]() -> int64
		{
			return (ResimReports.Num() == 2) ? static_cast<int64>(ResimReports[1].RewindFrame) - static_cast<int64>(ResimReports[0].RewindFrame) : static_cast<int64>(INDEX_NONE);
		};
		auto FourSlices = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };

		/** The control: one truth lands behind the resume slot after the first slice and waits; the resim that serves it starts at the slot it landed in. */
		bListenToReports = true;
		ConfigureCVars = FourSlices;
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				FeedTruth(10);
			}
		};
		FRunResult Alone;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 44, Alone))
		{
			return;
		}
		const int64 WaitedAtOffset = SecondRewindOffset();
		Finish();

		/** The same, and a truth four ticks newer lands as the last slice reaches the head: it joins the one that waited on the queue. */
		bListenToReports = true;
		ConfigureCVars = FourSlices;
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				FeedTruth(10);
			}
			else if (Tick == 34)
			{
				FeedTruth(9);
			}
		};
		FRunResult Waited;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 44, Waited))
		{
			return;
		}
		const int64 ServedFromOffset = SecondRewindOffset();
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|served from the newest state|%s; waited %lld frame(s) past the first rewind slot, served from %lld"), *Describe(Waited), static_cast<long long>(WaitedAtOffset), static_cast<long long>(ServedFromOffset)));
		TestTrue(TEXT("the first of the two states was left on the queue"), Waited.Held >= 1);
		TestTrue(TEXT("both runs served what waited with a second resim"), WaitedAtOffset != INDEX_NONE && ServedFromOffset != INDEX_NONE);
		TestEqual(TEXT("the second resim started at the newest state's slot, four frames past the slot the older state waited at"), ServedFromOffset, WaitedAtOffset + 4);
		TestTrue(FString::Printf(TEXT("the final state is the server's newest truth (%.4f cm off)"), LargestDifference(Waited.FinalX, Waited.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Waited.FinalX, Waited.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a diverging state every frame keeps ResimSpreads running back to back, each inside its limit, with nothing aged out"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 3); };
		FRunResult Steady;
		if (!Run(FFrameTimes::EMode::VariableIndependent, /*bResimSpread*/ true, 10, 10, 30, 1, 300, Steady))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|every frame|%s"), *Describe(Steady)));
		TestTrue(FString::Printf(TEXT("many ResimSpreads completed (%s)"), *Describe(Steady)), Steady.ResimSpreads > 50);
		TestEqual(TEXT("none took more than its three slices"), Steady.MostSlices, 3);
		TestEqual(TEXT("none was dropped"), static_cast<int64>(Steady.Aborted), static_cast<int64>(0));
		TestEqual(TEXT("no correction aged out of the history"), static_cast<int64>(Steady.AgedOut), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("the resims stayed shallow: the deepest is %d frames"), Steady.DeepestResim), Steady.DeepestResim < 40);
	});

	It(TEXT("under ResimSpread a resim waits for no budget and no guard"), [this]()
	{
		/** A resim that overruns badly: with ResimSpread off the guard holds back the next ones; with it on nothing does. */
		auto Overrun = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Debug.ResimSleepMs"), 3);
			CVars.SetInt(TEXT("cadence.Resim.GuardFromPerformanceCollapse"), 1);
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("0"));
		};
		ConfigureCVars = Overrun;
		FRunResult Off;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ false, 4, 8, 30, 3, 90, Off))
		{
			return;
		}
		Finish();
		ConfigureCVars = [Overrun](FScopedCVars& CVars)
		{
			Overrun(CVars);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 2);
		};
		FRunResult On;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 4, 8, 30, 3, 90, On))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|guard off|%s waits=%llu"), *Describe(Off), static_cast<unsigned long long>(Off.BudgetWaits)));
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|guard on|%s waits=%llu"), *Describe(On), static_cast<unsigned long long>(On.BudgetWaits)));
		TestTrue(TEXT("with ResimSpread off the guard held resims back"), Off.BudgetWaits > 0);
		TestTrue(TEXT("with it on resims ran as ResimSpreads"), On.ResimSpreads > 0);
		TestEqual(TEXT("with it on no resim waited"), static_cast<int64>(On.BudgetWaits), static_cast<int64>(0));
	});

	It(TEXT("a ResimSpread is reported once, by the slice that reaches the head, with its slices and what they cost"), [this]()
	{
		bListenToReports = true;
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 3); };
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 44, Sliced))
		{
			return;
		}
		if (!TestEqual(TEXT("one resim report for the ResimSpread"), ResimReports.Num(), 1))
		{
			return;
		}
		const FCadenceResimReport& Report = ResimReports[0];
		TestEqual(TEXT("its slices"), Report.Slices, 3);
		TestEqual(TEXT("the frames it took"), Report.ResimSpreadFrames, 3);
		TestEqual(TEXT("the frames it resimulated in all"), Report.ResimulatedFrames, Sliced.DeepestResim);
		TestTrue(FString::Printf(TEXT("its cost is its slices' sum, the costliest no more than that (%.3f ms of %.3f ms)"), Report.MaxSliceCpuSeconds * 1000.0, Report.CpuSeconds * 1000.0), Report.MaxSliceCpuSeconds > 0.0 && Report.MaxSliceCpuSeconds <= Report.CpuSeconds);
		TestTrue(FString::Printf(TEXT("the correction it reports is the feed's step (%.3f cm)"), Report.MaxHeadCorrectionCm), FMath::IsNearlyEqual(Report.MaxHeadCorrectionCm, TruthStepCm, 0.01));
	});

	It(TEXT("a head held on its prediction by a long ResimSpread is not taken for a change the server never confirmed"), [this]()
	{
		bListenToReports = true;
		/** The deep correction of tick 55 is forced into slices of two frames, so its ResimSpread gains one frame on the head per tick and is in flight for some forty ticks. */
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 50)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 60);
			}
		};
		/** The sources are heard from twice, as the misprediction timeout needs before it dates a silence: a first state from thirty ticks back, served in one frame, then the deep one. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 35)
			{
				FeedTruth(30);
			}
		};
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 40, 55, 0, 110, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|long flight|%s; in flight for %d tick(s); %d timeout correction(s) in all"), *Describe(Sliced), Sliced.TicksInFlight, TimeoutCorrections));
		TestTrue(FString::Printf(TEXT("the ResimSpread was in flight long enough for the silence to be dated (%d ticks)"), Sliced.TicksInFlight), Sliced.TicksInFlight >= 30);
		TestEqual(TEXT("the ResimSpread in flight finished and was not started over"), static_cast<int64>(Sliced.Aborted), static_cast<int64>(0));
		/** The tick the flight ended on: no timeout correction came before it, and the head stands on the server's truth there, before the timeout judges the silence that followed. */
		int32 EndTick = INDEX_NONE;
		for (int32 Tick = 56; Tick < Sliced.InFlightPerTick.Num(); ++Tick)
		{
			if (Sliced.InFlightPerTick[Tick - 1] && !Sliced.InFlightPerTick[Tick])
			{
				EndTick = Tick;
				break;
			}
		}
		if (TestTrue(TEXT("the ResimSpread reached the head within the run"), EndTick != INDEX_NONE))
		{
			TestEqual(FString::Printf(TEXT("no misprediction-timeout correction while it was in flight, from tick 56 to tick %d"), EndTick), Sliced.TimeoutCorrectionsPerTick[EndTick] - Sliced.TimeoutCorrectionsPerTick[55], 0);
			TestTrue(FString::Printf(TEXT("the head stands on the server's truth when the last slice reaches it (%.4f cm off at tick %d)"), Sliced.ErrorPerTick[EndTick], EndTick), Sliced.ErrorPerTick[EndTick] < 0.01);
		}
	});

	It(TEXT("a ResimSpread dropped after a long flight leaves its head to the resim that serves its corrections, not to the misprediction timeout"), [this]()
	{
		bListenToReports = true;
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 50)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 60);
			}
			/** Dropped forty ticks into its flight: its corrections go back on the queue and the head still stands on the old prediction. */
			if (Tick == 95)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), 0);
			}
		};
		/** Heard from twice, as in the case above, so the misprediction timeout dates the silence the flight ran through. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 35)
			{
				FeedTruth(30);
			}
		};
		FRunResult Dropped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 40, 55, 0, 98, Dropped))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|dropped after a long flight|%s; %d timeout correction(s) in all"), *Describe(Dropped), TimeoutCorrections));
		TestEqual(TEXT("the ResimSpread in flight was dropped"), static_cast<int64>(Dropped.Aborted), static_cast<int64>(1));
		TestTrue(TEXT("it was in flight until the tick that dropped it"), Dropped.InFlightPerTick[94] && !Dropped.InFlightPerTick[95]);
		TestEqual(TEXT("no misprediction-timeout correction from the feed to the tick after the drop, which serves the corrections"), Dropped.TimeoutCorrectionsPerTick[96] - Dropped.TimeoutCorrectionsPerTick[55], 0);
		TestTrue(FString::Printf(TEXT("the head stands on the server's truth once they are served (%.4f cm off at tick 96)"), Dropped.ErrorPerTick[96]), Dropped.ErrorPerTick[96] < 0.01);
	});

	It(TEXT("a ResimSpread whose resume slot restores none of the objects still tracked is dropped, and a correction of those objects is served by a resim of its own afterwards"), [this]()
	{
		BeforeTick = [this](int32 Tick)
		{
			/** The deep correction of tick 55 runs in slices of two frames for some forty ticks. */
			if (Tick == 50)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 60);
			}
			/** No slices are forced once it is gone: the late set's correction runs as any resim does. */
			if (Tick == 67)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 0);
			}
		};
		AfterTick = [this](int32 Tick)
		{
			/** The sets the ResimSpread began with go away and a second set comes to life: it holds no slot at the resume slot, so the rewind there restores nothing. */
			if (Tick == 65)
			{
				Sources.Destroy();
				Reference.Destroy();
				Late.Create(Fixture.ClientContext.World, 4, 30.0);
				LateReference.Create(Fixture.ClientContext.World, 4, 30.0);
			}
			/** A correction of the late set lands at a slot it holds, well after the drop. */
			if (Tick == 85)
			{
				LateOffsetCm = 25.0;
				LateFed = Late.FeedServerStateFrom(LateReference, StampAgo(2), LateOffsetCm, /*bAtSlotInstant*/ true);
			}
		};
		AddExpectedMessage(TEXT("the rewind to its resume slot restored no tracked object"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, false);
		FRunResult Dropped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 40, 55, 0, 110, Dropped))
		{
			return;
		}
		TArray<double> LateX;
		TArray<double> LateTruthX;
		Late.ReadLocations(LateX);
		LateReference.ReadLocations(LateTruthX);
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|rewind restores nothing|%s; the late set is %.4f cm off"), *Describe(Dropped), LargestDifference(LateX, LateTruthX, LateOffsetCm)));
		TestTrue(TEXT("the ResimSpread was in flight until the tick after its sets went away"), Dropped.InFlightPerTick[65] && !Dropped.InFlightPerTick[66]);
		TestEqual(TEXT("it was dropped when its rewind restored nothing"), static_cast<int64>(Dropped.Aborted), static_cast<int64>(1));
		TestEqual(TEXT("the cache took a state for each object of the late set"), LateFed, 4);
		TestTrue(FString::Printf(TEXT("the late set ends on its server's truth (%.4f cm off)"), LargestDifference(LateX, LateTruthX, LateOffsetCm)), LateX.Num() == 4 && LargestDifference(LateX, LateTruthX, LateOffsetCm) < 0.01);
	});

	It(TEXT("a source the live frame's capture does not hold ends a ResimSpread in that frame: its slice runs to the head, as a resim does with ResimSpread off"), [this]()
	{
		/** Four forced slices. The truth set, on which no state lands, cannot be read while the frame of the second slice is captured. A resimulated frame moves every source, and a slice that ended short of the head could not put that set back on the frame's state: so the second slice is the last. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				Reference.SetUnreadable(true);
			}
			if (Tick == 32)
			{
				Reference.SetUnreadable(false);
			}
		};
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 60, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|live capture misses a source in flight|%s"), *Describe(Sliced)));
		TestTrue(TEXT("the first slice ended short of the head and the second reached it"), Sliced.InFlightPerTick[31] && !Sliced.InFlightPerTick[32]);
		TestTrue(FString::Printf(TEXT("it reached the head as the one resim it is (%s)"), *Describe(Sliced)), Sliced.ResimSpreads == 1 && Sliced.Resims == 1 && Sliced.Aborted == 0);
		if (TestEqual(TEXT("one resim was sampled"), Sliced.FramesPerResim.Num(), 1))
		{
			TestEqual(TEXT("in two frames of the four allowed"), Sliced.FramesPerResim[0], 2);
			TestEqual(TEXT("four frames were allowed"), Sliced.AllowedPerResim[0], 4);
			TestTrue(TEXT("the last slice was the last for the capture that did not hold every source"), Sliced.FinishPerResim[0] == ECadenceResimSpreadFinish::HeadNotRestorable);
		}
		TestTrue(FString::Printf(TEXT("the truth set stands where the forward frames left it and the corrected set on it (%.4f cm off at tick 32)"), Sliced.ErrorPerTick[32]), Sliced.ErrorPerTick[32] < 0.01);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a resim that starts while the live frame's capture does not hold every source runs in one frame"), [this]()
	{
		/** Four slices would be forced, but the truth set cannot be read while the frame the resim starts in is captured: no slice of it could end short of the head, so it runs through as with ResimSpread off. */
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				Reference.SetUnreadable(true);
			}
		};
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				Reference.SetUnreadable(false);
			}
		};
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };
		FRunResult OneFrame;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 60, OneFrame))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|live capture misses a source at the start|%s"), *Describe(OneFrame)));
		TestTrue(FString::Printf(TEXT("the correction reached the head in one frame, not as a ResimSpread (%s)"), *Describe(OneFrame)), OneFrame.Resims == 1 && OneFrame.ResimSpreads == 0 && !OneFrame.InFlightPerTick[31]);
		TestTrue(FString::Printf(TEXT("the head stands on the server's truth in the frame the resim ran (%.4f cm off at tick 31)"), OneFrame.ErrorPerTick[31]), OneFrame.ErrorPerTick[31] < 0.01);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(OneFrame.FinalX, OneFrame.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(OneFrame.FinalX, OneFrame.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a slice whose rewind a source refuses runs to the head, and the correction of that source goes back on the queue for a resim of its own"), [this]()
	{
		/** Four forced slices. For the second the corrected set refuses a restore while the truth set takes one. A source that refuses a restore could not be put back by a slice that ended short of the head, so that slice is the last; and the corrections of the set, which no slice restored from there, go back on the queue, where the resim after the ResimSpread, never skipped, serves them once the set takes a state again. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				Sources.SetRefusesRestore(true);
			}
			if (Tick == 32)
			{
				Sources.SetRefusesRestore(false);
			}
		};
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4); };
		FRunResult Sliced;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 60, Sliced))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|rewind refused by a source|%s; cm from the truth per tick (* in flight)|%s"), *Describe(Sliced), *ErrorSeries(Sliced, 29, 42)));
		TestEqual(TEXT("the ResimSpread was not dropped"), static_cast<int64>(Sliced.Aborted), static_cast<int64>(0));
		if (TestTrue(TEXT("two resims reached the head: the ResimSpread, and the one that served the corrections it put back"), Sliced.Resims == 2 && Sliced.FramesPerResim.Num() == 2))
		{
			TestEqual(TEXT("the ResimSpread ended in its second frame of the four allowed"), Sliced.FramesPerResim[0], 2);
			TestEqual(TEXT("four frames were allowed"), Sliced.AllowedPerResim[0], 4);
			TestTrue(TEXT("its second slice was the last because the head could not have been put back"), Sliced.FinishPerResim[0] == ECadenceResimSpreadFinish::HeadNotRestorable);
		}
		TestTrue(FString::Printf(TEXT("the corrections it could not serve went back on the queue (%llu)"), static_cast<unsigned long long>(Sliced.Held)), Sliced.Held >= 10);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Sliced.FinalX, Sliced.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	/** A set that comes to life after tick CreateTick holds no slot at the frames a resim then rewinds to, so no rewind restores it, while every resimulated frame still runs its handler. Read after every tick from its first: a resim that left it where those frames moved it shows as a tick that moved it more than the others. */
	struct FLateSetCase
	{
		const TCHAR* Name;
		int32 CreateTick;
		int32 ForceSlices;
		bool bCostlySteps;
	};
	for (const FLateSetCase& Case : {
		FLateSetCase{ TEXT("a source tracked since a ResimSpread began is moved by none of its slices, the last one planned included"), 32, 6, false },
		FLateSetCase{ TEXT("a source tracked since a ResimSpread began is not moved by a slice that reaches the head before the last one planned"), 31, 0, true },
		FLateSetCase{ TEXT("under ResimSpread a resim in one frame moves no source tracked since the frame it rewinds to"), 27, 0, false } })
	{
		It(Case.Name, [this, Case]()
		{
			const TSharedRef<TArray<double>> LateXPerTick = MakeShared<TArray<double>>();
			AfterTick = [this, LateXPerTick, Case](int32 Tick)
			{
				if (Tick == Case.CreateTick)
				{
					Late.Create(Fixture.ClientContext.World, 4, 30.0);
				}
				if (Tick >= Case.CreateTick)
				{
					TArray<double> X;
					Late.ReadLocations(X);
					LateXPerTick->Add(X.Num() > 0 ? X[0] : 0.0);
				}
			};
			ConfigureCVars = [Case](FScopedCVars& CVars)
			{
				CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), Case.ForceSlices);
				if (Case.bCostlySteps)
				{
					/** A slice pays for eight steps, so the resim takes three of the six slices 100 ms allows: the third reaches the head with slices left. */
					CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
					CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.3"));
				}
			};
			FRunResult Sliced;
			if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 50, Sliced))
			{
				return;
			}
			AddInfo(FString::Printf(TEXT("RESIMSPREAD|source tracked since the rewind frame|%s"), *Describe(Sliced)));
			if (!TestTrue(FString::Printf(TEXT("one resim reached the head (%s)"), *Describe(Sliced)), Sliced.Resims == 1 && Sliced.FinishPerResim.Num() == 1))
			{
				return;
			}
			if (Case.ForceSlices > 1)
			{
				TestTrue(FString::Printf(TEXT("as a ResimSpread whose last slice was the last one planned (%d slices)"), Sliced.MostSlices), Sliced.ResimSpreads == 1 && Sliced.MostSlices == Case.ForceSlices && Sliced.FinishPerResim[0] == ECadenceResimSpreadFinish::LimitReached);
			}
			else if (Case.bCostlySteps)
			{
				TestTrue(FString::Printf(TEXT("as a ResimSpread that reached the head with slices left (%d slices of %d allowed)"), Sliced.MostSlices, Sliced.AllowedPerResim[0]), Sliced.ResimSpreads == 1 && Sliced.MostSlices > 1 && Sliced.FinishPerResim[0] == ECadenceResimSpreadFinish::Planned && Sliced.FramesPerResim[0] < Sliced.AllowedPerResim[0]);
			}
			else
			{
				TestEqual(TEXT("in one frame, not as a ResimSpread"), static_cast<int64>(Sliced.ResimSpreads), static_cast<int64>(0));
			}
			const TArray<double>& X = LateXPerTick.Get();
			if (TestTrue(TEXT("the set was read every tick from its first"), X.Num() >= 16))
			{
				double SmallestMove = TNumericLimits<double>::Max();
				double LargestMove = 0.0;
				for (int32 Index = 1; Index < X.Num(); ++Index)
				{
					SmallestMove = FMath::Min(SmallestMove, X[Index] - X[Index - 1]);
					LargestMove = FMath::Max(LargestMove, X[Index] - X[Index - 1]);
				}
				TestTrue(FString::Printf(TEXT("the set moves on its own every tick (%.4f cm at the least)"), SmallestMove), SmallestMove > 0.01);
				TestTrue(FString::Printf(TEXT("no tick moved it more than a frame's worth (%.4f cm at the most, %.4f cm at the least)"), LargestMove, SmallestMove), LargestMove < SmallestMove + 0.001);
			}
		});
	}

	It(TEXT("a world torn down with a ResimSpread in flight leaves nothing behind"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 6); };
		FRunResult InFlight;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 33, InFlight))
		{
			return;
		}
		/** The teardown follows in AfterEach, with the ResimSpread's targets and resume slot still held. */
		TestTrue(TEXT("the run ended with the ResimSpread in flight"), InFlight.InFlightPerTick.Num() > 0 && InFlight.InFlightPerTick.Last());
	});

	It(TEXT("turning the game-thread resim off in flight drops the ResimSpread with the queue, and resims run again once it is back on"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars) { CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 6); };
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 33)
			{
				Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
			}
			else if (Tick == 36)
			{
				Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 1);
			}
		};
		/** A second truth lands once the resim is back on. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 40)
			{
				FeedTruth(12);
			}
		};
		FRunResult Toggled;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 56, Toggled))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|resim off and on|%s"), *Describe(Toggled)));
		TestFalse(TEXT("nothing was in flight once the resim was off"), Toggled.InFlightPerTick[34]);
		TestEqual(TEXT("the second truth was served by a ResimSpread of its own"), static_cast<int64>(Toggled.ResimSpreads), static_cast<int64>(1));
		TestTrue(FString::Printf(TEXT("the head ends on the server's newest truth (%.4f cm off)"), LargestDifference(Toggled.FinalX, Toggled.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Toggled.FinalX, Toggled.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("a ResimSpread dropped in flight leaves its corrections to a resim that is never skipped, though the history behind it already agrees with the server"), [this]()
	{
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 4);
			/** The skip judge on: a state within a centimetre of the history it is compared with is not resimulated. */
			CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("1"));
		};
		/** Two of the four slices have run when ResimSpread is turned off: the history behind the resume slot is corrected and the head is not. */
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 33)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), 0);
			}
		};
		/** After the first slice the same truth lands again three frames on, behind the resume slot: it agrees with the history the slice corrected, so a judge that compared the two would skip. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 31)
			{
				TruthStepCm = 0.0;
				FeedTruth(10);
			}
		};
		FRunResult Dropped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 0, 44, Dropped))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|dropped in flight|%s"), *Describe(Dropped)));
		TestEqual(TEXT("the ResimSpread in flight was dropped"), static_cast<int64>(Dropped.Aborted), static_cast<int64>(1));
		TestTrue(TEXT("the state that landed behind it had been left on the queue"), Dropped.Held >= 1);
		TestTrue(FString::Printf(TEXT("a resim in one frame served the corrections afterwards (%s)"), *Describe(Dropped)), Dropped.Resims >= 1 && Dropped.ResimSpreads == 0);
		TestTrue(FString::Printf(TEXT("the head ends on the server's truth (%.4f cm off)"), LargestDifference(Dropped.FinalX, Dropped.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Dropped.FinalX, Dropped.FinalTruthX, CurrentTruthOffsetCm) < 0.01);
	});

	It(TEXT("the slow-client relaxation judges the game thread's own forward time: slices that cost real time do not engage it, a slow forward frame does"), [this]()
	{
		/** The clock is judged here, as on a real client, at the 30 ms default; the fixture's worlds judge the frame delta. */
		auto JudgeTheClock = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Debug.SlowFrameFromDelta"), 0);
			CVars.SetString(TEXT("cadence.Perf.SlowFrameMs"), TEXT("30"));
			CVars.SetString(TEXT("cadence.Perf.SlowFrameSeconds"), TEXT("0.5"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("0"));
		};
		/** Every resimulated step sleeps 6 ms: slices of some eight steps cost about 50 ms a frame, all of it resim. */
		ConfigureCVars = [JudgeTheClock](FScopedCVars& CVars)
		{
			JudgeTheClock(CVars);
			CVars.SetInt(TEXT("cadence.Debug.ResimSleepMs"), 6);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 3);
		};
		FRunResult CostlySlices;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 4, 12, 30, 3, 60, CostlySlices))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|costly slices|%s; slow mode %d"), *Describe(CostlySlices), bSawSlowMode ? 1 : 0));
		TestTrue(TEXT("the ResimSpreads ran"), CostlySlices.ResimSpreads > 0);
		TestFalse(TEXT("costly slices did not engage the relaxation"), bSawSlowMode);
		Finish();
		/** No resim at all, and a forward frame that takes 40 ms of the game thread's time. */
		ConfigureCVars = JudgeTheClock;
		ForwardSleepSeconds = 0.040f;
		FRunResult SlowForward;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 4, 12, 1000, 0, 30, SlowForward))
		{
			return;
		}
		TestTrue(TEXT("a slow forward frame engaged the relaxation"), bSawSlowMode);
	});

	It(TEXT("a long frame delta alone no longer engages the slow-client relaxation where the clock is judged, and still does on the frame delta"), [this]()
	{
		/** 120 ms frames that take no real time: slow by their delta, not by the game thread's clock. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetInt(TEXT("cadence.Debug.SlowFrameFromDelta"), 0);
			CVars.SetString(TEXT("cadence.Perf.SlowFrameMs"), TEXT("30"));
		};
		FRunResult ByClock;
		if (!Run(FFrameTimes::EMode::ConstantSlow, /*bResimSpread*/ false, 4, 6, 1000, 0, 40, ByClock))
		{
			return;
		}
		TestFalse(TEXT("judged by the clock, the long deltas are not slow frames"), bSawSlowMode);
		Finish();
		FRunResult ByDelta;
		if (!Run(FFrameTimes::EMode::ConstantSlow, /*bResimSpread*/ false, 4, 6, 1000, 0, 40, ByDelta))
		{
			return;
		}
		TestTrue(TEXT("judged by the frame delta, as the fixture's worlds are, they are"), bSawSlowMode);
	});

	It(TEXT("a resim allowed one slice never ends short of the head: it runs as with ResimSpread off"), [this]()
	{
		/** One frame allowed, and a slice allowance of 8.3 ms that pays three of the resim's steps at 2.5 ms each: the one slice runs them all. */
		FRunResult Off;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ false, 10, 12, 30, 20, 120, Off))
		{
			return;
		}
		Finish();
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("2.5"));
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), 1);
			CVars.SetString(TEXT("cadence.Resim.ResimSpread.MaxMs"), TEXT("0"));
		};
		FRunResult On;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 12, 30, 20, 120, On))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|one slice, off|%s"), *Describe(Off)));
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|one slice, on|%s"), *Describe(On)));
		TestEqual(TEXT("no resim ended short of the head"), static_cast<int64>(On.ResimSpreads), static_cast<int64>(0));
		TestEqual(TEXT("the same resims"), static_cast<int64>(On.Resims), static_cast<int64>(Off.Resims));
		TestEqual(TEXT("the same steps"), static_cast<int64>(On.Steps), static_cast<int64>(Off.Steps));
		TestTrue(FString::Printf(TEXT("the same final state (%.4f cm apart)"), LargestDifference(On.FinalX, Off.FinalX)), LargestDifference(On.FinalX, Off.FinalX) < 0.01);
	});

	It(TEXT("a resim whose step no slice allowance pays for is still shared out over the slices its limit allows, one folded step each, never run in one frame"), [this]()
	{
		/** 16.6 ms frames: a slice may spend 8.3 ms and a step counts 20, so no step is paid for. Each of the slices that 100 ms allows runs the one step a slice always runs, folded over its share of the frames. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("20"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		};
		FRunResult Shared;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 14, 30, 30, 150, Shared))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|nothing paid for|%s"), *Describe(Shared)));
		TestTrue(FString::Printf(TEXT("the resims ran as ResimSpreads (%s)"), *Describe(Shared)), Shared.ResimSpreads > 0 && Shared.ResimSpreads == Shared.Resims);
		/** A first slice runs the frame in parts and then its one step. */
		TestTrue(FString::Printf(TEXT("no slice ran more than its one step, the first the frame run in parts before it (%d)"), Shared.MostStepsInSlice), Shared.MostStepsInSlice <= 2);
		const int32 FewestSlices = Shared.SlicesPerResim.IsEmpty() ? 0 : FMath::Min(Shared.SlicesPerResim);
		TestTrue(FString::Printf(TEXT("each took most of the six frames 100 ms allows, none of them one (%d to %d)"), FewestSlices, Shared.MostSlices), FewestSlices >= 4 && Shared.MostSlices <= 6);
		TestTrue(TEXT("the frames were folded into the steps"), Shared.CoalescedFrames > 0);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Shared.FinalX, Shared.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Shared.FinalX, Shared.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("a frame rate that falls during a ResimSpread ends it by its time limit: with no minimum frames the slice that starts within a frame of the limit is the last"), [this]()
	{
		/** 16.6 ms frames give six slices under the 100 ms limit, and a slice pays for eight steps of the forty and more to resimulate. After the first slice the frames take 120 ms: the second slice starts past the limit, so it is the last and folds what is left. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.3"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MinFrames"), 0);
		};
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 62)
			{
				Fixture.FrameTimes.Reset(FFrameTimes::EMode::ConstantSlow);
			}
		};
		FRunResult Slowed;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 40, 60, 0, 70, Slowed))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|frame rate falls in flight|%s"), *Describe(Slowed)));
		TestEqual(TEXT("one ResimSpread"), static_cast<int64>(Slowed.ResimSpreads), static_cast<int64>(1));
		if (TestEqual(TEXT("one resim reached the head"), Slowed.FramesPerResim.Num(), 1))
		{
			TestTrue(TEXT("its last slice was the last by its time limit"), Slowed.FinishPerResim[0] == ECadenceResimSpreadFinish::DeadlinePassed);
			TestEqual(TEXT("it had been allowed six frames"), Slowed.AllowedPerResim[0], 6);
			TestEqual(TEXT("and took two: the long frame left no time for a third"), Slowed.FramesPerResim[0], 2);
		}
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Slowed.FinalX, Slowed.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Slowed.FinalX, Slowed.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("a frame rate that falls during a ResimSpread still leaves it its minimum frames, past the time limit"), [this]()
	{
		/** As above with the default minimum of three frames: the second slice starts past the 100 ms limit and is not the last, the third is. */
		ConfigureCVars = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1"));
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.3"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		};
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 62)
			{
				Fixture.FrameTimes.Reset(FFrameTimes::EMode::ConstantSlow);
			}
		};
		FRunResult Slowed;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 40, 60, 0, 70, Slowed))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|frame rate falls in flight, minimum frames|%s"), *Describe(Slowed)));
		TestEqual(TEXT("one ResimSpread"), static_cast<int64>(Slowed.ResimSpreads), static_cast<int64>(1));
		if (TestEqual(TEXT("one resim reached the head"), Slowed.FramesPerResim.Num(), 1))
		{
			TestTrue(TEXT("its last slice was the last by its time limit"), Slowed.FinishPerResim[0] == ECadenceResimSpreadFinish::DeadlinePassed);
			TestEqual(TEXT("it took three frames: the minimum, where the time limit alone left it two"), Slowed.FramesPerResim[0], 3);
		}
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Slowed.FinalX, Slowed.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Slowed.FinalX, Slowed.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("a client at 120 ms frames spreads a resim over its minimum frames, where the time limit alone runs it in one"), [this]()
	{
		/** At 120 ms a frame, 100 ms holds no second slice. A slice may spend 60 ms and a step counts 17: with no minimum each resim runs in one frame and folds its frames into the three steps that frame pays; with the default of three frames it runs in slices and folds fewer. */
		/** A client this slow moves its tick offset past the input send window, which Cadence warns of. */
		AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		auto Costly = [](FScopedCVars& CVars)
		{
			CVars.SetString(TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("17"));
			CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		};
		ConfigureCVars = [Costly](FScopedCVars& CVars)
		{
			Costly(CVars);
			CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MinFrames"), 0);
		};
		FRunResult NoMinimum;
		if (!Run(FFrameTimes::EMode::ConstantSlow, /*bResimSpread*/ true, 10, 10, 30, 40, 200, NoMinimum))
		{
			return;
		}
		Finish();
		ConfigureCVars = Costly;
		FRunResult Minimum;
		if (!Run(FFrameTimes::EMode::ConstantSlow, /*bResimSpread*/ true, 10, 10, 30, 40, 200, Minimum))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|slow client, no minimum|%s"), *Describe(NoMinimum)));
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|slow client, minimum frames|%s"), *Describe(Minimum)));
		TestEqual(TEXT("with no minimum the time limit leaves one slice: no resim runs as a ResimSpread"), static_cast<int64>(NoMinimum.ResimSpreads), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("with the minimum the resims ran as ResimSpreads (%s)"), *Describe(Minimum)), Minimum.ResimSpreads > 0);
		TestTrue(FString::Printf(TEXT("none over more than its three frames (%d)"), Minimum.MostSlices), Minimum.MostSlices > 1 && Minimum.MostSlices <= 3);
		TestTrue(FString::Printf(TEXT("and they folded fewer frames (%llu, %llu with no minimum)"), static_cast<unsigned long long>(Minimum.CoalescedFrames), static_cast<unsigned long long>(NoMinimum.CoalescedFrames)), Minimum.CoalescedFrames < NoMinimum.CoalescedFrames);
		TestTrue(FString::Printf(TEXT("the final state is the server's truth (%.4f cm off)"), LargestDifference(Minimum.FinalX, Minimum.FinalTruthX, CurrentTruthOffsetCm)), LargestDifference(Minimum.FinalX, Minimum.FinalTruthX, CurrentTruthOffsetCm) < 0.05);
	});

	It(TEXT("a state that lands for an object the resume slot does not hold yet is left on the queue and served after the ResimSpread"), [this]()
	{
		/** The deep correction of tick 55 runs in slices of two frames. From tick 75 the slices are no longer forced, and the flight is long past its time limit: that tick's slice is the last and runs to the head from a resume slot that still lies before the late set's first capture. */
		bForcedSlicesEndInFlight = true;
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 50 || Tick == 75)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), (Tick == 50) ? 60 : 0);
			}
		};
		AfterTick = [this](int32 Tick)
		{
			/** A second set comes to life after the first slice: no capture before this one holds it. */
			if (Tick == 56)
			{
				Late.Create(Fixture.ClientContext.World, 4, 30.0);
				LateReference.Create(Fixture.ClientContext.World, 4, 30.0);
			}
			/** Its first server state lands in a capture that holds it, past the resume slot, which does not. */
			if (Tick == 74)
			{
				LateOffsetCm = 25.0;
				LateFed = Late.FeedServerStateFrom(LateReference, StampAgo(2), LateOffsetCm, /*bAtSlotInstant*/ true);
			}
		};
		FRunResult Landed;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 40, 55, 0, 100, Landed))
		{
			return;
		}
		TArray<double> LateX;
		TArray<double> LateTruthX;
		Late.ReadLocations(LateX);
		LateReference.ReadLocations(LateTruthX);
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|object tracked in flight|%s; the late set is %.4f cm off"), *Describe(Landed), LargestDifference(LateX, LateTruthX, LateOffsetCm)));
		TestEqual(TEXT("the cache took a state for each object of the late set"), LateFed, 4);
		TestEqual(TEXT("none of them joined the ResimSpread, whose slices restore no such object"), static_cast<int64>(Landed.Absorbed), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("they were left on the queue (%llu)"), static_cast<unsigned long long>(Landed.Held)), Landed.Held >= 4);
		TestEqual(TEXT("the ResimSpread in flight finished and was not dropped"), static_cast<int64>(Landed.Aborted), static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("a resim of their own served them afterwards (%llu resims)"), static_cast<unsigned long long>(Landed.Resims)), Landed.Resims >= 2);
		TestTrue(FString::Printf(TEXT("the late set ends on its server's truth (%.4f cm off)"), LargestDifference(LateX, LateTruthX, LateOffsetCm)), LateX.Num() == 4 && LargestDifference(LateX, LateTruthX, LateOffsetCm) < 0.01);
	});

	It(TEXT("corrections a dropped ResimSpread put back keep the misprediction timeout held for as long as a resim of them waits"), [this]()
	{
		bListenToReports = true;
		BeforeTick = [this](int32 Tick)
		{
			if (Tick == 50)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 60);
			}
			/** Dropped fifteen ticks into its flight by the switch that also makes every drive put its resim off: the corrections go back on the queue and stay there, the head on its old prediction. */
			if (Tick == 70)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 1);
			}
			/** The resim that serves them runs in one frame. */
			if (Tick == 80)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ForceSkip"), 0);
				Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), 0);
			}
		};
		/** Heard from twice, so the misprediction timeout dates the silence the flight and the wait run through. */
		AfterTick = [this](int32 Tick)
		{
			if (Tick == 35)
			{
				FeedTruth(20);
			}
		};
		FRunResult Dropped;
		if (!Run(FFrameTimes::EMode::Fixed, /*bResimSpread*/ true, 10, 30, 55, 0, 90, Dropped))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("RESIMSPREAD|dropped, then put off|%s; %d timeout correction(s) in all; cm from the truth per tick (* in flight)|%s"), *Describe(Dropped), TimeoutCorrections, *ErrorSeries(Dropped, 66, 86)));
		TestEqual(TEXT("the ResimSpread in flight was dropped"), static_cast<int64>(Dropped.Aborted), static_cast<int64>(1));
		TestTrue(TEXT("it was in flight until the tick that dropped it"), Dropped.InFlightPerTick[69] && !Dropped.InFlightPerTick[70]);
		TestTrue(FString::Printf(TEXT("the head stood on its old prediction while the resim was put off (%.4f cm off at tick 79)"), Dropped.ErrorPerTick[79]), FMath::IsNearlyEqual(Dropped.ErrorPerTick[79], TruthStepCm, 0.01));
		TestEqual(TEXT("no misprediction-timeout correction from the feed to the tick that serves the corrections"), Dropped.TimeoutCorrectionsPerTick[80] - Dropped.TimeoutCorrectionsPerTick[55], 0);
		TestTrue(FString::Printf(TEXT("the head stands on the server's truth once they are served (%.4f cm off at tick 81)"), Dropped.ErrorPerTick[81]), Dropped.ErrorPerTick[81] < 0.01);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
