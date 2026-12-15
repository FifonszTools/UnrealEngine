// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/MLKernels.h"
#include "riglogic5/modules/ml/MLSource.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/TransformLayout.h"

#include <cstdint>

namespace rl5 {

// The ML graph over `mlOperations`, a unit's kernels chosen at its compile for the features and the rig's sequence.
class MLComputeModule : public ComputeModule {
public:
    explicit MLComputeModule(const Configuration& config);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    // The default's rule, but a listing in the other storage type than the reading's: Adapted, its restore laying the
    // values again in the reading's (into halves where this build holds them).
    CompilationStatus validate(const Configuration& stated, const CompiledModuleMetadata& listed) const override;
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
    // Refused where a chunk states other LODs than the span the unit's chunk states.
    Result dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const override;
    // Bounds every array of the compiled unit, the kept block and its ids included, before a read of it; the keep flag
    // is taken as cooked: a finer compile refuses where a Gather one of its operations names is not kept, and the
    // Content check of CompiledUnits::validate reports a flag other than the cook's.
    Result restore(CompileContext* context, ComputeUnit* unit) const override;
    void evaluate(const ComputeUnit* unit, ComputePoolState* pool, ComputeState* state, const Chunk& chunk) const override;
    LocalJacobian* createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const override;
    void destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const override;
    Result differentiate(const RigInstance& instance,
                         const ComputeUnit* unit,
                         const ComputeState* state,
                         std::uint32_t chunk,
                         Lane lane,
                         LocalJacobian* out) const override;

    // Forms every member of `unit` the machine or the block's address decides: its lane widths, its kernels (the value
    // type with them) and tiling, its views of its block, laid again from the block's base. Compile's last call, and the
    // one a block moved or copied to `unit` takes. Past its Lengths it trusts the block to be a compile's of this module:
    // the block records no value type, and what its records index (a chunk's operations, a scatter's groups, the spans
    // against `bufferSize`, rotation groups beside a sequence without its scatter kernel) is no check of here. A block
    // from anywhere else needs a walk of its bounds first.
    Result makeView(MLComputeUnit* unit) const;

private:
    // The unit's tables laid in its block, the operations it keeps into `produced`, and the scalars the source decides
    // into `unit`.
    Result compileTables(CompileContext* context, MLComputeUnit* unit, Captured<MLOperationUnit>* produced) const;

    ActiveFeatures features;          // the configuration's instruction set, arm and weight storage       [AVX, Precise, Float]
    LaneWidths laneWidths;            // the instruction set's                                             [{8, 8}]
    bool prefetch;                    // `Configuration::cpu.prefetch`, the one-lane network kernel's          [true]
    TransformLayout transformLayout;  // the rig's joint span                                              [EulerAngles, stride 9]
};

}  // namespace rl5
