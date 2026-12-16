// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformProcess.h"
#include "IMediaClock.h"
#include "IMediaClockDriver.h"
#include "IMediaClockSink.h"
#include "IMediaTextureSample.h"
#include "IMediaTickable.h"
#include "IMediaTimeSource.h"
#include "Math/IntPoint.h"
#include "Math/NumericLimits.h"
#include "MediaTicker.h"
#include "Misc/Timespan.h"
#include "Templates/Atomic.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

namespace UE::Media::CoreTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A clock sink that records each stage it is ticked in, with the delta and time code it got, and can act from inside a tick. */
	class FRecordingSink : public IMediaClockSink
	{
	public:
		explicit FRecordingSink(FString InName, TArray<FString>& InLog)
			: Name(MoveTemp(InName))
			, Log(InLog)
		{
		}

		virtual void TickInput(FTimespan DeltaTime, FTimespan Timecode) override
		{
			Record(TEXT("Input"), DeltaTime, Timecode);
		}
		virtual void TickFetch(FTimespan DeltaTime, FTimespan Timecode) override
		{
			Record(TEXT("Fetch"), DeltaTime, Timecode);
		}
		virtual void TickRender(FTimespan DeltaTime, FTimespan Timecode) override
		{
			Record(TEXT("Render"), DeltaTime, Timecode);
		}
		virtual void TickOutput(FTimespan DeltaTime, FTimespan Timecode) override
		{
			Record(TEXT("Output"), DeltaTime, Timecode);
		}

		FString Name;
		TArray<FString>& Log;
		FTimespan LastDelta;
		FTimespan LastTimecode;
		/** Runs inside the input stage tick, after the tick is recorded. */
		TFunction<void()> OnInput;

	private:
		void Record(const TCHAR* InStage, FTimespan InDelta, FTimespan InTimecode)
		{
			Log.Add(Name + TEXT(":") + InStage);
			LastDelta = InDelta;
			LastTimecode = InTimecode;
			if (OnInput && (FCString::Strcmp(InStage, TEXT("Input")) == 0))
			{
				OnInput();
			}
		}
	};

	void TickAllStages(IMediaClockDriver& InDriver)
	{
		InDriver.TickInput();
		InDriver.TickFetch();
		InDriver.TickRender();
		InDriver.TickOutput();
	}

	int32 CountEntries(const TArray<FString>& InLog, const FString& InEntry)
	{
		int32 Num = 0;
		for (const FString& Entry : InLog)
		{
			Num += (Entry == InEntry) ? 1 : 0;
		}
		return Num;
	}

	/** Media ticker without its thread: the test runs each pass itself. */
	class FManualTicker : public FMediaTicker
	{
	public:
		void RunPass()
		{
			TickTickables();
		}
	};

	class FCountingTickable : public IMediaTickable
	{
	public:
		virtual void TickTickable() override
		{
			++NumTicks;
			if (OnTick)
			{
				OnTick();
			}
		}

		TAtomic<int32> NumTicks{0};
		TFunction<void()> OnTick;
	};

	/** A texture sample that implements only what every sample must, so the defaults of the interface show. */
	class FMinimalTextureSample : public IMediaTextureSample
	{
	public:
		explicit FMinimalTextureSample(const FIntPoint& InOutputDim)
			: OutputDim(InOutputDim)
		{
		}

		virtual const void* GetBuffer() override { return nullptr; }
		virtual FIntPoint GetDim() const override { return OutputDim; }
		virtual FTimespan GetDuration() const override { return FTimespan::FromSeconds(1.0 / 30.0); }
		virtual EMediaTextureSampleFormat GetFormat() const override { return EMediaTextureSampleFormat::CharBGRA; }
		virtual FIntPoint GetOutputDim() const override { return OutputDim; }
		virtual uint32 GetStride() const override { return OutputDim.X * 4; }
		virtual FRHITexture* GetTexture() const override { return nullptr; }
		virtual FMediaTimeStamp GetTime() const override { return FMediaTimeStamp(FTimespan::Zero()); }
		virtual bool IsCacheable() const override { return false; }
		virtual bool IsOutputSrgb() const override { return true; }

	private:
		FIntPoint OutputDim;
	};

	/**
	 * Returns a minimal sample held through the interface, the way players, sample queues and media textures hold samples.
	 * Not inlined, so calls on the result go through the interface and reach its default implementations.
	 */
	FORCENOINLINE TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> MakeMinimalSample(const FIntPoint& InOutputDim)
	{
		return MakeShared<FMinimalTextureSample, ESPMode::ThreadSafe>(InOutputDim);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTimeStampOrderTest, "Media.Core.Contract.TimeStamp.OrderIsSequenceThenLoopThenTime", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTimeStampOrderTest::RunTest(const FString& Parameters)
{
	// IMediaTimeSource.h: "All comparison operators of this class will operate to indicate ordering relative to playback",
	// and "Higher indices are also later in playback (even if time values may be smaller: e.g. looping)".
	const FMediaTimeStamp Early(FTimespan::FromSeconds(9.0), 1, 0);
	const FMediaTimeStamp AfterLoop(FTimespan::FromSeconds(1.0), 1, 1);
	const FMediaTimeStamp AfterSeek(FTimespan::FromSeconds(0.5), 2, 0);
	const FMediaTimeStamp SameAsEarly(FTimespan::FromSeconds(9.0), 1, 0);

	TestTrue(TEXT("A later loop is later in playback even with a smaller time"), Early < AfterLoop);
	TestTrue(TEXT("A later sequence is later in playback even with a smaller loop index and time"), AfterLoop < AfterSeek);
	TestTrue(TEXT("Greater-than is the mirror of less-than"), AfterSeek > AfterLoop && AfterLoop > Early);
	TestTrue(TEXT("Less-or-equal holds for equal stamps"), Early <= SameAsEarly && Early >= SameAsEarly);
	TestTrue(TEXT("Equal stamps compare equal"), Early == SameAsEarly && !(Early != SameAsEarly));
	TestFalse(TEXT("Equal stamps are not less than each other"), Early < SameAsEarly || SameAsEarly < Early);
	TestTrue(TEXT("The same time in another loop is a different stamp"), Early != FMediaTimeStamp(FTimespan::FromSeconds(9.0), 1, 1));

	// Exactly one of <, ==, > holds for every pair (a strict weak order).
	const FMediaTimeStamp Stamps[] = { Early, AfterLoop, AfterSeek, FMediaTimeStamp(FTimespan::FromSeconds(-1.0), 0, 5), FMediaTimeStamp(FTimespan::Zero(), MAX_int32, 0) };
	for (const FMediaTimeStamp& A : Stamps)
	{
		for (const FMediaTimeStamp& B : Stamps)
		{
			const int32 NumTrue = (A < B ? 1 : 0) + (A == B ? 1 : 0) + (A > B ? 1 : 0);
			TestEqual(FString::Printf(TEXT("Exactly one ordering holds for (%d,%d,%.3f) and (%d,%d,%.3f)"), A.GetSequenceIndex(), A.GetLoopIndex(), A.Time.GetTotalSeconds(), B.GetSequenceIndex(), B.GetLoopIndex(), B.Time.GetTotalSeconds()), NumTrue, 1);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTimeStampDifferenceTest, "Media.Core.Contract.TimeStamp.DifferenceAcrossSequencesFollowsPlaybackOrder", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTimeStampDifferenceTest::RunTest(const FString& Parameters)
{
	// Within one sequence and loop the difference is the time difference. Across sequences or loops the time values are not
	// comparable, so the difference saturates: MaxValue when the left stamp is later in playback, MinValue when it is earlier.
	const FMediaTimeStamp A(FTimespan::FromSeconds(3.0), 4, 2);
	const FMediaTimeStamp B(FTimespan::FromSeconds(1.0), 4, 2);
	TestEqual(TEXT("Same sequence and loop: plain time difference"), (A - B).Time, FTimespan::FromSeconds(2.0));
	TestEqual(TEXT("Same sequence and loop: negative difference"), (B - A).Time, FTimespan::FromSeconds(-2.0));

	const FMediaTimeStamp LaterLoop(FTimespan::FromSeconds(0.1), 4, 3);
	TestEqual(TEXT("A later loop minus an earlier one is MaxValue"), (LaterLoop - A).Time, FTimespan::MaxValue());
	TestEqual(TEXT("An earlier loop minus a later one is MinValue"), (A - LaterLoop).Time, FTimespan::MinValue());

	// A seek starts a new sequence and resets the loop index: the stamp after the seek has a higher sequence index and a lower
	// loop index. It is later in playback (operator< agrees), so the stamp before the seek minus it must be MinValue.
	const FMediaTimeStamp BeforeSeek(FTimespan::FromSeconds(5.0), 1, 3);
	const FMediaTimeStamp AfterSeek(FTimespan::FromSeconds(2.0), 2, 0);
	TestTrue(TEXT("The stamp after the seek is later in playback"), BeforeSeek < AfterSeek);
	TestEqual(TEXT("After-seek minus before-seek is MaxValue"), (AfterSeek - BeforeSeek).Time, FTimespan::MaxValue());
	TestEqual(TEXT("Before-seek minus after-seek is MinValue, matching operator<"), (BeforeSeek - AfterSeek).Time, FTimespan::MinValue());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTimeStampIndexValueTest, "Media.Core.Contract.TimeStamp.IndexValueRoundTripsAtExtremes", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTimeStampIndexValueTest::RunTest(const FString& Parameters)
{
	// The packed index value keeps the sequence index in the high 32 bits and the loop index in the low 32 bits.
	const int32 SequenceValues[] = { 0, 1, 7, MAX_int32, -1, MIN_int32 };
	const int32 LoopValues[] = { 0, 1, MAX_int32, -1, MIN_int32 };
	for (int32 Sequence : SequenceValues)
	{
		for (int32 Loop : LoopValues)
		{
			const FMediaTimeStamp Stamp(FTimespan::FromSeconds(1.0), Sequence, Loop);
			const int64 Packed = Stamp.GetIndexValue();
			const FString What = FString::Printf(TEXT("sequence %d, loop %d"), Sequence, Loop);
			TestEqual(What + TEXT(": the sequence index unpacks"), FMediaTimeStamp::GetSequenceIndex(Packed), Sequence);
			TestEqual(What + TEXT(": the loop index unpacks"), FMediaTimeStamp::GetLoopIndex(Packed), Loop);

			const FMediaTimeStamp Rebuilt(FTimespan::FromSeconds(2.0), Packed);
			TestTrue(What + TEXT(": the packed constructor keeps both indices"), Rebuilt.GetSequenceIndex() == Sequence && Rebuilt.GetLoopIndex() == Loop);

			FMediaTimeStamp Set;
			Set.SetTimeAndIndexValue(FTimespan::FromSeconds(3.0), Packed);
			TestTrue(What + TEXT(": SetTimeAndIndexValue keeps both indices"), Set.GetSequenceIndex() == Sequence && Set.GetLoopIndex() == Loop && Set.Time == FTimespan::FromSeconds(3.0));
		}
	}

	// A sequence index that wraps from MAX_int32 to MIN_int32 is still unpacked exactly.
	FMediaTimeStamp Wrapping(FTimespan::Zero(), MAX_int32, 0);
	Wrapping.SetSequenceIndex(MIN_int32);
	TestEqual(TEXT("A wrapped sequence index survives packing"), FMediaTimeStamp::GetSequenceIndex(Wrapping.GetIndexValue()), MIN_int32);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTimeStampMakeIndexValueTest, "Media.Core.Contract.TimeStamp.MakeIndexValueMatchesStampPacking", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTimeStampMakeIndexValueTest::RunTest(const FString& Parameters)
{
	// MakeIndexValue builds the packed value a player passes to SetTimeAndIndexValue or the packed constructor. It must give the
	// same value as GetIndexValue for the same indices, including negative loop indices (loops counted backwards in reverse play).
	const int32 SequenceValues[] = { 0, 3, MAX_int32 };
	const int32 LoopValues[] = { 0, 2, -1, -5, MIN_int32 };
	for (int32 Sequence : SequenceValues)
	{
		for (int32 Loop : LoopValues)
		{
			const int64 Made = FMediaTimeStamp::MakeIndexValue(Sequence, Loop);
			const FString What = FString::Printf(TEXT("sequence %d, loop %d"), Sequence, Loop);
			TestEqual(What + TEXT(": MakeIndexValue equals GetIndexValue"), Made, FMediaTimeStamp(FTimespan::Zero(), Sequence, Loop).GetIndexValue());
			TestEqual(What + TEXT(": the sequence index unpacks from MakeIndexValue"), FMediaTimeStamp::GetSequenceIndex(Made), Sequence);
			TestEqual(What + TEXT(": the loop index unpacks from MakeIndexValue"), FMediaTimeStamp::GetLoopIndex(Made), Loop);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTimeStampValidityTest, "Media.Core.Contract.TimeStamp.ValidityAndTimeArithmeticKeepIndices", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTimeStampValidityTest::RunTest(const FString& Parameters)
{
	TestFalse(TEXT("A default stamp is invalid"), FMediaTimeStamp().IsValid());
	TestTrue(TEXT("A stamp at time zero is valid"), FMediaTimeStamp(FTimespan::Zero()).IsValid());
	TestTrue(TEXT("A stamp at a negative time is valid"), FMediaTimeStamp(FTimespan::FromSeconds(-1.0)).IsValid());

	FMediaTimeStamp Stamp(FTimespan::FromSeconds(4.0), 6, 2);
	const FMediaTimeStamp Plus = Stamp + FTimespan::FromSeconds(1.0);
	const FMediaTimeStamp Minus = Stamp - FTimespan::FromSeconds(5.0);
	TestTrue(TEXT("Adding a time span keeps the indices"), Plus.Time == FTimespan::FromSeconds(5.0) && Plus.GetSequenceIndex() == 6 && Plus.GetLoopIndex() == 2);
	TestTrue(TEXT("Subtracting a time span keeps the indices and may go negative"), Minus.Time == FTimespan::FromSeconds(-1.0) && Minus.GetSequenceIndex() == 6 && Minus.GetLoopIndex() == 2);
	Stamp.AdjustLoopIndex(-3);
	TestEqual(TEXT("AdjustLoopIndex adds to the loop index"), Stamp.GetLoopIndex(), -1);

	FMediaTimeStamp Difference(FTimespan::FromSeconds(4.0), 6, 2);
	Difference -= FMediaTimeStamp(FTimespan::FromSeconds(1.5), 6, 2);
	TestEqual(TEXT("Subtracting a stamp in place gives the time difference"), Difference.Time, FTimespan::FromSeconds(2.5));
	TestTrue(TEXT("A difference carries no playback position"), Difference.GetSequenceIndex() == MAX_int32 && Difference.GetLoopIndex() == MAX_int32);

	Stamp.Invalidate();
	TestFalse(TEXT("Invalidate makes the stamp invalid"), Stamp.IsValid());

	FMediaTimeStampSample Sample(FMediaTimeStamp(FTimespan::FromSeconds(1.0)), 12.5);
	TestTrue(TEXT("A sample of a valid stamp is valid"), Sample.IsValid());
	Sample.Invalidate();
	TestTrue(TEXT("An invalidated sample has no stamp and no sample time"), !Sample.IsValid() && Sample.SampledAtTime < 0.0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreClockTimecodeTest, "Media.Core.Contract.Clock.TimecodeStartsAtMinValueAndCanGoBack", UE::Media::CoreTests::TestFlags)
bool FMediaCoreClockTimecodeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreTests;

	// System.Media.Clock.Driver covers the first zero delta, the forward delta, the sink time code and the lock flag.
	// This test checks only the initial time code and a time code that goes back.
	TSharedRef<IMediaClockDriver, ESPMode::ThreadSafe> Driver = UE::Media::CreateClock();
	TArray<FString> Log;
	TSharedRef<FRecordingSink, ESPMode::ThreadSafe> Sink = MakeShared<FRecordingSink, ESPMode::ThreadSafe>(TEXT("A"), Log);
	Driver->GetClock()->AddSink(Sink);

	TestEqual(TEXT("A new clock has no time code"), Driver->GetClock()->GetTimecode(), FTimespan::MinValue());

	Driver->UpdateTimecode(FTimespan::FromSeconds(100.0), false);
	TickAllStages(*Driver);

	// A time code that goes back, as when a sequencer scrubs backwards, gives a negative delta rather than a clamped one.
	Driver->UpdateTimecode(FTimespan::FromSeconds(99.0), false);
	TickAllStages(*Driver);
	TestEqual(TEXT("A time code that goes back gives a negative delta"), Sink->LastDelta, FTimespan::FromSeconds(-1.0));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreClockSinkChangesDuringTickTest, "Media.Core.Contract.Clock.SinkChangesDuringTickApplyFromTheNextStage", UE::Media::CoreTests::TestFlags)
bool FMediaCoreClockSinkChangesDuringTickTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreTests;

	TSharedRef<IMediaClockDriver, ESPMode::ThreadSafe> Driver = UE::Media::CreateClock();
	TSharedRef<IMediaClock, ESPMode::ThreadSafe> Clock = Driver->GetClock();
	Driver->UpdateTimecode(FTimespan::FromSeconds(1.0), false);

	TArray<FString> Log;
	TSharedRef<FRecordingSink, ESPMode::ThreadSafe> Adder = MakeShared<FRecordingSink, ESPMode::ThreadSafe>(TEXT("Adder"), Log);
	TSharedRef<FRecordingSink, ESPMode::ThreadSafe> Added = MakeShared<FRecordingSink, ESPMode::ThreadSafe>(TEXT("Added"), Log);
	TSharedRef<FRecordingSink, ESPMode::ThreadSafe> Remover = MakeShared<FRecordingSink, ESPMode::ThreadSafe>(TEXT("Remover"), Log);

	// A sink that adds another sink and removes itself from inside its own tick, as a media player does when it opens or closes
	// in an event handler.
	Adder->OnInput = [Clock, Added]()
	{
		Clock->AddSink(Added);
	};
	Clock->AddSink(Adder);
	Clock->AddSink(Remover);
	TWeakPtr<FRecordingSink, ESPMode::ThreadSafe> WeakRemover = Remover;
	Remover->OnInput = [Clock, WeakRemover]()
	{
		if (TSharedPtr<FRecordingSink, ESPMode::ThreadSafe> Self = WeakRemover.Pin())
		{
			Clock->RemoveSink(Self.ToSharedRef());
		}
	};

	Driver->TickInput();
	TestEqual(TEXT("A sink added during the input stage is not ticked in that stage"), CountEntries(Log, TEXT("Added:Input")), 0);
	TestEqual(TEXT("The sink that removed itself finished its input tick"), CountEntries(Log, TEXT("Remover:Input")), 1);
	Driver->TickFetch();
	Driver->TickRender();
	Driver->TickOutput();
	TestEqual(TEXT("The added sink is ticked from the next stage"), CountEntries(Log, TEXT("Added:Fetch")), 1);
	TestEqual(TEXT("The removed sink is not ticked from the next stage"), CountEntries(Log, TEXT("Remover:Fetch")) + CountEntries(Log, TEXT("Remover:Output")), 0);

	// Adding the same sink twice ticks it once per stage.
	Adder->OnInput = nullptr;
	Clock->AddSink(Added);
	Clock->AddSink(Added);
	Log.Reset();
	TickAllStages(*Driver);
	TestEqual(TEXT("A sink added twice is ticked once per stage"), CountEntries(Log, TEXT("Added:Render")), 1);

	// Remove then add in the same frame keeps the sink; add then remove drops it.
	Clock->RemoveSink(Added);
	Clock->AddSink(Added);
	Clock->AddSink(Remover);
	Clock->RemoveSink(Remover);
	Log.Reset();
	TickAllStages(*Driver);
	TestEqual(TEXT("Remove then add keeps the sink"), CountEntries(Log, TEXT("Added:Output")), 1);
	TestEqual(TEXT("Add then remove leaves the sink out"), CountEntries(Log, TEXT("Remover:Output")), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreClockExpiredSinkTest, "Media.Core.Contract.Clock.DestroyedSinkIsSkippedAndOrderIsStable", UE::Media::CoreTests::TestFlags)
bool FMediaCoreClockExpiredSinkTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreTests;

	TSharedRef<IMediaClockDriver, ESPMode::ThreadSafe> Driver = UE::Media::CreateClock();
	TSharedRef<IMediaClock, ESPMode::ThreadSafe> Clock = Driver->GetClock();
	Driver->UpdateTimecode(FTimespan::FromSeconds(1.0), false);

	TArray<FString> Log;
	TArray<TSharedPtr<FRecordingSink, ESPMode::ThreadSafe>> Sinks;
	for (const TCHAR* Name : { TEXT("A"), TEXT("B"), TEXT("C"), TEXT("D") })
	{
		Sinks.Add(MakeShared<FRecordingSink, ESPMode::ThreadSafe>(Name, Log));
		Clock->AddSink(Sinks.Last().ToSharedRef());
	}

	TickAllStages(*Driver);
	TArray<FString> InputOrder;
	TArray<FString> OutputOrder;
	for (const FString& Entry : Log)
	{
		if (Entry.EndsWith(TEXT(":Input")))
		{
			InputOrder.Add(Entry.LeftChop(6));
		}
		else if (Entry.EndsWith(TEXT(":Output")))
		{
			OutputOrder.Add(Entry.LeftChop(7));
		}
	}
	TestEqual(TEXT("Every sink is ticked in the input stage"), InputOrder.Num(), 4);
	TestTrue(FString::Printf(TEXT("Every stage ticks the sinks in the same order (input %s, output %s)"), *FString::Join(InputOrder, TEXT("")), *FString::Join(OutputOrder, TEXT(""))), InputOrder == OutputOrder);

	// A sink destroyed without RemoveSink, as a facade freed by garbage collection, is skipped; the clock holds it weakly.
	TWeakPtr<FRecordingSink, ESPMode::ThreadSafe> WeakB = Sinks[1];
	Sinks[1].Reset();
	TestFalse(TEXT("The clock does not keep a sink alive"), WeakB.IsValid());
	Log.Reset();
	TickAllStages(*Driver);
	// The destroyed sink sits between live sinks, so dropping it swaps another sink into its slot during the stage.
	TestEqual(TEXT("The other sinks still run in every stage"), Log.Num(), 12);

	// A sink added but never ticked is not kept alive by the clock either.
	TArray<FString> UnusedLog;
	TSharedPtr<FRecordingSink, ESPMode::ThreadSafe> Pending = MakeShared<FRecordingSink, ESPMode::ThreadSafe>(TEXT("P"), UnusedLog);
	TWeakPtr<FRecordingSink, ESPMode::ThreadSafe> WeakPending = Pending;
	Clock->AddSink(Pending.ToSharedRef());
	Pending.Reset();
	TestFalse(TEXT("A pending sink is held weakly"), WeakPending.IsValid());
	TickAllStages(*Driver);
	TestEqual(TEXT("A pending sink destroyed before the tick is never ticked"), UnusedLog.Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTickerAddRemoveTest, "Media.Core.Contract.Ticker.RemovedAndDestroyedTickablesStopTicking", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTickerAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreTests;

	FManualTicker Ticker;
	TSharedPtr<FCountingTickable, ESPMode::ThreadSafe> First = MakeShared<FCountingTickable, ESPMode::ThreadSafe>();
	TSharedPtr<FCountingTickable, ESPMode::ThreadSafe> Second = MakeShared<FCountingTickable, ESPMode::ThreadSafe>();
	Ticker.AddTickable(First.ToSharedRef());
	Ticker.AddTickable(First.ToSharedRef());
	Ticker.AddTickable(Second.ToSharedRef());

	Ticker.RunPass();
	TestEqual(TEXT("A tickable added twice is ticked once per pass"), First->NumTicks.Load(), 1);
	TestEqual(TEXT("Every tickable is ticked"), Second->NumTicks.Load(), 1);

	Ticker.RemoveTickable(Second.ToSharedRef());
	Ticker.RunPass();
	TestEqual(TEXT("A removed tickable is not ticked"), Second->NumTicks.Load(), 1);
	TestEqual(TEXT("The other tickable keeps ticking"), First->NumTicks.Load(), 2);

	// A tickable that removes itself during its tick runs to the end of that tick and is not ticked again.
	FManualTicker* TickerPtr = &Ticker;
	TWeakPtr<FCountingTickable, ESPMode::ThreadSafe> WeakSecond = Second;
	Second->OnTick = [TickerPtr, WeakSecond]()
	{
		if (TSharedPtr<FCountingTickable, ESPMode::ThreadSafe> Self = WeakSecond.Pin())
		{
			TickerPtr->RemoveTickable(Self.ToSharedRef());
		}
	};
	Ticker.AddTickable(Second.ToSharedRef());
	Ticker.RunPass();
	Ticker.RunPass();
	TestEqual(TEXT("A tickable that removed itself was ticked once"), Second->NumTicks.Load(), 2);

	// The ticker holds tickables weakly: a destroyed one is skipped.
	TWeakPtr<FCountingTickable, ESPMode::ThreadSafe> WeakFirst = First;
	First.Reset();
	TestFalse(TEXT("The ticker does not keep a tickable alive"), WeakFirst.IsValid());
	Ticker.RunPass();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTickerOtherThreadTest, "Media.Core.Contract.Ticker.AddAndRemoveFromAnotherThreadWhileTicking", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTickerOtherThreadTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreTests;

	// A media player adds and removes itself on the game thread while the ticker thread runs passes. The test runs the passes on
	// this thread and the changes on a pool thread; at the end each tickable is ticked if and only if it is still registered.
	FManualTicker Ticker;
	constexpr int32 NumTickables = 16;
	TArray<TSharedRef<FCountingTickable, ESPMode::ThreadSafe>> Tickables;
	for (int32 Index = 0; Index < NumTickables; ++Index)
	{
		Tickables.Add(MakeShared<FCountingTickable, ESPMode::ThreadSafe>());
	}

	TAtomic<bool> bDone(false);
	TFuture<void> Changes = Async(EAsyncExecution::ThreadPool, [&Ticker, &Tickables, &bDone]()
	{
		for (int32 Round = 0; Round < 2000; ++Round)
		{
			const TSharedRef<FCountingTickable, ESPMode::ThreadSafe>& Tickable = Tickables[Round % NumTickables];
			if ((Round / NumTickables) % 2 == 0)
			{
				Ticker.AddTickable(Tickable);
			}
			else
			{
				Ticker.RemoveTickable(Tickable);
			}
		}
		bDone = true;
	});

	int32 NumPasses = 0;
	const double Start = FPlatformTime::Seconds();
	while (!bDone && (FPlatformTime::Seconds() - Start) < 3.0)
	{
		Ticker.RunPass();
		++NumPasses;
	}
	Changes.Wait();
	TestTrue(TEXT("The changes finish within the time limit"), bDone.Load());

	// 2000 rounds of 16: rounds 1984..1999 are an add round (1984 / 16 = 124, even), so every tickable ends registered.
	for (TSharedRef<FCountingTickable, ESPMode::ThreadSafe>& Tickable : Tickables)
	{
		Tickable->NumTicks = 0;
	}
	Ticker.RunPass();
	int32 NumTicked = 0;
	for (TSharedRef<FCountingTickable, ESPMode::ThreadSafe>& Tickable : Tickables)
	{
		NumTicked += (Tickable->NumTicks.Load() == 1) ? 1 : 0;
	}
	TestEqual(FString::Printf(TEXT("Every registered tickable is ticked once after %d concurrent passes"), NumPasses), NumTicked, NumTickables);

	for (TSharedRef<FCountingTickable, ESPMode::ThreadSafe>& Tickable : Tickables)
	{
		Ticker.RemoveTickable(Tickable);
		Tickable->NumTicks = 0;
	}
	Ticker.RunPass();
	int32 NumTickedAfterRemove = 0;
	for (TSharedRef<FCountingTickable, ESPMode::ThreadSafe>& Tickable : Tickables)
	{
		NumTickedAfterRemove += Tickable->NumTicks.Load();
	}
	TestEqual(TEXT("No tickable is ticked after all are removed"), NumTickedAfterRemove, 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreTextureSampleDefaultsTest, "Media.Core.Contract.TimeStamp.TextureSampleDefaultsDescribeAPlainFrame", UE::Media::CoreTests::TestFlags)
bool FMediaCoreTextureSampleDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreTests;

	const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> SampleRef = MakeMinimalSample(FIntPoint(1920, 1080));
	const IMediaTextureSample& Sample = *SampleRef;
	TestEqual(TEXT("One mip level"), (int32)Sample.GetNumMips(), 1);
	TestEqual(TEXT("Original orientation"), Sample.GetOrientation(), EMediaOrientation::Original);
	TestEqual(TEXT("Aspect ratio from the output size"), Sample.GetAspectRatio(), 1920.0 / 1080.0);
	TestFalse(TEXT("Not an external image"), Sample.IsExternalImage());
	TestEqual(TEXT("Identity scale and rotation"), Sample.GetScaleRotation(), FLinearColor(1.0f, 0.0f, 0.0f, 1.0f));
	TestEqual(TEXT("Zero offset"), Sample.GetOffset(), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
	TestFalse(TEXT("Limited range"), Sample.GetFullRange());
	TestFalse(TEXT("No time code"), Sample.GetTimecode().IsSet());
	TestFalse(TEXT("No frame rate"), Sample.GetFramerate().IsSet());
	TestTrue(TEXT("Color conversion applies"), Sample.ShouldApplyColorConversion());
	float MinLuminance = 0.0f;
	float MaxLuminance = 0.0f;
	TestFalse(TEXT("No mastering luminance"), Sample.GetDisplayMasteringLuminance(MinLuminance, MaxLuminance));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleFormatNamesTest, "Media.Core.Contract.TimeStamp.SampleFormatNamesAreUniqueAndComplete", UE::Media::CoreTests::TestFlags)
bool FMediaCoreSampleFormatNamesTest::RunTest(const FString& Parameters)
{
	// EnumToString names a sample format for logs and the media stats overlay. "Undefined" belongs to Undefined only: every other
	// format must have its own name, or two different formats look the same in a bug report.
	const EMediaTextureSampleFormat LastFormat = EMediaTextureSampleFormat::RGB10_LE;
	TestEqual(TEXT("Undefined is named Undefined"), FString(MediaTextureSampleFormat::EnumToString(EMediaTextureSampleFormat::Undefined)), FString(TEXT("Undefined")));
	TSet<FString> Names;
	TArray<int32> Unnamed;
	for (int32 Value = 1; Value <= (int32)LastFormat; ++Value)
	{
		const FString Name = MediaTextureSampleFormat::EnumToString((EMediaTextureSampleFormat)Value);
		if (Name == TEXT("Undefined"))
		{
			Unnamed.Add(Value);
		}
		else
		{
			TestFalse(FString::Printf(TEXT("The name %s is used once"), *Name), Names.Contains(Name));
			Names.Add(Name);
		}
	}
	FString UnnamedList;
	for (int32 Value : Unnamed)
	{
		UnnamedList += FString::Printf(TEXT(" %d"), Value);
	}
	TestEqual(FString::Printf(TEXT("Every format has its own name (formats named Undefined:%s)"), *UnnamedList), Unnamed.Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleFormatLogNamesTest, "Media.Core.Contract.SampleFormat.NamedFormatsKeepTheirLogNames", UE::Media::CoreTests::TestFlags)
bool FMediaCoreSampleFormatLogNamesTest::RunTest(const FString& Parameters)
{
	// Media texture and media recorder logs print the sample format with EnumToString. Each format that has a name must keep
	// the name of its enumerator, and a value outside the enumeration must not be shown as a real format.
	const TPair<EMediaTextureSampleFormat, const TCHAR*> Formats[] =
	{
		{ EMediaTextureSampleFormat::Undefined, TEXT("Undefined") },
		{ EMediaTextureSampleFormat::CharAYUV, TEXT("CharAYUV") },
		{ EMediaTextureSampleFormat::CharBGRA, TEXT("CharBGRA") },
		{ EMediaTextureSampleFormat::CharBGR10A2, TEXT("CharBGR10A2") },
		{ EMediaTextureSampleFormat::CharBMP, TEXT("CharBMP") },
		{ EMediaTextureSampleFormat::CharNV12, TEXT("CharNV12") },
		{ EMediaTextureSampleFormat::CharNV21, TEXT("CharNV21") },
		{ EMediaTextureSampleFormat::CharUYVY, TEXT("CharUYVY") },
		{ EMediaTextureSampleFormat::CharYUY2, TEXT("CharYUY2") },
		{ EMediaTextureSampleFormat::CharYVYU, TEXT("CharYVYU") },
		{ EMediaTextureSampleFormat::FloatRGB, TEXT("FloatRGB") },
		{ EMediaTextureSampleFormat::FloatRGBA, TEXT("FloatRGBA") },
		{ EMediaTextureSampleFormat::FloatR16, TEXT("FloatR16") },
		{ EMediaTextureSampleFormat::FloatR32, TEXT("FloatR32") },
		{ EMediaTextureSampleFormat::Y416, TEXT("Y416") },
		{ EMediaTextureSampleFormat::P010, TEXT("P010") },
		{ EMediaTextureSampleFormat::DXT1, TEXT("DXT1") },
		{ EMediaTextureSampleFormat::DXT5, TEXT("DXT5") },
		{ EMediaTextureSampleFormat::YCoCg_DXT5, TEXT("YCoCg_DXT5") },
		{ EMediaTextureSampleFormat::YCoCg_DXT5_Alpha_BC4, TEXT("YCoCg_DXT5_Alpha_BC4") },
		{ EMediaTextureSampleFormat::BC6H, TEXT("BC6H") },
		{ EMediaTextureSampleFormat::RGB10_BE, TEXT("RGB10_BE") },
		{ EMediaTextureSampleFormat::RGB10_LE, TEXT("RGB10_LE") },
	};
	for (const TPair<EMediaTextureSampleFormat, const TCHAR*>& Format : Formats)
	{
		TestEqual(FString::Printf(TEXT("Name of format %d"), static_cast<int32>(Format.Key)), FString(MediaTextureSampleFormat::EnumToString(Format.Key)), FString(Format.Value));
	}

	const EMediaTextureSampleFormat OutOfRange = static_cast<EMediaTextureSampleFormat>(static_cast<int32>(EMediaTextureSampleFormat::RGB10_LE) + 100);
	TestEqual(TEXT("A value outside the enumeration is Undefined"), FString(MediaTextureSampleFormat::EnumToString(OutOfRange)), FString(TEXT("Undefined")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
