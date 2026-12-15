// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MLGatherProxy.h"

#include "dna3/DNA.h"
#include "dna3/Schema.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace n2io {

template<typename T>
using MLGatherKey = n2io::EnableProxyFor<T, dna3::MLGather>;

template<typename T>
Proxy<T, MLGatherKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, MLGatherKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::MLGather));
}

template<typename T>
auto Proxy<T, MLGatherKey<T>>::mlOperationId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::MLGather, mlOperationId))));
}

template<typename T>
auto Proxy<T, MLGatherKey<T>>::inputControlIds() const -> Buffer<TPersistentId> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TPersistentId>(image, offset + offsetof(dna3::MLGather, inputControlIds), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::MLGather, MLGatherKey<dna3::MLGather>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::MLGather, MLGatherKey<const dna3::MLGather>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::MLGather>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::MLGather>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
