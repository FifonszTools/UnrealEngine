// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AsyncFunctionResult/AsyncFunctionResult.h"
#include "Containers/Map.h"
#include "Engine/EngineTypes.h"
#include "Math/IntPoint.h"
#include "Misc/Guid.h"
#include "Subsystems/EngineSubsystem.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include "RealtimeRecorderSubsystem.generated.h"

#define UE_API REALTIMERECORDER_API

class UGameViewportClient;
class USoundSubmix;
class UTextureRenderTarget2D;
class UWorld;

namespace UE::RealtimeRecorder
{
	class FRealtimeRecording;
	class FRecordedFile;
	class IAudioProducer;
	class ISink;
	class IVideoProducer;
	struct FRecordingResult;
	struct FRecordingSettings;
	enum class EVideoEncoderOpenFailure : uint8;
}

/** Source of frames for a realtime recording request. */
UENUM()
enum class ERealtimeRecordingSource : uint8
{
	/** A Game or PIE world's own game viewport. */
	GameViewport,
	/** A level or asset editor viewport, by ViewportId from ListEditorViewports (editor only). */
	EditorViewport,
	/** SourceTexture, each time the game thread ticks. */
	RenderTarget,
};

/** Stage in the frame pipeline where a game viewport is captured. */
UENUM()
enum class ERealtimeRecordingCapturePoint : uint8
{
	/** The viewport's region of the window back buffer at present, after Slate and UMG are drawn. */
	Presented,
	/** The viewport's own render target each time it renders: the 3D view and HUD canvas, without Slate or UMG. */
	Rendered,
};

/** Video codec used to encode a realtime recording. */
UENUM()
enum class ERealtimeRecordingCodec : uint8
{
	/** Hardware H.264. StartRecording raises Unavailable when no hardware encoder or free session is available. */
	H264,
	/** VP9 with libvpx on the CPU. */
	VP9,
};

#if UE_BUILD_SHIPPING
inline constexpr ERealtimeRecordingCodec DefaultRealtimeRecordingCodec = ERealtimeRecordingCodec::VP9;
#else
inline constexpr ERealtimeRecordingCodec DefaultRealtimeRecordingCodec = ERealtimeRecordingCodec::H264;
#endif

/** Audio codec used when capturing audio into a fragmented MP4. */
UENUM()
enum class ERealtimeRecordingAudioCodec : uint8
{
	/** AAC where available (Windows), otherwise Opus. */
	Auto,
	/** AAC-LC audio encoding. */
	AAC,
	/** Opus audio encoding via libopus. */
	Opus,
};

/** Lifecycle state of a realtime recording. */
UENUM()
enum class ERealtimeRecordingState : uint8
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

/** Reason a realtime recording stopped. */
UENUM()
enum class ERealtimeRecordingStopReason : uint8
{
	/** Recording has not stopped yet. */
	None,
	/** Stopped explicitly by the caller. */
	Requested,
	/** Reached MaxDurationSeconds. */
	DurationLimit,
	/** Source viewport closed or became invalid. */
	ViewportClosed,
	/** Output volume free disk space fell below the configured minimum. */
	DiskSpace,
	/** Stopped due to an encoder, sink, or pipeline error. */
	Error,
	/** Stopped because the engine or subsystem is shutting down. */
	Shutdown,
};

/** Parameters describing what and how to record. */
USTRUCT(MinimalAPI)
struct FRealtimeRecordingRequest
{
	GENERATED_BODY()

	/** Which source to capture frames from (game viewport, editor viewport, or render target). */
	UPROPERTY()
	ERealtimeRecordingSource Source = ERealtimeRecordingSource::GameViewport;

	/** Game or PIE world from ListWorlds (used when Source is GameViewport). */
	UPROPERTY()
	TObjectPtr<UWorld> World;

	/** Pipeline stage to capture from the game viewport (used when Source is GameViewport). */
	UPROPERTY()
	ERealtimeRecordingCapturePoint CapturePoint = ERealtimeRecordingCapturePoint::Presented;

	/** Editor viewport identifier from ListEditorViewports; unset uses the active level editor viewport (EditorViewport only). */
	UPROPERTY()
	FGuid ViewportId;

	/** Render target to sample each tick (used when Source is RenderTarget). */
	UPROPERTY()
	TObjectPtr<UTextureRenderTarget2D> SourceTexture;

	/** Output .mp4 file relative to GetFileDirectory(). */
	UPROPERTY()
	FString FilePath;

	/** Target recording frame rate in frames per second (1 to 120). */
	UPROPERTY()
	int32 FrameRate = 30;

	/** Target video bitrate in kbps (500 to 200000). */
	UPROPERTY()
	int32 VideoBitrateKbps = 12000;

	/** Longest edge of encoded frames in pixels (16 to 16384); larger sources scale down preserving aspect, 0 keeps the configured size. A different source aspect is padded with black. */
	UPROPERTY()
	int32 MaxResolution = 0;

	/** Video codec to encode with. */
	UPROPERTY()
	ERealtimeRecordingCodec Codec = DefaultRealtimeRecordingCodec;

	/** Whether to capture and mux audio alongside video (ignored for RenderTarget). */
	UPROPERTY()
	bool bCaptureAudio = true;

	/** Sound submix to record from; null records the world's main submix. */
	UPROPERTY()
	TObjectPtr<USoundSubmix> AudioSubmix;

	/** Audio codec to use when bCaptureAudio is true. */
	UPROPERTY()
	ERealtimeRecordingAudioCodec AudioCodec = ERealtimeRecordingAudioCodec::Auto;

	/** Number of source frames to discard before recording starts (0 to 600). */
	UPROPERTY()
	int32 WarmupFrames = 0;

	/** Maximum recording duration in seconds after warm-up; 0 records until stopped (required and > 0 for Record). */
	UPROPERTY()
	double MaxDurationSeconds = 0.0;
};

/** Opaque handle identifying a recording managed by URealtimeRecorderSubsystem. */
USTRUCT(MinimalAPI)
struct FRealtimeRecordingHandle
{
	GENERATED_BODY()

	/** Unique identifier for the recording session. */
	UPROPERTY()
	FGuid Id;
};

/** Live status and counters for an active or completed recording. */
USTRUCT(MinimalAPI)
struct FRealtimeRecordingProgress
{
	GENERATED_BODY()

	/** Handle of the recording this progress snapshot describes. */
	UPROPERTY()
	FRealtimeRecordingHandle Handle;

	/** Current lifecycle state of the recording. */
	UPROPERTY()
	ERealtimeRecordingState State = ERealtimeRecordingState::Opening;

	/** Absolute path of the output file. */
	UPROPERTY()
	FString FilePath;

	/** Recorded duration so far in seconds. */
	UPROPERTY()
	double DurationSeconds = 0.0;

	/** Number of source frames accepted for capture and encoding. */
	UPROPERTY()
	int64 FramesAccepted = 0;

	/** Number of encoded frames written to sinks. */
	UPROPERTY()
	int64 FramesWritten = 0;

	/** Number of frames dropped before encoding due to backpressure or queue limits. */
	UPROPERTY()
	int64 FramesDropped = 0;

	/** Number of frames whose GPU copy fence timed out. */
	UPROPERTY()
	int64 FenceTimeouts = 0;

	/** Number of encoder backends that failed to open before one succeeded. */
	UPROPERTY()
	int64 FailedEncoderOpens = 0;

	/** Active encoded frame dimensions in pixels. */
	UPROPERTY()
	FIntPoint EncodeSize = FIntPoint::ZeroValue;

	/** Video encoder backend in use (e.g. NVENC or libvpx). */
	UPROPERTY()
	FString VideoBackend;

	/** Audio encoder backend in use (e.g. WMF or libopus); empty when audio is not recorded. */
	UPROPERTY()
	FString AudioBackend;

	/** Non-fatal warnings collected while the recording runs. */
	UPROPERTY()
	TArray<FString> Warnings;
};

/** Final summary returned when a recording finishes. */
USTRUCT(MinimalAPI)
struct FRealtimeRecordingResult
{
	GENERATED_BODY()

	/** Handle of the finished recording. */
	UPROPERTY()
	FRealtimeRecordingHandle Handle;

	/** Absolute path of the finished output file. */
	UPROPERTY()
	FString FilePath;

	/** Terminal lifecycle state of the recording. */
	UPROPERTY()
	ERealtimeRecordingState State = ERealtimeRecordingState::Finalized;

	/** Total recorded duration in seconds. */
	UPROPERTY()
	double DurationSeconds = 0.0;

	/** Total number of encoded frames written to sinks. */
	UPROPERTY()
	int64 FramesWritten = 0;

	/** Total number of frames dropped before encoding. */
	UPROPERTY()
	int64 FramesDropped = 0;

	/** Total number of frames whose GPU copy fence timed out. */
	UPROPERTY()
	int64 FenceTimeouts = 0;

	/** Number of encoder backends that failed to open before one succeeded. */
	UPROPERTY()
	int64 FailedEncoderOpens = 0;

	/** Final encoded frame dimensions in pixels. */
	UPROPERTY()
	FIntPoint EncodeSize = FIntPoint::ZeroValue;

	/** Video encoder backend that encoded the recording. */
	UPROPERTY()
	FString VideoBackend;

	/** Audio encoder backend that encoded audio; empty when audio was not recorded. */
	UPROPERTY()
	FString AudioBackend;

	/** Reason the recording stopped. */
	UPROPERTY()
	ERealtimeRecordingStopReason StopReason = ERealtimeRecordingStopReason::None;

	/** Non-fatal warnings collected during the recording. */
	UPROPERTY()
	TArray<FString> Warnings;
};

/** Description of an engine world returned by ListWorlds. */
USTRUCT(MinimalAPI)
struct FRealtimeRecorderWorldInfo
{
	GENERATED_BODY()

	/** Pointer to the world instance. */
	UPROPERTY()
	TObjectPtr<UWorld> World;

	/** World type (Editor, PIE, or Game; other world types are not listed). */
	UPROPERTY()
	TEnumAsByte<EWorldType::Type> WorldType = EWorldType::None;

	/** Package path of the map, including any PIE prefix. */
	UPROPERTY()
	FString MapPath;

	/** PIE instance index, or INDEX_NONE outside PIE. */
	UPROPERTY()
	int32 PIEInstance = INDEX_NONE;

	/** True when this Game or PIE world has a game viewport that a GameViewport request can record. Editor worlds never have one. */
	UPROPERTY()
	bool bHasViewport = false;
};

/** Completes when a recording's file is final; raises "[Code] Reason" if it failed. */
UCLASS(MinimalAPI)
class UAsyncResultRealtimeRecording : public UAsyncFunctionResult
{
	GENERATED_BODY()

public:
	/** Final recording result populated when the async operation completes successfully. */
	UPROPERTY()
	FRealtimeRecordingResult Value;

	/** Completes this async result with InValue and broadcasts completion listeners. */
	bool SetValue(FRealtimeRecordingResult InValue)
	{
		return MaybeBroadcastSuccessfulCompletion(MoveTemp(InValue), Value);
	}
};

/**
 * Records a live viewport or render target to a fragmented MP4 with optional audio. It owns the
 * start, progress, stop and finalization of recordings; several can run at once, each with its own encoder session.
 *
 * Failures raise "[Code] Reason" with BadRequest, NotFound or Unavailable.
 */
UCLASS(MinimalAPI)
class UE_EXPERIMENTAL(6.0, "The Realtime Recorder API may change without deprecation.") URealtimeRecorderSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	// UEngineSubsystem
	UE_API virtual void Deinitialize() override;

	/**
	 * Starts a recording for Request and returns its handle. Raises BadRequest for an invalid request; NotFound when
	 * World is not live, has no viewport, or ViewportId names no open viewport; Unavailable when no encoder can open on
	 * this device.
	 */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API FRealtimeRecordingHandle StartRecording(const FRealtimeRecordingRequest& Request);

	/**
	 * Stops a recording and returns an async result that completes once the file is finalized. Raises with the reason if
	 * the recording failed or the handle is unknown, and BadRequest while it runs if another system started it from C++
	 * with its own sinks.
	 */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API UAsyncResultRealtimeRecording* StopRecording(FRealtimeRecordingHandle Handle);

	/** Starts a recording, waits MaxDurationSeconds (required), and stops it in one awaitable call. */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API UAsyncResultRealtimeRecording* Record(const FRealtimeRecordingRequest& Request);

	/**
	 * Stops the recording and deletes its output. Raises NotFound for an unknown handle, and BadRequest for one another
	 * system started from C++ with its own sinks (that system owns the file).
	 */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API void DiscardRecording(FRealtimeRecordingHandle Handle);

	/** Returns the current progress and counters for Handle. Raises NotFound for an unknown handle. */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API FRealtimeRecordingProgress GetProgress(FRealtimeRecordingHandle Handle) const;

	/** Returns handles for recordings started in this session, running or finished, including ones started from C++. */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API TArray<FRealtimeRecordingHandle> ListRecordings() const;

	/** Returns the absolute folder that request FilePaths are relative to (Saved/RealtimeRecordings). */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API FString GetFileDirectory() const;

	/** Lists Editor, PIE, and Game worlds in the engine's world contexts, with whether each has a recordable game viewport. */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API TArray<FRealtimeRecorderWorldInfo> ListWorlds() const;

	/** C++: records ViewportClient directly. Returns an invalid handle with OutError on failure. */
	UE_API FRealtimeRecordingHandle StartRecording(UGameViewportClient& ViewportClient, const FRealtimeRecordingRequest& Request, FString& OutError);

	/** C++: custom producers and sinks. Request supplies the frame rate, codecs and limits; its source fields are ignored. */
	UE_API FRealtimeRecordingHandle StartRecording(const TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>& Producer,
		const TSharedPtr<UE::RealtimeRecorder::IAudioProducer, ESPMode::ThreadSafe>& AudioProducer,
		TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks,
		const FRealtimeRecordingRequest& Request, FString& OutError);

	/**
	 * C++: custom producers and sinks with every recording setting, for layers that need provided sample timing, a
	 * first-engine-frame cutoff or an exact encode size. Settings are used as given; the caller validates them.
	 * OutEncoderFailure, if given, classifies a video encoder that did not open (NoHardwareH264: VP9 may still work).
	 */
	UE_API FRealtimeRecordingHandle StartRecording(const TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>& Producer,
		const TSharedPtr<UE::RealtimeRecorder::IAudioProducer, ESPMode::ThreadSafe>& AudioProducer,
		TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks,
		const UE::RealtimeRecorder::FRecordingSettings& Settings, FString& OutError,
		UE::RealtimeRecorder::EVideoEncoderOpenFailure* OutEncoderFailure = nullptr);

	/** C++: the recording behind Handle, for per-frame records and counters; null if unknown. */
	UE_API TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> FindRecording(FRealtimeRecordingHandle Handle) const;

	/** Callback type that resolves EditorViewport sources into a video producer. */
	using FEditorViewportResolver = TFunction<TSharedPtr<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>(const FGuid& ViewportId, FString& OutError)>;

	/** Registers the EditorViewport resolver (set by the RealtimeRecorderEditor module; null outside the editor). */
	UE_API void SetEditorViewportResolver(FEditorViewportResolver Resolver);

	/** Validates a request and resolves FilePath to an absolute path. Returns false with "[Code] Reason" in OutError. */
	UE_API bool ValidateRequest(const FRealtimeRecordingRequest& Request, FString& OutAbsolutePath, FString& OutError) const;

private:
	struct FRecordingEntry
	{
		TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> Recording;
		FString FilePath;
		/** All non-empty sink output paths owned by this recording (used for collision checks). */
		TArray<FString> OutputPaths;
		TArray<TSharedRef<UE::RealtimeRecorder::FRecordedFile>> CreatedFiles;
		bool bFinished = false;
		bool bDiscardRequested = false;
		/** Started from C++ with the caller's own sinks: the caller owns its lifecycle and output, so scripts cannot stop or discard it. */
		bool bOwnedByCaller = false;
		int64 FramesAccepted = 0;
		FRealtimeRecordingResult Result;
		FString Error;
	};

	FRealtimeRecordingHandle StartFromRequest(const FRealtimeRecordingRequest& Request, FString& OutError);
	FRealtimeRecordingHandle StartWithProducer(const TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>& Producer,
		const TSharedPtr<UE::RealtimeRecorder::IAudioProducer, ESPMode::ThreadSafe>& AudioProducer,
		TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks, const FRealtimeRecordingRequest& Request,
		FString& OutError);
	FRealtimeRecordingHandle StartWithSettings(const TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>& Producer,
		const TSharedPtr<UE::RealtimeRecorder::IAudioProducer, ESPMode::ThreadSafe>& AudioProducer,
		TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks, const UE::RealtimeRecorder::FRecordingSettings& Settings,
		FString& OutError, UE::RealtimeRecorder::EVideoEncoderOpenFailure* OutEncoderFailure = nullptr);
	void OnRecordingFinished(FGuid Id, const UE::RealtimeRecorder::FRecordingResult& Result);
	void MarkOwnedByCaller(FRealtimeRecordingHandle Handle);
	bool IsOutputPathActive(const FString& FilePath) const;
	/** Discards only files retained by this recording, unless a newer recording reused its output path. */
	void DiscardOutput(FRecordingEntry& Entry);
	void CompletePending(FGuid Id);
	UAsyncResultRealtimeRecording* MakeFailedResult(const FString& Error) const;

	TMap<FGuid, FRecordingEntry> Recordings;

	/** Results waiting for a recording to finalize, kept alive here until they complete. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UAsyncResultRealtimeRecording>> PendingResults;
	TMultiMap<FGuid, TObjectPtr<UAsyncResultRealtimeRecording>> PendingResultsById;

	FEditorViewportResolver EditorViewportResolver;
	bool bShuttingDown = false;
};

#undef UE_API
