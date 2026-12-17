// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The two per-TU carriers of a kernel's codegen, TRiMD's scoped FP-model pragmas (TRIMD_PRECISE_FP_BEGIN/END,
// TRIMD_FAST_FP_BEGIN/END) and its instruction-set target regions (TRIMD_TARGET_<ISA>_BEGIN/END): no build system flag
// takes part, so a build without this tree's CMake (UE) compiles the same arms over the same instruction sets. A kernel
// TU of a vector set declares its region, `#define TRIMD_TARGET_REGION_<SSE|AVX|AVX512|NEON>`, includes this header
// first and opens its model region right after it, before every other include, so trimd, tdm and the kernel templates
// are parsed inside: MSVC inlines an inline body into a float_control region only when it parsed the body inside that
// region (parsed outside, every vector load and every tdm conversion becomes a call and the kernel fuses nothing),
// Clang applies the pragmas where a template is parsed, gcc where a function is defined. Inside the model region the
// TU includes <algorithm>, <cmath>, <iterator>, <limits>, <vector> and <pma/PolyAllocator.h> and then opens TRiMD's
// TRIMD_TARGET_<SET>_BEGIN under TRIMD_TARGET_REGION_DECLARED (trimd/Platform.h refuses the region of a set the build leaves out,
// or of another platform, and the TU defines its fallback entry outside any), closing it with TRIMD_TARGET_<SET>_END right before
// the model region's END: gcc and clang give a function the target of the region its template was parsed in, so the bodies of
// these headers that a kernel calls out of line (vector growth and the allocator's construct, which clang leaves out of line
// in a Release build; the float <cmath> functions and std::numeric_limits<float> in a build that does not inline), one
// linker-chosen copy with the plain TUs', stay baseline code, while trimd, tdm and the kernels parsed inside the instruction-set
// region are elevated (a trimd intrinsic parsed outside it does not compile into a region function; a standard function defined
// outside and declared again inside, <algorithm>'s forward declarations of <vector>'s algorithms, is an ignored-attribute error
// on clang, so those two go first together, and so does <iterator>: over libstdc++ 9 its stream iterators bring
// std::basic_streambuf, whose friends declare again the operator>> and getline <string> defines, reached through
// pma/PolyAllocator.h, an error on clang 9). The model-tagged symbols are each arm's own; an untagged inline function a Fast TU
// shares with another TU compiles under the region's model here and must compile to the other TUs' arithmetic, which the symbol
// rule of TRiMD's tools/check_fp_model.py holds, as it holds every untagged function a region TU shares with the rest to baseline
// code. trimd/FPModel.h carries the pairs and every trimd header but trimd/Macros.h reaches it, so its include guard would close
// with the machinery off were it parsed first: this header precedes every other trimd include (Detect.h takes it first).
// TRIMD_ENABLE_FP_REGIONS only unlocks the pragma machinery; it relaxes nothing by itself.
//
// trimd/Platform.h reads the declared region at its first parse and composes it from the TRIMD_ENABLE_* knobs defined
// by then: the set's own knob admits the region (without it the region is refused), TRIMD_ENABLE_AVX2 / FMA / F16C add
// the features getActiveFeatures requires of the CPU beside the set. Under gcc and clang no compile definition carries
// the knobs: this header derives the declared set's from the RL5_BUILD_WITH_* and RL5_AUTODETECT_* options ahead of the
// include, and SIMD.h derives every TU's from the options Detect.h resolved; cl opens no region and takes the knobs
// with its /arch from the command line (TRiMD's TRIMD_ENABLE_* options, set for MSVC alone), which the derivations
// leave as they are. The region is this TU's whole elevation over the command line (the pragma adds to a flagged
// build's set and changes nothing there): SSE is sse2 with SSE3, SSSE3, SSE4.1 and SSE4.2; AVX is avx, with AVX2 under
// RL5_BUILD_WITH_AVX2 and FMA under RL5_BUILD_WITH_FMA; AVX512 is avx512f with avx512cd, avx512bw, avx512dq and avx512vl (avx2
// implied) and FMA in every build (the tier has a fused multiply-add of its own, which a compiler contracts a Fast arm
// to with or without the option, so its kernels request it alike), the SSE set staying without FMA so that its Fast arm compiles
// and runs the product and the sum in a build with FMA; the AVX and AVX512 sets add F16C under half floats, the half-float
// loads, and the SSE set adds it only in a TU that declares `TRIMD_TARGET_REGION_WITH_F16C` itself, its half kernels' TU:
// gcc and clang take F16C as an AVX-class feature and encode a region with it as VEX, so the SSE set's float kernels stay
// legacy SSE4.2 code, which runs on every machine with SSE4.2; NEON is the AArch64 baseline without the FP16 feature (the
// kernels convert halves and compute in float). An autodetected x86 set or feature is declared like a built one: Detect.h
// resolves it to built wherever the region delivers; an autodetected NEON set only where the predefines report NEON, as Detect.h
// resolves it. ARM before x86, as trimd/Platform.h orders them: ARM64EC predefines _M_X64 beside _M_ARM64EC and is the ARM
// target.
#if defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM64EC) || defined(_M_ARM)
    #define RL5_ARM 1
#elif defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
    #define RL5_X86 1
#endif

// The one-lane Joints kernels' float-weight prefetch is compiled in where the compile targets ARM and left out on x86,
// so each architecture of a target built under one set of definitions takes its own; a build that defines
// RL5_BUILD_WITH_PREFETCH itself on x86 compiles the x86 distances in.
#if defined(RL5_ARM) && !defined(RL5_BUILD_WITH_PREFETCH)
    #define RL5_BUILD_WITH_PREFETCH 1
#endif

// Reads no TRIMD_ENABLE_* knob, so it may precede their derivation below.
#include <trimd/Macros.h>

// An autodetected set or feature is withdrawn where no region can compile it, ahead of both of its readers (the set's
// kernel TUs below, Detect.h for every TU) and by a fact of the compiler alone, so that every TU resolves alike.
// AVX-512: cl before VS2017 15.3 (1911) has no AVX-512 intrinsics, and under __SCE__, the PlayStation toolchains, the
// PS5 SDK's immintrin.h declares them only where the command line's target has AVX-512F (a build that has it there
// names RL5_BUILD_WITH_AVX512). Every set and feature above SSE: under TRIMD_HAS_MISCOMPILED_AVX_WITHOUT_ARCH cl
// miscompiles 256-bit code in a TU without /arch:AVX and TRiMD refuses the AVX and AVX512 regions there, so
// autodetection resolves to SSE with float storage and a build has the rest by RL5_BUILD_WITH_*.
#if defined(RL5_AUTODETECT_AVX512) && ((defined(_MSC_VER) && !defined(__clang__) && (_MSC_VER < 1911)) || defined(__SCE__))
    #undef RL5_AUTODETECT_AVX512
#endif
#if defined(TRIMD_HAS_MISCOMPILED_AVX_WITHOUT_ARCH)
    #undef RL5_AUTODETECT_AVX
    #undef RL5_AUTODETECT_AVX2
    #undef RL5_AUTODETECT_AVX512
    #undef RL5_AUTODETECT_FMA
    #undef RL5_AUTODETECT_HALF_FLOATS
#endif

#if defined(TRIMD_TARGET_REGION_SSE) && defined(RL5_X86) && (defined(RL5_BUILD_WITH_SSE) || defined(RL5_AUTODETECT_SSE))
    #define RL5_REGION_X86 1
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
#elif defined(TRIMD_TARGET_REGION_AVX) && defined(RL5_X86) && (defined(RL5_BUILD_WITH_AVX) || defined(RL5_AUTODETECT_AVX))
    #define RL5_REGION_X86 1
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
    #if !defined(TRIMD_ENABLE_AVX)
        #define TRIMD_ENABLE_AVX
    #endif
    #if (defined(RL5_BUILD_WITH_AVX2) || defined(RL5_AUTODETECT_AVX2)) && !defined(TRIMD_ENABLE_AVX2)
        #define TRIMD_ENABLE_AVX2
    #endif
    #if (defined(RL5_BUILD_WITH_FMA) || defined(RL5_AUTODETECT_FMA)) && !defined(TRIMD_ENABLE_FMA)
        #define TRIMD_ENABLE_FMA
    #endif
#elif defined(TRIMD_TARGET_REGION_AVX512) && defined(RL5_X86) &&                                                                 \
    (defined(RL5_BUILD_WITH_AVX512) || defined(RL5_AUTODETECT_AVX512))
    #define RL5_REGION_X86 1
    #if !defined(TRIMD_ENABLE_SSE)
        #define TRIMD_ENABLE_SSE
    #endif
    #if !defined(TRIMD_ENABLE_AVX)
        #define TRIMD_ENABLE_AVX
    #endif
    #if !defined(TRIMD_ENABLE_AVX512)
        #define TRIMD_ENABLE_AVX512
    #endif
    #if !defined(TRIMD_ENABLE_FMA)
        #define TRIMD_ENABLE_FMA
    #endif
#elif defined(TRIMD_TARGET_REGION_NEON) && defined(RL5_ARM) &&                                                                   \
    (defined(RL5_BUILD_WITH_NEON) ||                                                                                             \
     (defined(RL5_AUTODETECT_NEON) && (defined(__ARM_NEON) || defined(_M_ARM64) || defined(_M_ARM64EC))))
    #if !defined(TRIMD_ENABLE_NEON)
        #define TRIMD_ENABLE_NEON
    #endif
#endif

#if defined(RL5_REGION_X86) && (defined(RL5_BUILD_WITH_HALF_FLOATS) || defined(RL5_AUTODETECT_HALF_FLOATS))
    #if !defined(TRIMD_TARGET_REGION_SSE) && !defined(TRIMD_ENABLE_F16C)
        #define TRIMD_ENABLE_F16C
    #endif
#else
    #undef TRIMD_TARGET_REGION_WITH_F16C
#endif

// Without RL5_BUILD_WITH_FP_REGIONS TRiMD's regions are off: the pairs are empty, TRIMD_FP_REGIONS_AVAILABLE is
// undefined and the Precise TUs' kernels are the build's only ones, compiled as its compiler flags set.
#if !defined(RL5_BUILD_WITH_FP_REGIONS)
    #undef TRIMD_ENABLE_FP_REGIONS
#elif !defined(TRIMD_ENABLE_FP_REGIONS)
    #define TRIMD_ENABLE_FP_REGIONS
#endif

#include <trimd/FPModel.h>
#include <trimd/Platform.h>
