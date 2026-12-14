// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeUnit.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableKernels.h"

#include <cstdint>

namespace rl5 {

// GUI controls to raw controls under the mapping set `config.guiMapping` names: one ComputeUnit per unit id
// of a fragment at which its GUIToRawSource holds an output; every output is stored outright
// (`StorePolicy::OverwriteIfExclusive`).
class GUIToRawComputeModule : public ComputeModule {
public:
    GUIToRawComputeModule(const Configuration& config, MemoryResource* memRes);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    // Ok's `data` is 1 when the fragment holds the configured mapping set, entries or none, so the rig can
    // tell a mapping no fragment holds from one that compiles nothing.
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
    Result dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const override;
    // Ok's `data` as compile's, the one the dump recorded.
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

    // Sets `unit`'s tiling to this module's and views its block; the last call of compile and of restore, and the one a
    // block moved or copied to `unit` takes.
    Result makeView(GUIToRawComputeUnit* unit) const;

private:
    // Everything of `unit` the fragment and the reservation decide; compile's verdict.
    Result compileTables(CompileContext* context, GUIToRawComputeUnit* unit) const;
    // The Singleton unit of `fragment`: whether its guiIdTable holds `guiMapping`, waiting while that is listed and
    // not loaded; a fragment listing none keeps nothing.
    Result compileSingleton(const Fragment& fragment, GUIToRawComputeUnit* unit) const;
    // The Singleton unit of `fragment` from its compiled unit at id 0: refused where the value is no set Held or None or
    // the padding is not zero.
    Result restoreSingleton(const Fragment& fragment, GUIToRawComputeUnit* unit) const;

    PersistentId guiMapping;
    ConditionalTableKernels kernels;
};

}  // namespace rl5
