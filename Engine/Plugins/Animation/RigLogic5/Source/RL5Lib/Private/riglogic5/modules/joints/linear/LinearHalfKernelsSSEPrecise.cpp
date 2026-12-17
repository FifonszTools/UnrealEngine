// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise linear kernels in half float values over the SSE vectors.
#define TRIMD_TARGET_REGION_SSE
#define TRIMD_TARGET_REGION_WITH_F16C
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

#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_HALF_FLOATS)

namespace rl5 {

namespace linear {

Kernels kernelsSSEHalfPrecise(RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    using ISA = ISAVectors<InstructionSet::SSE, trimd::FPModel::Precise, FloatingPointType::HalfFloat>;
    return ISAKernels<ISA>::with<std::uint16_t>(rotationType, sequence, prefetch);
}

}  // namespace linear

}  // namespace rl5

#endif  // defined(RL5_BUILD_WITH_SSE) && defined(RL5_BUILD_WITH_HALF_FLOATS)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_SSE_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
