// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "trimd/Platform.h"

namespace trimd {

struct CPUFeatures {
    // ARM
    bool NEON;
    bool FP16;  // ARMv8.2 half-precision arithmetic (FEAT_FP16)
    bool FMA;   // ARM VFPv4 fused multiply-add; mandatory on aarch64, optional on ARMv7
    // X86
    bool SSE;
    bool SSE2;
    bool SSE3;
    bool SSSE3;
    bool SSE41;
    bool SSE42;
    bool AVX;
    bool F16C;
    bool FMA3;  // x86 3-operand FMA - Haswell+ (Intel), Piledriver+ (AMD)
    bool AVX2;
    bool AVX512F;
    // The AVX-512 tier: F, CD, BW, DQ and VL together, the set MSVC's /arch:AVX512 targets and the one a 512-bit
    // kernel is dispatched on. A CPU with F alone (Xeon Phi) has no tier.
    bool AVX512;
    // Any platform. Half <-> float conversion, which is all the half-float load/store overloads need: base AdvSIMD on
    // aarch64 (fcvtl/fcvtn), the half-precision extension that VFPv4 includes on 32-bit ARM, F16C on x86. Never true
    // in a TU whose compiler cannot emit it (TRIMD_HAS_NEON_FP16_CONVERSION), so true always has the overloads behind it.
    bool HF2F;
};

}  // namespace trimd

// getCPUFeatures runs on a CPU that may have no tier, and a TU that includes TRiMD.h inside its target region parses it
// there, so on x86 it is compiled for the command line's set or below. GCC resets the region's options around it, down
// to the pop at the end of this file. Clang has no such pragma: a function's own target attribute replaces the
// region's, and no-sse3 is one that adds nothing to the command line's set.
#if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_PRAGMA) && defined(__clang__)
    #define TRIMD_TARGET_BASELINE __attribute__((target("no-sse3")))
#else
    #define TRIMD_TARGET_BASELINE
#endif
#if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_PRAGMA) && !defined(__clang__)
    #pragma GCC push_options
    #pragma GCC reset_options
#endif

#if defined(TRIMD_ENABLE_RUNTIME_FEATURE_DETECTION) && defined(TRIMD_HAS_RUNTIME_FEATURE_DETECTION)

    #ifdef TRIMD_PLATFORM_X86
        #if defined(_MSC_VER) && !defined(__clang__)
            #include <intrin.h>
        #endif  // _MSC_VER && !__clang__
    #endif      // TRIMD_PLATFORM_X86

    #ifdef TRIMD_PLATFORM_ARM
        #if defined(__APPLE__)
            #include <mach/machine.h>
            #include <sys/sysctl.h>
            #include <sys/types.h>
        #elif defined(WIN32)
            #include "trimd/PlatformWindows.h"
        #else
            #include <sys/auxv.h>
        #endif
    #endif  // TRIMD_PLATFORM_ARM

namespace trimd {

    #ifdef TRIMD_PLATFORM_X86
        // cl has no region. clang-cl takes the inline assembly: an intrinsic its header defines as a function would
        // carry the region's target where the header is first parsed inside one, and could not be inlined below it.
        #if defined(_MSC_VER) && !defined(__clang__)
static void cpuidex(int info[4], int functionid, int subfunctionid) {
    __cpuidex(info, functionid, subfunctionid);
}

static unsigned long long xgetbv(unsigned int xcr) {
    return _xgetbv(xcr);
}
        #else
// Based on https://github.com/ispc/ispc/blob/main/builtins/dispatch.c
TRIMD_TARGET_BASELINE static void cpuidex(int info[4], int functionid, int subfunctionid) {
    __asm__ __volatile__("cpuid"
                         : "=a"(info[0]), "=b"(info[1]), "=c"(info[2]), "=d"(info[3])
                         : "0"(functionid), "2"(subfunctionid));
}

TRIMD_TARGET_BASELINE static unsigned long long xgetbv(unsigned int xcr) {
    unsigned int eax = {};
    unsigned int edx = {};
    __asm__ __volatile__("xgetbv" : "=a"(eax), "=d"(edx) : "c"(xcr));
    return (static_cast<unsigned long long>(edx) << 32) | eax;
}
        #endif

TRIMD_TARGET_BASELINE inline CPUFeatures getCPUFeatures() {
    CPUFeatures flags = {};
    int info[4];
    cpuidex(info, 1, 0);
    flags.SSE = (info[3] & (1 << 25)) != 0;
    flags.SSE2 = (info[3] & (1 << 26)) != 0;
    flags.SSE3 = (info[2] & (1 << 0)) != 0;
    flags.SSSE3 = (info[2] & (1 << 9)) != 0;
    flags.SSE41 = (info[2] & (1 << 19)) != 0;
    flags.SSE42 = (info[2] & (1 << 20)) != 0;
    // CPUID reports hardware support only; AVX-family instructions #UD unless the OS also saves/restores the
    // wider register state (XCR0 bits), which hypervisor guests or `xsavedisable` may leave off.
    // xgetbv itself faults without OSXSAVE.
    const bool osxsave = (info[2] & (1 << 27)) != 0;
    const unsigned long long xcr0 = osxsave ? xgetbv(0) : 0ull;
    const bool ymmEnabled = (xcr0 & 0x6ull) == 0x6ull;  // SSE | YMM
    flags.AVX = ymmEnabled && (info[2] & (1 << 28)) != 0;
    flags.F16C = ymmEnabled && (info[2] & (1 << 29)) != 0;
    flags.HF2F = flags.F16C;
    flags.FMA3 = ymmEnabled && (info[2] & (1 << 12)) != 0;
    // AVX2 and the AVX-512 features live in CPUID leaf 7, subleaf 0 (EBX bits)
    int info7[4] = {};
    cpuidex(info7, 7, 0);
    flags.AVX2 = ymmEnabled && (info7[1] & (1 << 5)) != 0;
        #if defined(__APPLE__)
    // XNU enables ZMM state lazily (XCR0 bits 5-7 stay clear until a thread's first AVX-512 instruction traps),
    // so the XCR0 check would deny AVX-512 on every Intel Mac; compiler-rt skips it on Darwin for the same reason.
    const bool zmmEnabled = ymmEnabled;
        #else
    const bool zmmEnabled = (xcr0 & 0xE6ull) == 0xE6ull;  // SSE | YMM | opmask | ZMM_Hi256 | Hi16_ZMM
        #endif
    flags.AVX512F = zmmEnabled && (info7[1] & (1 << 16)) != 0;
    // F (bit 16), DQ (17), CD (28), BW (30) and VL (31)
    const unsigned int avx512Tier = 0xD0030000u;
    flags.AVX512 = zmmEnabled && (static_cast<unsigned int>(info7[1]) & avx512Tier) == avx512Tier;
    return flags;
}
    #endif  // TRIMD_PLATFORM_X86

    #ifdef TRIMD_PLATFORM_ARM
        #if defined(__APPLE__)
static bool getsysctlflag(const char* name) {
    unsigned int enabled = {};
    size_t enabledSize = sizeof(enabled);
    return sysctlbyname(name, &enabled, &enabledSize, nullptr, 0) == 0 && enabled;
}

inline CPUFeatures getCPUFeatures() {
    CPUFeatures flags = {};
    // macOS 12 and later name the features hw.optional.arm.*; the hw.optional.neon* keys are the older names, which
    // current releases still answer.
    flags.NEON =
        getsysctlflag("hw.optional.arm.AdvSIMD") || getsysctlflag("hw.optional.AdvSIMD") || getsysctlflag("hw.optional.neon");
    flags.FP16 = (getsysctlflag("hw.optional.arm.FEAT_FP16") || getsysctlflag("hw.optional.neon_fp16")) &&
                 (getsysctlflag("hw.optional.arm.AdvSIMD_HPFPCvt") || getsysctlflag("hw.optional.AdvSIMD_HPFPCvt") ||
                  getsysctlflag("hw.optional.neon_hpfp"));
    // On Apple platforms, all currently shipping ARM CPUs are aarch64 where FMA (vfmaq_f32) is mandatory in the NEON/AdvSIMD ISA.
    // Tie FMA to NEON availability rather than probing a separate sysctl key.
    flags.FMA = flags.NEON;
    flags.HF2F = flags.NEON;
    return flags;
}
        #elif defined(WIN32)
            #ifndef PF_ARM_NEON_INSTRUCTIONS_AVAILABLE
                #define PF_ARM_NEON_INSTRUCTIONS_AVAILABLE 19
            #endif  // PF_ARM_NEON_INSTRUCTIONS_AVAILABLE

inline CPUFeatures getCPUFeatures() {
    CPUFeatures flags = {};
    flags.NEON = IsProcessorFeaturePresent(PF_ARM_NEON_INSTRUCTIONS_AVAILABLE) != 0;
    // Heuristic, guessing that FP16 must be available if the below conditions hold true
    flags.FP16 = (IsProcessorFeaturePresent(PF_FLOATING_POINT_EMULATED) == 0) &&
                 (IsProcessorFeaturePresent(PF_ARM_FMAC_INSTRUCTIONS_AVAILABLE) != 0);
    // PF_ARM_FMAC_INSTRUCTIONS_AVAILABLE maps to VFPv4 fused multiply-add - same instruction used by vfmaq_f32. Mandatory on
    // aarch64; this check still works for both ARM64 and 32-bit ARM because Windows on ARM ships aarch64 today.
    flags.FMA = IsProcessorFeaturePresent(PF_ARM_FMAC_INSTRUCTIONS_AVAILABLE) != 0;
            #if defined(TRIMD_HAS_NEON_FP16_CONVERSION)
    flags.HF2F = flags.NEON && flags.FMA;
            #endif
    return flags;
}
        #else
            #ifdef __arm__
                // ARM-32bit
                #ifndef HWCAP_NEON
                    #define HWCAP_NEON (1 << 12)
                #endif  // HWCAP_NEON

                #ifndef HWCAP_VFPv4
                    #define HWCAP_VFPv4 (1 << 16)
                #endif  // HWCAP_VFPv4

                #ifndef HWCAP_FPHP
                    #define HWCAP_FPHP (1 << 22)
                #endif  // HWCAP_FPHP

                #ifndef HWCAP_ASIMDHP
                    #define HWCAP_ASIMDHP (1 << 23)
                #endif  // HWCAP_ASIMDHP
            #else
                // ARM-64bit
                #ifndef HWCAP_ASIMD
                    #define HWCAP_ASIMD (1 << 1)
                #endif  // HWCAP_ASIMD

                #ifndef HWCAP_FPHP
                    #define HWCAP_FPHP (1 << 9)
                #endif  // HWCAP_FPHP

                #ifndef HWCAP_ASIMDHP
                    #define HWCAP_ASIMDHP (1 << 10)
                #endif  // HWCAP_ASIMDHP
            #endif

inline CPUFeatures getCPUFeatures() {
    CPUFeatures flags = {};
    const unsigned long hwcaps = getauxval(AT_HWCAP);
            #ifdef __arm__
    // ARM-32bit: NEON does not imply FMA; need VFPv4 separately.
    flags.NEON = (hwcaps & HWCAP_NEON) != 0;
    flags.FMA = flags.NEON && ((hwcaps & HWCAP_VFPv4) != 0);
                #if defined(TRIMD_HAS_NEON_FP16_CONVERSION)
    flags.HF2F = flags.FMA;
                #endif
            #else
    // ARM-64bit (aarch64): FMA (vfmaq_f32) is part of mandatory AdvSIMD; tie to NEON.
    flags.NEON = (hwcaps & HWCAP_ASIMD) != 0;
    flags.FMA = flags.NEON;
    flags.HF2F = flags.NEON;
            #endif

    flags.FP16 = ((hwcaps & HWCAP_ASIMDHP) != 0) && ((hwcaps & HWCAP_FPHP) != 0);
    return flags;
}
        #endif  // __linux__
    #endif      // TRIMD_PLATFORM_ARM

}  // namespace trimd

#else

namespace trimd {

TRIMD_TARGET_BASELINE inline CPUFeatures getCPUFeatures() {
    return CPUFeatures{};
}

}  // namespace trimd

#endif  // TRIMD_ENABLE_RUNTIME_FEATURE_DETECTION && TRIMD_HAS_RUNTIME_FEATURE_DETECTION

#if defined(TRIMD_PLATFORM_X86) && defined(TRIMD_HAS_TARGET_PRAGMA) && !defined(__clang__)
    #pragma GCC pop_options
#endif
