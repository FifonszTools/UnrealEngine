// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if !defined(FORCE_INLINE)
    #if defined(_MSC_VER)
        #define FORCE_INLINE __forceinline
    #else
        #define FORCE_INLINE inline __attribute__((always_inline))
    #endif
#endif

#if !defined(RL5_NOINLINE)
    #if defined(_MSC_VER) && !defined(__clang__)
        #define RL5_NOINLINE __declspec(noinline)
    #else
        #define RL5_NOINLINE __attribute__((noinline))
    #endif
#endif

// A lambda's call operator always inlined under gcc and clang; cl takes no such attribute on a lambda and decides alone.
#if !defined(RL5_FORCE_INLINE_LAMBDA)
    #if defined(__GNUC__) || defined(__clang__)
        #define RL5_FORCE_INLINE_LAMBDA __attribute__((always_inline))
    #else
        #define RL5_FORCE_INLINE_LAMBDA
    #endif
#endif

// Keeps clang (10 and later) from lowering a loop of constant stores in the function to a memset call.
#if !defined(RL5_NO_BUILTIN_MEMSET)
    #if defined(__clang__) && defined(__has_attribute)
        #if __has_attribute(no_builtin)
            #define RL5_NO_BUILTIN_MEMSET __attribute__((no_builtin("memset")))
        #endif
    #endif
    #if !defined(RL5_NO_BUILTIN_MEMSET)
        #define RL5_NO_BUILTIN_MEMSET
    #endif
#endif

// cl under /fp:fast fuses a sinf and a cosf of one angle into one routine that is slower than the pair and rounds
// otherwise; every other compiler and model compiles the region as its command line sets. The pair holds in a build
// without the floating point regions (where TRIMD_PRECISE_FP_BEGIN expands to nothing), the build it exists for: it is
// the one per-compiler exception.
#if !defined(RL5_FORCE_MSVC_PRECISE_FP_BEGIN)
    #if defined(_MSC_VER) && !defined(__clang__) && defined(_M_FP_FAST)
        #define RL5_FORCE_MSVC_PRECISE_FP_BEGIN __pragma(float_control(precise, on, push))
        #define RL5_FORCE_MSVC_PRECISE_FP_END __pragma(float_control(pop))
    #else
        #define RL5_FORCE_MSVC_PRECISE_FP_BEGIN
        #define RL5_FORCE_MSVC_PRECISE_FP_END
    #endif
#endif

#if !defined(ASSUME_TRUE)
    #if defined(_MSC_VER) && !defined(__clang__)
        #define ASSUME_TRUE(condition) __assume(condition)
    #else
        #define ASSUME_TRUE(condition)                                                                                           \
            do {                                                                                                                 \
                if (!(condition))                                                                                                \
                    __builtin_unreachable();                                                                                     \
            } while (0)
    #endif
#endif

#if !defined(RL5_UNUSED)
    #define RL5_UNUSED(x) static_cast<void>(x)
#endif
