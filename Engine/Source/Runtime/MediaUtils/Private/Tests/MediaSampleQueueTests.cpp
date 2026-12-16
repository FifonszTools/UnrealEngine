// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "IMediaAudioSample.h"
#include "IMediaSamples.h"
#include "IMediaBinarySample.h"
#include "IMediaTimeSource.h"
#include "Math/Range.h"
#include "MediaSampleQueue.h"
#include "MediaSampleSink.h"
#include "MediaSampleSinks.h"
#include "MediaSamples.h"
#include "Misc/Optional.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"

namespace UE::MediaSampleQueueTests
{
	/** Builds a media time stamp from milliseconds, a sequence index and a loop index. */
	FMediaTimeStamp Ms(int64 InMs, int32 InSequenceIndex = 0, int32 InLoopIndex = 0)
	{
		return FMediaTimeStamp(FTimespan::FromMilliseconds((double)InMs), InSequenceIndex, InLoopIndex);
	}

	/** Builds a closed-open time range [InStartMs, InEndMs) in sequence 0, loop 0. */
	TRange<FMediaTimeStamp> MsRange(int64 InStartMs, int64 InEndMs)
	{
		return TRange<FMediaTimeStamp>(Ms(InStartMs), Ms(InEndMs));
	}

	/**
	 * Sample that only carries a time, a duration and an id. The queue is one template for all sample types, so a binary
	 * (metadata) sample exercises the same queue code as video, without pulling render code into this module.
	 */
	class FFakeTimedSample : public IMediaBinarySample
	{
	public:
		FFakeTimedSample(int32 InId, const FMediaTimeStamp& InTime, int64 InDurationMs)
			: Id(InId)
			, Time(InTime)
			, Duration(FTimespan::FromMilliseconds((double)InDurationMs))
		{ }

		virtual const void* GetData() override { return &Id; }
		virtual FTimespan GetDuration() const override { return Duration; }
		virtual uint32 GetSize() const override { return sizeof(Id); }
		virtual FMediaTimeStamp GetTime() const override { return Time; }

		int32 Id;
		FMediaTimeStamp Time;
		FTimespan Duration;
	};

	/** Audio sample that only carries a time, a duration and an id. */
	class FFakeAudioSample : public IMediaAudioSample
	{
	public:
		FFakeAudioSample(int32 InId, const FMediaTimeStamp& InTime, int64 InDurationMs)
			: Id(InId)
			, Time(InTime)
			, Duration(FTimespan::FromMilliseconds((double)InDurationMs))
		{ }

		virtual const void* GetBuffer() override { return nullptr; }
		virtual uint32 GetChannels() const override { return 2; }
		virtual FTimespan GetDuration() const override { return Duration; }
		virtual EMediaAudioSampleFormat GetFormat() const override { return EMediaAudioSampleFormat::Float; }
		virtual uint32 GetFrames() const override { return 0; }
		virtual uint32 GetSampleRate() const override { return 48000; }
		virtual FMediaTimeStamp GetTime() const override { return Time; }

		int32 Id;
		FMediaTimeStamp Time;
		FTimespan Duration;
	};

	using FTimedSampleRef = TSharedRef<IMediaBinarySample, ESPMode::ThreadSafe>;
	using FTimedSamplePtr = TSharedPtr<IMediaBinarySample, ESPMode::ThreadSafe>;

	FTimedSampleRef MakeTimed(int32 InId, int64 InStartMs, int64 InDurationMs, int32 InSequenceIndex = 0, int32 InLoopIndex = 0)
	{
		return MakeShared<FFakeTimedSample, ESPMode::ThreadSafe>(InId, Ms(InStartMs, InSequenceIndex, InLoopIndex), InDurationMs);
	}

	TSharedRef<IMediaAudioSample, ESPMode::ThreadSafe> MakeAudio(int32 InId, int64 InStartMs, int64 InDurationMs, int32 InSequenceIndex = 0)
	{
		return MakeShared<FFakeAudioSample, ESPMode::ThreadSafe>(InId, Ms(InStartMs, InSequenceIndex, 0), InDurationMs);
	}

	/** Returns the id of a fake sample, or -1 for no sample. */
	int32 IdOf(const FTimedSamplePtr& InSample)
	{
		return InSample.IsValid() ? static_cast<FFakeTimedSample*>(InSample.Get())->Id : -1;
	}

	/** Empties a queue with Dequeue and returns the ids of its samples in queue order, as text such as "1,2". */
	FString DrainIds(FMediaBinarySampleQueue& InQueue)
	{
		TArray<FString> Ids;
		FTimedSamplePtr Sample;
		while (InQueue.Dequeue(Sample))
		{
			Ids.Add(FString::FromInt(IdOf(Sample)));
		}
		return FString::Join(Ids, TEXT(","));
	}

	/** Counts the events that a sink broadcasts. */
	struct FSinkEventCounter
	{
		int32 Attached = 0;
		int32 Detached = 0;
		int32 SampleDataUpdate = 0;
		int32 FlushWasRequested = 0;

		void OnEvent(EMediaSampleSinkEvent InEvent, const FMediaSampleSinkEventData& InData)
		{
			switch (InEvent)
			{
			case EMediaSampleSinkEvent::Attached: ++Attached; break;
			case EMediaSampleSinkEvent::Detached: ++Detached; break;
			case EMediaSampleSinkEvent::SampleDataUpdate: ++SampleDataUpdate; break;
			case EMediaSampleSinkEvent::FlushWasRequested: ++FlushWasRequested; break;
			default: break;
			}
		}
	};
}

using namespace UE::MediaSampleQueueTests;

constexpr EAutomationTestFlags MediaSampleQueueTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFifoOrderTest, "Media.Samples.Contract.Queue.FifoOrder", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueFifoOrderTest::RunTest(const FString& Parameters)
{
	FMediaBinarySampleQueue Queue;
	FTimedSamplePtr Sample;

	TestFalse(TEXT("Dequeue on an empty queue returns false"), Queue.Dequeue(Sample));
	TestFalse(TEXT("Peek on an empty queue returns false"), Queue.Peek(Sample));
	TestFalse(TEXT("Pop on an empty queue returns false"), Queue.Pop());
	TestFalse(TEXT("A failed Dequeue leaves the output empty"), Sample.IsValid());

	TestTrue(TEXT("Enqueue 1"), Queue.Enqueue(MakeTimed(1, 0, 10)));
	TestTrue(TEXT("Enqueue 2"), Queue.Enqueue(MakeTimed(2, 10, 10)));
	TestTrue(TEXT("Enqueue 3"), Queue.Enqueue(MakeTimed(3, 20, 10)));
	TestEqual(TEXT("Num after three Enqueue calls"), Queue.Num(), 3);

	TestTrue(TEXT("Peek succeeds"), Queue.Peek(Sample));
	TestEqual(TEXT("Peek returns the oldest sample"), IdOf(Sample), 1);
	TestEqual(TEXT("Peek does not remove the sample"), Queue.Num(), 3);

	TArray<TRange<FMediaTimeStamp>> Ranges;
	Queue.GetSampleTimes(Ranges);
	TestEqual(TEXT("GetSampleTimes reports one range per sample"), Ranges.Num(), 3);
	if (Ranges.Num() == 3)
	{
		TestTrue(TEXT("GetSampleTimes keeps queue order and uses time + duration"), Ranges[2] == MsRange(20, 30));
	}

	TestTrue(TEXT("Pop succeeds"), Queue.Pop());
	TestTrue(TEXT("Dequeue succeeds"), Queue.Dequeue(Sample));
	TestEqual(TEXT("Dequeue after Pop returns the second sample"), IdOf(Sample), 2);
	TestTrue(TEXT("Dequeue succeeds"), Queue.Dequeue(Sample));
	TestEqual(TEXT("Dequeue returns the third sample"), IdOf(Sample), 3);
	TestEqual(TEXT("Queue is empty"), Queue.Num(), 0);
	TestFalse(TEXT("Dequeue on the drained queue returns false"), Queue.Dequeue(Sample));
	TestEqual(TEXT("A failed Dequeue does not touch the output"), IdOf(Sample), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueDepthLimitTest, "Media.Samples.Contract.Queue.DepthLimit", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueDepthLimitTest::RunTest(const FString& Parameters)
{
	FMediaBinarySampleQueue Limited(2);
	TestTrue(TEXT("Room for 2"), Limited.CanAcceptSamples(2));
	TestFalse(TEXT("No room for 3"), Limited.CanAcceptSamples(3));
	TestTrue(TEXT("Enqueue 1 of 2"), Limited.Enqueue(MakeTimed(1, 0, 10)));
	TestTrue(TEXT("Enqueue 2 of 2"), Limited.Enqueue(MakeTimed(2, 10, 10)));
	TestFalse(TEXT("CanAcceptSamples is false when full"), Limited.CanAcceptSamples(1));
	TestFalse(TEXT("Enqueue on a full queue is refused"), Limited.Enqueue(MakeTimed(3, 20, 10)));
	TestEqual(TEXT("A refused sample is not stored"), Limited.Num(), 2);
	TestTrue(TEXT("Pop frees a slot"), Limited.Pop());
	TestTrue(TEXT("Enqueue after Pop is accepted"), Limited.Enqueue(MakeTimed(4, 20, 10)));
	TestEqual(TEXT("FIFO order is kept around the limit"), DrainIds(Limited), FString(TEXT("2,4")));

	FMediaBinarySampleQueue Unlimited;
	for (int32 Index = 0; Index < 100; ++Index)
	{
		Unlimited.Enqueue(MakeTimed(Index, Index * 10, 10));
	}
	TestEqual(TEXT("A queue without a limit keeps every sample"), Unlimited.Num(), 100);
	TestTrue(TEXT("A queue without a limit always accepts"), Unlimited.CanAcceptSamples(1000));

	FMediaAudioSampleQueue AudioDefault;
	TestTrue(TEXT("The audio queue default (unsigned -1) means no limit"), AudioDefault.CanAcceptSamples(10000));

	FMediaSamples Samples;
	TestTrue(TEXT("FMediaSamples default video depth accepts 4"), Samples.CanReceiveVideoSamples(FMediaSamples::MaxNumberOfQueuedVideoSamples));
	TestFalse(TEXT("FMediaSamples default video depth refuses 5"), Samples.CanReceiveVideoSamples(FMediaSamples::MaxNumberOfQueuedVideoSamples + 1));
	FMediaSamples Custom(1, 2, 3, 4, 5);
	TestTrue(TEXT("Custom audio depth 1"), Custom.CanReceiveAudioSamples(1) && !Custom.CanReceiveAudioSamples(2));
	TestTrue(TEXT("Custom video depth 2"), Custom.CanReceiveVideoSamples(2) && !Custom.CanReceiveVideoSamples(3));
	TestTrue(TEXT("Custom caption depth 3"), Custom.CanReceiveCaptionSamples(3) && !Custom.CanReceiveCaptionSamples(4));
	TestTrue(TEXT("Custom subtitle depth 4"), Custom.CanReceiveSubtitleSamples(4) && !Custom.CanReceiveSubtitleSamples(5));
	TestTrue(TEXT("Custom metadata depth 5"), Custom.CanReceiveMetadataSamples(5) && !Custom.CanReceiveMetadataSamples(6));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFlushWhileHeldTest, "Media.Samples.Contract.Queue.FlushWhileConsumerHolds", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueFlushWhileHeldTest::RunTest(const FString& Parameters)
{
	FMediaBinarySampleQueue Queue;
	TWeakPtr<IMediaBinarySample, ESPMode::ThreadSafe> WeakHeld;
	TWeakPtr<IMediaBinarySample, ESPMode::ThreadSafe> WeakQueued;
	{
		FTimedSampleRef First = MakeTimed(1, 0, 10);
		FTimedSampleRef Second = MakeTimed(2, 10, 10);
		WeakHeld = First;
		WeakQueued = Second;
		Queue.Enqueue(First);
		Queue.Enqueue(Second);
	}

	// The render side holds the oldest sample while the player flushes (a seek).
	FTimedSamplePtr Held;
	TestTrue(TEXT("Consumer takes the oldest sample"), Queue.Dequeue(Held));
	const uint32 FlushCountBefore = Queue.GetFlushCount();
	Queue.RequestFlush();

	TestEqual(TEXT("Flush counter goes up by one"), Queue.GetFlushCount(), FlushCountBefore + 1);
	TestEqual(TEXT("Flush empties the queue"), Queue.Num(), 0);
	TestTrue(TEXT("The sample held by the consumer stays alive"), WeakHeld.IsValid());
	TestEqual(TEXT("The held sample keeps its data"), IdOf(Held), 1);
	TestFalse(TEXT("The flushed sample is released at once (no leak)"), WeakQueued.IsValid());

	Held.Reset();
	TestFalse(TEXT("The held sample is freed when the consumer lets go"), WeakHeld.IsValid());

	// A sample that arrives after the flush is served normally.
	Queue.Enqueue(MakeTimed(3, 100, 10));
	FTimedSamplePtr After;
	TestTrue(TEXT("Dequeue after flush"), Queue.Dequeue(After));
	TestEqual(TEXT("Only the post-flush sample is returned"), IdOf(After), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFetchBestTest, "Media.Samples.Contract.Queue.FetchBestLargestOverlap", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueFetchBestTest::RunTest(const FString& Parameters)
{
	{
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 0, 10));
		Queue.Enqueue(MakeTimed(1, 10, 10));
		Queue.Enqueue(MakeTimed(2, 20, 10));
		Queue.Enqueue(MakeTimed(3, 30, 10));

		FTimedSamplePtr Out;
		const EMediaSampleQueueFetchResult Result = Queue.FetchBestSampleForTimeRange(MsRange(12, 25), Out, false, false);
		TestTrue(TEXT("A sample is found"), Result == EMediaSampleQueueFetchResult::Found);
		TestEqual(TEXT("The sample with the largest overlap (8 ms against 5 ms) wins"), IdOf(Out), 1);
		TestEqual(TEXT("The older sample before the range is purged and counted"), Queue.GetNumDroppedSamples(false), 1u);
		TestEqual(TEXT("Later samples stay queued in order"), DrainIds(Queue), FString(TEXT("2,3")));
	}
	{
		// Equal overlap: the newest sample wins, the older candidate is dropped.
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 0, 10));
		Queue.Enqueue(MakeTimed(1, 10, 10));
		FTimedSamplePtr Out;
		Queue.FetchBestSampleForTimeRange(MsRange(5, 15), Out, false, false);
		TestEqual(TEXT("On equal overlap the newer sample wins"), IdOf(Out), 1);
		TestEqual(TEXT("The skipped candidate counts as dropped"), Queue.GetNumDroppedSamples(true), 1u);
		TestEqual(TEXT("GetNumDroppedSamples(true) clears the counter"), Queue.GetNumDroppedSamples(false), 0u);
		TestEqual(TEXT("Queue is empty"), Queue.Num(), 0);
	}
	{
		// Out-of-order data in the non-consistent mode: only the samples up to the best one are removed.
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 10, 10));
		Queue.Enqueue(MakeTimed(1, 0, 4));
		Queue.Enqueue(MakeTimed(2, 20, 10));
		FTimedSamplePtr Out;
		Queue.FetchBestSampleForTimeRange(MsRange(10, 20), Out, false, false);
		TestEqual(TEXT("Full coverage sample is returned"), IdOf(Out), 0);
		TestEqual(TEXT("The sample after the range stays"), DrainIds(Queue), FString(TEXT("1,2")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFetchGapTest, "Media.Samples.Contract.Queue.FetchGapAndPurge", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueFetchGapTest::RunTest(const FString& Parameters)
{
	{
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 0, 10));
		Queue.Enqueue(MakeTimed(1, 30, 10));
		FTimedSamplePtr Out;
		const EMediaSampleQueueFetchResult Result = Queue.FetchBestSampleForTimeRange(MsRange(12, 25), Out, false, false);
		TestTrue(TEXT("A range inside a gap finds nothing"), Result == EMediaSampleQueueFetchResult::None);
		TestFalse(TEXT("No sample is returned"), Out.IsValid());
		TestEqual(TEXT("The sample before the gap is purged"), Queue.GetNumDroppedSamples(false), 1u);
		TestEqual(TEXT("The sample after the gap stays"), DrainIds(Queue), FString(TEXT("1")));
	}
	{
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 0, 10));
		Queue.Enqueue(MakeTimed(1, 10, 10));
		FTimedSamplePtr Out;
		const EMediaSampleQueueFetchResult Result = Queue.FetchBestSampleForTimeRange(MsRange(40, 50), Out, false, false);
		TestTrue(TEXT("All samples older than the range: PurgedToEmpty"), Result == EMediaSampleQueueFetchResult::PurgedToEmpty);
		TestEqual(TEXT("Both samples are dropped"), Queue.GetNumDroppedSamples(false), 2u);
		TestEqual(TEXT("Queue is empty"), Queue.Num(), 0);
		const EMediaSampleQueueFetchResult Again = Queue.FetchBestSampleForTimeRange(MsRange(40, 50), Out, false, false);
		TestTrue(TEXT("An already empty queue reports None, not PurgedToEmpty"), Again == EMediaSampleQueueFetchResult::None);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFetchConsistentTest, "Media.Samples.Contract.Queue.FetchConsistentWaitsForCoverage", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueFetchConsistentTest::RunTest(const FString& Parameters)
{
	{
		// [0,10) covers 6 ms of [4,14); a later sample could cover at most 4 ms, so this one is final.
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 0, 10));
		FTimedSamplePtr Out;
		TestTrue(TEXT("Best possible sample is returned at once"), Queue.FetchBestSampleForTimeRange(MsRange(4, 14), Out, false, true) == EMediaSampleQueueFetchResult::Found);
		TestEqual(TEXT("Sample 0 returned"), IdOf(Out), 0);
	}
	{
		// [0,10) covers 4 ms of [6,16); a later sample could cover 6 ms, so the queue waits.
		FMediaBinarySampleQueue Queue;
		Queue.Enqueue(MakeTimed(0, 0, 10));
		FTimedSamplePtr Out;
		TestTrue(TEXT("Consistent mode waits for a better sample"), Queue.FetchBestSampleForTimeRange(MsRange(6, 16), Out, false, true) == EMediaSampleQueueFetchResult::None);
		TestEqual(TEXT("The candidate stays queued"), Queue.Num(), 1);
		Queue.Enqueue(MakeTimed(1, 10, 10));
		TestTrue(TEXT("The better sample is found"), Queue.FetchBestSampleForTimeRange(MsRange(6, 16), Out, false, true) == EMediaSampleQueueFetchResult::Found);
		TestEqual(TEXT("Sample 1 (6 ms coverage) is returned"), IdOf(Out), 1);
		TestEqual(TEXT("The weaker candidate counts as dropped"), Queue.GetNumDroppedSamples(false), 1u);
		TestEqual(TEXT("Queue is empty"), Queue.Num(), 0);
	}
	return true;
}

// Disabled: the current code asserts on this input, which stops the test run. Enable this test when the code is fixed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFetchConsistentOutOfOrderTest, "Media.Samples.Contract.Queue.FetchConsistentOutOfOrder", MediaSampleQueueTestFlags | EAutomationTestFlags::Disabled)
bool FMediaSamplesQueueFetchConsistentOutOfOrderTest::RunTest(const FString& Parameters)
{
	// A decoder delivers one stale sample out of order (after a seek or a reordering bug upstream).
	// Sample 0 [8,12) partly covers [10,20), sample 1 [0,4) is stale and arrives after it, sample 2 [12,22) is the best fit.
	// The non-consistent path handles this data; the consistent path must handle it too, and not assert.
	FMediaBinarySampleQueue Queue;
	Queue.Enqueue(MakeTimed(0, 8, 4));
	Queue.Enqueue(MakeTimed(1, 0, 4));
	Queue.Enqueue(MakeTimed(2, 12, 10));

	FTimedSamplePtr Out;
	const EMediaSampleQueueFetchResult Result = Queue.FetchBestSampleForTimeRange(MsRange(10, 20), Out, false, true);
	TestTrue(TEXT("A sample is found"), Result == EMediaSampleQueueFetchResult::Found);
	TestEqual(TEXT("The sample with the best coverage is returned"), IdOf(Out), 2);
	TestEqual(TEXT("The weaker and the stale sample are dropped"), Queue.GetNumDroppedSamples(false), 2u);
	TestEqual(TEXT("Queue is empty"), Queue.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueFetchReverseTest, "Media.Samples.Contract.Queue.FetchReverse", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueFetchReverseTest::RunTest(const FString& Parameters)
{
	// In reverse playback the queue still runs in index order, but times go down.
	FMediaBinarySampleQueue Queue;
	Queue.Enqueue(MakeTimed(0, 30, 10));
	Queue.Enqueue(MakeTimed(1, 20, 10));
	Queue.Enqueue(MakeTimed(2, 10, 10));
	Queue.Enqueue(MakeTimed(3, 0, 10));

	FTimedSamplePtr Out;
	TestTrue(TEXT("Found in reverse"), Queue.FetchBestSampleForTimeRange(MsRange(15, 28), Out, true, false) == EMediaSampleQueueFetchResult::Found);
	TestEqual(TEXT("Largest overlap in reverse (8 ms against 5 ms)"), IdOf(Out), 1);
	TestEqual(TEXT("The sample already passed in reverse (later time) is purged"), Queue.GetNumDroppedSamples(false), 1u);
	TestEqual(TEXT("Samples still ahead in reverse stay"), Queue.Num(), 2);

	TestTrue(TEXT("Reverse consistent fetch"), Queue.FetchBestSampleForTimeRange(MsRange(8, 18), Out, true, true) == EMediaSampleQueueFetchResult::Found);
	TestEqual(TEXT("Reverse consistent returns [10,20) (8 ms, nothing better can follow)"), IdOf(Out), 2);

	TestTrue(TEXT("Reverse discard of the rest"), Queue.Discard(MsRange(0, 10), true));
	TestEqual(TEXT("Queue is empty"), Queue.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueLoopOrderTest, "Media.Samples.Contract.Queue.LoopIndexOrder", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueLoopOrderTest::RunTest(const FString& Parameters)
{
	// After a loop the range is in loop 1. A sample from the end of loop 0 is older in playback order, even with a larger time.
	FMediaBinarySampleQueue Queue;
	Queue.Enqueue(MakeTimed(0, 90, 10, 0, 0));
	Queue.Enqueue(MakeTimed(1, 0, 10, 0, 1));
	Queue.Enqueue(MakeTimed(2, 10, 10, 0, 1));

	FTimedSamplePtr Out;
	const TRange<FMediaTimeStamp> Range(Ms(0, 0, 1), Ms(10, 0, 1));
	TestTrue(TEXT("Found in loop 1"), Queue.FetchBestSampleForTimeRange(Range, Out, false, false) == EMediaSampleQueueFetchResult::Found);
	TestEqual(TEXT("The loop 1 sample is returned, not the one with time 90 ms"), IdOf(Out), 1);
	TestEqual(TEXT("The loop 0 sample is purged as old"), Queue.GetNumDroppedSamples(false), 1u);
	TestEqual(TEXT("The next loop 1 sample stays"), DrainIds(Queue), FString(TEXT("2")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueDiscardPurgeTest, "Media.Samples.Contract.Queue.DiscardAndPurgeOutdated", MediaSampleQueueTestFlags)
bool FMediaSamplesQueueDiscardPurgeTest::RunTest(const FString& Parameters)
{
	{
		FMediaBinarySampleQueue Queue;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			Queue.Enqueue(MakeTimed(Index, Index * 10, 10));
		}
		TestFalse(TEXT("Discard of a range with no sample returns false"), Queue.Discard(MsRange(100, 200), false));
		TestEqual(TEXT("Nothing removed"), Queue.Num(), 4);
		TestTrue(TEXT("Discard of [12,25)"), Queue.Discard(MsRange(12, 25), false));
		TestEqual(TEXT("Two overlapping samples counted as dropped"), Queue.GetNumDroppedSamples(true), 2u);
		TestEqual(TEXT("Discard keeps the samples outside the range"), DrainIds(Queue), FString(TEXT("0,3")));
	}
	{
		FMediaBinarySampleQueue Queue;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			Queue.Enqueue(MakeTimed(Index, Index * 10, 10));
		}
		// Reference 30 ms, max age 15 ms: [20,30) is 10 ms old (kept), [10,20) brings it to 20 ms (too old) so 0 and 1 go.
		TestEqual(TEXT("Two outdated samples purged"), Queue.PurgeOutdatedSamples(Ms(30), false, FTimespan::FromMilliseconds(15.0)), 2u);
		TestEqual(TEXT("Purge counts dropped samples"), Queue.GetNumDroppedSamples(false), 2u);
		TestEqual(TEXT("Recent samples stay"), DrainIds(Queue), FString(TEXT("2,3")));
		TestEqual(TEXT("Purge on an empty queue"), Queue.PurgeOutdatedSamples(Ms(30), false, FTimespan::Zero()), 0u);
	}
	{
		FMediaBinarySampleQueue Queue;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			Queue.Enqueue(MakeTimed(Index, 30 - Index * 10, 10));
		}
		// Reverse: reference 0 ms, samples with larger times are behind the playhead.
		TestEqual(TEXT("Reverse purge"), Queue.PurgeOutdatedSamples(Ms(0), true, FTimespan::FromMilliseconds(15.0)), 2u);
		TestEqual(TEXT("Reverse purge keeps the samples nearest the playhead"), DrainIds(Queue), FString(TEXT("2,3")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesSequenceGateTest, "Media.Samples.Contract.MediaSamples.SequenceIndexGate", MediaSampleQueueTestFlags)
bool FMediaSamplesSequenceGateTest::RunTest(const FString& Parameters)
{
	FMediaSamples Samples(8, 8, 8, 8, 8);
	Samples.AddMetadata(MakeTimed(0, 0, 10, 0));
	Samples.AddMetadata(MakeTimed(1, 10, 10, 0));
	Samples.AddMetadata(MakeTimed(2, 0, 10, 1));
	Samples.AddAudio(MakeAudio(10, 0, 10, 0));
	Samples.AddAudio(MakeAudio(11, 0, 10, 1));

	// A seek starts sequence 1: everything older must go, and late samples of sequence 0 must not get in.
	Samples.SetMinExpectedNextSequenceIndex(1);
	TestEqual(TEXT("Metadata of the old sequence is purged"), Samples.NumMetadataSamples(), 1);
	TestEqual(TEXT("Audio of the old sequence is purged"), Samples.NumAudioSamples(), 1);
	TestEqual(TEXT("Purged samples count as dropped"), Samples.GetNumDroppedMetadataSamples(false), 2u);
	Samples.AddMetadata(MakeTimed(3, 20, 10, 0));
	TestEqual(TEXT("A late sample of the old sequence is refused"), Samples.NumMetadataSamples(), 1);
	Samples.AddMetadata(MakeTimed(4, 10, 10, 1));
	TestEqual(TEXT("A sample of the new sequence is accepted"), Samples.NumMetadataSamples(), 2);

	FTimedSamplePtr Out;
	TestTrue(TEXT("Fetch by time in sequence 1"), Samples.FetchMetadata(TRange<FMediaTimeStamp>(Ms(0, 1, 0), Ms(10, 1, 0)), Out));
	TestEqual(TEXT("First sample of sequence 1"), IdOf(Out), 2);

	Samples.SetMinExpectedNextSequenceIndex(TOptional<int32>());
	Samples.AddMetadata(MakeTimed(5, 0, 10, 0));
	TestEqual(TEXT("Without a gate, sequence 0 is accepted again"), Samples.NumMetadataSamples(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesLegacyFetchTest, "Media.Samples.Contract.MediaSamples.FetchByTimeAndFlush", MediaSampleQueueTestFlags)
bool FMediaSamplesLegacyFetchTest::RunTest(const FString& Parameters)
{
	FMediaSamples Samples(8, 8, 8, 8, 8);
	Samples.AddMetadata(MakeTimed(0, 20, 10));
	Samples.AddMetadata(MakeTimed(1, 30, 10));
	Samples.AddAudio(MakeAudio(10, 20, 10));

	FTimedSamplePtr Out;
	const TRange<FTimespan> Early(FTimespan::FromMilliseconds(0.0), FTimespan::FromMilliseconds(20.0));
	TestFalse(TEXT("A range that ends where the head starts does not fetch it"), Samples.FetchMetadata(Early, Out));
	TestFalse(TEXT("No sample returned"), Out.IsValid());
	TestEqual(TEXT("A sample outside the range is not consumed"), Samples.NumMetadataSamples(), 2);

	const TRange<FTimespan> Hit(FTimespan::FromMilliseconds(25.0), FTimespan::FromMilliseconds(35.0));
	TestTrue(TEXT("The head sample overlapping the range is fetched"), Samples.FetchMetadata(Hit, Out));
	TestEqual(TEXT("Head sample returned"), IdOf(Out), 0);
	TestEqual(TEXT("Fetch consumes the sample"), Samples.NumMetadataSamples(), 1);

	TSharedPtr<IMediaAudioSample, ESPMode::ThreadSafe> Audio;
	TestTrue(TEXT("Audio fetch by media time stamp"), Samples.FetchAudio(MsRange(25, 26), Audio));
	TestEqual(TEXT("Audio sample returned"), Audio.IsValid() ? static_cast<FFakeAudioSample*>(Audio.Get())->Id : -1, 10);

	TArray<TRange<FMediaTimeStamp>> Ranges;
	Samples.AddAudio(MakeAudio(11, 30, 10));
	TestTrue(TEXT("PeekAudioSampleTimeRanges sees the queued audio"), Samples.PeekAudioSampleTimeRanges(Ranges));
	TestEqual(TEXT("One audio range left"), Ranges.Num(), 1);
	if (Ranges.Num() == 1)
	{
		TestTrue(TEXT("Audio range is [30,40)"), Ranges[0] == MsRange(30, 40));
	}

	Samples.FlushSamples();
	TestEqual(TEXT("Flush empties metadata"), Samples.NumMetadataSamples(), 0);
	TestEqual(TEXT("Flush empties audio"), Samples.NumAudioSamples(), 0);
	Ranges.Reset();
	TestFalse(TEXT("No audio range after flush"), Samples.PeekAudioSampleTimeRanges(Ranges));
	TestTrue(TEXT("The sample fetched before the flush stays valid"), Out.IsValid() && IdOf(Out) == 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesAudioTimeFlushTest, "Media.Samples.Contract.AudioQueue.FlushInvalidatesAudioTime", MediaSampleQueueTestFlags)
bool FMediaSamplesAudioTimeFlushTest::RunTest(const FString& Parameters)
{
	FMediaAudioSampleQueue Queue;
	TestFalse(TEXT("No audio time at start"), Queue.GetAudioTime().IsValid());
	Queue.SetAudioTime(FMediaTimeStampSample(Ms(100), 1.0));
	TestTrue(TEXT("Audio time is set"), Queue.GetAudioTime().IsValid());

	// Interleaving, written as explicit steps on one thread:
	// 1. the audio render thread reads the flush count, 2. the player flushes (seek),
	// 3. the render thread reports the time of audio it played before the flush.
	const uint32 RenderSeenFlushCount = Queue.GetFlushCount();
	Queue.Enqueue(MakeAudio(0, 100, 10));
	Queue.RequestFlush();
	TestFalse(TEXT("Flush invalidates the audio time"), Queue.GetAudioTime().IsValid());
	TestEqual(TEXT("Flush empties the audio queue"), Queue.Num(), 0);
	Queue.SetAudioTimeIfEqualFlushCount(FMediaTimeStampSample(Ms(110), 2.0), RenderSeenFlushCount);
	TestFalse(TEXT("A time from before the flush is ignored"), Queue.GetAudioTime().IsValid());

	Queue.SetAudioTimeIfEqualFlushCount(FMediaTimeStampSample(Ms(5000), 3.0), Queue.GetFlushCount());
	TestTrue(TEXT("A time with the current flush count is taken"), Queue.GetAudioTime().TimeStamp == Ms(5000));
	Queue.InvalidateAudioTime();
	TestFalse(TEXT("InvalidateAudioTime clears it"), Queue.GetAudioTime().IsValid());

	TestEqual(TEXT("Channel count unknown at start"), Queue.GetNumberOfOutputChannels(), 0);
	Queue.SetNumberOfOutputChannels(6);
	TestEqual(TEXT("Channel count is stored"), Queue.GetNumberOfOutputChannels(), 6);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesSinkOverflowTest, "Media.Samples.Contract.Sink.OverflowPolicy", MediaSampleQueueTestFlags)
bool FMediaSamplesSinkOverflowTest::RunTest(const FString& Parameters)
{
	TSharedRef<FMediaBinarySampleQueue, ESPMode::ThreadSafe> Small = MakeShared<FMediaBinarySampleQueue, ESPMode::ThreadSafe>(1);
	TSharedRef<FMediaBinarySampleQueue, ESPMode::ThreadSafe> Large = MakeShared<FMediaBinarySampleQueue, ESPMode::ThreadSafe>();
	FSinkEventCounter SmallEvents;
	FSinkEventCounter LargeEvents;
	Small->OnMediaSampleSinkEvent().AddRaw(&SmallEvents, &FSinkEventCounter::OnEvent);
	Large->OnMediaSampleSinkEvent().AddRaw(&LargeEvents, &FSinkEventCounter::OnEvent);

	FMediaBinarySampleSinks Sinks;
	Sinks.Add(Small);
	Sinks.Add(Large);

	TestTrue(TEXT("First sample fits every sink"), Sinks.Enqueue(MakeTimed(0, 0, 10)));
	TestFalse(TEXT("Second sample overflows the small sink"), Sinks.Enqueue(MakeTimed(1, 10, 10)));
	TestEqual(TEXT("The full sink keeps only the first sample"), Small->Num(), 1);
	TestEqual(TEXT("The other sink still gets every sample"), Large->Num(), 2);
	TestEqual(TEXT("SampleDataUpdate only for samples taken (small)"), SmallEvents.SampleDataUpdate, 1);
	TestEqual(TEXT("SampleDataUpdate for each sample (large)"), LargeEvents.SampleDataUpdate, 2);
	TestEqual(TEXT("The kept sample in the small sink is the oldest"), DrainIds(*Small), FString(TEXT("0")));

	Small->OnMediaSampleSinkEvent().RemoveAll(&SmallEvents);
	Large->OnMediaSampleSinkEvent().RemoveAll(&LargeEvents);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesSinkLifetimeTest, "Media.Samples.Contract.Sink.ExpiredSinksAndFlush", MediaSampleQueueTestFlags)
bool FMediaSamplesSinkLifetimeTest::RunTest(const FString& Parameters)
{
	TSharedRef<FMediaBinarySampleQueue, ESPMode::ThreadSafe> Kept = MakeShared<FMediaBinarySampleQueue, ESPMode::ThreadSafe>();
	TSharedPtr<FMediaBinarySampleQueue, ESPMode::ThreadSafe> Dropped = MakeShared<FMediaBinarySampleQueue, ESPMode::ThreadSafe>();
	FSinkEventCounter KeptEvents;
	Kept->OnMediaSampleSinkEvent().AddRaw(&KeptEvents, &FSinkEventCounter::OnEvent);

	FMediaBinarySampleSinks Sinks;
	Sinks.Add(Kept);
	Sinks.Add(Kept);
	TestEqual(TEXT("Adding the same sink twice keeps one entry"), Sinks.Num(), 1);
	TestEqual(TEXT("Attached is sent once"), KeptEvents.Attached, 1);
	Sinks.Add(Dropped.ToSharedRef());
	TestEqual(TEXT("Two sinks"), Sinks.Num(), 2);

	// The consumer goes away without detaching. Its weak entry must not keep it alive or crash delivery.
	TWeakPtr<FMediaBinarySampleQueue, ESPMode::ThreadSafe> WeakDropped = Dropped;
	Dropped.Reset();
	TestFalse(TEXT("The sink list does not keep a consumer alive"), WeakDropped.IsValid());
	TestTrue(TEXT("Enqueue with an expired sink succeeds"), Sinks.Enqueue(MakeTimed(0, 0, 10)));
	TestEqual(TEXT("The expired sink is removed during Enqueue"), Sinks.Num(), 1);
	TestEqual(TEXT("The live sink got the sample"), Kept->Num(), 1);

	Sinks.Flush(nullptr);
	TestEqual(TEXT("Flush flushes the sink"), Kept->Num(), 0);
	TestEqual(TEXT("Flush counter of the sink"), Kept->GetFlushCount(), 1u);
	TestEqual(TEXT("FlushWasRequested is sent"), KeptEvents.FlushWasRequested, 1);

	Sinks.Remove(Kept);
	TestEqual(TEXT("Remove detaches"), KeptEvents.Detached, 1);
	TestTrue(TEXT("No sink left"), Sinks.IsEmpty());
	Sinks.Remove(Kept);
	TestEqual(TEXT("A second Remove sends no event"), KeptEvents.Detached, 1);
	Kept->OnMediaSampleSinkEvent().RemoveAll(&KeptEvents);

	// The primary audio sink is the first live one.
	TSharedPtr<FMediaAudioSampleQueue, ESPMode::ThreadSafe> FirstAudio = MakeShared<FMediaAudioSampleQueue, ESPMode::ThreadSafe>();
	TSharedRef<FMediaAudioSampleQueue, ESPMode::ThreadSafe> SecondAudio = MakeShared<FMediaAudioSampleQueue, ESPMode::ThreadSafe>();
	FMediaAudioSampleSinks AudioSinks;
	TestFalse(TEXT("No primary audio sink when empty"), AudioSinks.GetPrimaryAudioSink().IsValid());
	AudioSinks.Add(FirstAudio.ToSharedRef());
	AudioSinks.Add(SecondAudio);
	TestTrue(TEXT("Primary audio sink is the first one"), AudioSinks.GetPrimaryAudioSink().Get() == FirstAudio.Get());
	FirstAudio.Reset();
	TestTrue(TEXT("After the first expires, the next one is primary"), AudioSinks.GetPrimaryAudioSink().Get() == &SecondAudio.Get());
	TestEqual(TEXT("Expired audio sink is cleaned up"), AudioSinks.Num(), 1);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
