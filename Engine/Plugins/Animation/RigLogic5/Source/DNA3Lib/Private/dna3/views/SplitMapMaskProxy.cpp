// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/SplitMapMaskProxy.h"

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
using SplitMapMaskKey = n2io::EnableProxyFor<T, dna3::SplitMapMask>;

template<typename T>
Proxy<T, SplitMapMaskKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, SplitMapMaskKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::SplitMapMask));
}

template<typename T>
auto Proxy<T, SplitMapMaskKey<T>>::splitMapId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::SplitMapMask, splitMapId))));
}

template<typename T>
auto Proxy<T, SplitMapMaskKey<T>>::meshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::SplitMapMask, meshId))));
}

template<typename T>
auto Proxy<T, SplitMapMaskKey<T>>::weights() const -> Buffer<TFloat> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TFloat>(image, offset + offsetof(dna3::SplitMapMask, weights), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::SplitMapMask, SplitMapMaskKey<dna3::SplitMapMask>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::SplitMapMask, SplitMapMaskKey<const dna3::SplitMapMask>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::SplitMapMask>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::SplitMapMask>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
