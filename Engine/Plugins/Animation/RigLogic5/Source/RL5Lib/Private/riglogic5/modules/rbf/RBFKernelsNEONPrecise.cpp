// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise instantiations of the RBF kernels over the NEON instruction set's vectors.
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

#include "riglogic5/modules/rbf/RBFKernels.h"
#include "riglogic5/modules/rbf/RBFLaneTileKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace rbf {

#ifdef RL5_BUILD_WITH_NEON

RBFKernels kernelsNEONPrecise(tdm::rot_seq sequence) {
    using ISA = ISAVectors<InstructionSet::NEON, trimd::FPModel::Precise>;
    return ISAKernels<ISA>::of(sequence);
}

#else

RBFKernels kernelsNEONPrecise(tdm::rot_seq sequence) {
    return kernelsScalarPrecise(sequence);
}

#endif  // RL5_BUILD_WITH_NEON

}  // namespace rbf

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_NEON_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
