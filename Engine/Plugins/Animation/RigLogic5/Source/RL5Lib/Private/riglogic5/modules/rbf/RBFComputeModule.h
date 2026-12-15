// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/rbf/RBFComputeState.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/TransformLayout.h"

#include <cstdint>

namespace rl5 {

// Driver-joint transforms and pose multipliers to RBF controls over `rbfSolverIdTable`: one
// ComputeUnit per DNA3 unit u, compiled as the compilation (fragment, u) from unit u's solvers alone
// and serving the LODs 0..u through one chunk set serving them all, a chunk per component of its solvers (the
// solvers a pose multiplier chains): chunks run at once and another unit's step between any two;
// RigLogic 4's interpolative and additive solvers, the drivers read from Transform as the deltas from neutral the space holds.
// Nothing is shared between units: a retired unit's tables are read by nothing else.
class RBFComputeModule : public ComputeModule {
public:
    explicit RBFComputeModule(const Configuration& config_);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
    // Refused (ModuleRefused, the solver table's type) where a chunk states other LODs than the span the unit's chunk
    // states, the ones a restore declares.
    Result dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const override;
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

    // Forms every member of `unit` the machine, the configuration or the block decides: its views of its block, laid
    // again from the block's base, and the members RBFComputeUnit names formed. Compile's last call, and the one a block
    // moved or copied to `unit` takes.
    Result makeView(RBFComputeUnit* unit) const;

private:
    Configuration config;
    TransformLayout transformLayout;
    ActiveFeatures features;
};

}  // namespace rl5
