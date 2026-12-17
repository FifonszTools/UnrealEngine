// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast linear kernels of the YXZ rotation sequence over the AVX-512 vectors.
#define TRIMD_TARGET_REGION_AVX512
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
TRIMD_TARGET_AVX512_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#if defined(_MSC_VER) && !defined(__clang__)

    #define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

    #include "riglogic5/modules/joints/linear/Kernels.h"
    #include "riglogic5/system/simd/InstructionSets.h"

    #if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512) && defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER)

namespace rl5 {

namespace linear {

using AVX512FastVectors = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Fast>;

template Kernels kernelsWith<float,
                             EulerToQuaternion<tdm::rot_seq::yxz, trimd::LaneOf<AVX512FastVectors::TF128>>,
                             AVX512FastVectors::TF512,
                             AVX512FastVectors::TF256,
                             AVX512FastVectors::TF128>(bool);
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
template Kernels kernelsWith<std::uint16_t,
                             EulerToQuaternion<tdm::rot_seq::yxz, trimd::LaneOf<AVX512FastVectors::TF128>>,
                             AVX512FastVectors::TF512,
                             AVX512FastVectors::TF256,
                             AVX512FastVectors::TF128>(bool);
        #endif  // RL5_BUILD_WITH_HALF_FLOATS

}  // namespace linear

}  // namespace rl5

    #endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512) && defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER)

#endif  // defined(_MSC_VER) && !defined(__clang__)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif  // defined(__clang__)
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
