// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/SkinTransferProxy.h"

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
using SkinTransferKey = n2io::EnableProxyFor<T, dna3::SkinTransfer>;

template<typename T>
Proxy<T, SkinTransferKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, SkinTransferKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::SkinTransfer));
}

template<typename T>
auto Proxy<T, SkinTransferKey<T>>::meshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::SkinTransfer, meshId))));
}

template<typename T>
auto Proxy<T, SkinTransferKey<T>>::targetMeshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::SkinTransfer, targetMeshId))));
}

template<typename T>
auto Proxy<T, SkinTransferKey<T>>::sourceMeshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::SkinTransfer, sourceMeshId))));
}

template<typename T>
auto Proxy<T, SkinTransferKey<T>>::mappings() const -> Buffer<Proxy<TMapping>> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<Proxy<TMapping>>(image, offset + offsetof(dna3::SkinTransfer, mappings), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::SkinTransfer, SkinTransferKey<dna3::SkinTransfer>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::SkinTransfer, SkinTransferKey<const dna3::SkinTransfer>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::SkinTransfer>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::SkinTransfer>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
