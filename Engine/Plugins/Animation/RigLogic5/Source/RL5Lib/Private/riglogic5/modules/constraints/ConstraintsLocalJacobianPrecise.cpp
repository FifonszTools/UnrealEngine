// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The FPModel::Precise instantiation of the constraints local Jacobian over the scalar set's one-lane form.
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

#include "riglogic5/modules/constraints/ConstraintsLocalJacobianKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"

namespace rl5 {

namespace constraints {

JacobianKernel jacobianKernelPrecise() {
    using ISA = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Precise>;
    return jacobianKernelOf<ISA>();
}

}  // namespace constraints

}  // namespace rl5

TRIMD_PRECISE_FP_END
