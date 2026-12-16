// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WasmCursor.h"

THIRD_PARTY_INCLUDES_START
#include <emscripten/emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
THIRD_PARTY_INCLUDES_END

// Mode 0: hidden, 1: system, 2: Slate draws it. A hidden cursor shows again once the lock ends, so the user can reach the page;
// a lock kept for a Slate cursor (pointer-capture.ts) is released when the game shows the system cursor, which a lock hides.
EM_JS(void, WasmCursor_SetCanvasCursorMode, (int Mode), {
	var Canvas = (typeof Module !== "undefined") ? Module["canvas"] : null;
	if (!Canvas) { return; }
	Canvas.ueCursorMode = Mode;
	if (!Canvas.ueCursorWatch) {
		Canvas.ueCursorWatch = function() {
			var Locked = document.pointerLockElement === Canvas;
			if (!Locked) { Canvas.ueCursorKept = false; }
			if (Locked && Canvas.ueCursorKept && Canvas.ueCursorMode === 1) { Canvas.ueCursorKept = false; document.exitPointerLock(); }
			Canvas.style.cursor = (Locked || Canvas.ueCursorMode === 2) ? "none" : "";
		};
		document.addEventListener("pointerlockchange", Canvas.ueCursorWatch);
	}
	Canvas.ueCursorWatch();
});

FWasmCursor::FWasmCursor()
{
	CursorStatus = true;
	LockStatus = false;

	// Set the default cursor
	SetType( EMouseCursor::Default );
}


FWasmCursor::~FWasmCursor()
{
}

FVector2D FWasmCursor::GetPosition() const
{
	return Position;
}

void FWasmCursor::SetPosition( const int32 X, const int32 Y )
{
	Position.Set(X, Y);
}

void FWasmCursor::SetType( const EMouseCursor::Type InNewCursor )
{
	CurrentType = InNewCursor;

	// TODO: use .css to correctly change cursor types in javascript. 
	if ( InNewCursor == EMouseCursor::None)
		CursorStatus = false; 
	else 
		CursorStatus  = true; 

	Apply();
}

void FWasmCursor::GetSize( int32& Width, int32& Height ) const
{
	Width = 16;
	Height = 16;
}

void FWasmCursor::Show( bool bShow )
{
	CursorStatus = bShow;
	Apply();
}

void FWasmCursor::Apply()
{
	const int32 Mode = !CursorStatus ? 0 : (CurrentType == EMouseCursor::Custom ? 2 : 1);
	if (Mode == AppliedMode)
	{
		return;
	}
	AppliedMode = Mode;
	emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
		[](void* Arg) { WasmCursor_SetCanvasCursorMode(int(UPTRINT(Arg))); }, reinterpret_cast<void*>(UPTRINT(Mode)));
}

void FWasmCursor::Lock( const RECT* const Bounds )
{
	if(Bounds == NULL)
	{
		LockStatus = false;
	}
	else
	{
		LockStatus = true; 
	}
}
