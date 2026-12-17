// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise linear kernels over the AVX-512 vectors.
#define TRIMD_TARGET_REGION_AVX512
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
TRIMD_TARGET_AVX512_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

namespace rl5 {

namespace linear {

#ifdef RL5_BUILD_WITH_AVX512

using AVX512PreciseVectors = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Precise>;

    #if defined(_MSC_VER) && !defined(__clang__)
        #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::xyz, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::xyz, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::xzy, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::xzy, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XZY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::yxz, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::yxz, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::yzx, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::yzx, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YZX_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::zxy, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::zxy, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::zyx, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::zyx, trimd::LaneOf<AVX512PreciseVectors::TF128>>,
                                    AVX512PreciseVectors::TF512,
                                    AVX512PreciseVectors::TF256,
                                    AVX512PreciseVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template void
processLanes<StoredWeights<float, AVX512PreciseVectors::TF128>,
             AVX512PreciseVectors::TF512,
             AVX512PreciseVectors::TF256,
             false,
             true>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
extern template void
processLanes<StoredWeights<float, AVX512PreciseVectors::TF128>,
             AVX512PreciseVectors::TF512,
             AVX512PreciseVectors::TF256,
             true,
             false>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
extern template void
processLanes<StoredWeights<float, AVX512PreciseVectors::TF128>,
             AVX512PreciseVectors::TF512,
             AVX512PreciseVectors::TF256,
             false,
             false>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template void
processLanes<StoredWeights<std::uint16_t, AVX512PreciseVectors::TF128>,
             AVX512PreciseVectors::TF512,
             AVX512PreciseVectors::TF256,
             false,
             true>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
extern template void
processLanes<StoredWeights<std::uint16_t, AVX512PreciseVectors::TF128>,
             AVX512PreciseVectors::TF512,
             AVX512PreciseVectors::TF256,
             true,
             false>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
extern template void
processLanes<StoredWeights<std::uint16_t, AVX512PreciseVectors::TF128>,
             AVX512PreciseVectors::TF512,
             AVX512PreciseVectors::TF256,
             false,
             false>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
        #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #endif      // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsAVX512Precise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    return ISAKernels<AVX512PreciseVectors>::of(type, rotationType, sequence, prefetch);
}

#else

Kernels kernelsAVX512Precise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    return kernelsAVXPrecise(type, rotationType, sequence, prefetch);
}

#endif  // RL5_BUILD_WITH_AVX512

}  // namespace linear

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
