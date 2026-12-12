// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RecorderMp4Writer.h"

#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"
#include "Misc/Timespan.h"
#include "MP4Utilities.h"
#include "RealtimeRecorderLog.h"
#include "Tasks/Task.h"

namespace UE::RealtimeRecorder
{
	FRecorderMp4Writer::~FRecorderMp4Writer()
	{
		Abort();
		if (FinishedEvent != nullptr)
		{
			FPlatformProcess::ReturnSynchEventToPool(FinishedEvent);
			FinishedEvent = nullptr;
		}
	}

	bool FRecorderMp4Writer::IsOpen() const
	{
		return GetMuxerSnapshot().IsValid();
	}

	TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> FRecorderMp4Writer::GetMuxerSnapshot() const
	{
		FScopeLock Lock(&QueueLock);
		return Muxer;
	}

	TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> FRecorderMp4Writer::TakeMuxer()
	{
		FScopeLock Lock(&QueueLock);
		return MoveTemp(Muxer);
	}

	int32 FRecorderMp4Writer::AddTrack(const IMP4RawMuxer::FTrackSpec& Spec, uint32 DefaultSampleDuration)
	{
		check(!IsOpen());
		FTrack& Track = Tracks.AddDefaulted_GetRef();
		Track.Spec = Spec;
		Track.DefaultSampleDuration = DefaultSampleDuration;
		return Tracks.Num() - 1;
	}

	bool FRecorderMp4Writer::Open(const FString& InFilename, double FragmentSeconds, FString& OutError)
	{
		check(!IsOpen());
		Filename = InFilename;
		TSharedRef<IMP4RawMuxer, ESPMode::ThreadSafe> NewMuxer = IMP4RawMuxer::Create();

		// Match IMP4RawMuxer's own default of 500 ms when InterleaveDuration is zero or negative,
		// and cap fragment duration so the muxer cannot retain unbounded encoded samples in memory.
		constexpr double MaxFragmentSeconds = 60.0;
		const double EffectiveFragmentSeconds = FragmentSeconds > 0.0 ? FMath::Min(FragmentSeconds, MaxFragmentSeconds) : 0.5;
		IMP4RawMuxer::FConfiguration Configuration;
		Configuration.OutputFilename = Filename;
		Configuration.MuxMode = IMP4RawMuxer::FConfiguration::EMuxMode::Fragmented;
		Configuration.InterleaveDuration = FTimespan::FromSeconds(EffectiveFragmentSeconds);
		if (!NewMuxer->Configure(Configuration))
		{
			OutError = FString::Printf(TEXT("MP4 muxer configuration failed: %s"), *NewMuxer->GetLastError());
			return false;
		}

		for (FTrack& Track : Tracks)
		{
			Track.MuxerIndex = NewMuxer->AddTrack(Track.Spec);
			if (Track.MuxerIndex == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("MP4 muxer refused a track: %s"), *NewMuxer->GetLastError());
				return false;
			}
			// The muxer's own conversion, so the mirrored fragment boundaries match its accounting exactly.
			Track.FragmentDuration = MP4Utilities::ConvertToTimescale(Track.Spec.Timescale, Configuration.InterleaveDuration.GetTicks(), static_cast<uint32>(ETimespan::TicksPerSecond));
			if (Track.FragmentDuration <= 0)
			{
				OutError = TEXT("MP4 fragment duration is too small for the track timescale");
				return false;
			}
		}

		FinishedEvent = FPlatformProcess::GetSynchEventFromPool(true);
		{
			FScopeLock Lock(&QueueLock);
			Muxer = NewMuxer;
		}

		IMP4RawMuxer::FRequestTrackDataDelegate RequestDelegate;
		RequestDelegate.BindThreadSafeSP(this, &FRecorderMp4Writer::OnSamplesRequested);
		IMP4RawMuxer::FStatusDelegate StatusDelegate;
		StatusDelegate.BindThreadSafeSP(this, &FRecorderMp4Writer::OnMuxerStatus);
		if (!NewMuxer->Start(RequestDelegate, StatusDelegate))
		{
			OutError = FString::Printf(TEXT("MP4 muxer failed to start: %s"), *NewMuxer->GetLastError());
			TakeMuxer();
			return false;
		}
		return true;
	}

	bool FRecorderMp4Writer::IsFragmentStart(int32 TrackIndex, int64 PresentationTime) const
	{
		FScopeLock Lock(&ProducerLock);
		const FTrack& Track = Tracks[TrackIndex];
		if (!Track.bHasLastPresentationTime)
		{
			return true;
		}
		// The muxer stops asking for a track's samples once their durations reach the fragment duration; the sample
		// after the one that reached it opens the next fragment.
		return Track.AccumulatedDuration + (PresentationTime - Track.LastPresentationTime) >= Track.FragmentDuration;
	}

	void FRecorderMp4Writer::AddSample(int32 TrackIndex, TConstArrayView<uint8> Data, int64 PresentationTime, bool bIsKeyframe)
	{
		if (MuxerStatus.load() == static_cast<int32>(IMP4RawMuxer::EStatus::Failed))
		{
			return;
		}
		TOptional<FPendingSample> Completed;
		{
			FScopeLock Lock(&ProducerLock);
			FTrack& Track = Tracks[TrackIndex];
			if (Track.bHasLastPresentationTime)
			{
				const int64 Duration = FMath::Clamp<int64>(PresentationTime - Track.LastPresentationTime, 1, MAX_uint32);
				Track.AccumulatedDuration += Duration;
				if (Track.AccumulatedDuration >= Track.FragmentDuration)
				{
					Track.AccumulatedDuration -= Track.FragmentDuration;
				}
				Track.LastDuration = static_cast<uint32>(Duration);
				if (Track.HeldBack.IsSet())
				{
					Track.HeldBack->Duration = static_cast<uint32>(Duration);
					Completed = MoveTemp(Track.HeldBack);
					Track.HeldBack.Reset();
				}
			}
			Track.LastPresentationTime = PresentationTime;
			Track.bHasLastPresentationTime = true;

			FPendingSample& Sample = Track.HeldBack.Emplace();
			Sample.Data = TArray<uint8>(Data.GetData(), Data.Num());
			Sample.PresentationTime = PresentationTime;
			Sample.SampleNumber = Track.NextSampleNumber++;
			Sample.bIsKeyframe = bIsKeyframe;
		}
		if (Completed.IsSet())
		{
			Enqueue(TrackIndex, MoveTemp(Completed.GetValue()));
		}
	}

	bool FRecorderMp4Writer::Finish(double LastSampleSeconds, double TimeoutSeconds, FString& OutError)
	{
		TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> ActiveMuxer = GetMuxerSnapshot();
		if (!ActiveMuxer.IsValid())
		{
			OutError = TEXT("the MP4 file was never opened");
			return false;
		}

		bool bAnySamples = false;
		for (int32 TrackIndex = 0; TrackIndex < Tracks.Num(); ++TrackIndex)
		{
			TOptional<FPendingSample> Last;
			{
				FScopeLock Lock(&ProducerLock);
				FTrack& Track = Tracks[TrackIndex];
				if (Track.HeldBack.IsSet())
				{
					const uint32 FallbackDuration = Track.DefaultSampleDuration > 0
						? Track.DefaultSampleDuration
						: FMath::Max<uint32>(1, static_cast<uint32>(FMath::RoundToInt64(LastSampleSeconds * Track.Spec.Timescale)));
					Track.HeldBack->Duration = Track.LastDuration > 0 ? Track.LastDuration : FallbackDuration;
					Track.HeldBack->bIsFinal = true;
					Last = MoveTemp(Track.HeldBack);
					Track.HeldBack.Reset();
				}
			}
			if (Last.IsSet())
			{
				bAnySamples = true;
				Enqueue(TrackIndex, MoveTemp(Last.GetValue()));
			}
			else
			{
				// A track without samples must still be ended, or the muxer waits for it forever.
				FPendingSample Empty;
				Empty.bIsFinal = true;
				Empty.SampleNumber = Tracks[TrackIndex].NextSampleNumber;
				Enqueue(TrackIndex, MoveTemp(Empty));
			}
		}

		const bool bSignaled = FinishedEvent->Wait(FTimespan::FromSeconds(TimeoutSeconds));
		const bool bFinished = bSignaled && MuxerStatus.load() == static_cast<int32>(IMP4RawMuxer::EStatus::Finished);
		if (!bFinished)
		{
			OutError = bAnySamples
				? FString::Printf(TEXT("the MP4 muxer %s: %s"), bSignaled ? TEXT("failed") : TEXT("did not finish in time"), *ActiveMuxer->GetLastError())
				: FString(TEXT("no samples were recorded"));
		}
		TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> ClosingMuxer = TakeMuxer();
		if (!ClosingMuxer.IsValid())
		{
			ClosingMuxer = MoveTemp(ActiveMuxer);
		}
		ActiveMuxer.Reset();
		if (bFinished)
		{
			ClosingMuxer->StopAndClose();
			ClosingMuxer.Reset();
		}
		else
		{
			// The muxer did not finish cleanly within TimeoutSeconds (timed out or aborted on overflow);
			// run StopAndClose on a background task with a bounded wait so a wedged muxer thread cannot block finalization indefinitely.
			const TSharedRef<std::atomic<bool>> bClosed = MakeShared<std::atomic<bool>>(false);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [TimedOutMuxer = MoveTemp(ClosingMuxer), Self = AsShared(), bClosed]() mutable
			{
				TimedOutMuxer->StopAndClose();
				TimedOutMuxer.Reset();
				bClosed->store(true);
			});
			const double CloseStart = FPlatformTime::Seconds();
			constexpr double TimedOutCloseWaitSeconds = 1.0;
			while (!bClosed->load() && FPlatformTime::Seconds() - CloseStart < TimedOutCloseWaitSeconds)
			{
				FPlatformProcess::SleepNoStats(0.005f);
			}
		}
		return bFinished;
	}

	void FRecorderMp4Writer::Abort()
	{
		if (TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> ClosingMuxer = TakeMuxer())
		{
			ClosingMuxer->StopAndClose();
		}
	}

	bool FRecorderMp4Writer::HasFailed(FString& OutError) const
	{
		if (MuxerStatus.load() != static_cast<int32>(IMP4RawMuxer::EStatus::Failed))
		{
			return false;
		}
		if (TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> MuxerSnapshot = GetMuxerSnapshot())
		{
			OutError = MuxerSnapshot->GetLastError();
		}
		if (OutError.IsEmpty())
		{
			OutError = TEXT("the MP4 muxer failed");
		}
		return true;
	}

	void FRecorderMp4Writer::OnSamplesRequested(const TArray<IMP4RawMuxer::FSampleRequest>& Requests)
	{
		for (const IMP4RawMuxer::FSampleRequest& Request : Requests)
		{
			const int32 TrackIndex = Tracks.IndexOfByPredicate([&Request](const FTrack& Track) { return Track.MuxerIndex == Request.TrackIndex; });
			if (TrackIndex == INDEX_NONE)
			{
				continue;
			}
			{
				FScopeLock Lock(&QueueLock);
				// Ignore repeated requests for samples that have already been handed over to the muxer.
				if (Request.SampleNumber < Tracks[TrackIndex].NextHandedOverSampleNumber)
				{
					continue;
				}
				Tracks[TrackIndex].RequestedSampleNumber = Request.SampleNumber;
				Tracks[TrackIndex].bHasOutstandingRequest = true;
			}
			Feed(TrackIndex);
		}
	}

	void FRecorderMp4Writer::OnMuxerStatus(IMP4RawMuxer::EStatus Status)
	{
		MuxerStatus.store(static_cast<int32>(Status));
		if (Status == IMP4RawMuxer::EStatus::Failed)
		{
			{
				FScopeLock Lock(&QueueLock);
				for (FTrack& Track : Tracks)
				{
					Track.ReadyQueue.Empty();
				}
			}
			if (TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> MuxerSnapshot = GetMuxerSnapshot())
			{
				UE_LOGF(LogRealtimeRecorder, Error, "MP4 muxer failed writing \"%ls\": %ls", *Filename, *MuxerSnapshot->GetLastError());
			}
		}
		FinishedEvent->Trigger();
	}

	void FRecorderMp4Writer::Enqueue(int32 TrackIndex, FPendingSample&& Sample)
	{
		constexpr int64 MaxReadyBytesPerTrack = 256LL * 1024 * 1024;
		bool bOverflowed = false;
		{
			FScopeLock Lock(&QueueLock);
			if (MuxerStatus.load() == static_cast<int32>(IMP4RawMuxer::EStatus::Failed))
			{
				return;
			}
			const int64 SampleBytes = static_cast<int64>(sizeof(FPendingSample)) + Sample.Data.Num();
			if (!Sample.bIsFinal && Tracks[TrackIndex].ReadyQueueBytes + SampleBytes > MaxReadyBytesPerTrack)
			{
				MuxerStatus.store(static_cast<int32>(IMP4RawMuxer::EStatus::Failed));
				for (FTrack& Track : Tracks)
				{
					Track.ReadyQueue.Empty();
					Track.ReadyQueueBytes = 0;
				}
				bOverflowed = true;
			}
			else
			{
				Tracks[TrackIndex].ReadyQueueBytes += SampleBytes;
				Tracks[TrackIndex].ReadyQueue.Add(MoveTemp(Sample));
			}
		}
		if (bOverflowed)
		{
			UE_LOGF(LogRealtimeRecorder, Error, "MP4 writer track %d exceeded %lld queued bytes writing \"%ls\"; aborting muxer queue to prevent unbounded memory growth",
				TrackIndex, MaxReadyBytesPerTrack, *Filename);
			if (FinishedEvent != nullptr)
			{
				FinishedEvent->Trigger();
			}
			return;
		}
		Feed(TrackIndex);
	}

	void FRecorderMp4Writer::Feed(int32 TrackIndex)
	{
		FPendingSample Sample;
		int32 MuxerIndex = INDEX_NONE;
		{
			FScopeLock Lock(&QueueLock);
			FTrack& Track = Tracks[TrackIndex];
			// A request can be repeated after its sample was handed over; only the head of the queue matching the request may answer it.
			if (!Track.bHasOutstandingRequest || Track.ReadyQueue.IsEmpty()
				|| Track.ReadyQueue[0].SampleNumber != Track.RequestedSampleNumber)
			{
				return;
			}
			Sample = MoveTemp(Track.ReadyQueue[0]);
			const int64 SampleBytes = static_cast<int64>(sizeof(FPendingSample)) + Sample.Data.Num();
			Track.ReadyQueueBytes = FMath::Max<int64>(0, Track.ReadyQueueBytes - SampleBytes);
			Track.ReadyQueue.RemoveAt(0, EAllowShrinking::No);
			Track.bHasOutstandingRequest = false;
			Track.NextHandedOverSampleNumber = Sample.SampleNumber + 1;
			MuxerIndex = Track.MuxerIndex;
		}

		TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> MuxerSnapshot = GetMuxerSnapshot();
		if (!MuxerSnapshot.IsValid())
		{
			return;
		}
		IMP4RawMuxer::FTrackSample TrackSample;
		TrackSample.Data = TConstArrayView64<uint8>(Sample.Data.GetData(), Sample.Data.Num());
		TrackSample.Duration = Sample.Duration;
		TrackSample.DTS = Sample.PresentationTime;
		TrackSample.PTS = Sample.PresentationTime;
		TrackSample.SampleNumber = Sample.SampleNumber;
		TrackSample.bIsKeyframe = Sample.bIsKeyframe;
		TrackSample.bIsFinalSample = Sample.bIsFinal;
		if (MuxerSnapshot->AddTrackSample(MuxerIndex, TrackSample))
		{
			SamplesHandedOver.fetch_add(Sample.Data.IsEmpty() ? 0 : 1, std::memory_order_relaxed);
		}
		else
		{
			UE_LOGF(LogRealtimeRecorder, Error, "MP4 muxer rejected sample %u of track %d: %ls", Sample.SampleNumber, TrackIndex, *MuxerSnapshot->GetLastError());
		}
	}
}
