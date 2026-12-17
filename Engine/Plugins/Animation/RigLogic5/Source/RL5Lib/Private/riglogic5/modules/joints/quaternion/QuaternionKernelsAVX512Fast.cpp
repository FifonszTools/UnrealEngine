// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast quaternion kernels over the AVX-512 vectors.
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
#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512)

namespace rl5 {

namespace quaternion {

using AVX512FastVectors = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Fast>;

    #if defined(_MSC_VER) && !defined(__clang__)
        #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xyz, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xyz, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xzy, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::xzy, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XZY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yxz, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yxz, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yzx, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::yzx, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YZX_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zxy, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zxy, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zyx, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    QuaternionToEuler<tdm::rot_seq::zyx, AVX512FastVectors::TF256>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>();
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    #endif          // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsAVX512Fast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return ISAKernels<AVX512FastVectors>::of(type, rotationType, sequence);
}

}  // namespace quaternion

}  // namespace rl5

#else

namespace rl5 {

namespace quaternion {

Kernels kernelsAVX512Fast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return kernelsAVX512Precise(type, rotationType, sequence);
}

}  // namespace quaternion

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
