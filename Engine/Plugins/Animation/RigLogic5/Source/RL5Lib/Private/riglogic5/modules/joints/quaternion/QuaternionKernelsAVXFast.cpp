// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast quaternion kernels over the AVX vectors.
#define TRIMD_TARGET_REGION_AVX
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
TRIMD_TARGET_AVX_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX)

namespace rl5 {

namespace quaternion {

using AVXFastVectors = ISAVectors<InstructionSet::AVX, trimd::FPModel::Fast>;

    #if defined(_MSC_VER) && !defined(__clang__)
        #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xyz, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xyz, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xzy, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xzy, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XZY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yxz, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yxz, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yzx, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yzx, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YZX_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zxy, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zxy, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zyx, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zyx, AVXFastVectors::TF256>,
                                    AVXFastVectors::TF512,
                                    AVXFastVectors::TF256,
                                    AVXFastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    #endif          // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsAVXFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return ISAKernels<AVXFastVectors>::of(type, rotationType, sequence);
}

}  // namespace quaternion

}  // namespace rl5

#else

namespace rl5 {

namespace quaternion {

Kernels kernelsAVXFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return kernelsAVXPrecise(type, rotationType, sequence);
}

}  // namespace quaternion

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
