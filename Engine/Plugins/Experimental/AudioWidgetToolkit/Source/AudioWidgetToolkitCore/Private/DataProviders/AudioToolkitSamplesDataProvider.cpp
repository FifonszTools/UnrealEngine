// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataProviders/AudioToolkitSamplesDataProvider.h"

#include "AudioWidgetToolkitCoreLog.h"
#include "HAL/UnrealMemory.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Interfaces/IAudioSampleSource.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/UnrealTemplate.h"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitSamplesDataProviderPrivate
	{
		constexpr float MaxWindowMs = 10000.0f;
	}

	FAudioToolkitSamplesDataProvider::FAudioToolkitSamplesDataProvider(const TSharedRef<IAudioSampleSource>& InSource, const float InTimeWindowMs)
		: TAudioDataRangeProviderBase<FAudioToolkitFixedSampledSequenceView>(FAudioToolkitViewRange{ -FMath::Min(InTimeWindowMs, AudioToolkitSamplesDataProviderPrivate::MaxWindowMs), 0.0 }) // The domain is milliseconds relative to now: [-window, 0].
		, Source(InSource)
	{
		// An oversized window only warns and is clamped above.
		if (InTimeWindowMs > AudioToolkitSamplesDataProviderPrivate::MaxWindowMs)
		{
			UE_LOGF(LogAudioWidgetToolkitCore, Warning, "Time window %.1f ms exceeds the samples provider's %.1f ms limit; receivers get at most %.1f ms of samples.", InTimeWindowMs, AudioToolkitSamplesDataProviderPrivate::MaxWindowMs, AudioToolkitSamplesDataProviderPrivate::MaxWindowMs);
		}
	}

	FAudioToolkitSamplesDataProvider::~FAudioToolkitSamplesDataProvider()
	{
		// The inboxes outlive the provider, so they are cleared too: a receiver moved to a new provider starts with a reset.
		Stop();

		// Stop already sent every inline receiver its empty view, so the base destructor has none left to send again.
		Receivers.Reset();
	}

	void FAudioToolkitSamplesDataProvider::Start()
	{
		if (!TickerHandle.IsValid())
		{
			TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FAudioToolkitSamplesDataProvider::Tick), 0.0f);
		}
	}

	void FAudioToolkitSamplesDataProvider::Stop()
	{
		++NumStops;

		if (TickerHandle.IsValid())
		{
			FTSTicker::RemoveTicker(TickerHandle);
			TickerHandle.Reset();
		}

		// Drop retained samples so a later Start() does not splice stale pre-Stop audio onto freshly captured audio.
		ResetAllReceivers();
	}

	bool FAudioToolkitSamplesDataProvider::Tick(float InDeltaTime)
	{
		// A receiver can stop the provider from the SetData of a reset below; the stop has reset every receiver, so the tick ends.
		const uint32 NumStopsAtTickStart = NumStops;

		if (EnsureBuffersInitialized() && NumStops == NumStopsAtTickStart)
		{
			ReadLatestSampleDataFromSource();
			GenerateAndDeliverView();
		}

		return true;
	}

	bool FAudioToolkitSamplesDataProvider::EnsureBuffersInitialized()
	{
		const int32 LatestNumChannels = Source->GetNumChannels();
		const int32 LatestSampleRate  = Source->GetSampleRate();
		const uint32 LatestDiscontinuityCount = Source->GetDiscontinuityCount();

		if (bBuffersInitialized)
		{
			if (LatestNumChannels == NumChannels && LatestSampleRate == SampleRate && LatestDiscontinuityCount == DiscontinuityCount)
			{
				return true;
			}

			// The source's format changed or its samples broke off: clear the window and rebuild from silence in the latest format.
			// Every inbox is cleared too, since a resize-locked one keeps its ring through the resize below.
			ResetAllReceivers();

			bBuffersInitialized = false;
		}

		NumChannels = LatestNumChannels;
		SampleRate  = LatestSampleRate;
		DiscontinuityCount = LatestDiscontinuityCount;

		if (NumChannels <= 0 || SampleRate <= 0)
		{
			return false;
		}

		WindowSizeSamples = ComputeWindowSizeSamples(GetRequiredViewRange().Length());

		// Allocate the window once at the full size.
		// NumValidWindowSamples tracks how much of it is meaningful while it fills.
		WindowBuffer.SetNumUninitialized(WindowSizeSamples);
		NumValidWindowSamples = 0;

		// Latch the current format into the view; a later change rebuilds the buffer through this same path.
		CurrentFullView.NumDimensions = static_cast<uint32>(NumChannels);
		CurrentFullView.SampleRate    = static_cast<uint32>(SampleRate);

		bBuffersInitialized = true;

		// Any inbox created before the format was known is unsized until now.
		SizeAllInboxes();

		return true;
	}

	void FAudioToolkitSamplesDataProvider::SizeInbox(TAudioDataChannel<FAudioToolkitFixedSampledSequenceView>& InInbox, const FAudioToolkitViewRange& InRange)
	{
		// Nothing to size before the format is known; SizeAllInboxes re-runs this when it arrives.
		if (!bBuffersInitialized)
		{
			return;
		}

		// An empty range is the plain receiver's full-window sentinel.
		const FAudioToolkitViewRange ResolvedRange = InRange.Length() <= 0.0 ? GetRequiredViewRange() : InRange;

		// No receiver reaches further back than MaxWindowMs, so the end offset and the window share that span.
		const double MaxWindowMs = AudioToolkitSamplesDataProviderPrivate::MaxWindowMs;
		const double EndOffsetMs = FMath::Clamp(-ResolvedRange.Max, 0.0, MaxWindowMs);
		const double WindowMs = FMath::Min(ResolvedRange.Length(), MaxWindowMs - EndOffsetMs);

		// A range wholly older than MaxWindowMs overlaps nothing captured: an empty window delivers the format with no samples, as MakeWindowView does.
		if (WindowMs <= 0.0)
		{
			// The one-frame end offset only keeps the inbox's ring non-empty, which SetWindow requires; a zero window delivers no samples whatever the offset.
			InInbox.SetWindow(0, NumChannels, static_cast<uint32>(NumChannels), static_cast<uint32>(SampleRate));
			return;
		}

		// Each count is rounded once here and the inbox slices by exactly these values, so sizing and reader can never disagree.
		const int32 WindowSamples = ComputeWindowSizeSamples(WindowMs);
		const int32 EndOffsetSamples = FMath::RoundToInt32(EndOffsetMs * 0.001 * SampleRate) * NumChannels;

		InInbox.SetWindow(WindowSamples, EndOffsetSamples, static_cast<uint32>(NumChannels), static_cast<uint32>(SampleRate));
	}

	bool FAudioToolkitSamplesDataProvider::SizeStreamInbox(TAudioDataChannel<FAudioToolkitFixedSampledSequenceView>& InInbox)
	{
		// How far a reader may fall behind before its stream resets; long enough to ride out a hitch on the reading thread.
		constexpr int32 StreamBacklogSeconds = 1;

		// Nothing to size before the format is known; SizeAllInboxes re-runs this when it arrives.
		if (!bBuffersInitialized)
		{
			return true;
		}

		const int32 CapacitySamples = StreamBacklogSeconds * SampleRate * NumChannels;

		const bool bStreamSized = InInbox.SetStream(CapacitySamples, static_cast<uint32>(NumChannels), static_cast<uint32>(SampleRate));

		return ensureMsgf(bStreamSized, TEXT("A stream receiver's inbox rejected stream reads (a resize-locked inbox cannot switch modes); the receiver will be removed."));
	}

	void FAudioToolkitSamplesDataProvider::SizeAllInboxes()
	{
		ForEachLiveReceiver([this](IAudioDataReceiver<FAudioToolkitFixedSampledSequenceView>& InReceiver, const TAudioDataRangeReceiverEntry<FAudioToolkitFixedSampledSequenceView>& InEntry)
		{
			if (InEntry.IsDeferredReceiver())
			{
				SizeEntryInbox(InEntry);
			}
		});
	}

	void FAudioToolkitSamplesDataProvider::ApplyRequiredViewRange(const FAudioToolkitViewRange& InRequiredRange)
	{
		// Before the format is known there is nothing to size; EnsureBuffersInitialized will pick up the required window when it runs.
		if (!bBuffersInitialized || SampleRate <= 0)
		{
			return;
		}

		const int32 NewWindowSizeSamples = ComputeWindowSizeSamples(InRequiredRange.Length());
		if (NewWindowSizeSamples == WindowSizeSamples)
		{
			return;
		}

		// Drop the borrowed view here and on every receiver before the buffer address changes, then rebuild from silence.
		ResetWindowReceivers();

		WindowSizeSamples = NewWindowSizeSamples;
		WindowBuffer.SetNumUninitialized(WindowSizeSamples);
	}

	int32 FAudioToolkitSamplesDataProvider::ComputeWindowSizeSamples(const double InWindowMs) const
	{
		ensureMsgf(InWindowMs <= AudioToolkitSamplesDataProviderPrivate::MaxWindowMs, TEXT("Requested window %.1f ms exceeds MaxWindowMs (%.1f ms); it will be truncated."), InWindowMs, AudioToolkitSamplesDataProviderPrivate::MaxWindowMs);

		const double WindowSeconds = FMath::Clamp(InWindowMs, 0.0, static_cast<double>(AudioToolkitSamplesDataProviderPrivate::MaxWindowMs)) * 0.001;

		return FMath::Max(NumChannels, FMath::RoundToInt32(WindowSeconds * SampleRate) * NumChannels);
	}

	void FAudioToolkitSamplesDataProvider::ReadLatestSampleDataFromSource()
	{
		// Reset first so an early-out below cannot leave a stale count feeding last tick's samples to the inboxes again.
		NumNewWindowSamples = 0;
		NumPoppedSamples = 0;

		const int32 NumPopped = Source->PopAudio(ScratchBuffer);

		if (NumPopped <= 0)
		{
			return;
		}

		if (!ensureMsgf(NumPopped <= ScratchBuffer.Num(), TEXT("IAudioSampleSource::PopAudio returned %d samples, which is larger than the size of the filled ScratchBuffer %d."), NumPopped, ScratchBuffer.Num()))
		{
			return;
		}

		// The rolling window keeps channels aligned only if every pop is a whole number of interleaved frames.
		ensureMsgf(NumPopped % NumChannels == 0, TEXT("IAudioSampleSource returned %d samples, not a multiple of %d channels; channel alignment will drift."), NumPopped, NumChannels);

		// Drop any trailing partial frame so a misbehaving source cannot permanently misalign the window.
		const int32 NumWholeFrameSamples = NumPopped - (NumPopped % NumChannels);

		if (NumWholeFrameSamples <= 0)
		{
			return;
		}

		NumPoppedSamples = NumWholeFrameSamples;

		// If a single pop exceeds the window size, keep just its newest tail so the delivered window is the latest audio.
		const float* ScratchData = ScratchBuffer.GetData();
		int32 ScratchCount = NumWholeFrameSamples;

		if (ScratchCount > WindowSizeSamples)
		{
			ScratchData  += ScratchCount - WindowSizeSamples;
			ScratchCount  = WindowSizeSamples;
		}

		const int32 KeepCount = FMath::Min(NumValidWindowSamples, WindowSizeSamples - ScratchCount);
		const int32 DropCount = NumValidWindowSamples - KeepCount;

		if (DropCount > 0)
		{
			// Move last-updates newest samples to the front - these are now the older samples (WindowBuffer ordered oldest -> newest)
			FMemory::Memmove(WindowBuffer.GetData(), WindowBuffer.GetData() + DropCount, KeepCount * sizeof(float));
		}

		// Copy the latest samples to the end of the buffer
		FMemory::Memcpy(WindowBuffer.GetData() + KeepCount, ScratchData, ScratchCount * sizeof(float));

		NumValidWindowSamples = KeepCount + ScratchCount;
		NumNewWindowSamples = ScratchCount;
	}

	void FAudioToolkitSamplesDataProvider::GenerateAndDeliverView()
	{
		if (!bBuffersInitialized)
		{
			return;
		}

		// An empty window (before the first audio, or after a resize) has nothing for window receivers, but stream inboxes
		// are still stored to below.
		const bool bWindowHasSamples = NumValidWindowSamples > 0;

		CurrentFullView.SampleData = MakeArrayView(WindowBuffer.GetData(), NumValidWindowSamples);

		// The whole read rather than the window's share of it, so a receiver that keeps state misses no audio after a long frame.
		// Over ScratchBuffer, which no mid-delivery drain touches.
		const FAudioToolkitFixedSampledSequenceView PoppedSamplesView{
			.SampleData    = MakeArrayView(ScratchBuffer.GetData(), NumPoppedSamples),
			.NumDimensions = CurrentFullView.NumDimensions,
			.SampleRate    = CurrentFullView.SampleRate };

		// Deliver each receiver its own range of the current capture. Deferred inboxes get only this tick's fresh
		// samples and assemble their own rolling window on the receiver's thread.
		const uint32 NumStopsAtPassStart = NumStops;

		ForEachLiveReceiver([this, &PoppedSamplesView, NumStopsAtPassStart, bWindowHasSamples](IAudioDataReceiver<FAudioToolkitFixedSampledSequenceView>& InReceiver, const TAudioDataRangeReceiverEntry<FAudioToolkitFixedSampledSequenceView>& InEntry)
		{
			// A receiver stopped the provider from its SetData; the stop has reset every receiver, so the rest of the pass is dropped.
			if (NumStops != NumStopsAtPassStart)
			{
				return;
			}

			if (!InEntry.bStreamReceiver)
			{
				if (bWindowHasSamples)
				{
					DeliverToReceiver(InReceiver, InEntry, InEntry.IsDeferredReceiver() ? MakeNewSamplesView() : MakeWindowView(InEntry.DeliveredRange));
				}
			}
			else
			{
				// A deferred inbox is stored to even when empty, so a reset it deferred for a stalled reader does not wait for audio. An inbox
				// that refused stream mode stays in window mode until its receiver's removal is applied, so it gets nothing.
				const bool bDeliverStream = InEntry.IsDeferredReceiver() ? InEntry.Inbox->IsStreamMode() : !PoppedSamplesView.SampleData.IsEmpty();

				if (bDeliverStream)
				{
					DeliverToReceiver(InReceiver, InEntry, PoppedSamplesView);
				}
			}
		});
	}

	FAudioToolkitFixedSampledSequenceView FAudioToolkitSamplesDataProvider::MakeNewSamplesView() const
	{
		FAudioToolkitFixedSampledSequenceView NewSamplesView;
		NewSamplesView.NumDimensions = CurrentFullView.NumDimensions;
		NewSamplesView.SampleRate = CurrentFullView.SampleRate;

		// Clamped against the live view: a mid-delivery drain can rebuild the window, and this slice must not outlive it.
		const int32 NumNewSamples = FMath::Min(NumNewWindowSamples, CurrentFullView.SampleData.Num());
		if (NumNewSamples > 0)
		{
			NewSamplesView.SampleData = CurrentFullView.SampleData.Slice(CurrentFullView.SampleData.Num() - NumNewSamples, NumNewSamples);
		}

		return NewSamplesView;
	}

	FAudioToolkitFixedSampledSequenceView FAudioToolkitSamplesDataProvider::MakeWindowView(const FAudioToolkitViewRange& InRange) const
	{
		const int32 NumChannelsLocal = FMath::Max(1, static_cast<int32>(CurrentFullView.NumDimensions));
		const int32 NumValidFrames = CurrentFullView.SampleData.Num() / NumChannelsLocal;

		// An empty range is the plain receiver's full window; nothing captured yet leaves nothing to slice.
		if (InRange.Length() <= 0.0 || NumValidFrames <= 0 || SampleRate <= 0)
		{
			return CurrentFullView;
		}

		// The domain is milliseconds relative to now, so the range maps to frame offsets back from the newest frame.
		const int32 EndOffsetFrames = FMath::Max(0, FMath::RoundToInt32(-InRange.Max * 0.001 * SampleRate));
		const int32 RequestedFrames = FMath::Max(1, FMath::RoundToInt32(InRange.Length() * 0.001 * SampleRate));

		// WindowBuffer runs oldest -> newest, so offsets from now count back from the tail of the valid region.
		const int32 EndFrame = FMath::Clamp(NumValidFrames - EndOffsetFrames, 0, NumValidFrames);
		const int32 StartFrame = FMath::Max(0, EndFrame - RequestedFrames);

		// Less captured than asked for: hand back everything there is.
		if (StartFrame <= 0 && EndFrame >= NumValidFrames)
		{
			return CurrentFullView;
		}

		FAudioToolkitFixedSampledSequenceView WindowView;
		WindowView.NumDimensions = CurrentFullView.NumDimensions;
		WindowView.SampleRate = CurrentFullView.SampleRate;

		// A range entirely older than anything captured resolves empty; deliver the format with no samples.
		if (EndFrame > StartFrame)
		{
			WindowView.SampleData = CurrentFullView.SampleData.Slice(StartFrame * NumChannelsLocal, (EndFrame - StartFrame) * NumChannelsLocal);
		}

		return WindowView;
	}

	void FAudioToolkitSamplesDataProvider::ClearWindow()
	{
		NumValidWindowSamples = 0;
		NumNewWindowSamples = 0;

		// Drop the borrowed view so GetLatestData() reports empty after Stop() rather than the stale pre-Stop window.
		CurrentFullView.SampleData = TArrayView<const float>();
	}

	void FAudioToolkitSamplesDataProvider::BroadcastEmptyView(const EEmptyViewRecipients InRecipients)
	{
		// Only inline receivers hold a view into WindowBuffer.
		ForEachLiveReceiver([InRecipients](IAudioDataReceiver<FAudioToolkitFixedSampledSequenceView>& InReceiver, const TAudioDataRangeReceiverEntry<FAudioToolkitFixedSampledSequenceView>& InEntry)
		{
			const bool bIsRecipient = !InEntry.IsDeferredReceiver() && (!InEntry.bStreamReceiver || InRecipients == EEmptyViewRecipients::AllInlineReceivers);

			if (bIsRecipient)
			{
				InReceiver.SetData(FAudioToolkitFixedSampledSequenceView());
			}
		});
	}

	void FAudioToolkitSamplesDataProvider::ResetAllReceivers()
	{
		// A reset under way reaches every receiver, so one started from inside it would only recurse through the same SetData.
		if (bResettingAllReceivers)
		{
			return;
		}

		TGuardValue<bool> ResettingGuard(bResettingAllReceivers, true);

		// The window is cleared first, so a receiver that reads GetLatestData() from its SetData sees it empty.
		ClearWindow();
		BroadcastEmptyView(EEmptyViewRecipients::AllInlineReceivers);
		ClearAllInboxes();
	}

	void FAudioToolkitSamplesDataProvider::ResetWindowReceivers()
	{
		ClearWindow();
		BroadcastEmptyView(EEmptyViewRecipients::WindowReceivers);
	}
}
