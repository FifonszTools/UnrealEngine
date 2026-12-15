// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


/*=============================================================================================
	WasmMisc.h: Wasm platform misc functions
==============================================================================================*/

#pragma once
#include "GenericPlatform/GenericPlatformMisc.h"
#include "CoreTypes.h"
#include "WasmDebugLogging.h"
#include "WasmSystemIncludes.h"
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>

#define UE_DEBUG_BREAK_IMPL() PLATFORM_BREAK()

// If Tracing is not enabled, replace them with no-ops.
#ifndef __EMSCRIPTEN_TRACING__

#define emscripten_trace_close() ((void)0))
#define emscripten_trace_enter_context(ctx) ((void)0))
#define emscripten_trace_exit_context() ((void)0))
#define emscripten_trace_record_frame_end() ((void)0))
#define emscripten_trace_record_frame_start() ((void)0))
#define emscripten_trace_report_memory_layout() ((void)0))
#define emscripten_trace_report_off_heap_data() ((void)0))

#endif // __EMSCRIPTEN_TRACING__

/**
 * Wasm implementation of the misc OS functions
 */
struct CORE_API FWasmMisc : public FGenericPlatformMisc
{
	static void PlatformInit();
	static const TCHAR* GetPlatformFeaturesModuleName();
	static FString GetDefaultLocale();
	static EAppReturnType::Type MessageBoxExt( EAppMsgType::Type MsgType, const TCHAR* Text, const TCHAR* Caption );
	AUTORTFM_OPEN static void GetSecureRandomBytes(void* Dest, SIZE_T Size);

	inline static int32 GetMaxPathLength()
	{
		return WASM_MAX_PATH;
	}

	static bool GetUseVirtualJoysticks()
	{
		return false;
	}

	inline static void Prefetch(const void* Ptr)
	{
		// @todo Wasm: implement this
	}
	inline static void Prefetch(const void* Ptr, int32 Offset)
	{
		// @todo Wasm: implement this
	}
	inline static void PrefetchBlock(const void* Ptr)
	{
		Prefetch(Ptr);
	}

	inline static void PrefetchBlock(const void* Ptr, int32 NumBytes)
	{
		// Use compile-time PLATFORM_CACHE_LINE_SIZE to avoid having to load a value before issuing prefetch instructions
		for (int32 Line = 0, NumLines = (NumBytes + PLATFORM_CACHE_LINE_SIZE - 1) / PLATFORM_CACHE_LINE_SIZE; Line < NumLines; ++Line)
		{
			Prefetch(Ptr, Line * PLATFORM_CACHE_LINE_SIZE);
		}
	}

	inline static int32 NumberOfCores()
	{
		return 4;
	}

	// Every pthread is a Worker from the fixed PTHREAD_POOL_SIZE pool and costs its own memory, so keep the pools small
	static int32 NumberOfWorkerThreadsToSpawn()
	{
		return 1;
	}

	static int32 NumberOfIOWorkerThreadsToSpawn()
	{
		return 1;
	}

	static bool AllowThreadHeartBeat()
	{
		return false;
	}

	inline static void MemoryBarrier()
	{
		emscripten_atomic_fence();
	}

	/** Return true if a debugger is present */
	inline static bool IsDebuggerPresent()
	{
		// A failed ensure logs and carries on, as on other platforms; a debug break throws and ends the thread
		return false;
	}

	static bool ShouldDisplayTouchInterfaceOnFakingTouchEvents()
	{
		return false;
	}

	/** True when the browser reports a touch screen (navigator.maxTouchPoints), read once on the main browser thread */
	static bool SupportsTouchInput()
	{
		static const bool bSupportsTouch = MAIN_THREAD_EM_ASM_INT({ return (navigator.maxTouchPoints > 0) ? 1 : 0; }) != 0;
		return bSupportsTouch;
	}

	static bool DesktopTouchScreen()
	{
		return true;
	}

	static bool FullscreenSameAsWindowedFullscreen()
	{
		return true;
	}

	static bool AllowLocalCaching()
	{
		return true;
	}

	static const TCHAR* GetNullRHIShaderFormat()
	{
		return TEXT("SF_WEBGPU_MOBILE");
	}

	static void LocalPrint(const TCHAR* Str);
};

typedef FWasmMisc FPlatformMisc;
