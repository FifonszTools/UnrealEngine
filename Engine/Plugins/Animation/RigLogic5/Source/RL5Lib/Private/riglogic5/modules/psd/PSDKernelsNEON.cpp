// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#define TRIMD_TARGET_REGION_NEON
#include "riglogic5/system/simd/Macros.h"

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

#include "riglogic5/modules/psd/LaneKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"

namespace rl5 {

namespace psd {

#ifdef RL5_BUILD_WITH_NEON

Kernels kernelsNEON() {
    using ISA = ISAVectors<InstructionSet::NEON, trimd::FPModel::Precise>;
    return ISAKernels<ISA>::of();
}

#else

Kernels kernelsNEON() {
    return kernelsScalar();
}

#endif  // RL5_BUILD_WITH_NEON

}  // namespace psd

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_NEON_END
#endif  // TRIMD_TARGET_REGION_DECLARED
