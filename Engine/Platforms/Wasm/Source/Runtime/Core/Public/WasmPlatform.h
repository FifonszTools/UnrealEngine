// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*================================================================================
	WasmPlatform.h: Setup for the Wasm platform
==================================================================================*/

#pragma once

// HEADER_UNIT_SKIP - Not included directly

//#include "Misc/Build.h"
#include "Clang/ClangPlatform.h"
#include "WasmAssertionMacros.h"

/**
 * Wasm specific types
 **/
struct FWasmTypes : public FGenericPlatformTypes
{
	typedef unsigned long					SIZE_T;
	typedef long							SSIZE_T;
	// Emscripten uses the musl libc implementation, where NULL is defined as '0L', which is of type long.
	typedef long							TYPE_OF_NULL;
	typedef char16_t						WIDECHAR;
	typedef WIDECHAR						TCHAR;
};
using FPlatformTypes = FWasmTypes;

// Platform defines, overrides from the default
#define PLATFORM_DESKTOP									0
#define PLATFORM_LITTLE_ENDIAN								1
#define PLATFORM_SUPPORTS_PRAGMA_PACK						1
#define PLATFORM_HAS_BSD_TIME								1
#define PLATFORM_MAX_FILEPATH_LENGTH_DEPRECATED				PATH_MAX
#define PLATFORM_TCHAR_IS_CHAR16							1
#define PLATFORM_WCHAR_IS_4_BYTES							1
#define PLATFORM_USE_GENERIC_STRING_IMPLEMENTATION			1
#define PLATFORM_COMPILER_HAS_IF_CONSTEXPR					0
#define PLATFORM_COMPILER_HAS_FLOAT_CONTROL_PRAGMA			0	// no strict floating point on wasm
#define PLATFORM_HAS_BSD_SOCKETS							1
#define PLATFORM_HAS_BSD_SOCKET_FEATURE_MSG_DONTWAIT		1
#define PLATFORM_HAS_BSD_SOCKET_FEATURE_GETHOSTNAME			1
#define PLATFORM_HAS_NO_EPROCLIM							1
#define PLATFORM_SUPPORTS_TEXTURE_STREAMING					1
#define PLATFORM_REQUIRES_FILESERVER						1
#define PLATFORM_SUPPORTS_TBB								0
#define PLATFORM_USES_ES2									1
#define PLATFORM_BUILTIN_VERTEX_HALF_FLOAT					0
#define PLATFORM_SUPPORTS_STACK_SYMBOLS						1
#define PLATFORM_USE_FULL_TASK_GRAPH						0
#define PLATFORM_SUPPORTS_LLM								0
// FMallocAnsi blocks are plain malloc blocks, so memory from either side may be freed by the other
#define PLATFORM_USE_ANSI_POSIX_MALLOC						1
// The C allocator is thread-safe; an engine mutex around it would run proxied work re-entrantly while it blocks the browser main thread
#define PLATFORM_IS_ANSI_MALLOC_THREADSAFE					1
#define PLATFORM_SUPPORTS_MIMALLOC							1
#define PLATFORM_SUPPORTS_OPUS_CODEC						0
#define PLATFORM_SUPPORTS_VORBIS_CODEC						0
#define PLATFORM_HAS_FPlatformVirtualMemoryBlock			1
// A virtual reservation is committed linear memory
#define UE_AUDIO_BUFFER_ROW_RESERVE_MB_PER_SIZE				1
#define USE_NAIVE_TLockFreeFixedSizeAllocator_TLSCacheBase	1
#define PLATFORM_SUPPORTS_GEOMETRY_SHADERS					0

#ifndef PLATFORM_ENABLE_VECTORINTRINSICS
#define PLATFORM_ENABLE_VECTORINTRINSICS					1
#endif
#define PLATFORM_SUPPORTS_VECTOR_CONTROL_REGISTERS			0
#define PLATFORM_USE_SSE2_FOR_THREAD_YIELD					1
#ifdef __SSE4_1__ 
#define UE_PLATFORM_MATH_USE_SSE4_1							1
#endif
#ifdef __AVX__
#define UE_PLATFORM_MATH_USE_AVX							1
#endif
// defined in WasmToolchain.cs if we turn on neon
//#define PLATFORM_ENABLE_VECTORINTRINSICS_NEON				1

#define UE_ARCH_NAME										Wasm64

#ifndef ENABLE_WEBGPU_DEVTOOLS
#define ENABLE_WEBGPU_DEVTOOLS								0
#endif



// we need to check the stack cookie otherwise this will not result in an error. with the cookie call,
// a callstack will be logged out in the JS console
#define UE_FORCE_CRASH_AT_OFFSET(x) *(int32 *)x = 123; EM_ASM(checkStackCookie())



// Ensure we can use this builtin - seems to be present on Clang 9, GCC 11 and MSVC 19.26,
// but gives spurious "non-void function 'BitCast' should return a value" errors on some
// Mac and Android toolchains when building PCHs, so avoid those.
#undef PLATFORM_COMPILER_SUPPORTS_BUILTIN_BITCAST
#define PLATFORM_COMPILER_SUPPORTS_BUILTIN_BITCAST (__clang_major__ >= 13)

#define PLATFORM_BREAK() \
	[] () -> void \
	{ \
			emscripten_log(255, "Debug breakpoint!"); \
			EM_ASM( \
				var callstack = new Error; \
				throw callstack.stack; \
			); \
	} ()

// Always built with -pthread; -nothreading is a runtime choice (FGenericPlatformProcess::SupportsMultithreading)
#define PLATFORM_USE_PTHREADS								1
#define PLATFORM_RHITHREAD_DEFAULT_BYPASS					0
#define PLATFORM_SUPPORTS_EARLY_MOVIE_PLAYBACK				1

// Function type macros.
#define FORCEINLINE								inline __attribute__((__always_inline__))	/* Force code to be inline */
#define FORCENOINLINE							__attribute__((noinline))					/* Force code to NOT be inline */
#define FUNCTION_CHECK_RETURN_END				__attribute__ ((warn_unused_result))		/* Warn that callers should not ignore the return value. */
#define FUNCTION_NO_RETURN_END					__attribute__ ((noreturn))					/* Indicate that the function never returns. */

// Optimization macros
#define PRAGMA_DISABLE_OPTIMIZATION_ACTUAL		_Pragma("clang optimize off")
#define PRAGMA_ENABLE_OPTIMIZATION_ACTUAL		_Pragma("clang optimize on")

#define ABSTRACT								abstract

// Alignment.
#define GCC_PACK(n)								__attribute__((packed,aligned(n)))
#define GCC_ALIGN(n)							__attribute__((aligned(n)))
#define RENDERCORE_ATTRIBUTE_UNALIGNED			GCC_ALIGN(1)

// Operator new/delete handling.
// operator new/delete operators
// As of 10.9 we need to use _NOEXCEPT & cxx_noexcept compatible definitions
#if __has_feature(cxx_noexcept)
#define OPERATOR_NEW_THROW_SPEC
#else
#define OPERATOR_NEW_THROW_SPEC					throw (std::bad_alloc)
#endif
#define OPERATOR_DELETE_THROW_SPEC				noexcept
#define OPERATOR_NEW_NOTHROW_SPEC				noexcept
#define OPERATOR_DELETE_NOTHROW_SPEC			noexcept


#define MAXUINT8								((uint8)~((uint8)0))
#define WASM_MAX_PATH							1024
