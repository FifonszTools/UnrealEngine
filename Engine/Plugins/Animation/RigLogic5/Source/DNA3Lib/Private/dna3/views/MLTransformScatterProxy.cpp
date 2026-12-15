// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MLTransformScatterProxy.h"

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
using MLTransformScatterKey = n2io::EnableProxyFor<T, dna3::MLTransformScatter>;

template<typename T>
Proxy<T, MLTransformScatterKey<T>>::Proxy(TImage image_, AbsOffType offset_, const GenerationGate* parent) :
    image{image_},
    offset{offset_},
    gate{image_, offset_, parent} {
}

template<typename T>
bool Proxy<T, MLTransformScatterKey<T>>::valid() const {
    return gate.valid(image, offset, sizeof(dna3::MLTransformScatter));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::mlOperationId() const -> TPersistentId& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TPersistentId*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLTransformScatter, mlOperationId))));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::coordinateSystem() const -> TCoordSys& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TCoordSys*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLTransformScatter, coordinateSystem))));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::rotationSequence() const -> TRotSeq& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TRotSeq*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLTransformScatter, rotationSequence))));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::rotationSigns() const -> TRotSign& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TRotSign*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLTransformScatter, rotationSigns))));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::translationMeasure() const -> TTranslationMeasure& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TTranslationMeasure*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLTransformScatter, translationMeasure))));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::rotationMeasure() const -> TRotationMeasure& {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return *reinterpret_cast<TRotationMeasure*>(
        const_cast<char*>(image->get(offset + offsetof(dna3::MLTransformScatter, rotationMeasure))));
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::outputJointIds() const -> Buffer<TPersistentId> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TPersistentId>(image, offset + offsetof(dna3::MLTransformScatter, outputJointIds), &gate);
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::outputAttributes() const -> Buffer<TJointAttribute> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TJointAttribute>(image, offset + offsetof(dna3::MLTransformScatter, outputAttributes), &gate);
}

template<typename T>
auto Proxy<T, MLTransformScatterKey<T>>::sourceIndices() const -> Buffer<TUInt32> {
    assert(valid() && "Proxy accessor on stale handle - re-acquire the entry after structural mutation");
    return Buffer<TUInt32>(image, offset + offsetof(dna3::MLTransformScatter, sourceIndices), &gate);
}

DNA3_IGNORE_DLL_INTERFACE_PUSH
template class DNA3API_TEMPLATE_CLASS_DEFN Proxy<dna3::MLTransformScatter, MLTransformScatterKey<dna3::MLTransformScatter>>;
template class DNA3API_TEMPLATE_CLASS_DEFN
    Proxy<const dna3::MLTransformScatter, MLTransformScatterKey<const dna3::MLTransformScatter>>;

template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<dna3::MLTransformScatter>>;
template class DNA3API_TEMPLATE_CLASS_DEFN Buffer<Proxy<const dna3::MLTransformScatter>>;
DNA3_IGNORE_DLL_INTERFACE_POP

}  // namespace n2io
