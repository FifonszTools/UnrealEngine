// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The FPModel::Fast instantiation of the constraints local Jacobian over the scalar set's one-lane form.
#include "riglogic5/system/simd/Macros.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_BEGIN
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#include "riglogic5/modules/constraints/ConstraintsLocalJacobianKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"

#if defined(TRIMD_FP_REGIONS_AVAILABLE)

namespace rl5 {

namespace constraints {

JacobianKernel jacobianKernelFast() {
    using ISA = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Fast>;
    return jacobianKernelOf<ISA>();
}

}  // namespace constraints

}  // namespace rl5

#else

namespace rl5 {

namespace constraints {

JacobianKernel jacobianKernelFast() {
    return jacobianKernelPrecise();
}

}  // namespace constraints

}  // namespace rl5

#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

#if defined(TRIMD_FP_REGIONS_AVAILABLE)
TRIMD_FAST_FP_END
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
