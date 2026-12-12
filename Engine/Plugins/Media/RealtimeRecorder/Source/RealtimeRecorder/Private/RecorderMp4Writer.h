// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/CriticalSection.h"
#include "Misc/Optional.h"
#include "MP4Muxer.h"
#include "Templates/SharedPointer.h"

#include <atomic>

class FEvent;

namespace UE::RealtimeRecorder
{
	/**
	 * Writes tracks to a fragmented MP4 through IMP4RawMuxer.
	 *
	 * The muxer pulls: its worker thread asks for sample N of a track through FRequestTrackDataDelegate and rejects any
	 * sample it has not asked for. A recorder pushes samples as encoders produce them, so each track keeps a queue and
	 * hands its head over whenever the outstanding request matches it, from whichever thread gets there first (the
	 * producer after a push, or the muxer worker after a request). The muxer collects InterleaveDuration of every
	 * track and then writes one `moof`/`mdat` fragment.
	 *
	 * A sample's duration has to be known when it is handed over, but a realtime sample's duration is only known when
	 * the next one arrives, so each track holds its newest sample back until its successor (or Finish) supplies it.
	 */
	class FRecorderMp4Writer : public TSharedFromThis<FRecorderMp4Writer, ESPMode::ThreadSafe>
	{
	public:
		FRecorderMp4Writer() = default;
		~FRecorderMp4Writer();

		/** Adds a track before Open. DefaultSampleDuration (in track timescale ticks, 0 to fall back to Finish's LastSampleSeconds) is used if the track has only one sample. Returns its index. */
		int32 AddTrack(const IMP4RawMuxer::FTrackSpec& Spec, uint32 DefaultSampleDuration = 0);

		/** Creates the file and starts the muxer. FragmentSeconds defaults to 0.5 s when <= 0 and is capped at 60 s. */
		bool Open(const FString& InFilename, double FragmentSeconds, FString& OutError);

		/** Whether a sample of Track presented at PresentationTime would start a new fragment of that track. */
		bool IsFragmentStart(int32 Track, int64 PresentationTime) const;

		/** Adds the next sample of Track, presented at PresentationTime in the track's timescale. Call serially in presentation order for each track. */
		void AddSample(int32 Track, TConstArrayView<uint8> Data, int64 PresentationTime, bool bIsKeyframe);

		/**
		 * Hands over each track's held-back sample with the duration of the sample before it (LastSampleSeconds for a
		 * track with a single sample), waits up to TimeoutSeconds for the muxer to write everything, and closes the file.
		 */
		bool Finish(double LastSampleSeconds, double TimeoutSeconds, FString& OutError);

		/** Stops immediately without finalizing; the file keeps the fragments already written. */
		void Abort();

		bool IsOpen() const;
		bool HasFailed(FString& OutError) const;
		int64 GetSamplesWritten() const { return SamplesHandedOver.load(std::memory_order_relaxed); }

	private:
		struct FPendingSample
		{
			TArray<uint8> Data;
			int64 PresentationTime = 0;
			uint32 Duration = 0;
			uint32 SampleNumber = 0;
			bool bIsKeyframe = false;
			bool bIsFinal = false;
		};

		struct FTrack
		{
			IMP4RawMuxer::FTrackSpec Spec;
			int32 MuxerIndex = INDEX_NONE;
			int64 FragmentDuration = 0;
			uint32 DefaultSampleDuration = 0;

			// Guarded by QueueLock.
			TArray<FPendingSample> ReadyQueue;
			int64 ReadyQueueBytes = 0;
			uint32 RequestedSampleNumber = 0;
			uint32 NextHandedOverSampleNumber = 0;
			bool bHasOutstandingRequest = false;

			// Producer side.
			TOptional<FPendingSample> HeldBack;
			uint32 NextSampleNumber = 0;
			// Mirrors the muxer's per-track interleave accounting so fragment starts are known before encoding.
			int64 AccumulatedDuration = 0;
			// Presentation times can be negative (codec priming), so no value of it can mean "none yet".
			int64 LastPresentationTime = 0;
			bool bHasLastPresentationTime = false;
			uint32 LastDuration = 0;
		};

		void OnSamplesRequested(const TArray<IMP4RawMuxer::FSampleRequest>& Requests);
		void OnMuxerStatus(IMP4RawMuxer::EStatus Status);
		void Enqueue(int32 Track, FPendingSample&& Sample);
		void Feed(int32 Track);
		TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> GetMuxerSnapshot() const;
		TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> TakeMuxer();

		// Guarded by QueueLock.
		TSharedPtr<IMP4RawMuxer, ESPMode::ThreadSafe> Muxer;
		TArray<FTrack> Tracks;
		FString Filename;

		mutable FCriticalSection QueueLock;
		mutable FCriticalSection ProducerLock;

		std::atomic<int64> SamplesHandedOver{ 0 };
		std::atomic<int32> MuxerStatus{ -1 };
		FEvent* FinishedEvent = nullptr;
	};
}
