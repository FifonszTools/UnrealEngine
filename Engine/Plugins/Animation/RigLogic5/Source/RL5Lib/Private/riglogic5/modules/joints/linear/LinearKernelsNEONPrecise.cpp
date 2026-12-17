// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise linear kernels over the NEON vectors.
#define TRIMD_TARGET_REGION_NEON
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
TRIMD_TARGET_NEON_BEGIN
#endif  // TRIMD_TARGET_REGION_DECLARED

#define TDM_INLINE_POLICY TDM_INLINE_POLICY_AGGRESSIVE

#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

namespace rl5 {

namespace linear {

#ifdef RL5_BUILD_WITH_NEON

Kernels kernelsNEONPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    using ISA = ISAVectors<InstructionSet::NEON, trimd::FPModel::Precise>;
    return ISAKernels<ISA>::of(type, rotationType, sequence, prefetch);
}

#else

Kernels kernelsNEONPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    return kernelsScalarPrecise(type, rotationType, sequence, prefetch);
}

#endif  // RL5_BUILD_WITH_NEON

}  // namespace linear

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_NEON_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
