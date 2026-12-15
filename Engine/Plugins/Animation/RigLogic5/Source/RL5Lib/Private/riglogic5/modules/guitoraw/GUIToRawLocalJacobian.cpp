// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/guitoraw/GUIToRawComputeModule.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeUnit.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableLocalJacobian.h"

#include <cstdint>

namespace rl5 {

LocalJacobian* GUIToRawComputeModule::createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<ConditionalTableLocalJacobian> alloc{memRes};
    return alloc.newObject(static_cast<const GUIToRawComputeUnit*>(unit)->table.getNumOutputs(), alloc.getMemoryResource());
}

void GUIToRawComputeModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<ConditionalTableLocalJacobian>{memRes}.deleteObject(static_cast<ConditionalTableLocalJacobian*>(jacobian));
}

// Every chunk is the unit's whole table, each of its outputs stored.
Result GUIToRawComputeModule::differentiate(const RigInstance& instance,
                                            const ComputeUnit* unit,
                                            const ComputeState* /*unused*/,
                                            std::uint32_t /*unused*/,
                                            Lane lane,
                                            LocalJacobian* out) const {
    const auto& compiled = *static_cast<const GUIToRawComputeUnit*>(unit);
    return differentiateLane(compiled.table,
                             instance.values(AddressSpace::Control).data(),
                             compiled.inputSlots.data(),
                             instance.laneStride(),
                             lane,
                             static_cast<ConditionalTableLocalJacobian*>(out));
}

}  // namespace rl5
