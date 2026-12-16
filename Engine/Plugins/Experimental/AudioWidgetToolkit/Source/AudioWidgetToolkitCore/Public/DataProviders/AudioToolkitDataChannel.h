// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/TripleBuffer.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "DSP/MultithreadedPatching.h"
#include "HAL/UnrealMemory.h"
#include "Math/MathFwd.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/SharedPointer.h"

namespace UE::Audio::WidgetToolkit
{
	// Opts the product into the default (triple-buffered copy) TAudioDataChannel.
	// Specialize next to each such product; view products specialize TAudioDataChannel itself instead.
	template <typename DataType>
	struct TAudioDataChannelUsesDefault
	{
		static_assert(!sizeof(DataType), "No TAudioDataChannel form declared for this data type: specialize TAudioDataChannelUsesDefault next to the type, or specialize TAudioDataChannel for non-owning view products.");
	};

	// Built-in and Core value types carry everything they need, so a copy is safe.
	template <>
	struct TAudioDataChannelUsesDefault<float>
	{
	};

	template <>
	struct TAudioDataChannelUsesDefault<double>
	{
	};

	template <>
	struct TAudioDataChannelUsesDefault<bool>
	{
	};

	template <>
	struct TAudioDataChannelUsesDefault<int32>
	{
	};

	template <>
	struct TAudioDataChannelUsesDefault<FVector2D>
	{
	};

	/**
	 * Latest-wins handover of one data product across a thread boundary; the inbox held by every TAudioThreadSafeDataReceiver.
	 *
	 * SPSC: at most one provider may call StoreData and exactly one thread may call ReadLatestData.
	 * A specialization must be visible everywhere the channel is instantiated for its type, or the ODR is violated:
	 * plugin-owned and built-in or Core types specialize in this header; other external types define theirs in the header that defines the type.
	 */
	template <typename DataType>
	class TAudioDataChannel
	{
		// Instantiating the default channel requires the product's opt-in, so a view product whose channel
		// specialization is missing or not visible fails here instead of being copied by value.
		static_assert(sizeof(TAudioDataChannelUsesDefault<DataType>) > 0, "See TAudioDataChannelUsesDefault.");

	public:
		// Provider thread only. Discards any unconsumed product.
		void StoreData(const DataType& InData)
		{
			Buffer.GetWriteBuffer() = InData;
			Buffer.SwapWriteBuffers();
		}

		// Receiver thread only. A one-shot read: false when nothing new was stored.
		bool ReadLatestData(DataType& OutData)
		{
			// A fresh TTripleBuffer is not dirty, so this reports nothing until the first StoreData.
			if (!Buffer.IsDirty())
			{
				return false;
			}

			OutData = Buffer.SwapAndRead();

			return true;
		}

	private:
		TTripleBuffer<DataType> Buffer;
	};

	/**
	 * Sample-window inbox, over a lock-free SPSC stream ring.
	 *
	 * Specialized because the view is non-owning: a value copy would leave the receiver pointing at provider memory.
	 * The provider pushes only newly captured samples; ReadLatestData assembles them into a rolling window inside ConsumerBuffer.
	 *
	 * Every member is owned by exactly one side. SetWindow rebuilds the ring on the provider thread only when the
	 * geometry outgrows it and hands it over through PendingRing; the receiver adopts it at its next read, on its own
	 * thread, so nothing the reader touches ever moves under it. Samples still in an abandoned ring are abandoned with
	 * it. A pure geometry change travels the same handover but keeps the ring, so pending stream data survives.
	 *
	 * SetStream switches the inbox to stream reads: each read hands over every sample stored since the previous one, once and
	 * in order. Every gap (an overflow, a clear or a ring rebuild) reaches the reader as one empty view before the next samples;
	 * see StoreStreamData for when an overflow grows the ring or waits for a stalled reader instead of clearing at once.
	 */
	template <>
	class TAudioDataChannel<FAudioToolkitFixedSampledSequenceView>
	{
	public:
		// Allocates once for the largest window this inbox will ever need, so later sizing is a no-op.
		// Call from a non-realtime thread before the provider starts.
		// On a locked inbox this is a no-op; later SetWindow calls still re-stamp geometry within the reservation.
		void ReserveAndLockMaxCapacitySamples(const int32 InMaxCapacitySamples, const uint32 InNumDimensions, const uint32 InSampleRate)
		{
			if (bResizeLocked)
			{
				return;
			}

			const bool bSuccess = SetWindow(InMaxCapacitySamples, 0, InNumDimensions, InSampleRate);

			if (bSuccess)
			{
				bResizeLocked = true;
			}
		}

		// Reopens a locked reservation so the ring can be rebuilt for a new capacity or format.
		// Call from a non-realtime thread while the provider is stopped; the next ReserveAndLockMaxCapacitySamples locks again.
		void UnlockResizeCapacity()
		{
			bResizeLocked = false;
		}

		// Publishes the window geometry for the receiver to adopt at its next read. Rebuilds the ring only when the
		// total outgrows the allocated capacity or the format changes; a locked inbox rejects rebuilds but accepts
		// geometry changes within its reservation, keeping pending stream data intact. No-op when nothing changed.
		// Counts must be whole numbers of frames; the reader stays channel-aligned only by that induction.
		bool SetWindow(const int32 InWindowSamples, const int32 InEndOffsetSamples, const uint32 InNumDimensions, const uint32 InSampleRate)
		{
			return PublishGeometry(EReadMode::Window, InWindowSamples, InEndOffsetSamples, InNumDimensions, InSampleRate);
		}

		// Switches the inbox to stream reads holding up to InCapacitySamples unread samples, with SetWindow's threading and dedupe.
		// The capacity is the whole backlog the reader may fall behind by before the stream resets; it gets no slack.
		// A stream inbox cannot be resize-locked: a clear, an overflow or a store larger than the ring allocates a new ring on the
		// provider thread, and a ring grown by a large store holds more than InCapacitySamples until the next clear.
		// A reset deferred for a stalled reader runs at a later StoreData, so the writer stores every pass, an empty view when it has nothing.
		bool SetStream(const int32 InCapacitySamples, const uint32 InNumDimensions, const uint32 InSampleRate)
		{
			return PublishGeometry(EReadMode::Stream, InCapacitySamples, 0, InNumDimensions, InSampleRate);
		}

		// Provider thread only. Whether the last accepted SetWindow or SetStream asked for stream reads.
		bool IsStreamMode() const
		{
			return RequestedMode == EReadMode::Stream;
		}

		// Provider thread only. Reader resets on next read. In stream mode this allocates a fresh ring.
		void ClearStream()
		{
			if (!Input.IsValid())
			{
				return;
			}

			++RequestedStreamGeneration;

			// A stream read takes everything in the ring, so a cleared stream moves to a fresh ring: the samples from before the
			// clear stay behind in the old one, and nothing stored after the clear can reach a read of the old one.
			// The fresh ring holds the requested backlog, so a ring grown by one long store shrinks back here.
			if (RequestedMode == EReadMode::Stream)
			{
				PublishRing(StartNewRing(RequestedSpanSamples, RequestedSpanSamples, 0));

				return;
			}

			RequestedClearedRingSerial = RequestedRingSerial;
			PublishRing(CurrentOutput);
		}

		// Provider thread only. Pushes newly captured samples; whole frames only, or channel alignment drifts.
		// Does nothing until SetWindow or SetStream has run. In window mode a full ring drops the excess and the reader recovers
		// through its latest-pop path; stream mode follows StoreStreamData.
		void StoreData(const FAudioToolkitFixedSampledSequenceView& InData)
		{
			if (!Input.IsValid())
			{
				return;
			}

			// An empty store pushes nothing, but in stream mode it lets a clear deferred for a stalled reader run once it has drained.
			if (InData.SampleData.IsEmpty())
			{
				if (RequestedMode == EReadMode::Stream)
				{
					StoreStreamData(InData.SampleData);
				}

				return;
			}

			// The ring's format is stamped on every view assembled from it, so samples in another format would be mislabeled: dropped instead.
			if (!ensureMsgf(InData.NumDimensions == RequestedNumDimensions && InData.SampleRate == RequestedSampleRate, TEXT("Stored samples format (%u channels at %u Hz) does not match the ring format (%u channels at %u Hz); the samples were dropped."), InData.NumDimensions, InData.SampleRate, RequestedNumDimensions, RequestedSampleRate))
			{
				return;
			}

			if (RequestedMode == EReadMode::Stream)
			{
				StoreStreamData(InData.SampleData);

				return;
			}

			Input.PushAudio(InData.SampleData.GetData(), InData.SampleData.Num());
		}

		// Receiver thread only. A one-shot read: false when nothing new is queued.
		// The read after a ring rebuild may return true with an empty view, so a borrowing receiver drops its stale view.
		// In stream mode the view holds every sample stored since the previous read, and a reset is reported alone as an empty view.
		bool ReadLatestData(FAudioToolkitFixedSampledSequenceView& OutData)
		{
			const ERingAdoption Adoption = AdoptPendingRing();

			if (AdoptedMode == EReadMode::Stream)
			{
				return ReadStream(OutData, Adoption);
			}

			const bool bAdoptedNewRing = Adoption != ERingAdoption::None;

			auto TryPublishEmptyView = [this, &OutData, bAdoptedNewRing]() -> bool
			{
				if (bAdoptedNewRing)
				{
					PublishEmptyView(OutData);

					return true;
				}

				return false;
			};

			if (!Output.IsValid())
			{
				return TryPublishEmptyView();
			}

			const int32 TotalSamples = AdoptedSpanSamples + AdoptedEndOffsetSamples;
			const int32 NumAvailable = Output->GetNumSamplesAvailable();
			if (NumAvailable <= 0 || TotalSamples <= 0)
			{
				return TryPublishEmptyView();
			}

			if (NumAvailable >= TotalSamples)
			{
				// Backlogged past a whole window: the newest TotalSamples are still contiguous stream, so they replace the window outright.
				const int32 NumPopped = Output->PopAudio(ConsumerBuffer.GetData(), TotalSamples, /* bUseLatestAudio */ true);
				NumValidSamples = FMath::Max(NumPopped, 0);
			}
			else
			{
				// Roll: shift the retained tail down to the front and pop the new samples straight into the freed space.
				const int32 KeepCount = FMath::Min(NumValidSamples, TotalSamples - NumAvailable);
				if (NumValidSamples > KeepCount)
				{
					FMemory::Memmove(ConsumerBuffer.GetData(), ConsumerBuffer.GetData() + (NumValidSamples - KeepCount), KeepCount * sizeof(float));
				}

				const int32 NumPopped = Output->PopAudio(ConsumerBuffer.GetData() + KeepCount, NumAvailable, /* bUseLatestAudio */ false);
				NumValidSamples = KeepCount + FMath::Max(NumPopped, 0);
			}

			if (NumValidSamples <= 0)
			{
				return TryPublishEmptyView();
			}

			// The view excludes the newest EndOffset samples, then takes up to Window before that. Partial while filling.
			const int32 EndSample = FMath::Max(0, NumValidSamples - AdoptedEndOffsetSamples);
			const int32 StartSample = FMath::Max(0, EndSample - AdoptedSpanSamples);

			OutData.SampleData = MakeArrayView(ConsumerBuffer.GetData() + StartSample, EndSample - StartSample);
			OutData.NumDimensions = AdoptedNumDimensions;
			OutData.SampleRate = AdoptedSampleRate;

			return true;
		}

	private:
		// How ReadLatestData turns the ring into a view.
		enum class EReadMode : uint8
		{
			// A rolling window over the newest samples.
			Window,

			// Every sample stored since the previous read, each once.
			Stream
		};

		// What a read's AdoptPendingRing took over. Any change but None leaves the borrowed view stale.
		enum class ERingAdoption : uint8
		{
			// Nothing published, or a geometry change on the same ring.
			None,

			// A grown stream ring carrying on from the adopted one: the stream goes on without a reset.
			ContinuedRing,

			// A ring rebuild or a stream clear: the reader resets.
			Reset
		};

		// A ring or geometry change built by a provider-side SetWindow or SetStream, in flight to the receiver.
		struct FPendingRing
		{
			::Audio::FPatchOutputStrongPtr Output;
			int32 CapacitySamples = 0;

			// The window length in window mode; in stream mode, the backlog the reader may fall behind by.
			int32 SpanSamples = 0;

			int32 EndOffsetSamples = 0;
			uint32 NumDimensions = 0;
			uint32 SampleRate = 0;
			uint32 StreamGeneration = 0;

			// Identifies Output. ContinuedRingSerial names the ring Output carries on from without a reset, or 0 for none.
			// ClearedRingSerial names the ring that was current at the last window clear.
			uint32 RingSerial = 0;
			uint32 ContinuedRingSerial = 0;
			uint32 ClearedRingSerial = 0;

			EReadMode Mode = EReadMode::Window;
		};

		// Provider thread only. The shared body of SetWindow and SetStream; a mode change always rebuilds the ring.
		bool PublishGeometry(const EReadMode InMode, const int32 InSpanSamples, const int32 InEndOffsetSamples, const uint32 InNumDimensions, const uint32 InSampleRate)
		{
			const int64 RequestedTotalSamples = static_cast<int64>(InSpanSamples) + InEndOffsetSamples;
			const bool bRingWouldOverflow = RequestedTotalSamples > MaxTotalSamples;

			if (!ensureMsgf(InSpanSamples >= 0 && InEndOffsetSamples >= 0 && RequestedTotalSamples > 0 && !bRingWouldOverflow, TEXT("Inbox %s request of %d samples with end offset %d totals outside (0, %d] samples and was rejected."), InMode == EReadMode::Stream ? TEXT("stream") : TEXT("window"), InSpanSamples, InEndOffsetSamples, MaxTotalSamples))
			{
				return false;
			}

			const int32 TotalSamples = static_cast<int32>(RequestedTotalSamples);

			if (!ensureMsgf(InNumDimensions > 0 && InSampleRate > 0, TEXT("Inbox sizing requested with num dimensions %u and sample rate %u - rejected as both should be greater than 0."), InNumDimensions, InSampleRate))
			{
				return false;
			}

			// No change in mode, geometry or format, can return without republishing; the current ring keeps its pending data.
			if (InMode == RequestedMode && InSpanSamples == RequestedSpanSamples && InEndOffsetSamples == RequestedEndOffsetSamples && InNumDimensions == RequestedNumDimensions && InSampleRate == RequestedSampleRate)
			{
				return true;
			}

			// A stream ring's capacity is its backlog, so any change to it needs a new ring; a window ring only has to fit.
			const bool bCapacityChanged = InMode == EReadMode::Stream ? TotalSamples != RequestedCapacitySamples : TotalSamples > RequestedCapacitySamples;
			const bool bNeedsNewRing = bCapacityChanged || InNumDimensions != RequestedNumDimensions || InSampleRate != RequestedSampleRate || InMode != RequestedMode || !Input.IsValid();

			// Pre-sized for the maximum, so a later window change must not reallocate.
			if (bResizeLocked && bNeedsNewRing)
			{
				return false;
			}

			// A geometry-only change republishes the current ring so pending stream data survives; a rebuild replaces it below.
			::Audio::FPatchOutputStrongPtr NewOutput = CurrentOutput;

			if (bNeedsNewRing)
			{
				// A stream ring is read out whole into ConsumerBuffer, so the two hold the same count.
				const int32 RingCapacitySamples = InMode == EReadMode::Stream ? TotalSamples : TotalSamples * RingSlackFactor;

				NewOutput = StartNewRing(TotalSamples, RingCapacitySamples, 0);
			}

			RequestedSpanSamples      = InSpanSamples;
			RequestedEndOffsetSamples = InEndOffsetSamples;
			RequestedNumDimensions    = InNumDimensions;
			RequestedSampleRate       = InSampleRate;
			RequestedMode             = InMode;

			PublishRing(MoveTemp(NewOutput));

			return true;
		}

		// Provider thread only. The stream-mode store. A store that does not fit is dropped whole, then:
		// - the reader has read everything: the stream moves to a larger ring, which the reader takes over without a reset;
		// - the reader has read none of the samples in this ring: it is stalled, so the clear waits until it drains the ring;
		// - otherwise: the stream is cleared.
		void StoreStreamData(const TArrayView<const float> InSamples)
		{
			// Each clear allocates a ring, so a stalled reader costs one allocation for the whole stall rather than one per backlog.
			if (bStreamClearPending)
			{
				if (CurrentOutput->GetNumSamplesAvailable() > 0)
				{
					return;
				}

				ClearStream();
			}

			if (InSamples.IsEmpty())
			{
				return;
			}

			// Checked before the push because a short push can split a frame. The free space only grows while the reader pops.
			if (CurrentOutput->GetNumSamplesOverhead() >= InSamples.Num())
			{
				Input.PushAudio(InSamples.GetData(), InSamples.Num());
				NumStoredToCurrentRing += InSamples.Num();

				return;
			}

			// An empty ring stays empty until the next push, so the reader has lost nothing yet and the stream can carry on.
			const int32 NumAvailable = CurrentOutput->GetNumSamplesAvailable();

			if (NumAvailable == 0 && InSamples.Num() <= MaxTotalSamples)
			{
				GrowStreamRing(InSamples);
			}
			else if (NumAvailable > 0 && NumAvailable == NumStoredToCurrentRing)
			{
				bStreamClearPending = true;
			}
			else
			{
				ClearStream();
			}
		}

		// Provider thread only. Moves a stream whose reader has read everything to a ring large enough for InSamples plus
		// the requested backlog. The samples go in before the handover, so the reader's first read of the new ring has data
		// and replaces its borrowed view; the ring keeps its grown size until the next clear.
		void GrowStreamRing(const TArrayView<const float> InSamples)
		{
			const int32 NewCapacitySamples = FMath::Min(InSamples.Num() + RequestedSpanSamples, MaxTotalSamples);

			::Audio::FPatchOutputStrongPtr NewOutput = StartNewRing(NewCapacitySamples, NewCapacitySamples, RequestedRingSerial);
			Input.PushAudio(InSamples.GetData(), InSamples.Num());
			NumStoredToCurrentRing = InSamples.Num();

			PublishRing(MoveTemp(NewOutput));
		}

		// Provider thread only. Allocates a ring of InRingCapacitySamples and points Input at it; the reader's ConsumerBuffer
		// holds InCapacitySamples. InContinuedRingSerial is the ring this one carries on from without a reset, or 0 for none.
		::Audio::FPatchOutputStrongPtr StartNewRing(const int32 InCapacitySamples, const int32 InRingCapacitySamples, const uint32 InContinuedRingSerial)
		{
			::Audio::FPatchOutputStrongPtr NewOutput = MakeShared<::Audio::FPatchOutput, ESPMode::ThreadSafe>(InRingCapacitySamples);

			Input = ::Audio::FPatchInput(NewOutput);
			RequestedCapacitySamples = InCapacitySamples;
			RequestedContinuedRingSerial = InContinuedRingSerial;
			++RequestedRingSerial;

			// A ring only grows when no clear is pending, and any other new ring reaches the reader as a reset.
			NumStoredToCurrentRing = 0;
			bStreamClearPending = false;

			return NewOutput;
		}

		// Provider thread only. Hands InOutput to the reader with the requested geometry, format, mode and serials.
		void PublishRing(::Audio::FPatchOutputStrongPtr InOutput)
		{
			CurrentOutput = InOutput;

			FPendingRing NewRing;
			NewRing.Output              = MoveTemp(InOutput);
			NewRing.CapacitySamples     = RequestedCapacitySamples;
			NewRing.SpanSamples         = RequestedSpanSamples;
			NewRing.EndOffsetSamples    = RequestedEndOffsetSamples;
			NewRing.NumDimensions       = RequestedNumDimensions;
			NewRing.SampleRate          = RequestedSampleRate;
			NewRing.StreamGeneration    = RequestedStreamGeneration;
			NewRing.RingSerial          = RequestedRingSerial;
			NewRing.ContinuedRingSerial = RequestedContinuedRingSerial;
			NewRing.ClearedRingSerial   = RequestedClearedRingSerial;
			NewRing.Mode                = RequestedMode;

			PendingRing.GetWriteBuffer() = MoveTemp(NewRing);
			PendingRing.SwapWriteBuffers();
		}

		// Receiver thread only. Hands over everything queued since the previous read. A reset read pops nothing, so the
		// receiver sees the empty view on its own and the samples that follow it at the next read.
		bool ReadStream(FAudioToolkitFixedSampledSequenceView& OutData, const ERingAdoption InAdoption)
		{
			if (InAdoption == ERingAdoption::Reset && !bStreamResetReported)
			{
				PublishEmptyView(OutData);

				return true;
			}

			const int32 NumAvailable = Output.IsValid() ? Output->GetNumSamplesAvailable() : 0;
			const int32 NumPopped = NumAvailable > 0 ? Output->PopAudio(ConsumerBuffer.GetData(), FMath::Min(NumAvailable, ConsumerBuffer.Num()), /* bUseLatestAudio */ false) : 0;

			if (NumPopped <= 0)
			{
				// A continued ring always holds samples, so its pop fails only when the provider has already moved the stream to
				// another ring (a clear, a rebuild or a mode switch) and left it with no input. That reset is reported now, because
				// taking the ring over moved ConsumerBuffer; the next ring then reaches this reader as a Reset adoption, which pops
				// instead of reporting it again.
				if (InAdoption == ERingAdoption::ContinuedRing && !bStreamResetReported)
				{
					PublishEmptyView(OutData);
					bStreamResetReported = true;

					return true;
				}

				return false;
			}

			bStreamResetReported = false;

			OutData.SampleData = MakeArrayView(ConsumerBuffer.GetData(), NumPopped);
			OutData.NumDimensions = AdoptedNumDimensions;
			OutData.SampleRate = AdoptedSampleRate;

			return true;
		}

		// Receiver thread only. Swaps in a published ring, geometry change or stream clear before any is read.
		// A grown stream ring that carries on from the adopted one is no reset; it holds the samples that prompted it, so the
		// next pop replaces the view.
		ERingAdoption AdoptPendingRing()
		{
			if (!PendingRing.IsDirty())
			{
				return ERingAdoption::None;
			}

			PendingRing.SwapReadBuffers();
			FPendingRing& NewRing = PendingRing.Read();

			const bool bRingChanged = NewRing.Output != Output;
			const bool bRingContinues = bRingChanged && NewRing.ContinuedRingSerial != 0 && NewRing.ContinuedRingSerial == AdoptedRingSerial;
			const bool bStreamCleared = NewRing.StreamGeneration != AdoptedStreamGeneration;

			if (bRingChanged)
			{
				// Moved so the slot holds no ref; the old ring dies here, on this thread, when Output lets go. A ring published
				// over before the reader adopted it is released on the provider thread instead, by a later publish.
				// A continuing ring is adopted only once its predecessor is empty, so nothing is left behind in the old ring.
				// Only stream reads keep the reported-reset flag, so after a mode change the last view may be a window.
				bStreamResetReported = bStreamResetReported && NewRing.Mode == AdoptedMode;

				Output = MoveTemp(NewRing.Output);
				ConsumerBuffer.SetNumUninitialized(NewRing.CapacitySamples);
				NumValidSamples = 0;
				AdoptedNumDimensions = NewRing.NumDimensions;
				AdoptedSampleRate = NewRing.SampleRate;
				AdoptedMode = NewRing.Mode;
				AdoptedRingSerial = NewRing.RingSerial;
			}

			// A stream clear always comes with a fresh ring, which holds only post-clear samples, so there is nothing to drop.
			// A window clear leaves pre-clear samples only in the ring that was current at the clear, which may also be a
			// rebuilt ring the provider stored to before clearing it; a ring built after the clear holds none, and the rebuild
			// has already emptied the window.
			if (bStreamCleared && AdoptedMode == EReadMode::Window && NewRing.ClearedRingSerial == AdoptedRingSerial)
			{
				// Drop the window and the pre-clear ring backlog. Samples stored between the clear and this adoption go with
				// it, so the window restarts from the next store.
				NumValidSamples = 0;

				const int32 NumAvailable = Output.IsValid() ? Output->GetNumSamplesAvailable() : 0;
				if (NumAvailable > 0 && !ConsumerBuffer.IsEmpty())
				{
					Output->PopAudio(ConsumerBuffer.GetData(), FMath::Min(NumAvailable, ConsumerBuffer.Num()), /* bUseLatestAudio */ true);
				}
			}

			AdoptedSpanSamples = NewRing.SpanSamples;
			AdoptedEndOffsetSamples = NewRing.EndOffsetSamples;
			AdoptedStreamGeneration = NewRing.StreamGeneration;

			if ((bRingChanged && !bRingContinues) || bStreamCleared)
			{
				return ERingAdoption::Reset;
			}
			else if (bRingContinues)
			{
				return ERingAdoption::ContinuedRing;
			}

			return ERingAdoption::None;
		}

		// Receiver thread only. An adoption freed the block the receiver's last view borrowed, so when the new ring
		// has nothing to pop yet the borrow is refreshed with an empty view rather than left dangling.
		void PublishEmptyView(FAudioToolkitFixedSampledSequenceView& OutData) const
		{
			OutData.SampleData = TArrayView<const float>();
			OutData.NumDimensions = AdoptedNumDimensions;
			OutData.SampleRate = AdoptedSampleRate;
		}

		// Holds several windows of headroom for a slow consumer; a full ring drops the newest audio (whole frames), it never laps.
		static constexpr int32 RingSlackFactor = 4;

		// The ring's read index can sit near its end and advance by one total before wrapping.
		static constexpr int32 MaxTotalSamples = TNumericLimits<int32>::Max() / (RingSlackFactor + 1);

		// Receiver thread only, once adopted from PendingRing.
		::Audio::FPatchOutputStrongPtr Output;

		// Receiver thread only. The rolling window assembled from the stream; the view handed to the receiver points here.
		TArray<float> ConsumerBuffer;

		// Receiver thread only. The adopted geometry and format.
		int32 NumValidSamples = 0;
		int32 AdoptedSpanSamples = 0;
		int32 AdoptedEndOffsetSamples = 0;
		uint32 AdoptedNumDimensions = 0;
		uint32 AdoptedSampleRate = 0;
		uint32 AdoptedStreamGeneration = 0;
		uint32 AdoptedRingSerial = 0;
		EReadMode AdoptedMode = EReadMode::Window;

		// Receiver thread only. A failed continued-ring pop reported a clear early, and no samples have been handed over since.
		bool bStreamResetReported = false;

		// Provider thread only.
		::Audio::FPatchInput Input;

		// Provider thread only. The live ring, kept so a geometry-only publish can re-send it unchanged.
		::Audio::FPatchOutputStrongPtr CurrentOutput;

		// Provider thread only. Samples pushed to CurrentOutput in stream mode; equal to its unread count while the reader has
		// popped nothing from it.
		int64 NumStoredToCurrentRing = 0;

		// Provider thread only. An overflow found the reader stalled; the stream is cleared once the reader drains the ring.
		bool bStreamClearPending = false;

		// The SPSC handover slot carrying each ring or geometry change from the provider thread to the receiver thread.
		TTripleBuffer<FPendingRing> PendingRing;

		// Provider thread only. Dedupes publishes so unchanged geometry and format never republish.
		int32 RequestedCapacitySamples = 0;
		int32 RequestedSpanSamples = 0;
		int32 RequestedEndOffsetSamples = 0;
		uint32 RequestedNumDimensions = 0;
		uint32 RequestedSampleRate = 0;
		uint32 RequestedStreamGeneration = 0;
		uint32 RequestedRingSerial = 0;
		uint32 RequestedContinuedRingSerial = 0;
		uint32 RequestedClearedRingSerial = 0;
		EReadMode RequestedMode = EReadMode::Window;

		// Blocks any further reallocation.
		bool bResizeLocked = false;
	};
}
