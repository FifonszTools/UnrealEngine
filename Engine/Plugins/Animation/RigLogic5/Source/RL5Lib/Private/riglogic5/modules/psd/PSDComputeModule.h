// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/psd/LaneKernel.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <cstdint>

namespace rl5 {

struct ActiveFeatures;

namespace psd {

// The lane kernel of the instruction set `features` resolved.
Kernels kernelsOf(const ActiveFeatures& features);

}  // namespace psd

// Controls to PSD controls over `psdControlIdTable`: one ComputeUnit per DNA3 unit, compiled from that unit's
// controls alone or restored from its compiled PSD unit; every output is stored outright
// (`StorePolicy::OverwriteIfExclusive`).
class PSDComputeModule : public ComputeModule {
public:
    explicit PSDComputeModule(const Configuration& config);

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
    Result differentiate(const RigInstance& instance,
                         const ComputeUnit* unit,
                         const ComputeState* state,
                         std::uint32_t chunk,
                         Lane lane,
                         LocalJacobian* out) const override;

    // Sets `unit`'s tiling to this module's and views its block; the last call of compile and of restore, and the one
    // a block moved or copied to `unit` takes.
    Result makeView(PSDComputeUnit* unit) const;

private:
    psd::Kernels kernels;
    LaneTiling tiling;
};

}  // namespace rl5
