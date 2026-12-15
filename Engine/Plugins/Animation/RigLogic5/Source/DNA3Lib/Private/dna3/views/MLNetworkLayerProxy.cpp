// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MLNetworkLayerProxy.h"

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
using MLNetworkLayerKey = n2io::EnableProxyFor<T, dna3::MLNetworkLayer>;

template<typename T>
Proxy<T, MLNetworkLayerKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, MLNetworkLayerKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::MLNetworkLayer));
}

template<typename T>
auto Proxy<T, MLNetworkLayerKey<T>>::numInputs() const -> TUInt32& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TUInt32*>(const_cast<char*>(image->get(offset + offsetof(dna3::MLNetworkLayer, numInputs))));
}

template<typename T>
auto Proxy<T, MLNetworkLayerKey<T>>::numOutputs() const -> TUInt32& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TUInt32*>(const_cast<char*>(image->get(offset + offsetof(dna3::MLNetworkLayer, numOutputs))));
}

template<typename T>
auto Proxy<T, MLNetworkLayerKey<T>>::activationFunction() const -> TActivationFunction& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TActivationFunction*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLNetworkLayer, activationFunction))));
}

template<typename T>
auto Proxy<T, MLNetworkLayerKey<T>>::activationParams() const -> Buffer<TFloat> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TFloat>(image, offset + offsetof(dna3::MLNetworkLayer, activationParams), &gate);
}

template<typename T>
auto Proxy<T, MLNetworkLayerKey<T>>::biases() const -> Buffer<TFloat> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TFloat>(image, offset + offsetof(dna3::MLNetworkLayer, biases), &gate);
}

template<typename T>
auto Proxy<T, MLNetworkLayerKey<T>>::weights() const -> Buffer<TFloat> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TFloat>(image, offset + offsetof(dna3::MLNetworkLayer, weights), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::MLNetworkLayer, MLNetworkLayerKey<dna3::MLNetworkLayer>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<const dna3::MLNetworkLayer, MLNetworkLayerKey<const dna3::MLNetworkLayer>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::MLNetworkLayer>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::MLNetworkLayer>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
