// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ProfilingDebugging/CpuProfilerTrace.h"

#ifndef ENABLE_TEDS_PROFILING_MACROS
#define ENABLE_TEDS_PROFILING_MACROS 1
#endif

#if ENABLE_TEDS_PROFILING_MACROS

#define TEDS_EVENT_PREFIX TEXT("[TEDS] ")
// Scoped event which prefixes the string literal with "[TEDS] " for consistent filtering
#define TEDS_EVENT_SCOPE(StrLiteral) TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEDS_EVENT_PREFIX StrLiteral)
// Scoped event for a name only known at run time. Costs a name lookup per scope, so prefer TEDS_EVENT_SCOPE where the name is fixed.
#define TEDS_EVENT_SCOPE_TEXT(Name) TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(Name)

#else

#define TEDS_EVENT_SCOPE(StrLiteral) do {} while(false)
#define TEDS_EVENT_SCOPE_TEXT(Name) do {} while(false)

#endif