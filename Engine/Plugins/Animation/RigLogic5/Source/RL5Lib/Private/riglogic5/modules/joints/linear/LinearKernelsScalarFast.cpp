// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast linear kernels over the scalar vectors.
#include "riglogic5/system/simd/Macros.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_BEGIN
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)

namespace rl5 {

namespace linear {

Kernels kernelsScalarFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    using ISA = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Fast>;
    return ISAKernels<ISA>::of(type, rotationType, sequence, prefetch);
}

}  // namespace linear

}  // namespace rl5

#else

namespace rl5 {

namespace linear {

Kernels kernelsScalarFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    return kernelsScalarPrecise(type, rotationType, sequence, prefetch);
}

}  // namespace linear

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
