// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise quaternion kernels of the YZX rotation sequence over the SSE vectors.
#define TRIMD_TARGET_REGION_SSE
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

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

    #if defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER)

namespace rl5 {

namespace quaternion {

using SSEPreciseVectors = ISAVectors<InstructionSet::SSE, trimd::FPModel::Precise>;
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
using SSEPreciseHalfVectors = ISAVectors<InstructionSet::SSE, trimd::FPModel::Precise, FloatingPointType::HalfFloat>;
        #endif  // RL5_BUILD_WITH_HALF_FLOATS

template Kernels kernelsWith<float,
                             QuaternionToEuler<tdm::rot_seq::yzx, SSEPreciseVectors::TF256>,
                             SSEPreciseVectors::TF512,
                             SSEPreciseVectors::TF256,
                             SSEPreciseVectors::TF128>();
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
template Kernels kernelsWith<std::uint16_t,
                             QuaternionToEuler<tdm::rot_seq::yzx, SSEPreciseHalfVectors::TF256>,
                             SSEPreciseHalfVectors::TF512,
                             SSEPreciseHalfVectors::TF256,
                             SSEPreciseHalfVectors::TF128>();
        #endif  // RL5_BUILD_WITH_HALF_FLOATS

}  // namespace quaternion

}  // namespace rl5

    #endif  // defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER)

#endif  // defined(_MSC_VER) && !defined(__clang__)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif  // defined(__clang__)
TRIMD_PRECISE_FP_END
