// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/RigInstance.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Instances.h"
#include "riglogic5/riglogic/RigLogic.h"
#include "riglogic5/riglogic/Slots.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

RigInstance::RigInstance(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

RigInstance::~RigInstance() = default;

RigInstance* RigInstance::create(const RigLogic& rig, Lane numLanes, std::uint32_t numThreads, MemoryResource* memRes) {
    AlignedDefaultAllocator<RigInstance> alloc{memRes};
    RigInstance* instance = alloc.allocateObject(1);
    new (instance) RigInstance(alloc.getMemoryResource());
    rig.reconfigure(instance, numLanes, numThreads);
    return instance;
}

void RigInstance::destroy(const RigInstance* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<RigInstance*>(instance);
    AlignedDefaultAllocator<RigInstance> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

Lane RigInstance::lanes() const {
    return pImpl->numLanes;
}

std::uint32_t RigInstance::threads() const {
    return pImpl->numThreads;
}

Lane RigInstance::laneStride() const {
    return pImpl->values.laneStride;
}

Generation RigInstance::generation() const {
    return pImpl->boundGeneration;
}

Result RigInstance::setLOD(Lane lane, std::uint32_t lod) {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    if (!pImpl->current()) {
        return Status::StaleGeneration;
    }
    if ((lod != inactive()) && (lod >= pImpl->partition.numLODs)) {
        return Status::UnknownLOD;
    }
    if (lod == pImpl->partition.lodOfLane[lane]) {
        return Status::Ok;
    }
    pImpl->partition.setLOD(lane, lod);
    if (lod == inactive()) {
        return Status::Ok;
    }
    // Eager: a reset at the next evaluate would erase what the host writes through `values` into
    // module-owned slots between setLOD and evaluate, and no step may touch slots outside its own.
    pImpl->reset(lane);
    return Status::Ok;
}

std::uint32_t RigInstance::lod(Lane lane) const {
    return (lane < pImpl->numLanes) ? pImpl->partition.lodOfLane[lane] : 0u;
}

Result RigInstance::setLane(Lane destination, Lane source) {
    if ((destination >= pImpl->numLanes) || (source >= pImpl->numLanes)) {
        return Status::UnknownLane;
    }
    if (!pImpl->current()) {
        return Status::StaleGeneration;
    }
    if (destination == source) {
        return Status::Ok;
    }
    pImpl->values.copyLane(destination, source);
    const std::uint32_t lod = pImpl->partition.lodOfLane[source];
    if (lod != pImpl->partition.lodOfLane[destination]) {
        pImpl->partition.setLOD(destination, lod);
    }
    if (lod != inactive()) {
        pImpl->partition.setLOD(source, inactive());
    }
    return Status::Ok;
}

Generation RigInstance::laneGeneration() const {
    return pImpl->partition.generation;
}

Result RigInstance::setControl(Lane lane, PersistentId control, float value) {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    if (!pImpl->current()) {
        return Status::StaleGeneration;
    }
    const SlotTables* tables = pImpl->tables;
    const Slot slot = tables->slots.slotOf(AddressSpace::Control, control);
    if (slot == kInvalidSlot) {
        return Status::UnknownObject;
    }
    if (pImpl->plan->writtenByModule(AddressSpace::Control, slot)) {
        return Status::SlotWrittenByModule;
    }
    pImpl->values.row(AddressSpace::Control, slot)[lane] = value;
    return Status::Ok;
}

float RigInstance::control(Lane lane, PersistentId control) const {
    if (!pImpl->current()) {
        return 0.0f;
    }
    const Slot slot = pImpl->tables->slots.slotOf(AddressSpace::Control, control);
    if ((lane >= pImpl->numLanes) || (slot == kInvalidSlot)) {
        return 0.0f;
    }
    return pImpl->values.row(AddressSpace::Control, slot)[lane];
}

Result RigInstance::setTransform(Lane lane, PersistentId joint, JointAttribute attribute, float value) {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    if (!pImpl->current()) {
        return Status::StaleGeneration;
    }
    const SlotTables* tables = pImpl->tables;
    const Slot slot = tables->slots.slotOf(joint, attribute);
    if (slot == kInvalidSlot) {
        return Status::UnknownObject;
    }
    if (pImpl->plan->writtenByModule(AddressSpace::Transform, slot)) {
        return Status::SlotWrittenByModule;
    }
    pImpl->values.row(AddressSpace::Transform, slot)[lane] = value;
    return Status::Ok;
}

Result RigInstance::setTransform(Lane lane, PersistentId joint, const fquat& rotation) {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    if (!pImpl->current()) {
        return Status::StaleGeneration;
    }
    const SlotTables* tables = pImpl->tables;
    if (tables->slots.transformLayout.rotationType != RotationType::Quaternions) {
        return Status::UnknownObject;
    }
    const Slot first = tables->slots.slotOf(joint, JointAttribute::QuaternionX);
    if (first == kInvalidSlot) {
        return Status::UnknownObject;
    }
    for (std::size_t i = 0ul; i < 4ul; ++i) {
        if (pImpl->plan->writtenByModule(AddressSpace::Transform, static_cast<Slot>(first + i))) {
            return Status::SlotWrittenByModule;
        }
    }
    const float components[] = {rotation.x, rotation.y, rotation.z, rotation.w};
    for (std::size_t i = 0ul; i < 4ul; ++i) {
        pImpl->values.row(AddressSpace::Transform, static_cast<Slot>(first + i))[lane] = components[i];
    }
    return Status::Ok;
}

float RigInstance::transform(Lane lane, PersistentId joint, JointAttribute attribute) const {
    if (!pImpl->current()) {
        return 0.0f;
    }
    const Slot slot = pImpl->tables->slots.slotOf(joint, attribute);
    if ((lane >= pImpl->numLanes) || (slot == kInvalidSlot)) {
        return 0.0f;
    }
    return pImpl->values.row(AddressSpace::Transform, slot)[lane];
}

Result RigInstance::setMask(Lane lane, PersistentId region, float weight) {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    if (!pImpl->current()) {
        return Status::StaleGeneration;
    }
    const Slot slot = pImpl->tables->slots.slotOf(AddressSpace::Mask, region);
    if (slot == kInvalidSlot) {
        return Status::UnknownObject;
    }
    // No module's write kinds include MeshRegion, so a Mask slot is never module-written.
    pImpl->values.row(AddressSpace::Mask, slot)[lane] = weight;
    return Status::Ok;
}

// An unknown region or lane reads as the default weight: the query has no Status channel.
float RigInstance::mask(Lane lane, PersistentId region) const {
    if (!pImpl->current()) {
        return 1.0f;
    }
    const Slot slot = pImpl->tables->slots.slotOf(AddressSpace::Mask, region);
    if ((lane >= pImpl->numLanes) || (slot == kInvalidSlot)) {
        return 1.0f;
    }
    return pImpl->values.row(AddressSpace::Mask, slot)[lane];
}

Result RigInstance::setBound(Lane lane, const Binding& binding, ConstArrayView<float> values) {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    const SlotTables* tables = pImpl->tables;
    const auto slots = binding.slots();
    const AddressSpace addressSpace = binding.addressSpace();
    if (!pImpl->current() || (binding.generation() != pImpl->boundGeneration)) {
        return Status::StaleGeneration;
    }
    if (!isScalar(addressSpace) || (values.size() != slots.size())) {
        return Status::UnknownObject;
    }
    // A binding resolved against another rig carries slots this one may not have.
    const Slot length = tables->lengths[spaceIndex(addressSpace)];
    for (const Slot slot : slots) {
        if (slot >= length) {
            return Status::UnknownObject;
        }
    }
    for (const Slot slot : slots) {
        if (pImpl->plan->writtenByModule(addressSpace, slot)) {
            return Status::SlotWrittenByModule;
        }
    }
    for (std::size_t i = 0ul; i < slots.size(); ++i) {
        pImpl->values.row(addressSpace, slots[i])[lane] = values[i];
    }
    return Status::Ok;
}

Result RigInstance::bound(Lane lane, const Binding& binding, ArrayView<float> values) const {
    if (lane >= pImpl->numLanes) {
        return Status::UnknownLane;
    }
    const auto slots = binding.slots();
    const AddressSpace addressSpace = binding.addressSpace();
    if (!pImpl->current() || (binding.generation() != pImpl->boundGeneration)) {
        return Status::StaleGeneration;
    }
    if (!isScalar(addressSpace) || (values.size() != slots.size())) {
        return Status::UnknownObject;
    }
    const Slot length = pImpl->tables->lengths[spaceIndex(addressSpace)];
    for (const Slot slot : slots) {
        if (slot >= length) {
            return Status::UnknownObject;
        }
    }
    for (std::size_t i = 0ul; i < slots.size(); ++i) {
        values[i] = pImpl->values.row(addressSpace, slots[i])[lane];
    }
    return Status::Ok;
}

ConstArrayView<float> RigInstance::values(AddressSpace addressSpace) const {
    if (!isScalar(addressSpace)) {
        return {};
    }
    return ConstArrayView<float>{pImpl->values.spaces[spaceIndex(addressSpace)]};
}

ArrayView<float> RigInstance::values(AddressSpace addressSpace) {
    if (!isScalar(addressSpace)) {
        return {};
    }
    return ArrayView<float>{pImpl->values.spaces[spaceIndex(addressSpace)]};
}

Result RigInstance::synchronize(AddressSpace /*unused*/, SyncDirection /*unused*/) {
    return Status::Ok;
}

}  // namespace rl5
