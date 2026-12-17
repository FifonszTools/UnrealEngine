// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise quaternion kernels over the AVX vectors.
#define TRIMD_TARGET_REGION_AVX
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
#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

namespace rl5 {

namespace quaternion {

#ifdef RL5_BUILD_WITH_AVX

using AVXPreciseVectors = ISAVectors<InstructionSet::AVX, trimd::FPModel::Precise>;

    #if defined(_MSC_VER) && !defined(__clang__)
        #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xyz, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xyz, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xzy, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xzy, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XZY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yxz, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yxz, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yzx, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yzx, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YZX_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zxy, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zxy, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zyx, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zyx, AVXPreciseVectors::TF256>,
                                    AVXPreciseVectors::TF512,
                                    AVXPreciseVectors::TF256,
                                    AVXPreciseVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    #endif          // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsAVXPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return ISAKernels<AVXPreciseVectors>::of(type, rotationType, sequence);
}

#else

Kernels kernelsAVXPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return kernelsSSEPrecise(type, rotationType, sequence);
}

#endif  // RL5_BUILD_WITH_AVX

}  // namespace quaternion

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
