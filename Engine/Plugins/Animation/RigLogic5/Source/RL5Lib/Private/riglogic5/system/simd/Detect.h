// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The runtime-detection gate: trimd/CPUFeatures.h (reached through <trimd/TRiMD.h>) chooses its inline
// getCPUFeatures() body by TRIMD_ENABLE_RUNTIME_FEATURE_DETECTION where it is first parsed (CPUID probe vs an
// all-false stub), so the gate is set here, ahead of every trimd include, and holds whether this header is reached via
// SIMD.h or on its own.
#ifndef RL5_DISABLE_RUNTIME_FEATURE_DETECTION
    #ifndef TRIMD_ENABLE_RUNTIME_FEATURE_DETECTION
        #define TRIMD_ENABLE_RUNTIME_FEATURE_DETECTION
    #endif  // TRIMD_ENABLE_RUNTIME_FEATURE_DETECTION
#endif      // RL5_DISABLE_RUNTIME_FEATURE_DETECTION

#include "riglogic5/system/simd/Macros.h"
#include "trimd/Platform.h"

// On x86 a kernel TU's target region (trimd/Platform.h, composed from the knobs Macros.h derives) elevates it to any
// set and feature the compiler has, whatever the command line, so autodetection answers yes to each of them there.
// TRIMD_HAS_TARGET_REGIONS is a fact of the compiler alone and every TU resolves alike; TRIMD_HAS_* reports a
// region TU's declared set as well and would resolve its TU differently from the rest. Elsewhere, and on a compiler
// without regions, the TU's predefines decide.
#if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_REGIONS)
    #define RL5_X86_REGIONS 1
#endif

#if defined(RL5_AUTODETECT_SSE) && !defined(RL5_BUILD_WITH_SSE)
    #if defined(TRIMD_HAS_SSE) || defined(RL5_X86_REGIONS)
        #define RL5_BUILD_WITH_SSE 1
    #endif
#endif  // RL5_AUTODETECT_SSE

#if defined(RL5_AUTODETECT_AVX) && !defined(RL5_BUILD_WITH_AVX)
    #if defined(TRIMD_HAS_AVX) || defined(RL5_X86_REGIONS)
        #define RL5_BUILD_WITH_AVX 1
    #endif
#endif  // RL5_AUTODETECT_AVX

#if defined(RL5_AUTODETECT_AVX2) && !defined(RL5_BUILD_WITH_AVX2)
    #if defined(TRIMD_HAS_AVX2) || defined(RL5_X86_REGIONS)
        #define RL5_BUILD_WITH_AVX2 1
    #endif
#endif  // RL5_AUTODETECT_AVX2

#if defined(RL5_AUTODETECT_AVX512) && !defined(RL5_BUILD_WITH_AVX512)
    #if defined(TRIMD_HAS_AVX512) || defined(RL5_X86_REGIONS)
        #define RL5_BUILD_WITH_AVX512 1
    #endif
#endif  // RL5_AUTODETECT_AVX512

#if defined(RL5_AUTODETECT_FMA) && !defined(RL5_BUILD_WITH_FMA)
    #if defined(TRIMD_HAS_FMA) || defined(RL5_X86_REGIONS)
        #define RL5_BUILD_WITH_FMA 1
    #endif
#endif  // RL5_AUTODETECT_FMA

// Half floats under any x86 set the build has, built or detected: the set's region TUs declare the F16C conversion with
// the set, and the dispatch requires it of the CPU only through this define.
#if defined(RL5_AUTODETECT_HALF_FLOATS) && !defined(RL5_BUILD_WITH_HALF_FLOATS) &&                                               \
    (defined(RL5_BUILD_WITH_SSE) || defined(RL5_BUILD_WITH_AVX) || defined(RL5_BUILD_WITH_AVX512)) &&                            \
    (defined(TRIMD_HAS_F16C) || defined(RL5_X86_REGIONS))
    #define RL5_BUILD_WITH_HALF_FLOATS 1
#endif  // RL5_AUTODETECT_HALF_FLOATS

#if defined(RL5_AUTODETECT_NEON) && !defined(RL5_BUILD_WITH_NEON)
    #if defined(TRIMD_HAS_NEON)
        #define RL5_BUILD_WITH_NEON 1
        #if defined(RL5_AUTODETECT_HALF_FLOATS) && !defined(RL5_BUILD_WITH_HALF_FLOATS) && defined(TRIMD_HAS_NEON_FP16_CONVERSION)
            #define RL5_BUILD_WITH_HALF_FLOATS 1
        #endif
    #endif
#endif  // RL5_AUTODETECT_NEON
