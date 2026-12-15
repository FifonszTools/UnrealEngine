// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/Differentiator.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Differentiation.h"
#include "riglogic5/riglogic/RigInstance.h"

namespace rl5 {

DifferentiationInstance::DifferentiationInstance(Lane numLanes, Generation generation, MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes, numLanes, generation)} {
}

DifferentiationInstance::~DifferentiationInstance() = default;

DifferentiationInstance* DifferentiationInstance::create(const Differentiator& differentiator,
                                                         const RigInstance& instance,
                                                         MemoryResource* memRes) {
    AlignedDefaultAllocator<DifferentiationInstance> alloc{memRes};
    DifferentiationInstance* derivatives = alloc.allocateObject(1);
    new (derivatives) DifferentiationInstance(instance.lanes(), instance.generation(), alloc.getMemoryResource());
    differentiator.rebind(derivatives);
    return derivatives;
}

void DifferentiationInstance::destroy(const DifferentiationInstance* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<DifferentiationInstance*>(instance);
    AlignedDefaultAllocator<DifferentiationInstance> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

Lane DifferentiationInstance::lanes() const {
    return pImpl->numLanes;
}

Generation DifferentiationInstance::generation() const {
    return pImpl->boundGeneration;
}

const SparseJacobian& DifferentiationInstance::jacobian(Lane lane) const {
    return (lane < pImpl->numLanes) ? pImpl->lanes[lane].view : pImpl->empty;
}

}  // namespace rl5
