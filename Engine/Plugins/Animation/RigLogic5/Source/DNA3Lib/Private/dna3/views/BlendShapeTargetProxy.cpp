// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/BlendShapeTargetProxy.h"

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
using BlendShapeTargetKey = n2io::EnableProxyFor<T, dna3::BlendShapeTarget>;

template<typename T>
Proxy<T, BlendShapeTargetKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, BlendShapeTargetKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::BlendShapeTarget));
}

template<typename T>
auto Proxy<T, BlendShapeTargetKey<T>>::meshId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::BlendShapeTarget, meshId))));
}

template<typename T>
auto Proxy<T, BlendShapeTargetKey<T>>::blendShapeChannelIds() const -> Buffer<TPersistentId> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TPersistentId>(image, offset + offsetof(dna3::BlendShapeTarget, blendShapeChannelIds), &gate);
}

template<typename T>
auto Proxy<T, BlendShapeTargetKey<T>>::targetOffsets() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::BlendShapeTarget, targetOffsets), &gate);
}

template<typename T>
auto Proxy<T, BlendShapeTargetKey<T>>::targetLengths() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::BlendShapeTarget, targetLengths), &gate);
}

template<typename T>
auto Proxy<T, BlendShapeTargetKey<T>>::vertexIndices() const -> Buffer<TUint32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUint32>(image, offset + offsetof(dna3::BlendShapeTarget, vertexIndices), &gate);
}

template<typename T>
auto Proxy<T, BlendShapeTargetKey<T>>::deltas() const -> Buffer<TVec3> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TVec3>(image, offset + offsetof(dna3::BlendShapeTarget, deltas), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::BlendShapeTarget, BlendShapeTargetKey<dna3::BlendShapeTarget>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::BlendShapeTarget, BlendShapeTargetKey<const dna3::BlendShapeTarget>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::BlendShapeTarget>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::BlendShapeTarget>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
