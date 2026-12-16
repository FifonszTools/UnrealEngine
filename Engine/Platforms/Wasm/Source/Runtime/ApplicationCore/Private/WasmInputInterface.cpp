// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WasmInputInterface.h"
#include "HAL/OutputDevices.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreDelegates.h"
#include "WasmCursor.h"

DECLARE_LOG_CATEGORY_EXTERN(LogWasm, Log, All);
DEFINE_LOG_CATEGORY(LogWasm);
DEFINE_LOG_CATEGORY_STATIC(LogWasmInput, Log, All);

THIRD_PARTY_INCLUDES_START
#include <emscripten/threading.h>
#include <emscripten/proxying.h>
#include <emscripten/key_codes.h>
#include <emscripten/html5.h>
#include <emscripten/emscripten.h>
#include <emscripten/eventloop.h>
THIRD_PARTY_INCLUDES_END

FCriticalSection FWasmInputInterface::EventSection;
TArray<FWasmInputInterface::FMouseEvent> FWasmInputInterface::MouseEvents;
TArray<FWasmInputInterface::FTouchEvent> FWasmInputInterface::TouchEvents;
FWasmInputInterface::FGamepadSample FWasmInputInterface::GamepadSample;
TArray<int> FWasmInputInterface::KeyboardEventTypes;
TArray<EmscriptenKeyboardEvent> FWasmInputInterface::KeyboardEvents;


// What a page input hook returns: 'process' passes the event to the engine, 'discard' drops it. Suppress 'yes' calls
// preventDefault, 'no' leaves the browser's default action, 'default' lets the engine's heuristics decide.
#define WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_DEFAULT 0
#define WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_NO 1
#define WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_YES 2
#define WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_DEFAULT 3
#define WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_NO 4
#define WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_YES 5

// Browser thread: movementX/Y of the first move after start-up, after the pointer enters the canvas and after a pointer-lock
// change is measured from wherever the browser last saw the pointer, so that move keeps its position and drops its movement
static bool bResetRawMouseBaseline = true;
static bool bLastPointerLocked = false;

// Event coordinates are CSS pixels; the canvas is sized in device pixels, and a stretched canvas scales each axis on its own
static double CanvasPixelsPerCssPixel(bool bVertical)
{
	return EM_ASM_DOUBLE({
		var C = Module['canvas'];
		if (!C) { return 1.0; }
		var Css = $0 ? C.clientHeight : C.clientWidth;
		var Pixels = $0 ? C.height : C.width;
		return (Css > 0 && Pixels > 0) ? Pixels / Css : 1.0;
	}, bVertical ? 1 : 0);
}


#if !WITH_ENGINE
static long GamepadInterval = 0;

static void StopBrowserInput(void*)
{
	emscripten_clear_interval(GamepadInterval);
	emscripten_set_fullscreenchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, EM_FALSE, nullptr);
	emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, 0, nullptr);
	emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, 0, nullptr);
	emscripten_set_keypress_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, 0, nullptr);
	emscripten_set_mousedown_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_mouseup_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_mousemove_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_mouseenter_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_touchstart_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_touchmove_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_touchend_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_touchcancel_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_wheel_callback("#canvas", nullptr, 0, nullptr);
	emscripten_set_pointerlockchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, true, nullptr);
	emscripten_set_click_callback("#fullscreen_request", nullptr, 0, nullptr);
}
#endif

void FWasmInputInterface::InitializeBrowserThread(void* This)
{
	emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, This, 0, KeyCallbackBrowserThread);
	emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, This, 0, KeyCallbackBrowserThread);
	emscripten_set_keypress_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, This, 0, KeyCallbackBrowserThread);

	emscripten_set_mousedown_callback("#canvas", This, 0, MouseCallbackBrowserThread);
	emscripten_set_mouseup_callback("#canvas", This, 0, MouseCallbackBrowserThread);
	emscripten_set_mousemove_callback("#canvas", This, 0, MouseCallbackBrowserThread);
	emscripten_set_mouseenter_callback("#canvas", This, 0, MouseEnterCallbackBrowserThread);

	emscripten_set_touchstart_callback("#canvas", This, 0, TouchCallbackBrowserThread);
	emscripten_set_touchmove_callback("#canvas", This, 0, TouchCallbackBrowserThread);
	emscripten_set_touchend_callback("#canvas", This, 0, TouchCallbackBrowserThread);
	emscripten_set_touchcancel_callback("#canvas", This, 0, TouchCallbackBrowserThread);

	emscripten_set_wheel_callback("#canvas", This, 0, WheelCallbackBrowserThread);

	// Pads can only be polled; sampling here keeps the game thread from waiting on the browser thread each frame
#if WITH_ENGINE
	emscripten_set_interval(SampleGamepadsBrowserThread, 8.0, nullptr);
#else
	GamepadInterval = emscripten_set_interval(SampleGamepadsBrowserThread, 8.0, nullptr);
#endif
}



#define AxisMappingCap 4

// Built on first use: the key names are FNames from another file, so a file-scope copy could be made before they exist and read None
static const FGamepadKeyNames::Type* GetAxisMapping()
{
	static const FGamepadKeyNames::Type Mapping[AxisMappingCap] =
	{
		FGamepadKeyNames::LeftAnalogX,
		FGamepadKeyNames::LeftAnalogY,
		FGamepadKeyNames::RightAnalogX,
		FGamepadKeyNames::RightAnalogY
	};
	return Mapping;
}

// Axis Mapping, reversed or not.
static int Reversed[4] =
{
	1,
	-1,
	1,
	-1
};

// all are digital except Left and Right Trigger Analog. Built on first use, as GetAxisMapping is
static const FGamepadKeyNames::Type* GetButtonMapping()
{
	static const FGamepadKeyNames::Type Mapping[WASM_INPUT_INTERFACE_BUTTON_MAPPING_CAP] =
	{
		FGamepadKeyNames::FaceButtonBottom,
		FGamepadKeyNames::FaceButtonRight,
		FGamepadKeyNames::FaceButtonLeft,
		FGamepadKeyNames::FaceButtonTop,
		FGamepadKeyNames::LeftShoulder,
		FGamepadKeyNames::RightShoulder,
		FGamepadKeyNames::LeftTriggerThreshold,
		FGamepadKeyNames::RightTriggerThreshold,
		FGamepadKeyNames::SpecialLeft,
		FGamepadKeyNames::SpecialRight,
		// Standard Gamepad buttons 10 and 11 are the stick clicks
		FGamepadKeyNames::LeftThumb,
		FGamepadKeyNames::RightThumb,
		FGamepadKeyNames::DPadUp,
		FGamepadKeyNames::DPadDown,
		FGamepadKeyNames::DPadLeft,
		FGamepadKeyNames::DPadRight
	};
	return Mapping;
}


TSharedRef< FWasmInputInterface > FWasmInputInterface::Create(  const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler, const TSharedPtr< ICursor >& InCursor )
{
	return MakeShareable( new FWasmInputInterface( InMessageHandler, InCursor ) );
}

EM_BOOL mouse_move_callback(int evType, const EmscriptenMouseEvent* evt, void* userData) {
	/* rescale (in case canvas is being scaled)*/
	double client_w, client_h, xscale, yscale;
	int canvas_w, canvas_h;
	emscripten_get_canvas_element_size("#canvas", &canvas_w, &canvas_h);
	emscripten_get_element_css_size("#canvas", &client_w, &client_h);
	xscale = canvas_w/client_w;
	yscale = canvas_h/client_h;
	int calc_x = (int)(evt->canvasX*xscale + .5);
	int calc_y = (int)(evt->canvasY*yscale + .5);
	UE_LOGF(LogWasmInput, Verbose, "MouseMoveCB Pos(%d or %d, %d or %d) XRel:%d YRel:%d", evt->canvasX, calc_x, evt->canvasY, calc_y, evt->movementX, evt->movementY);
	(*((const TSharedPtr< ICursor >*)userData))->SetPosition(calc_x, calc_y);
	return 0;
}

FWasmInputInterface::FWasmInputInterface( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler, const TSharedPtr< ICursor >& InCursor )
	: MessageHandler( InMessageHandler )
	, Cursor( InCursor )
{
//	emscripten_set_mousemove_callback("canvas", (void*)&Cursor, 1, mouse_move_callback);
	
	em_proxying_queue* SystemQueue = emscripten_proxy_get_system_queue();
	pthread_t MainThreadId = emscripten_main_runtime_thread_id();

#if !WITH_ENGINE
	// Unregister on the owning thread before the application and its input handler go away.
	FCoreDelegates::OnPreExit.AddLambda([SystemQueue, MainThreadId]()
	{
		if (pthread_equal(pthread_self(), MainThreadId))
		{
			StopBrowserInput(nullptr);
		}
		else
		{
			verify(emscripten_proxy_sync(SystemQueue, MainThreadId, StopBrowserInput, nullptr));
		}
	});
#endif
	if (!emscripten_proxy_async(SystemQueue, MainThreadId, InitializeBrowserThread, this))
	{
		UE_LOGF(LogWasmInput, Fatal, "emscripten_proxy_async failed");
	}
}

void FWasmInputInterface::SetMessageHandler( const TSharedRef< FGenericApplicationMessageHandler >& InMessageHandler )
{
	MessageHandler = InMessageHandler;
}

void FWasmInputInterface::Tick( float DeltaTime)
{
	TArray<FMouseEvent> LocalMouseEvents;
	TArray<FTouchEvent> LocalTouchEvents;
	TArray<int> LocalKeyboardEventTypes;
	TArray<EmscriptenKeyboardEvent> LocalKeyboardEvents;
	
	{
		FScopeLock Lock(&EventSection);
		
		LocalTouchEvents = MoveTemp(TouchEvents);
		TouchEvents.Reset();
		LocalMouseEvents = MoveTemp(MouseEvents);
		MouseEvents.Reset();
		
		LocalKeyboardEventTypes = MoveTemp(KeyboardEventTypes);
		KeyboardEventTypes.Reset();
		
		LocalKeyboardEvents = MoveTemp(KeyboardEvents);
		KeyboardEvents.Reset();
	}
	
	for (int Index = 0; Index < LocalMouseEvents.Num(); Index++)
	{
		OnMouseEvent(LocalMouseEvents[Index]);
	}

	for (const FTouchEvent& TouchEvent : LocalTouchEvents)
	{
		OnTouchEvent(TouchEvent);
	}

	// After the events that were queued when high-precision mode ended, so a newer free move wins
	if (bCursorRestorePending)
	{
		bCursorRestorePending = false;
		if (!bHighPrecisionMouse && bPointerLockedSeen)
		{
			// A lock kept for a game-drawn cursor (WasmCursor.cpp) leaves it where mouse look found it; a game that wants it centred sets it
			LockedCursorRemainder = FVector2D::ZeroVector;
		}
		else if (!bHighPrecisionMouse && bFreePointerSeen)
		{
			Cursor->SetPosition(FMath::RoundToInt(FreePointerPosition.X), FMath::RoundToInt(FreePointerPosition.Y));
			MessageHandler->OnMouseMove();
		}
	}
	
	for (int Index = 0; Index < LocalKeyboardEvents.Num(); Index++)
	{
		OnKeyEvent(LocalKeyboardEventTypes[Index], &LocalKeyboardEvents[Index]);
	}
}

// This function runs on the main browser thread, do not synchronously call into any engine data structures, it would not be thread safe.
EM_BOOL FWasmInputInterface::TouchCallbackBrowserThread(int eventType, const EmscriptenTouchEvent *e, void *userData)
{
	const double ScaleX = CanvasPixelsPerCssPixel(false);
	const double ScaleY = CanvasPixelsPerCssPixel(true);
	{
		FScopeLock Lock(&EventSection);
		for (int Index = 0; Index < e->numTouches; ++Index)
		{
			const EmscriptenTouchPoint& Point = e->touches[Index];
			if (!Point.isChanged)
			{
				continue;
			}
			FTouchEvent Event;
			Event.Type = eventType;
			Event.Identifier = Point.identifier;
			Event.X = float(double(Point.targetX) * ScaleX);
			Event.Y = float(double(Point.targetY) * ScaleY);
			TouchEvents.Add(Event);
		}
	}
	// The canvas owns its touches: no scrolling, zooming or emulated mouse events from them
	return EM_TRUE;
}

void FWasmInputInterface::OnTouchEvent(const FTouchEvent& TouchEvent)
{
	const FInputDeviceId DeviceId = IPlatformInputDeviceMapper::Get().GetDefaultInputDevice();
	const FPlatformUserId UserId = IPlatformInputDeviceMapper::Get().GetUserForInputDevice(DeviceId);
	const FVector2D Location(TouchEvent.X, TouchEvent.Y);
	UE_LOGF(LogWasmInput, Verbose, "Touch type %d finger %d at (%.0f, %.0f)", TouchEvent.Type, TouchEvent.Identifier, TouchEvent.X, TouchEvent.Y);

	const int32 Found = TouchSlots.IndexOfByPredicate([&TouchEvent](const FTouchSlot& Slot) { return Slot.bActive && Slot.Identifier == TouchEvent.Identifier; });
	if (TouchEvent.Type == EMSCRIPTEN_EVENT_TOUCHSTART)
	{
		int32 TouchIndex = Found;
		if (TouchIndex == INDEX_NONE)
		{
			TouchIndex = TouchSlots.IndexOfByPredicate([](const FTouchSlot& Slot) { return !Slot.bActive; });
			if (TouchIndex == INDEX_NONE)
			{
				TouchIndex = TouchSlots.AddDefaulted();
			}
			TouchSlots[TouchIndex] = FTouchSlot{ TouchEvent.Identifier, true, false };
		}
		else
		{
			// A repeated start for a finger that is down begins that touch again
			TouchSlots[TouchIndex].bMoved = false;
		}
		MessageHandler->OnTouchStarted(nullptr, Location, TouchEvent.Force, TouchIndex, UserId, DeviceId);
	}
	else if (Found != INDEX_NONE)
	{
		if (TouchEvent.Type == EMSCRIPTEN_EVENT_TOUCHMOVE)
		{
			// The first movement of a touch is its own event, as on the other touch platforms
			if (!TouchSlots[Found].bMoved)
			{
				TouchSlots[Found].bMoved = true;
				MessageHandler->OnTouchFirstMove(Location, TouchEvent.Force, Found, UserId, DeviceId);
			}
			else
			{
				MessageHandler->OnTouchMoved(Location, TouchEvent.Force, Found, UserId, DeviceId);
			}
		}
		else
		{
			// End and cancel both release the finger
			TouchSlots[Found].bActive = false;
			MessageHandler->OnTouchEnded(Location, Found, UserId, DeviceId);
		}
	}
}

void FWasmInputInterface::SetHighPrecisionMouseMode(bool bEnable)
{
	bHighPrecisionMouse = bEnable;
	if (!bEnable)
	{
		bCursorRestorePending = true;
	}
}

void FWasmInputInterface::MoveLockedCursor(const FVector2D& Movement)
{
	// Slate takes whole pixels; the fraction carries to the next move
	LockedCursorRemainder += Movement;
	const int32 MoveX = FMath::TruncToInt(LockedCursorRemainder.X);
	const int32 MoveY = FMath::TruncToInt(LockedCursorRemainder.Y);
	LockedCursorRemainder -= FVector2D(MoveX, MoveY);
	if (MoveX == 0 && MoveY == 0)
	{
		return;
	}
	const FVector2D Position = Cursor->GetPosition();
	int32 X = FMath::RoundToInt(Position.X) + MoveX;
	int32 Y = FMath::RoundToInt(Position.Y) + MoveY;
	if (CanvasSizeSeen.X > 0 && CanvasSizeSeen.Y > 0)
	{
		X = FMath::Clamp(X, 0, CanvasSizeSeen.X - 1);
		Y = FMath::Clamp(Y, 0, CanvasSizeSeen.Y - 1);
	}
	Cursor->SetPosition(X, Y);
	MessageHandler->OnMouseMove();
}


// In browsers, KeyDown events do not carry a "character code" for most characters, but KeyPresses do.
// For WSAD input, we'd like to know the character code of the button press already at KeyDown time, so
// use the following method to interpret it from the event structure already at KeyDown event.
static int InterpretCharCode(int eventType, const EmscriptenKeyboardEvent *keyEvent)
{
	if (eventType == EMSCRIPTEN_EVENT_KEYPRESS && keyEvent->which) return keyEvent->which;
	if (keyEvent->charCode) return keyEvent->charCode;
	if (strlen(keyEvent->key) == 1) return (int)tolower(keyEvent->key[0]);
	if (keyEvent->which) return keyEvent->which;
	return keyEvent->keyCode;
}

// Counts the length of the given UTF8 string in number of characters (and not bytes)
static int NumCharsInUTF8String(const unsigned char *str)
{
	if (!str) return 0;
	int numChars = 0;
	while(*str)
	{
		if ((*str++ & 0xC0) != 0x80) ++numChars; // Skip all continuation bytes
	}
	return numChars;
}

// Converts a single UTF8 encoded character to a 32-bit Unicode codepoint.
static unsigned int Utf8CharToUtf32(const unsigned char *utf8Char)
{
	if (((*utf8Char) & 0x80) == 0) return (unsigned int)*utf8Char;
	if (((*utf8Char) & 0xE0) == 0xC0) return (((unsigned int)utf8Char[0] & 31) << 6) | ((unsigned int)utf8Char[1] & 63);
	if (((*utf8Char) & 0xF0) == 0xE0) return (((unsigned int)utf8Char[0] & 15) << 12) | (((unsigned int)utf8Char[1] & 63) << 6) | ((unsigned int)utf8Char[2] & 63);
	if (((*utf8Char) & 0xF8) == 0xF0) return (((unsigned int)utf8Char[0] & 7) << 18) | (((unsigned int)utf8Char[1] & 63) << 12) | (((unsigned int)utf8Char[2] & 63) << 6) | ((unsigned int)utf8Char[3] & 63);
	if (((*utf8Char) & 0xFC) == 0xF8) return (((unsigned int)utf8Char[0] & 3) << 24) | (((unsigned int)utf8Char[1] & 63) << 18) | (((unsigned int)utf8Char[2] & 63) << 12) | (((unsigned int)utf8Char[3] & 63) << 6) | ((unsigned int)utf8Char[4] & 63);
	return (((unsigned int)utf8Char[0] & 1) << 30) | (((unsigned int)utf8Char[1] & 63) << 24) | (((unsigned int)utf8Char[2] & 63) << 18) | (((unsigned int)utf8Char[3] & 63) << 12) | (((unsigned int)utf8Char[4] & 63) << 6) | ((unsigned int)utf8Char[5] & 63);
}

// Converts a UTF8 encoded string to a UTF32 string.
static void Utf8StringToUtf32(unsigned int *dstUtf32, int maxBytesToWrite, const unsigned char *utf8)
{
	unsigned int *end = dstUtf32 + (maxBytesToWrite - 4)/4;
	if (utf8)
	{
		while(*utf8 && dstUtf32 < end)
		{
			*dstUtf32++ = Utf8CharToUtf32(utf8++);
			while(*utf8 && (*utf8 & 0xC0) == 0x80)
				++utf8; // Skip all continuation bytes
		}
	}
	*dstUtf32 = 0;
}

// This function is called on the main browser thread, and not on the application main thread!
// Therefore do not access any engine data structures in this function.
EM_BOOL FWasmInputInterface::KeyCallbackBrowserThread(int eventType, const EmscriptenKeyboardEvent *e, void *userData)
{
	// Event callback handling is a bit tricky when multithreading is involved. This is because we want to process
	// the actual keyboard event on the game thread, but we also want to choose to suppress some keys
	// from getting the default browser behavior. For example, the Space key should not navigate the page one full
	// page down, and Tab key should not cycle between DOM element focus, (at least not when we are in pointer lock mode)

	// Proxy the input event to the game thread, and decide after that in browser thread whether to suppress the event or not.
	// Allow web page developer to hook into this process, so that they have means to fine tune the behavior without having to rebuild
	// the engine.

	int domPhysicalKeyCode = emscripten_compute_dom_pk_code(e->code);

	EmscriptenPointerlockChangeEvent pointerlockStatus = {};
	emscripten_get_pointerlock_status(&pointerlockStatus);

	EmscriptenFullscreenChangeEvent fullscreenStatus = {};
	emscripten_get_fullscreen_status(&fullscreenStatus);

	// User web pages may have other input elements which should function normally and be able to take keyboard input to enter text etc.
	// Therefore we process keyboard input only if it looks like user is not interacting with other DOM elements on the page.
	bool UECanvasHasFocus = EM_ASM_INT({return document.activeElement === document.body || document.activeElement === Module['canvas']});

	// Let JavaScript page developer hook into keyboard input event handling behavior.
	int processingBehavior = WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_DEFAULT;
	if (processingBehavior == WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_YES) return EM_TRUE;
	if (processingBehavior == WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_NO) return EM_FALSE;
	if (UECanvasHasFocus && processingBehavior != WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_DEFAULT)
	{
		FScopeLock Lock(&EventSection);
		KeyboardEventTypes.Add(eventType);
		KeyboardEvents.Add(*e);

		// Recompute physical key code, if JavaScript developer converted the input event to something else to
		// alter the input structure.
		domPhysicalKeyCode = emscripten_compute_dom_pk_code(e->code);
	}
	if (processingBehavior == WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_YES) return EM_TRUE;
	if (processingBehavior == WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_NO) return EM_FALSE;

	// This is where we decide which keys should be suppressed from getting the default browser event handling behavior.
	// Suppressing a KeyDown also cancels its KeyPress, so most keys are only suppressed on KeyPress.
	// Ctrl/Alt/Meta shortcuts run on KeyDown, so suppress those there, but only when the canvas itself has focus.
	const bool bCanvasFocused = EM_ASM_INT({return document.activeElement === Module['canvas'] ? 1 : 0;}) != 0;
	const bool bGameHasKeyboard = bCanvasFocused || pointerlockStatus.isActive || fullscreenStatus.isFullscreen;
	if (eventType == EMSCRIPTEN_EVENT_KEYDOWN && bGameHasKeyboard)
	{
		// Mac Option and Windows AltGr (reported as Ctrl+Alt) type characters, so they are not shortcuts.
		static const bool bIsMacBrowser = EM_ASM_INT({return /Mac|iPhone|iPad/.test(navigator.platform) ? 1 : 0;}) != 0;
		const bool bAltShortcut = e->altKey && !e->ctrlKey && !bIsMacBrowser;
		const bool bCtrlShortcut = e->ctrlKey && !e->altKey;
		const bool bFunctionKey = e->code[0] == 'F' && e->code[1] >= '0' && e->code[1] <= '9'; // Leave F5, F11, F12 etc. to the browser
		if ((bCtrlShortcut || bAltShortcut || e->metaKey) && !bFunctionKey)
		{
			return EM_TRUE;
		}
	}

	if (eventType == EMSCRIPTEN_EVENT_KEYPRESS)
	{
		if (pointerlockStatus.isActive // If we have pointer lock, take keyboard input exclusively (browser overrides esc key though)
			|| fullscreenStatus.isFullscreen) // If we are in fullscreen mode, also take keyboard input exclusively (browser overrides esc key again)
			return EM_TRUE;

		if (UECanvasHasFocus &&
			(domPhysicalKeyCode == DOM_PK_BACKQUOTE
			|| domPhysicalKeyCode == DOM_PK_SPACE
			|| domPhysicalKeyCode == DOM_PK_ARROW_UP || domPhysicalKeyCode == DOM_PK_NUMPAD_8 // Don't want arrow keys to navigate the page
			|| domPhysicalKeyCode == DOM_PK_ARROW_DOWN || domPhysicalKeyCode == DOM_PK_NUMPAD_2
			|| domPhysicalKeyCode == DOM_PK_ARROW_LEFT || domPhysicalKeyCode == DOM_PK_NUMPAD_4
			|| domPhysicalKeyCode == DOM_PK_ARROW_RIGHT || domPhysicalKeyCode == DOM_PK_NUMPAD_6
			|| e->keyCode == DOM_VK_BACK_SPACE // This would navigate away from page
			|| e->keyCode == DOM_VK_RETURN
			|| e->keyCode == DOM_VK_TAB // This might cycle between active keyboard input elements in the browser
			|| !strcmp(e->key, "'") || !strcmp(e->key, "/"))) // These open up a "Quick find" shortcut on the page
			return EM_TRUE;
	}

	return EM_FALSE;
}

void FWasmInputInterface::OnKeyEvent(int eventType, const EmscriptenKeyboardEvent *keyEvent)
{
	// To test out keyEvent fields in action in your browser, visit
	// https://s3.amazonaws.com/mozilla-games/test_keyboard_codes/test_keyboard_codes.html
	// which is a live compiled build of https://github.com/kripken/emscripten/tree/incoming/tests/test_keyboard_codes.c

	int keyCode = keyEvent->keyCode;
	int CharCode = InterpretCharCode(eventType, keyEvent);
	// @todo wasm: There is no ToUtf16 function yet
//	static_assert(sizeof(TCHAR) == 2, "The line below assumes TCHAR=UTF32");
	TCHAR Character = (TCHAR)Utf8CharToUtf32((unsigned char*)keyEvent->key);
	int domPhysicalKeyCode = emscripten_compute_dom_pk_code(keyEvent->code);

	// Slight hack: The keyEvent->keyCode field from browsers is not quite keyboard layout agnostic,
	// but we want the key above Tab key to always open the developer console, independent of
	// which keyboard layout one is using. The physical key "code" field is layout agnostic, but
	// unfortunately the physical key code values do not correspond with native VK or scan codes.
	// Therefore if we detect the physical key above Tab being pressed, make sure it is explicitly
	// treated as the en-us virtual key (VK) code of DOM_VK_BACK_QUOTE to map to opening the
	// developer console.
	if (domPhysicalKeyCode == DOM_PK_BACKQUOTE)
	{
		keyCode = DOM_VK_BACK_QUOTE;
		CharCode = Character = '`';
	}

	// Browsers report both sides of a modifier with one keyCode and tell them apart only by location.
	if (keyEvent->location == DOM_KEY_LOCATION_RIGHT
		&& (keyCode == DOM_VK_SHIFT || keyCode == DOM_VK_CONTROL || keyCode == DOM_VK_ALT || keyCode == DOM_VK_WIN))
	{
		keyCode += WASM_INPUT_INTERFACE_RIGHT_MODIFIER_KEYCODE_BASE;
	}

	// HACK: trap (') key presses (i.e. do not process this key)
	// Wasm builds crash on assertion failure for some reason.
	if (!strcmp(keyEvent->key, "'")) return;

	// HACK: trap F5 key presses (i.e. do not process this key)
	// browser will reload page -- which can lead to unknown conditions and crashes...
//	if (domPhysicalKeyCode == DOM_PK_F5) return;

	switch(eventType)
	{
	case EMSCRIPTEN_EVENT_KEYDOWN:
		// First send OnKeyDown, and then OnKeyChar(). This is important, as in-game console ignores first character otherwise.
		UE_LOGF(LogWasmInput, Verbose, "KeyDown: keyCode: %d, CharCode: %d, physicalKey: %d, keyEvent->repeat: %ls", keyCode, CharCode, domPhysicalKeyCode, keyEvent->repeat ? TEXT("TRUE") : TEXT("FALSE"));
		MessageHandler->OnKeyDown(keyCode, CharCode, keyEvent->repeat);

		// Eagerly handle some non-printable text input characters in KeyDown, rather than waiting for KeyPress, which manages printable characters.
		if (keyCode == DOM_VK_BACK_SPACE || keyCode == DOM_VK_RETURN || keyCode == DOM_VK_TAB)
		{
			UE_LOGF(LogWasmInput, Verbose, "KeyChar on KeyDown: keyCode: %d, keyEvent->repeat: %ls", keyCode, keyEvent->repeat ? TEXT("TRUE") : TEXT("FALSE"));
			// @todo wasm: Maybe handle each char specially - OnKeyChat should not be taking a KeyCode i think
			MessageHandler->OnKeyChar((TCHAR)keyCode, keyEvent->repeat);
		}
		break;

	case EMSCRIPTEN_EVENT_KEYUP:
		UE_LOGF(LogWasmInput, Verbose, "KeyUp KeyCode: %d, CharCode: %d, physicalKey: %d", keyCode, CharCode, domPhysicalKeyCode);
		MessageHandler->OnKeyUp(keyCode, CharCode, keyEvent->repeat);
		break;

	case EMSCRIPTEN_EVENT_KEYPRESS:
		// keyEvent->key is a UTF8 string containing the textual representation of the key that was pressed.
		// It can be a single printable character, like "c" or "C", but also for non-printable characters,
		// a human readable description of the key, e.g. "Enter", "Backspace" or "Tab". We want to filter out these
		// non-printable characters (pressing Tab should not enter the text "Tab" on console).

		// Heuristic: Assume all printables are represented by a string that has exactly one character, other are control characters.
		if (NumCharsInUTF8String((unsigned char*)keyEvent->key) == 1)
		{
			// @todo wasm: %lc is not handled by our validator
//			UE_LOGF(LogWasmApplication, Verbose, "KeyPress: Character: %lc, keyEvent->repeat: %ls", Character, keyEvent->repeat ? TEXT("TRUE") : TEXT("FALSE"));
			UE_LOGF(LogWasmInput, Verbose, "KeyPress: Character: %c, keyEvent->repeat: %ls", Character, keyEvent->repeat ? TEXT("TRUE") : TEXT("FALSE"));
			MessageHandler->OnKeyChar(Character, keyEvent->repeat);
		}
		else
		{
			// Log out to Verbose channel the key that we are discarding, to help debugging if some important key presses
			// are getting lost based on the above heuristic.
			unsigned int keyUtf32[64];
			Utf8StringToUtf32(keyUtf32, sizeof(keyUtf32), (unsigned char*)keyEvent->key);
			// @todo wasm: There is no ToUtf16 function yet - the print will be wrong
//			static_assert(sizeof(TCHAR) == 4, "The line below assumes TCHAR=UTF32");
			UE_LOGF(LogWasmInput, Verbose, "Ignored KeyChar on KeyPress, since it is a non-printable: key: %ls, keyEvent->repeat: %ls", (TCHAR*)keyUtf32, keyEvent->repeat ? TEXT("TRUE") : TEXT("FALSE"));
		}
		break;
	}
}


// This function runs on the main browser thread, do not synchronously call into any engine data structures, it would not be thread safe.
EM_BOOL FWasmInputInterface::MouseCallbackBrowserThread(int eventType, const EmscriptenMouseEvent *e, void *userData)
{
	// Let JavaScript page developer hook into mouse input event handling behavior.
	int processingBehavior = WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_DEFAULT;

	if (processingBehavior == WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_YES) return EM_TRUE;
	if (processingBehavior == WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_NO) return EM_FALSE;
	if (processingBehavior != WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_DEFAULT)
	{
		EmscriptenPointerlockChangeEvent pointerlockStatus = {};
		emscripten_get_pointerlock_status(&pointerlockStatus);
		const bool bPointerLocked = pointerlockStatus.isActive && strcmp(pointerlockStatus.id, "canvas") == 0;
		if (bPointerLocked != bLastPointerLocked)
		{
			bLastPointerLocked = bPointerLocked;
			bResetRawMouseBaseline = true;
		}

		const double ScaleX = CanvasPixelsPerCssPixel(false);
		const double ScaleY = CanvasPixelsPerCssPixel(true);
		FMouseEvent Event;
		Event.Type = eventType;
		Event.Button = e->button;
		Event.X = float(double(e->targetX) * ScaleX);
		Event.Y = float(double(e->targetY) * ScaleY);
		// Movement stays in CSS pixels, so mouse-look speed doesn't change with the canvas's density
		Event.DX = float(e->movementX);
		Event.DY = float(e->movementY);
		Event.ScaleX = float(ScaleX);
		Event.ScaleY = float(ScaleY);
		Event.CanvasWidth = EM_ASM_INT({ var C = Module['canvas']; return C ? C.width : 0; });
		Event.CanvasHeight = EM_ASM_INT({ var C = Module['canvas']; return C ? C.height : 0; });
		Event.bPointerLocked = bPointerLocked;
		if (eventType == EMSCRIPTEN_EVENT_MOUSEMOVE && bResetRawMouseBaseline)
		{
			bResetRawMouseBaseline = false;
			Event.DX = 0.0f;
			Event.DY = 0.0f;
		}

		FScopeLock Lock(&EventSection);
		MouseEvents.Add(Event);
	}
	if (processingBehavior == WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_YES) return EM_TRUE;
	if (processingBehavior == WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_NO) return EM_FALSE;

	// Any mouse clicks on the client area of the canvas should suppress default browser behavior.
	double w, h;
	emscripten_get_element_css_size("#canvas", &w, &h);

	return (e->canvasX >= 0 && e->canvasY >= 0 && e->canvasX < w && e->canvasY < h);
}

EM_BOOL FWasmInputInterface::MouseEnterCallbackBrowserThread(int eventType, const EmscriptenMouseEvent *e, void *userData)
{
	bResetRawMouseBaseline = true;
	return EM_FALSE;
}

// https://developer.mozilla.org/en-US/docs/Web/API/MouseEvent/button
static EMouseButtons::Type DomMouseButtonToMouseButton(int button)
{
	switch(button)
	{
		case 0: return EMouseButtons::Left;
		case 1: return EMouseButtons::Middle;
		case 2: return EMouseButtons::Right;
		case 3: return EMouseButtons::Thumb01; // Note: Most web browsers don't really send buttons 3/4, but usually hardcode them for navigation.
		case 4: return EMouseButtons::Thumb02;
		default: return EMouseButtons::Invalid;
	}
}

void FWasmInputInterface::OnMouseEvent(const FMouseEvent& MouseEvent)
{
	// In high-precision mode (mouse look) Slate gets only raw movement, and only from moves under the canvas's pointer lock; the
	// cursor stays put, as on Windows. Otherwise the cursor follows the pointer and there is no raw movement
	// Under a lock kept for a game-drawn cursor (WasmCursor.cpp), the cursor moves by the movement and clicks act where it is
	bPointerLockedSeen = MouseEvent.bPointerLocked;
	if (MouseEvent.CanvasWidth > 0 && MouseEvent.CanvasHeight > 0)
	{
		CanvasSizeSeen = FIntPoint(MouseEvent.CanvasWidth, MouseEvent.CanvasHeight);
	}
	if (!MouseEvent.bPointerLocked)
	{
		FreePointerPosition = FVector2D(MouseEvent.X, MouseEvent.Y);
		bFreePointerSeen = true;
	}

	switch (MouseEvent.Type)
	{
	case EMSCRIPTEN_EVENT_MOUSEDOWN:
	case EMSCRIPTEN_EVENT_MOUSEUP:
		{
			if (!bHighPrecisionMouse && !MouseEvent.bPointerLocked)
			{
				Cursor->SetPosition(FMath::RoundToInt(MouseEvent.X), FMath::RoundToInt(MouseEvent.Y));
			}
			const FVector2D Position = MouseEvent.bPointerLocked ? Cursor->GetPosition() : FVector2D(MouseEvent.X, MouseEvent.Y);
			const EMouseButtons::Type Button = DomMouseButtonToMouseButton(MouseEvent.Button);
			if (MouseEvent.Type == EMSCRIPTEN_EVENT_MOUSEDOWN)
			{
				MessageHandler->OnMouseDown(nullptr, Button, Position);
			}
			else
			{
				MessageHandler->OnMouseUp(Button, Position);
			}
			UE_LOGF(LogWasmInput, Verbose, "MouseButton %ls ID:%d", MouseEvent.Type == EMSCRIPTEN_EVENT_MOUSEDOWN ? TEXT("Down") : TEXT("Up"), Button);
		}
		break;

	case EMSCRIPTEN_EVENT_MOUSEMOVE:
		if (bHighPrecisionMouse)
		{
			if (MouseEvent.bPointerLocked && (MouseEvent.DX != 0.0f || MouseEvent.DY != 0.0f))
			{
				MessageHandler->OnRawMouseMove(FMath::RoundToInt(MouseEvent.DX), FMath::RoundToInt(MouseEvent.DY));
			}
		}
		else if (MouseEvent.bPointerLocked)
		{
			// The game-drawn cursor follows the mouse as the system cursor would, so its movement is in canvas pixels
			if (MouseEvent.DX != 0.0f || MouseEvent.DY != 0.0f)
			{
				MoveLockedCursor(FVector2D(MouseEvent.DX * MouseEvent.ScaleX, MouseEvent.DY * MouseEvent.ScaleY));
			}
		}
		else
		{
			Cursor->SetPosition(FMath::RoundToInt(MouseEvent.X), FMath::RoundToInt(MouseEvent.Y));
			MessageHandler->OnMouseMove();
		}
		break;

	case EMSCRIPTEN_EVENT_WHEEL:
		OnWheelEvent(MouseEvent);
		break;
	}
}



// This function runs on the main browser thread, do not synchronously call into any engine data structures, it would not be thread safe.
EM_BOOL FWasmInputInterface::WheelCallbackBrowserThread(int eventType, const EmscriptenWheelEvent *e, void *userData)
{
	// Let JavaScript page developer hook into mouse wheel input event handling behavior.
	int processingBehavior = EM_ASM_INT({ if (Module['ueWheelEvent']) { return Module['ueWheelEvent']($0, $1, $2, $3, $4, $5, $6, $7); }}, eventType, e->mouse.canvasX, e->mouse.canvasY, e->mouse.button, e->mouse.buttons, e->deltaX, e->deltaY, e);
	if (processingBehavior == WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_YES) return EM_TRUE;
	if (processingBehavior == WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_NO) return EM_FALSE;

	EmscriptenPointerlockChangeEvent pointerlockStatus = {};
	emscripten_get_pointerlock_status(&pointerlockStatus);

	if (processingBehavior != WASM_INPUT_EVENT_DISCARD_SUPPRESS_ACTION_DEFAULT)
	{
		// Queued with the mouse events so the game thread sees wheel, moves and clicks in browser order
		const double ScaleX = CanvasPixelsPerCssPixel(false);
		const double ScaleY = CanvasPixelsPerCssPixel(true);
		FMouseEvent Event;
		Event.Type = eventType;
		Event.X = float(double(e->mouse.targetX) * ScaleX);
		Event.Y = float(double(e->mouse.targetY) * ScaleY);
		Event.bPointerLocked = pointerlockStatus.isActive && strcmp(pointerlockStatus.id, "canvas") == 0;
		// One notch: 100 pixels (Chrome's DOM_DELTA_PIXEL step), 3 lines or one page; up is positive in UE
		const double Notches = e->deltaMode == DOM_DELTA_PIXEL ? e->deltaY / 100.0 : (e->deltaMode == DOM_DELTA_LINE ? e->deltaY / 3.0 : e->deltaY);
		Event.WheelDelta = float(-Notches);

		FScopeLock Lock(&EventSection);
		MouseEvents.Add(Event);
	}
	if (processingBehavior == WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_YES) return EM_TRUE;
	if (processingBehavior == WASM_INPUT_EVENT_PROCESS_SUPPRESS_ACTION_NO) return EM_FALSE;

	double w, h;
	emscripten_get_element_css_size("#canvas", &w, &h);

	// If one scrolls the mouse wheel on top of the canvas, or if pointer lock is active, wheel
	// should not scroll the page.
	return pointerlockStatus.isActive || (!pointerlockStatus.isActive && e->mouse.canvasX >= 0 && e->mouse.canvasY >= 0 && e->mouse.canvasX < w && e->mouse.canvasY < h);
}


void FWasmInputInterface::OnWheelEvent(const FMouseEvent& WheelEvent)
{
	// Under pointer lock the wheel acts where the cursor is, as clicks do
	const FVector2D Position = WheelEvent.bPointerLocked ? Cursor->GetPosition() : FVector2D(WheelEvent.X, WheelEvent.Y);
	MessageHandler->OnMouseWheel(WheelEvent.WheelDelta, Position);
	UE_LOGF(LogWasmInput, Verbose, "MouseWheel Delta=%f", WheelEvent.WheelDelta);
}







// Browser thread: the Gamepad API's snapshot lives there and is refreshed only by emscripten_sample_gamepad_data
void FWasmInputInterface::SampleGamepadsBrowserThread(void* UserData)
{
	static FGamepadSample Sample;
	FMemory::Memzero(Sample);

	// Chrome serves pads to a visible page without focus, so from behind another window they would still drive the game
	const bool bPageHasFocus = EM_ASM_INT({ return document.hasFocus() ? 1 : 0; }) != 0;
	if (bPageHasFocus && emscripten_sample_gamepad_data() == EMSCRIPTEN_RESULT_SUCCESS)
	{
		const int32 NumPads = FMath::Min(emscripten_get_num_gamepads(), WASM_INPUT_INTERFACE_MAX_CONTROLLERS);
		for (int32 PadIndex = 0; PadIndex < NumPads; ++PadIndex)
		{
			Sample.bLive[PadIndex] = emscripten_get_gamepad_status(PadIndex, &Sample.Pads[PadIndex]) == EMSCRIPTEN_RESULT_SUCCESS
				&& Sample.Pads[PadIndex].connected;
		}
	}

	FScopeLock Lock(&EventSection);
	GamepadSample = Sample;
}

void FWasmInputInterface::SendControllerEvents()
{
#if ENABLE_WEBGPU_DEVTOOLS
	return;
#endif

	static FGamepadSample Sample;
	{
		FScopeLock Lock(&EventSection);
		Sample = GamepadSample;
	}

	const double CurrentTime = FPlatformTime::Seconds();
	const float RepeatDelta = 0.2f;
	const FGamepadKeyNames::Type* AxisMapping = GetAxisMapping();
	const FGamepadKeyNames::Type* ButtonMapping = GetButtonMapping();

	for (int32 PadIndex = 0; PadIndex < WASM_INPUT_INTERFACE_MAX_CONTROLLERS; ++PadIndex)
	{
		// A pad that is unplugged, or read while the page has no focus, reads as idle: what it held is released
		EmscriptenGamepadEvent& Pad = Sample.Pads[PadIndex];
		if (!Sample.bLive[PadIndex])
		{
			FMemory::Memzero(Pad);
		}
		EmscriptenGamepadEvent& PrevPad = PrevGamePadState[PadIndex];
		if (!Pad.connected && !PrevPad.connected)
		{
			continue;
		}

		const FInputDeviceId DeviceId = FInputDeviceId::CreateFromInternalId(PadIndex);
		const FPlatformUserId UserId = IPlatformInputDeviceMapper::Get().GetUserForInputDevice(DeviceId);

		for (int32 AxisIndex = 0; AxisIndex < AxisMappingCap; ++AxisIndex)
		{
			if (Pad.axis[AxisIndex] != PrevPad.axis[AxisIndex])
			{
				MessageHandler->OnControllerAnalog(AxisMapping[AxisIndex], UserId, DeviceId, (float)Reversed[AxisIndex] * (float)Pad.axis[AxisIndex]);
			}
		}

		const bool bBecameLive = Pad.connected && !PrevPad.connected;
		for (int32 ButtonIndex = 0; ButtonIndex < WASM_INPUT_INTERFACE_BUTTON_MAPPING_CAP; ++ButtonIndex)
		{
			// A button already down when the pad comes back (focus regained, plugged in) waits for its release, so it is no new press
			bool& bWaits = bButtonWaitsForRelease[PadIndex][ButtonIndex];
			bWaits = Pad.digitalButton[ButtonIndex] && (bWaits || bBecameLive);
			const bool bDown = Pad.digitalButton[ButtonIndex] && !bWaits;
			const bool bWasDown = PrevPad.digitalButton[ButtonIndex];
			Pad.digitalButton[ButtonIndex] = bDown;

			if (bDown && !bWasDown)
			{
				MessageHandler->OnControllerButtonPressed(ButtonMapping[ButtonIndex], UserId, DeviceId, false);
				LastPressedTime[PadIndex][ButtonIndex] = CurrentTime;
			}
			else if (!bDown && bWasDown)
			{
				MessageHandler->OnControllerButtonReleased(ButtonMapping[ButtonIndex], UserId, DeviceId, false);
			}
			else if (bDown && CurrentTime - LastPressedTime[PadIndex][ButtonIndex] > RepeatDelta)
			{
				MessageHandler->OnControllerButtonPressed(ButtonMapping[ButtonIndex], UserId, DeviceId, true);
				LastPressedTime[PadIndex][ButtonIndex] = CurrentTime;
			}
		}

		PrevPad = Pad;
	}
}
