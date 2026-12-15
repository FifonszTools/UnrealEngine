// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeState.h"
#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeUnit.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/Status.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableKernels.h"

#include <cstdint>

namespace rl5 {

// One ComputeUnit per animatedMapMappings unit, compiled at (fragment, unit id) over that unit's rows.
class AnimatedMapsModule : public ComputeModule {
public:
    AnimatedMapsModule(const Configuration& config, MemoryResource* memRes);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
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

    // Sets `unit`'s lane tiling to this module's and views its block; compile's last call, and the one a block moved
    // or copied to `unit` takes.
    Result makeView(AnimatedMapsUnit* unit) const;

private:
    ConditionalTableKernels kernels;
};

}  // namespace rl5
