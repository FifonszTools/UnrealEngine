// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WasmWindow.h"
#include "HAL/OutputDevices.h"

#include <atomic>

THIRD_PARTY_INCLUDES_START
	#include <emscripten/emscripten.h>
	#include <emscripten/html5.h>
THIRD_PARTY_INCLUDES_END

DEFINE_LOG_CATEGORY_STATIC(LogWasmWindow, Log, All);

static std::atomic<bool> GIsCanvasFullscreen = false;

static EM_BOOL OnFullscreenChange(int EventType, const EmscriptenFullscreenChangeEvent* Event, void* UserData)
{
	GIsCanvasFullscreen = Event->isFullscreen != 0;
	return EM_FALSE;
}

void FWasmWindow::TrackFullscreenOnBrowserThread()
{
	EmscriptenFullscreenChangeEvent Status;
	if (emscripten_get_fullscreen_status(&Status) == EMSCRIPTEN_RESULT_SUCCESS)
	{
		GIsCanvasFullscreen = Status.isFullscreen != 0;
	}
	emscripten_set_fullscreenchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, EM_FALSE, OnFullscreenChange);
}

FWasmWindow::~FWasmWindow()
{
	//    Use NativeWindow_Destroy() instead.
}

TSharedRef<FWasmWindow> FWasmWindow::Make()
{
	return MakeShareable( new FWasmWindow() );
}

FWasmWindow::FWasmWindow()
{
}

bool FWasmWindow::GetFullScreenInfo( int32& X, int32& Y, int32& Width, int32& Height ) const
{
	FPlatformRect ScreenRect = GetScreenRect();
	X = ScreenRect.Left;
	Y = ScreenRect.Top;
	Width = ScreenRect.Right - ScreenRect.Left;
	Height = ScreenRect.Bottom - ScreenRect.Top;
	return true;
}


void FWasmWindow::SetOSWindowHandle(void* InWindow)
{
}


FPlatformRect FWasmWindow::GetScreenRect()
{
	FPlatformRect ScreenRect;
	ScreenRect.Left = 0;
	ScreenRect.Top = 0;

	int Width, Height;
	emscripten_get_canvas_element_size("#canvas", &Width, &Height);
	UE_LOGF(LogWasmWindow, Verbose, "emscripten_get_canvas_element_size: Width:%d, Height:%d", Width, Height);

	// The exact canvas size: the page sized the canvas, and the engine's window and back buffers follow it
	ScreenRect.Right = Width;
	ScreenRect.Bottom = Height;
	return ScreenRect;
}

void FWasmWindow::CalculateSurfaceSize(void* InWindow, int32_t& SurfaceWidth, int32_t& SurfaceHeight)
{
	// ensure the size is divisible by a specified amount
	const int DividableBy = 8;
	SurfaceWidth  = ((SurfaceWidth  + DividableBy - 1) / DividableBy) * DividableBy;
	SurfaceHeight = ((SurfaceHeight + DividableBy - 1) / DividableBy) * DividableBy;
}

EWindowMode::Type FWasmWindow::GetWindowMode() const
{
#if ENABLE_WEBGPU_DEVTOOLS
	/// XXX TODO Restore this, emscripten_get_fullscreen_status() currently has a moderately high performance impact, so disabled for local testing
	return EWindowMode::Windowed;
#else
	return GIsCanvasFullscreen ? EWindowMode::Fullscreen : EWindowMode::Windowed;
#endif
}

void FWasmWindow::ReshapeWindow(int32 X, int32 Y, int32 Width, int32 Height)
{
}
