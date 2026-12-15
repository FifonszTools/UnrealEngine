// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Sole entry point to trimd: the TRIMD_* configuration is derived from RL5_* here (a set TU's region knobs in Macros.h,
// ahead of trimd/Platform.h), so a TU reaching trimd any other way compiles it differently. Detect.h (runtime-detection
// gate) and Macros.h (the per-TU carriers) are the only other sanctioned trimd includes, and both are safe to reach
// first.
#include "riglogic5/system/simd/Detect.h"

#include <cstddef>
#include <type_traits>

#if defined(RL5_BUILD_WITH_AVX512)
    #if defined(RL5_BUILD_WITH_HALF_FLOATS) && !defined(TRIMD_ENABLE_F16C)
        #define TRIMD_ENABLE_F16C
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #if !defined(TRIMD_ENABLE_AVX512)
        #define TRIMD_ENABLE_AVX512
    #endif
    #if !defined(TRIMD_ENABLE_AVX)
        #define TRIMD_ENABLE_AVX
    #endif
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
#endif  // RL5_BUILD_WITH_AVX512

#if defined(RL5_BUILD_WITH_AVX2)
    #if defined(RL5_BUILD_WITH_HALF_FLOATS) && !defined(TRIMD_ENABLE_F16C)
        #define TRIMD_ENABLE_F16C
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #if !defined(TRIMD_ENABLE_AVX)
        #define TRIMD_ENABLE_AVX
    #endif
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
#endif  // RL5_BUILD_WITH_AVX2

#if defined(RL5_BUILD_WITH_AVX)
    #if defined(RL5_BUILD_WITH_HALF_FLOATS) && !defined(TRIMD_ENABLE_F16C)
        #define TRIMD_ENABLE_F16C
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #if !defined(TRIMD_ENABLE_AVX)
        #define TRIMD_ENABLE_AVX
    #endif
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
#endif  // RL5_BUILD_WITH_AVX

#if defined(RL5_BUILD_WITH_SSE)
    #if defined(RL5_BUILD_WITH_HALF_FLOATS) && !defined(TRIMD_ENABLE_F16C)
        #define TRIMD_ENABLE_F16C
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
#endif  // RL5_BUILD_WITH_SSE

#if defined(RL5_BUILD_WITH_NEON)
    #if defined(RL5_BUILD_WITH_HALF_FLOATS) && !defined(TRIMD_ENABLE_NEON_FP16)
        #define TRIMD_ENABLE_NEON_FP16
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #if !defined(TRIMD_ENABLE_NEON)
        #define TRIMD_ENABLE_NEON
    #endif
#endif  // RL5_BUILD_WITH_NEON

// FMA is the TU's target's, not the build's: a region TU takes the knob from Macros.h, and a command line whose target
// has FMA enables trimd's fused fma, which the Fast kernels' accumulate requests, with or without the option.
#if defined(TRIMD_HAS_FMA) && !defined(TRIMD_ENABLE_FMA)
    #define TRIMD_ENABLE_FMA
#endif  // TRIMD_HAS_FMA

#include "riglogic5/system/simd/Macros.h"

#include <trimd/TRiMD.h>

namespace rl5 {

// trimd's scalar vector, which loads floats alone (no half-float arm over it).
template<typename TVec>
struct IsScalarVec : std::false_type {};

template<typename T, trimd::FPModel TM, typename TMeta>
struct IsScalarVec<trimd::scalar::T128<T, TM, TMeta>> : std::true_type {};

template<typename TVec>
struct IsNEONVec : std::false_type {};

#ifdef RL5_BUILD_WITH_NEON
template<trimd::FPModel TM, std::size_t Lanes, typename TMeta>
struct IsNEONVec<trimd::neon::TF128<TM, Lanes, TMeta>> : std::true_type {};
#endif  // RL5_BUILD_WITH_NEON

}  // namespace rl5
