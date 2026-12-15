// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/RigLogic.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Slots.h"

namespace rl5 {

Binding::Binding(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Binding::~Binding() = default;

Binding* Binding::create(MemoryResource* memRes) {
    PolyAllocator<Binding> alloc{memRes};
    Binding* instance = alloc.allocateObject(1);
    new (instance) Binding(alloc.getMemoryResource());
    return instance;
}

void Binding::destroy(const Binding* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<Binding*>(instance);
    PolyAllocator<Binding> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

AddressSpace Binding::addressSpace() const {
    return pImpl->space;
}

ConstArrayView<Slot> Binding::slots() const {
    return ConstArrayView<Slot>{pImpl->slotList};
}

Generation Binding::generation() const {
    return pImpl->boundGeneration;
}

}  // namespace rl5
