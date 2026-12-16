// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IMediaBinarySample.h"
#include "IMediaTimeSource.h"
#include "MediaSampleQueue.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include <atomic>

namespace UE::MediaSampleQueueStressTests
{
	std::atomic<int32> LiveSamples { 0 };

	/** Binary sample with an increasing serial number; counts live instances to find leaks. */
	class FSerialSample : public IMediaBinarySample
	{
	public:
		explicit FSerialSample(int64 InSerial)
			: Serial(InSerial)
		{
			++LiveSamples;
		}
		virtual ~FSerialSample()
		{
			--LiveSamples;
		}

		virtual const void* GetData() override { return &Serial; }
		virtual FTimespan GetDuration() const override { return FTimespan::FromMilliseconds(1.0); }
		virtual uint32 GetSize() const override { return sizeof(Serial); }
		virtual FMediaTimeStamp GetTime() const override { return FMediaTimeStamp(FTimespan::FromMilliseconds((double)Serial)); }

		int64 Serial;
	};
}

using namespace UE::MediaSampleQueueStressTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesQueueStressTest, "Media.Samples.Contract.Queue.Stress.ProducerConsumerFlush", EAutomationTestFlags::EditorContext | EAutomationTestFlags::StressFilter)
bool FMediaSamplesQueueStressTest::RunTest(const FString& Parameters)
{
	LiveSamples = 0;
	{
		FMediaBinarySampleQueue Queue(16);
		std::atomic<bool> bStop { false };
		std::atomic<int32> OrderErrors { 0 };
		std::atomic<int64> NumConsumed { 0 };
		constexpr double RunSeconds = 2.0;

		// Producer: increasing serials, retries when the queue is full.
		TFuture<void> Producer = Async(EAsyncExecution::Thread, [&Queue, &bStop]()
		{
			int64 Serial = 0;
			while (!bStop)
			{
				if (Queue.CanAcceptSamples(1))
				{
					Queue.Enqueue(MakeShared<FSerialSample, ESPMode::ThreadSafe>(Serial));
					++Serial;
				}
				else
				{
					FPlatformProcess::Yield();
				}
			}
		});

		// Consumer: serials must never go back, whatever the flushes remove.
		TFuture<void> Consumer = Async(EAsyncExecution::Thread, [&Queue, &bStop, &OrderErrors, &NumConsumed]()
		{
			int64 LastSerial = -1;
			TSharedPtr<IMediaBinarySample, ESPMode::ThreadSafe> Sample;
			while (!bStop)
			{
				if (Queue.Dequeue(Sample))
				{
					const int64 Serial = static_cast<FSerialSample*>(Sample.Get())->Serial;
					if (Serial <= LastSerial)
					{
						++OrderErrors;
					}
					LastSerial = Serial;
					++NumConsumed;
					Sample.Reset();
				}
				else
				{
					FPlatformProcess::Yield();
				}
			}
		});

		// This thread flushes, like a seek on the game thread.
		const double EndTime = FPlatformTime::Seconds() + RunSeconds;
		uint32 NumFlushes = 0;
		while (FPlatformTime::Seconds() < EndTime)
		{
			FPlatformProcess::Sleep(0.002f);
			Queue.RequestFlush();
			++NumFlushes;
		}
		bStop = true;
		Producer.Wait();
		Consumer.Wait();

		TestEqual(TEXT("Samples never come out of order"), OrderErrors.load(), 0);
		TestTrue(TEXT("The consumer received samples"), NumConsumed.load() > 0);
		TestEqual(TEXT("Every flush is counted"), Queue.GetFlushCount(), NumFlushes);
		TestTrue(TEXT("The depth limit holds"), Queue.Num() <= 16);
		Queue.RequestFlush();
		TestEqual(TEXT("After a final flush no sample is alive"), LiveSamples.load(), 0);
	}
	TestEqual(TEXT("No sample leaks"), LiveSamples.load(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
