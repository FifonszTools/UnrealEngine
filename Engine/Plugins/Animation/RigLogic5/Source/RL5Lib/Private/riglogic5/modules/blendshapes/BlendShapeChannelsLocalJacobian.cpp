// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/blendshapes/BlendShapeChannelsLocalJacobian.h"

#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeModule.h"
#include "riglogic5/sources/PortObjects.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace {

void positionsOf(ArrayView<Slot> slots, MemoryResource* memRes, Vector<std::uint16_t>* positions) {
    std::size_t span = 0ul;
    for (const Slot slot : slots) {
        span = std::max<std::size_t>(span, static_cast<std::size_t>(slot) + 1ul);
    }
    Vector<std::uint16_t> positionOf{span, kNoPosition, memRes};
    std::uint16_t distinct = 0u;
    positions->reserve(slots.size());
    for (const Slot slot : slots) {
        if (positionOf[slot] == kNoPosition) {
            positionOf[slot] = distinct++;
        }
        positions->push_back(positionOf[slot]);
    }
}

}  // namespace

BlendShapeChannelsLocalJacobian::BlendShapeChannelsLocalJacobian(const BlendShapeChannelsUnit& unit, MemoryResource* memRes) :
    LocalJacobian{memRes},
    reads{memRes},
    writes{memRes} {
    positionsOf(unit.inputSlots, memRes, &reads);
    positionsOf(unit.outputSlots, memRes, &writes);
}

BlendShapeChannelsLocalJacobian::~BlendShapeChannelsLocalJacobian() = default;

LocalJacobian* BlendShapeChannelsModule::createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<BlendShapeChannelsLocalJacobian> alloc{memRes};
    return alloc.newObject(*static_cast<const BlendShapeChannelsUnit*>(unit), alloc.getMemoryResource());
}

void BlendShapeChannelsModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<BlendShapeChannelsLocalJacobian>{memRes}.deleteObject(static_cast<BlendShapeChannelsLocalJacobian*>(jacobian));
}

// Every chunk copies every row: one at each row's channel over its control.
Result BlendShapeChannelsModule::differentiate(const RigInstance& /*unused*/,
                                               const ComputeUnit* /*unused*/,
                                               const ComputeState* /*unused*/,
                                               std::uint32_t /*unused*/,
                                               Lane /*unused*/,
                                               LocalJacobian* out) const {
    const auto& positions = *static_cast<const BlendShapeChannelsLocalJacobian*>(out);
    for (std::size_t row = 0ul; row < positions.reads.size(); ++row) {
        const Result added = out->add(positions.writes[row], positions.reads[row], 1.0f);
        if (!added) {
            return added;
        }
    }
    return Status::Ok;
}

}  // namespace rl5
