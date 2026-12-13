// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/IntPoint.h"
#include "Templates/SharedPointer.h"

#define UE_API REALTIMERECORDER_API

namespace UE::RealtimeRecorder
{
	/** Ticks per second of every presentation time and duration the recorder hands to sinks. */
	inline constexpr uint32 MediaTimescale = 90000;

	/** Stage in the frame pipeline where a game viewport is captured. */
	enum class ECapturePoint : uint8
	{
		/** The viewport's region of its window back buffer when Slate presents it, UI included. */
		Presented,
		/** The viewport's own render target after each draw: the 3D view and HUD canvas, without Slate or UMG. */
		Rendered,
	};

	/** How the recorder paces and timestamps incoming frames. */
	enum class ETimingMode : uint8
	{
		/** Frames are taken at the requested frame rate and stamped with the FPlatformTime of their capture. */
		WallClock,
		/** Every frame the producer delivers is recorded, stamped with the producer's FFrameTiming::SampleSeconds. */
		Provided,
	};

	/** Video codec used to encode recorded frames. */
	enum class EVideoCodec : uint8
	{
		/** Hardware H.264 / AVC. */
		H264,
		/** Software VP9 via libvpx. */
		VP9,
	};

	/** Audio codec used when recording audio alongside video. */
	enum class EAudioCodec : uint8
	{
		/** AAC where an AAC encoder exists (Windows: Media Foundation), otherwise Opus. */
		Auto,
		/** AAC-LC audio encoding. */
		AAC,
		/** Opus audio encoding via libopus. */
		Opus,
	};

	/** Lifecycle state of a recording. */
	enum class ERecordingState : uint8
	{
		/** Initializing encoder, sinks, and producers. */
		Opening,
		/** Actively capturing and writing frames. */
		Recording,
		/** Draining pending frames and finalizing output files. */
		Finalizing,
		/** Finished cleanly and output is ready on disk. */
		Finalized,
		/** Stopped and output deleted by caller request. */
		Discarded,
		/** Stopped due to an error; output may be incomplete or missing. */
		Failed,
	};

	/** Reason a recording stopped. */
	enum class EStopReason : uint8
	{
		/** Recording has not stopped yet. */
		None,
		/** Stopped explicitly by the caller. */
		Requested,
		/** Reached MaxDurationSeconds. */
		DurationLimit,
		/** Source viewport closed or became invalid. */
		ViewportClosed,
		/** Output volume free disk space fell below MinFreeDiskBytes. */
		DiskSpace,
		/** Stopped due to an encoder, sink, or pipeline error. */
		Error,
		/** Stopped because the engine or subsystem is shutting down. */
		Shutdown,
	};

	/** Outcome of pushing a frame into a recording on the render thread. */
	enum class EPushFrameResult : uint8
	{
		/** Frame was accepted into capture. */
		Accepted,
		/** Recording is not accepting frames or no source texture was given. */
		NotAccepting,
		/** Frame was skipped (warm-up, FirstEngineFrame, invalid region, or non-increasing SampleSeconds). */
		Skipped,
		/** PushWaitTimeoutSeconds ran out waiting for the previous copy or encode-queue space. */
		WaitTimedOut,
		/** Capturer refused the frame because all output buffers were busy. */
		CaptureRefused,
	};

	/** Returns a printable string name for an ECapturePoint value. */
	UE_API const TCHAR* LexToString(ECapturePoint Value);
	/** Returns a printable string name for an EVideoCodec value. */
	UE_API const TCHAR* LexToString(EVideoCodec Value);
	/** Returns a printable string name for an EAudioCodec value. */
	UE_API const TCHAR* LexToString(EAudioCodec Value);
	/** Returns a printable string name for an ERecordingState value. */
	UE_API const TCHAR* LexToString(ERecordingState Value);
	/** Returns a printable string name for an EStopReason value. */
	UE_API const TCHAR* LexToString(EStopReason Value);

	/**
	 * SourceSize scaled down to fit MaxLongEdge on its longer edge, keeping its aspect and never scaling up, rounded down
	 * to even numbers as encoders need. MaxLongEdge 0 skips scaling. Returns zero if either fitted dimension is below two pixels.
	 */
	[[nodiscard]] UE_API FIntPoint FitEncodeSize(FIntPoint SourceSize, int32 MaxLongEdge);

	/** When and what a producer's frame shows. */
	struct FFrameTiming
	{
		/** FPlatformTime::Seconds() when the frame was presented or rendered. */
		double CaptureSeconds = 0.0;
		/** GFrameCounter of the engine frame that drew it. */
		uint64 EngineFrame = 0;
		/** Caller-provided sample time in seconds, used only with ETimingMode::Provided; must increase. */
		double SampleSeconds = 0.0;
		/** True when an 8-bit non-sRGB source texture holds linear-color values that require sRGB encoding on output. */
		bool bSourceIsLinear = false;
	};

	/** Timing and index metadata for one recorded frame in the output. */
	struct FFrameRecord
	{
		/** Zero-based index of this frame in the recording. */
		int32 FrameIndex = 0;
		/** GFrameCounter of the engine frame that drew this frame. */
		uint64 EngineFrame = 0;
		/** FPlatformTime::Seconds() when the frame was captured. */
		double CaptureSeconds = 0.0;
		/** The frame's sample time in seconds: the capture time, or with ETimingMode::Provided the caller's; PresentationTime counts from the first frame's. */
		double SampleSeconds = 0.0;
		/** Presentation time in MediaTimescale ticks. */
		int64 PresentationTime = 0;
		/** Frame duration in MediaTimescale ticks, clamped to the MP4 sample duration range once the next frame arrives. */
		uint32 Duration = 0;
		/** True when the encoded frame is a keyframe (IDR / sync sample). */
		bool bKeyframe = false;
	};

	/** One encoded video access unit, already in the form an MP4 sample needs. */
	struct FEncodedVideoPacket
	{
		/** Video codec that produced this packet. */
		EVideoCodec Codec = EVideoCodec::H264;
		/** H.264: length-prefixed NAL units without parameter sets. VP9: one frame or superframe. */
		TArray<uint8> Data;
		/**
		 * Codec configuration record when the encoder produced one with this packet: the AVCDecoderConfigurationRecord
		 * (avcC payload) for H.264, the VPCodecConfigurationRecord (vpcC payload, version 1) for VP9. Empty otherwise.
		 */
		TArray<uint8> CodecConfiguration;
		/** Timing and index metadata for the frame encoded in this packet. */
		FFrameRecord Frame;
	};

	/** Static format metadata for a recording's video stream, passed to ISink::Begin. */
	struct FVideoStreamInfo
	{
		/** Video codec of the stream. */
		EVideoCodec Codec = EVideoCodec::H264;
		/** Encoded frame dimensions in pixels. */
		FIntPoint Size = FIntPoint::ZeroValue;
		/** Nominal frame rate in frames per second. */
		int32 FrameRate = 30;
		/** Video encoder backend name (e.g. NVENC or libvpx). */
		FString Backend;
	};

	/** Static format metadata for a recording's audio stream, passed to ISink::BeginAudio. */
	struct FAudioStreamInfo
	{
		/** Audio codec of the stream. */
		EAudioCodec Codec = EAudioCodec::AAC;
		/** Audio sample rate in Hz. */
		int32 SampleRate = 48000;
		/** Number of interleaved audio channels. */
		int32 NumChannels = 2;
		/** Samples per channel in each packet: 1024 for AAC-LC, 960 for 20 ms Opus. */
		int32 SamplesPerPacket = 1024;
		/** Samples the decoder discards at the start (Opus pre-skip); written to dOps. */
		int32 PreSkip = 0;
		/** AAC: AudioSpecificConfig (esds payload). Opus: unused. */
		TArray<uint8> CodecConfiguration;
		/** Audio encoder backend name (e.g. WMF or libopus). */
		FString Backend;
	};

	/** One encoded audio access unit. */
	struct FEncodedAudioPacket
	{
		/** Encoded audio packet payload bytes. */
		TArray<uint8> Data;
		/** Presentation time in SampleRate ticks on the recording's timeline (zero = first video frame); may be negative for codec priming. */
		int64 PresentationTime = 0;
		/** Packet duration in SampleRate ticks. */
		uint32 Duration = 0;
	};

	/** Counters a recording publishes while it runs and in its result. */
	struct FRecordingCounters
	{
		/** Frames the producer delivered. */
		int64 SourceFrames = 0;
		/** Frames copied out because one was due (wall clock) or delivered (provided timing). */
		int64 FramesAccepted = 0;
		/** Frames successfully encoded by the video encoder. */
		int64 FramesEncoded = 0;
		/** Frames written to output sinks. */
		int64 FramesWritten = 0;
		/** Frames lost before encoding because capture capacity ran out or a GPU copy or conversion failed. */
		int64 FramesDropped = 0;
		/** CPU staging pressure, separate from waiting for the encoder. */
		int32 ReadbackWaits = 0;
		double LongestReadbackWaitSeconds = 0.0;
		int32 ReadbackDropped = 0;
		/** Pushed frames dropped because PushWaitTimeoutSeconds ran out waiting for the pipeline. */
		int64 PushWaitTimeouts = 0;
		/** Frame slots that passed while the producer delivered nothing, because it ran slower than the frame rate. */
		int64 LateSlots = 0;
		/** GPU copies that exceeded the fence wait or final drain deadline. */
		int64 FenceTimeouts = 0;
		/** Video encoder backends that failed to open before one succeeded. */
		int64 FailedEncoderOpens = 0;
		/** Video encoder errors encountered during encoding or flush. */
		int64 EncoderErrors = 0;
		/** Total encoded video bytes produced. */
		int64 BytesEncoded = 0;
		/** Number of source resolution changes observed during the recording. */
		int32 SizeChanges = 0;
		/** Audio samples per channel encoded into packets. */
		int64 AudioSamplesEncoded = 0;
		/** Audio samples per channel inserted as silence because no audio arrived in time. */
		int64 AudioSamplesSilenceInserted = 0;
		/** Audio samples per channel dropped due to queue overflow or late arrival. */
		int64 AudioSamplesDropped = 0;
		/** Audio encoder errors encountered during encoding. */
		int64 AudioEncoderErrors = 0;
	};

	/** Live progress snapshot returned by FRealtimeRecording::GetProgress. */
	struct FRecordingProgress
	{
		/** Current lifecycle state of the recording. */
		ERecordingState State = ERecordingState::Opening;
		/** Stop reason; set once the recording is stopping. */
		EStopReason StopReason = EStopReason::None;
		/** Cumulative frame, byte, and audio counters. */
		FRecordingCounters Counters;
		/** Active encoded frame dimensions in pixels. */
		FIntPoint EncodeSize = FIntPoint::ZeroValue;
		/** Video encoder backend name. */
		FString VideoBackend;
		/** Audio encoder backend name, or empty when audio is not recorded. */
		FString AudioBackend;
		/** Recorded duration so far in seconds. */
		double DurationSeconds = 0.0;
		/** Non-fatal warnings collected so far. */
		TArray<FString> Warnings;
	};

	/** Identity of one file retained by a sink. A later writer supersedes it even if that writer has already closed. */
	class FRecordedFile
	{
	public:
		UE_API explicit FRecordedFile(const FString& InPath);
		UE_API ~FRecordedFile();
		FRecordedFile(const FRecordedFile&) = delete;
		FRecordedFile& operator=(const FRecordedFile&) = delete;
		UE_API bool DeleteIfOwned() const;

		const FString Path;
	};

	/** Recording outcome, or a snapshot if a synchronous wait timed out. */
	struct FRecordingResult
	{
		/** Exact files retained by sinks, including partial output on failure. */
		TArray<TSharedRef<FRecordedFile>> CreatedFiles;

		/** Primary output file path. */
		FString FilePath;
		/** Terminal state, or Finalizing on wait timeout. */
		ERecordingState State = ERecordingState::Opening;
		/** Reason the recording stopped. */
		EStopReason StopReason = EStopReason::None;
		/** Final frame, byte, and audio counters. */
		FRecordingCounters Counters;
		/** Final encoded frame dimensions in pixels. */
		FIntPoint EncodeSize = FIntPoint::ZeroValue;
		/** Video encoder backend name. */
		FString VideoBackend;
		/** Audio encoder backend name, or empty when audio was not recorded. */
		FString AudioBackend;
		/** Total recorded duration in seconds. */
		double DurationSeconds = 0.0;
		/** Non-fatal warnings collected during the recording. */
		TArray<FString> Warnings;
		/** Error description for a failed recording or timed-out wait. */
		FString Error;
	};
}

#undef UE_API
