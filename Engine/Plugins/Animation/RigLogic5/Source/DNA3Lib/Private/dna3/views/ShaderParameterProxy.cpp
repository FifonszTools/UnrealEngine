// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/ShaderParameterProxy.h"

#include "dna3/DNA.h"
#include "dna3/Schema.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/TypeDefs.h>

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace n2io {

template<typename T>
using ShaderParameterKey = n2io::EnableProxyFor<T, dna3::ShaderParameter>;

template<typename T>
Proxy<T, ShaderParameterKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, ShaderParameterKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::ShaderParameter));
}

template<typename T>
auto Proxy<T, ShaderParameterKey<T>>::name() const -> Buffer<TChar> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TChar>(image, offset + offsetof(dna3::ShaderParameter, name), &gate);
}

template<typename T>
auto Proxy<T, ShaderParameterKey<T>>::value() const -> TFloat& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TFloat*>(const_cast<char*>(image->get(offset + offsetof(dna3::ShaderParameter, value))));
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::ShaderParameter, ShaderParameterKey<dna3::ShaderParameter>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::ShaderParameter, ShaderParameterKey<const dna3::ShaderParameter>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::ShaderParameter>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::ShaderParameter>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
