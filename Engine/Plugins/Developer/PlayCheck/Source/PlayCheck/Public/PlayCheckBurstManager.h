// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/Optional.h"
#include "PlayCheckCameraDirectorSubsystem.h"
#include "PlayCheckInputRecord.h"
#include "PlayCheckOverlayRegistry.h"
#include "PlayCheckPlayers.h"
#include "PlayCheckSceneLogCapture.h"
#include "Tasks/Task.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_API PLAYCHECK_API

// Forward-declared, not included: the realtime recorder pulls in the AVCodecs encoder headers, and
// consumers of this public header (the capture subsystem, the console commands, script bindings)
// have no business seeing them. Keeping it incomplete here is why the constructor and destructor
// below are out-of-line -- TUniquePtr<FPlayCheckRealtimeRecorder> can only be destroyed where the
// type is complete.
class FPlayCheckRealtimeRecorder;

// The reader of show-UI frames from presented windows, and the GPU->CPU readback ring frames are read through,
// forward-declared for the same reason.
class FPlayCheckWindowFrameReader;
class FPlayCheckReadbackRing;

// The fixed render size a capture holds on a filmed viewport, forward-declared for the same reason.
namespace UE::PlayCheck { class FViewportSizeOverride; }

class ULevel;

// The in-flight mp4 encode task, forward-declared for the same reason: its definition pulls in the
// task system and the encoder, which no consumer of this header needs.
struct FPlayCheckMp4EncodeInFlight;

// The in-flight stamp pass and frame delete, forward-declared for the same reason.
struct FPlayCheckStampPassInFlight;
struct FPlayCheckFrameDeleteInFlight;

// The pipeline client's input burn-in being rendered, forward-declared because it holds a Slate widget renderer.
struct FPlayCheckInputBurnInInFlight;

class IImageWrapperModule;

// The viewport handed to UGameViewportClient::OnViewportRendered(), which the per-frame capture
// listens on. Forward-declared for the same reason as the recorder above: UnrealClient.h has no
// business in every consumer of this header.
class FViewport;

// The world settings a Dilation capture slows, held weakly: the world may be torn down mid-run.
class AWorldSettings;

// The worlds a run films and slows, held weakly for the same reason, so a teardown can be matched
// against them.
class UWorld;

class FJsonObject;
class FJsonValue;

// One time_dilation record as a manifest publishes it, defined beside the manifest writer.
struct FPlayCheckTimeDilationRecord;

// One captured frame's staged-camera state, snapshotted on the DRAW whose pixels become that frame
// -- not on the tick that requested it. ABSOLUTE values only -- the per-captured-frame step is
// derived inside the manifest writer's sorted loop, never here (see CapturedFrameCameraByFilename
// below for why that is a correctness requirement rather than a preference).
//
// Every field is named for the physical quantity it carries and nothing else. There is no
// stability, smoothness, shake or score here and there may never be: a navigation metric named as
// a verdict is read as a verdict on the shot within one session.
struct FPlayCheckFrameCameraSample
{
	// The view the frame was drawn through, in Unreal units and degrees: a staged shot's camera, else
	// straight off APlayerCameraManager::GetCameraCacheView. Never off a project's rig component: it
	// writes its mode-stack result back onto its own transform every frame, so a component read
	// returns last frame's output.
	FVector Location = FVector::ZeroVector;
	FRotator Rotation = FRotator::ZeroRotator;
	float FieldOfViewDegrees = -1.0f;

	// From the camera director's public accessors, measured fresh against the same frame's lens.
	// The -1.0 / empty-string sentinels are what a frame captured with no shot armed carries: the
	// lens still has a position, but there is no subject for it to be a distance from.
	double SubjectDistanceUu = -1.0;
	double SubjectBearingDegrees = -1.0;
	FString SubjectId;
};

// One captured frame's engine-side clocks, read on the same draw as the rest of its row. Both are
// PlayCheck's own and exist beside the world trace clock rather than instead of it: that clock is what
// joins a row to Rewind Debugger and Insights, but its tick counter is the engine's uint16 (it wraps
// after 65536 ticks, about nine minutes at 120 Hz) and its elapsed time is reset when a trace
// recording starts. -1 is the "not read" sentinel for both, whose domains exclude negatives.
struct FPlayCheckFrameEngineClock
{
	// GFrameCounter on the draw -- the counter unreal.SystemLibrary.get_frame_count() returns, so a
	// script's own frame numbers (a drive's start_frame and end_frame) join rows directly.
	int64 EngineFrame = -1;

	// UWorld::GetTimeSeconds() of the drawn world: dilated game time on the same epoch as
	// GameplayStatics.get_time_seconds.
	double WorldTimeSeconds = -1.0;
};

// Everything a frame's manifest row reads from its filmed world, taken at one moment when that engine frame's
// world state is final: the draw that produces the pixels on the screenshot path, and the burst manager's tick on
// the realtime path (it runs after GEngine->Tick has ticked and drawn the frame, before GFrameCounter advances).
// One reader serves both, so a realtime row and a screenshot row mean the same thing.
struct FPlayCheckFrameReadings
{
	// The world trace clock, as FObjectTrace stamps it; -1.0 / -1 when there is no world or no object trace.
	double WorldElapsedTime = -1.0;
	int32 WorldTickCounter = -1;
	FPlayCheckFrameEngineClock EngineClock;
	// Unset when the world has no viewing player camera manager to read, so the row keeps its camera sentinels.
	TOptional<FPlayCheckFrameCameraSample> Camera;
};

// One frame of a Realtime client's mp4, in mp4 order, so its index is its sample's index and its line in
// mp4_frames.jsonl: the sample's time and duration (100 ns units) and keyframe flag, the engine frame it shows and the
// wall clock of the present it was grabbed from (-1 when not known; the same wall clock a still from that present
// records), and the readings taken for that engine frame, unset when none was.
struct FPlayCheckMp4Frame
{
	int64 TimeHns = 0;
	int64 DurationHns = 0;
	bool bKeyframe = false;
	int64 EngineFrame = -1;
	double WallClockSeconds = -1.0;
	TOptional<FPlayCheckFrameReadings> Readings;
};

// FPlayCheckBurstManager: orchestrates a multi-frame screenshot burst, encodes the frames into an
// H.264 mp4 in-process on a worker task, and writes a manifest.json describing the run. Owned by
// FPlayCheckModule. State machine: Idle -> Capturing -> FlushingFrames ->
// ComposingSheets -> EncodingMp4 (optional) -> Completed/Failed -> Idle
// (when TryConsumeResult drains).

struct FPlayCheckBurstOptions
{
	float SlomoFactor = 1.0f;
	int32 IntervalRenderFrames = 1;
	// The encoder is handed BitrateKbps * 1000 as an int32 bit rate.
	static constexpr int32 MaxBitrateKbps = 200000;
	// One captured frame a minute at 60 fps.
	static constexpr int32 MaxIntervalRenderFrames = 3600;
	// fixed_fps, playback_fps and record_fps. The encoders' sample times stop advancing far beyond it.
	static constexpr int32 MaxFps = 240;
	// Playback framerate hint. 0 = "not requested; compute default from slomo".
	int32 PlaybackFpsRequested = 0;

	// opts.label -- free-text run identifier. When set, it is appended to the run directory leaf
	// (Saved/Capture/<tag>/<timestamp>_<label>/) and written to the manifest so runs self-describe.
	FString Label;

	// opts.warmup_frames -- discard the first N captured frames before the clip starts, so TSR/Lumen
	// temporal history converges (fixed-timestep resets it on each hitch). Applies to both paths.
	int32 WarmupFrames = 0;

	// opts.settle_lighting -- settle Lumen before frame 0 and whenever a level streams into a filmed world mid-run
	// (UE::PlayCheck::LightingSettle). At Begin the warm-up is raised to the settle's frame count and held until the settle
	// ends (a Realtime recorder instead starts recording where it ends), so frame 0 is settled; a frame saved under a settle
	// anyway (a mid-run one cannot hold the clip) carries "lighting_unsettled" in frame_timings[]. Default true.
	bool bSettleLighting = true;

	// opts.resolution -- the size every filmed player's viewport renders at while the run films it, set at Begin and
	// restored when capture ends. Unset films at DefaultResolutionX x DefaultResolutionY with bShowUI off and at the
	// on-screen size with it on; 0,0 films each viewport at its own size, with no override. Otherwise both even and within
	// the bounds below, the upper pair being the hardware encoder's (FPlayCheckMp4Encoder::MaxEncodedWidth/Height). A
	// viewport that draws straight to its window (-game) is never resized, so it is filmed at its own size and an explicit
	// Resolution is refused. GetWantedViewportSize() resolves what Begin applies.
	TOptional<FIntPoint> Resolution;
	static constexpr int32 DefaultResolutionX = 1920;
	static constexpr int32 DefaultResolutionY = 1080;
	static constexpr int32 MinResolutionX = 320;
	static constexpr int32 MinResolutionY = 180;
	static constexpr int32 MaxResolutionX = 4096;
	static constexpr int32 MaxResolutionY = 2304;

	// The size Begin fixes every filmed viewport at: Resolution, or the default when it is unset. Unset with bShowUI on,
	// or with Resolution 0,0, which film each viewport as it is.
	UE_API TOptional<FIntPoint> GetWantedViewportSize() const;

	// opts.show_ui -- film the viewport as shown, UI included (Slate, UMG, the HUD's debug canvas), at its on-screen
	// size, on every timing; no Resolution is applied. Off by default, which films the game's render at Resolution: the
	// 3D view and HUD canvas only, what a beauty capture wants and what every existing caller gets.
	// Turn it on to film an on-screen diagnostic: ShowDebug draws its text to the HUD's DebugCanvas
	// (HUD.cpp ShowDebugInfo), which a bShowUI=false frame excludes entirely -- the world-space
	// DrawDebugBox around the debug target still lands in frame, so a capture can look armed while
	// every line of text it exists to record is silently missing.
	// Either way the frame is grabbed from the filmed player's own viewport, matched by viewport identity, so no
	// editor viewport or other client can serve it.
	bool bShowUI = false;

	// opts.players -- the player numbers to film, as their PIE window titles show them (FWorldContext::
	// PIEInstance: Client 2 is 2, the server or listen host 0). Empty films the default player, the one
	// UE::PlayCheck::ResolveDefaultPlayWorld picks. Resolved and refused by number in Begin().
	TArray<int32> Players;

	// opts.input_data -- publish the inputs PlayCheck injected into the filmed player in manifest.json: every
	// frame_timings[] row's input_held, input_events and input_unregistered, and the top-level input object.
	// Governs the manifest's input fields only; the live input display and the burn-in have their own switches.
	bool bInputData = true;

	// opts.input_burn_in -- inputs in this capture's pixels. A Realtime capture turns PlayCheck's live input display on
	// for its duration, even with capture.InputDisplay 0, in the window of every filmed client PlayCheck drives, so the
	// mp4 and its stills record it; a Fixed or Dilation capture burns the input display into its saved frames after
	// capture. Saved frames never contain the live display itself.
	// With capture.GpuRecorder 1 a Fixed or Dilation capture films the live display instead, as a Realtime capture does.
	// Off, a recorder filming the render target composites no Deck, though the window shows one; a recorder filming the
	// window records what it shows. Off by default: reviewers took the display for the game's own UI, and input_data
	// records the inputs either way.
	bool bInputBurnIn = false;

	// Fixed-timestep screenshot capture (opts.timing = "fixed"). Advances the sim by exactly
	// 1/FixedFps per captured frame regardless of how long each frame's readback takes -- "hitchy
	// in wall-clock, temporally exact on playback". Suits deterministic content (skeletal anim,
	// scripted transforms, splines); cannot reproduce GPU-temporal effects (TAA/TSR, GPU Niagara,
	// motion blur) -- those need the realtime path. Mutually exclusive with bRealtime and slomo;
	// default stays dilation (bFixedTimestep = false, no regression).
	bool bFixedTimestep = false;
	int32 FixedFps = 30;                // opts.fixed_fps -- sim advance step; default playback is FixedFps / IntervalRenderFrames

	// The caller named a timing and no pacing: Begin logs the pacing to set, once.
	bool bDeprecatedTiming = false;

	// Fixed timing with a seconds window: end the run once exactly this many frames have been
	// requested, counted after warm-up. 0 = no frame target (open-ended, or a time-based stop). A
	// float countdown of Seconds against 1/FixedFps deltas cannot do this: 1/30 is not representable,
	// so 4.0f minus 120 deltas leaves about +2e-6 and the stop fired one tick late (122 frames for a
	// 4 s window, counting the request that followed it). Set by FPlayCheckCaptureOptions::ToBurstOptions.
	int32 StopAfterFrames = 0;

	// RealtimeRecorder captures the viewport render target or, with bShowUI, its presented window.
	// It encodes hardware H.264 or CPU VP9 directly to fragmented MP4.
	bool bRealtime = false;
	int32 RecordFps = 30;               // opts.record_fps -- mp4 cadence / encoder feed rate
	int32 BitrateKbps = 12000;          // opts.bitrate_kbps -- target video bitrate
};

// What a capture asks of PlayCheck's live input display on this tick (FPlayCheckBurstManager::GetLiveInputDisplayDemand).
struct FPlayCheckLiveInputDisplayDemand
{
	// The filmed players of a Realtime or capture.GpuRecorder run with input_burn_in while it captures or flushes: their
	// display is shown even with capture.InputDisplay 0, wherever PlayCheck drives them.
	TArray<int32> ForcedPlayers;

	// The filmed players of any Realtime run while it captures or flushes, each with the frames its recorder has fed so far:
	// their display times the changes recorded on them in those frames, so a strike lasts until a frame has recorded it. A
	// player whose recorder did not start is left out.
	TMap<int32, int32> RecordedFramesByPlayer;

	// The run those recorders belong to; 0 when none films. A frame count from one run means nothing in another.
	uint64 RunToken = 0;

	// The engine frame that run's input window opens on.
	int64 FirstEngineFrame = INDEX_NONE;
};

enum class EPlayCheckBurstState : uint8
{
	Idle,
	Capturing,
	FlushingFrames,
	ComposingSheets,      // the old path burns the input display into its frame PNGs; nothing is composed
	EncodingMp4,          // the in-process H.264 encode, polled on a worker task
	Completed,
	Failed,
};

// A staged shot that ended while its client was filmed, and the first of the client's saved frames drawn without it, as a
// clean filename. Empty when none can be named: on Realtime when only the mp4 holds footage after it, when the client saved
// no frame at all, or when a pause held the camera. On Realtime, FirstMp4FrameAfter is the first frame of the client's mp4
// drawn without the shot, an index into RealtimeMp4Frames and so a line of mp4_frames.jsonl; INDEX_NONE on the screenshot
// paths, when no index was published (no mp4, or an index that could not be written), when no later mp4 frame has a known
// engine frame (usually because the mp4 ends before the shot does; a still after the mp4's last frame can still name
// one), or when a pause held the camera.
struct FPlayCheckBurstShotEnd
{
	FPlayCheckShotEnd End;
	FString FirstFrameAfter;
	int32 FirstMp4FrameAfter = INDEX_NONE;
};

// One filmed player's share of a run: its own folder, manifest and mp4. A single-player run has one,
// describing the run directory itself; a run filming several has one per client_<N>/ folder.
struct FPlayCheckBurstClientResult
{
	FPlayCheckPlayerRef Player;
	FString OutputDirectory;
	FString ManifestPath;
	FString Mp4Path;
	// mp4_frames.jsonl in this client's folder when its manifest published mp4_frames_path; empty otherwise.
	FString Mp4FramesPath;
	FString Mp4Status;
	FString Mp4Error;
	FString Mp4CodecUsed;
	int32 FrameCount = 0;
	int32 MissingFrameCount = 0;
	int32 FramesNotDrawn = 0;
	// MissingFrameCount by why each frame was lost; FPlayCheckCaptureClientResult::MissingFrameReasons lists the reasons.
	TMap<FString, int32> MissingFrameReasons;
	// Why this player failed the run, in words (FPlayCheckCaptureClientResult::FailureCause); empty when it did not.
	FString FailureCause;
	// The client's saved frames' size (0,0 when none) and where they came from: "render_target" or "on_screen".
	FIntPoint FrameSize = FIntPoint::ZeroValue;
	FString FrameSource;
	TArray<FPlayCheckBurstShotEnd> ShotsEnded;
};

struct FPlayCheckBurstResult
{
	// The run token Begin() returned, so a listener that did not start the run can
	// still tell which run this is.
	uint64 RunToken = 0;
	FString Tag;
	FString RunTimestamp;
	FString OutputDirectory;
	FString ManifestPath;
	// A run filming several players has no mp4 or mp4 frame index of its own, so the two paths are empty: each player's
	// are in Clients, and Mp4Status, Mp4Error and Mp4CodecUsed are those of the first player whose mp4 is not "ok", else
	// the first player's.
	FString Mp4Path;              // empty when mp4_status is not "ok"
	FString Mp4FramesPath;
	FString Mp4Status;            // "ok" | "failed" | "skipped:no_frames" | "skipped:no_encoder" | "aborted:<reason>"
	FString Mp4CodecUsed;         // "h264_mf" | "vp9" | "nvenc_h264" | "none"
	int32 PlaybackFpsUsed = 0;
	int32 PlaybackFpsRequested = 0;  // 0 if not requested
	int32 FrameCount = 0;
	int32 MissingFrameCount = 0;  // requested frames that never reached disk; manifest.json missing_frames names them
	// MissingFrameCount by why each frame was lost, summed over the filmed players.
	TMap<FString, int32> MissingFrameReasons;
	FString Mp4Error;             // why the mp4 was not written; empty unless Mp4Status is "failed"
	bool bSuccess = false;
	FString FailureReason;        // empty on success
	// Each failing player's cause, "player <N>: <cause>" joined by "; " (FPlayCheckCaptureResult::FailureCause).
	FString FailureCause;
	// LightingSettle::IsRecipeSuppressed when filming ended.
	bool bLightingRecipeSuppressed = false;
	// Warnings and errors logged (any category, any thread, every PIE client and the server) from Begin() until filming ended;
	// they do not affect bSuccess. manifest.json log_summary holds the same.
	int32 LogErrorCount = 0;        // Error and Fatal, each Blueprint script exception once
	int32 LogWarningCount = 0;      // not counting the LogScript warnings that echo a script exception
	int32 LogScriptErrorCount = 0;  // how many of LogErrorCount were Blueprint script exceptions
	TArray<UE::PlayCheckScene::FLogMessageCount> LogTopMessages;  // at most 10, errors first, then most frequent
	// Every filmed player's share, ascending by number: one entry for a single-player run (the run itself),
	// one per client_<N>/ folder for a run filming several, whose OutputDirectory and ManifestPath above
	// then name the run directory and its multi_client manifest.
	TArray<FPlayCheckBurstClientResult> Clients;
	// The players that were live at Begin and not filmed, by number.
	TArray<int32> OtherPlayers;
};

// One captured frame's PNG, compressed and written on a worker task from the pixels its viewport's own
// draw read back. The frame counts as delivered when the task succeeds and as missing when it fails.
struct FPlayCheckFramePngWrite
{
	FString Filename;
	UE::Tasks::TTask<bool> Task;
	// The pixels the task holds until it finishes, counted against the client's pending-byte cap.
	int64 Bytes = 0;
};

// One filmed player inside a run: who it is, the viewport its frames are grabbed from, where its files
// go, every per-frame list and filename-keyed map of the run, and what time dilation its own world ran at.
// Run-level state -- the token, the timing mode, the fixed timestep, the time dilation the capture sets and
// restores, the throttle overrides and the warm-up -- stays on the manager, because every filmed client
// shares it: one engine frame clock, one timing.
struct FPlayCheckFilmedClient
{
	// Out-of-line, because the realtime recorder and the size override below are incomplete here.
	FPlayCheckFilmedClient();
	~FPlayCheckFilmedClient();
	FPlayCheckFilmedClient(FPlayCheckFilmedClient&&);
	FPlayCheckFilmedClient& operator=(FPlayCheckFilmedClient&&);

	// Resolved at Begin. A run with no player selector whose default world has no viewport (a test world,
	// a client still joining), or a run begun with no play world at all, still has one record: its
	// Viewport is null and none of its frames is ever drawn.
	FPlayCheckPlayer Player;

	// The player as its manifest names it, taken at Begin and again on every frame it delivers (every tick of a
	// Realtime run, whose recorder films without that draw), so the pawn named is the one the last frame showed and
	// survives the world ending before the manifest is written.
	FPlayCheckPlayerRef PlayerRef;

	// The FViewport the player's game viewport client draws into, compared by address against the viewport
	// FViewport::Draw announces, whose own client must also be the player's viewport client -- never
	// dereferenced, so a viewport destroyed mid-run is simply never matched again, and another viewport given
	// its address is not taken for it.
	const FViewport* Viewport = nullptr;

	// The viewport's render size at Begin, after any Resolution was applied; set once. manifest.json's
	// filmed_player.viewport_size.
	FIntPoint ViewportSize = FIntPoint::ZeroValue;

	// The size of the frames saved, updated by each frame read back; 0,0 until one is. On Realtime, its mp4's, set when
	// the recorder stops. manifest.json's frame_size.
	FIntPoint FrameSize = FIntPoint::ZeroValue;

	// The size the frames were captured at; 0,0 when no frame was captured as pixels (a Realtime run). manifest.json's
	// capture_frame_size.
	FIntPoint CaptureFrameSize = FIntPoint::ZeroValue;

	// Where the frames come from: "render_target" (the viewport's own render, without UMG) or "on_screen" (the viewport
	// as shown, UI included). Begin sets what the timing and bShowUI choose; the frames read back confirm it.
	FString FrameSource;

	// The size Begin fixed this viewport at; unset when it applied none (bShowUI, Resolution 0,0, a -game window, a
	// viewport-less test world). manifest.json's resolution.
	TOptional<FIntPoint> Resolution;

	// The written mp4's encoded size; 0,0 when no mp4 came out. manifest.json's mp4_size.
	FIntPoint Mp4Size = FIntPoint::ZeroValue;

	// Holds Resolution on the viewport from Begin until capture ends or the run aborts, then puts back what it found
	// (FPlayCheckBurstManager::RestoreViewportSizes). Null when no size was applied.
	TUniquePtr<UE::PlayCheck::FViewportSizeOverride> SizeOverride;

	// Where this client's frames, mp4 and manifest are written: the run directory of a run filming
	// one player, or its client_<N>/ folder in a run filming several.
	FString OutputDirectory;

	// The frame due from this client's next viewport draw, as a clean filename; empty when none is due.
	FString PendingFrameFilename;

	// Delivered frames by name: one is appended when its PNG write completes, or when its recorder films it.
	// The per-frame records below are maps keyed by that name.
	TArray<FString> CapturedFrameFilenames;
	int32 DeliveredFrameCount = 0;

	// Requested frames that never reached disk, written to manifest.json's missing_frames[]: a frame due
	// on a tick whose viewport did not draw before the next frame was due or the run ended, a frame whose
	// pixels could not be read back, and a frame whose PNG could not be written.
	TArray<FString> MissingFrameFilenames;

	// Frames whose viewport did not draw them before the next frame was due or the run ended, so a gap in
	// the footage is always attributable; manifest.json's frames_not_drawn.
	int32 FramesNotDrawn = 0;

	// MissingFrameFilenames counted by reason (manifest.json's missing_frame_reasons), and the lowest-numbered one as
	// "<file> (<reason>: <detail>)" beside its name. Filled only through FPlayCheckBurstManager::NoteLostFrame.
	TMap<FString, int32> LostFrameReasons;
	FString EarliestLostFrame;
	FString EarliestLostFrameFilename;
	// Why this client failed the run, in words; manifest.json's failure_cause.
	FString FailureCause;

	// Fixed and Dilation: the staging textures this client's frames are read back through, from Begin until the flush ends
	// or the run aborts; render commands hold it too. Null on a Realtime run.
	TSharedPtr<FPlayCheckReadbackRing, ESPMode::ThreadSafe> FrameRing;
	// Fixed and Dilation: frames that waited for a readback slot, the longest wait, and frames the ring could not take even
	// then (listed missing); manifest.json's capture_readback_waits, capture_readback_longest_wait_ms and
	// capture_readback_dropped.
	int32 ReadbackWaits = 0;
	double ReadbackWaitSecondsMax = 0.0;
	int32 ReadbackDropped = 0;

	// The staged shot this client's world had armed at Begin, and every shot that world ended while the client was filmed, in
	// order, their first frames placed when the manifest is written; manifest.json's shot_at_begin and shots_ended.
	TOptional<FPlayCheckShotProgress> ShotAtBegin;
	TArray<FPlayCheckBurstShotEnd> ShotsEnded;

	// The world clock read on the draw that produced each frame's pixels, keyed by clean filename:
	// <world_elapsed_time, world_tick_counter>. On the realtime path, the reading taken for the engine frame the
	// still's pixels were presented on. A filename with no entry simply has no timing, which is the truthful
	// answer for a realtime still whose engine frame was never read.
	TMap<FString, TPair<double, int32>> CapturedFrameTimingsByFilename;

	// Wall clock (FPlatformTime::Seconds) read on the same draw. Independent of the world clock and of
	// any time dilation: a sim step and a wall step that disagree is the signature of something outside
	// the engine taking the frame time.
	TMap<FString, double> CapturedFrameWallClockByFilename;

	// engine_frame and world_time_seconds read on the same draw. Every filmed client is drawn in the same
	// engine frame, so engine_frame joins rows across clients by construction.
	TMap<FString, FPlayCheckFrameEngineClock> CapturedFrameEngineClockByFilename;

	// The staged camera's ABSOLUTE state read on the same draw. The per-captured-frame step is derived in
	// the manifest writer's SORTED loop, never here: the writer iterates a sorted copy while requests
	// arrive in request order, and a step computed at request time would desynchronise from its frame past
	// frame 9999. The realtime path never reads a camera when it mints a filename, which happens an unbounded
	// number of presents after the pixels and would be stale by a variable amount. It writes the reading taken
	// for the engine frame the still's pixels were presented on (RealtimeReadingsByEngineFrame), or nothing.
	TMap<FString, FPlayCheckFrameCameraSample> CapturedFrameCameraByFilename;

	// Realtime timing: this client's readings for every engine frame filmed so far, by GFrameCounter, taken on each
	// tick of the run. When the recorder stops, each still and each mp4 frame gets the reading of its engine frame, the
	// one its pixels were presented on (FPlayCheckRealtimeRecorder::GetMuxedFrames); the
	// readings are then dropped.
	TMap<int64, FPlayCheckFrameReadings> RealtimeReadingsByEngineFrame;

	// In-flight PNG writes, oldest first, harvested in that order so frames are delivered in request order.
	TArray<FPlayCheckFramePngWrite> PendingPngWrites;
	int64 PendingPngBytes = 0;

	// How many of those writes a frame read back had to wait for before it could be queued, because this
	// client's pending writes were at a cap.
	int32 PngWritesWaitedFor = 0;

	// This client's own time_dilation record. The observed range, held_for_whole_run and the tick count are
	// read on its own world, the one its pixels show; found_at_begin, applied and restore describe the world
	// whose dilation governs it (UE::PlayCheck::ResolveTimeDilationWorld), where a Dilation run sets and
	// restores it -- one world for a standalone player or a listen host, two for a network client. Recorded
	// at Begin on the screenshot path; a realtime run observes nothing.
	TWeakObjectPtr<AWorldSettings> FilmedWorldSettings;
	FString FilmedWorldName;
	TWeakObjectPtr<UWorld> TimeDilationWorld;
	FString SlowedWorldName;
	// When a Dilation run slowed the governing world: INDEX_NONE for the run's own slowed world, else its
	// index in the manager's other slowed worlds. Resolved at Begin, while every world exists, so it still
	// holds once the worlds are gone.
	int32 GoverningSlowedWorldIndex = INDEX_NONE;
	// The governing world's dilation at Begin, before the capture set anything.
	float TimeDilationFoundAtBegin = 1.0f;
	float ObservedTimeDilationMin = 1.0f;
	float ObservedTimeDilationMax = 1.0f;
	// The first filming tick replaces Begin's seed, since no frame was filmed at a value that changed before it.
	bool bFilmingTickSampled = false;
	bool bTimeDilationChangeLogged = false;
	// Filming ticks on which this client's world did not hold the value the capture set (or found): a
	// client's replication lag, or a game's own dilation on either world.
	int32 FilmingTicksOffExpectedTimeDilation = 0;

	// PlayCheck's own overlays in this client's viewport, hidden from the tick a show-UI frame of it falls due until the
	// next tick, by which time the window has painted and presented that frame without them. Null otherwise.
	TUniquePtr<FPlayCheckOverlayRegistry::FScopedHideOverlays> HiddenOverlays;

	// Realtime timing: this client's own recorder and hardware encoder, filming its own window (a level-viewport
	// client's window is the main editor window, cropped to its viewport). Non-null from Begin until it stops.
	TUniquePtr<FPlayCheckRealtimeRecorder> Recorder;
	// What the recorder left once stopped: its mp4's status, error and note (what an "ok" mp4 is missing), the mp4's
	// path when it is "ok", the wall clock of its first sample (-1 when none), and whether NVENC refused to open for it.
	FString RealtimeMp4Status;
	FString RealtimeMp4Error;
	FString RealtimeMp4Note;
	double RealtimeFirstFrameWallClock = -1.0;
	bool bRealtimeEncoderFailedToOpen = false;
	// Why the recorder left neither a still nor an mp4 (FPlayCheckRealtimeRecorder::GetNoFootageCause), or why none could
	// start; empty when it left either.
	FString RealtimeNoFootageCause;
	// The frames a second this client's "ok" mp4 averaged between its first and last frame's present, by their wall clocks;
	// -1 for an mp4 of fewer than two frames, one that did not come out, or a screenshot-path run.
	double RealtimeDeliveredFps = -1.0;
	// Frames sent to this client's encoder that its mp4 lacks, and frames it encoded though their copy into its texture was
	// not seen complete in time (manifest realtime_encoder_dropped_frames and realtime_encoder_fence_timeouts); -1 when no
	// encoder opened or on a screenshot-path run.
	int32 RealtimeEncoderDroppedFrames = -1;
	int32 RealtimeEncoderFenceTimeouts = -1;
	// Whether this client's Realtime mp4 was encoded in software because no hardware encoder exists (mp4_codec_used vp9).
	bool bRealtimeSoftwareEncode = false;
	// Each Realtime still's engine frame, the one it was rendered from, by clean filename, and the engine frame of the last
	// frame the mp4 holds (-1 for none, or an mp4 that did not come out). They place shot ends, and are kept for every
	// still, including one no readings were taken for, whose row then carries no engine clock.
	TMap<FString, int64> RealtimeStillEngineFrameByFilename;
	int64 RealtimeLastMp4EngineFrame = -1;
	// Every frame this client's mp4 holds, with the readings of the engine frame each shows, kept when the recorder stops
	// and only when its mp4 came out "ok". The manifest writer writes them as mp4_frames.jsonl and PlaceShotsEnded places
	// first_mp4_frame_after on them.
	TArray<FPlayCheckMp4Frame> RealtimeMp4Frames;
	// The index this client's manifest names in mp4_frames_path: "mp4_frames.jsonl" once the run has written it;
	// empty otherwise. Set before the manifest's shot fields are written,
	// since first_mp4_frame_after names a line of the index and is null without one; the results' Mp4FramesPath follow it.
	FString Mp4FramesFilename;

	// What PlayCheck injected into this client's player, copied from the drive manager's input recorder when
	// capture ends, or when an aborted run writes its manifest. InputFrames is the per-row state derived from it and this client's rows, the first time
	// the manifest needs it.
	FPlayCheckPlayerInputRecord InputRecord;
	bool bInputRecordTaken = false;
	TOptional<FPlayCheckInputFrames> InputFrames;

	// manifest.json's input_burn_in_status, decided in this client's pipeline turn: "ok" once the stamp pass has burned the
	// Deck into its frames, "partial" when some of them failed to stamp, or the skipped:<why> the burn-in stage gave. Empty
	// when the stage never decided, which the manifest writer resolves from the options (an abort that came first is
	// skipped:aborted).
	FString InputBurnInStatus;

	// This client's manifest lists no frame PNG and the files go before the run's result is published: its mp4 is "ok".
	// Decided when its manifest is written.
	bool bFramePngsDropped = false;

	// A Fixed or Dilation run under capture.GpuRecorder: this client's frames went to its Recorder as they were drawn, so
	// CapturedFrameFilenames names the frames its mp4 holds, one row each, and no PNG is on disk.
	bool bRecorderRows = false;
	// Frames that waited for the encoder, and the longest wait.
	int32 RecorderEncoderWaits = 0;
	double RecorderEncoderWaitSecondsMax = 0.0;
};

class FPlayCheckBurstManager
{
public:
	// manifest.json's manifest_version for every run this build films.
	//
	// 8: every frame_timings[] row carries input_held, input_events and input_unregistered, the inputs PlayCheck
	// injected into the filmed player (FPlayCheckInputRecorder), joined on the row's engine_frame. input_held lists
	// {input, value} for every input held on that frame, the value in the input's own components (one for a
	// Boolean or an Axis1D, two for an Axis2D, three for an Axis3D). input_events lists {input, kind
	// (press|change|release), engine_frame, between} for every event first shown on the row: an event on an
	// engine frame that was not saved is carried to the next saved row and marked between, so no event is lost
	// at any interval. input_unregistered names the Enhanced Input actions the game did not register on the row's
	// frame or on a tick since the previous row. The three are null when the row carries no input state --
	// Realtime timing (its rows' input state is not derived yet, though the rows now carry their engine frame),
	// input_data off, or a row with no engine clock -- and empty arrays on a recorded row with nothing to show,
	// which is every row of a filmed player PlayCheck did not drive. Top-level input_data echoes the option, and
	// input is null when it is off, else {player, first_engine_frame, last_engine_frame (the capture window),
	// inputs [{input, asked, path, source, value_type, declaration_index, reaches}], events [{engine_frame, input,
	// kind, value}], unregistered_ranges [{input, first_engine_frame, last_engine_frame}], drives [{drive_id,
	// start_frame, end_frame, outcome, error, player_blocked_frames, player_blocked_ranges [{first_engine_frame,
	// last_engine_frame, reasons}]}]}. player_blocked_frames counts the ticks the drive has carried so far (every one, once it has
	// ended) on which the player's input mode (reason input_mode) or game viewport (viewport_ignores_input) kept a real player's
	// input from the game.
	// A Realtime run publishes input too, since it is what PlayCheck sent
	// by engine frame rather than a per-row attribution. reaches [{input, path}] lists the actions a driven key feeds
	// (empty for anything else), additive within v8 as source was; rows, events and ranges name only what PlayCheck sent, never
	// the game's readings of the actions a key reaches. A client manifest describes only its own player. Every
	// v7 key keeps its name, type and meaning. Top-level input_burn_in echoes the capture's option of that name: inputs in
	// the capture's pixels, the live input display on a Realtime run and the burned-in display on a Fixed or Dilation one.
	// Top-level input_burn_in_status says what happened to the burn-in: "ok" (the frames carry the Deck of the inputs the
	// capture used), "partial" (some frames failed to stamp and lack it), "skipped:off", "skipped:realtime" (the mp4
	// holds the live display instead), "skipped:no_input" (nothing was driven on this player in the saved range),
	// "skipped:gpu_recorder" (a capture.GpuRecorder run, whose mp4 holds the live display instead),
	// "skipped:no_renderer" (nothing can render in this process) or "skipped:aborted" (the run ended before the Deck was
	// burned in). frames_stamped is true when the stamp pass re-wrote the frames.
	// Top-level shot_at_begin {subject_id, shot_frames, shot_world_seconds, budget_frames,
	// budget_world_seconds} is the staged shot armed as the capture began (null for none), and shots_ended lists each staged
	// shot that ended while the player was filmed, except one after the last saved frame (on Realtime, the last frame in the
	// mp4) where the player saved a frame to place it against, with those keys plus reason, engine_frame,
	// world_time_seconds, wall_clock_time, ended_before_camera_update, camera_held_by_pause and first_frame_after: the first
	// saved frame drawn without it, placed
	// by engine frame (that engine frame's own when the end came before its camera update, else the next), null when only a
	// Realtime mp4 holds footage after it, the player saved no frame or a pause held the camera. Both are additive within v8.
	// shots_ended entries also carry
	// first_mp4_frame_after, the first frame of a Realtime player's mp4 drawn without the shot, counted from 0 (null on the
	// screenshot paths, when the manifest publishes no mp4_frames_path, when no later mp4 frame has a known engine frame
	// (usually because the mp4 ends before the shot does), or when a pause held the camera). Top-level mp4_frames_path ("mp4_frames.jsonl" or null) and mp4_frame_count (or null) name a
	// Realtime player's per-frame index of its published mp4, a sidecar beside manifest.json written only when mp4_path is
	// set: one condensed JSON object per line, line k (from 0) describing mp4 frame k with mp4_frame, mp4_time_seconds,
	// mp4_duration_seconds, keyframe, engine_frame, wall_clock_time, world_elapsed_time, world_tick_counter,
	// world_time_seconds, the frame_timings camera keys (steps between consecutive mp4 frames), input_held, input_events
	// and input_unregistered (null without input_data) and still (the clean filename of the still showing that frame, or
	// null), in the rows' units and absence forms. A line's engine_frame is the recorder's own, so it is known even where
	// the still it names took no readings and that still's row carries -1. A multi_client manifest's clients[] entries
	// carry mp4_frames_path too, relative to it (client_<N>/...), beside the shots_ended whose first_mp4_frame_after name
	// its lines. All are additive within v8.
	// Top-level realtime_delivered_fps is the frames a second a Realtime player's mp4 averaged (null on the screenshot paths
	// and when the run's mp4 did not come out); additive within v8.
	// Top-level stills_pixels is "capture" when frames[] lists frame PNGs,
	// null when the manifest publishes no frame. With an "ok" mp4, frames[] is empty: each
	// row's file in frame_timings[] is then the name the frame had and no file on disk, kept because the rows are joined
	// on it. Every frame_timings[] row carries mp4_frame, the frame of the mp4 that shows it, counted from 0 (null when
	// the mp4 holds none of it). Top-level capture_frame_size is the size the frames were captured at (null on a
	// Realtime run, which captures none as pixels). frame_size equals it, an mp4's padding of an odd side cut away; a
	// Realtime run gives frame_size as mp4_size. All are additive within v8.
	//
	// 7: every manifest says which player it filmed and what else was live. Purely additive top-level keys,
	// present on every manifest: manifest_kind ("single_client" for a manifest that describes one filmed
	// player's frames), filmed_player {number, role, world, controller, pawn, render_mode, viewport_size},
	// other_players [{number, role}], play_net_mode, network_emulation {enabled, profile, target} and
	// frames_not_drawn. The frames themselves are now grabbed inside the filmed viewport's own draw rather
	// than through the process-wide screenshot request, so no other viewport can serve one. Every v6 key
	// keeps its name, type and meaning; in a run filming several players each client's time_dilation is
	// read on that client's own world, against the world governing it.
	//
	// 6: every frame_timings[] row also carries engine_frame (GFrameCounter on the draw) and
	// world_time_seconds (UWorld::GetTimeSeconds of the drawn world), PlayCheck's own clocks beside
	// the engine's world trace clock. Purely additive; every v5 key keeps its name, type and meaning.
	//
	// 5: frame PNGs are named <tag>_<run_timestamp>_frame_NNNN.png. Versions 1..4 prefixed the same
	// name with "mi_". frames[] always lists the real names and is the only authority for them.
	//
	// 4: frame_timings[] rows describe the frame whose PIXELS are in the file. Versions 1..3
	// describe the tick BEFORE it -- the sample was taken at screenshot-request time, and the
	// request is not serviced until the next engine frame's viewport draw, so every clock and every
	// camera field in a v3 row is one world tick early (measured +1 on 31 of 31 frames on each
	// screenshot path). The field SHAPE is identical between 3 and 4, which is exactly why the
	// number had to move: a reader cannot otherwise tell a corrected manifest from an off-by-one
	// one.
	static constexpr int32 CurrentManifestVersion = 8;

	// A Realtime mp4 averaging below this fraction of record_fps is warned about as degraded footage. The recorder feeds a
	// frame only on a present, so a healthy editor presenting at 60 Hz already averages 20-30 fps against 30: the margin
	// keeps that from warning, while the few-fps footage of a GPU shared with other editors is caught.
	static constexpr double RealtimeDeliveredFpsWarnFraction = 0.5;

	FPlayCheckBurstManager();
	~FPlayCheckBurstManager();

	FPlayCheckBurstManager(const FPlayCheckBurstManager&) = delete;
	FPlayCheckBurstManager& operator=(const FPlayCheckBurstManager&) = delete;

	// Begin a live capture and return its run token, or 0 with the reason in OutError when another
	// run is still in flight (capturing, flushing, stamping or encoding -- each has an owner waiting
	// on its result). Begin is the only way into a run and refuses here, so no
	// caller -- console, reflected API, Python or a script binding -- can reset a run under its owner.
	uint64 Begin(const FString& Tag, const FPlayCheckBurstOptions& Options, FString& OutError);

	bool RequestEnd(const uint64 RunToken);

	// Whether RunToken is still capturing and has kept no frame for its warm-up yet (the first frames at a size Begin fixed,
	// or warmup_frames): a wall-clock run's seconds are counted from the end of it.
	UE_API bool IsWarmingUp(const uint64 RunToken) const;

	// The warm-up frames the run in flight discards (its warmup_frames once Begin raised it for a resize, or for a lighting
	// settle on a run that is not Realtime), and the warmup_frames it was asked for; both 0 when no run is in flight.
	int32 GetActiveWarmupFrames() const { return ActiveRunToken != 0 ? FMath::Max(0, ActiveOptions.WarmupFrames) : 0; }
	int32 GetRequestedWarmupFrames() const { return ActiveRunToken != 0 ? RequestedWarmupFrames : 0; }

	// Whether RunToken's result is ready, and collect it. Served for the active run and for any run
	// that was set aside before its owner collected it (a finished run cleared out of the way of a
	// new one, a run aborted by a world teardown or shutdown) -- so an owner still polling its token,
	// a Lua coroutine or the module's watch, always receives that run's result and never waits on a
	// token that no longer exists.
	bool HasResult(const uint64 RunToken) const;
	bool TryConsumeResult(const uint64 RunToken, FPlayCheckBurstResult& OutResult);
	void Tick(const float DeltaTime);

	// Abort a live capture because a world it depends on is going away, landing a manifest first:
	// a world it films, or the authority whose time dilation governs one it films. Any other world's
	// teardown -- a test world, an editor preview, another PIE client or standalone world, even one the
	// run slowed -- leaves the run alone. Returns the aborted run's token, whose failed result is set
	// aside for HasResult / TryConsumeResult, or 0 when nothing was aborted. Only a run still collecting
	// frames is aborted: a run stamping its frames or encoding its mp4 works on frames already on disk
	// and carries on (its timing overrides are released here), as does a finished run awaiting collection.
	uint64 OnWorldTeardown(const UWorld* const TornDownWorld);

	// Abort whatever is in flight because the process is shutting down.
	// Returns the released run's token, its result set aside like OnWorldTeardown's, or 0 when the
	// manager was Idle. A run whose mp4 encode had already concluded -- finished, or failed on its
	// own -- is not aborted: it completes normally and its manifest is written.
	uint64 AbortForShutdown();

	bool IsCapturing() const
	{
		return State == EPlayCheckBurstState::Capturing || State == EPlayCheckBurstState::FlushingFrames;
	}
	bool IsIdle() const { return State == EPlayCheckBurstState::Idle; }
	EPlayCheckBurstState GetState() const { return State; }
	uint64 GetActiveRunToken() const { return ActiveRunToken; }

	// Which players' live input display the run in flight forces on or records: only a live Realtime run while it
	// captures or flushes asks for anything.
	FPlayCheckLiveInputDisplayDemand GetLiveInputDisplayDemand() const;

	// FilmedClient's shots ended as a live run places them, each with the first saved frame drawn without it: by the engine
	// frame each frame was drawn in (a Realtime still, the one it was rendered from), that of the end itself when it came
	// before its camera update, else the next. An end after which nothing was filmed is left out: one after a
	// screenshot-path run's last frame, or after the last frame a Realtime run's mp4 holds. A screenshot-path client that
	// saved no frame keeps its ends, with nothing to place them against, and an end while a pause held the camera names no
	// frame. On Realtime each end also names the first frame of the client's mp4 drawn without it, by the same engine frame
	// rule (RealtimeMp4Frames), when the client published its index (Mp4FramesFilename) and a later mp4 frame has a known
	// engine frame.
	// Static and public so a test can hold it to those rules.
	static TArray<FPlayCheckBurstShotEnd> PlaceShotsEnded(const FPlayCheckFilmedClient& FilmedClient, const bool bRealtime);

	// Every frame a live run loses goes through here, so LostFrameReasons sums to MissingFrameFilenames and the earliest
	// lost frame is known whatever order the losses are found in. Static and public, like the four below, so a test can
	// hold them to their wording.
	static void NoteLostFrame(FPlayCheckFilmedClient& FilmedClient, const FString& FrameFilename, const TCHAR* Reason, const FString& Detail);

	// Cause under its player, "player <N>: <cause>"; the bare cause for INDEX_NONE, a run begun with no play session, which
	// has no player to name.
	static FString MakePlayerFailureCause(int32 PlayerNumber, const FString& Cause);

	// Why FilmedClient delivered no frame, in words: on Realtime its recorder's account, else that it had no viewport, that
	// no frame was requested (WarmupFramesRemaining says how far the warm-up was from its end), or its lost frames by reason
	// with the earliest one. RhiHint, when not empty, is appended.
	static FString DescribeNoFrameCause(const FPlayCheckFilmedClient& FilmedClient, bool bRealtime, int32 RequestedFrameCount,
		int32 WarmupFramesRemaining, const FString& RhiHint);

	// An RHI that draws nothing useful to film: the null RHI, or the software adapter Windows falls back to when a GPU
	// driver did not recover. Empty for any other. A lost device is not covered: it ends the process.
	static FString DescribeRhiHint(bool bUsingNullRhi, const FString& AdapterName);

#if WITH_DEV_AUTOMATION_TESTS
	// Tests only: the frame due from each filmed client of a Fixed or Dilation run arrives as Size pixels from MakePixels,
	// as its viewport's draw would deliver it, with sentinel world clocks. Returns how many clients had one due.
	int32 DeliverDueFramesForTest(FIntPoint Size, TFunctionRef<void(const FString& FrameFilename, TArray<FColor>& OutPixels)> MakePixels, TSharedPtr<std::atomic<int32>> EncodeDelayMs = nullptr);
#endif

private:
	// The next frame's clean filename, <tag>_<run_timestamp>_frame_NNNN.png; each filmed client writes it
	// into its own output directory.
	FString BuildFrameFilename() const;
	void EnterFlushingFrames();

	// Moves every finished PNG write, oldest first, into its client's delivered or missing list; bWait
	// waits for every one still running.
	void HarvestFrameWrites(const bool bWait);

	// HarvestFrameWrites for one client, waiting for its oldest WritesToWaitFor writes if they are still
	// running.
	void HarvestClientFrameWrites(FPlayCheckFilmedClient& FilmedClient, const int32 WritesToWaitFor);

	// Delivered plus missing frames over every filmed client, for the flush's progress test.
	int32 CountSettledFrames() const;

	// True while any filmed client still has a frame due from its viewport, a frame being read back, or a PNG write in
	// flight.
	bool HasOutstandingFrames() const;

	// Queues one frame's PNG write on a worker task, after waiting for the client's oldest writes past the pending-write
	// caps, which count the write as FrameBytes held. MakePixels runs on the worker and fills the frame's Size.X * Size.Y
	// BGRA pixels; false when it cannot.
	void QueueFramePngWrite(FPlayCheckFilmedClient& FilmedClient, const FString& FrameFilename, const FIntPoint& Size, int64 FrameBytes,
		TUniqueFunction<bool(TArray<FColor>&)> MakePixels);

	enum class EWindowFrameHarvest : uint8
	{
		// Collect what the rings and FrameReader finished since the last call.
		Harvest,
		// Stop FrameReader and the rings, waiting for each copy already enqueued on its own fence (the flush's end).
		StopAndWait,
		// Stop them without waiting; a copy still in flight fails (an abort).
		Stop
	};

	// Collects each filmed client's read-back frames and FrameReader's failures: each frame read is queued for its PNG write,
	// each one that failed is listed missing.
	void HarvestWindowFrames(EWindowFrameHarvest Mode);

	// Reserves a slot in FilmedClient's ring for FrameFilename, waiting for the oldest copy when every slot is in flight.
	// False, the frame listed missing and counted, when the ring could not take it.
	bool ReserveFrameReadback(FPlayCheckFilmedClient& FilmedClient, const FString& FrameFilename);

	// Puts back the overlays hidden for the show-UI frames due on the last tick, once their window has been painted.
	void RestoreHiddenOverlays();

	// Lists a client's due frame as not drawn and missing; a no-op when none is due.
	void MarkPendingFrameNotDrawn(FPlayCheckFilmedClient& FilmedClient, const TCHAR* const Why);

	// The filmed client whose files the post-capture passes (stamp, mp4, manifest) are working on.
	FPlayCheckFilmedClient& PipelineClient();
	const FPlayCheckFilmedClient& PipelineClient() const;

	// A show-UI-off frame leaves on-screen debug messages out of its pixels, as the engine's own
	// screenshot request does: GAreScreenMessagesEnabled is cleared while a frame is due and set back once
	// every due frame has been drawn, on the next filming tick (a frame still due then counts as not drawn), or
	// when the run ends. A render-target Realtime run, whose every frame comes from that canvas's target, clears it from
	// Begin until its recorders stop. Process-global, like the engine's own toggle.
	void SuppressScreenMessagesForDueFrame();
	void RestoreScreenMessagesIfSuppressed();

	// The frame PNGs no manifest of the run lists: those of every client whose manifest dropped them.
	TArray<FString> CollectFramePngsToDelete() const;

	// Every run ends here: the result is published and State becomes FinalState once the files above are deleted, on a
	// worker task that Tick polls. An abort, which hands the result on before it returns, deletes inline.
	void PublishResult(FPlayCheckBurstResult&& Result, EPlayCheckBurstState FinalState);
	void FinishFrameDelete();

	// Launch the H.264 encode of the frame PNGs into <tag>.mp4 on a worker task and enter
	// EncodingMp4, which polls it. A failed encode soft-fails the mp4 only.
	void LaunchMp4Encode();

	// clamp(slomo_factor * 30, 1, 30) when playback_fps is not requested;
	// otherwise the requested value passes through unchanged. In fixed-timestep mode the default
	// is FixedFps / IntervalRenderFrames, rounded, so playback runs in real time.
	int32 ComputePlaybackFps() const;

	// The rate the run's frames play at before the mp4 step resolves it: RecordFps for Realtime (its mp4s are
	// the recorders'), ComputePlaybackFps otherwise.
	int32 ComputeRunPlaybackFps() const;

	// Restore the engine-global fixed-timestep state captured at Begin(). Engaged for
	// opts.timing="fixed"; gated by bFixedTimestepEngaged so it runs exactly once no matter how
	// many exit paths call it (finalize, failure, world teardown). FApp::SetUseFixedTimeStep is
	// process-global -- this guarantees PIE never stays stuck in fixed timestep after a capture.
	void RestoreFixedTimestepIfEngaged();

	// Restore the time dilation a Dilation capture applied to its world at Begin(), to the value it
	// found there -- but only while the world still holds the value the capture applied. A game that
	// set its own dilation during the run (a hit-stop, bullet time, a pause-menu slow-down) owns it
	// from then on, so it is left in place and the log names both values. Gated by
	// bTimeDilationEngaged so any exit path may call it. Every other world the run slowed is handed
	// back on the same rule, whether or not the first one is still there.
	void RestoreTimeDilationIfEngaged();

	// Read every FILMED world's time dilation into its client's observed range, and say once per client
	// when it stops being the value the capture set (or found, when it set none). Called every filming
	// tick of a screenshot-path run (bFilmingTick) and once more at the restore, so each manifest's
	// time_dilation describes what its frames were filmed at rather than only what was requested.
	// On a network client the filmed world receives the server's value by replication, a net update
	// or more after the capture set it there, and the range records that lag.
	void SampleWorldTimeDilation(const bool bFilmingTick);

	// UPlayCheckCameraDirectorSubsystem::OnShotEnded: while the run films, takes the end up into the filmed client whose world
	// the director's is.
	void OnCameraShotEnded(const UPlayCheckCameraDirectorSubsystem& Director, const FPlayCheckShotEnd& ShotEnd);

	// The dilation FilmedClient's world should hold by the capture's own doing: the value the capture
	// applied to the world governing it, or the one that world held at Begin when the capture set none.
	float GetExpectedTimeDilation(const FPlayCheckFilmedClient& FilmedClient) const;

	// Restore the throttling and frame-rate limits lifted at Begin(). Gated by
	// bThrottleOverrideEngaged so it runs exactly once across any exit path. Lifting them for the
	// capture keeps the game rendering as fast as it can even when its window is backgrounded (the
	// common case while an agent works elsewhere), so realtime footage stays smooth and real-time-paced.
	// It first ends the run's lighting-settle listening (EndLightingSettle), on every call.
	void RestoreThrottleIfEngaged();

	// opts.settle_lighting (UE::PlayCheck::LightingSettle, shared with StartSession and render-mode switches).
	// OnLightingSettle and OnLightingSettleEnded record the engine frames of every settle while the run films, whoever
	// requested it, so the rows rendered inside one are flagged; EndLightingSettle unbinds them and the level hook, from
	// RestoreThrottleIfEngaged, which every end of a run calls. OnLevelAddedToWorld requests a settle when a level streams
	// into a filmed world mid-run. IsWarmupHeldForLightingSettle says whether the warm-up waits for the settle running now.
	// FindLightingUnsettledReason names the settle an engine frame was rendered under, or null when it was rendered settled.
	void OnLightingSettle(const FString& Reason, int64 FirstEngineFrame);
	void OnLightingSettleEnded(int64 EndEngineFrame);
	void EndLightingSettle();
	void OnLevelAddedToWorld(ULevel* Level, UWorld* World);
	bool IsWarmupHeldForLightingSettle() const;
	const FString* FindLightingUnsettledReason(double EngineFrame) const;

	// While a run films, sets back any lifted frame-limit cvar something else changed, warning once per
	// cvar per run.
	void ReassertFrameLimits();

	// Codec label for the manifest/result: a Realtime run's pipeline client's recorder's ("nvenc_h264", or "vp9" in
	// software); else Mp4CodecLabelOverride when set; else "h264_mf" once the in-process encode was attempted, else "none".
	FString ResolveMp4CodecLabel() const;

	// manifest.json's timing_mode for a set of options: "realtime" | "fixed" | "dilation". Three
	// values and not two, because a realtime run used to report "dilation" -- the one field whose
	// job is to name the path that ran was the one field a reader could not use to tell a realtime
	// run from a dilation one, leaving them to infer it from every camera field being a sentinel.
	static FString ResolveTimingModeName(const FPlayCheckBurstOptions& Options);

	// WHERE A SCREENSHOT-PATH FRAME IS CAPTURED: its pixels, both clocks and all eight camera fields.
	// Bound for the manager's whole lifetime to UGameViewportClient::OnViewportRendered(), which
	// FViewport::Draw broadcasts AFTER the scene and the canvas are drawn and BEFORE the engine's own
	// ProcessScreenShots (UnrealClient.cpp, FViewport::Draw) -- so the pixels read back here and the world
	// state sampled here are the same frame's.
	//
	// The rendered viewport is looked up among the run's filmed clients BY IDENTITY. Anything else -- an
	// editor viewport, another client's window -- is ignored, which is what makes a stolen frame
	// impossible by construction: the engine's FScreenshotRequest is one process-wide slot that whichever
	// viewport drew first serviced, and that is how an editor viewport's view once landed in a capture
	// and how a 3-world Dilation run lost seconds of frames. For a filmed client with a frame due, the
	// pixels are copied through the client's FrameRing: from the render target with show-UI off, and with it on from
	// the viewport's region of the window's own present of this engine frame (FrameReader), nothing redrawn for it.
	// Tick harvests the copy once it lands, and a worker task writes it.
	//
	// Sampling here rather than at the request is measured, not argued: the request is made from the
	// module's FTSTicker, which runs after GEngine->Tick, so its frame is drawn by the NEXT engine frame,
	// and a reading taken at request time described the tick before the pixels.
	//
	// It also carries the join diagnostic's pixel-side log line (cvar capture.JoinDiagnostics).
	void OnViewportRenderedCaptureFrame(FViewport* RenderedViewport);

	// Starts burning the input display into each delivered frame on disk, before the mp4 is built. The decode, draw and
	// re-encode of every frame run on worker tasks, which the
	// ComposingSheets branch polls. Never fails the capture: a frame that cannot be read or re-encoded is logged and
	// left as it was. The mp4 stage waits for the pass, because the encode reads the files it rewrites.
	void LaunchStampPass();

	// Collects the finished stamp pass: its stamped count and its summary line.
	void CollectStampPass();

	// The pipeline client's input burn-in, on the game thread before the stamp pass:
	// decides whether it is owed, derives every saved frame's view state from the client's input record, and renders each
	// distinct one offscreen, at most capture.InputDisplay.BurnInRendersPerTick per call. False while renders remain;
	// true once every image is ready or the client is owed none, with its skipped status set.
	//
	// May be removed once every capture runs on capture.GpuRecorder, whose recorder films the live display instead.
	bool AdvanceInputBurnIn();
	// False, logged as an error, when manifest.json could not be written or moved into place.
	bool WriteManifestV2();
	void CompleteWithSuccess();
	void CompleteWithFailure(const FString& Reason);
	// Reason is the token mp4_status records as aborted:<reason>; a non-empty Detail is appended to the
	// failure reason after it ("world_teardown: player 2 ... left the session").
	uint64 AbortActiveRun(const TCHAR* const Reason, const FString& Detail = FString());

	// If RunLog is listening, copies its counts into the RunLog* fields, logs them (a warning naming the
	// top error when there were errors) and destroys it. A no-op otherwise, so it is safe to call twice.
	void FinishRunLog();

	// manifest.json's log_summary from what FinishRunLog summarized: error_count, warning_count and
	// top_messages. The same in every manifest of a run filming several players.
	TSharedRef<FJsonObject> MakeLogSummaryJson() const;

	// Move the finished run's result into ParkedResults so the active run can be reset without its
	// owner losing it.
	void ParkPendingResult();
	void ResetActiveRunState();

	// The gate in front of Begin. False, with the reason in OutError, while a run is
	// still in flight; a run that finished but was never collected is cleared out of the way.
	bool PrepareForNewRun(FString& OutError);

	EPlayCheckBurstState State = EPlayCheckBurstState::Idle;
	uint64 ActiveRunToken = 0;
	uint64 NextRunToken = 1;
	FString ActiveTag;
	FString ActiveRunTimestamp;
	FString ActiveOutputDirectory;
	FPlayCheckBurstOptions ActiveOptions;

	// manifest.json's timing_mode for the run in flight, resolved once at Begin() rather than
	// re-derived at write time.
	FString ActiveTimingModeName;
	int32 RequestedFrameCount = 0;
	int32 FramesUntilNextRequest = 0;
	bool bEndRequested = false;

	// The full-frame stamp pass: launched once per run, polled by the ComposingSheets branch and
	// collected before the mp4 stage. Every exit from ComposingSheets collects it or waits for it
	// before the run is reset.
	TUniquePtr<FPlayCheckStampPassInFlight> StampPass;
	bool bStampPassDone = false;
	int32 StampedCount = 0;
	// Ticks the ComposingSheets branch waited on the pass, for its summary line.
	int32 StampWaitTickCount = 0;
	// A finished run's result, held back until the frame PNGs no manifest lists are deleted.
	TUniquePtr<FPlayCheckFrameDeleteInFlight> FrameDelete;
	// Inside AbortActiveRun, which must hand the result on before it returns.
	bool bAbortingRun = false;

	// A Fixed or Dilation run whose frames go to each client's recorder as they are drawn (capture.GpuRecorder at Begin)
	// instead of to a PNG each. Never set with ActiveOptions.bRealtime.
	bool bGpuRecorderRun = false;
	// bGpuRecorderRun: the recorders' mp4 clock, and when the frame now due is shown, in 100 ns units from the run's first
	// due frame; every client films that frame at that time. Dilation without a playback rate asked for times a frame by
	// the wall clock it fell due at, from RecorderFirstDueSeconds.
	int32 RecorderFps = 30;
	int32 PendingFrameNumber = 0;
	int64 PendingFrameTimeHns = 0;
	double RecorderFirstDueSeconds = -1.0;

	// The pipeline client's burn-in, from the first AdvanceInputBurnIn until the client's turn ends; the stamp pass takes
	// its images once they are all rendered.
	TUniquePtr<FPlayCheckInputBurnInInFlight> InputBurnIn;
	bool bInputBurnInDecided = false;
	// skipped:no_renderer is logged once per run.
	bool bInputBurnInNoRendererLogged = false;

	// Every filmed client of the run, ascending by player number, recorded at Begin and never changed after
	// it: a late joiner is not filmed, and a filmed client's world tearing down aborts the run.
	// Always at least one while a run is in flight.
	TArray<FPlayCheckFilmedClient> FilmedClients;

	// Reads a show-UI Fixed or Dilation run's frames from the filmed windows' presents, from Begin until the flush ends or
	// the run aborts. Null on every other run, and where no Slate is up.
	TUniquePtr<FPlayCheckWindowFrameReader> FrameReader;

	// How long a Fixed or Dilation frame waits for a readback slot before its ring reads it through an extra one.
	static constexpr double MaxSecondsWaitingForReadbackSlot = 2.0;

	// Whether this run has warned of a frame read back in a format with no conversion to 8-bit BGRA.
	bool bUnconvertedReadbackFormatWarned = false;

	// The client the post-capture passes are on: FilmedClients[PipelineClientIndex].
	int32 PipelineClientIndex = 0;

	// Every live player at Begin, filmed or not, as the manifests name them; other_players is this minus the
	// client a manifest describes.
	TArray<FPlayCheckPlayer> PlayersAtBegin;

	// The play session's settings at Begin, as manifest.json's play_net_mode and network_emulation publish
	// them: read then rather than at the manifest write, which can come after play has ended. Unset outside
	// the editor, where both keys are null.
	struct FSessionPlaySettingsRecord
	{
		FString PlayNetMode;
		bool bNetworkEmulationEnabled = false;
		FString NetworkEmulationProfile;
		FString NetworkEmulationTarget;
	};
	TOptional<FSessionPlaySettingsRecord> SessionPlaySettingsAtBegin;

	// The running play session's own settings (its request's copy of ULevelEditorPlaySettings), or the
	// editor's when no session runs; unset outside the editor.
	static TOptional<FSessionPlaySettingsRecord> RecordSessionPlaySettings();

	// The additive v7 keys of a manifest describing FilmedClient's frames, onto JsonObj.
	void WriteFilmedPlayerFields(FJsonObject& JsonObj, const FPlayCheckFilmedClient& FilmedClient) const;

	// FilmedClient's time_dilation record: its own world's observed range against the world governing it.
	FPlayCheckTimeDilationRecord MakeTimeDilationRecord(const FPlayCheckFilmedClient& FilmedClient) const;

	// The time_dilation of the manifest describing FilmedClient's frames; null when nothing was observed (a
	// realtime run).
	TSharedPtr<FJsonValue> MakeTimeDilationJson(const FPlayCheckFilmedClient& FilmedClient) const;

	// The time_dilation at the top of a multi_client manifest: the run's slowed world as slowed_world names it,
	// with the observed range over every filmed world, and filmed_world null because there are several.
	TSharedPtr<FJsonValue> MakeRunTimeDilationJson() const;

	// manifest.json's slowed_worlds: every world a Dilation run slowed, the authority first; empty when it
	// slowed none.
	TArray<TSharedPtr<FJsonValue>> MakeSlowedWorldsJson() const;

	// manifest.json's shot_at_begin and shots_ended for FilmedClient, onto JsonObj.
	void WriteShotFields(FJsonObject& JsonObj, const FPlayCheckFilmedClient& FilmedClient) const;

	// The pipeline client's share of the result, from its files as they are now.
	FPlayCheckBurstClientResult MakePipelineClientResult() const;

	// Where a client's post-capture passes end. A single-player run completes as it always has. A run filming
	// several writes this client's manifest, keeps its share of the result, and moves the pipeline on to the
	// next client -- or, after the last, writes the multi_client manifest and completes the run.
	void FinishPipelineClient();

	// After a client's passes, finished or failed, in a run filming several: the next client's passes, or,
	// after the last, the end of the run, failed when any client failed (MultiClientFailureReason).
	void AdvanceMultiClientPipeline();

	// Every move from FlushingFrames into ComposingSheets.
	void EnterComposingSheets();

	// Copies each filmed client's input record from the drive manager, once per client, closing the capture's input
	// window. Called when capture ends and before any manifest a run writes without passing through it (an abort).
	void TakeInputRecords();

	// The capture's input window: the engine frame at Begin and when the input records were taken.
	int64 InputWindowFirstEngineFrame = INDEX_NONE;
	int64 InputWindowLastEngineFrame = INDEX_NONE;

	// Stops FilmedClient's realtime recorder and takes its mp4 outcome.
	void StopRealtimeRecorder(FPlayCheckFilmedClient& FilmedClient);
	// A stopped Recorder's mp4: its frames, each with the readings of the engine frame it shows, and its outcome (status,
	// error, note, path, sizes and counts).
	void TakeRecorderMp4(FPlayCheckFilmedClient& FilmedClient, const FPlayCheckRealtimeRecorder& Recorder);

	// bGpuRecorderRun. Whether this run's mp4s are recorders' (Realtime too).
	bool UsesRecorders() const { return ActiveOptions.bRealtime || bGpuRecorderRun; }
	// From OnViewportRenderedCaptureFrame: hands the frame FrameFilename, which FilmedClient's viewport just drew, to its
	// recorder at PendingFrameTimeHns.
	void FilmFrameWithRecorder(FPlayCheckFilmedClient& FilmedClient, const FString& FrameFilename, FViewport& RenderedViewport);
	// Takes every recorder's settled frames (a row each, or a lost frame).
	void HarvestRecorderFrames();
	void HarvestRecorderClient(FPlayCheckFilmedClient& FilmedClient);
	// Stops every client's recorder as filming ends: the frames its mp4 lacks move to missing_frames. Nothing on a run
	// without them.
	void StopPacedRecorders();

	// Gives every client left with no frame and no Realtime mp4 the FailureCause it lacks, and warns of it. Called as filming
	// ends, before the run's log summary closes so that carries the cause too, and when a Realtime run is aborted.
	void RecordNoFootageCauses();

	// The run's FailureCause: every filmed client's own, each under its player, joined by "; ".
	FString MakeRunFailureCause() const;

	// Puts every filmed viewport back to the size it had before Begin fixed it, and drops the overrides. Idempotent; called
	// when capture ends and on every abort, Reason saying which in the log.
	void RestoreViewportSizes(const TCHAR* const Reason);

	// Why a run filming several players failed, empty when it did not: the players whose Realtime encoder
	// failed, then the first client failure (MultiClientFailureReason).
	FString MakeMultiClientRunFailureReason() const;

	// Forget the pipeline client's stamp pass and mp4 outcome, so the next client starts clean.
	void ResetPipelineState();

	// <run>/manifest.json of a run filming several players: the run-level keys and one clients[] entry per
	// filmed player, and deliberately NO frames[] and NO frame_timings[], so a reader of single-client
	// manifests pointed at it fails loudly instead of misreading it. False when it could not be written.
	bool WriteMultiClientManifest(const FString& FailureReason);

	// Ends an aborted run filming several players: the client the abort interrupted lands its manifest, then
	// CompleteMultiClientRun finishes every client after it. The run fails for the abort, with any client that
	// had already failed named after it: "<abort reason>; earlier: <MultiClientFailureReason>".
	void AbortMultiClientRun(const FString& FailureReason);

	// Ends a run filming several players: every client still without a manifest -- the run was aborted before
	// the pipeline reached it -- gets one, with no mp4; then the multi_client manifest, then the run's result.
	void CompleteMultiClientRun(const bool bSuccess, const FString& FailureReason);

	// Writes the pipeline client's manifest and keeps its share of the result, naming the .tmp beside
	// manifest.json when the new manifest could not be moved into place. False when it could not be written.
	bool WritePipelineClientManifestAndShare();

	// The client shares already finished, in pipeline order.
	TArray<FPlayCheckBurstClientResult> CompletedClientResults;

	// The first client failure of a run filming several players, "<reason>: player <N>"; empty while none has
	// failed. The pipeline carries on with the other clients, and the run fails with this once they are done --
	// or, when an abort ends the run first, with the abort's reason followed by this one (AbortMultiClientRun).
	FString MultiClientFailureReason;

	// The players of a Realtime run filming several whose encoder failed to open, or whose mp4 ended failed:
	// each such client's mp4 is "failed", and the run fails as realtime_encoder_failed naming them.
	TArray<int32> RealtimeEncoderFailedPlayers;

	// play_net_mode and network_emulation from SessionPlaySettingsAtBegin, onto JsonObj; both null outside
	// the editor.
	void WriteSessionPlaySettingsFields(FJsonObject& JsonObj) const;

	// The players live at Begin whose numbers ExcludedNumbers does not hold, ascending by number.
	TArray<FPlayCheckPlayer> CollectPlayersAtBeginExcept(const TConstArrayView<int32> ExcludedNumbers) const;

	// The numbers of every player this run films.
	TArray<int32> CollectFilmedPlayerNumbers() const;

	// The numbers of the players live at Begin that this run does not film.
	TArray<int32> CollectOtherPlayerNumbers() const;

	// A Dilation run slows every authority world in the session, not only the filmed client's: every PIE
	// client in one process shares GFrameCounter and the editor's tick, so a capture that slowed one server
	// of several, or one standalone world of several, would film worlds running at different speeds. Every
	// in-process client world is slowed locally on the same tick, rather than left at full speed until the
	// server's replicated value reaches it. The first slowed world, the one governing the first filmed client,
	// keeps its fields below (TimeDilationWorldSettings, PriorTimeDilation, ...); this holds every other one. A
	// filmed client's time_dilation describes whichever of them governs it (GoverningSlowedWorldIndex).
	struct FPlayCheckAdditionalSlowedWorld
	{
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<AWorldSettings> WorldSettings;
		FString WorldName;
		// A client world, slowed locally, rather than an authority; recorded at Begin, while the world exists.
		bool bClientWorld = false;
		float PriorTimeDilation = 1.0f;
		float AppliedTimeDilation = 1.0f;
		// "restored", "left_game_value" or "world_gone" once restored. A filmed client's time_dilation.restore
		// when this is the world governing it: a standalone player filmed beside another, each its own authority.
		FString RestoreOutcome;
	};
	TArray<FPlayCheckAdditionalSlowedWorld> AdditionalSlowedWorlds;

	// FlushingFrames stops waiting for a due frame or a PNG write once nothing has settled for
	// FlushStallTicks ticks and FlushStallSeconds seconds, rather than holding the run and its engine
	// overrides until the world ends: a due frame still undrawn then is listed as not drawn, and the PNG
	// writes still running are waited for.
	int32 FlushTicksSinceProgress = 0;
	double FlushLastProgressSeconds = 0.0;

	// See SuppressScreenMessagesForDueFrame.
	bool bScreenMessagesSuppressed = false;
	bool bScreenMessagesPriorState = true;

	// Per filmed client, at most this many PNG writes and this many bytes of pixels in flight. A frame read
	// back beyond either waits for the client's oldest writes to finish before it is queued, so the backlog
	// slows the capture down rather than costing it frames. The byte cap binds above about 1440p, where 64
	// frames would hold gigabytes.
	static constexpr int32 MaxPendingPngWrites = 64;
	static constexpr int64 MaxPendingPngBytes = 1024ll * 1024 * 1024;

	TOptional<FPlayCheckBurstResult> PendingResult;

	// Results of runs set aside before their owner collected them, oldest first, served by token
	// through HasResult / TryConsumeResult. Bounded: an owner that died never collects its entry, and
	// the oldest is dropped, with a warning, once the list is full.
	TArray<FPlayCheckBurstResult> ParkedResults;
	static constexpr int32 MaxParkedResults = 16;

	// Mp4 stage outputs (populated by the ComposingSheets decision and the EncodingMp4 poll).
	FString Mp4StatusDuringRun;            // "ok" | "failed" | "skipped:no_frames" | "skipped:no_encoder" | "aborted:<reason>"
	// LaunchMp4Encode ran for this run, whatever its outcome.
	bool bMp4EncodeAttempted = false;
	// The encoder's or the frame reader's error when Mp4StatusDuringRun is "failed"; empty otherwise.
	FString Mp4ErrorDuringRun;
	// What an "ok" mp4 lacks, or what became of an earlier run's partial file (manifest mp4_note).
	FString Mp4NoteDuringRun;
	int32 ResolvedPlaybackFpsRequested = 0;  // mirror of options for manifest
	int32 ResolvedPlaybackFpsUsed = 0;       // post-compute

	// Fixed-timestep override bookkeeping. PriorUseFixedTimeStep/PriorFixedDeltaTime capture the
	// engine state at Begin() so the restore is exact; bFixedTimestepEngaged gates the one-shot
	// restore so any exit path can call RestoreFixedTimestepIfEngaged() safely.
	bool bFixedTimestepEngaged = false;
	bool bPriorUseFixedTimeStep = false;
	double PriorFixedDeltaTime = 0.0;

	// Dilation-path time dilation bookkeeping, the same ownership-checked restore as the camera
	// director's near clip plane: PriorTimeDilation is what Begin() found, AppliedTimeDilation what the
	// world accepted (its Min/MaxGlobalTimeDilation may clamp the request), and the restore writes the
	// prior value back only while the world still holds the applied one.
	bool bTimeDilationEngaged = false;
	bool bTimeDilationSetByCapture = false;
	float PriorTimeDilation = 1.0f;
	float AppliedTimeDilation = 1.0f;

	// Every screenshot-path run observes its filmed worlds' dilation, set or not, because a game can run
	// its own dilation under any timing mode; each filmed client holds its own observation. The fields
	// here describe the run's own slowed world, the one governing the first filmed client.
	// TimeDilationRestoreOutcome is "restored", "left_game_value", "world_gone" or "not_set_by_capture".
	bool bTimeDilationObserved = false;
	FString TimeDilationRestoreOutcome;
	TWeakObjectPtr<AWorldSettings> TimeDilationWorldSettings;

	// The run's own slowed world by name, the authority TimeDilationWorldSettings above belongs to; each
	// filmed client names the world it was filmed on and the one governing it (FPlayCheckFilmedClient).
	FString SlowedWorldName;

	// Filming ticks on which any filmed world did not hold the value the capture set (or found); each
	// client counts its own.
	int32 FilmingTicksOffExpectedTimeDilation = 0;

	// The worlds a live run depends on, recorded at Begin(): each filmed client's (FilmedClients), the
	// one whose time dilation governs the first of them (itself, or the in-process authority of a network
	// client), and the one governing each other filmed client (FPlayCheckFilmedClient::TimeDilationWorld).
	// OnWorldTeardown aborts only for these. bRunWorldsRecorded is false when Begin found no play world at
	// all, and then any play world's teardown is taken as the run's.
	TWeakObjectPtr<UWorld> TimeDilationWorldAtBegin;
	bool bRunWorldsRecorded = false;

	// Gates the one-shot restore so any exit path can call RestoreThrottleIfEngaged() safely.
	bool bThrottleOverrideEngaged = false;
	// The SetByTemp tag this manager holds its frame-limit cvars under; unique per manager.
	FName ThrottleCVarTag;
	// Logged only: each cvar is handed back by unsetting the override, not by writing its prior value.
	FString FrameLimitCVarSummary;
	// One bit per frame-limit cvar already warned about this run, so a game that keeps re-applying its
	// cap is reported once.
	uint32 FrameLimitDriftWarnedMask = 0;
	// One bit per frame-limit cvar held at console priority at another value this run, found at Begin or set while the run
	// films. Never set again this run: the console manager refuses and logs every attempt.
	uint32 FrameLimitConsoleHeldMask = 0;
	// Each of those as "name=value" as it was found, for the manifest's frame_limits_held.
	TArray<FString> FrameLimitsHeldByConsole;
	// One bit per frame-limit cvar already set at temporary priority by someone else before this run.
	uint32 FrameLimitPriorTempMask = 0;
	// Each frame-limit cvar's value at Begin, by its index in the cvar table, for a restore that finds the
	// capture's own value written back untagged.
	TArray<FString> FrameLimitPriorValues;
	// The editor's opt-out from CPU throttling, which also covers a minimized editor.
	FDelegateHandle EditorThrottleOptOutHandle;

	// Fixed/screenshot-path warm-up frames still to discard before frame 0 (opts.warmup_frames). The
	// realtime path carries its own counter inside FPlayCheckRealtimeRecorder.
	int32 WarmupFramesRemaining = 0;
	// The warmup_frames the run was asked for, before Begin raised it; manifest.json's warmup_frames_requested.
	int32 RequestedWarmupFrames = 0;

	// The engine-frame windows settles spanned this run ([FirstEngineFrame, EndEngineFrame); MAX_int64 while still open),
	// published as manifest.json's lighting_settle and as "lighting_unsettled" on the frame_timings[] rows rendered inside
	// one.
	struct FLightingSettleWindow
	{
		int64 FirstEngineFrame = 0;
		int64 EndEngineFrame = MAX_int64;
		FString Reason;
	};
	TArray<FLightingSettleWindow> LightingSettleWindows;
	FDelegateHandle LightingSettleHandle;
	FDelegateHandle LightingSettleEndedHandle;
	FDelegateHandle LightingLevelAddedHandle;
	// When the warm-up began waiting past its count for a settle (0: not yet). After MaxWarmupHoldSeconds (levels
	// streaming in faster than a settle ends, or a slow frame rate) it stops waiting, well inside a timed capture's
	// wait for its warm-up, and the frames still under the settle are flagged instead.
	double WarmupHoldStartSeconds = 0.0;
	static constexpr double MaxWarmupHoldSeconds = 5.0;
	// The once-per-run warning about a settle over saved frames has been logged.
	bool bLightingSettleWarned = false;
	// LightingSettle::IsRecipeSuppressed as filming ended or was aborted.
	bool bLightingRecipeSuppressedAtEnd = false;

	// Realtime NVENC->mp4 path: each filmed client holds its own recorder (FPlayCheckFilmedClient::Recorder).
	// When set, Mp4CodecLabelOverride supersedes the in-process codec label in the manifest/result.
	FString Mp4CodecLabelOverride;

	// The in-flight H.264 encode task and its cancel flag. Non-null only in EncodingMp4; every exit
	// from that state cancels or collects it and resets this before the run state goes.
	TUniquePtr<FPlayCheckMp4EncodeInFlight> Mp4Encode;

	// Counts the log, through PlayCheckScene's shared capture, from Begin() until filming ends (Tick collects it
	// while filming and finishes it once the run is no longer IsCapturing()), so the stamp and encode passes'
	// own lines are not counted.
	TUniquePtr<UE::PlayCheckScene::FLogTally> RunLog;
	// What FinishRunLog summarized, for the result and WriteManifestV2.
	int32 RunLogErrorCount = 0;
	int32 RunLogWarningCount = 0;
	int32 RunLogScriptErrorCount = 0;
	TArray<UE::PlayCheckScene::FLogMessageCount> RunLogTopMessages;

	// Lifetime binding to UGameViewportClient::OnViewportRendered(), where every screenshot-path frame
	// is captured. Held for the manager's whole life rather than armed per run: the delegate is static on
	// UGameViewportClient, so one bind in the constructor and one unbind in the destructor is the only
	// pairing that cannot be skipped by an exit path, and the handler costs a state compare when no
	// capture is in flight.
	FDelegateHandle ViewportRenderedCaptureHandle;

	// Lifetime binding to UPlayCheckCameraDirectorSubsystem::OnShotEnded(), for the same reason.
	FDelegateHandle ShotEndedHandle;
};

#undef UE_API
