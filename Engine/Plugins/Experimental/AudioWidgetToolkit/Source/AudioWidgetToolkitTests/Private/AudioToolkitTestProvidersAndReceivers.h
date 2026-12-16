// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Ticker.h"
#include "DataProviders/AudioDataProviderBase.h"
#include "DataProviders/AudioToolkitValueProvider.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/AudioThreadSafeDataRangeReceiver.h"
#include "Interfaces/AudioThreadSafeDataReceiver.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Interfaces/IAudioSampleSource.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"

namespace UE::Audio::WidgetToolkit::Tests
{
	using FWindowView = FAudioToolkitFixedSampledSequenceView;

	// The samples provider ticks on the core ticker and tests run between engine ticks, so each pass is pumped manually.
	// Safe here because automation tests execute from the engine loop, never from inside a core ticker delegate.
	inline void PumpProviderTick()
	{
		FTSTicker::GetCoreTicker().Tick(0.001f);
	}

	// Feeds known interleaved samples to a samples provider, one queued chunk per PopAudio, so a test decides what each tick reads.
	class FTestSampleSource final : public IAudioSampleSource
	{
	public:
		FTestSampleSource(const int32 InNumChannels, const int32 InSampleRate)
			: NumChannels(InNumChannels)
			, SampleRate(InSampleRate)
		{
		}

		// Queues InSamples as one chunk, read whole by one PopAudio after every chunk queued before it.
		void QueueChunk(const TConstArrayView<float> InSamples)
		{
			Chunks.Emplace(InSamples.GetData(), InSamples.Num());
		}

		// Splits InSamples into consecutive chunks, cycling through InChunkSizesFrames; the last chunk takes what is left.
		void QueueInChunks(const TConstArrayView<float> InSamples, const TConstArrayView<int32> InChunkSizesFrames)
		{
			check(!InChunkSizesFrames.IsEmpty() && NumChannels > 0);

			int32 Offset = 0;
			int32 SizeIndex = 0;

			while (Offset < InSamples.Num())
			{
				const int32 ChunkSizeSamples = FMath::Max(1, InChunkSizesFrames[SizeIndex % InChunkSizesFrames.Num()]) * NumChannels;
				const int32 NumChunkSamples = FMath::Min(ChunkSizeSamples, InSamples.Num() - Offset);

				QueueChunk(InSamples.Slice(Offset, NumChunkSamples));

				Offset += NumChunkSamples;
				++SizeIndex;
			}
		}

		// The provider picks the new format up at its next tick; chunks still queued are read in it.
		void SetFormat(const int32 InNumChannels, const int32 InSampleRate)
		{
			NumChannels = InNumChannels;
			SampleRate = InSampleRate;
		}

		// Restarts capture in the same format; the provider picks it up at its next tick, and chunks still queued count as restarted audio.
		void RestartCapture()
		{
			++DiscontinuityCount;
		}

		int32 GetNumQueuedChunks() const { return Chunks.Num(); }

		// IAudioSampleSource interface overrides
		virtual int32 PopAudio(TArray<float>& OutSamples) override
		{
			if (Chunks.IsEmpty())
			{
				return 0;
			}

			OutSamples = Chunks[0];
			Chunks.RemoveAt(0);

			return OutSamples.Num();
		}

		virtual int32 GetNumChannels() const override { return NumChannels; }
		virtual int32 GetSampleRate() const override { return SampleRate; }
		virtual uint32 GetDiscontinuityCount() const override { return DiscontinuityCount; }

	private:
		TArray<TArray<float>> Chunks;

		int32 NumChannels = 0;
		int32 SampleRate = 0;
		uint32 DiscontinuityCount = 0;
	};

	// Records a copy of every view delivered with its format, so a test can check what a stream receiver was given.
	// Thread-safe so the same recorder serves the inline and the cross-thread stream registrations.
	class FRecordingSamplesReceiver final : public TAudioThreadSafeDataReceiver<FWindowView>
	{
	public:
		struct FDelivery
		{
			TArray<float> Samples;
			uint32 NumDimensions = 0;
			uint32 SampleRate = 0;
		};

		virtual void SetData(const FWindowView& InData) override
		{
			Deliveries.Add(FDelivery{
				.Samples       = TArray<float>(InData.SampleData.GetData(), InData.SampleData.Num()),
				.NumDimensions = InData.NumDimensions,
				.SampleRate    = InData.SampleRate });

			if (OnSetData.IsSet())
			{
				OnSetData();
			}
		}

		// Every delivered sample, joined in delivery order.
		TArray<float> JoinSamples() const
		{
			TArray<float> Joined;

			for (const FDelivery& Delivery : Deliveries)
			{
				Joined.Append(Delivery.Samples);
			}

			return Joined;
		}

		int32 CountEmptyDeliveries() const
		{
			return Deliveries.FilterByPredicate([](const FDelivery& InDelivery) { return InDelivery.Samples.IsEmpty(); }).Num();
		}

		// Reads the inbox until a read applies nothing, so a reset and the samples queued behind it both land.
		void ReadInboxUntilEmpty()
		{
			int32 NumDeliveriesBefore = 0;

			do
			{
				NumDeliveriesBefore = Deliveries.Num();
				ReadLatestFromInbox();
			}
			while (Deliveries.Num() > NumDeliveriesBefore);
		}

		TArray<FDelivery> Deliveries;

		// Runs after each delivery is recorded, so a test can act from inside SetData.
		TFunction<void()> OnSetData;
	};

	// Records every value delivered through SetData, so a test can assert on the delivery sequence.
	class FRecordingReceiver final : public TAudioThreadSafeDataReceiver<float>
	{
	public:
		virtual void SetData(const float& InData) override
		{
			Received.Add(InData);
		}

		TArray<float> Received;
	};

	// Value provider that also exposes its registered receiver count, so tests can assert on registration bookkeeping.
	class FTestValueProvider final : public TAudioToolkitValueProvider<float>
	{
	public:
		int32 GetNumReceivers() const { return Receivers.Num(); }
	};

	// Records the sample count of every window delivered, and can move its own view window to trigger a resize.
	class FRecordingWindowReceiver final : public TAudioThreadSafeDataRangeReceiver<FWindowView>
	{
	public:
		virtual void SetData(const FWindowView& InData) override
		{
			ReceivedSampleCounts.Add(InData.SampleData.Num());
			ReceivedWindows.Add(TArray<float>(InData.SampleData.GetData(), InData.SampleData.Num()));
		}

		// IAudioDataRangeReceiver interface overrides
		virtual FOnViewRequestChanged& OnViewRequestChanged() override { return ViewRequestChangedDelegate; }

		// The provider's domain is ms relative to now; the test double always requests a trailing window.
		FAudioToolkitViewRequest GetViewRequest() const
		{
			FAudioToolkitViewRequest ViewRequest;
			ViewRequest.ViewRange = { -DesiredWindowMs, 0.0 };
			ViewRequest.MaxViewRange = { -MaxWindowMs, 0.0 };

			return ViewRequest;
		}

		void SetDesiredWindowMs(const float InWindowMs)
		{
			DesiredWindowMs = InWindowMs;

			ViewRequestChangedDelegate.Broadcast(GetViewRequest());
		}

		TArray<int32> ReceivedSampleCounts;

		// A copy of each delivered window's samples, so a test can assert on values as well as counts.
		TArray<TArray<float>> ReceivedWindows;

		float DesiredWindowMs = 50.0f;
		float MaxWindowMs = 500.0f;

	private:
		FOnViewRequestChanged ViewRequestChangedDelegate;
	};

	// Range provider with a public delivery pass and a one-sample-per-millisecond inbox sizing rule.
	class FTestRangeProvider final : public TAudioDataRangeProviderBase<FWindowView>
	{
	public:
		FTestRangeProvider()
			: TAudioDataRangeProviderBase<FWindowView>(FAudioToolkitViewRange{ -50.0, 0.0 })
		{
		}

		void Deliver(const FWindowView& InView)
		{
			ForEachLiveReceiver([this, &InView](IAudioDataReceiver<FWindowView>& InReceiver, const TAudioDataRangeReceiverEntry<FWindowView>& InEntry)
			{
				DeliverToReceiver(InReceiver, InEntry, InView);
			});
		}

		int32 GetNumReceivers() const { return Receivers.Num(); }

		// Returns the length of the range resolved for a receiver, or -1 when it is not registered.
		float GetDeliveredWindowMsFor(const IAudioDataReceiver<FWindowView>* InReceiver)
		{
			const TAudioDataRangeReceiverEntry<FWindowView>* const Entry = FindEntry(InReceiver);

			return Entry ? static_cast<float>(Entry->DeliveredRange.Length()) : -1.0f;
		}

		// Returns the full range resolved for a receiver, or an empty range when it is not registered.
		FAudioToolkitViewRange GetDeliveredRangeFor(const IAudioDataReceiver<FWindowView>* InReceiver)
		{
			const TAudioDataRangeReceiverEntry<FWindowView>* const Entry = FindEntry(InReceiver);

			return Entry ? Entry->DeliveredRange : FAudioToolkitViewRange();
		}

		float GetAppliedRequiredWindowMs() const { return AppliedRequiredWindowMs; }

		// Queues a view request directly, so a test can order one ahead of its matching Add.
		void EnqueueViewRequestFor(const TSharedRef<IAudioDataRangeReceiver<FWindowView>>& InReceiver, const FAudioToolkitViewRequest& InViewRequest)
		{
			TAudioDataRangeReceiverEntry<FWindowView> CommandEntry;
			CommandEntry.Receiver = InReceiver;
			CommandEntry.ViewRequest = InViewRequest;

			EnqueueSetReceiverViewRequest(MoveTemp(CommandEntry));
		}

		// IAudioDataProviderHandle interface overrides
		virtual void Start() override {}
		virtual void Stop() override {}

		// IAudioDataRangeProvider interface overrides
		virtual const FWindowView& GetLatestData() const override { return LatestView; }

	protected:
		virtual void ApplyRequiredViewRange(const FAudioToolkitViewRange& InRequiredRange) override
		{
			AppliedRequiredWindowMs = static_cast<float>(InRequiredRange.Length());
		}

		// One sample per millisecond, so capacity arithmetic is obvious in the tests; the format matches MakeView's.
		virtual void SizeInbox(TAudioDataChannel<FWindowView>& InInbox, const FAudioToolkitViewRange& InRange) override
		{
			const int32 WindowSamples = FMath::Max(1, FMath::RoundToInt32(InRange.Length()));
			const int32 EndOffsetSamples = FMath::Max(0, FMath::RoundToInt32(-InRange.Max));

			InInbox.SetWindow(WindowSamples, EndOffsetSamples, 2, 48000);
		}

		// The test passes each Deliver call only new samples, so a stream receiver gets each sample once.
		virtual bool SizeStreamInbox(TAudioDataChannel<FWindowView>& InInbox) override
		{
			return InInbox.SetStream(64, 2, 48000);
		}

	private:
		FWindowView LatestView;

		float AppliedRequiredWindowMs = 0.0f;
	};
}

#endif // WITH_DEV_AUTOMATION_TESTS
