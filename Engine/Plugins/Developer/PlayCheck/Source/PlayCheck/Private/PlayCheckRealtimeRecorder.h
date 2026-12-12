// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "RHIFwd.h"
#include "HAL/CriticalSection.h"
#include "PlayCheckReadbackRing.h"
#include "RealtimeRecorderTypes.h"
#include <atomic>

class FPlayCheckDeckTexture;
class FTextureRenderTargetResource;
class FViewport;
class UGameViewportClient;
class SWindow;
class SViewport;
class ISlateViewportProvider;
class FPlayCheckReadbackRing;
class FPlayCheckSoftwareVideoSink;
struct FPlayCheckShownDeck;
class FSlateRect;
struct FDisplayMetrics;

namespace UE::RealtimeRecorder
{
	class FPushVideoProducer;
	class FRealtimeRecording;
}

// Which engine frames a Realtime run films and the time each is stamped with. The run's recorders share one, so every
// client is given the same engine frames to film, at the same times. A frame's time is the wall clock read on the game thread as the
// frame began, before its tick: the same whenever each client's viewport rendered, and not scaled by a time dilation.
class FPlayCheckRealtimeFrameSchedule
{
public:
	// Game thread, as is the destructor.
	explicit FPlayCheckRealtimeFrameSchedule(int32 RecordFps);
	~FPlayCheckRealtimeFrameSchedule();

	// Game thread: the engine frame drawn from here on began at FrameSeconds.
	void BeginFrame(double FrameSeconds) const;
	// Render thread: whether the engine frame now rendering is filmed, with its time when it is. One answer per engine
	// frame, whoever asks: the first frame asked about is filmed, then each that began at least 0.98 of a frame interval
	// after the last.
	bool IsFrameDue_RenderThread(double& OutFrameSeconds) const;

private:
	// Render thread only; shared with the render commands that bring each frame's time over.
	struct FFrame
	{
		// When the engine frame now rendering began, and when the last one filmed did; -1 before the first.
		double Seconds = -1.0;
		double LastDueSeconds = -1.0;
	};

	const double FrameInterval;
	const TSharedRef<FFrame, ESPMode::ThreadSafe> Frame;
	FDelegateHandle FrameBeganHandle;
};

// Tunables for a realtime capture recording.
struct FPlayCheckRealtimeRecordOptions
{
	int32 RecordFps = 30;               // mp4 cadence; FrameSchedule films about this many engine frames a second
	int32 BitrateKbps = 12000;          // NVENC target bitrate
	int32 WarmupFrames = 0;             // discard the first N presented frames so TSR/Lumen converge first
	// Discard presents of engine frames before this one (a present of frame N carries GFrameCounterRenderThread N), drawn
	// before the live input display a capture just showed; 0 keeps every present.
	uint64 FirstFrameCounter = 0;
	// Film the viewport's render target each time the viewport renders, rather than its region of the window's backbuffer
	// at each present: the 3D view and HUD canvas at the render size, with the live input display composited in.
	bool bFilmRenderTarget = false;
	// The caller chooses each frame filmed and when the mp4 shows it (FilmViewportFrame, FilmPresentedFrame): RecordFps is
	// only the mp4's clock, and the throttle, warm-up, first-frame skip above do not apply. No frame is
	// dropped for a busy encoder or readback ring before a bounded wait has run out; a paced frame lost after push fails
	// the mp4 and names the missing frame and reason.
	bool bPaced = false;
	// Not paced: chooses and times the frames filmed after the first-frame skip and warm-up. Required, one for the run.
	TSharedPtr<FPlayCheckRealtimeFrameSchedule> FrameSchedule;
};

// One frame a paced recording films.
struct FPlayCheckPacedFrame
{
	// Names the frame in its outcome; unique in the recording.
	FString Key;
	// When the mp4 shows it, in 100 ns units on the caller's clock, rising; the mp4 starts at its first frame's.
	int64 TimeHns = 0;
	// GFrameCounter of the draw filmed.
	uint64 EngineFrame = 0;
};

// What became of a paced frame. A frame filmed was handed to the encoder; GetMuxedFrames says whether the mp4 holds it.
struct FPlayCheckPacedOutcome
{
	FString Key;
	bool bFilmed = false;
	// When not filmed: why, as a missing_frame_reasons key, and the detail.
	const TCHAR* LostReason = TEXT("");
	FString LostDetail;
};

// A paced recording's waits and losses.
struct FPlayCheckPacedStats
{
	// Frames that waited for the encoder to finish an earlier one, and the longest such wait.
	int32 EncoderWaits = 0;
	double EncoderWaitSecondsMax = 0.0;
	// Its ring's: a frame refused a slot is lost when the software encoder needed it.
	FPlayCheckReadbackRingStats Readback;
};

// One frame written into the mp4, in mp4 order, so its index is its sample's index: the sample's time (from 0) and duration as
// muxed (100 ns units), whether it is a keyframe, and the engine frame and wall clock of the frame it shows (-1 when not
// known): when it was presented, or for an unpaced recording the time its schedule gave the engine frame.
struct FPlayCheckMuxedFrame
{
	int64 TimeHns = 0;
	int64 DurationHns = 0;
	bool bKeyframe = false;
	int64 EngineFrame = -1;
	double PresentWallClockSeconds = -1.0;
};

// FPlayCheckRealtimeRecorder: captures the game viewport's region of its window's backbuffer in real
// time off the Slate OnBackBufferReadyToPresent hook (the GameplayMediaEncoder pattern). The region is
// the viewport widget's own rect in its window: the whole client area of a standalone game window, the
// window below its Slate title bar for New Editor Window PIE, and the viewport's panel when PIE plays
// in a level editor viewport, whose window is the editor's. Presented frames are pushed into a Realtime Recorder
// session at RecordFps. AVCodecs encodes them with hardware H.264, and the shared recorder writes a fragmented
// MP4 with exact sample timing for the frame index.
//
// Unlike the legacy FScreenshotRequest path, nothing here flushes the rendering thread or runs
// under slomo, so animation timing is preserved.
//
// With bFilmRenderTarget the frames come from the viewport's own render instead: each time it renders
// (UGameViewportClient::OnViewportRendered), one render command reads its render target on the render thread -- the
// viewport's own texture, or in -game, where it draws straight to its window, the backbuffer before Slate draws UMG over it
// -- and draws it into one composite texture with the live input display's Deck blended over it (UpdateDeck). The encoder
// reads that composite, so a minimized or hidden window still records and a resized panel changes nothing.
//
// Without a hardware H.264 encoder the frames fed are read back through the recorder's FPlayCheckReadbackRing and encoded in
// software by FPlayCheckSoftwareVideoSink once they are on the CPU. A frame the ring or
// the sink has no room for is dropped and counted (GetEncoderDroppedFrameCount); only Stop waits, for the copies in flight,
// at most StopReadbackWaitSeconds.
//
// Threading: encoder submission and readback copies happen on the render thread; the game thread harvests the ring's
// readbacks. The shared recorder and the software sink encode on their own threads. Start()/Pump()/Stop() are game-thread only.
class FPlayCheckRealtimeRecorder
{
public:
	// Out-of-line because the Realtime Recorder types are incomplete here.
	FPlayCheckRealtimeRecorder();
	~FPlayCheckRealtimeRecorder();

	FPlayCheckRealtimeRecorder(const FPlayCheckRealtimeRecorder&) = delete;
	FPlayCheckRealtimeRecorder& operator=(const FPlayCheckRealtimeRecorder&) = delete;

	// Resolve GameViewport's window -- the filmed world's own viewport, never GEngine->GameViewport,
	// which under multi-client PIE is whichever client the editor last swapped in -- create the
	// (still-unopened) encoder, install the present hook. Returns false if there is no game viewport
	// window to capture. With bFilmRenderTarget only the viewport is needed, and the viewport-render
	// binding replaces the present hook; false when GameViewport has no viewport to record.
	bool Start(const UGameViewportClient* const GameViewport, const FString& OutputDirectory, const FString& Tag,
		const FPlayCheckRealtimeRecordOptions& InOptions);

	// Game thread: drain read-back frames -> software encoder, and encoded packets -> mp4 muxer.
	void Pump();

	// Game thread, while recording: the live input display's Deck as it is shown now, or unset when it is not. With
	// bFilmRenderTarget the Deck is drawn offscreen when it changed and blended into every later frame at its anchored rect;
	// unset removes it. Does nothing on the present hook, whose backbuffer already holds the overlay.
	void UpdateDeck(const TOptional<FPlayCheckShownDeck>& Shown);

	// bPaced with bFilmRenderTarget, game thread, from the draw of the filmed viewport: films that draw as Frame.
	void FilmViewportFrame(FViewport& Viewport, FPlayCheckPacedFrame Frame);
	// bPaced on the present hook, game thread, in engine frame Frame.EngineFrame: films the window's present of that
	// engine frame as Frame. The frame is lost (not_presented) when a later engine frame is presented first, none is for
	// PresentStallFrames engine frames and PresentStallSeconds, the window closes or the recording stops.
	void FilmPresentedFrame(FPlayCheckPacedFrame Frame);
	// Game thread: every paced frame settled since the last call.
	void TakePacedOutcomes(TArray<FPlayCheckPacedOutcome>& OutOutcomes);
	// Paced frames whose outcome has not been taken yet. Game thread.
	int32 GetOutstandingPacedCount() const;
	// Final after Stop.
	FPlayCheckPacedStats GetPacedStats() const { return PacedStats; }
	// How long a paced frame waits for the encoder, or for a readback slot, before it is lost.
	static constexpr double MaxSecondsWaitingForEncoder = 1.0;
	static constexpr double MaxSecondsWaitingForReadbackSlot = 1.0;
	static constexpr uint64 PresentStallFrames = 30;
	static constexpr double PresentStallSeconds = 5.0;

	// Game thread: detach the hook, wait for the GPU, drain the tail, finalize the mp4.
	// Only after a Start that returned true, and only once.
	void Stop();

	bool IsRecording() const { return bRecording; }
	// Frames fed to the encoder so far, as the render thread last published it. Any thread.
	int32 GetFedFrameCount() const { return PublishedFedFrameCount.load(std::memory_order_relaxed); }
	const FString& GetMp4Status() const { return Mp4Status; }
	// Why the mp4 failed; empty unless GetMp4Status() is "failed".
	const FString& GetMp4Error() const { return Mp4Error; }
	// What an "ok" mp4 lacks or retimed, and what became of an earlier run's partial file.
	const FString& GetMp4Note() const { return Mp4Note; }
	FString GetMp4Path() const;

	// FPlatformTime::Seconds() of the mp4's first sample, placing the mp4 on the wall clock beside another client's. When
	// no frame reached the mp4, when the first frame was fed to the encoder; -1 when none was. Read after Stop.
	double GetFirstEncodedFrameWallClock() const { return Mp4FirstSampleWallClock >= 0.0 ? Mp4FirstSampleWallClock : FirstEncodedFrameWallClock; }
	// The engine frame the last frame written into the mp4 was rendered from (GFrameCounterRenderThread), -1 when none
	// was: the mp4 holds nothing drawn after it. Read after Stop.
	int64 GetLastMp4EngineFrame() const { return LastMp4EngineFrame; }
	// Every frame written into the mp4, in order. Game thread; whole after Stop, and a software encode lists none before.
	const TArray<FPlayCheckMuxedFrame>& GetMuxedFrames() const { return MuxedFrames; }
	// Whether NVENC was asked to open and refused -- a busy or exhausted encoder. Read after Stop.
	bool DidEncoderFailToOpen() const { return bEncoderOpenFailed; }
	// Why no mp4 came out, from what the recorder saw of its window or viewport; empty when one did.
	// Read after Stop.
	const FString& GetNoFootageCause() const { return NoFootageCause; }
	// Whether the mp4 was encoded in software because no hardware encoder exists. Read after Stop.
	bool IsSoftwareEncode() const { return bSoftwareEncode; }

	// Whether the frame at NowSeconds needs a forced keyframe: the first, or about KeyframeIntervalSeconds after the last.
	static bool IsKeyframeDue(int32 FramesEncodedBefore, double NowSeconds, double PreviousKeyframeSeconds, double FrameInterval);
	static constexpr double KeyframeIntervalSeconds = 1.0;

	// Whether a recording whose hardware encoder did not open encodes in software: only when no hardware encoder exists (or
	// it is forced), never for a refused session.
	static bool ShouldEncodeInSoftware(bool bForced, bool bNoHardwareBackend) { return bForced || bNoHardwareBackend; }

	// What a recording saw of its target, as DescribeNoFootage reads it.
	struct FNoFootageFacts
	{
		bool bFilmRenderTarget = false;
		FString Mp4Status;
		FString Mp4Error;
		// Presents of the filmed window, or renders of the filmed viewport, while it recorded.
		int32 TargetDrawCount = 0;
		// Of those, the ones discarded: presents with no painted viewport rect or renders with no render target of a size to
		// film, draws of frames before the first the clip keeps, and the warm-up's.
		int32 RectUnresolvedSkipCount = 0;
		int32 BeforeFirstFrameSkippedCount = 0;
		int32 WarmupSkipCount = 0;
		int32 FedFrameCount = 0;
		// Frames sent to the encoder, which can still refuse or drop one.
		int32 EncodedFrameCount = 0;
		bool bEncoderOpenFailed = false;
		bool bTargetWindowDestroyed = false;
		// The filmed window's state or placement, in words; empty when not known.
		FString WindowState;
	};
	// Why a recording left no mp4; empty when it left one.
	static FString DescribeNoFootage(const FNoFootageFacts& Facts);
	// Where a window at WindowRect, in screen space, sits among Metrics' displays: the one holding most of it, or none.
	static FString DescribeWindowPlacement(const FSlateRect& WindowRect, const FDisplayMetrics& Metrics);
	// Why Window may present nothing: minimized, hidden, or where it sits among the displays. Game thread.
	static FString DescribeWindow(const SWindow& Window);

#if WITH_DEV_AUTOMATION_TESTS
	// Tests only: a paced recording with no viewport or window, encoded in software from the frames FilmCpuFrameForTest
	// gives it, so it runs without a GPU. Stop ends it as any other.
	void StartPacedForTest(const FString& OutputDirectory, const FString& Tag, const FPlayCheckRealtimeRecordOptions& InOptions);
	// Tests only: Frame with Pixels (Size.X * Size.Y, BGRA) as its readback.
	void FilmCpuFrameForTest(FPlayCheckPacedFrame Frame, const FIntPoint& Size, TConstArrayView<FColor> Pixels);
#endif
	// The size a paced recording's frames were filmed at, 0,0 when none was. Read after Stop.
	FIntPoint GetPacedCaptureSize() const { return FIntPoint(OpenedExtentX, OpenedExtentY); }
	// The size the mp4 was encoded at (the capture size floored even, or in software scaled to fit the encoder's maximum); 0,0
	// when no encoder opened. Read after Stop.
	FIntPoint GetEncodeSize() const { return bSoftwareEncode ? SoftwareEncodedSize : RecorderEncodeSize; }
	// Frames sent to the encoder that the mp4 lacks: refused, dropped with the encoder's frames in flight full, or never
	// returned as a packet. Read after Stop.
	int32 GetEncoderDroppedFrameCount() const { return EncoderDroppedFrameCount; }
	// Frames the encoder encoded though their copy into its texture was not seen complete within its wait; each may show
	// part of an earlier frame. Read after Stop.
	int32 GetEncoderFenceTimeoutCount() const { return EncoderFenceTimeoutCount; }

private:
	// Render thread: the present-hook entry point.
	void OnBackBufferReady(SWindow& SlateWindow, ISlateViewportProvider& ViewportProvider);

	// A paced frame on its way to the render thread: what to film, and whether a ring slot is already reserved for it.
	struct FPacedRequest
	{
		FPlayCheckPacedFrame Frame;
		bool bRingReserved = false;
		double RequestSeconds = 0.0;
	};
	// Game thread: counts Frame outstanding and reserves the ring slot a software encoder needs, waiting at
	// most MaxSecondsWaitingForReadbackSlot.
	FPacedRequest MakePacedRequest(FPlayCheckPacedFrame&& Frame);
	// Any thread: settles Request as lost, handing back its ring slot.
	void LosePacedFrame(const FPacedRequest& Request, const TCHAR* Reason, const FString& Detail);
	void SettlePacedFrame(const FString& Key, bool bFilmed, const TCHAR* Reason, const FString& Detail);
	// Render thread: films Request's frame, drawn at NowSeconds. EncodeSource, which already holds it, goes to the hardware
	// encoder, waited for when it is busy; ReadRegion of ReadSource is read back for the software encoder.
	// Settles the frame, but for a software frame, which its readback settles.
	void FilmPacedFrame_RenderThread(const FTextureRHIRef& EncodeSource, FRHITexture* ReadSource, const FIntRect& ReadRegion, const FPacedRequest& Request,
		double NowSeconds);
	// Render thread: the tag of Request's ring copy.
	FPlayCheckReadbackTag MakePacedTag(const FPacedRequest& Request, double NowSeconds) const;
	// Game thread: loses present requests no present has taken for too long, or all of them.
	void ExpirePacedPresentRequests(bool bAll, const TCHAR* Why);

	// Render thread helpers (called from inside OnBackBufferReady).
	void EncodeAndDrain_RenderThread(class FRHITexture* BackBuffer, double NowSeconds);
	// Reserves one ring slot for a fed frame the software encoder reads back, and fills OutTag for its copy. False, the
	// frame dropped and counted, when the ring is full.
	bool ReserveFedFrame_RenderThread(double NowSeconds, struct FPlayCheckReadbackTag& OutTag);
	// Pushes Region of Source into the recorder session as one frame, at SampleSeconds on the mp4's clock (the paced frame's
	// own time, or the wall clock since StartSeconds). Render thread.
	UE::RealtimeRecorder::EPushFrameResult PushToRecorder_RenderThread(FRHITexture* Source, const FIntRect& Region, double NowSeconds, uint64 EngineFrame,
		double SampleSeconds, double* OutWaitedSeconds = nullptr);
	// Copy/convert the region of the backbuffer at CaptureMin into EncodeTexture (B8G8R8A8_UNORM).
	// Same-format -> fast RHI copy; format mismatch (e.g. 10-bit HDR backbuffer) -> shader draw.
	void CopyToEncodeTexture_RenderThread(class FRHITexture* Source, const FIntPoint& CaptureMin);
	// The published viewport rect clipped to a backbuffer of Extent. False until the viewport is first
	// painted; the whole backbuffer once its widget is gone without a usable rect.
	bool ResolveCaptureRect_RenderThread(const FIntPoint& Extent, FIntRect& OutCaptureRect);
	// Encodes in software at Size, or, when the software encoder cannot take it, records why and encodes nothing. Render thread.
	void UseSoftwareEncoder_RenderThread(const FIntPoint& Size, const TCHAR* Why, const FString& SourceDescription);
	// Takes up the session OpenRecorderSession opened at the first frame of Size (even) and logs the source it films; sets
	// bEncoderOpen or bEncoderOpenFailed, or with no hardware encoder (or capture.RealtimeForceSoftwareEncode) falls back to
	// UseSoftwareEncoder_RenderThread. Render thread.
	bool OpenEncoder_RenderThread(const FIntPoint& Size, const FString& SourceDescription);
	// Game thread: opens the Realtime Recorder session at Size, the size this recording expects to film at (the recorder
	// scales a frame of another size to it). Records why when it cannot, and whether that is for want of a hardware encoder.
	void OpenRecorderSession(const FIntPoint& Size);

	// bFilmRenderTarget. Game thread, from UGameViewportClient::OnViewportRendered: enqueues the capture of TargetViewport's
	// render.
	void OnViewportRendered(FViewport* RenderedViewport);
	// Render thread: reads Viewport's render target (the frame's own texture, or -game's backbuffer) and films it.
	void CaptureViewport_RenderThread(FViewport& Viewport, const FIntPoint& RegionSize, const FPacedRequest* Request = nullptr);
	// The present path's pacing and warm-up around the composite: Region, the viewport's render size floored
	// even, is drawn 1:1 into the composite, or scaled onto it once it differs from the size the composite was made at.
	// Paced: Request is the frame this draw is, or null for a draw that only opens the encoder.
	void EncodeRenderTarget_RenderThread(FRHITexture* Source, const FIntPoint& RegionSize, double NowSeconds, const FPacedRequest* Request = nullptr);
	// Draws Source's Region into CompositeTexture and blends the Deck over it. Source is left in SRVMask, the state
	// EndRenderFrame gives a separate target and in which -game's backbuffer is handed on to Slate; never in Present.
	void DrawComposite_RenderThread(FRHITexture* Source, const FIntPoint& Region);
	// The frame size the Deck is laid out against: the composite's once it exists, else the viewport's last render size.
	FIntPoint GetDeckFrameSize() const;

	// Game thread: publish the viewport widget's rect in its window's pixels, from its last paint.
	void PublishViewportRect();

	// Game thread, from Slate: stop matching TargetWindow once it is destroyed.
	void OnWindowBeingDestroyed(const SWindow& Window);

	// Game thread helpers.
	// Moves the ring's landed frames on to the software encoder's sink. bAtStop lets the sink's queue be waited for, since
	// no frame follows.
	void HarvestReadbacks(bool bAtStop);
	// Stop's mp4 half, once every frame is in: finalize the mp4 and record what the file holds.
	void FinishMp4(bool bEncoderWasOpen);
	// FinishMp4 for the software encoder: finalize its mp4 and take the frames it wrote.
	void FinishSoftwareMp4();

	// Config / identity (set in Start, read-only thereafter).
	FString OutputDir;
	FString ActiveTag;
	FString Mp4AbsolutePath;
	FPlayCheckRealtimeRecordOptions Options;
	// Compared by address on the render thread, never dereferenced there. Cleared on the game thread when
	// Slate destroys the window, so a new window that reuses the address is never filmed in its place.
	std::atomic<SWindow*> TargetWindow = nullptr;
	FDelegateHandle WindowBeingDestroyedHandle;
	// Game-thread only: the widget whose paint geometry PublishViewportRect reads.
	TWeakPtr<SViewport> TargetViewportWidget;
	// Game-thread only: the filmed window, for where it is when nothing was filmed.
	TWeakPtr<SWindow> TargetWindowWeak;
	bool bTargetWindowDestroyed = false;
	// Presents of the filmed window (counted on the render thread) or renders of the filmed viewport (on the game thread)
	// while recording. Read after Stop's flushes.
	int32 TargetDrawCount = 0;
	FString NoFootageCause;

	// Game thread: the filmed window minimized, hidden, or placed among the displays; empty once it is gone.
	FString DescribeTargetWindow() const;

	// Render-thread-owned: set and cleared inside render commands (Start, Stop).
	FDelegateHandle BackBufferDelegateHandle;
	// Written on the game thread, read by the render-thread hook.
	std::atomic<bool> bRecording = false;

	// The Realtime Recorder session that encodes and muxes the mp4, opened on the game thread (Start, or Pump once the viewport
	// has been painted) at the size this recording expects, and the producer the render thread pushes frames into. The
	// render thread takes the session up at the first frame (OpenEncoder_RenderThread). Frames whose capture region later
	// differs in size from the opened one skip encoding on the present path.
	TSharedPtr<UE::RealtimeRecorder::FPushVideoProducer, ESPMode::ThreadSafe> RecorderFeed;
	TSharedPtr<UE::RealtimeRecorder::FRealtimeRecording, ESPMode::ThreadSafe> RecorderSession;
	// Game thread: why OpenRecorderSession opened no session, and whether that was for want of any hardware encoder; set
	// before the render thread reads them, which it does only after a session open was tried.
	FString RecorderOpenError;
	bool bRecorderNoHardwareEncoder = false;
	bool bRecorderForceSoftware = false;
	std::atomic<bool> bRecorderOpenTried = false;
	// The size the session encodes at, even; zero when none opened.
	FIntPoint RecorderEncodeSize = FIntPoint::ZeroValue;
	// Session outcome after StopAndWait.
	UE::RealtimeRecorder::FRecordingResult RecorderResult;
	// Paced frames listed filmed that the recorder dropped before the mp4; fails the mp4 in FinishMp4.
	int32 PacedRecorderLostCount = 0;
	// Render thread: paced frames accepted by PushToRecorder_RenderThread (Key, EngineFrame); read after Stop's flush
	// to name any frame missing from the finalized mp4.
	TArray<TPair<FString, uint64>> PacedPushedFrames;
	// Render thread: paced frames whose push failed, already listed lost (encoder_wait_timeout or no_encoder); read after Stop's flush.
	int32 PacedPushFailureCount = 0;
	bool bEncoderOpenAttempted = false;
	bool bEncoderOpen = false;
	// The render thread writes these; the game thread reads them only after Stop, whose FlushRenderingCommands
	// orders those reads after every write.
	bool bEncoderOpenFailed = false;
	double FirstEncodedFrameWallClock = -1.0;
	// Frames missing from the mp4, and the subset accepted by the recorder after its last muxed frame.
	int32 EncoderDroppedFrameCount = 0;
	int32 EncoderTailDroppedFrameCount = 0;
	// Taken from the encoder once Stop has flushed it.
	int32 EncoderFenceTimeoutCount = 0;
	int32 OpenedExtentX = 0;   // capture rect size NVENC was opened against (for the match gate)
	int32 OpenedExtentY = 0;
	int32 EncodeWidth = 0;     // even-floored encode/mp4 dims (H.264 4:2:0 needs even extents)
	int32 EncodeHeight = 0;
	// NVENC requires a DXGI_FORMAT_B8G8R8A8_UNORM input; the PIE backbuffer is sRGB-typed, so we
	// copy it into this non-sRGB PF_B8G8R8A8 intermediate each frame before encoding.
	FTextureRHIRef EncodeTexture;

	// Render-thread-only pacing state.
	double StartSeconds = 0.0;
	bool bStartSecondsSet = false;
	double LastEncodeSeconds = 0.0;
	int32 FedFrameCount = 0;
	// FedFrameCount for the game thread.
	std::atomic<int32> PublishedFedFrameCount = 0;
	int32 EncodedFrameCount = 0;
	// The software encoder's own encoded size, once it has finished; zero otherwise.
	FIntPoint SoftwareEncodedSize = FIntPoint::ZeroValue;
	// Frames not encoded because the capture rect no longer matched the size the encoder opened at.
	int32 SizeSkippedFrameCount = 0;
	// Presents discarded as drawn before Options.FirstFrameCounter.
	int32 BeforeFirstFrameSkippedCount = 0;
	// Draws discarded with nothing to film (no painted viewport rect, or no render target of a size to film), and by the warm-up.
	int32 RectUnresolvedSkipCount = 0;
	int32 WarmupSkipCount = 0;
	bool bEncodeSkippedSinceLastFrame = false;
	// Presented frames still to discard before the clip starts (opts.warmup_frames). Counts down on
	// the render thread; the first kept frame becomes the PTS baseline so playback starts at t=0.
	int32 WarmupRemaining = 0;
	// The software encoder's frames are read back through this, made in Start; render commands hold it too.
	TSharedPtr<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring;
	bool bUnconvertedFormatLogged = false;
	// Fed frames the ring had no room for, counted on the render thread.
	int32 RingDroppedSoftwareFrameCount = 0;

	// No hardware encoder exists, so the software one encodes: set on the render thread where the open fails, read on the
	// game thread after Stop's flush. The sink is the game thread's, started at the first frame it is given.
	bool bSoftwareEncode = false;
	// Why the software encoder was not used though no hardware one exists (a capture region too small for it); set and read
	// as bSoftwareEncode is.
	FString SoftwareRefusedError;
	TUniquePtr<FPlayCheckSoftwareVideoSink> SoftwareSink;
	bool bSoftwareSinkStartFailed = false;
	// How long Stop waits for the last copies to land, and for the software encoder's queue to take the last frames, in all.
	static constexpr double StopReadbackWaitSeconds = 2.0;
	static constexpr double StopSubmitWaitSeconds = 2.0;

	// Cross-thread queues (render produces, game consumes).
	FCriticalSection QueueCS;
	// Paced, under QueueCS: frames settled and not yet taken, and present requests no present has taken yet, oldest first.
	TArray<FPlayCheckPacedOutcome> PacedOutcomes;
	TArray<FPacedRequest> PacedPresentRequests;
	// Paced, game thread: frames requested whose outcome has not been taken.
	int32 PacedOutstandingCount = 0;
	// Paced: 0 until the encoder's open was tried, then 1 hardware, 2 software, 3 none. Written on the render thread.
	std::atomic<int32> PublishedEncoderKind = 0;
	// Paced. The encoder's fields are the render thread's on the hardware path and the game thread's in software; Stop
	// fills the rest. Read after Stop's flushes.
	FPlayCheckPacedStats PacedStats;
	// Paced: a wait for the encoder ran out and it has taken no frame since. The render thread's, or the game thread's in software.
	bool bPacedEncoderWaitRanOut = false;
	// StartPacedForTest: nothing is drawn or presented, and no render command touches the recorder. FilmCpuFrameForTest's
	// frames wait here for HarvestReadbacks, as the ring's do.
	bool bPacedTestFeed = false;
	TArray<FPlayCheckReadbackFrame> PacedTestReadbacks;
	// Under QueueCS: the game thread publishes it, the render thread reads it. Empty until the viewport
	// has been painted.
	FIntRect ViewportRectInWindow;
	bool bViewportWidgetGone = false;
	// Render-thread only: the last rect captured from, so a change is logged once.
	FIntRect LastCaptureRect;

	// bFilmRenderTarget. Game thread: the viewport filmed, compared by address and never dereferenced outside
	// OnViewportRendered, and its client, which must still own it; the binding; the viewport's last render size, floored
	// even.
	FViewport* TargetViewport = nullptr;
	TWeakObjectPtr<const UGameViewportClient> TargetViewportClient;
	FDelegateHandle ViewportRenderedHandle;
	FIntPoint NotedRegionSize = FIntPoint::ZeroValue;
	// Render thread only: what every kept frame is drawn into and encoded from (PF_B8G8R8A8, the frame size),
	// created at the first kept frame; the region size last scaled onto it, so a change is warned of once.
	FTextureRHIRef CompositeTexture;
	FIntPoint LastScaledRegion = FIntPoint::ZeroValue;
	// The composite's size for the game thread: zero until it exists.
	std::atomic<int32> PublishedCompositeWidth = 0;
	std::atomic<int32> PublishedCompositeHeight = 0;
	// Render thread only: the Deck to blend over each frame, and its rect in the frame; null when none is shown. Set by
	// commands UpdateDeck enqueues after the draw they hand over.
	FTextureRHIRef DeckTextureRenderThread;
	FIntRect DeckRectRenderThread;
	// Game thread only: draws the Deck offscreen, and what was last handed to the render thread.
	TUniquePtr<FPlayCheckDeckTexture> DeckTexture;
	bool bDeckTextureCreateAttempted = false;
	FTextureRenderTargetResource* HandedDeckResource = nullptr;
	FIntRect HandedDeckRect;

	// Game-thread-only outputs.
	int32 MuxedPacketCount = 0;
	int64 LastMp4EngineFrame = -1;
	TArray<FPlayCheckMuxedFrame> MuxedFrames;
	// Software readback time origin, -1 until the first frame arrives.
	int64 Mp4TimeOriginHns = -1;
	// Set by Stop from the first muxed frame; -1 when no frame reached the mp4.
	double Mp4FirstSampleWallClock = -1.0;
	FString Mp4Status = TEXT("skipped:no_encoder");
	FString Mp4Error;
	FString Mp4Note;
};
