// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "GenericPlatform/GenericApplication.h"
#include "WasmWindow.h"

THIRD_PARTY_INCLUDES_START
#include <emscripten/html5.h>
THIRD_PARTY_INCLUDES_END

/**
 * Wasm-specific application implementation.
 */
class FWasmApplication : public GenericApplication
{
public:

	static FWasmApplication* CreateWasmApplication();

	virtual ~FWasmApplication() {}

	virtual void SetMessageHandler( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler ) override;

	virtual void DestroyApplication() override;

	virtual void PollGameDeviceState( const float TimeDelta ) override;

	virtual FPlatformRect GetWorkArea( const FPlatformRect& CurrentWindow ) const override;

	/** Pointer lock follows Slate: wanted for high-precision (captured, hidden-cursor) input, released when a cursor is shown */
	virtual void SetHighPrecisionMouseMode( const bool Enable, const TSharedPtr< FGenericWindow >& InWindow ) override;

	virtual bool IsUsingHighPrecisionMouseMode() const override;

	virtual TSharedRef< FGenericWindow > MakeWindow() override;

	EM_BOOL OnFocusEvent(int eventType, const EmscriptenFocusEvent *focusEvent);
	EM_BOOL OnPointerLockChangeEvent(int eventType, const EmscriptenPointerlockChangeEvent *focusEvent);

private:

	FWasmApplication();

	TSharedPtr< class FWasmInputInterface > InputInterface;
	TSharedRef< class FGenericWindow > ApplicationWindow;

	int32 WarmUpTicks;

	int32 WindowWidth;
	int32 WindowHeight;

	/** Game thread: pointer lock changes in browser order, sent after the queued key events so a key repeat queued before a deactivation cannot press the key again. */
	TArray<EWindowActivation, TInlineAllocator<2>> PendingPointerLockActivations;

	/** Game thread: a lost lock deactivated the window, so the next lock activates it again */
	bool bDeactivatedByLockLoss = false;

	/** Game thread: the page's scene scale has been handed to the renderer (it is set once, on the first poll). */
	bool bSceneScaleApplied = false;

	/** Game thread: the canvas's drawing-buffer size the window was made at, then at the last read, and when it is read next */
	int32 CanvasWidth = 0;
	int32 CanvasHeight = 0;
	double NextCanvasPollTime = 0.0;
	// The page's count of safe-area inset changes (Build/Web/page/safe-insets.ts) at the last poll
	int32 SafeInsetEpoch = 0;
};
