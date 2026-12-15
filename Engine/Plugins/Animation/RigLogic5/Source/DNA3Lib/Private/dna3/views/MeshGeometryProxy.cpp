// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MeshGeometryProxy.h"

#include "dna3/DNA.h"
#include "dna3/Schema.h"
#include "dna3/Types.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace n2io {

template<typename T>
using MeshGeometryKey = n2io::EnableProxyFor<T, dna3::MeshGeometry>;

template<typename T>
Proxy<T, MeshGeometryKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, MeshGeometryKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::MeshGeometry));
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::meshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::MeshGeometry, meshId))));
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::positions() const -> Buffer<TVec3> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TVec3>(image, offset + offsetof(dna3::MeshGeometry, positions), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::normals() const -> Buffer<TVec3> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TVec3>(image, offset + offsetof(dna3::MeshGeometry, normals), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::uvSetIds() const -> Buffer<TPersistentId> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TPersistentId>(image, offset + offsetof(dna3::MeshGeometry, uvSetIds), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::uvs() const -> Buffer<Buffer<TVec2>> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<Buffer<TVec2>>(image, offset + offsetof(dna3::MeshGeometry, uvs), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::vertexLayouts() const -> Buffer<TVertexLayout> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TVertexLayout>(image, offset + offsetof(dna3::MeshGeometry, vertexLayouts), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::faceOffsets() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::MeshGeometry, faceOffsets), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::faceLengths() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::MeshGeometry, faceLengths), &gate);
}

template<typename T>
auto Proxy<T, MeshGeometryKey<T>>::faceVertexLayoutIndices() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::MeshGeometry, faceVertexLayoutIndices), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::MeshGeometry, MeshGeometryKey<dna3::MeshGeometry>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::MeshGeometry, MeshGeometryKey<const dna3::MeshGeometry>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::MeshGeometry>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::MeshGeometry>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
