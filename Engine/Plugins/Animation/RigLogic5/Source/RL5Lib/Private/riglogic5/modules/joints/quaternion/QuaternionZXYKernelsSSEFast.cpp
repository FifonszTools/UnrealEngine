// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast quaternion kernels of the ZXY rotation sequence over the SSE vectors.
#define TRIMD_TARGET_REGION_SSE
#include "riglogic5/system/simd/Macros.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_BEGIN
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable : 4365 4987)
#endif
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <vector>

#include <pma/PolyAllocator.h>
#ifdef _MSC_VER
    #pragma warning(pop)
#endif
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wpragma-clang-attribute"
#endif  // defined(__clang__)
#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#if defined(_MSC_VER) && !defined(__clang__)

    #define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

    #include "riglogic5/modules/joints/quaternion/Kernels.h"
    #include "riglogic5/system/simd/InstructionSets.h"

    #if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER)

namespace rl5 {

namespace quaternion {

using SSEFastVectors = ISAVectors<InstructionSet::SSE, trimd::FPModel::Fast>;
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
using SSEFastHalfVectors = ISAVectors<InstructionSet::SSE, trimd::FPModel::Fast, FloatingPointType::HalfFloat>;
        #endif  // RL5_BUILD_WITH_HALF_FLOATS

template Kernels kernelsWith<float,
                             QuaternionToEuler<tdm::rot_seq::zxy, SSEFastVectors::TF256>,
                             SSEFastVectors::TF512,
                             SSEFastVectors::TF256,
                             SSEFastVectors::TF128>();
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
template Kernels kernelsWith<std::uint16_t,
                             QuaternionToEuler<tdm::rot_seq::zxy, SSEFastHalfVectors::TF256>,
                             SSEFastHalfVectors::TF512,
                             SSEFastHalfVectors::TF256,
                             SSEFastHalfVectors::TF128>();
        #endif  // RL5_BUILD_WITH_HALF_FLOATS

}  // namespace quaternion

}  // namespace rl5

    #endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER)

#endif  // defined(_MSC_VER) && !defined(__clang__)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif  // defined(__clang__)
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
