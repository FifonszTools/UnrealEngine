// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "trimd/Macros.h"

// Platform.h and Macros.h may precede TRiMD.h in a translation unit: Macros.h reads no TRIMD_ENABLE_* knob and
// Platform.h only the tier and feature knobs a declared target region composes from and TRIMD_ENABLE_X87_FLOAT_MATH
// (both below), so a TU without a region defines its other knobs anywhere before TRiMD.h, where they are read, and a
// region TU defines them ahead of its first TRiMD include, as a command-line define is (FPModel.h is included directly
// only by a TU that writes an FP pair before the vector headers).

#if defined(__arm__) || defined(_M_ARM) || defined(__aarch64__) || defined(_M_ARM64) || defined(_M_ARM64EC)
    #define TRIMD_PLATFORM_ARM 1
    #if defined(__aarch64__) || defined(_M_ARM64) || defined(_M_ARM64EC)
        #define TRIMD_PLATFORM_ARM64 1
    #endif
#elif defined(i386) || defined(__i386) || defined(__i386__) || defined(__IA32__) || defined(_M_IX86) || defined(__X86__) ||      \
    defined(_X86_) || defined(__THW_INTEL__) || defined(__I86__) || defined(__amd64__) || defined(__amd64) ||                    \
    defined(__x86_64__) || defined(__x86_64) || defined(_M_X64) || defined(_M_AMD64)
    #define TRIMD_PLATFORM_X86 1
#endif

// CPUFeatures.h has a run-time feature probe for x86 (CPUID) and ARM (sysctl, IsProcessorFeaturePresent, getauxval);
// elsewhere (WebAssembly) getCPUFeatures answers no feature, detection enabled or not.
#if defined(TRIMD_PLATFORM_X86) || defined(TRIMD_PLATFORM_ARM)
    #define TRIMD_HAS_RUNTIME_FEATURE_DETECTION 1
#endif

// The 32-bit Microsoft ABI aligns argument memory to 4 bytes. VS2015 refuses a by-value parameter of a class holding an
// aligned register there (C2719); VS 2017 passes the address of a copy that it does not always write, where a later cl
// writes it; clang-cl builds a class that is not trivially copyable in that memory with the register's aligned moves,
// which fault. Under VS2015, VS 2017 and clang-cl the x86 vectors hold their lanes as unaligned 32-bit words.
#if defined(_M_IX86) && defined(_MSC_VER) && (defined(__clang__) || _MSC_VER < 1920)
    #define TRIMD_HAS_UNALIGNED_REGISTERS 1
#endif

// Compile-time ISA detection. Each TRIMD_HAS_* is defined to 1 when the TU's
// target set includes the extension: its baseline per the compiler predefines
// the build flags set, or the ISA and features its target region declares
// (below); undefined otherwise. Distinct from TRIMD_ENABLE_*: those are consumer
// opt-ins controlling what the library exposes; TRIMD_HAS_* report what the
// compiler is actually allowed to emit for this TU's kernels. Useful for
// downstream autodetection layers that want to pick TRIMD_ENABLE_* defaults
// from the build environment instead of carrying their own predefine plumbing.
#if defined(TRIMD_PLATFORM_X86)
    // GCC/Clang set __SSE__/__SSE2__ under -msse/-msse2.
    // MSVC has no __SSE__ predefine but x64 mandates SSE2
    // on x86-32 MSVC, _M_IX86_FP >= 1 means /arch:SSE or higher
    #if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
        #define TRIMD_HAS_SSE 1
    #endif
    #if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
        #define TRIMD_HAS_SSE2 1
    #endif
    // x87 float math is refused unless the build defines TRIMD_ENABLE_X87_FLOAT_MATH on the command line of its every
    // TU, and so gives up what x87 takes away from scalar float arithmetic (the scalar tier, the fallback lane types
    // over it, plain C++ float code), which no FP model region takes off x87. An intermediate is computed wider than a
    // float or double and rounded only where stored, so a result depends on the optimization level and equals no other
    // target's to the bit: Precise is not reproducible there and no tier equals the scalar one. A float or double
    // loaded into or returned in an x87 register has its signalling NaN quieted, so what is defined on a lane's bits
    // (bitcast, the sign-bit negate, abs, copysign, a one-lane vector's value() and sum(), a mask carried in float
    // lanes) may alter one, a SIMD vector's wherever a float or double enters or leaves it by value. The FP model
    // regions govern the SIMD tiers' arithmetic as in every build, so a consumer reports "follows the command line"
    // for its scalar instruction set and Precise or Fast for its SIMD sets, from TRIMD_FP_REGIONS_AVAILABLE and
    // TRIMD_HAS_X87_FLOAT_MATH.
    #if defined(TRIMD_HAS_X87_FLOAT_MATH) && !defined(TRIMD_ENABLE_X87_FLOAT_MATH)
        #error "x87 scalar float math is refused: add /arch:SSE2 or -msse2 -mfpmath=sse, or define TRIMD_ENABLE_X87_FLOAT_MATH."
    #endif
    // MSVC has no predefines above SSE2; its /arch:AVX reaches the SSE levels through the implication chain below.
    #if defined(__SSE3__)
        #define TRIMD_HAS_SSE3 1
    #endif
    #if defined(__SSSE3__)
        #define TRIMD_HAS_SSSE3 1
    #endif
    #if defined(__SSE4_1__)
        #define TRIMD_HAS_SSE4_1 1
    #endif
    #if defined(__SSE4_2__)
        #define TRIMD_HAS_SSE4_2 1
    #endif
    #if defined(__AVX__)
        #define TRIMD_HAS_AVX 1
    #endif
    #if defined(__AVX2__)
        #define TRIMD_HAS_AVX2 1
    #endif
    // The tier is F, CD, BW, DQ and VL together: -mavx512f alone is not it. MSVC predefines the five under /arch:AVX512.
    #if defined(__AVX512F__) && defined(__AVX512CD__) && defined(__AVX512BW__) && defined(__AVX512DQ__) && defined(__AVX512VL__)
        #define TRIMD_HAS_AVX512 1
    #endif
    // F16C: GCC/Clang set __F16C__ under -mf16c. MSVC has no separate macro but emits F16C
    // intrinsics under /arch:AVX (_MSC_VER >= 1700 gates intrinsic availability)
    #if defined(__F16C__) || (defined(_MSC_VER) && _MSC_VER >= 1700 && defined(__AVX__))
        #define TRIMD_HAS_F16C 1
    #endif
    // FMA3: GCC/Clang set __FMA__ under -mfma.
    // MSVC has no separate macro but emits FMA3 codegen under /arch:AVX2, so __AVX2__ implies FMA there.
    #if defined(__FMA__) || (defined(_MSC_VER) && defined(__AVX2__))
        #define TRIMD_HAS_FMA 1
    #endif
#endif  // TRIMD_PLATFORM_X86

#if defined(TRIMD_PLATFORM_ARM)
    // ACLE: __ARM_NEON is set when NEON/AdvSIMD is the active codegen target.
    // MSVC ARM64 always has NEON (it's part of the aarch64 baseline).
    #if defined(__ARM_NEON) || defined(_M_ARM64) || defined(_M_ARM64EC)
        #define TRIMD_HAS_NEON 1
    #endif
    // ACLE: __ARM_FEATURE_FP16_VECTOR_ARITHMETIC is set by GCC/Clang under
    // -march=armv8.2-a+fp16 / -mfpu=neon-fp-armv8 -mfp16-format=ieee.
    #if defined(__ARM_FEATURE_FP16_VECTOR_ARITHMETIC)
        #define TRIMD_HAS_NEON_FP16 1
    #endif
    // Half <-> float conversion intrinsics (vcvt_f32_f16 / vcvt_f16_f32): base AdvSIMD on aarch64; on 32-bit ARM
    // GCC and Clang declare them only when the FPU has them (__ARM_FP bit 1) and the TU uses the IEEE half format
    // (-mfpu=neon-fp16 -mfp16-format=ieee, what TRIMD_ENABLE_NEON_COMPILER_FLAGS sets). The half-float load/store
    // overloads exist only where this holds.
    #if defined(TRIMD_PLATFORM_ARM64) || (defined(__ARM_FP) && ((__ARM_FP & 0x2) != 0) && defined(__ARM_FP16_FORMAT_IEEE))
        #define TRIMD_HAS_NEON_FP16_CONVERSION 1
    #endif
    // ARM FMA: aarch64 has FMA (vfmaq_f32) mandatory in AdvSIMD; ARMv7 only with
    // -mfpu=neon-vfpv4 / neon-fp-armv8, which sets __ARM_FEATURE_FMA via ACLE.
    #if defined(__aarch64__) || defined(_M_ARM64) || defined(_M_ARM64EC) || defined(__ARM_FEATURE_FMA)
        #define TRIMD_HAS_FMA 1
    #endif
#endif  // TRIMD_PLATFORM_ARM

// ISA target regions. A kernel TU declares its vector-type level, `#define TRIMD_TARGET_REGION_<ISA>` (SSE = T128, AVX =
// T256, AVX512 = T512, NEON), ahead of its first TRiMD include, and wraps TRiMD's vector headers and its kernels in
// TRIMD_TARGET_<ISA>_BEGIN / TRIMD_TARGET_<ISA>_END. The features above the tier its kernels use,
// `TRIMD_TARGET_REGION_WITH_<FEATURE>` (SSE3, SSSE3, SSE4_1, SSE4_2, AVX2, F16C, FMA on x86; FP16 on AArch64), are
// composed from the TRIMD_ENABLE_* knobs below, and the TU may declare one itself. AVX changes the type level (T256), so
// it is a tier and not a feature. The TU compiles at its command-line baseline and the region alone elevates the kernel
// to the tier plus its features, composed into one target set: Clang replaces a function's target set with the pushed
// one instead of merging, so the per-function TRIMD_TARGET_* attributes expand to nothing in a region TU and a feature
// is composed here instead. A pragma adds to the command-line set, so a build that keeps -m / /arch flags is unchanged.
// TRIMD_TARGET_<ISA>_AVAILABLE says the region delivers the elevation; TRIMD_HAS_TARGET_REGIONS depends on
// compiler and platform only, so every TU of a build agrees.
// A pragma defines no preprocessor macro, so headers parse inside the region as they do outside and the declared tier
// and features reach them as TRIMD_HAS_*. Inside go the kernels and TRiMD's vector headers, whose functions are
// FORCE_INLINE and leave no copy in the object, and CPUFeatures.h's detection, which keeps the command line's set; any
// other inline function parsed inside is emitted elevated under the same symbol as its baseline copies in other TUs and
// the linker keeps one of them, so every shared header stays before BEGIN and nothing but namespace closers follows END.
// MSVC has no target pragma and needs none: its intrinsics emit regardless of /arch
// (clang-cl is Clang here: it needs the pragma, and before 7 has no region)
// (VS2015 warns C4752 about exactly that, which the region silences; the warning's state at a function's opening brace
// governs it, so the push at BEGIN covers the headers and kernels parsed inside).
#if defined(__clang__)
    #if TRIMD_CLANG_AT_LEAST(7, 10010000)
        #define TRIMD_HAS_TARGET_PRAGMA 1
    #endif
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9))
    #define TRIMD_HAS_TARGET_PRAGMA 1
#endif

#if (defined(TRIMD_TARGET_REGION_SSE) + defined(TRIMD_TARGET_REGION_AVX) + defined(TRIMD_TARGET_REGION_AVX512) +                 \
     defined(TRIMD_TARGET_REGION_NEON)) > 1
    #error "A region TU declares exactly one TRIMD_TARGET_REGION_<ISA>: the instantiation site decides the codegen."
#endif

// A declared tier stands only where the TU enables it (TRIMD_ENABLE_<ISA>), on its own platform and, the AVX and AVX512
// tiers under TRIMD_HAS_MISCOMPILED_AVX_WITHOUT_ARCH, on a command line that has AVX; otherwise the TU declared no
// region: the features declared with the tier go with it, TRIMD_TARGET_REGION_DECLARED is 0 and the pair refuses with
// the reason, so a TU opens its pair under `#if TRIMD_TARGET_REGION_DECLARED` and defines its fallback outside one.
#if defined(TRIMD_TARGET_REGION_SSE) && !(defined(TRIMD_ENABLE_SSE) && defined(TRIMD_PLATFORM_X86))
    #undef TRIMD_TARGET_REGION_SSE
    #define TRIMD_TARGET_REGION_REFUSED
#endif
#if defined(TRIMD_TARGET_REGION_AVX) && !(defined(TRIMD_ENABLE_AVX) && defined(TRIMD_PLATFORM_X86) &&                            \
                                          (!defined(TRIMD_HAS_MISCOMPILED_AVX_WITHOUT_ARCH) || defined(__AVX__)))
    #undef TRIMD_TARGET_REGION_AVX
    #define TRIMD_TARGET_REGION_REFUSED
#endif
#if defined(TRIMD_TARGET_REGION_AVX512) && !(defined(TRIMD_ENABLE_AVX512) && defined(TRIMD_PLATFORM_X86) &&                      \
                                             (!defined(TRIMD_HAS_MISCOMPILED_AVX_WITHOUT_ARCH) || defined(__AVX__)))
    #undef TRIMD_TARGET_REGION_AVX512
    #define TRIMD_TARGET_REGION_REFUSED
#endif
#if defined(TRIMD_TARGET_REGION_NEON) && !(defined(TRIMD_ENABLE_NEON) && defined(TRIMD_PLATFORM_ARM))
    #undef TRIMD_TARGET_REGION_NEON
    #define TRIMD_TARGET_REGION_REFUSED
#endif
#if defined(TRIMD_TARGET_REGION_REFUSED)
    #undef TRIMD_TARGET_REGION_WITH_SSE3
    #undef TRIMD_TARGET_REGION_WITH_SSSE3
    #undef TRIMD_TARGET_REGION_WITH_SSE4_1
    #undef TRIMD_TARGET_REGION_WITH_SSE4_2
    #undef TRIMD_TARGET_REGION_WITH_AVX2
    #undef TRIMD_TARGET_REGION_WITH_F16C
    #undef TRIMD_TARGET_REGION_WITH_FMA
    #undef TRIMD_TARGET_REGION_WITH_FP16
#endif

// The tier's features: SSE is SSE2 through SSE4.2 (what TRIMD_ENABLE_SSE's -msse4.2 always was); AVX2 joins the AVX
// tier under TRIMD_ENABLE_AVX2, FMA the AVX and AVX512 tiers under TRIMD_ENABLE_FMA, F16C every x86 tier under
// TRIMD_ENABLE_F16C, which GCC and Clang take as an AVX-class feature and VEX-encode the whole region for, the SSE
// tier's float kernels included; NEON is the AArch64 baseline, and FP16 (half arithmetic) stays the TU's to declare:
// TRIMD_ENABLE_NEON_FP16 enables the conversion overloads, which are baseline AdvSIMD. A feature the TU declared
// itself stays declared.
#if defined(TRIMD_TARGET_REGION_SSE)
    #if !defined(TRIMD_TARGET_REGION_WITH_SSE3)
        #define TRIMD_TARGET_REGION_WITH_SSE3
    #endif
    #if !defined(TRIMD_TARGET_REGION_WITH_SSSE3)
        #define TRIMD_TARGET_REGION_WITH_SSSE3
    #endif
    #if !defined(TRIMD_TARGET_REGION_WITH_SSE4_1)
        #define TRIMD_TARGET_REGION_WITH_SSE4_1
    #endif
    #if !defined(TRIMD_TARGET_REGION_WITH_SSE4_2)
        #define TRIMD_TARGET_REGION_WITH_SSE4_2
    #endif
#endif
#if defined(TRIMD_TARGET_REGION_AVX) && defined(TRIMD_ENABLE_AVX2) && !defined(TRIMD_TARGET_REGION_WITH_AVX2)
    #define TRIMD_TARGET_REGION_WITH_AVX2
#endif
#if (defined(TRIMD_TARGET_REGION_AVX) || defined(TRIMD_TARGET_REGION_AVX512)) && defined(TRIMD_ENABLE_FMA) &&                    \
    !defined(TRIMD_TARGET_REGION_WITH_FMA)
    #define TRIMD_TARGET_REGION_WITH_FMA
#endif
#if (defined(TRIMD_TARGET_REGION_SSE) || defined(TRIMD_TARGET_REGION_AVX) || defined(TRIMD_TARGET_REGION_AVX512)) &&             \
    defined(TRIMD_ENABLE_F16C) && !defined(TRIMD_TARGET_REGION_WITH_F16C)
    #define TRIMD_TARGET_REGION_WITH_F16C
#endif

#if defined(TRIMD_HAS_TARGET_PRAGMA)
    #define TRIMD_PRAGMA(text) _Pragma(#text)
    #if defined(__clang__)
        #define TRIMD_TARGET_PUSH(features)                                                                                      \
            TRIMD_PRAGMA(clang attribute push(__attribute__((target(features))), apply_to = function))
        #define TRIMD_TARGET_POP TRIMD_PRAGMA(clang attribute pop)
    #else
        #define TRIMD_TARGET_PUSH(features) TRIMD_PRAGMA(GCC push_options) TRIMD_PRAGMA(GCC target(features))
        #define TRIMD_TARGET_POP TRIMD_PRAGMA(GCC pop_options)
    #endif
    // The pushed set is TRIMD_TARGET_ISA followed by the declared features' fragments: Clang takes one literal, GCC
    // the pragma's list form. On AArch64 FP16 is the only fragment and stands alone.
    #if defined(TRIMD_TARGET_REGION_SSE)
        #define TRIMD_TARGET_ISA "sse2"
    #elif defined(TRIMD_TARGET_REGION_AVX)
        #define TRIMD_TARGET_ISA "avx"
    #elif defined(TRIMD_TARGET_REGION_AVX512)
        // avx512f implies avx2.
        #if defined(__clang__)
            #define TRIMD_TARGET_ISA "avx512f,avx512cd,avx512bw,avx512dq,avx512vl"
        #else
            #define TRIMD_TARGET_ISA "avx512f", "avx512cd", "avx512bw", "avx512dq", "avx512vl"
        #endif
    #elif defined(TRIMD_TARGET_REGION_NEON)
        #define TRIMD_TARGET_ISA
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSE3)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_SSE3 ",sse3"
        #else
            #define TRIMD_TARGET_FEATURE_SSE3 , "sse3"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_SSE3
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSSE3)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_SSSE3 ",ssse3"
        #else
            #define TRIMD_TARGET_FEATURE_SSSE3 , "ssse3"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_SSSE3
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSE4_1)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_SSE4_1 ",sse4.1"
        #else
            #define TRIMD_TARGET_FEATURE_SSE4_1 , "sse4.1"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_SSE4_1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSE4_2)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_SSE4_2 ",sse4.2"
        #else
            #define TRIMD_TARGET_FEATURE_SSE4_2 , "sse4.2"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_SSE4_2
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_AVX2)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_AVX2 ",avx2"
        #else
            #define TRIMD_TARGET_FEATURE_AVX2 , "avx2"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_AVX2
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_F16C)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_F16C ",f16c"
        #else
            #define TRIMD_TARGET_FEATURE_F16C , "f16c"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_F16C
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_FMA)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_FMA ",fma"
        #else
            #define TRIMD_TARGET_FEATURE_FMA , "fma"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_FMA
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_FP16)
        #if defined(__clang__)
            #define TRIMD_TARGET_FEATURE_FP16 "fullfp16"
        #elif __GNUC__ >= 13
            #define TRIMD_TARGET_FEATURE_FP16 "+fp16"
        #else
            // GCC's arm_neon.h before 13 defines the half-arithmetic intrinsics under this arch and inlines them only
            // into a function whose arch covers it, so `+fp16` alone is refused on a TU below armv8.2-a (gcc 7.5, 12);
            // the arch form replaces a higher -march inside the region (measured: dotprod is lost there).
            #define TRIMD_TARGET_FEATURE_FP16 "arch=armv8.2-a+fp16"
        #endif
    #else
        #define TRIMD_TARGET_FEATURE_FP16
    #endif
    #if defined(TRIMD_PLATFORM_ARM)
        #define TRIMD_TARGET_FEATURES TRIMD_TARGET_FEATURE_FP16
    #else
        #define TRIMD_TARGET_FEATURES                                                                                            \
            TRIMD_TARGET_FEATURE_SSE3 TRIMD_TARGET_FEATURE_SSSE3 TRIMD_TARGET_FEATURE_SSE4_1 TRIMD_TARGET_FEATURE_SSE4_2         \
                TRIMD_TARGET_FEATURE_AVX2 TRIMD_TARGET_FEATURE_F16C TRIMD_TARGET_FEATURE_FMA
    #endif
#endif

#if defined(TRIMD_PLATFORM_X86) && (defined(TRIMD_HAS_TARGET_PRAGMA) || (defined(_MSC_VER) && !defined(__clang__)))
    #define TRIMD_HAS_TARGET_REGIONS  // x86: the pragma elevates, or MSVC emits every intrinsic without /arch
#elif defined(TRIMD_PLATFORM_ARM64)
    #define TRIMD_HAS_TARGET_REGIONS  // AArch64: NEON is the baseline; FP16 additionally needs the pragma
#else
    #undef TRIMD_HAS_TARGET_REGIONS  // 32-bit ARM and anything else: no region, the TU's compile flags decide
#endif

#if !defined(TRIMD_PLATFORM_X86) &&                                                                                              \
    (defined(TRIMD_TARGET_REGION_WITH_SSE3) || defined(TRIMD_TARGET_REGION_WITH_SSSE3) ||                                        \
     defined(TRIMD_TARGET_REGION_WITH_SSE4_1) || defined(TRIMD_TARGET_REGION_WITH_SSE4_2) ||                                     \
     defined(TRIMD_TARGET_REGION_WITH_AVX2) || defined(TRIMD_TARGET_REGION_WITH_F16C) || defined(TRIMD_TARGET_REGION_WITH_FMA))
    #error "SSE3, SSSE3, SSE4_1, SSE4_2, AVX2, F16C and FMA are x86 features; this TU is not compiled for x86."
#endif
#if !defined(TRIMD_PLATFORM_ARM) && defined(TRIMD_TARGET_REGION_WITH_FP16)
    #error "FP16 is an ARM feature; this TU is not compiled for ARM."
#endif
#if !(defined(TRIMD_TARGET_REGION_SSE) || defined(TRIMD_TARGET_REGION_AVX) || defined(TRIMD_TARGET_REGION_AVX512) ||             \
      defined(TRIMD_TARGET_REGION_NEON)) &&                                                                                      \
    (defined(TRIMD_TARGET_REGION_WITH_SSE3) || defined(TRIMD_TARGET_REGION_WITH_SSSE3) ||                                        \
     defined(TRIMD_TARGET_REGION_WITH_SSE4_1) || defined(TRIMD_TARGET_REGION_WITH_SSE4_2) ||                                     \
     defined(TRIMD_TARGET_REGION_WITH_AVX2) || defined(TRIMD_TARGET_REGION_WITH_F16C) ||                                         \
     defined(TRIMD_TARGET_REGION_WITH_FMA) || defined(TRIMD_TARGET_REGION_WITH_FP16))
    #error "A feature composes on a tier: declare TRIMD_TARGET_REGION_<ISA> with it."
#endif

#if defined(TRIMD_TARGET_REGION_SSE) || defined(TRIMD_TARGET_REGION_AVX) || defined(TRIMD_TARGET_REGION_AVX512) ||               \
    defined(TRIMD_TARGET_REGION_NEON)
    #define TRIMD_TARGET_REGION_DECLARED 1
    #if defined(TRIMD_TARGET_F16C) || defined(TRIMD_TARGET_FMA) || defined(TRIMD_TARGET_AVX512) || defined(TRIMD_TARGET_NEON_FP16)
        #error "A predefined TRIMD_TARGET_* attribute conflicts with the region's target set; region TUs leave them to TRiMD."
    #endif
#else
    #define TRIMD_TARGET_REGION_DECLARED 0
    #if defined(TRIMD_TARGET_REGION_REFUSED)
        #define TRIMD_TARGET_REGION_UNDECLARED                                                                                   \
            static_assert(false,                                                                                                 \
                          "TRIMD_TARGET_REGION_<ISA> is refused, its TRIMD_ENABLE_<ISA> undefined, its platform another's or "   \
                          "its compiler miscompiling it without /arch:AVX: open the pair under #if "                             \
                          "TRIMD_TARGET_REGION_DECLARED");
    #else
        // Reached by a TU that declares its region after its first TRiMD include (this header is parsed once).
        #define TRIMD_TARGET_REGION_UNDECLARED                                                                                   \
            static_assert(false, "TRIMD_TARGET_REGION_<ISA> must be defined ahead of the first TRiMD include");
    #endif
    #define TRIMD_TARGET_SSE_BEGIN TRIMD_TARGET_REGION_UNDECLARED
    #define TRIMD_TARGET_AVX_BEGIN TRIMD_TARGET_REGION_UNDECLARED
    #define TRIMD_TARGET_AVX512_BEGIN TRIMD_TARGET_REGION_UNDECLARED
    #define TRIMD_TARGET_NEON_BEGIN TRIMD_TARGET_REGION_UNDECLARED
#endif

// The composed region, recorded in the TU's object for the consumer checks that read it (tools/build_objects.py): one
// byte of read-only data a fact, the tier and each feature, or the refusal, named as its macro in lower case; nothing
// refers to them and they emit no instruction. Under cl a selectany definition, which external linkage keeps in the
// object under /Gy /Gw; under GCC and Clang an internal one the used attribute keeps.
#if defined(_MSC_VER) && !defined(__clang__)
    #define TRIMD_TARGET_REGION_MARKER(name) extern __declspec(selectany) const char name = 1;
#else
    #define TRIMD_TARGET_REGION_MARKER(name) __attribute__((used)) static const char name = 1;
#endif
#if defined(TRIMD_TARGET_REGION_SSE)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_sse)
#elif defined(TRIMD_TARGET_REGION_AVX)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_avx)
#elif defined(TRIMD_TARGET_REGION_AVX512)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_avx512)
#elif defined(TRIMD_TARGET_REGION_NEON)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_neon)
#elif defined(TRIMD_TARGET_REGION_REFUSED)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_refused)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_SSE3)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_sse3)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_SSSE3)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_ssse3)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_SSE4_1)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_sse4_1)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_SSE4_2)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_sse4_2)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_AVX2)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_avx2)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_F16C)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_f16c)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_FMA)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_fma)
#endif
#if defined(TRIMD_TARGET_REGION_WITH_FP16)
TRIMD_TARGET_REGION_MARKER(trimd_target_region_with_fp16)
#endif
#undef TRIMD_TARGET_REGION_MARKER

// Dispatch checks exactly the tier (CPUFeatures::SSE2 / AVX / AVX512 / NEON) and each declared feature on its own
// (SSE3, SSSE3, SSE41, SSE42, AVX2, F16C, FMA3; FP16); the half-float (std::uint16_t) overloads need the F16C feature
// on x86.
#if defined(TRIMD_TARGET_REGION_SSE)
    #if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_PRAGMA)
        #define TRIMD_TARGET_SSE_BEGIN TRIMD_TARGET_PUSH(TRIMD_TARGET_ISA TRIMD_TARGET_FEATURES)
        #define TRIMD_TARGET_SSE_END TRIMD_TARGET_POP
        #define TRIMD_TARGET_SSE_AVAILABLE
    #elif defined(TRIMD_PLATFORM_X86) && defined(_MSC_VER) && !defined(__clang__)
        #define TRIMD_TARGET_SSE_BEGIN TRIMD_IGNORE_AVX_WITHOUT_ARCH_PUSH
        #define TRIMD_TARGET_SSE_END TRIMD_IGNORE_AVX_WITHOUT_ARCH_POP
        #define TRIMD_TARGET_SSE_AVAILABLE
    #else
        #define TRIMD_TARGET_SSE_BEGIN
        #define TRIMD_TARGET_SSE_END
    #endif
#endif

#if defined(TRIMD_TARGET_REGION_AVX)
    #if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_PRAGMA)
        #define TRIMD_TARGET_AVX_BEGIN TRIMD_TARGET_PUSH(TRIMD_TARGET_ISA TRIMD_TARGET_FEATURES)
        #define TRIMD_TARGET_AVX_END TRIMD_TARGET_POP
        #define TRIMD_TARGET_AVX_AVAILABLE
    #elif defined(TRIMD_PLATFORM_X86) && defined(_MSC_VER) && !defined(__clang__)
        #define TRIMD_TARGET_AVX_BEGIN TRIMD_IGNORE_AVX_WITHOUT_ARCH_PUSH
        #define TRIMD_TARGET_AVX_END TRIMD_IGNORE_AVX_WITHOUT_ARCH_POP
        #define TRIMD_TARGET_AVX_AVAILABLE
    #else
        #define TRIMD_TARGET_AVX_BEGIN
        #define TRIMD_TARGET_AVX_END
    #endif
#endif

#if defined(TRIMD_TARGET_REGION_AVX512)
    #if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_PRAGMA)
        #define TRIMD_TARGET_AVX512_BEGIN TRIMD_TARGET_PUSH(TRIMD_TARGET_ISA TRIMD_TARGET_FEATURES)
        #define TRIMD_TARGET_AVX512_END TRIMD_TARGET_POP
        #define TRIMD_TARGET_AVX512_AVAILABLE
    #elif defined(TRIMD_PLATFORM_X86) && defined(_MSC_VER) && !defined(__clang__)
        #define TRIMD_TARGET_AVX512_BEGIN TRIMD_IGNORE_AVX_WITHOUT_ARCH_PUSH
        #define TRIMD_TARGET_AVX512_END TRIMD_IGNORE_AVX_WITHOUT_ARCH_POP
        #define TRIMD_TARGET_AVX512_AVAILABLE
    #else
        #define TRIMD_TARGET_AVX512_BEGIN
        #define TRIMD_TARGET_AVX512_END
    #endif
#endif

#if defined(TRIMD_TARGET_REGION_NEON)
    #if defined(TRIMD_PLATFORM_ARM64) && !defined(TRIMD_TARGET_REGION_WITH_FP16)
        #define TRIMD_TARGET_NEON_BEGIN  // the AArch64 baseline: every compiler emits it
        #define TRIMD_TARGET_NEON_END
        #define TRIMD_TARGET_NEON_AVAILABLE
    #elif defined(TRIMD_PLATFORM_ARM64) && defined(TRIMD_HAS_TARGET_PRAGMA)
        #define TRIMD_TARGET_NEON_BEGIN TRIMD_TARGET_PUSH(TRIMD_TARGET_ISA TRIMD_TARGET_FEATURES)
        #define TRIMD_TARGET_NEON_END TRIMD_TARGET_POP
        #define TRIMD_TARGET_NEON_AVAILABLE
    #else
        #define TRIMD_TARGET_NEON_BEGIN  // FP16 without the pragma (MSVC ARM64), 32-bit ARM: the TU's compile flags decide
        #define TRIMD_TARGET_NEON_END
    #endif
#endif

// A region is delivered when its tier's _AVAILABLE holds; a declared region on a compiler without the pragma leaves the
// per-function attributes and plain `inline` in force, as in a TU without a region.
#if defined(TRIMD_TARGET_SSE_AVAILABLE) || defined(TRIMD_TARGET_AVX_AVAILABLE) || defined(TRIMD_TARGET_AVX512_AVAILABLE) ||      \
    defined(TRIMD_TARGET_NEON_AVAILABLE)
    #define TRIMD_TARGET_REGION_AVAILABLE 1
#else
    #define TRIMD_TARGET_REGION_AVAILABLE 0
#endif

// The region's tier and features are what its kernel code may emit, so TRiMD's headers see them as TRIMD_HAS_*.
#if TRIMD_TARGET_REGION_AVAILABLE
    #if defined(TRIMD_TARGET_REGION_SSE)
        #if !defined(TRIMD_HAS_SSE)
            #define TRIMD_HAS_SSE 1
        #endif
        #if !defined(TRIMD_HAS_SSE2)
            #define TRIMD_HAS_SSE2 1
        #endif
    #endif
    #if defined(TRIMD_TARGET_REGION_AVX) && !defined(TRIMD_HAS_AVX)
        #define TRIMD_HAS_AVX 1
    #endif
    #if defined(TRIMD_TARGET_REGION_AVX512) && !defined(TRIMD_HAS_AVX512)
        #define TRIMD_HAS_AVX512 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_AVX2) && !defined(TRIMD_HAS_AVX2)
        #define TRIMD_HAS_AVX2 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSE3) && !defined(TRIMD_HAS_SSE3)
        #define TRIMD_HAS_SSE3 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSSE3) && !defined(TRIMD_HAS_SSSE3)
        #define TRIMD_HAS_SSSE3 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSE4_1) && !defined(TRIMD_HAS_SSE4_1)
        #define TRIMD_HAS_SSE4_1 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_SSE4_2) && !defined(TRIMD_HAS_SSE4_2)
        #define TRIMD_HAS_SSE4_2 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_F16C) && !defined(TRIMD_HAS_F16C)
        #define TRIMD_HAS_F16C 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_FMA) && !defined(TRIMD_HAS_FMA)
        #define TRIMD_HAS_FMA 1
    #endif
    #if defined(TRIMD_TARGET_REGION_WITH_FP16) && !defined(TRIMD_HAS_NEON_FP16)
        #define TRIMD_HAS_NEON_FP16 1
    #endif
#endif

// What x86 implies, declared once: AVX-512 has AVX2; AVX2, FMA and F16C have AVX; AVX has every SSE level; each SSE
// level has the one below.
#if defined(TRIMD_PLATFORM_X86)
    #if defined(TRIMD_HAS_AVX512) && !defined(TRIMD_HAS_AVX2)
        #define TRIMD_HAS_AVX2 1
    #endif
    #if (defined(TRIMD_HAS_AVX2) || defined(TRIMD_HAS_FMA) || defined(TRIMD_HAS_F16C)) && !defined(TRIMD_HAS_AVX)
        #define TRIMD_HAS_AVX 1
    #endif
    #if defined(TRIMD_HAS_AVX) && !defined(TRIMD_HAS_SSE4_2)
        #define TRIMD_HAS_SSE4_2 1
    #endif
    #if defined(TRIMD_HAS_SSE4_2) && !defined(TRIMD_HAS_SSE4_1)
        #define TRIMD_HAS_SSE4_1 1
    #endif
    #if defined(TRIMD_HAS_SSE4_1) && !defined(TRIMD_HAS_SSSE3)
        #define TRIMD_HAS_SSSE3 1
    #endif
    #if defined(TRIMD_HAS_SSSE3) && !defined(TRIMD_HAS_SSE3)
        #define TRIMD_HAS_SSE3 1
    #endif
    #if defined(TRIMD_HAS_SSE3) && !defined(TRIMD_HAS_SSE2)
        #define TRIMD_HAS_SSE2 1
    #endif
    #if defined(TRIMD_HAS_SSE2) && !defined(TRIMD_HAS_SSE)
        #define TRIMD_HAS_SSE 1
    #endif
#endif

// Per-function target elevation for TUs without a region (consumers that keep ISA compile flags).
#if !defined(TRIMD_TARGET_F16C)
    #if (defined(__clang__) || defined(__GNUC__)) && !TRIMD_TARGET_REGION_AVAILABLE
        #define TRIMD_TARGET_F16C __attribute__((target("f16c")))
    #else
        #define TRIMD_TARGET_F16C
    #endif
#endif

#if !defined(TRIMD_TARGET_FMA)
    #if (defined(__clang__) || defined(__GNUC__)) && !TRIMD_TARGET_REGION_AVAILABLE
        #define TRIMD_TARGET_FMA __attribute__((target("fma")))
    #else
        #define TRIMD_TARGET_FMA
    #endif
#endif

#if !defined(TRIMD_TARGET_AVX512)
    #if (defined(__clang__) || defined(__GNUC__)) && !TRIMD_TARGET_REGION_AVAILABLE
        #define TRIMD_TARGET_AVX512 __attribute__((target("avx512f,avx512cd,avx512bw,avx512dq,avx512vl")))
    #else
        #define TRIMD_TARGET_AVX512
    #endif
#endif

#if !defined(TRIMD_TARGET_NEON_FP16)
    // For functions that do half ARITHMETIC (FEAT_FP16); the half <-> float conversions are base AArch64 and carry no
    // attribute. Clang before 18 accepts only the LLVM feature name.
    #if TRIMD_TARGET_REGION_AVAILABLE || !(defined(__clang__) || defined(__GNUC__))
        #define TRIMD_TARGET_NEON_FP16
    #elif defined(__clang__)
        #define TRIMD_TARGET_NEON_FP16 __attribute__((target("fullfp16")))
    #else
        #define TRIMD_TARGET_NEON_FP16 __attribute__((target("arch=armv8.2-a+fp16")))
    #endif
#endif

// The half-float loads and `fma` carry a per-function target, which GCC and Clang refuse to inline into a caller
// without it: plain `inline` outside a region TU, where the dispatchable out-of-line copy is the point, FORCE_INLINE
// inside one, where the region's target is the caller's too and an out-of-line copy would be a COMDAT of elevated code.
#if TRIMD_TARGET_REGION_AVAILABLE
    #define TRIMD_TARGET_INLINE FORCE_INLINE
#else
    #define TRIMD_TARGET_INLINE inline
#endif

namespace trimd {

// Symbol-mangling tag for the lane templates (the one-lane scalar T32, TF128 and the scalar T128, TF256, TF512). The
// `Fast` instantiation shares the source body with `Precise`; the distinction
// exists so a single binary can host both a Precise arm and a Fast arm (each
// TU's FP model and ISA come from its regions or its compile flags) and
// runtime-dispatch between them on detected CPU capability. Surface types
// (`F128`, `F256`, `F128Fast`, `F256Fast`) alias the two specializations so
// non-template call sites don't see the tag.
enum class FPModel {
    Precise,
    Fast
};

}  // namespace trimd
