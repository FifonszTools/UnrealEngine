// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MeshSymmetryProxy.h"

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
using MeshSymmetryKey = n2io::EnableProxyFor<T, dna3::MeshSymmetry>;

template<typename T>
Proxy<T, MeshSymmetryKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, MeshSymmetryKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::MeshSymmetry));
}

template<typename T>
auto Proxy<T, MeshSymmetryKey<T>>::meshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::MeshSymmetry, meshId))));
}

template<typename T>
auto Proxy<T, MeshSymmetryKey<T>>::vertexPairings() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::MeshSymmetry, vertexPairings), &gate);
}

template<typename T>
auto Proxy<T, MeshSymmetryKey<T>>::vertexSides() const -> Buffer<TSymmetrySide> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TSymmetrySide>(image, offset + offsetof(dna3::MeshSymmetry, vertexSides), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::MeshSymmetry, MeshSymmetryKey<dna3::MeshSymmetry>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::MeshSymmetry, MeshSymmetryKey<const dna3::MeshSymmetry>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::MeshSymmetry>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::MeshSymmetry>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
