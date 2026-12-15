// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Window and rendering: a platform window, the RHI, the rendering thread and a viewport that is cleared and
// presented every frame. Nothing here needs Engine, Slate or the renderer.
//
// Included by the main cpp of a host whose module depends on ApplicationCore, RHI and RenderCore. The host adds
// GetRenderSteps() to its loop and requires Steps::Viewport. Closing the window requests exit. Drawing with shaders
// also takes MainLoopShaderSteps.inl.

#pragma once

#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "GenericPlatform/GenericWindow.h"
#include "GenericPlatform/GenericWindowDefinition.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HDRHelper.h"
#include "MainLoop.h"
#include "MainLoopRenderWindow.inl"
#include "MainLoopStepIds.h"
#include "MainLoopWindowSettings.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "PipelineStateCache.h"
#include "PixelFormat.h"
#include "RenderFrameBoundary.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "Stats/ThreadIdleStats.h"
#include "Templates/Function.h"

namespace UE::MainLoop
{

// No window and nothing to present with -nullrhi and friends, as in the engine.
static bool CanRender(const FContext&)
{
	return FApp::CanEverRender();
}

// Engine does this from its user settings. A swap chain that switches to HDR needs the matching output device and color gamut
static void ConfigureHDROutputSink()
{
	static const IConsoleVariable* MaxLuminance = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HDR.Display.MaxLuminance"));
	static uint32 ConfiguredDisplayNits = 1000;

	const bool bIsHDREnabled = IsHDREnabled();
	const int32 MaxLuminanceNits = MaxLuminance->GetInt();
	const uint32 DisplayNits = MaxLuminanceNits > 0 ? uint32(MaxLuminanceNits) : 1000;
	if (!GIsRHIInitialized || (bIsHDREnabled == GRHIIsHDREnabled && DisplayNits == ConfiguredDisplayNits))
	{
		return;
	}

	HDRConfigureCVars(bIsHDREnabled, DisplayNits, false /*bFromGameSettings*/);
	GRHIIsHDREnabled = bIsHDREnabled;
	ConfiguredDisplayNits = DisplayNits;
}

static FAutoConsoleVariableSink ConfigureHDROutputSinkRegistration(FConsoleCommandDelegate::CreateStatic(&ConfigureHDROutputSink));

static void InitPlatformApplicationStep(FContext& Context)
{
	FRenderWindow& RenderWindow = Context.Add<FRenderWindow>(Steps::PlatformApplication);
	if (const FWindowSettings* Settings = Context.Find<FWindowSettings>(Steps::WindowSettings))
	{
		RenderWindow.Settings = *Settings;
	}
	RenderWindow.Application = MakeShareable(FPlatformApplicationMisc::CreateApplication());
	RenderWindow.Application->SetMessageHandler(MakeShared<FRenderWindowMessageHandler>(Context));
	FGenericPlatformInputPump::Get().SetApplication(RenderWindow.Application);
}

static void ExitPlatformApplicationStep(FContext& Context)
{
	FRenderWindow& RenderWindow = GetRenderWindow(Context);
	RenderWindow.Application->DestroyApplication();
	RenderWindow.Application.Reset();
}

static void InitWindowStep(FContext& Context)
{
	FRenderWindow& RenderWindow = GetRenderWindow(Context);

	FDisplayMetrics DisplayMetrics;
	FDisplayMetrics::RebuildDisplayMetrics(DisplayMetrics);
	const FPlatformRect& WorkArea = DisplayMetrics.PrimaryDisplayWorkAreaRect;

	// Without windowed mode, or when the host sizes the window, the window and its back buffers cover the display
	RenderWindow.Settings.Size = GetWindowSize(
		RenderWindow.Settings,
		{ WorkArea.Right - WorkArea.Left, WorkArea.Bottom - WorkArea.Top },
		!FPlatformProperties::SupportsWindowedMode() || FPlatformProperties::IsWindowSizedByHost());

	TSharedRef<FGenericWindowDefinition> Definition = MakeShared<FGenericWindowDefinition>();
	Definition->WidthDesiredOnScreen = float(RenderWindow.Settings.Size.X);
	Definition->HeightDesiredOnScreen = float(RenderWindow.Settings.Size.Y);
	Definition->Title = RenderWindow.Settings.Title;
	Definition->HasOSWindowBorder = true;
	Definition->AppearsInTaskbar = true;
	Definition->AcceptsInput = true;
	Definition->ActivationPolicy = EWindowActivationPolicy::Always;
	Definition->FocusWhenFirstShown = true;
	Definition->HasCloseButton = true;
	Definition->SupportsMinimize = true;
	Definition->SupportsMaximize = true;
	Definition->HasSizingFrame = true;
	Definition->IsRegularWindow = true;
	Definition->Opacity = 1.0f;
	Definition->XDesiredPositionOnScreen = float((WorkArea.Left + WorkArea.Right - RenderWindow.Settings.Size.X) / 2);
	Definition->YDesiredPositionOnScreen = float((WorkArea.Top + WorkArea.Bottom - RenderWindow.Settings.Size.Y) / 2);

	RenderWindow.Window = RenderWindow.Application->MakeWindow();
	RenderWindow.Application->InitializeWindow(RenderWindow.Window.ToSharedRef(), Definition, nullptr, true);
	RenderWindow.Window->Show();
}

static void PumpWindowMessagesStep(FContext& Context)
{
	GenericApplication& Application = *GetRenderWindow(Context).Application;
	const float DeltaTime = float(FApp::GetDeltaTime());
	FPlatformApplicationMisc::PumpMessages(true);
	Application.PumpMessages(DeltaTime);
	Application.Tick(DeltaTime);
	// Messages that arrive while the game thread waits for the render thread are deferred to here.
	Application.ProcessDeferredEvents(DeltaTime);
	Application.PollGameDeviceState(DeltaTime);
}

static void ExitWindowStep(FContext& Context)
{
	FRenderWindow& RenderWindow = GetRenderWindow(Context);
	RenderWindow.Window->Destroy();
	RenderWindow.Window.Reset();
}

static void InitDynamicRHIStep(FContext&)
{
	RHIInit(false);
}

static void ExitDynamicRHIStep(FContext&)
{
	RHIExit();
}

static void InitPipelineStateCacheStep(FContext&)
{
	PipelineStateCache::Init();
}

static void ExitPipelineStateCacheStep(FContext&)
{
	PipelineStateCache::WaitForAllTasks();
}

static void PostInitDynamicRHIStep(FContext&)
{
	TArray<uint32> PixelFormatByteWidth;
	PixelFormatByteWidth.Reserve(PF_MAX);
	for (const FPixelFormatInfo& Format : GPixelFormats)
	{
		PixelFormatByteWidth.Add(Format.BlockBytes);
	}
	RHIPostInit(PixelFormatByteWidth);
}

static void InitRenderingThreadStep(FContext&)
{
	GUseThreadedRendering = FPlatformMisc::UseRenderThread();
	InitRenderingThread();
}

static void ExitRenderingThreadStep(FContext&)
{
	ShutdownRenderingThread();
}

static void InitViewportStep(FContext& Context)
{
	FRenderWindow& RenderWindow = GetRenderWindow(Context);
	const FWindowSettings& Settings = RenderWindow.Settings;
	RenderWindow.Viewport = RHICreateViewport(FRHIViewportCreateDesc(RenderWindow.Window->GetOSWindowHandle(), Settings.Size, Settings.PixelFormat, false, {}));
	RenderWindow.ViewportSize = Settings.Size;

	RenderWindow.EnterBackgroundHandle = FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddLambda([&RenderWindow]()
	{
		checkf(IsInGameThread(), TEXT("The platform broadcast ApplicationWillEnterBackgroundDelegate off the game thread, which owns the render window."));
		RenderWindow.bIsInBackground = true;
		// Let the frame that is already queued finish before the platform takes the display away
		FlushRenderingCommands();
	});
	RenderWindow.EnterForegroundHandle = FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddLambda([&RenderWindow]()
	{
		checkf(IsInGameThread(), TEXT("The platform broadcast ApplicationHasEnteredForegroundDelegate off the game thread, which owns the render window."));
		RenderWindow.bIsInBackground = false;
	});

	// PresentViewportStep ends the RHI frame that completes each stats frame
	Context.Add<UE::Stats::FStats::FOnAdvanceRenderingThreadStats>(Steps::Stats).BindStatic(&AdvanceRenderingThreadStatsGT);
}

static void ResizeViewport(FRenderWindow& RenderWindow)
{
	const FWindowSettings& Settings = RenderWindow.Settings;
	FlushRenderingCommands();
	RHIReconfigureViewport(RenderWindow.Viewport, FRHIViewportDesc(Settings.Size, Settings.PixelFormat, false /*bIsFullscreen*/, RenderWindow.Viewport->GetDesc().HDR));
	RenderWindow.ViewportSize = Settings.Size;
}

static void PresentViewportStep(FContext& Context)
{
	FRenderWindow& RenderWindow = GetRenderWindow(Context);
	if (RenderWindow.bIsInBackground)
	{
		return;
	}

	if (RenderWindow.ViewportSize != RenderWindow.Settings.Size)
	{
		ResizeViewport(RenderWindow);
	}
	RHITick(float(FApp::GetDeltaTime()));
	ENQUEUE_RENDER_COMMAND(MainLoopPresentViewport)(
		[Viewport = RenderWindow.Viewport, ViewportSize = RenderWindow.ViewportSize, bLockToVsync = RenderWindow.Settings.bLockToVsync, &Draw = RenderWindow.Settings.Draw, FrameCounter = GFrameCounter](FRHICommandListImmediate& RHICmdList)
		{
			GFrameCounterRenderThread = FrameCounter;
			UE::RenderCore::BeginFrameRenderThread(RHICmdList, FrameCounter);
			// BeginFrameRenderThread ended the critical path; drawing is on it again, as the scene renderer marks it in the engine.
			UE::Stats::FThreadIdleStats::BeginCriticalPath();
			FTextureRHIRef BackBuffer = RHIGetViewportBackBuffer(Viewport);
			RHICmdList.Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::Unknown, ERHIAccess::RTV));
			RHICmdList.BeginRenderPass(FRHIRenderPassInfo(BackBuffer, ERenderTargetActions::Clear_Store), TEXT("MainLoopViewport"));
			if (Draw)
			{
				Draw(RHICmdList, ViewportSize);
			}
			RHICmdList.EndRenderPass();
			RHICmdList.Transition(FRHITransitionInfo(BackBuffer, ERHIAccess::RTV, ERHIAccess::Present));
			RHICmdList.EndDrawingViewport(Viewport, FRHIPresentArgs(true, bLockToVsync));

			// Delete released RHI resources and end this frame's RHI task chains so that their tasks are freed
			RHICmdList.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::DeleteResources | ERHISubmitFlags::ClosePipes);

			// Drop the references to command list tasks that have finished
			RHICmdList.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
			UE::RenderCore::EndFrameRenderThread(RHICmdList, FrameCounter);
		});
	FFrameEndSync::Sync(FFrameEndSync::EFlushMode::EndFrame);
}

static void ExitViewportStep(FContext& Context)
{
	FRenderWindow& RenderWindow = GetRenderWindow(Context);
	FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Remove(RenderWindow.EnterBackgroundHandle);
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(RenderWindow.EnterForegroundHandle);

	FlushRenderingCommands();
	RenderWindow.Viewport.SafeRelease();
	FlushRenderingCommands();
}

// The rendering thread stops before the modules shut down and the RHI goes between the thread pools and the task
// graph, the order the engine exits in.
static const FStep GRenderSteps[] =
{
	{ .Id = Steps::PlatformApplication, .Function = InitPlatformApplicationStep, .After = { Steps::ApplicationInit, Steps::Config } },
	// Some RHIs initialize the graphics system that creating a window needs
	{ .Id = Steps::DynamicRHI, .Function = InitDynamicRHIStep, .After = { Steps::PlatformApplication, Steps::Config, Steps::ConsoleVariables } },
	{ .Id = Steps::Window, .Function = InitWindowStep, .Condition = CanRender, .Requires = { Steps::PlatformApplication }, .After = { Steps::DynamicRHI } },
	{ .Id = Steps::PipelineStateCache, .Function = InitPipelineStateCacheStep, .Requires = { Steps::DynamicRHI } },
	{ .Id = Steps::DynamicRHIPostInit, .Function = PostInitDynamicRHIStep, .Requires = { Steps::DynamicRHI }, .After = { Steps::PipelineStateCache } },
	{ .Id = Steps::RenderingThread, .Function = InitRenderingThreadStep, .Requires = { Steps::PipelineStateCache, Steps::DynamicRHIPostInit } },
	{ .Id = Steps::Viewport, .Function = InitViewportStep, .Condition = CanRender, .Requires = { Steps::Window, Steps::RenderingThread } },

	{ .Id = Steps::Window, .Phase = EPhase::Update, .Function = PumpWindowMessagesStep, .Condition = CanRender, .After = { Steps::Time }, .Before = { Steps::CoreTicker } },
	{ .Id = Steps::Viewport, .Phase = EPhase::Update, .Function = PresentViewportStep, .Condition = CanRender, .After = { Steps::CoreTicker, Steps::TaskGraph }, .Before = { Steps::EndFrame } },

	{ .Id = Steps::Viewport, .Phase = EPhase::Exit, .Function = ExitViewportStep, .Condition = CanRender, .Before = { Steps::PipelineStateCache } },
	{ .Id = Steps::PipelineStateCache, .Phase = EPhase::Exit, .Function = ExitPipelineStateCacheStep, .Before = { Steps::RenderingThread } },
	{ .Id = Steps::RenderingThread, .Phase = EPhase::Exit, .Function = ExitRenderingThreadStep, .Before = { Steps::Modules } },
	{ .Id = Steps::DynamicRHI, .Phase = EPhase::Exit, .Function = ExitDynamicRHIStep, .After = { Steps::RenderingThread, Steps::ThreadPools }, .Before = { Steps::TaskGraph } },
	{ .Id = Steps::Window, .Phase = EPhase::Exit, .Function = ExitWindowStep, .Condition = CanRender, .After = { Steps::DynamicRHI } },
	{ .Id = Steps::PlatformApplication, .Phase = EPhase::Exit, .Function = ExitPlatformApplicationStep, .After = { Steps::Window } },
};

static TConstArrayView<FStep> GetRenderSteps()
{
	return GRenderSteps;
}

} // namespace UE::MainLoop
