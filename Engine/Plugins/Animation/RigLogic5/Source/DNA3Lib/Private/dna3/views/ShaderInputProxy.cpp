// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/ShaderInputProxy.h"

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
using ShaderInputKey = n2io::EnableProxyFor<T, dna3::ShaderInput>;

template<typename T>
Proxy<T, ShaderInputKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, ShaderInputKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::ShaderInput));
}

template<typename T>
auto Proxy<T, ShaderInputKey<T>>::name() const -> Buffer<TChar> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TChar>(image, offset + offsetof(dna3::ShaderInput, name), &gate);
}

template<typename T>
auto Proxy<T, ShaderInputKey<T>>::textureMapTypeId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::ShaderInput, textureMapTypeId))));
}

template<typename T>
auto Proxy<T, ShaderInputKey<T>>::uvSetId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(const_cast<char*>(image->get(offset + offsetof(dna3::ShaderInput, uvSetId))));
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::ShaderInput, ShaderInputKey<dna3::ShaderInput>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::ShaderInput, ShaderInputKey<const dna3::ShaderInput>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::ShaderInput>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::ShaderInput>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
