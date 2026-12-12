// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "RealtimeRecorderTypes.h"
#include "Templates/SharedPointer.h"

#define UE_API REALTIMERECORDER_API

namespace UE::RealtimeRecorder
{
	/**
	 * Receives a recording's output. Begin and BeginAudio run on the game thread before frame delivery;
	 * frame/packet callbacks (WantsKeyframeAt, OnVideoPacket, OnAudioPacket) run in order on the
	 * recording's encode thread; Finish runs on a background finalization task (or the game thread on start failure)
	 * after the encode thread has stopped. Wants* queries and GetOutputPath must be safe to
	 * call from any thread during recording and after Finish.
	 */
	class ISink
	{
	public:
		virtual ~ISink() = default;

		/** Human-readable description of this sink for logging. */
		virtual FString GetDescription() const = 0;

		/** Called once, before the first frame. Returns false with OutError to fail the recording's start. */
		virtual bool Begin(const FVideoStreamInfo& VideoInfo, FString& OutError) = 0;

		/**
		 * Whether the frame presented at PresentationTime (MediaTimescale ticks) should be a keyframe, for instance because
		 * it starts a fragment. Asked before each frame is encoded.
		 */
		virtual bool WantsKeyframeAt(int64 PresentationTime) { return false; }

		/** Receives an encoded video access unit on the encode thread. */
		virtual void OnVideoPacket(const FEncodedVideoPacket& Packet) {}

		/** Whether the sink takes encoded audio packets. */
		virtual bool WantsEncodedAudio() const { return false; }

		/** Called once after Begin when the recording has audio, before any audio packet. */
		virtual bool BeginAudio(const FAudioStreamInfo& AudioInfo, FString& OutError) { return true; }

		/** Receives an encoded audio packet on the encode thread, interleaved with video packets in arrival order. */
		virtual void OnAudioPacket(const FEncodedAudioPacket& Packet) {}

		/** Finalizes the sink after the last frame. bKeepOutput is false when the recording is discarded. Returns false with OutError on failure. */
		virtual bool Finish(bool bKeepOutput, FString& OutError) = 0;

		/** The file the sink writes, if any. Must remain safe to call from any thread during recording and after Finish. */
		virtual FString GetOutputPath() const { return FString(); }

		/** Register retained files before releasing their reservations in Finish(true). Append those same references here. */
		virtual void GetCreatedFiles(TArray<TSharedRef<FRecordedFile>>& OutFiles) const {}

		/** Optional: returns true with OutError if an asynchronous sink error occurred while recording. Safe to call from any thread. */
		virtual bool HasFailed(FString& OutError) const { return false; }
	};

	/** Options configuring the fragmented MP4 sink created by MakeMp4Sink. */
	struct FMp4SinkOptions
	{
		/** Duration of each fragment, which bounds what a crash loses; fragments start on keyframes. */
		double FragmentSeconds = 0.5;
		/**
		 * Write to <FilePath>.partial and rename on finalize, so an interrupted recording is recognisable and
		 * RecoverPartialMp4 can trim it to its last complete fragment.
		 */
		bool bWritePartialFile = true;
	};

	/** A fragmented MP4 writer (MP4Muxer). FilePath is absolute. */
	[[nodiscard]] UE_API TSharedRef<ISink, ESPMode::ThreadSafe> MakeMp4Sink(const FString& FilePath, const FMp4SinkOptions& Options = FMp4SinkOptions());

	/** Summary of an interrupted fragmented MP4 recovered by RecoverPartialMp4. */
	struct FMp4RecoveryResult
	{
		/** Final path of the recovered .mp4 file after stripping the ".partial" suffix. */
		FString RecoveredPath;
		/** Number of complete moof+mdat fragments preserved in the recovered file. */
		int32 CompleteFragments = 0;
		/** Total bytes retained in the recovered file. */
		int64 BytesKept = 0;
		/** Trailing incomplete bytes truncated from the partial file. */
		int64 BytesTrimmed = 0;
	};

	/**
	 * Trims PartialPath (an interrupted fragmented MP4) after its last complete `moof`+`mdat` fragment and renames it
	 * to drop the ".partial" suffix. Preserves standard ISO/IEC 14496-12 fragmented headers (`mvhd.duration == 0`)
	 * without rewriting movie timing boxes. Returns false with OutError if the file has no complete fragment.
	 */
	UE_API bool RecoverPartialMp4(const FString& PartialPath, FMp4RecoveryResult& OutResult, FString& OutError);
}

#undef UE_API
