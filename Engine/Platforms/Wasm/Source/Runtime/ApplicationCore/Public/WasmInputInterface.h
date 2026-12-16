// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "GenericPlatform/ICursor.h"
#include "Math/IntPoint.h"
#include "Templates/SharedPointer.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "Containers/BitArray.h"
THIRD_PARTY_INCLUDES_START
	#include <emscripten/html5.h>
THIRD_PARTY_INCLUDES_END

#define WASM_INPUT_INTERFACE_MAX_CONTROLLERS 5
#define WASM_INPUT_INTERFACE_BUTTON_MAPPING_CAP 16
// Added to a right-hand modifier's DOM keyCode so the key map can tell the sides apart; above every DOM keyCode.
#define WASM_INPUT_INTERFACE_RIGHT_MODIFIER_KEYCODE_BASE 0x100

/**
 * Interface class for Wasm input devices
 */
class FWasmInputInterface
{
public:
	/** Initialize the interface */
	static TSharedRef< FWasmInputInterface > Create(  const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler, const TSharedPtr< ICursor >& InCursor );

public:

	~FWasmInputInterface() {}

	void SetMessageHandler( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler);

	/** Tick the interface (i.e check for new controllers) */
	void Tick(float DeltaTime);
	/**
	 * Poll for controller state and send events if needed
	 */
	void SendControllerEvents();

	void SetHighPrecisionMouseMode(bool bEnable);
	bool IsUsingHighPrecisionMouseMode() const { return bHighPrecisionMouse; }


private:

	FWasmInputInterface( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler, const TSharedPtr< ICursor >& InCursor );


private:

	TSharedRef< FGenericApplicationMessageHandler > MessageHandler;
	const TSharedPtr< ICursor > Cursor;

	TBitArray<FDefaultBitArrayAllocator> KeyStates;

	EmscriptenGamepadEvent PrevGamePadState[WASM_INPUT_INTERFACE_MAX_CONTROLLERS] = {};
	double LastPressedTime[WASM_INPUT_INTERFACE_MAX_CONTROLLERS][WASM_INPUT_INTERFACE_BUTTON_MAPPING_CAP] = {};
	/** Buttons that were down when their pad came back; they count again once released */
	bool bButtonWaitsForRelease[WASM_INPUT_INTERFACE_MAX_CONTROLLERS][WASM_INPUT_INTERFACE_BUTTON_MAPPING_CAP] = {};

	/** A mouse event in canvas pixels, with whether the canvas held pointer lock when the browser sent it */
	struct FMouseEvent
	{
		int32 Type = 0;
		int32 Button = 0;
		float X = 0.0f, Y = 0.0f;
		float DX = 0.0f, DY = 0.0f;
		/** Wheel notches, up positive; only for EMSCRIPTEN_EVENT_WHEEL */
		float WheelDelta = 0.0f;
		/** Canvas pixels per CSS pixel on each axis, and the canvas's size in canvas pixels, when the browser sent the event */
		float ScaleX = 1.0f, ScaleY = 1.0f;
		int32 CanvasWidth = 0, CanvasHeight = 0;
		bool bPointerLocked = false;
	};

	bool bHighPrecisionMouse = false;
	/** Where the pointer last was without pointer lock; the cursor goes back there when high-precision mode ends */
	FVector2D FreePointerPosition = FVector2D::ZeroVector;
	bool bFreePointerSeen = false;
	bool bCursorRestorePending = false;
	/** Whether the canvas held pointer lock at the last mouse event, and the canvas's size then: a game-drawn cursor stays inside it */
	bool bPointerLockedSeen = false;
	FIntPoint CanvasSizeSeen = FIntPoint::ZeroValue;
	/** Pointer-locked movement of a game-drawn cursor not yet applied, in canvas pixels */
	FVector2D LockedCursorRemainder = FVector2D::ZeroVector;
	/** Moves the cursor by Movement (canvas pixels) inside the canvas, for a cursor the game draws under pointer lock */
	void MoveLockedCursor(const FVector2D& Movement);

	
	static void InitializeBrowserThread(void* This);
	
	static EM_BOOL KeyCallbackBrowserThread(int eventType, const EmscriptenKeyboardEvent *e, void *userData);
	void OnKeyEvent(int eventType, const EmscriptenKeyboardEvent *keyEvent);
	
	static EM_BOOL MouseCallbackBrowserThread(int eventType, const EmscriptenMouseEvent *e, void *userData);
	static EM_BOOL MouseEnterCallbackBrowserThread(int eventType, const EmscriptenMouseEvent *e, void *userData);
	void OnMouseEvent(const FMouseEvent& MouseEvent);
	
	static EM_BOOL WheelCallbackBrowserThread(int eventType, const EmscriptenWheelEvent *e, void *userData);
	void OnWheelEvent(const FMouseEvent& WheelEvent);

	// pass events from browser thread to game thread
	static FCriticalSection EventSection;
	
	static TArray<FMouseEvent> MouseEvents;

	/** A changed touch point in canvas pixels; Type is the EMSCRIPTEN_EVENT_TOUCH* code and Identifier the browser's id for the finger */
	struct FTouchEvent
	{
		int32 Type = 0;
		int32 Identifier = 0;
		float X = 0.0f, Y = 0.0f;
		float Force = 1.0f;
	};

	static EM_BOOL TouchCallbackBrowserThread(int eventType, const EmscriptenTouchEvent *e, void *userData);
	void OnTouchEvent(const FTouchEvent& TouchEvent);
	static TArray<FTouchEvent> TouchEvents;

	/** A message-handler touch index: the browser finger on it, while there is one, and whether that finger has moved yet */
	struct FTouchSlot
	{
		int32 Identifier = 0;
		bool bActive = false;
		bool bMoved = false;
	};
	/** Touch indices stay small and are reused once their finger is up */
	TArray<FTouchSlot> TouchSlots;
	
	static TArray<int> KeyboardEventTypes;
	static TArray<EmscriptenKeyboardEvent> KeyboardEvents;

	/** What the browser thread last read from the Gamepad API; a pad not live (unplugged, or the page has no focus) reads as idle */
	struct FGamepadSample
	{
		EmscriptenGamepadEvent Pads[WASM_INPUT_INTERFACE_MAX_CONTROLLERS];
		bool bLive[WASM_INPUT_INTERFACE_MAX_CONTROLLERS];
	};
	static FGamepadSample GamepadSample;
	static void SampleGamepadsBrowserThread(void* UserData);
	
	
};
