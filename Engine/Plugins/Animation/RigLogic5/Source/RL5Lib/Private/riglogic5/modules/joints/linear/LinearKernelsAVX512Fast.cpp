// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast linear kernels over the AVX-512 vectors.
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

#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512)

namespace rl5 {

namespace linear {

using AVX512FastVectors = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Fast>;

    #if defined(_MSC_VER) && !defined(__clang__)
        #ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::xyz, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::xyz, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::xzy, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::xzy, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_XZY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::yxz, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::yxz, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::yzx, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::yzx, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_YZX_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::zxy, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::zxy, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
        #ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template Kernels kernelsWith<float,
                                    EulerToQuaternion<tdm::rot_seq::zyx, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template Kernels kernelsWith<std::uint16_t,
                                    EulerToQuaternion<tdm::rot_seq::zyx, trimd::LaneOf<AVX512FastVectors::TF128>>,
                                    AVX512FastVectors::TF512,
                                    AVX512FastVectors::TF256,
                                    AVX512FastVectors::TF128>(bool);
            #endif  // RL5_BUILD_WITH_HALF_FLOATS
        #endif      // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
extern template void
processLanes<StoredWeights<float, AVX512FastVectors::TF128>, AVX512FastVectors::TF512, AVX512FastVectors::TF256, false, true>(
    const GroupView&,
    const LaneRows&,
    const ColumnReads&,
    float*,
    float*,
    Lane,
    const TiledLanes&,
    bool);
extern template void
processLanes<StoredWeights<float, AVX512FastVectors::TF128>, AVX512FastVectors::TF512, AVX512FastVectors::TF256, true, false>(
    const GroupView&,
    const LaneRows&,
    const ColumnReads&,
    float*,
    float*,
    Lane,
    const TiledLanes&,
    bool);
extern template void
processLanes<StoredWeights<float, AVX512FastVectors::TF128>, AVX512FastVectors::TF512, AVX512FastVectors::TF256, false, false>(
    const GroupView&,
    const LaneRows&,
    const ColumnReads&,
    float*,
    float*,
    Lane,
    const TiledLanes&,
    bool);
        #ifdef RL5_BUILD_WITH_HALF_FLOATS
extern template void
processLanes<StoredWeights<std::uint16_t, AVX512FastVectors::TF128>,
             AVX512FastVectors::TF512,
             AVX512FastVectors::TF256,
             false,
             true>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
extern template void
processLanes<StoredWeights<std::uint16_t, AVX512FastVectors::TF128>,
             AVX512FastVectors::TF512,
             AVX512FastVectors::TF256,
             true,
             false>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
extern template void
processLanes<StoredWeights<std::uint16_t, AVX512FastVectors::TF128>,
             AVX512FastVectors::TF512,
             AVX512FastVectors::TF256,
             false,
             false>(const GroupView&, const LaneRows&, const ColumnReads&, float*, float*, Lane, const TiledLanes&, bool);
        #endif  // RL5_BUILD_WITH_HALF_FLOATS
    #endif      // defined(_MSC_VER) && !defined(__clang__)

Kernels kernelsAVX512Fast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    return ISAKernels<AVX512FastVectors>::of(type, rotationType, sequence, prefetch);
}

}  // namespace linear

}  // namespace rl5

#else

namespace rl5 {

namespace linear {

Kernels kernelsAVX512Fast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    return kernelsAVX512Precise(type, rotationType, sequence, prefetch);
}

}  // namespace linear

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
