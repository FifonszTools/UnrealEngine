// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Fast instantiations of the constraints kernels over the scalar set's vectors.
#include "riglogic5/system/simd/Macros.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_BEGIN
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#include "riglogic5/modules/constraints/ConstraintsKernels.h"
#include "riglogic5/modules/constraints/ConstraintsLaneKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)

namespace rl5 {

namespace constraints {

const ConstraintsKernels& kernelsScalarFast() {
    using ISA = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Fast>;
    static const ConstraintsKernels table = ISAKernels<ISA>::of();
    return table;
}

}  // namespace constraints

}  // namespace rl5

#else

namespace rl5 {

namespace constraints {

const ConstraintsKernels& kernelsScalarFast() {
    return kernelsScalarPrecise();
}

}  // namespace constraints

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
