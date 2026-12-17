// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast quaternion kernels in half float values over the SSE vectors.
#define TRIMD_TARGET_REGION_SSE
#define TRIMD_TARGET_REGION_WITH_F16C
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
#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_HALF_FLOATS)

namespace rl5 {

namespace quaternion {

    #if defined(TRIMD_FP_REGIONS_AVAILABLE)

using SSEFastHalfVectors = ISAVectors<InstructionSet::SSE, trimd::FPModel::Fast, FloatingPointType::HalfFloat>;

        #if defined(_MSC_VER) && !defined(__clang__)
            #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xyz, SSEFastHalfVectors::TF256>,
                                    SSEFastHalfVectors::TF512,
                                    SSEFastHalfVectors::TF256,
                                    SSEFastHalfVectors::TF128>();
            #endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
            #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xzy, SSEFastHalfVectors::TF256>,
                                    SSEFastHalfVectors::TF512,
                                    SSEFastHalfVectors::TF256,
                                    SSEFastHalfVectors::TF128>();
            #endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
            #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yxz, SSEFastHalfVectors::TF256>,
                                    SSEFastHalfVectors::TF512,
                                    SSEFastHalfVectors::TF256,
                                    SSEFastHalfVectors::TF128>();
            #endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
            #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yzx, SSEFastHalfVectors::TF256>,
                                    SSEFastHalfVectors::TF512,
                                    SSEFastHalfVectors::TF256,
                                    SSEFastHalfVectors::TF128>();
            #endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
            #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zxy, SSEFastHalfVectors::TF256>,
                                    SSEFastHalfVectors::TF512,
                                    SSEFastHalfVectors::TF256,
                                    SSEFastHalfVectors::TF128>();
            #endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
            #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zyx, SSEFastHalfVectors::TF256>,
                                    SSEFastHalfVectors::TF512,
                                    SSEFastHalfVectors::TF256,
                                    SSEFastHalfVectors::TF128>();
            #endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
        #endif      // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsSSEHalfFast(RotationType rotationType, tdm::rot_seq sequence) {
    return ISAKernels<SSEFastHalfVectors>::with<std::uint16_t>(rotationType, sequence);
}

    #endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

}  // namespace quaternion

}  // namespace rl5

#endif  // defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_HALF_FLOATS)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
