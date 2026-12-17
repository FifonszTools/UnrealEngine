// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WasmApplication.h"
#include "WasmCursor.h"
#include "WasmInputInterface.h"
#include "HAL/IConsoleManager.h"
#include "HAL/OutputDevices.h"
#include "HAL/PlatformTime.h"

#ifdef WASM_USE_SDL2
#include "SDL_opengl.h"
#endif


// TODO: move mouse and keyboard handlers to WasmInputInterface.cpp


DEFINE_LOG_CATEGORY_STATIC(LogWasmApplication, Log, All);

#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/proxying.h>
#include "WasmJavaScriptFx.h"

static const uint32 MaxWarmUpTicks = 10;

FWasmApplication* FWasmApplication::CreateWasmApplication()
{
	return new FWasmApplication();
}

// The page owns the canvas size; the engine follows the canvas's render target size, not its CSS size.
// The size is read ten times a second, as each read waits for the browser's main thread.
static constexpr double CanvasPollInterval = 0.1;

// Main thread: the page counts the changes of the device's safe-area insets on a global (Build/Web/page/safe-insets.ts)
static int32 WasmApplication_GetSafeInsetEpoch()
{
	return MAIN_THREAD_EM_ASM_INT({
		return window["ueSafeInsetEpoch"] | 0;
	});
}

// Browser main thread: the scene's share of the canvas resolution the page chose (Module.sceneScale), or 0 when the scene
// renders at the canvas's full resolution.
EM_JS(double, WasmApplication_GetSceneScale, (), {
	var Scale = Module["sceneScale"];
	return Scale > 0 && Scale < 1 ? Scale : 0;
});

// A canvas denser than the scene's resolution keeps the UI and text at the canvas's resolution, while the scene renders at
// its own share and is upscaled.
static void ApplySceneScale()
{
	double SceneScale = 0.0;
	emscripten_proxy_sync(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
		[](void* OutScale) { *static_cast<double*>(OutScale) = WasmApplication_GetSceneScale(); }, &SceneScale);
	if (SceneScale <= 0.0)
	{
		return;
	}

	// Mobile LDR has no screen percentage, so the scene renders at the canvas resolution (UAT stages such projects at 1x)
	const IConsoleVariable* MobileHDR = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MobileHDR"));
	if (MobileHDR && MobileHDR->GetInt() == 0)
	{
		UE_LOGF(LogWasmApplication, Display, "Mobile LDR has no screen percentage: the scene renders at the canvas resolution");
		return;
	}

	if (IConsoleVariable* SecondaryScreenPercentage = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SecondaryScreenPercentage.GameViewport")))
	{
		// At project-setting priority, so a device profile, the command line or the console still wins
		SecondaryScreenPercentage->Set(static_cast<float>(SceneScale * 100.0), ECVF_SetByProjectSetting);
		UE_LOGF(LogWasmApplication, Display, "The scene renders at %.0f%% of the canvas resolution", SecondaryScreenPercentage->GetFloat());
	}
}

extern "C"
{
static EM_BOOL canvas_resized_on_fullscreen_change(int eventType, const void *reserved, void *userData)
{
	return 0;
}
}
// The page's "Fullscreen" button. Runs on the browser main thread, so it must not call into the engine (or its log).
EM_BOOL request_fullscreen_callback_browser_thread(int eventType, const EmscriptenMouseEvent* evt, void* user)
{
	EmscriptenFullscreenStrategy FSStrat{};
	FSStrat.scaleMode = EMSCRIPTEN_FULLSCREEN_SCALE_ASPECT;
	FSStrat.canvasResolutionScaleMode = EMSCRIPTEN_FULLSCREEN_CANVAS_SCALE_STDDEF;
	FSStrat.filteringMode = EMSCRIPTEN_FULLSCREEN_FILTERING_DEFAULT;
	FSStrat.canvasResizedCallback = canvas_resized_on_fullscreen_change;
	FSStrat.canvasResizedCallbackUserData = user;
//	emscripten_enter_soft_fullscreen("canvas", &FSStrat);
	emscripten_request_fullscreen_strategy("canvas", false, &FSStrat);
	return true;
}

EM_BOOL pointerlockchange_callback(int eventType, const EmscriptenPointerlockChangeEvent *pointerLockChangeEvent, void *userData)
{
	FWasmApplication *application = reinterpret_cast<FWasmApplication*>(userData);
	if (!application) return 0;
	application->OnPointerLockChangeEvent(eventType, pointerLockChangeEvent);
	return 0;
}

static EM_BOOL focus_callback(int eventType, const EmscriptenFocusEvent *focusEvent, void *userData)
{
	FWasmApplication *application = reinterpret_cast<FWasmApplication*>(userData);
	if (!application) return 0;
	application->OnFocusEvent(eventType, focusEvent);
	return 0;
}



EM_BOOL FWasmApplication::OnFocusEvent(int eventType, const EmscriptenFocusEvent *focusEvent)
{
	switch(eventType)
	{
	case EMSCRIPTEN_EVENT_FOCUS:
		UE_LOGF(LogWasmApplication, Verbose, "WindowFocusGained");
		MessageHandler->OnCursorSet();
		MessageHandler->OnWindowActivationChanged(ApplicationWindow, EWindowActivation::Activate);
		WarmUpTicks = 0;
		break;

	case EMSCRIPTEN_EVENT_BLUR:
		UE_LOGF(LogWasmApplication, Verbose, "WindowFocusLost");
		MessageHandler->OnWindowActivationChanged(ApplicationWindow, EWindowActivation::Deactivate);
		break;
	}
	return 0;
}

EM_BOOL FWasmApplication::OnPointerLockChangeEvent(int eventType, const EmscriptenPointerlockChangeEvent *pointerlockChange)
{
	// Runs on the game thread, which registered it, but between frames: the poll logs and sends it
	// Only a lock that undoes a deactivation activates: Slate releases all pointer capture on activation, which would end a drag
	if (pointerlockChange->isActive)
	{
		if (bDeactivatedByLockLoss)
		{
			bDeactivatedByLockLoss = false;
			PendingPointerLockActivations.Add(EWindowActivation::Activate);
		}
	}
	// Only a lock the engine still wanted (Escape, another window) deactivates; the engine releasing it to show a cursor does not
	else if (!bDeactivatedByLockLoss && InputInterface->IsUsingHighPrecisionMouseMode())
	{
		bDeactivatedByLockLoss = true;
		PendingPointerLockActivations.Add(EWindowActivation::Deactivate);
	}

	return EM_FALSE;
}

void SetupCallbacksOnBrowserThread(void* Args)
{
	FWasmWindow::TrackFullscreenOnBrowserThread();
	emscripten_set_click_callback("#fullscreen_request", Args, 0, request_fullscreen_callback_browser_thread);
}

FWasmApplication::FWasmApplication()
	: GenericApplication( MakeShareable( new FWasmCursor() ) )
	, InputInterface( FWasmInputInterface::Create(MessageHandler, Cursor ) )
	, ApplicationWindow(FWasmWindow::Make())
	, WarmUpTicks(-1)
{
	// full screen will only be requested after the first click after the window gains focus.
	// the problem is that because of security/UX reasons browsers don't allow pointer lock in main loop
	// but only through callbacks generated by browser.

	// USING EMSCRIPTEN NATIVE -- impliments callbacks
	UE_LOGF(LogWasmApplication, Display, "FWasmApplication -- using emscripten native functions");

#if !ENABLE_WEBGPU_DEVTOOLS
	// @todo wasm - was pasing 0 for first param, found SDL was passing this TARGET_DOCUMENT. no idea
	emscripten_set_pointerlockchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, this, true, pointerlockchange_callback);
#endif

//	emscripten_set_focus_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, 1, focus_callback);
//	emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, 1, focus_callback);

//	emscripten_set_click_callback("fullscreen_request", this, 0, request_fullscreen_callback_browser_thread);
	// The size the window was made at; a later change of the canvas is a resize
	int StartWidth = 0, StartHeight = 0;
	emscripten_get_canvas_element_size("#canvas", &StartWidth, &StartHeight);
	CanvasWidth = StartWidth;
	CanvasHeight = StartHeight;

	em_proxying_queue* SystemQueue = emscripten_proxy_get_system_queue();
	pthread_t MainThreadId = emscripten_main_runtime_thread_id();

	if (!emscripten_proxy_async(SystemQueue, MainThreadId, SetupCallbacksOnBrowserThread, this))
	{
		UE_LOGF(LogWasmApplication, Fatal, "emscripten_proxy_async failed");
	}
}


void FWasmApplication::SetMessageHandler( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler )
{
	GenericApplication::SetMessageHandler(InMessageHandler);
	InputInterface->SetMessageHandler( MessageHandler );
}

void FWasmApplication::DestroyApplication()
{
#if !ENABLE_WEBGPU_DEVTOOLS
	// The page releases the lock after the game ends (its end card), which must not reach a freed application
	emscripten_set_pointerlockchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, true, nullptr);
#endif
	PendingPointerLockActivations.Reset();
	bDeactivatedByLockLoss = false;

	GenericApplication::DestroyApplication();
}

void FWasmApplication::PollGameDeviceState( const float TimeDelta )
{
	InputInterface->Tick(TimeDelta);
	InputInterface->SendControllerEvents();

	// The first poll comes after the engine's console variables exist
	if (!bSceneScaleApplied)
	{
		bSceneScaleApplied = true;
		ApplySceneScale();
	}

	// Taken first: a lock change proxied in while Slate handles one would otherwise add to the array mid-loop
	const TArray<EWindowActivation, TInlineAllocator<2>> Activations = MoveTemp(PendingPointerLockActivations);
	for (const EWindowActivation Activation : Activations)
	{
		UE_LOGF(LogWasmApplication, Verbose, "PointerLockChangeEvent: Active:%d", Activation == EWindowActivation::Activate);
		if (Activation == EWindowActivation::Activate)
		{
			MessageHandler->OnCursorSet();
		}
		MessageHandler->OnWindowActivationChanged(ApplicationWindow, Activation);
	}

/*


	if ( WarmUpTicks >= 0)
		WarmUpTicks ++;


	if ( WarmUpTicks == MaxWarmUpTicks  )
	{
		// browsers don't allow locking and hiding to work independently. use warmup ticks after the application has settled
		// on its mouse lock/visibility status.  This is necessary even in cases where the game doesn't want to locking because
		// the lock status oscillates for few ticks before settling down. This causes a Browser UI pop even when we don't intend to lock.
		// see http://www.w3.org/TR/pointerlock more for information.
		if (((FWasmCursor*)Cursor.Get())->LockStatus && !((FWasmCursor*)Cursor.Get())->CursorStatus)
		{
			UE_LOGF(LogWasmApplication, Verbose, "Request pointer lock");
			emscripten_request_pointerlock ( "#canvas" , true);
		}
		else
		{
			UE_LOGF(LogWasmApplication, Verbose, "Exit pointer lock");
			//emscripten_exit_pointerlock();
		}
		WarmUpTicks = -1;
	}
*/

	// If the WebGL canvas has changed its size, pick up the changes and propagate the viewport
	// resize throughout the engine. This ends the function: it returns early between polls.
	const double Now = FPlatformTime::Seconds();
	if (Now < NextCanvasPollTime)
	{
		return;
	}
	NextCanvasPollTime = Now + CanvasPollInterval;

	int canvas_w = 0, canvas_h = 0;
	emscripten_get_canvas_element_size("#canvas", &canvas_w, &canvas_h);
	const bool bChanged = canvas_w != CanvasWidth || canvas_h != CanvasHeight;
	// A device's insets can change while the canvas keeps its size, such as a bar the page shows or hides
	const int32 InsetEpoch = WasmApplication_GetSafeInsetEpoch();
	const bool bInsetsChanged = InsetEpoch != SafeInsetEpoch;
	if (canvas_w > 0 && canvas_h > 0 && (bChanged || bInsetsChanged))
	{
		SafeInsetEpoch = InsetEpoch;
		CanvasWidth = canvas_w;
		CanvasHeight = canvas_h;

		UE_LOGF(LogWasmApplication, Display, "Canvas size or insets changed: New size: %dx%d (insets changed: %d)", canvas_w, canvas_h, bInsetsChanged ? 1 : 0);

		FDisplayMetrics DisplayMetrics;
		FDisplayMetrics::RebuildDisplayMetrics(DisplayMetrics);

		if (bChanged)
		{
			MessageHandler->OnSizeChanged(ApplicationWindow,canvas_w,canvas_h, false);
			MessageHandler->OnResizingWindow(ApplicationWindow);
		}
		BroadcastDisplayMetricsChanged(DisplayMetrics);
	}
}

// Main thread: Build/Web/page/Engine/pointer-capture.ts, through the call table the page puts on Module
EM_JS(void, WasmApplication_SetPointerCapture, (int Enable), {
	var Calls = Module["ueEngineCalls"];
	if (Calls) { Calls.setPointerCapture(!!Enable); }
});

void FWasmApplication::SetHighPrecisionMouseMode( const bool Enable, const TSharedPtr< FGenericWindow >& InWindow )
{
	if (Enable == InputInterface->IsUsingHighPrecisionMouseMode())
	{
		return;
	}
	InputInterface->SetHighPrecisionMouseMode(Enable);
	UE_LOGF(LogWasmApplication, Display, "Mouse capture %ls", Enable ? TEXT("on (pointer lock)") : TEXT("off (cursor)"));
	emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
		[](void* Arg) { WasmApplication_SetPointerCapture(int(UPTRINT(Arg))); }, reinterpret_cast<void*>(UPTRINT(Enable ? 1 : 0)));
}

bool FWasmApplication::IsUsingHighPrecisionMouseMode() const
{
	return InputInterface->IsUsingHighPrecisionMouseMode();
}

FPlatformRect FWasmApplication::GetWorkArea( const FPlatformRect& CurrentWindow ) const
{
	return FWasmWindow::GetScreenRect();
}

// The part of the page the device covers on one side (0 left, 1 top, 2 right, 3 bottom), in canvas pixels. The page publishes
// env(safe-area-inset-*) as the custom properties --safe-left, --safe-top, --safe-right and --safe-bottom of its root. The
// canvas may be scaled to the window, so the CSS pixels are scaled as the input's positions are.
static double WasmApplication_GetSafeInset(int Side)
{
	return MAIN_THREAD_EM_ASM_DOUBLE({
		var Names = "--safe-left|--safe-top|--safe-right|--safe-bottom".split("|");
		var Css = parseFloat(getComputedStyle(document.documentElement).getPropertyValue(Names[$0])) || 0;
		var C = Module["canvas"];
		var Vertical = $0 & 1;
		var ClientSize = C ? (Vertical ? C.clientHeight : C.clientWidth) : 0;
		var Pixels = C ? (Vertical ? C.height : C.width) : 0;
		return (ClientSize > 0 && Pixels > 0) ? Css * Pixels / ClientSize : Css;
	}, Side);
}

void FDisplayMetrics::RebuildDisplayMetrics(FDisplayMetrics& OutDisplayMetrics)
{
	OutDisplayMetrics.PrimaryDisplayWorkAreaRect = FWasmWindow::GetScreenRect();
	OutDisplayMetrics.VirtualDisplayRect    =	OutDisplayMetrics.PrimaryDisplayWorkAreaRect;
	OutDisplayMetrics.PrimaryDisplayWidth   =	OutDisplayMetrics.PrimaryDisplayWorkAreaRect.Right;
	OutDisplayMetrics.PrimaryDisplayHeight  =	OutDisplayMetrics.PrimaryDisplayWorkAreaRect.Bottom;
	UE_LOGF(LogWasmApplication, Verbose, "GetDisplayMetrics Width:%d, Height:%d", OutDisplayMetrics.PrimaryDisplayWorkAreaRect.Right, OutDisplayMetrics.PrimaryDisplayWorkAreaRect.Bottom);

	// Apply the debug safe zones
	OutDisplayMetrics.ApplyDefaultSafeZones();

	// A device that covers part of the page, such as a phone's notch, gives its insets; the debug safe zones stand when it doesn't
	const FVector4 Insets(WasmApplication_GetSafeInset(0), WasmApplication_GetSafeInset(1), WasmApplication_GetSafeInset(2), WasmApplication_GetSafeInset(3));
	if (Insets.X > 0.0 || Insets.Y > 0.0 || Insets.Z > 0.0 || Insets.W > 0.0)
	{
		OutDisplayMetrics.TitleSafePaddingSize = Insets;
		OutDisplayMetrics.ActionSafePaddingSize = Insets;
	}
}

TSharedRef< FGenericWindow > FWasmApplication::MakeWindow()
{
	return ApplicationWindow;
}
