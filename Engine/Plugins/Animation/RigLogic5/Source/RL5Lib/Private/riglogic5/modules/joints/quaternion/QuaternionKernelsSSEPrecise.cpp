// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise quaternion kernels over the SSE vectors.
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
#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

namespace rl5 {

namespace quaternion {

#ifdef RL5_BUILD_WITH_SSE

using SSEPreciseVectors = ISAVectors<InstructionSet::SSE, trimd::FPModel::Precise>;

    #if defined(_MSC_VER) && !defined(__clang__)
        #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xyz, SSEPreciseVectors::TF256>,
                                    SSEPreciseVectors::TF512,
                                    SSEPreciseVectors::TF256,
                                    SSEPreciseVectors::TF128>();
        #endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::xzy, SSEPreciseVectors::TF256>,
                                    SSEPreciseVectors::TF512,
                                    SSEPreciseVectors::TF256,
                                    SSEPreciseVectors::TF128>();
        #endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yxz, SSEPreciseVectors::TF256>,
                                    SSEPreciseVectors::TF512,
                                    SSEPreciseVectors::TF256,
                                    SSEPreciseVectors::TF128>();
        #endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::yzx, SSEPreciseVectors::TF256>,
                                    SSEPreciseVectors::TF512,
                                    SSEPreciseVectors::TF256,
                                    SSEPreciseVectors::TF128>();
        #endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zxy, SSEPreciseVectors::TF256>,
                                    SSEPreciseVectors::TF512,
                                    SSEPreciseVectors::TF256,
                                    SSEPreciseVectors::TF128>();
        #endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    QuaternionToEuler<tdm::rot_seq::zyx, SSEPreciseVectors::TF256>,
                                    SSEPreciseVectors::TF512,
                                    SSEPreciseVectors::TF256,
                                    SSEPreciseVectors::TF128>();
        #endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    #endif      // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsSSEPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    #ifdef RL5_BUILD_WITH_HALF_FLOATS
    if (type == FloatingPointType::HalfFloat) {
        return kernelsSSEHalfPrecise(rotationType, sequence);
    }
    #else
    RL5_UNUSED(type);
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    return ISAKernels<SSEPreciseVectors>::with<float>(rotationType, sequence);
}

#else

Kernels kernelsSSEPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
    return kernelsScalarPrecise(type, rotationType, sequence);
}

#endif  // RL5_BUILD_WITH_SSE

}  // namespace quaternion

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
