// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif
void* RadMalloc(size_t Size);
void* RadRealloc(void* Pointer, size_t Size);
void RadFree(void* Pointer);
char* RadStrDup(const char* String);
size_t RadLcgNext();
void RadAssertFailed(const char* File, int Line, const char* Expression, const char* Format, ...);
#ifdef __cplusplus
}
#endif

#define RAD_COMMON_MALLOC(Size) RadMalloc(Size)
#define RAD_COMMON_REALLOC(Pointer, Size) RadRealloc(Pointer, Size)
#define RAD_COMMON_FREE(Pointer) RadFree(Pointer)
#define RAD_COMMON_STRDUP(String) RadStrDup(String)
#define RAD_LCG_NEXT() RadLcgNext()

#define RAD_COMMON_ASSERT(expr) \
	do { if (!(expr)) { RadAssertFailed(__FILE__, __LINE__, #expr, ""); } } while (0)
#define RAD_COMMON_ASSERTF(expr, fmt, ...) \
	do { if (!(expr)) { RadAssertFailed(__FILE__, __LINE__, #expr, fmt, ##__VA_ARGS__); } } while (0)

// Unreal's x64 minimum spec includes SSE 4.2 - so force usage on x86-64
#if defined(__SSE4_2__) || (defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC))
#define PREPROCESSOR_USE_SSE4_2 1
#endif
