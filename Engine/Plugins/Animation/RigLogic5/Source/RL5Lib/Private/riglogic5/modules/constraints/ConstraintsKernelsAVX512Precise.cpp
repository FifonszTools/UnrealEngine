// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise instantiations of the constraints kernels over the AVX512 instruction set's vectors, a block of lanes the
// 256-bit vector's width as on AVX.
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

#include "riglogic5/modules/constraints/ConstraintsKernels.h"
#include "riglogic5/modules/constraints/ConstraintsLaneKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace constraints {

#ifdef RL5_BUILD_WITH_AVX512

const ConstraintsKernels& kernelsAVX512Precise() {
    using ISA = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Precise>;
    static const ConstraintsKernels table = ISAKernels<ISA>::of();
    return table;
}

#else

const ConstraintsKernels& kernelsAVX512Precise() {
    return kernelsAVXPrecise();
}

#endif  // RL5_BUILD_WITH_AVX512

}  // namespace constraints

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
