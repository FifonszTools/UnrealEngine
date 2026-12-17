// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast instantiations of the twist and swing kernels over the AVX512 instruction set's vectors, a block of lanes
// the 256-bit vector's width as on AVX.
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

#include "riglogic5/modules/joints/twistswing/TwistSwingKernels.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingLaneKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512)

namespace rl5 {

namespace twistswing {

TwistSwingKernels kernelsAVX512Fast(RotationType rotationType, tdm::rot_seq sequence) {
    using ISA = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Fast>;
    return ISAKernels<ISA>::of(rotationType, sequence);
}

}  // namespace twistswing

}  // namespace rl5

#else

namespace rl5 {

namespace twistswing {

TwistSwingKernels kernelsAVX512Fast(RotationType rotationType, tdm::rot_seq sequence) {
    return kernelsAVX512Precise(rotationType, sequence);
}

}  // namespace twistswing

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE) && defined(RL5_BUILD_WITH_AVX512)

#if TRIMD_TARGET_REGION_DECLARED
TRIMD_TARGET_AVX512_END
#endif  // TRIMD_TARGET_REGION_DECLARED
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
