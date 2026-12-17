// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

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
#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/ml/MLKernelTable.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_SSE)

namespace rl5 {

namespace ml {

MLKernels kernelsSSEFast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence) {
    using ISA = ISAVectors<InstructionSet::SSE, trimd::FPModel::Fast>;
    #ifdef RL5_BUILD_WITH_HALF_FLOATS
    if (type == FloatingPointType::HalfFloat) {
        return kernelsSSEHalfFast(prefetch, sequence);
    }
    #else
    RL5_UNUSED(type);
    #endif  // RL5_BUILD_WITH_HALF_FLOATS
    return ISAKernels<ISA>::with<float>(prefetch, sequence);
}

}  // namespace ml

}  // namespace rl5

#else

namespace rl5 {

namespace ml {

MLKernels kernelsSSEFast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence) {
    return kernelsSSEPrecise(type, prefetch, sequence);
}

}  // namespace ml

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_SSE)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
