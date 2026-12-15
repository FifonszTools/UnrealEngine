// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "PlayCheckPlayers.h"
#include "PlayCheckCaptureTypes.generated.h"

#define UE_API PLAYCHECK_API

struct FPlayCheckBurstOptions;
struct FPlayCheckBurstResult;

// Which strategy advances time while frames are collected. These are genuinely exclusive -- an
// enum rather than a set of flags, so the combination that has to be rejected cannot be expressed.
UENUM(BlueprintType)
enum class EPlayCheckCaptureTiming : uint8
{
	// Slomo time-dilation + screenshot requests, encoded to H.264 in-process. The general-purpose default.
	Dilation,

	// The sim advances exactly 1/FixedFps per tick (Every ticks per captured frame): temporally exact on playback, hitchy
	// in wall clock. For deterministic content (skeletal anim, scripted transforms, splines).
	// Cannot reproduce GPU-temporal effects.
	Fixed,

	// Live backbuffer to a hardware-encoded mp4 off the present hook. The only mode that captures
	// GPU-temporal effects: TAA/TSR, GPU Niagara, motion blur, temporal SSR/SSAO, auto-exposure.
	Realtime
};

// How a capture's time advances. Replaces EPlayCheckCaptureTiming, which is read only while no pacing is set.
UENUM(BlueprintType)
enum class EPlayCheckCapturePacing : uint8
{
	// What happens is recorded at wall-clock speed, as Timing Realtime films it, at Fps frames a second.
	Realtime,

	// Every engine frame advances every world of the session by exactly 1/Fps times its time dilation, however long it
	// takes to render, so the video shows each world at the speed it runs at; filmed as Timing Fixed films.
	WorldTime
};

// Deprecated and ignored: a capture writes its mp4 and manifest only; use ExtractStills or MakeContactSheet.
UENUM(BlueprintType)
enum class EPlayCheckCaptureStills : uint8
{
	Auto,
	Sheets,
	None
};

// Where the capture engine is in its lifecycle. Truthful across the WHOLE run, which is what makes
// it pollable: IsCapturing() goes false the moment frames stop being collected, long before the
// mp4 and manifest.json exist. Idle is only reported once a run's result has
// been delivered (OnCaptureCompleted has fired, or a script binding drained it), so a poller that
// sees Idle after a run started can read the run's files.
UENUM(BlueprintType)
enum class EPlayCheckCaptureState : uint8
{
	// Nothing in flight. The previous run's artifacts, if any, are complete on disk.
	Idle,

	// Frames are being requested and written.
	Capturing,

	// Stop was requested; frames already requested are still landing on disk.
	FlushingFrames,

	// With capture.GpuRecorder 0, the input burn-in is stamped into the frame PNGs on worker tasks. Nothing is composed.
	ComposingSheets,

	// The frame PNGs are being encoded into the H.264 mp4 on a worker task.
	EncodingMp4,

	// The run finished and manifest.json is written; its result has not been delivered yet.
	Completed,

	// The run failed (or its world was torn down) and manifest.json is written; its result has
	// not been delivered yet.
	Failed
};

// Every setting a capture accepts, as one value. The same struct backs the console command
// (`capture.start <tag> key=value ...` -- each property below is named after its console key), the
// reflected StartCapture, and script bindings, so a default or a bound cannot differ between them.
// Defaults come from the capture engine itself; every one is stated beside its property.
USTRUCT(BlueprintType, MinimalAPI)
struct FPlayCheckCaptureOptions
{
	GENERATED_BODY()

	// Copies every default from FPlayCheckBurstOptions, the capture engine's own option set, so
	// the values below are never restated in a second place.
	UE_API FPlayCheckCaptureOptions();

	// Names the run: artifacts land under <Project>/Saved/Capture/<Tag>/<timestamp>[_<Label>][-<N>]/, the
	// -<N> only when an earlier run already took that name. Required. Characters illegal in a filename
	// are replaced with '_'.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	FString Tag;

	// Free-text run identifier, appended to the run directory and written to manifest.json so
	// before/after runs self-describe. Default empty.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	FString Label;

	// How long the capture runs before it stops itself; 0 (the default) leaves the run open until
	// StopCapture. Must not be negative. Under Fixed timing it is a frame count: exactly
	// ceil(round(Seconds * FixedFps) / Every) frames are captured (after any warm-up), however long each one
	// takes to render, so the clip spans Seconds of world time. For Dilation and Realtime it is a
	// wall-clock deadline set when the run starts: a Dilation capture films about Seconds * Slomo world
	// seconds, in as many frames as the screenshot cost allows, and a hitch spends real seconds of it.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	float Seconds = 0.0f;

	// How time advances while frames are collected, in place of Timing: once set it is the whole choice, and Timing,
	// FixedFps and RecordFps are not used. Default unset. Console: `pacing=realtime|worldtime`.
	UPROPERTY(EditAnywhere, Category = "PlayCheck")
	TOptional<EPlayCheckCapturePacing> Pacing;

	// Read only with Pacing set: frames a second. Default 30, 1..240. Console: `fps=N`.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 Fps = 30;

	// Deprecated, read only while Pacing is unset. Fixed is WorldTime at FixedFps, Realtime is Realtime at RecordFps, and
	// Dilation is Realtime with the game's own time dilation in place of Slomo.
	// Default Dilation. Console: `timing=dilation|fixed|realtime`, or the older `realtime=1`.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	EPlayCheckCaptureTiming Timing;

	// Set where a caller's own timing is applied (the console's keys, the toolset's settings): with Pacing unset, the
	// capture logs the pacing to set.
	bool bDeprecatedTiming = false;

	// Fixed timing only: the sim advances exactly 1/FixedFps per tick, so Every/FixedFps between
	// captured frames, and FixedFps/Every, rounded to a whole rate of at least 1, is the default playback
	// rate: real time whenever Every divides FixedFps. Default 30, 1..240.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 FixedFps;

	// Dilation timing only: the time dilation applied while capturing (0.25 films a quarter-speed
	// sim). Default 1.0, must be positive.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	float Slomo;

	// Screenshot paths (Dilation, Fixed): capture one frame every N rendered frames. Default 1, at most 3600.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 Every;

	// Realtime timing only: the mp4 cadence and encoder feed rate. Default 30, 1..240.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 RecordFps;

	// Realtime timing only: the hardware encoder's target bitrate. Default 12000, 1000..200000.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 BitrateKbps;

	// Deprecated and ignored: a capture writes its mp4 and manifest only; use ExtractStills or MakeContactSheet. Auto and
	// Sheets log a warning. Default None.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	EPlayCheckCaptureStills Stills;

	// mp4 playback framerate. 0 (the default) derives it: FixedFps for Fixed timing, RecordFps
	// for Realtime, clamp(Slomo * 30, 1, 30) for Dilation. At most 240.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 PlaybackFps;

	// Discard the first N captured frames so TSR/Lumen temporal history converges before the clip
	// starts. Default 0. A capture that resizes a filmed viewport (its Resolution differs from the viewport's size)
	// discards at least 8, and one whose lighting needs settling at least the settle's frames (a Realtime one starts
	// recording once the settle ends instead); manifest.json records warmup_frames_requested and the warmup_frames used.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	int32 WarmupFrames;

	// Settle Lumen lighting so frames are not washed out or dark after new content appears. Default true: unless every
	// filmed world has settled since its last new content (a play session's start, a level streaming in), the warm-up
	// runs a few frames that force Lumen to converge before frame 0 (none of them is saved), and lighting that re-settles
	// mid-capture (a level streaming into a filmed world, a client leaving Headless) flags its frames "lighting_unsettled"
	// in manifest.json. Turn it off only to film Lumen's own convergence.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	bool bSettleLighting;

	// The size every filmed player's game renders at while it is filmed, on every timing (console res=WxH, or res=native
	// for 0,0). Unset films 1920x1080 with bShowUI off. 0,0 films each viewport at its own size. Otherwise both even, X
	// 320..4096 and Y 180..2304. A size other than 0,0 is refused with bShowUI on, which films the on-screen size. The
	// window shows the game scaled while the capture runs, so a UMG HUD looks larger until it ends. Frames hold the 3D
	// view, the HUD canvas and PlayCheck's input display, never UMG or the debug canvas. A -game window is never
	// resized: it is filmed at its own size (-ResX/-ResY), and an explicit Resolution is refused there.
	UPROPERTY(EditAnywhere, Category = "PlayCheck")
	TOptional<FIntPoint> Resolution;

	// Film the viewport as shown, UI included (UMG, Slate, ShowDebug text), at its on-screen size, on every timing.
	// Default false, which films the game's render at Resolution. Either way each frame is grabbed from the filmed
	// player's own viewport, so no other viewport can serve it.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	bool bShowUI;

	// Publish the inputs PlayCheck injected into the filmed player in manifest.json: per frame_timings[] row what
	// was held, what changed since the previous saved frame and what the game did not register, plus a top-level
	// list of every input event. Default true. Governs the manifest only.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	bool bInputData;

	// Inputs in this capture's pixels. Default false, so reviewers never take it for game UI; manifest.json records the
	// inputs either way (InputData). A Realtime capture turns PlayCheck's live input display on for its
	// duration (even with capture.InputDisplay 0) in the window of every filmed player PlayCheck drives, so the mp4
	// records it: composited into the frames with bShowUI off, filmed off the screen with it on. So does a Fixed or
	// Dilation capture; with capture.GpuRecorder 0 it burns the input display into its saved frames after capture. Off,
	// frames composited at Resolution leave the live display out even while a window shows it; footage filmed off the
	// screen shows what the window shows.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	bool bInputBurnIn;

	// Player numbers to film, as their PIE window titles show them (Client 2 is 2, 0 is the server or listen host). Empty films the first client.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PlayCheck")
	TArray<int32> Players;

	// The one validation and conversion every entry point goes through. False, with a
	// human-readable reason in OutError, when a value is out of range. Tag is not checked here.
	bool ToBurstOptions(FPlayCheckBurstOptions& OutOptions, FString& OutError) const;
};

// A staged shot (PlayCheckCameraToolset) that ended while its player was filmed: the frames from FirstFrameAfterPath on are
// not filmed through it. With Reason "budget spent" its Frames or Seconds ran out mid-capture and the game's own camera took
// the view back.
USTRUCT(BlueprintType, MinimalAPI)
struct FPlayCheckCaptureShotEnd
{
	GENERATED_BODY()

	// What ended it: "budget spent", "stop requested", "restaged", "subject lost", "staged camera destroyed", "viewing
	// controller replaced", "play world replaced" or "world deinitialized".
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Reason;

	// Absolute path of the first saved frame drawn after it ended (on Realtime, the first still rendered after it). Empty
	// when only a Realtime run's mp4 holds footage after it, the player saved no frame, or a pause held the camera; when
	// only the mp4 holds footage after it, FirstMp4FrameAfter names that frame.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString FirstFrameAfterPath;

	// On Realtime, the first frame of the player's mp4 drawn after the shot ended, counted from 0: its line in
	// mp4_frames.jsonl (Mp4FramesPath). -1 on Fixed and Dilation, when Mp4FramesPath is empty, when no later mp4 frame has
	// a known engine frame (usually because the mp4 ended before the shot did), or when a pause held the camera.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 FirstMp4FrameAfter = -1;

	// How long the shot had run when it ended, in frames.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 ShotFrames = 0;

	// How long the shot had run when it ended, in world seconds.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	double ShotWorldSeconds = 0.0;
};

// One filmed player's share of a capture: its own folder, manifest and mp4. A single-player run has
// one, describing the run directory itself; a run filming several players has one per client_<N>/ folder.
USTRUCT(BlueprintType, MinimalAPI)
struct FPlayCheckCaptureClientResult
{
	GENERATED_BODY()

	// The player these files are of, by the number in its PIE window title.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FPlayCheckPlayerRef Player;

	// Absolute path of the player's folder: the run directory, or <run>/client_<N> in a multi-player run.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Directory;

	// The player's own single-client manifest.json.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString ManifestPath;

	// The player's mp4; empty unless Mp4Status is "ok".
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4Path;

	// Absolute path of this player's mp4_frames.jsonl on a Realtime run whose mp4 was published and whose index was
	// written: line k (from 0) describes mp4 frame k (its time in the video, engine frame, wall clock, clocks, camera,
	// input state with bInputData on, and the still showing it). Empty otherwise.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4FramesPath;

	// The player's mp4 status, as the run's Mp4Status describes it.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4Status;

	// Why the player's mp4 was not written; empty unless Mp4Status is "failed".
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4Error;

	// On a failed run, why this player delivered no frame or its Realtime mp4 failed, in words, e.g. "its window never
	// presented while it recorded; the window is minimized". Empty on a successful run and for a player that delivered both.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString FailureCause;

	// Frames of this player that reached disk.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 FrameCount = 0;

	// Requested frames of this player that never reached disk; its manifest's missing_frames names them.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 MissingFrameCount = 0;

	// MissingFrameCount by why each frame was lost: "not_drawn", "readback_slot", "readback_empty", "readback_failed",
	// "unconverted_format", "png_write_failed", "no_encoder", "encoder_dropped", "encoder_wait_timeout". Its manifest's
	// missing_frame_reasons. Empty when none was lost.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	TMap<FString, int32> MissingFrameReasons;

	// Frames whose viewport did not draw them before the next frame was due or the run ended.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 FramesNotDrawn = 0;

	// The size of this player's frames, in pixels, its manifest's frame_size: as filmed; its mp4's size on a Realtime
	// run; 0,0 when it has none.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FIntPoint FrameSize = FIntPoint::ZeroValue;

	// Where this player's frames came from: "render_target" (the game's render, at Resolution or the viewport's own size,
	// without UMG) or "on_screen" (the viewport as shown, UI included, with bShowUI on). Empty when it had no viewport.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString FrameSource;

	// The staged shots that ended while this player was filmed, in order. One that ended after the last saved frame (on
	// Realtime, the last frame in the mp4) changed nothing filmed and is left out, except where the player saved no frame to
	// place it against. manifest.json's shots_ended says when, and its shot_at_begin which shot was armed as the capture
	// began.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	TArray<FPlayCheckCaptureShotEnd> ShotsEnded;
};

// One distinct message logged while a capture filmed, and how many times it was logged.
USTRUCT(BlueprintType, MinimalAPI)
struct FPlayCheckCaptureLogMessage
{
	GENERATED_BODY()

	// The log category, or "BlueprintException" for a script exception, whose Message ends with the class and function
	// it was thrown in: "Accessed None trying to read property Target (BP_Door_C.Open)".
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Category;

	// "Fatal" | "Error" | "Warning".
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Verbosity;

	// The message text, cut to 1000 characters.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Message;

	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 Count = 0;

	// For a Blueprint script exception, the script call stack of its first occurrence; empty otherwise.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString CallStack;
};

// What a finished capture produced: the mp4 and manifest.json. Mp4Path may be empty with an
// explanatory Mp4Status (a failed encode, for instance, with Mp4Error saying why), which is not a failure of
// the capture. Every path is absolute.
USTRUCT(BlueprintType, MinimalAPI)
struct FPlayCheckCaptureResult
{
	GENERATED_BODY()

	// The run's token (StartCapture returns it; a Capture run gets its own). 0 means no run has finished yet.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int64 RunToken = 0;

	// True when the frames landed, or a recorder's mp4 did. An mp4 failure does not clear it.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	bool bSuccess = false;

	// True when a bounded wait ran out before the run delivered: the run is still in flight, in StillRunningState, and
	// nothing else here but RunToken is filled in. Not a failure: wait again for the same run.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	bool bStillRunning = false;

	// The capture engine's state when a bounded wait ran out, as GetCaptureStatus reports it: Capturing, FlushingFrames,
	// ComposingSheets or EncodingMp4 while the run works, Completed or Failed while its result is being delivered. Idle on
	// a delivered result.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	EPlayCheckCaptureState StillRunningState = EPlayCheckCaptureState::Idle;

	// Why the run failed, e.g. "world_teardown" when play ended mid-capture, or "no_frames_delivered"
	// when it ended with no frame and no realtime mp4. Empty on success.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString FailureReason;

	// On a failed run, why each failing player delivered no frame or lost its Realtime mp4, "player <N>: <cause>" joined by
	// "; " (the bare cause when no play session was live): the frames lost by reason and the earliest one, what a Realtime
	// recorder saw of its window, an RHI that draws nothing. Compare FailureReason, read this. Empty on success, and on a
	// failure that is no player's lack of footage. An aborted run carries only the causes known by then.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString FailureCause;

	// The Lumen lighting settle had lost its recipe when filming ended, because the GPU went over its video memory budget
	// this play session: lighting converged at Lumen's own pace, so early frames may look washed out or dark.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	bool bLightingRecipeSuppressed = false;

	// Error and Fatal lines logged, in any category, by every PIE client and the server (the log is the process's,
	// so in a multiplayer session these are the whole session's), while the run filmed (from start until filming
	// ended), each Blueprint script exception counted once; next to bSuccess so a result printed in part still shows
	// them. CHECK THIS before judging the footage: a Blueprint runtime error ("Accessed None ...") leaves the
	// frames looking fine while the gameplay under them is broken. It does not clear bSuccess, which is about
	// the files. manifest.json log_summary holds the same record.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 LogErrorCount = 0;

	// How many of LogErrorCount were Blueprint script exceptions. The same in PIE and in -game.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 LogScriptErrorCount = 0;

	// Warning lines logged while the run filmed, not counting the LogScript warnings that echo a script exception.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 LogWarningCount = 0;

	// The most frequent distinct error and warning messages (at most 10), errors first, identical lines
	// folded into one with their Count.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	TArray<FPlayCheckCaptureLogMessage> LogTopMessages;

	// The run's tag, with characters illegal in a filename replaced.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Tag;

	// The run's timestamp, YYYYMMDD-HHMMSS, as it appears in the directory and frame names.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString RunTimestamp;

	// Absolute path of the run directory holding every artifact below.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString RunDirectory;

	// manifest.json: every option, every frame's clocks and camera sample.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString ManifestPath;

	// The mp4. Empty unless Mp4Status is "ok", and in a multi-player run, where each player's own mp4 is in Clients.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4Path;

	// A single-player Realtime run's mp4_frames.jsonl, as on its one entry in Clients; empty for a run filming several
	// players (each player's is in Clients) and whenever no index was published.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4FramesPath;

	// "ok" | "failed" (the encode failed, or a Realtime recording failed or lost footage to a resize of the
	// filmed window; Mp4Error says why) | "skipped:no_frames" | "skipped:no_encoder" (a Realtime recording whose
	// encoder never opened) | "aborted:<reason>", where reason is what stopped the run before its mp4 was done:
	// world_teardown, module_shutdown, result_unavailable, or a failure while filming such as
	// override_fps_during_capture. In a multi-player run this, Mp4Error and Mp4CodecUsed are those of the first player
	// whose mp4 is not "ok", else the first player's.
	// A failed mp4 is not a failed capture. Check this rather than inferring from an empty Mp4Path.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4Status;

	// "h264_mf" (Media Foundation from saved frames) | "vp9" (RealtimeRecorder software encoding) |
	// "nvenc_h264" (Realtime's hardware recording) | "none".
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4CodecUsed;

	// Why the mp4 was not written; empty unless Mp4Status is failed.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString Mp4Error;

	// Frames that reached disk; in a multi-player run, the fewest any filmed player delivered.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 FrameCount = 0;

	// Requested frames that never reached disk: the filmed viewport did not draw before the next frame was
	// due, or the frame's PNG could not be written. manifest.json missing_frames names them. They are absent
	// from FrameCount and the mp4.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 MissingFrameCount = 0;

	// MissingFrameCount by why each frame was lost, summed over the filmed players (each player's own is in Clients); the
	// reasons are listed there. Filled on every run that lost a frame, failed or not; empty when none was lost.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	TMap<FString, int32> MissingFrameReasons;

	// The size of the frames, in pixels, the manifest's frame_size; in a multi-player run 0,0, each player's being in
	// Clients.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FIntPoint FrameSize = FIntPoint::ZeroValue;

	// "render_target" (the game's render at Resolution, or at the viewport's own size, without UMG) or "on_screen" (the
	// viewport as shown, UI included, with bShowUI on); in a multi-player run the players' common value, empty when
	// they differ. Empty when no filmed player had a viewport.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	FString FrameSource;

	// The PlaybackFps setting as given; 0 derived it from the timing.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 PlaybackFpsRequested = 0;

	// The framerate the mp4 plays at.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	int32 PlaybackFpsUsed = 0;

	// Every filmed player's share, ascending by number. One entry for a single-player run, the same files
	// as the fields above. A run filming several players has one per client_<N>/ folder: RunDirectory and
	// ManifestPath above then name the run and its multi_client manifest, each client's mp4 and mp4 frame
	// index are here, FrameCount is the fewest any client delivered and MissingFrameCount the sum over all of them.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	TArray<FPlayCheckCaptureClientResult> Clients;

	// The numbers of the players that were live and not filmed, so a caller sees there was a choice.
	UPROPERTY(BlueprintReadOnly, Category = "PlayCheck")
	TArray<int32> OtherPlayers;

	static FPlayCheckCaptureResult FromBurstResult(const FPlayCheckBurstResult& BurstResult);

	// The error text a failed run's waiter gets. Callers match its start, so anything new goes on the end.
	FString DescribeFailure() const;
};

#undef UE_API
