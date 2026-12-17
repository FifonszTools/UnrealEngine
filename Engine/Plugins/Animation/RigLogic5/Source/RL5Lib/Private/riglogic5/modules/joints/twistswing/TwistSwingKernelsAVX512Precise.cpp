// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise instantiations of the twist and swing kernels over the AVX512 instruction set's vectors, a block of lanes the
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

#include "riglogic5/modules/joints/twistswing/TwistSwingKernels.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingLaneKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace twistswing {

#ifdef RL5_BUILD_WITH_AVX512

TwistSwingKernels kernelsAVX512Precise(RotationType rotationType, tdm::rot_seq sequence) {
    using ISA = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Precise>;
    return ISAKernels<ISA>::of(rotationType, sequence);
}

#else

TwistSwingKernels kernelsAVX512Precise(RotationType rotationType, tdm::rot_seq sequence) {
    return kernelsAVXPrecise(rotationType, sequence);
}

#endif  // RL5_BUILD_WITH_AVX512

}  // namespace twistswing

}  // namespace rl5

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
TRIMD_PRECISE_FP_END
