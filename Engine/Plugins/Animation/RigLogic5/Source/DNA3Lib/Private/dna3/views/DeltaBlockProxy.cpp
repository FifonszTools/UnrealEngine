// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/DeltaBlockProxy.h"

#include "dna3/DNA.h"
#include "dna3/Schema.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <cassert>
#include <cstddef>

namespace n2io {

template<typename T>
using DeltaBlockKey = n2io::EnableProxyFor<T, dna3::DeltaBlock>;

template<typename T>
Proxy<T, DeltaBlockKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, DeltaBlockKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::DeltaBlock));
}

template<typename T>
auto Proxy<T, DeltaBlockKey<T>>::deltaGroupId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::DeltaBlock, deltaGroupId))));
}

template<typename T>
auto Proxy<T, DeltaBlockKey<T>>::jointIds() const -> Buffer<TPersistentId> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TPersistentId>(image, offset + offsetof(dna3::DeltaBlock, jointIds), &gate);
}

template<typename T>
auto Proxy<T, DeltaBlockKey<T>>::attributes() const -> Buffer<TJointAttribute> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TJointAttribute>(image, offset + offsetof(dna3::DeltaBlock, attributes), &gate);
}

template<typename T>
auto Proxy<T, DeltaBlockKey<T>>::controlIds() const -> Buffer<TPersistentId> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TPersistentId>(image, offset + offsetof(dna3::DeltaBlock, controlIds), &gate);
}

template<typename T>
auto Proxy<T, DeltaBlockKey<T>>::deltas() const -> Buffer<TFloat> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TFloat>(image, offset + offsetof(dna3::DeltaBlock, deltas), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::DeltaBlock, DeltaBlockKey<dna3::DeltaBlock>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::DeltaBlock, DeltaBlockKey<const dna3::DeltaBlock>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::DeltaBlock>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::DeltaBlock>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
