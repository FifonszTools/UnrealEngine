// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FPModel::Precise instantiations of the RBF kernels over the scalar set's vectors.
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

#include "riglogic5/modules/rbf/RBFKernels.h"
#include "riglogic5/modules/rbf/RBFLaneTileKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace rbf {

void buildTables(RBFSolver* solver,
                 const RBFCompiledTables& tables,
                 const EulerConvention& convention,
                 ConstArrayView<float> targets,
                 ConstArrayView<float> scales,
                 bool automaticRadius,
                 float* values,
                 RBFTableScratch* scratch) {
    using ISA = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Precise>;
    buildTables<typename ISA::TF128,
                typename ISA::TF256>(solver, tables, convention, targets, scales, automaticRadius, values, scratch);
}

RBFKernels kernelsScalarPrecise(tdm::rot_seq sequence) {
    using ISA = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Precise>;
    return ISAKernels<ISA>::of(sequence);
}

}  // namespace rbf

}  // namespace rl5

TRIMD_PRECISE_FP_END
