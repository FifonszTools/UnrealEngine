// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PlayCheckRealtimeRecorder.h"
#include "PlayCheckDeckTexture.h"
#include "PlayCheckInputDisplay.h"
#include "PlayCheckMp4Encoder.h"
#include "PlayCheckModule.h"
#include "PlayCheckReadbackRing.h"
#include "PlayCheckSoftwareVideoSink.h"
#include "PlayCheckWindowFrameReader.h"
#include "RealtimeRecorderSubsystem.h"
#include "RealtimeRecording.h"
#include "RecorderSink.h"
#include "RecorderVideoEncoder.h"
#include "RecorderVideoProducer.h"

#include "HAL/IConsoleManager.h"

#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "Layout/SlateRect.h"
#include "Rendering/SlateRenderer.h"
#include "Slate/SlateViewportProvider.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Slate/SceneViewport.h"
#include "TextureResource.h"
#include "UnrealClient.h"

#include "RHICommandList.h"
#include "RHIResources.h"
#include "RHIUtilities.h"
#include "RHIStaticStates.h"
#include "RenderingThread.h"
#include "RendererInterface.h"
#include "ScreenRendering.h"
#include "CommonRenderResources.h"
#include "GlobalShader.h"
#include "PipelineStateCache.h"
#include "ShaderParameterUtils.h"

#include "Modules/ModuleManager.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "HAL/PlatformTime.h"

static TAutoConsoleVariable<int32> CVarPlayCheckRealtimeForceSoftwareEncode(
	TEXT("capture.RealtimeForceSoftwareEncode"),
	0,
	TEXT("Debug: 1 makes Realtime recordings skip the hardware encoder and encode in software, as on a machine without one.\n")
	TEXT("Read as each recording's encoder opens."),
	ECVF_Cheat);

FPlayCheckRealtimeFrameSchedule::FPlayCheckRealtimeFrameSchedule(const int32 RecordFps)
	: FrameInterval(1.0 / FMath::Max(1, RecordFps))
	, Frame(MakeShared<FFrame, ESPMode::ThreadSafe>())
{
	check(IsInGameThread());
	// Broadcast once an engine frame's time is set and before it ticks or draws.
	FrameBeganHandle = FCoreDelegates::OnSamplingInput.AddLambda([this]() { BeginFrame(FPlatformTime::Seconds()); });
}

FPlayCheckRealtimeFrameSchedule::~FPlayCheckRealtimeFrameSchedule()
{
	check(IsInGameThread());
	FCoreDelegates::OnSamplingInput.Remove(FrameBeganHandle);
}

void FPlayCheckRealtimeFrameSchedule::BeginFrame(const double FrameSeconds) const
{
	check(IsInGameThread());
	// Ahead of every draw of the frame.
	ENQUEUE_RENDER_COMMAND(PlayCheckRealtimeFrameBegan)(
		[Began = Frame, FrameSeconds](FRHICommandListImmediate& /*RHICmdList*/)
		{
			Began->Seconds = FrameSeconds;
		});
}

bool FPlayCheckRealtimeFrameSchedule::IsFrameDue_RenderThread(double& OutFrameSeconds) const
{
	check(IsInRenderingThread());
	FFrame& Asked = *Frame;
	if (Asked.Seconds < 0.0)
	{
		return false;
	}
	if (Asked.LastDueSeconds < 0.0 || Asked.Seconds - Asked.LastDueSeconds >= FrameInterval * 0.98)
	{
		Asked.LastDueSeconds = Asked.Seconds;
	}
	// A filmed frame keeps its answer however often it is asked about.
	if (Asked.Seconds != Asked.LastDueSeconds)
	{
		return false;
	}
	OutFrameSeconds = Asked.Seconds;
	return true;
}

FPlayCheckRealtimeRecorder::FPlayCheckRealtimeRecorder() = default;

FPlayCheckRealtimeRecorder::~FPlayCheckRealtimeRecorder()
{
	if (bRecording)
	{
		Stop();
	}
}

bool FPlayCheckRealtimeRecorder::Start(const UGameViewportClient* const GameViewport,
	const FString& OutputDirectory, const FString& Tag, const FPlayCheckRealtimeRecordOptions& InOptions)
{
	check(IsInGameThread());
	check(!bRecording);

	OutputDir = OutputDirectory;
	ActiveTag = Tag;
	Options = InOptions;
	// A paced frame is filmed or listed lost, never discarded as too early.
	check(!Options.bPaced || (Options.WarmupFrames == 0 && Options.FirstFrameCounter == 0));
	check(Options.bPaced || Options.FrameSchedule.IsValid());
	WarmupRemaining = FMath::Max(0, Options.WarmupFrames);
	Mp4AbsolutePath = FPaths::ConvertRelativePathToFull(OutputDir / FString::Printf(TEXT("%s.mp4"), *Tag));
	FPlayCheckReadbackRingConfig RingConfig;
	RingConfig.Name = TEXT("PlayCheckRealtimeReadback");
	Ring = FPlayCheckReadbackRing::Create(RingConfig);

	if (GameViewport == nullptr)
	{
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder::Start: the filmed world has no GameViewport -- realtime capture unavailable");
		return false;
	}
	// Kept whichever source is filmed: a viewport whose window is minimized or hidden does not render either.
	TargetWindowWeak = GameViewport->GetWindow();

	if (Options.bFilmRenderTarget)
	{
		FViewport* const Viewport = GameViewport->Viewport;
		if (Viewport == nullptr)
		{
			UE_LOGF(LogPlayCheck, Warning,
				"FPlayCheckRealtimeRecorder::Start: GameViewport has no viewport to record -- realtime capture unavailable");
			return false;
		}
		TargetViewport = Viewport;
		TargetViewportClient = GameViewport;
		const FIntPoint ViewportSize = Viewport->GetSizeXY();
		NotedRegionSize = FIntPoint(ViewportSize.X & ~1, ViewportSize.Y & ~1);
		// At the viewport's render size, which the composite is made at; deferred until OnViewportRendered if 0x0 at Start.
		if (NotedRegionSize.X >= 2 && NotedRegionSize.Y >= 2)
		{
			OpenRecorderSession(NotedRegionSize);
		}
		bRecording = true;
		// Broadcast on the game thread, so bound and removed here.
		ViewportRenderedHandle = UGameViewportClient::OnViewportRendered().AddRaw(this, &FPlayCheckRealtimeRecorder::OnViewportRendered);
		UE_LOGF(LogPlayCheck, Log,
			"FPlayCheckRealtimeRecorder::Start: tag=%ls recording the render target of viewport=%p (%dx%d) fps=%d bitrate=%dkbps warmup=%d first_frame=%llu (now %llu) mp4=%ls",
			*ActiveTag, Viewport, ViewportSize.X, ViewportSize.Y, Options.RecordFps, Options.BitrateKbps,
			Options.WarmupFrames, Options.FirstFrameCounter, GFrameCounter, *Mp4AbsolutePath);
		return true;
	}

	const TSharedPtr<SWindow> Window = GameViewport->GetWindow();
	if (!Window.IsValid())
	{
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder::Start: GameViewport has no window -- realtime capture unavailable");
		return false;
	}
	TargetWindow = Window.Get();

	// Under PIE in a level editor viewport the window is the whole editor, so only the viewport's own
	// region of its backbuffer is the game.
	TargetViewportWidget = GameViewport->GetGameViewportWidget();
	if (!TargetViewportWidget.IsValid())
	{
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder::Start: GameViewport has no viewport widget -- realtime capture unavailable");
		return false;
	}

	if (!FSlateApplication::IsInitialized())
	{
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder::Start: Slate not initialized -- realtime capture unavailable");
		return false;
	}

	PublishViewportRect();

	WindowBeingDestroyedHandle = FSlateApplication::Get().OnWindowBeingDestroyed().AddRaw(
		this, &FPlayCheckRealtimeRecorder::OnWindowBeingDestroyed);

	FSlateRenderer* const Renderer = FSlateApplication::Get().GetRenderer();
	check(Renderer);
	// Added on the render thread, where the delegate is broadcast, for the same reason Stop removes it there.
	bRecording = true;
	ENQUEUE_RENDER_COMMAND(PlayCheckRecorderAddHook)(
		[this, Renderer](FRHICommandListImmediate& /*RHICmdList*/)
		{
			BackBufferDelegateHandle = Renderer->OnBackBufferReadyToPresent().AddRaw(this, &FPlayCheckRealtimeRecorder::OnBackBufferReady);
		});
	UE_LOGF(LogPlayCheck, Log,
		"FPlayCheckRealtimeRecorder::Start: tag=%ls recording window=%p (%ls, %dx%d) viewport_rect=%ls fps=%d bitrate=%dkbps first_frame=%llu (now %llu) mp4=%ls",
		*ActiveTag, TargetWindow.load(), *Window->GetTitle().ToString(), FMath::RoundToInt(Window->GetSizeInScreen().X),
		FMath::RoundToInt(Window->GetSizeInScreen().Y), *ViewportRectInWindow.ToString(), Options.RecordFps,
		Options.BitrateKbps, Options.FirstFrameCounter, GFrameCounter, *Mp4AbsolutePath);
	return true;
}

void FPlayCheckRealtimeRecorder::OnWindowBeingDestroyed(const SWindow& Window)
{
	check(IsInGameThread());
	if (&Window == TargetWindow.load())
	{
		TargetWindow = nullptr;
		bTargetWindowDestroyed = true;
		UE_LOGF(LogPlayCheck, Log,
			"FPlayCheckRealtimeRecorder: tag=%ls the filmed window was destroyed -- no further frames are captured", *ActiveTag);
		if (Options.bPaced)
		{
			ExpirePacedPresentRequests(/*bAll=*/true, TEXT("its window was closed"));
		}
	}
}

void FPlayCheckRealtimeRecorder::PublishViewportRect()
{
	check(IsInGameThread());
	// Gone once its PIE session closes, before Stop runs: the last published rect stands, or the whole
	// backbuffer when the viewport was never painted.
	const TSharedPtr<SViewport> ViewportWidget = TargetViewportWidget.Pin();
	if (!ViewportWidget.IsValid())
	{
		if (!bRecorderOpenTried.load())
		{
			const TSharedPtr<SWindow> Window = TargetWindowWeak.Pin();
			if (!Window.IsValid())
			{
				return;
			}
			const FVector2f Size = Window->GetClientSizeInScreen();
			const FIntPoint WindowSize(FMath::RoundToInt(Size.X), FMath::RoundToInt(Size.Y));
			if (WindowSize.X < 2 || WindowSize.Y < 2)
			{
				return;
			}
			OpenRecorderSession(WindowSize);
		}
		FScopeLock Lock(&QueueCS);
		bViewportWidgetGone = true;
		return;
	}
	// Paint space is the window's own pixel space, which is the space its backbuffer is drawn in. The
	// size is rounded on its own, so a sub-pixel move of the panel cannot change it by a pixel and stop
	// the encode at the size gate.
	const FGeometry& Geometry = ViewportWidget->GetPaintSpaceGeometry();
	const FVector2f Position = Geometry.GetAbsolutePosition();
	const FVector2f Size = Geometry.GetAbsoluteSize();
	const FIntPoint Min(FMath::RoundToInt(Position.X), FMath::RoundToInt(Position.Y));
	const FIntRect Rect(Min, Min + FIntPoint(FMath::RoundToInt(Size.X), FMath::RoundToInt(Size.Y)));
	// A present can use the rect as soon as it is published. Open first, outside the lock.
	if (!bRecorderOpenTried.load() && Rect.Width() >= 2 && Rect.Height() >= 2)
	{
		OpenRecorderSession(Rect.Size());
	}
	FScopeLock Lock(&QueueCS);
	ViewportRectInWindow = Rect;
}

bool FPlayCheckRealtimeRecorder::ResolveCaptureRect_RenderThread(const FIntPoint& Extent, FIntRect& OutCaptureRect)
{
	check(IsInRenderingThread());
	FIntRect CaptureRect;
	bool bWidgetGone = false;
	{
		FScopeLock Lock(&QueueCS);
		CaptureRect = ViewportRectInWindow;
		bWidgetGone = bViewportWidgetGone;
	}
	const FIntRect WholeBackBuffer(FIntPoint::ZeroValue, Extent);
	CaptureRect.Clip(WholeBackBuffer);
	// Two pixels at least on each axis, for the even size H.264 4:2:0 needs. Until the viewport is
	// painted there is no rect yet, and the frame is skipped rather than film the whole window: the
	// encoder opens at the first rect it sees and could not take the real one afterwards.
	if (CaptureRect.Width() < 2 || CaptureRect.Height() < 2)
	{
		if (!bWidgetGone)
		{
			return false;
		}
		CaptureRect = WholeBackBuffer;
	}
	if (CaptureRect != LastCaptureRect)
	{
		UE_LOGF(LogPlayCheck, Log,
			"FPlayCheckRealtimeRecorder: capturing backbuffer region %ls (%dx%d) of %dx%d",
			*CaptureRect.ToString(), CaptureRect.Width(), CaptureRect.Height(), Extent.X, Extent.Y);
		LastCaptureRect = CaptureRect;
	}
	OutCaptureRect = CaptureRect;
	return true;
}

void FPlayCheckRealtimeRecorder::OnBackBufferReady(SWindow& SlateWindow, ISlateViewportProvider& ViewportProvider)
{
	check(IsInRenderingThread());
	if (!bRecording || &SlateWindow != TargetWindow.load())
	{
		return;
	}

	FRHITexture* BackBuffer = ViewportProvider.GetBackBufferResource();
	if (BackBuffer == nullptr)
	{
		return;
	}
	++TargetDrawCount;

	const double Now = FPlatformTime::Seconds();
	Ring->Poll_RenderThread();
	EncodeAndDrain_RenderThread(BackBuffer, Now);
}

bool FPlayCheckRealtimeRecorder::ReserveFedFrame_RenderThread(const double NowSeconds, FPlayCheckReadbackTag& OutTag)
{
	check(IsInRenderingThread());
	// Never waits: a full ring drops the frame, as the hardware encoder drops at its frames-in-flight cap.
	if (Ring->TryReserve() != FPlayCheckReadbackRing::EReserveResult::Reserved)
	{
		++RingDroppedSoftwareFrameCount;
		return false;
	}
	OutTag.Cookie = static_cast<int64>(GFrameCounterRenderThread);
	OutTag.Seconds = NowSeconds;
	OutTag.TimeHns = static_cast<int64>((NowSeconds - StartSeconds) * 1.0e7);
	return true;
}

bool FPlayCheckRealtimeRecorder::IsKeyframeDue(const int32 FramesEncodedBefore, const double NowSeconds, const double PreviousKeyframeSeconds,
	const double FrameInterval)
{
	// By wall clock, so a slow editor's fragments (what a crash loses) stay about a second long. Half a frame early, so
	// on-time frames keep a keyframe every RecordFps frames.
	return FramesEncodedBefore == 0 || NowSeconds - PreviousKeyframeSeconds >= KeyframeIntervalSeconds - 0.5 * FrameInterval;
}

void FPlayCheckRealtimeRecorder::EncodeAndDrain_RenderThread(FRHITexture* BackBuffer, double NowSeconds)
{
	// Paced: this present is a frame only when it shows the engine frame the oldest request asked for. A request for an
	// earlier engine frame was never presented: Slate skipped that frame's present.
	FPacedRequest PacedRequest;
	bool bPacedFrame = false;
	if (Options.bPaced)
	{
		TArray<FPacedRequest> Skipped;
		{
			FScopeLock Lock(&QueueCS);
			int32 SkippedCount = 0;
			while (SkippedCount < PacedPresentRequests.Num() && PacedPresentRequests[SkippedCount].Frame.EngineFrame < GFrameCounterRenderThread)
			{
				Skipped.Add(MoveTemp(PacedPresentRequests[SkippedCount]));
				++SkippedCount;
			}
			PacedPresentRequests.RemoveAt(0, SkippedCount);
			if (!PacedPresentRequests.IsEmpty() && PacedPresentRequests[0].Frame.EngineFrame == GFrameCounterRenderThread)
			{
				PacedRequest = MoveTemp(PacedPresentRequests[0]);
				PacedPresentRequests.RemoveAt(0);
				bPacedFrame = true;
			}
		}
		for (const FPacedRequest& SkippedRequest : Skipped)
		{
			LosePacedFrame(SkippedRequest, TEXT("not_presented"),
				FString::Printf(TEXT("its window presented engine frame %llu without having presented %llu"), GFrameCounterRenderThread, SkippedRequest.Frame.EngineFrame));
		}
	}

	const FIntPoint Extent = BackBuffer->GetDesc().Extent;
	const EPixelFormat Format = BackBuffer->GetDesc().Format;
	FIntRect CaptureRect;
	if (!ResolveCaptureRect_RenderThread(Extent, CaptureRect))
	{
		++RectUnresolvedSkipCount;
		if (bPacedFrame)
		{
			LosePacedFrame(PacedRequest, TEXT("readback_empty"), TEXT("the viewport widget had no painted rect in its window"));
		}
		return;
	}
	const FIntPoint CaptureSize = CaptureRect.Size();

	// Take up the session at the capture rect on the first present after the game thread opened it, resolved against the
	// true backbuffer; a frame of another size than the session's is scaled to it by the recorder.
	if (!bEncoderOpenAttempted && bRecorderOpenTried.load())
	{
		bEncoderOpenAttempted = true;

		OpenedExtentX = CaptureSize.X;
		OpenedExtentY = CaptureSize.Y;
		// H.264 4:2:0 requires even width/height; floor each axis to even (loses at most 1px).
		const FIntPoint EvenSize(CaptureSize.X & ~1, CaptureSize.Y & ~1);
		if (OpenEncoder_RenderThread(EvenSize, FString::Printf(TEXT("src_fmt=%s, region %s of a %dx%d backbuffer"),
			GPixelFormats[Format].Name, *CaptureRect.ToString(), Extent.X, Extent.Y)))
		{
			// NVENC rejects the sRGB-typed backbuffer; allocate a non-sRGB B8G8R8A8_UNORM
			// intermediate to copy into each frame.
			// Shared = committed shared D3D12 resource so NVENC can register it as an input frame.
			const FRHITextureCreateDesc EncodeDesc =
				FRHITextureCreateDesc::Create2D(TEXT("PlayCheckEncodeTarget"), EncodeWidth, EncodeHeight, PF_B8G8R8A8)
				.SetFlags(ETextureCreateFlags::Shared | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::RenderTargetable)
				.SetInitialState(ERHIAccess::SRVMask);
			EncodeTexture = FRHICommandListExecutor::GetImmediateCommandList().CreateTexture(EncodeDesc);
		}
	}
	// Paced: a present that is no frame only opens the encoder, above.
	if (Options.bPaced && !bPacedFrame)
	{
		return;
	}

	// A present of an engine frame before FirstFrameCounter was drawn before the input display the capture showed as it
	// began, so the clip, like a warm-up, starts on the first present that has it.
	if (GFrameCounterRenderThread < Options.FirstFrameCounter)
	{
		++BeforeFirstFrameSkippedCount;
		return;
	}

	// Warm-up: discard the first WarmupRemaining presented frames (the encoder is already opened
	// above so it is ready), letting TSR/Lumen temporal history converge. We return BEFORE setting
	// StartSeconds so the first kept frame anchors the timeline at t=0.
	if (WarmupRemaining > 0)
	{
		--WarmupRemaining;
		++WarmupSkipCount;
		return;
	}
	// Realtime: the run's schedule chooses and times the frames, the same for every client. A second draw of an engine
	// frame would repeat its time in the mp4.
	if (!Options.bPaced && !(Options.FrameSchedule->IsFrameDue_RenderThread(NowSeconds) && NowSeconds > LastEncodeSeconds))
	{
		return;
	}

	// Only encode when the capture rect matches the size NVENC was opened against.
	const bool bCanEncode = bEncoderOpen && CaptureSize.X == OpenedExtentX && CaptureSize.Y == OpenedExtentY;
	const bool bSoftwareFrame = bSoftwareEncode && CaptureSize.X == OpenedExtentX && CaptureSize.Y == OpenedExtentY;

	if (!bStartSecondsSet)
	{
		StartSeconds = NowSeconds;
		bStartSecondsSet = true;
	}

	// Set by each copy that takes the backbuffer out of Present.
	bool bBackBufferMoved = false;
	if (Options.bPaced)
	{
		if (CaptureSize.X != OpenedExtentX || CaptureSize.Y != OpenedExtentY)
		{
			bEncodeSkippedSinceLastFrame = true;
			++SizeSkippedFrameCount;
			LosePacedFrame(PacedRequest, TEXT("size_changed"),
				FString::Printf(TEXT("the capture region is %dx%d, not the %dx%d the encoder opened at"), CaptureSize.X, CaptureSize.Y, OpenedExtentX, OpenedExtentY));
			return;
		}
		if (bEncoderOpen && EncodeTexture.IsValid())
		{
			CopyToEncodeTexture_RenderThread(BackBuffer, CaptureRect.Min);
		}
		FilmPacedFrame_RenderThread(EncodeTexture, BackBuffer,
			bSoftwareEncode ? FIntRect(CaptureRect.Min, CaptureRect.Min + FIntPoint(CaptureSize.X & ~1, CaptureSize.Y & ~1)) : CaptureRect, PacedRequest, NowSeconds);
		// In Present again, whichever copy moved it.
		FRHICommandListExecutor::GetImmediateCommandList().Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::Unknown, ERHIAccess::Present));
		return;
	}
	if (bCanEncode && EncodeTexture.IsValid())
	{
		++EncodedFrameCount;
		bEncodeSkippedSinceLastFrame = false;

		// Copy/convert the backbuffer into the B8G8R8A8_UNORM intermediate, then encode that.
		CopyToEncodeTexture_RenderThread(BackBuffer, CaptureRect.Min);
		bBackBufferMoved = true;
		if (FirstEncodedFrameWallClock < 0.0)
		{
			FirstEncodedFrameWallClock = NowSeconds;
		}

		// The recorder copies the frame now and stamps it with this time; its frame record carries the engine frame and the
		// wall clock. It places keyframes where its fragments start.
		if (PushToRecorder_RenderThread(EncodeTexture.GetReference(), FIntRect(0, 0, EncodeWidth, EncodeHeight), NowSeconds, GFrameCounterRenderThread, NowSeconds - StartSeconds)
			!= UE::RealtimeRecorder::EPushFrameResult::Accepted)
		{
			++EncoderDroppedFrameCount;
		}
	}
	else if (bSoftwareFrame)
	{
		++EncodedFrameCount;
		bEncodeSkippedSinceLastFrame = false;
		if (FirstEncodedFrameWallClock < 0.0)
		{
			FirstEncodedFrameWallClock = NowSeconds;
		}
	}
	else if (bEncoderOpen || bSoftwareEncode)
	{
		if (!bEncodeSkippedSinceLastFrame)
		{
			UE_LOGF(LogPlayCheck, Warning,
				"FPlayCheckRealtimeRecorder: the capture region is %dx%d, not the %dx%d the encoder opened at -- the mp4 gets no frames until it returns to that size (tag %ls)",
				CaptureSize.X, CaptureSize.Y, OpenedExtentX, OpenedExtentY, *ActiveTag);
		}
		bEncodeSkippedSinceLastFrame = true;
		++SizeSkippedFrameCount;
	}

	// Each software frame is read back through the ring, at the even size the encoder takes.
	FPlayCheckReadbackTag Tag;
	if (bSoftwareFrame && ReserveFedFrame_RenderThread(NowSeconds, Tag))
	{
		const FIntRect ReadRegion = bSoftwareEncode ? FIntRect(CaptureRect.Min, CaptureRect.Min + FIntPoint(CaptureSize.X & ~1, CaptureSize.Y & ~1)) : CaptureRect;
		FRHICommandListImmediate& RHICmdList = FRHICommandListExecutor::GetImmediateCommandList();
		// The ring transitions only its staging texture. The backbuffer is in SRVMask after an encode copy, or in Present when
		// the encode was skipped; copying from either is a state violation on D3D12 and Vulkan.
		RHICmdList.Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::Unknown, ERHIAccess::CopySrc));
		Ring->EnqueueCopy_RenderThread(RHICmdList, BackBuffer, ReadRegion, MoveTemp(Tag));
		bBackBufferMoved = true;
	}

	// Handed back in Present, whichever copy moved it, rather than left to Slate: its fixup after this
	// hook transitions its own output texture, which under stereo or several native layers is not the
	// backbuffer this hook was given.
	if (bBackBufferMoved)
	{
		FRHICommandListExecutor::GetImmediateCommandList().Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::Unknown, ERHIAccess::Present));
	}

	++FedFrameCount;
	PublishedFedFrameCount.store(FedFrameCount, std::memory_order_relaxed);
	LastEncodeSeconds = NowSeconds;
}

bool FPlayCheckRealtimeRecorder::OpenEncoder_RenderThread(const FIntPoint& Size, const FString& SourceDescription)
{
	check(IsInRenderingThread());
	// The session was opened on the game thread, which the encoder's open needs; the recorder copies each frame on the
	// render thread and encodes it on its own thread once the copy's fence has signalled, so nothing is encoded here.
	const bool bForceSoftware = bRecorderForceSoftware;
	bEncoderOpen = !bForceSoftware && RecorderSession.IsValid();
	if (bEncoderOpen)
	{
		EncodeWidth = Size.X;
		EncodeHeight = Size.Y;
		UE_LOGF(LogPlayCheck, Log,
			"FPlayCheckRealtimeRecorder: Realtime Recorder session taken up (frames %dx%d, encoded at %dx%d @ %d fps, %d kbps, %ls)",
			EncodeWidth, EncodeHeight, RecorderEncodeSize.X, RecorderEncodeSize.Y, Options.RecordFps, Options.BitrateKbps, *SourceDescription);
	}
	else if (ShouldEncodeInSoftware(bForceSoftware, bRecorderNoHardwareEncoder))
	{
		// A refused session still fails a run, so clients never mix encoders silently.
		UseSoftwareEncoder_RenderThread(Size, bForceSoftware ? TEXT("capture.RealtimeForceSoftwareEncode") : *RecorderOpenError, SourceDescription);
	}
	else
	{
		// Only the recorder's Unavailable is an encoder that refused (a busy or exhausted session); any other failure, such as an
		// output folder it could not create, fails the mp4 with its own reason.
		bEncoderOpenFailed = RecorderOpenError.StartsWith(TEXT("[Unavailable]"));
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder: the Realtime Recorder session did not open (%ls) -- mp4 skipped (tag %ls)", *RecorderOpenError, *ActiveTag);
	}
	PublishedEncoderKind.store(bEncoderOpen ? 1 : bSoftwareEncode ? 2 : 3, std::memory_order_relaxed);
	return bEncoderOpen;
}

void FPlayCheckRealtimeRecorder::OpenRecorderSession(const FIntPoint& Size)
{
	check(IsInGameThread());
	if (bRecorderOpenTried.load())
	{
		return;
	}
	// The software encoder writes the same mp4, so a forced software run opens no session.
	bRecorderForceSoftware = CVarPlayCheckRealtimeForceSoftwareEncode.GetValueOnGameThread() != 0;
	if (!bRecorderForceSoftware)
	{
		URealtimeRecorderSubsystem* const Recorder = GEngine ? GEngine->GetEngineSubsystem<URealtimeRecorderSubsystem>() : nullptr;
		if (Recorder == nullptr)
		{
			RecorderOpenError = TEXT("the Realtime Recorder subsystem is not running");
		}
		else
		{
			UE::RealtimeRecorder::FRecordingSettings Settings;
			// Provided timestamps preserve rates above 120 fps. The nominal rate is capped by the recorder
			// and supplies the duration when only one frame is written.
			Settings.FrameRate = FMath::Clamp(Options.RecordFps, 1, 120);
			Settings.VideoBitrateKbps = FMath::Clamp(Options.BitrateKbps, 500, 200000);
			Settings.VideoCodec = UE::RealtimeRecorder::EVideoCodec::H264;
			// Every frame pushed is one this recorder chose (its schedule, warm-up and first-frame cutoff) and timed.
			Settings.TimingMode = UE::RealtimeRecorder::ETimingMode::Provided;
			// Paced runs wait for the previous copy and for room in the encode queue instead of dropping frames.
			Settings.PushWaitTimeoutSeconds = Options.bPaced ? MaxSecondsWaitingForEncoder : 0.0;
			Settings.EncodeSize = FIntPoint(Size.X & ~1, Size.Y & ~1);
			RecorderFeed = MakeShared<UE::RealtimeRecorder::FPushVideoProducer, ESPMode::ThreadSafe>(Settings.EncodeSize, FString::Printf(TEXT("PlayCheck %s"), *ActiveTag));
			TArray<TSharedRef<UE::RealtimeRecorder::ISink, ESPMode::ThreadSafe>> Sinks;
			// Fragments start on keyframes, so this keeps PlayCheck's keyframe cadence and crash-loss window of about a second of
			// mp4 time.
			UE::RealtimeRecorder::FMp4SinkOptions Mp4Options;
			Mp4Options.FragmentSeconds = KeyframeIntervalSeconds;
			Sinks.Add(UE::RealtimeRecorder::MakeMp4Sink(Mp4AbsolutePath, Mp4Options));
			FString Error;
			const FRealtimeRecordingHandle Handle = Recorder->StartRecording(RecorderFeed.ToSharedRef(), nullptr, MoveTemp(Sinks), Settings, Error);
			RecorderSession = Recorder->FindRecording(Handle);
			if (RecorderSession.IsValid())
			{
				RecorderEncodeSize = Settings.EncodeSize;
			}
			else
			{
				RecorderFeed.Reset();
				RecorderOpenError = Error;
				bRecorderNoHardwareEncoder = !UE::RealtimeRecorder::HasHardwareH264Encoder();
				UE_LOGF(LogPlayCheck, Warning, "FPlayCheckRealtimeRecorder: the Realtime Recorder session did not open at %dx%d: %ls (tag %ls)",
					Settings.EncodeSize.X, Settings.EncodeSize.Y, *Error, *ActiveTag);
			}
		}
	}
	bRecorderOpenTried.store(true);
}

UE::RealtimeRecorder::EPushFrameResult FPlayCheckRealtimeRecorder::PushToRecorder_RenderThread(FRHITexture* const Source, const FIntRect& Region, const double NowSeconds,
	const uint64 EngineFrame, const double SampleSeconds, double* const OutWaitedSeconds)
{
	check(IsInRenderingThread());
	if (OutWaitedSeconds != nullptr)
	{
		*OutWaitedSeconds = 0.0;
	}
	if (!RecorderFeed.IsValid() || Source == nullptr)
	{
		return UE::RealtimeRecorder::EPushFrameResult::NotAccepting;
	}
	UE::RealtimeRecorder::FFrameTiming Timing;
	Timing.CaptureSeconds = NowSeconds;
	Timing.EngineFrame = EngineFrame;
	Timing.SampleSeconds = SampleSeconds;
	return RecorderFeed->Push_RenderThread(Source, Region, Timing, OutWaitedSeconds);
}

void FPlayCheckRealtimeRecorder::UseSoftwareEncoder_RenderThread(const FIntPoint& Size, const TCHAR* const Why, const FString& SourceDescription)
{
	check(IsInRenderingThread());
	if (Size.X < FPlayCheckSoftwareVideoSink::MinFrameSide || Size.Y < FPlayCheckSoftwareVideoSink::MinFrameSide)
	{
		bSoftwareEncode = false;
		EncodeWidth = 0;
		EncodeHeight = 0;
		SoftwareRefusedError = FString::Printf(TEXT("no hardware H.264 encoder (%s), and the software one takes frames of at least %dx%d, not the %dx%d capture region"),
			Why, FPlayCheckSoftwareVideoSink::MinFrameSide, FPlayCheckSoftwareVideoSink::MinFrameSide, Size.X, Size.Y);
		UE_LOGF(LogPlayCheck, Warning, "FPlayCheckRealtimeRecorder: %ls -- mp4 skipped (%ls, tag %ls)",
			*SoftwareRefusedError, *SourceDescription, *ActiveTag);
		return;
	}
	bSoftwareEncode = true;
	SoftwareRefusedError.Reset();
	EncodeWidth = Size.X;
	EncodeHeight = Size.Y;
	UE_LOGF(LogPlayCheck, Warning,
		"FPlayCheckRealtimeRecorder: no hardware H.264 encoder (%ls) -- encoding the mp4 in software at %dx%d @ %d fps from asynchronous readbacks; frames it cannot keep up with are %ls (%ls, tag %ls)",
		Why, EncodeWidth, EncodeHeight, Options.RecordFps, Options.bPaced ? TEXT("waited for, and listed missing when a wait runs out") : TEXT("dropped and counted"),
		*SourceDescription, *ActiveTag);
}

void FPlayCheckRealtimeRecorder::OnViewportRendered(FViewport* const RenderedViewport)
{
	check(IsInGameThread());
	// Fires for every viewport FViewport::Draw renders. The address alone is not the identity -- a viewport destroyed
	// mid-run can leave its address to another one -- so the viewport must also still belong to the filmed client.
	const UGameViewportClient* const ViewportClient = TargetViewportClient.Get();
	if (RenderedViewport != TargetViewport || ViewportClient == nullptr || RenderedViewport->GetClient() != ViewportClient)
	{
		return;
	}
	const FIntPoint ViewportSize = RenderedViewport->GetSizeXY();
	const FIntPoint RegionSize(ViewportSize.X & ~1, ViewportSize.Y & ~1);
	NotedRegionSize = RegionSize;
	if (!bRecorderOpenTried.load() && RegionSize.X >= 2 && RegionSize.Y >= 2)
	{
		OpenRecorderSession(RegionSize);
	}
	// Paced: the caller films its frames itself (FilmViewportFrame); a draw before the encoder's open was tried only opens
	// it, so its session is warm when the first frame comes.
	if (Options.bPaced && PublishedEncoderKind.load(std::memory_order_relaxed) != 0)
	{
		return;
	}
	TargetDrawCount += Options.bPaced ? 0 : 1;
	// After this frame's scene and canvas commands and before its EnqueueEndRenderFrame and Slate's window draw. The
	// viewport outlives the command: destroying it flushes rendering commands first.
	ENQUEUE_RENDER_COMMAND(PlayCheckRecorderCaptureViewport)(
		[this, RenderedViewport, RegionSize](FRHICommandListImmediate& /*RHICmdList*/)
		{
			CaptureViewport_RenderThread(*RenderedViewport, RegionSize);
		});
}

void FPlayCheckRealtimeRecorder::FilmViewportFrame(FViewport& Viewport, FPlayCheckPacedFrame Frame)
{
	check(IsInGameThread());
	check(Options.bPaced && Options.bFilmRenderTarget && bRecording && !bPacedTestFeed);
	const FIntPoint ViewportSize = Viewport.GetSizeXY();
	const FIntPoint RegionSize(ViewportSize.X & ~1, ViewportSize.Y & ~1);
	NotedRegionSize = RegionSize;
	if (!bRecorderOpenTried.load() && RegionSize.X >= 2 && RegionSize.Y >= 2)
	{
		OpenRecorderSession(RegionSize);
	}
	++TargetDrawCount;
	// Behind this draw's scene and canvas commands, as OnViewportRendered's; Stop flushes before the recorder goes.
	ENQUEUE_RENDER_COMMAND(PlayCheckRecorderFilmViewportFrame)(
		[this, FilmedViewport = &Viewport, RegionSize, Request = MakePacedRequest(MoveTemp(Frame))](FRHICommandListImmediate& /*RHICmdList*/)
		{
			CaptureViewport_RenderThread(*FilmedViewport, RegionSize, &Request);
		});
}

void FPlayCheckRealtimeRecorder::FilmPresentedFrame(FPlayCheckPacedFrame Frame)
{
	check(IsInGameThread());
	check(Options.bPaced && !Options.bFilmRenderTarget && bRecording && !bPacedTestFeed);
	FPacedRequest Request = MakePacedRequest(MoveTemp(Frame));
	if (TargetWindow.load() == nullptr)
	{
		LosePacedFrame(Request, TEXT("not_presented"), TEXT("its window was closed"));
		return;
	}
	if (!bRecorderOpenTried.load())
	{
		PublishViewportRect();
	}
	FScopeLock Lock(&QueueCS);
	PacedPresentRequests.Add(MoveTemp(Request));
}

FPlayCheckRealtimeRecorder::FPacedRequest FPlayCheckRealtimeRecorder::MakePacedRequest(FPlayCheckPacedFrame&& Frame)
{
	check(IsInGameThread());
	++PacedOutstandingCount;
	FPacedRequest Request;
	Request.RequestSeconds = FPlatformTime::Seconds();
	// Until the encoder's open has been tried the frame may turn out to be the software encoder's; a slot it does not
	// need is handed back on the render thread.
	if (PublishedEncoderKind.load(std::memory_order_relaxed) != 1)
	{
		double WaitedSeconds = 0.0;
		Request.bRingReserved = Ring->ReserveOrWait(MaxSecondsWaitingForReadbackSlot, WaitedSeconds) == FPlayCheckReadbackRing::EReserveResult::Reserved;
	}
	Request.Frame = MoveTemp(Frame);
	return Request;
}

void FPlayCheckRealtimeRecorder::SettlePacedFrame(const FString& Key, const bool bFilmed, const TCHAR* const Reason, const FString& Detail)
{
	FScopeLock Lock(&QueueCS);
	FPlayCheckPacedOutcome& Outcome = PacedOutcomes.AddDefaulted_GetRef();
	Outcome.Key = Key;
	Outcome.bFilmed = bFilmed;
	Outcome.LostReason = Reason;
	Outcome.LostDetail = Detail;
}

void FPlayCheckRealtimeRecorder::LosePacedFrame(const FPacedRequest& Request, const TCHAR* const Reason, const FString& Detail)
{
	if (Request.bRingReserved)
	{
		Ring->CancelReservation();
	}
	SettlePacedFrame(Request.Frame.Key, /*bFilmed=*/false, Reason, Detail);
}

void FPlayCheckRealtimeRecorder::TakePacedOutcomes(TArray<FPlayCheckPacedOutcome>& OutOutcomes)
{
	check(IsInGameThread());
	FScopeLock Lock(&QueueCS);
	PacedOutstandingCount -= PacedOutcomes.Num();
	OutOutcomes.Append(MoveTemp(PacedOutcomes));
	PacedOutcomes.Reset();
}

int32 FPlayCheckRealtimeRecorder::GetOutstandingPacedCount() const
{
	check(IsInGameThread());
	return PacedOutstandingCount;
}

void FPlayCheckRealtimeRecorder::ExpirePacedPresentRequests(const bool bAll, const TCHAR* const Why)
{
	check(IsInGameThread());
	TArray<FPacedRequest> Expired;
	{
		FScopeLock Lock(&QueueCS);
		const double Now = FPlatformTime::Seconds();
		// Oldest first, so the stale ones lead.
		int32 ExpiredCount = 0;
		while (ExpiredCount < PacedPresentRequests.Num()
			&& (bAll || (GFrameCounter - PacedPresentRequests[ExpiredCount].Frame.EngineFrame > PresentStallFrames
				&& Now - PacedPresentRequests[ExpiredCount].RequestSeconds > PresentStallSeconds)))
		{
			Expired.Add(MoveTemp(PacedPresentRequests[ExpiredCount]));
			++ExpiredCount;
		}
		PacedPresentRequests.RemoveAt(0, ExpiredCount);
	}
	for (const FPacedRequest& Request : Expired)
	{
		LosePacedFrame(Request, TEXT("not_presented"), Why);
	}
}

FPlayCheckReadbackTag FPlayCheckRealtimeRecorder::MakePacedTag(const FPacedRequest& Request, const double NowSeconds) const
{
	FPlayCheckReadbackTag Tag;
	Tag.Key = Request.Frame.Key;
	Tag.Cookie = static_cast<int64>(Request.Frame.EngineFrame);
	Tag.Seconds = NowSeconds;
	Tag.TimeHns = Request.Frame.TimeHns;
	return Tag;
}

void FPlayCheckRealtimeRecorder::FilmPacedFrame_RenderThread(const FTextureRHIRef& EncodeSource, FRHITexture* const ReadSource, const FIntRect& ReadRegion,
	const FPacedRequest& Request, const double NowSeconds)
{
	check(IsInRenderingThread());
	++FedFrameCount;
	PublishedFedFrameCount.store(FedFrameCount, std::memory_order_relaxed);
	bEncodeSkippedSinceLastFrame = false;
	if (bEncoderOpen)
	{
		++EncodedFrameCount;
		// The recorder copies the frame now, at the caller's exact time, waiting up to MaxSecondsWaitingForEncoder when
		// busy; Stop reconciles the frames listed filmed with the ones the mp4 holds.
		const double EncodeTimestampSeconds = static_cast<double>(Request.Frame.TimeHns) / 1.0e7;
		double WaitedSeconds = 0.0;
		const UE::RealtimeRecorder::EPushFrameResult PushResult = PushToRecorder_RenderThread(
			EncodeSource.GetReference(),
			FIntRect(FIntPoint::ZeroValue, EncodeSource.IsValid() ? EncodeSource->GetDesc().Extent : FIntPoint::ZeroValue),
			NowSeconds, Request.Frame.EngineFrame, EncodeTimestampSeconds, &WaitedSeconds);
		if (WaitedSeconds > 0.0)
		{
			++PacedStats.EncoderWaits;
			PacedStats.EncoderWaitSecondsMax = FMath::Max(PacedStats.EncoderWaitSecondsMax, WaitedSeconds);
		}
		if (PushResult != UE::RealtimeRecorder::EPushFrameResult::Accepted)
		{
			++EncoderDroppedFrameCount;
			++PacedPushFailureCount;
			bPacedEncoderWaitRanOut = PushResult == UE::RealtimeRecorder::EPushFrameResult::WaitTimedOut;
			switch (PushResult)
			{
			case UE::RealtimeRecorder::EPushFrameResult::WaitTimedOut:
				LosePacedFrame(Request, TEXT("encoder_wait_timeout"),
					FString::Printf(TEXT("the Realtime Recorder was still busy after waiting %.0f ms (or since an earlier wait ran out)"), WaitedSeconds * 1000.0));
				break;
			case UE::RealtimeRecorder::EPushFrameResult::CaptureRefused:
				LosePacedFrame(Request, TEXT("encoder_dropped"), TEXT("the Realtime Recorder's capture buffer was busy"));
				break;
			case UE::RealtimeRecorder::EPushFrameResult::Skipped:
				LosePacedFrame(Request, TEXT("encoder_dropped"), TEXT("the Realtime Recorder skipped the frame (non-increasing timestamp or invalid region)"));
				break;
			default:
				LosePacedFrame(Request, TEXT("no_encoder"),
					RecorderOpenError.IsEmpty() ? FString(TEXT("no Realtime Recorder session is open, or the frame had no texture")) : RecorderOpenError);
				break;
			}
			return;
		}
		bPacedEncoderWaitRanOut = false;
		PacedPushedFrames.Emplace(Request.Frame.Key, Request.Frame.EngineFrame);
		SettlePacedFrame(Request.Frame.Key, /*bFilmed=*/true, TEXT(""), FString());
	}
	else if (!bSoftwareEncode || !Request.bRingReserved)
	{
		LosePacedFrame(Request, bSoftwareEncode ? TEXT("readback_slot") : TEXT("no_encoder"), bSoftwareEncode
			? FString(TEXT("every readback slot was still taken after the wait, and the software encoder reads its frames back"))
			: !SoftwareRefusedError.IsEmpty() ? SoftwareRefusedError : RecorderOpenError);
		return;
	}
	else
	{
		// Settled once its readback has reached the software encoder (HarvestReadbacks).
		++EncodedFrameCount;
	}
	if (FirstEncodedFrameWallClock < 0.0)
	{
		FirstEncodedFrameWallClock = NowSeconds;
	}
	if (Request.bRingReserved && bSoftwareEncode)
	{
		Ring->EnqueueCopyWithTransitions_RenderThread(FRHICommandListExecutor::GetImmediateCommandList(), ReadSource, ReadRegion,
			Options.bFilmRenderTarget ? ERHIAccess::SRVMask : ERHIAccess::Present, MakePacedTag(Request, NowSeconds));
	}
	else if (Request.bRingReserved)
	{
		Ring->CancelReservation();
	}
}

void FPlayCheckRealtimeRecorder::CaptureViewport_RenderThread(FViewport& Viewport, const FIntPoint& RegionSize, const FPacedRequest* const Request)
{
	check(IsInRenderingThread());
	if (!bRecording)
	{
		if (Request != nullptr)
		{
			LosePacedFrame(*Request, TEXT("not_drawn"), TEXT("the recording stopped before its draw was filmed"));
		}
		return;
	}
	// The null RHI has no shader to composite the frame with, and reads nothing back.
	if (GUsingNullRHI)
	{
		if (Request != nullptr)
		{
			LosePacedFrame(*Request, TEXT("readback_failed"), TEXT("the null RHI reads nothing back"));
		}
		return;
	}
	// The render-thread texture: the viewport's own target, or in -game the window's backbuffer, set for this frame by its
	// BeginRenderFrame and released by its EndRenderFrame.
	const FTextureRHIRef Source = Viewport.GetRenderTargetTexture();
	if (!Source.IsValid())
	{
		++RectUnresolvedSkipCount;
		if (Request != nullptr)
		{
			LosePacedFrame(*Request, TEXT("readback_empty"), TEXT("the viewport has no render target"));
		}
		return;
	}
	const double Now = FPlatformTime::Seconds();
	Ring->Poll_RenderThread();
	EncodeRenderTarget_RenderThread(Source.GetReference(), RegionSize, Now, Request);
}

void FPlayCheckRealtimeRecorder::EncodeRenderTarget_RenderThread(FRHITexture* const Source, const FIntPoint& RegionSize, double NowSeconds,
	const FPacedRequest* const Request)
{
	check(IsInRenderingThread());
	check(Options.bPaced || Request == nullptr);

	const FIntPoint Extent = Source->GetDesc().Extent;
	const FIntPoint Region(FMath::Min(RegionSize.X, Extent.X) & ~1, FMath::Min(RegionSize.Y, Extent.Y) & ~1);
	// A minimized -game window renders at no size.
	if (Region.X < 2 || Region.Y < 2)
	{
		++RectUnresolvedSkipCount;
		if (Request != nullptr)
		{
			LosePacedFrame(*Request, TEXT("readback_empty"), FString::Printf(TEXT("%dx%d render target"), Region.X, Region.Y));
		}
		return;
	}
	if (Region != LastCaptureRect.Size())
	{
		UE_LOGF(LogPlayCheck, Log, "FPlayCheckRealtimeRecorder: capturing the viewport's render target region %dx%d of %dx%d (%ls, tag %ls)",
			Region.X, Region.Y, Extent.X, Extent.Y, GPixelFormats[Source->GetFormat()].Name, *ActiveTag);
		LastCaptureRect = FIntRect(FIntPoint::ZeroValue, Region);
	}

	// The encoder opens at the first frame seen, as on the present path, so the session it warms up as it opens is ready
	// before the first kept frame rather than holding that frame and the ones after it up. The first kept frame reopens
	// it if the size settled differently.
	if (!bEncoderOpenAttempted && bRecorderOpenTried.load())
	{
		bEncoderOpenAttempted = true;
		OpenEncoder_RenderThread(Region, FString::Printf(TEXT("src_fmt=%s, the viewport's %dx%d render target"),
			GPixelFormats[Source->GetFormat()].Name, Extent.X, Extent.Y));
	}
	if (Options.bPaced && Request == nullptr)
	{
		return;
	}

	// As on the present path: frames drawn before the input display the capture showed, then the warm-up, are discarded.
	if (GFrameCounterRenderThread < Options.FirstFrameCounter)
	{
		++BeforeFirstFrameSkippedCount;
		return;
	}
	if (WarmupRemaining > 0)
	{
		--WarmupRemaining;
		++WarmupSkipCount;
		return;
	}
	// Realtime: the run's schedule chooses and times the frames, the same for every client. A second draw of an engine
	// frame would repeat its time in the mp4.
	if (!Options.bPaced && !(Options.FrameSchedule->IsFrameDue_RenderThread(NowSeconds) && NowSeconds > LastEncodeSeconds))
	{
		return;
	}

	// Made at the first kept frame, after the warm-up that lets an applied size settle, so it has the size the run films
	// at.
	if (!CompositeTexture.IsValid())
	{
		OpenedExtentX = Region.X;
		OpenedExtentY = Region.Y;
		const FRHITextureCreateDesc CompositeDesc =
			FRHITextureCreateDesc::Create2D(TEXT("PlayCheckCompositeTarget"), Region.X, Region.Y, PF_B8G8R8A8)
			.SetFlags(ETextureCreateFlags::Shared | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::RenderTargetable)
			.SetInitialState(ERHIAccess::SRVMask);
		CompositeTexture = FRHICommandListExecutor::GetImmediateCommandList().CreateTexture(CompositeDesc);
		PublishedCompositeWidth.store(Region.X, std::memory_order_relaxed);
		PublishedCompositeHeight.store(Region.Y, std::memory_order_relaxed);
		if (bEncoderOpen && (EncodeWidth != Region.X || EncodeHeight != Region.Y))
		{
			// No frame has reached the session yet; it opened on the game thread and cannot reopen here, so the recorder
			// scales the composite to the size it opened at.
			UE_LOGF(LogPlayCheck, Log, "FPlayCheckRealtimeRecorder: the render target settled at %dx%d after the session opened for %dx%d -- the recorder scales it to %dx%d (tag %ls)",
				Region.X, Region.Y, EncodeWidth, EncodeHeight, RecorderEncodeSize.X, RecorderEncodeSize.Y, *ActiveTag);
			EncodeWidth = Region.X;
			EncodeHeight = Region.Y;
		}
		if (bSoftwareEncode || !SoftwareRefusedError.IsEmpty())
		{
			// No hardware encoder appears in the meantime, and the software one opens at its first frame, so only the size
			// moves.
			if (EncodeWidth != Region.X || EncodeHeight != Region.Y)
			{
				UseSoftwareEncoder_RenderThread(Region, TEXT("as at the first attempt"), FString::Printf(TEXT("src_fmt=%s, the viewport's %dx%d render target"),
					GPixelFormats[Source->GetFormat()].Name, Extent.X, Extent.Y));
			}
		}
	}

	const FIntPoint CompositeSize(OpenedExtentX, OpenedExtentY);
	// Only without a fixed size (Resolution 0,0, or a resized -game window): the frame is scaled onto the composite rather
	// than lost.
	if (Region != CompositeSize && Region != LastScaledRegion)
	{
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder: the viewport now renders at %dx%d, not the %dx%d this recording opened at -- its frames are scaled to %dx%d (tag %ls)",
			Region.X, Region.Y, CompositeSize.X, CompositeSize.Y, CompositeSize.X, CompositeSize.Y, *ActiveTag);
		LastScaledRegion = Region;
	}

	if (!bStartSecondsSet)
	{
		StartSeconds = NowSeconds;
		bStartSecondsSet = true;
	}

	DrawComposite_RenderThread(Source, Region);

	if (Request != nullptr)
	{
		FilmPacedFrame_RenderThread(CompositeTexture, CompositeTexture.GetReference(), FIntRect(FIntPoint::ZeroValue, CompositeSize), *Request, NowSeconds);
		return;
	}

	if (bEncoderOpen)
	{
		++EncodedFrameCount;
		if (FirstEncodedFrameWallClock < 0.0)
		{
			FirstEncodedFrameWallClock = NowSeconds;
		}
		if (PushToRecorder_RenderThread(CompositeTexture.GetReference(), FIntRect(FIntPoint::ZeroValue, CompositeSize), NowSeconds, GFrameCounterRenderThread, NowSeconds - StartSeconds)
			!= UE::RealtimeRecorder::EPushFrameResult::Accepted)
		{
			++EncoderDroppedFrameCount;
		}
	}
	else if (bSoftwareEncode)
	{
		// The composite is always the size the software encoder opened at.
		++EncodedFrameCount;
		if (FirstEncodedFrameWallClock < 0.0)
		{
			FirstEncodedFrameWallClock = NowSeconds;
		}
	}

	// The encoder's own copy of the composite may have moved it, so the ring moves it to CopySrc and leaves it in SRVMask.
	FPlayCheckReadbackTag Tag;
	if (bSoftwareEncode && ReserveFedFrame_RenderThread(NowSeconds, Tag))
	{
		Ring->EnqueueCopyWithTransitions_RenderThread(FRHICommandListExecutor::GetImmediateCommandList(), CompositeTexture.GetReference(),
			FIntRect(FIntPoint::ZeroValue, CompositeSize), ERHIAccess::SRVMask, MoveTemp(Tag));
	}

	++FedFrameCount;
	PublishedFedFrameCount.store(FedFrameCount, std::memory_order_relaxed);
	LastEncodeSeconds = NowSeconds;
}

void FPlayCheckRealtimeRecorder::DrawComposite_RenderThread(FRHITexture* const Source, const FIntPoint& Region)
{
	check(IsInRenderingThread());
	FRHICommandListImmediate& RHICmdList = FRHICommandListExecutor::GetImmediateCommandList();
	FRHITexture* const Composite = CompositeTexture.GetReference();
	const FIntPoint CompositeSize = Composite->GetDesc().Extent;
	const bool bOneToOne = Region == CompositeSize;
	FRHITexture* const Deck = DeckTextureRenderThread.GetReference();

	// The same 8-bit format 1:1 is copied as it is (an sRGB-typed target keeps its bytes); anything else is drawn.
	const bool bCopySource = bOneToOne && Source->GetFormat() == PF_B8G8R8A8;
	if (bCopySource)
	{
		FRHICopyTextureInfo CopyInfo;
		CopyInfo.Size = FIntVector(CompositeSize.X, CompositeSize.Y, 1);
		TransitionAndCopyTexture(RHICmdList, Source, Composite, CopyInfo);
		if (Deck == nullptr)
		{
			return;
		}
	}

	TArray<FRHITransitionInfo, TInlineAllocator<3>> Transitions;
	Transitions.Add(FRHITransitionInfo(Composite, ERHIAccess::Unknown, ERHIAccess::RTV));
	if (!bCopySource)
	{
		// The scene renderer leaves the target as a render target, and -game's backbuffer may arrive in any state; sampling
		// either there is invalid on D3D12 and Vulkan. Left in SRVMask.
		Transitions.Add(FRHITransitionInfo(Source, ERHIAccess::Unknown, ERHIAccess::SRVMask));
	}
	if (Deck != nullptr)
	{
		Transitions.Add(FRHITransitionInfo(Deck, ERHIAccess::Unknown, ERHIAccess::SRVMask));
	}
	RHICmdList.Transition(Transitions);

	IRendererModule* const RendererModule = &FModuleManager::GetModuleChecked<IRendererModule>("Renderer");
	FGlobalShaderMap* const ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
	TShaderMapRef<FScreenVS> VertexShader(ShaderMap);

	FRHIRenderPassInfo RPInfo(Composite, ERenderTargetActions::Load_Store);
	RHICmdList.BeginRenderPass(RPInfo, TEXT("PlayCheckCompositeRenderTarget"));
	{
		RHICmdList.SetViewport(0, 0, 0.0f, static_cast<float>(CompositeSize.X), static_cast<float>(CompositeSize.Y), 1.0f);

		FGraphicsPipelineStateInitializer GraphicsPSOInit;
		RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
		GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();
		GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();
		GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
		GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
		GraphicsPSOInit.PrimitiveType = PT_TriangleList;

		if (!bCopySource)
		{
			GraphicsPSOInit.BlendState = TStaticBlendState<>::GetRHI();
			FRHISamplerState* const Sampler = TStaticSamplerState<SF_Bilinear>::GetRHI();
			// A float target holds linear values and an sRGB-typed one is read back as linear, while the composite is plain
			// 8-bit: the sRGB-source variant gamma-encodes on the way, as the present path's copy does.
			const bool bLinearSource = Source->GetFormat() == PF_FloatRGBA || EnumHasAnyFlags(Source->GetFlags(), ETextureCreateFlags::SRGB);
			if (bLinearSource)
			{
				TShaderMapRef<FScreenPSsRGBSource> PixelShader(ShaderMap);
				GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
				SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);
				SetShaderParametersLegacyPS(RHICmdList, PixelShader, Sampler, Source);
			}
			else
			{
				TShaderMapRef<FScreenPS> PixelShader(ShaderMap);
				GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
				SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);
				SetShaderParametersLegacyPS(RHICmdList, PixelShader, Sampler, Source);
			}
			// The region at the target's origin, in UVs of the whole target: 1:1, or scaled onto the composite.
			const FIntPoint SourceExtent = Source->GetDesc().Extent;
			RendererModule->DrawRectangle(
				RHICmdList, 0, 0, static_cast<float>(CompositeSize.X), static_cast<float>(CompositeSize.Y),
				0.0f, 0.0f, static_cast<float>(Region.X) / static_cast<float>(SourceExtent.X), static_cast<float>(Region.Y) / static_cast<float>(SourceExtent.Y),
				CompositeSize, FIntPoint(1, 1), VertexShader, EDRF_Default);
		}

		if (Deck != nullptr)
		{
			// Premultiplied over, as Slate blends the live overlay into the window: source + destination * (1 - source alpha).
			GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_InverseSourceAlpha>::GetRHI();
			TShaderMapRef<FScreenPS> PixelShader(ShaderMap);
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
			SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);
			SetShaderParametersLegacyPS(RHICmdList, PixelShader, TStaticSamplerState<SF_Point>::GetRHI(), Deck);
			const FIntRect& DeckRect = DeckRectRenderThread;
			RendererModule->DrawRectangle(
				RHICmdList, static_cast<float>(DeckRect.Min.X), static_cast<float>(DeckRect.Min.Y),
				static_cast<float>(DeckRect.Width()), static_cast<float>(DeckRect.Height()),
				0.0f, 0.0f, 1.0f, 1.0f, CompositeSize, FIntPoint(1, 1), VertexShader, EDRF_Default);
		}
	}
	RHICmdList.EndRenderPass();
	RHICmdList.Transition(FRHITransitionInfo(Composite, ERHIAccess::RTV, ERHIAccess::SRVMask));
}

FIntPoint FPlayCheckRealtimeRecorder::GetDeckFrameSize() const
{
	const FIntPoint CompositeSize(PublishedCompositeWidth.load(std::memory_order_relaxed), PublishedCompositeHeight.load(std::memory_order_relaxed));
	return CompositeSize.X > 0 ? CompositeSize : NotedRegionSize;
}

void FPlayCheckRealtimeRecorder::UpdateDeck(const TOptional<FPlayCheckShownDeck>& Shown)
{
	check(IsInGameThread());
	if (!Options.bFilmRenderTarget || !bRecording)
	{
		return;
	}
	if (!Shown.IsSet())
	{
		if (HandedDeckResource != nullptr)
		{
			ENQUEUE_RENDER_COMMAND(PlayCheckRecorderClearDeck)(
				[this](FRHICommandListImmediate& /*RHICmdList*/)
				{
					DeckTextureRenderThread.SafeRelease();
				});
			HandedDeckResource = nullptr;
			UE_LOGF(LogPlayCheck, Log, "FPlayCheckRealtimeRecorder: the input display is gone, so later frames hold no Deck (tag %ls)", *ActiveTag);
		}
		return;
	}
	const FIntPoint FrameSize = GetDeckFrameSize();
	if (FrameSize.X < 2 || FrameSize.Y < 2)
	{
		return;
	}
	if (!bDeckTextureCreateAttempted)
	{
		bDeckTextureCreateAttempted = true;
		DeckTexture = FPlayCheckDeckTexture::Create();
	}
	if (!DeckTexture.IsValid())
	{
		return;
	}
	DeckTexture->Update(Shown->Controls, Shown->Settings, Shown->ViewState, FrameSize);
	FTextureRenderTargetResource* const Resource = DeckTexture->GetResource();
	check(Resource);
	const FIntRect Rect(DeckTexture->GetOrigin(), DeckTexture->GetOrigin() + DeckTexture->GetSize());
	// A redraw into the same target needs no hand-over: its draw is already ordered before every later frame's command.
	if (Resource != HandedDeckResource || Rect != HandedDeckRect)
	{
		// Enqueued after the draw, so the render thread takes the texture and its rect together and only once it is drawn.
		ENQUEUE_RENDER_COMMAND(PlayCheckRecorderSetDeck)(
			[this, Resource, Rect](FRHICommandListImmediate& /*RHICmdList*/)
			{
				DeckTextureRenderThread = Resource->GetRenderTargetTexture();
				DeckRectRenderThread = Rect;
			});
		HandedDeckResource = Resource;
		HandedDeckRect = Rect;
		UE_LOGF(LogPlayCheck, Log, "FPlayCheckRealtimeRecorder: blending the input display's %dx%d Deck at %ls into %dx%d frames (tag %ls)",
			Rect.Width(), Rect.Height(), *Rect.Min.ToString(), FrameSize.X, FrameSize.Y, *ActiveTag);
	}
}

void FPlayCheckRealtimeRecorder::CopyToEncodeTexture_RenderThread(FRHITexture* Source, const FIntPoint& CaptureMin)
{
	check(IsInRenderingThread());
	FRHICommandListImmediate& RHICmdList = FRHICommandListExecutor::GetImmediateCommandList();
	FRHITexture* Dest = EncodeTexture.GetReference();

	// Fast path: identical pixel format -> straight RHI copy of the even-sized region at CaptureMin.
	if (Source->GetFormat() == Dest->GetFormat())
	{
		FRHICopyTextureInfo CopyInfo;
		CopyInfo.SourcePosition = FIntVector(CaptureMin.X, CaptureMin.Y, 0);
		CopyInfo.Size = FIntVector(EncodeWidth, EncodeHeight, 1);
		TransitionAndCopyTexture(RHICmdList, Source, Dest, CopyInfo);
		return;
	}

	// Format mismatch (e.g. a 10-bit A2B10G10R10 HDR backbuffer): convert with a fullscreen
	// shader draw. Mirrors FGameplayMediaEncoder::CopyTexture's shader path.
	IRendererModule* RendererModule = &FModuleManager::GetModuleChecked<IRendererModule>("Renderer");

	FRHIRenderPassInfo RPInfo(Dest, ERenderTargetActions::Load_Store);
	// The backbuffer arrives as a render target or present surface; sampling it there is invalid on
	// D3D12 and Vulkan. Left in SRVMask afterwards, as the fast path's TransitionAndCopyTexture leaves it.
	RHICmdList.Transition({
		FRHITransitionInfo(Source, ERHIAccess::Unknown, ERHIAccess::SRVMask),
		FRHITransitionInfo(Dest, ERHIAccess::Unknown, ERHIAccess::RTV)
	});
	RHICmdList.BeginRenderPass(RPInfo, TEXT("PlayCheckCopyBackbuffer"));
	{
		RHICmdList.SetViewport(0, 0, 0.0f, (float)EncodeWidth, (float)EncodeHeight, 1.0f);

		FGraphicsPipelineStateInitializer GraphicsPSOInit;
		RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
		GraphicsPSOInit.BlendState = TStaticBlendState<>::GetRHI();
		GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();
		GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();

		FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
		TShaderMapRef<FScreenVS> VertexShader(ShaderMap);

		GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
		GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
		GraphicsPSOInit.PrimitiveType = PT_TriangleList;
		FRHISamplerState* PixelSampler = TStaticSamplerState<SF_Bilinear>::GetRHI();

		// A float backbuffer (r.DefaultBackBufferPixelFormat=3) holds LINEAR values, and the encode target
		// is plain 8-bit, so a straight copy makes the video far darker than the screen (linear 0.18
		// encoded as 46/255, not 118). The sRGB-source variant gamma-encodes on the way, as ToFColor(true)
		// does to within a few code values in the deepest shadows.
		if (Source->GetFormat() == PF_FloatRGBA)
		{
			TShaderMapRef<FScreenPSsRGBSource> PixelShader(ShaderMap);
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
			SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);
			SetShaderParametersLegacyPS(RHICmdList, PixelShader, PixelSampler, Source);
		}
		else
		{
			TShaderMapRef<FScreenPS> PixelShader(ShaderMap);
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
			SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);
			SetShaderParametersLegacyPS(RHICmdList, PixelShader, PixelSampler, Source);
		}

		// The region at CaptureMin, in UVs of the whole backbuffer, as FFrameGrabber crops its capture rect.
		const FIntPoint SourceExtent = Source->GetDesc().Extent;
		const float U = static_cast<float>(CaptureMin.X) / static_cast<float>(SourceExtent.X);
		const float V = static_cast<float>(CaptureMin.Y) / static_cast<float>(SourceExtent.Y);
		const float SizeU = static_cast<float>(EncodeWidth) / static_cast<float>(SourceExtent.X);
		const float SizeV = static_cast<float>(EncodeHeight) / static_cast<float>(SourceExtent.Y);
		RendererModule->DrawRectangle(
			RHICmdList, 0, 0, (float)EncodeWidth, (float)EncodeHeight,
			U, V, SizeU, SizeV, FIntPoint(EncodeWidth, EncodeHeight), FIntPoint(1, 1), VertexShader, EDRF_Default);
	}
	RHICmdList.EndRenderPass();
	RHICmdList.Transition(FRHITransitionInfo(Dest, ERHIAccess::RTV, ERHIAccess::SRVMask));
}

void FPlayCheckRealtimeRecorder::HarvestReadbacks(const bool bAtStop)
{
	check(IsInGameThread());
	const double SubmitDeadlineSeconds = bAtStop ? FPlatformTime::Seconds() + StopSubmitWaitSeconds : 0.0;
	TArray<FPlayCheckReadbackFrame> Readbacks;
	Ring->Harvest(Readbacks);
	Readbacks.Append(MoveTemp(PacedTestReadbacks));
	for (FPlayCheckReadbackFrame& Readback : Readbacks)
	{
		if (Options.bPaced)
		{
			const bool bUnconverted = Readback.HasPixels() && !UE::PlayCheck::IsConvertedSurfaceFormat(Readback.Format);
			if (!Readback.HasPixels() || bUnconverted)
			{
				// Settled here, lost.
				SettlePacedFrame(Readback.Tag.Key, /*bFilmed=*/false, bUnconverted ? TEXT("unconverted_format") : TEXT("readback_failed"),
					bUnconverted ? FString(GPixelFormats[Readback.Format].Name) : Readback.Error);
			}
		}
		if (!Readback.HasPixels())
		{
			continue;
		}
		// Dropped and counted rather than encoded black.
		if (!UE::PlayCheck::IsConvertedSurfaceFormat(Readback.Format))
		{
			if (!bUnconvertedFormatLogged)
			{
				bUnconvertedFormatLogged = true;
				UE_LOGF(LogPlayCheck, Warning,
					"FPlayCheckRealtimeRecorder: source format %ls has no conversion -- its software-encoded frames are dropped and counted (tag %ls)",
					GPixelFormats[Readback.Format].Name, *ActiveTag);
			}
			continue;
		}
		if (!SoftwareSink.IsValid() && !bSoftwareSinkStartFailed)
		{
			SoftwareSink = MakeUnique<FPlayCheckSoftwareVideoSink>();
			if (!SoftwareSink->Start(Mp4AbsolutePath, Options.RecordFps, /*KeyframeIntervalFrames=*/FMath::Max(1, Options.RecordFps)))
			{
				bSoftwareSinkStartFailed = true;
				Mp4Error = SoftwareSink->GetError();
				UE_LOGF(LogPlayCheck, Warning, "FPlayCheckRealtimeRecorder: the software encoder could not start (%ls) -- mp4 skipped (tag %ls)",
					*Mp4Error, *ActiveTag);
			}
		}
		// The mp4's first sample is the first frame submitted, whichever fed frame that was.
		if (Mp4TimeOriginHns < 0)
		{
			Mp4TimeOriginHns = Readback.Tag.TimeHns;
		}
		FPlayCheckSoftwareVideoFrame Frame;
		Frame.SurfaceBytes = MoveTemp(Readback.SurfaceBytes);
		Frame.Format = Readback.Format;
		Frame.Size = Readback.Size;
		Frame.TimeHns = Readback.Tag.TimeHns - Mp4TimeOriginHns;
		Frame.EngineFrame = Readback.Tag.Cookie;
		Frame.PresentWallClockSeconds = Readback.Tag.Seconds;
		if (Options.bPaced)
		{
			// A full queue is waited for, once: after a wait has run out, later frames are refused at once until the
			// sink takes one.
			const double SubmitStartSeconds = FPlatformTime::Seconds();
			const bool bSubmitted = !bSoftwareSinkStartFailed
				&& SoftwareSink->Submit(MoveTemp(Frame), bPacedEncoderWaitRanOut ? 0.0 : SubmitStartSeconds + MaxSecondsWaitingForEncoder);
			const double WaitedSeconds = FPlatformTime::Seconds() - SubmitStartSeconds;
			// Submit sleeps a millisecond at a time while the queue is full, and returns at once otherwise.
			if (WaitedSeconds >= 0.001)
			{
				++PacedStats.EncoderWaits;
				PacedStats.EncoderWaitSecondsMax = FMath::Max(PacedStats.EncoderWaitSecondsMax, WaitedSeconds);
			}
			// A sink that took no frame and made it wait for none has failed, or never started.
			bPacedEncoderWaitRanOut = !bSubmitted && (bPacedEncoderWaitRanOut || WaitedSeconds >= MaxSecondsWaitingForEncoder);
			SettlePacedFrame(Readback.Tag.Key, bSubmitted, bPacedEncoderWaitRanOut ? TEXT("encoder_wait_timeout") : TEXT("no_encoder"),
				bSubmitted ? FString() : bSoftwareSinkStartFailed ? Mp4Error
				: !bPacedEncoderWaitRanOut ? FString(TEXT("the software encoder failed; mp4_error says why"))
				: FString::Printf(TEXT("%d frames were waiting for the software encoder, which finished none in %.0f ms or since an earlier wait ran out"),
					FPlayCheckSoftwareVideoSink::MaxQueuedFrames, WaitedSeconds * 1000.0));
		}
		// A frame refused is dropped: the mp4 lacks it, which FinishSoftwareMp4 counts.
		else if (!bSoftwareSinkStartFailed)
		{
			SoftwareSink->Submit(MoveTemp(Frame), SubmitDeadlineSeconds);
		}
	}
}

void FPlayCheckRealtimeRecorder::Pump()
{
	check(IsInGameThread());
	if (bRecording && !Options.bFilmRenderTarget)
	{
		PublishViewportRect();
		if (Options.bPaced)
		{
			ExpirePacedPresentRequests(/*bAll=*/false, TEXT("its window presented nothing for 30 engine frames and 5 s (minimized, hidden or not drawing)"));
		}
	}
	// Lands copies while the window or viewport is not drawing.
	Ring->Poll();
	HarvestReadbacks(/*bAtStop=*/false);
}

void FPlayCheckRealtimeRecorder::Stop()
{
	check(IsInGameThread());
	// Once, after a Start that returned true; a failed Start's owner drops the recorder.
	check(bRecording && Ring.IsValid());

	bRecording = false;
	if (Options.bFilmRenderTarget)
	{
		// Before the flush below: every capture command already queued holds this recorder, and none is queued after it.
		UGameViewportClient::OnViewportRendered().Remove(ViewportRenderedHandle);
		ViewportRenderedHandle.Reset();
		TargetViewport = nullptr;
	}
	// Removed on the render thread, which is where the delegate is broadcast: an edit from this thread
	// could change its invocation list mid-broadcast.
	else if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().OnWindowBeingDestroyed().Remove(WindowBeingDestroyedHandle);
		WindowBeingDestroyedHandle.Reset();
		FSlateRenderer* const Renderer = FSlateApplication::Get().GetRenderer();
		ENQUEUE_RENDER_COMMAND(PlayCheckRecorderRemoveHook)(
			[this, Renderer](FRHICommandListImmediate& /*RHICmdList*/)
			{
				Renderer->OnBackBufferReadyToPresent().Remove(BackBufferDelegateHandle);
				BackBufferDelegateHandle.Reset();
			});
	}

	// Finish queued pushes and remove the present hook before stopping the recorder.
	FlushRenderingCommands();
	if (Options.bPaced)
	{
		// The hook is gone, so no present takes a request any more.
		ExpirePacedPresentRequests(/*bAll=*/true, TEXT("the recording stopped first"));
	}

	// Every push ran in the flush above, and the recorder copied each frame as it was pushed. StopAndWait encodes what its
	// queue still holds, writes the tail and finalizes the mp4 before it returns.
	if (RecorderSession.IsValid())
	{
		RecorderResult = RecorderSession->StopAndWait(UE::RealtimeRecorder::EStopReason::Requested);
		EncoderFenceTimeoutCount = static_cast<int32>(RecorderResult.Counters.FenceTimeouts);
		RecorderFeed.Reset();
	}

	// Each copy still in flight is waited for on its own fence, at most StopReadbackWaitSeconds in all (on D3D11 until it lands);
	// what is left is dropped and counted.
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::WaitForInFlight, StopReadbackWaitSeconds);

	ENQUEUE_RENDER_COMMAND(PlayCheckRecorderFlush)(
		[this](FRHICommandListImmediate& /*RHICmdList*/)
		{
			// Every copy from them was enqueued before this, and the RHI keeps a texture alive for the GPU work that reads it.
			CompositeTexture.SafeRelease();
			DeckTextureRenderThread.SafeRelease();
		});
	FlushRenderingCommands();
	// After the flush: the render thread no longer holds its target, and its draws have run.
	DeckTexture.Reset();
	HandedDeckResource = nullptr;

	// Kept for the status below: an encoder that opened and muxed nothing is a failure, not a missing encoder.
	const bool bEncoderWasOpen = bEncoderOpen;
	bEncoderOpen = false;
	// Drain everything remaining to disk / mp4 on the game thread; the software encoder's tail may wait for its worker.
	HarvestReadbacks(/*bAtStop=*/true);
	Pump();
	PacedStats.Readback = Ring->GetStats();
	FinishMp4(bEncoderWasOpen);
	FNoFootageFacts Facts;
	Facts.bFilmRenderTarget = Options.bFilmRenderTarget;
	Facts.Mp4Status = Mp4Status;
	Facts.Mp4Error = Mp4Error;
	Facts.TargetDrawCount = TargetDrawCount;
	Facts.RectUnresolvedSkipCount = RectUnresolvedSkipCount;
	Facts.BeforeFirstFrameSkippedCount = BeforeFirstFrameSkippedCount;
	Facts.WarmupSkipCount = WarmupSkipCount;
	Facts.FedFrameCount = FedFrameCount;
	Facts.EncodedFrameCount = EncodedFrameCount;
	Facts.bEncoderOpenFailed = bEncoderOpenFailed || !SoftwareRefusedError.IsEmpty();
	Facts.bTargetWindowDestroyed = bTargetWindowDestroyed;
	Facts.WindowState = bTargetWindowDestroyed ? FString() : DescribeTargetWindow();
	NoFootageCause = DescribeNoFootage(Facts);

	EncodeTexture.SafeRelease();

	UE_LOGF(LogPlayCheck, Log,
		"FPlayCheckRealtimeRecorder::Stop: tag=%ls source=%ls encoder=%ls target_draws=%d rect_unresolved=%d warmup_skipped=%d fed_frames=%d encoded_frames=%d size_skipped=%d before_input_display=%d muxed_packets=%d recorder_dropped=%lld recorder_errors=%lld encoder_dropped=%d encoder_dropped_at_end=%d encoder_fence_timeouts=%d mp4_status=%ls%ls%ls",
		*ActiveTag, Options.bFilmRenderTarget ? TEXT("render_target") : TEXT("backbuffer"), bSoftwareEncode ? TEXT("software") : bEncoderWasOpen ? TEXT("hardware") : TEXT("none"),
		TargetDrawCount, RectUnresolvedSkipCount, WarmupSkipCount,
		FedFrameCount, EncodedFrameCount, SizeSkippedFrameCount,
		BeforeFirstFrameSkippedCount, MuxedPacketCount, RecorderResult.Counters.FramesDropped, RecorderResult.Counters.EncoderErrors, EncoderDroppedFrameCount, EncoderTailDroppedFrameCount, EncoderFenceTimeoutCount, *Mp4Status,
		Mp4Error.IsEmpty() ? TEXT("") : TEXT(" -- "), *Mp4Error);
	if (EncoderDroppedFrameCount > 0)
	{
		UE_LOGF(LogPlayCheck, Warning,
			"FPlayCheckRealtimeRecorder: the encoder refused or returned no packet for %d of the %d frames offered to it (tag %ls) -- the mp4 lacks them all. In its mp4_frames.jsonl, when one is written, a drop between two frames shows as a gap in mp4_time_seconds and one before the first as a later first wall_clock_time; one after the last leaves no trace there, only a clip that ends sooner",
			EncoderDroppedFrameCount, EncodedFrameCount, *ActiveTag);
	}
}

void FPlayCheckRealtimeRecorder::FinishSoftwareMp4()
{
	check(IsInGameThread());
	FPlayCheckSoftwareVideoSink::FOutcome Outcome;
	if (SoftwareSink.IsValid())
	{
		Outcome = SoftwareSink->Finish();
		SoftwareSink.Reset();
	}
	// Every software frame fed that the mp4 lacks, whichever step lost it: no ring slot, a failed copy, the sink's full queue,
	// or the encoder.
	EncoderDroppedFrameCount += FMath::Max(0, EncodedFrameCount - Outcome.MuxedFrames.Num());
	if (RingDroppedSoftwareFrameCount > 0)
	{
		UE_LOGF(LogPlayCheck, Log, "FPlayCheckRealtimeRecorder: %d of the software encoder's %d frames found the readback ring full (tag %ls)",
			RingDroppedSoftwareFrameCount, EncodedFrameCount, *ActiveTag);
	}
	SoftwareEncodedSize = Outcome.EncodedSize;
	MuxedFrames = MoveTemp(Outcome.MuxedFrames);
	MuxedPacketCount = MuxedFrames.Num();
	for (const FPlayCheckMuxedFrame& MuxedFrame : MuxedFrames)
	{
		LastMp4EngineFrame = FMath::Max(LastMp4EngineFrame, MuxedFrame.EngineFrame);
	}
	if (Outcome.bOk)
	{
		Mp4Status = TEXT("ok");
		TArray<FString> Notes;
		if (SizeSkippedFrameCount > 0)
		{
			Notes.Add(FString::Printf(
				TEXT("%d of %d frames were not encoded because the capture region changed size from the %dx%d the software encoder opened at, so the mp4 is missing that footage"),
				SizeSkippedFrameCount, EncodedFrameCount + SizeSkippedFrameCount, EncodeWidth, EncodeHeight));
		}
		if (!Outcome.Note.IsEmpty())
		{
			Notes.Add(Outcome.Note);
		}
		Mp4Note = FString::Join(Notes, TEXT("; "));
	}
	else if (EncodedFrameCount == 0 && SizeSkippedFrameCount == 0 && Mp4Error.IsEmpty())
	{
		Mp4Status = TEXT("skipped:no_frames");
	}
	else
	{
		Mp4Status = TEXT("failed");
		if (Mp4Error.IsEmpty())
		{
			Mp4Error = Outcome.Error.IsEmpty() ? FString(TEXT("no frame reached the software encoder")) : Outcome.Error;
		}
	}
}

void FPlayCheckRealtimeRecorder::FinishMp4(const bool bEncoderWasOpen)
{
	check(IsInGameThread());
	if (bSoftwareEncode)
	{
		FinishSoftwareMp4();
	}
	else if (RecorderSession.IsValid())
	{
		const TArray<UE::RealtimeRecorder::FFrameRecord> RecorderFrameRecords = RecorderSession->GetFrameRecords();
		RecorderSession.Reset();

		// The mp4 holds exactly these frames, at the times and durations listed; a frame pushed and not listed was lost
		// before the encoder (the recorder's queue or PixelCapture had no room) or refused by it.
		const double HnsPerTick = 1.0e7 / static_cast<double>(UE::RealtimeRecorder::MediaTimescale);
		MuxedFrames.Reset(RecorderFrameRecords.Num());
		for (const UE::RealtimeRecorder::FFrameRecord& Record : RecorderFrameRecords)
		{
			FPlayCheckMuxedFrame& Muxed = MuxedFrames.AddDefaulted_GetRef();
			Muxed.TimeHns = FMath::RoundToInt64(static_cast<double>(Record.PresentationTime) * HnsPerTick);
			Muxed.DurationHns = FMath::RoundToInt64(static_cast<double>(Record.Duration) * HnsPerTick);
			Muxed.bKeyframe = Record.bKeyframe;
			Muxed.EngineFrame = static_cast<int64>(Record.EngineFrame);
			Muxed.PresentWallClockSeconds = Record.CaptureSeconds;
			LastMp4EngineFrame = FMath::Max(LastMp4EngineFrame, Muxed.EngineFrame);
		}
		MuxedPacketCount = MuxedFrames.Num();
		// FrameIndex is zero-based and assigned on acceptance. Refused pushes never enter the encoder queue.
		const int32 AcceptedThroughLastPacket = RecorderFrameRecords.IsEmpty() ? 0 : RecorderFrameRecords.Last().FrameIndex + 1;
		if (RecorderResult.Counters.FramesWritten == RecorderFrameRecords.Num())
		{
			EncoderTailDroppedFrameCount = static_cast<int32>(RecorderResult.Counters.FramesAccepted) - AcceptedThroughLastPacket;
		}
		// Frames pushed that the mp4 lacks, of which a push that found no texture was already counted.
		const int32 LostInRecorder = FMath::Max(0, EncodedFrameCount - MuxedFrames.Num());
		EncoderDroppedFrameCount = FMath::Max(EncoderDroppedFrameCount, LostInRecorder);
		if (Options.bPaced)
		{
			// They were listed filmed when pushed; the frame index, which lists only what the mp4 holds, is what to trust.
			// Failed pushes are already listed lost.
			PacedRecorderLostCount = FMath::Max(0, LostInRecorder - PacedPushFailureCount);
		}
		if (RecorderResult.State != UE::RealtimeRecorder::ERecordingState::Finalized)
		{
			Mp4Error = MuxedFrames.IsEmpty()
				? FString::Printf(TEXT("no frame reached the realtime mp4 (%d frames sent to the Realtime Recorder): %s"), EncodedFrameCount, *RecorderResult.Error)
				: FString::Printf(TEXT("the Realtime Recorder could not finalize the realtime mp4: %s; a fragmented %s.partial may be kept"),
					*RecorderResult.Error, *FPaths::GetCleanFilename(Mp4AbsolutePath));
		}
		else if (MuxedFrames.IsEmpty())
		{
			Mp4Error = FString::Printf(TEXT("the Realtime Recorder session opened but no frame reached the mp4 (%d frames sent to it, %d skipped because the capture region changed size)"),
				EncodedFrameCount, SizeSkippedFrameCount);
		}
		else
		{
			if (Options.bPaced && PacedRecorderLostCount > 0)
			{
				TSet<int64> MuxedEngineFrames;
				MuxedEngineFrames.Reserve(MuxedFrames.Num());
				for (const FPlayCheckMuxedFrame& Muxed : MuxedFrames)
				{
					MuxedEngineFrames.Add(Muxed.EngineFrame);
				}
				TArray<FString> MissingKeys;
				constexpr int32 MaxNamedMissing = 5;
				int32 TotalMissingNamed = 0;
				for (const TPair<FString, uint64>& Pushed : PacedPushedFrames)
				{
					if (!MuxedEngineFrames.Contains(static_cast<int64>(Pushed.Value)))
					{
						++TotalMissingNamed;
						if (MissingKeys.Num() < MaxNamedMissing)
						{
							MissingKeys.Add(Pushed.Key);
						}
					}
				}
				FString MissingList = FString::Join(MissingKeys, TEXT(", "));
				if (TotalMissingNamed > MaxNamedMissing)
				{
					MissingList += FString::Printf(TEXT(" (+%d more)"), TotalMissingNamed - MaxNamedMissing);
				}
				const TCHAR* Reason = TEXT("the encoder returned no packet for them");
				if (RecorderResult.Counters.EncoderErrors > 0 && RecorderResult.Counters.FramesDropped > 0)
				{
					Reason = TEXT("the encoder refused frames and the Realtime Recorder dropped frames before encoding");
				}
				else if (RecorderResult.Counters.EncoderErrors > 0)
				{
					Reason = TEXT("the encoder refused them");
				}
				else if (RecorderResult.Counters.FramesDropped > 0)
				{
					Reason = TEXT("the Realtime Recorder dropped them before encoding");
				}
				const int32 MissingCount = TotalMissingNamed > 0 ? TotalMissingNamed : PacedRecorderLostCount;
				Mp4Error = MissingList.IsEmpty()
					? FString::Printf(TEXT("%d paced frame(s) were missing from the mp4 (%s)"), MissingCount, Reason)
					: FString::Printf(TEXT("%d paced frame(s) were missing from the mp4 (%s): %s"), MissingCount, Reason, *MissingList);
			}
			// Notes, not failures: none costs the frames around it.
			TArray<FString> Notes;
			if (SizeSkippedFrameCount > 0)
			{
				// The file plays, holding the last frame before the resize over the gap or ending there.
				Notes.Add(FString::Printf(
					TEXT("%d of %d frames were not encoded because the capture region changed size from the %dx%d the encoder opened at, so the mp4 is missing that footage"),
					SizeSkippedFrameCount, EncodedFrameCount + SizeSkippedFrameCount, EncodeWidth, EncodeHeight));
			}
			for (const FString& Warning : RecorderResult.Warnings)
			{
				Notes.Add(Warning);
			}
			if (!Notes.IsEmpty())
			{
				const FString JoinedNotes = FString::Join(Notes, TEXT("; "));
				if (Mp4Error.IsEmpty())
				{
					Mp4Note = JoinedNotes;
				}
				else
				{
					Mp4Error += TEXT("; ") + JoinedNotes;
				}
			}
		}
		if (EncodedFrameCount == 0 && SizeSkippedFrameCount == 0 && MuxedFrames.IsEmpty())
		{
			// Stopped before the first frame was sent, e.g. during warm-up; the recorder leaves no file then.
			Mp4Error.Reset();
			Mp4Status = TEXT("skipped:no_frames");
		}
		else
		{
			Mp4Status = Mp4Error.IsEmpty() ? TEXT("ok") : TEXT("failed");
		}
	}
	else if (!RecorderOpenError.IsEmpty() && !bEncoderOpenFailed && !bRecorderNoHardwareEncoder)
	{
		Mp4Status = TEXT("failed");
		Mp4Error = FString::Printf(TEXT("the Realtime Recorder session did not open: %s"), *RecorderOpenError);
	}
	else if (!SoftwareRefusedError.IsEmpty())
	{
		Mp4Status = TEXT("failed");
		Mp4Error = SoftwareRefusedError;
	}
	else if (bEncoderWasOpen && EncodedFrameCount == 0 && SizeSkippedFrameCount == 0)
	{
		// Stopped before the first frame was sent, e.g. during warm-up.
		Mp4Status = TEXT("skipped:no_frames");
	}
	else if (bEncoderWasOpen)
	{
		Mp4Status = TEXT("failed");
		Mp4Error = FString::Printf(
			TEXT("NVENC opened at %dx%d but no encoded packet reached the mp4 (%d frames sent to it, %d skipped because the capture region changed size)"),
			EncodeWidth, EncodeHeight, EncodedFrameCount, SizeSkippedFrameCount);
	}
	else
	{
		Mp4Status = TEXT("skipped:no_encoder");
	}

	if (!MuxedFrames.IsEmpty())
	{
		// The first accepted frame can be lost before muxing.
		Mp4FirstSampleWallClock = MuxedFrames[0].PresentWallClockSeconds;
	}
}

FString FPlayCheckRealtimeRecorder::DescribeWindowPlacement(const FSlateRect& WindowRect, const FDisplayMetrics& Metrics)
{
	const FString Where = FString::Printf(TEXT("at %.0f,%.0f, %.0fx%.0f"), WindowRect.Left, WindowRect.Top, WindowRect.Right - WindowRect.Left,
		WindowRect.Bottom - WindowRect.Top);
	const auto GetAreaOn = [&WindowRect](const FPlatformRect& Display) -> double
	{
		const double Width = FMath::Min<double>(WindowRect.Right, Display.Right) - FMath::Max<double>(WindowRect.Left, Display.Left);
		const double Height = FMath::Min<double>(WindowRect.Bottom, Display.Bottom) - FMath::Max<double>(WindowRect.Top, Display.Top);
		return Width > 0.0 && Height > 0.0 ? Width * Height : 0.0;
	};
	int32 BestDisplay = INDEX_NONE;
	double BestArea = 0.0;
	for (int32 DisplayIndex = 0; DisplayIndex < Metrics.MonitorInfo.Num(); ++DisplayIndex)
	{
		const double Area = GetAreaOn(Metrics.MonitorInfo[DisplayIndex].DisplayRect);
		if (Area > BestArea)
		{
			BestArea = Area;
			BestDisplay = DisplayIndex;
		}
	}
	if (BestDisplay != INDEX_NONE)
	{
		const FMonitorInfo& Monitor = Metrics.MonitorInfo[BestDisplay];
		return FString::Printf(TEXT("the window, %s, is mostly on display %d of %d (%s), %s"), *Where, BestDisplay + 1, Metrics.MonitorInfo.Num(),
			*Monitor.Name, Monitor.bIsPrimary ? TEXT("the primary one") : TEXT("not the primary one"));
	}
	// An application without real displays lists no monitor and reports only the desktop's extent.
	if (Metrics.MonitorInfo.IsEmpty() && GetAreaOn(Metrics.VirtualDisplayRect) > 0.0)
	{
		return FString::Printf(TEXT("the window, %s, is on the desktop, which lists no display"), *Where);
	}
	return FString::Printf(TEXT("the window, %s, is on no display"), *Where);
}

FString FPlayCheckRealtimeRecorder::DescribeTargetWindow() const
{
	check(IsInGameThread());
	const TSharedPtr<SWindow> Window = TargetWindowWeak.Pin();
	return Window.IsValid() ? DescribeWindow(*Window) : FString();
}

FString FPlayCheckRealtimeRecorder::DescribeWindow(const SWindow& Window)
{
	check(IsInGameThread());
	if (!FSlateApplication::IsInitialized())
	{
		return FString();
	}
	if (Window.IsWindowMinimized())
	{
		return TEXT("the window is minimized");
	}
	if (!Window.IsVisible())
	{
		return TEXT("the window is hidden");
	}
	FDisplayMetrics Metrics;
	FSlateApplication::Get().GetCachedDisplayMetrics(Metrics);
	return DescribeWindowPlacement(Window.GetRectInScreen(), Metrics);
}

FString FPlayCheckRealtimeRecorder::DescribeNoFootage(const FNoFootageFacts& Facts)
{
	if (Facts.Mp4Status == TEXT("ok"))
	{
		return FString();
	}
	const TCHAR* const Source = Facts.bFilmRenderTarget ? TEXT("viewport") : TEXT("window");
	const FString WindowState = Facts.WindowState.IsEmpty() ? FString() : TEXT("; ") + Facts.WindowState;
	if (Facts.TargetDrawCount == 0)
	{
		return FString::Printf(TEXT("its %s never %s while it recorded%s%s"), Source, Facts.bFilmRenderTarget ? TEXT("rendered") : TEXT("presented"),
			Facts.bTargetWindowDestroyed ? TEXT(" (the window was destroyed)") : TEXT(""), *WindowState);
	}
	// Each draw up to the first frame fed is discarded for one of these, except a render still queued when the recording
	// stopped; after that frame, the draws the record rate drops are in no count.
	TArray<FString> Discarded;
	if (Facts.RectUnresolvedSkipCount > 0)
	{
		Discarded.Add(FString::Printf(TEXT("%d %s"), Facts.RectUnresolvedSkipCount,
			Facts.bFilmRenderTarget ? TEXT("with no render target of a size to film") : TEXT("without its viewport painted into the window")));
	}
	if (Facts.BeforeFirstFrameSkippedCount > 0)
	{
		Discarded.Add(FString::Printf(TEXT("%d held back for a lighting settle or the input display"), Facts.BeforeFirstFrameSkippedCount));
	}
	if (Facts.WarmupSkipCount > 0)
	{
		Discarded.Add(FString::Printf(TEXT("%d in the warm-up"), Facts.WarmupSkipCount));
	}
	const FString DiscardedText = FString::Join(Discarded, TEXT(", "));
	// A refusal is named whatever else happened: the encoder is opened on the first draw with a viewport to film, ahead of
	// the hold-back and the warm-up, so a run that ended inside either can have been refused too.
	if (Facts.bEncoderOpenFailed)
	{
		return FString::Printf(TEXT("its %s drew %d times%s%s%s but the encoder refused to open%s%s"), Source, Facts.TargetDrawCount,
			DiscardedText.IsEmpty() ? TEXT("") : TEXT(" ("), *DiscardedText, DiscardedText.IsEmpty() ? TEXT("") : TEXT(")"),
			Facts.Mp4Error.IsEmpty() ? TEXT("") : TEXT(": "), *Facts.Mp4Error);
	}
	if (Facts.RectUnresolvedSkipCount >= Facts.TargetDrawCount)
	{
		return Facts.bFilmRenderTarget
			? FString::Printf(TEXT("its viewport rendered %d times, none into a render target of a size to film%s"), Facts.TargetDrawCount, *WindowState)
			: FString::Printf(TEXT("its window presented %d times, none with its viewport painted into it%s"), Facts.TargetDrawCount, *WindowState);
	}
	if (Facts.RectUnresolvedSkipCount + Facts.BeforeFirstFrameSkippedCount + Facts.WarmupSkipCount >= Facts.TargetDrawCount)
	{
		return FString::Printf(TEXT("its %s drew %d times and the clip kept none: %s%s"), Source, Facts.TargetDrawCount, *DiscardedText, *WindowState);
	}
	return FString::Printf(TEXT("its %s drew %d times: %s%s%d frames fed, %d sent to the encoder, mp4 %s%s%s"), Source, Facts.TargetDrawCount,
		*DiscardedText, DiscardedText.IsEmpty() ? TEXT("") : TEXT(", "), Facts.FedFrameCount, Facts.EncodedFrameCount,
		*Facts.Mp4Status, Facts.Mp4Error.IsEmpty() ? TEXT("") : TEXT(": "), *Facts.Mp4Error);
}

#if WITH_DEV_AUTOMATION_TESTS

void FPlayCheckRealtimeRecorder::StartPacedForTest(const FString& OutputDirectory, const FString& Tag, const FPlayCheckRealtimeRecordOptions& InOptions)
{
	check(IsInGameThread() && !bRecording && !RecorderSession.IsValid());
	OutputDir = OutputDirectory;
	ActiveTag = Tag;
	Options = InOptions;
	Options.bPaced = true;
	Options.bFilmRenderTarget = true;
	Mp4AbsolutePath = FPaths::ConvertRelativePathToFull(OutputDir / FString::Printf(TEXT("%s.mp4"), *Tag));
	FPlayCheckReadbackRingConfig RingConfig;
	RingConfig.Name = TEXT("PlayCheckRealtimeReadback");
	Ring = FPlayCheckReadbackRing::Create(RingConfig);
	bRecorderOpenTried = true;
	bPacedTestFeed = true;
	bEncoderOpenAttempted = true;
	bSoftwareEncode = true;
	PublishedEncoderKind = 2;
	bRecording = true;
}

void FPlayCheckRealtimeRecorder::FilmCpuFrameForTest(FPlayCheckPacedFrame Frame, const FIntPoint& Size, const TConstArrayView<FColor> Pixels)
{
	check(IsInGameThread() && bPacedTestFeed && bRecording);
	check(Pixels.Num() == Size.X * Size.Y);
	++PacedOutstandingCount;
	if (EncodeWidth == 0)
	{
		EncodeWidth = Size.X;
		EncodeHeight = Size.Y;
		OpenedExtentX = Size.X;
		OpenedExtentY = Size.Y;
	}
	const double Now = FPlatformTime::Seconds();
	if (FirstEncodedFrameWallClock < 0.0)
	{
		FirstEncodedFrameWallClock = Now;
	}
	++EncodedFrameCount;
	++FedFrameCount;
	PublishedFedFrameCount.store(FedFrameCount, std::memory_order_relaxed);
	++TargetDrawCount;
	FPacedRequest Request;
	Request.Frame = MoveTemp(Frame);
	FPlayCheckReadbackFrame& Readback = PacedTestReadbacks.AddDefaulted_GetRef();
	Readback.Tag = MakePacedTag(Request, Now);
	Readback.Format = PF_B8G8R8A8;
	Readback.Size = Size;
	Readback.SurfaceBytes.Append(reinterpret_cast<const uint8*>(Pixels.GetData()), Pixels.Num() * sizeof(FColor));
	HarvestReadbacks(/*bAtStop=*/false);
}
#endif

FString FPlayCheckRealtimeRecorder::GetMp4Path() const
{
	return (Mp4Status == TEXT("ok")) ? Mp4AbsolutePath : FString();
}
