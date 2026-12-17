// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise instantiation of the conditional table lane kernel over the AVX512 vectors, the table's only arm.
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

#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableKernels.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableLaneKernel.h"

namespace rl5 {

namespace conditionaltable {

#ifdef RL5_BUILD_WITH_AVX512

ConditionalTableKernels kernelsAVX512Precise() {
    using ISA = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Precise>;
    return ISAKernels<ISA>::of();
}

#else

ConditionalTableKernels kernelsAVX512Precise() {
    return kernelsAVXPrecise();
}

#endif  // RL5_BUILD_WITH_AVX512

}  // namespace conditionaltable

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
