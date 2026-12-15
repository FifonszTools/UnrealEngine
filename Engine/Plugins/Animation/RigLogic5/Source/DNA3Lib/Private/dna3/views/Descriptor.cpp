// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Descriptor.h"

#include "dna3/FragmentImpl.h"

#include "dna3/Fragment.h"
#include "dna3/Schema.h"
#include "dna3/Types.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/Schema.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

namespace {

template<std::size_t MemberOffset>
using DescriptorMember = n2io::MemberOf<format::DescriptorUnit, MemberOffset>;

// The read-write touch on a visited field runs the onUnitsMissing cascade
// when DescriptorUnit is not resident (nothing on a non-Mutable backing).
format::DescriptorUnit* materialiseDescriptor(n2io::ResidentImage* image) {
    auto materialiseBuf =
        impl::bufferOf<char, DescriptorMember<offsetof(format::DescriptorUnit, databaseName)>>(ReadWrite{}, image, 0);
    if (!materialiseBuf) {
        return nullptr;
    }
    auto* idx = indexOf<format::DescriptorUnit>(image, 0u);
    if (idx == nullptr) {
        return nullptr;
    }
    const auto unitOff = idx->offset(image->get(0));
    return reinterpret_cast<format::DescriptorUnit*>(image->get(unitOff));
}

}  // namespace

template<class TAccess>
Descriptor<TAccess>::Descriptor(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<char, TAccess>> Descriptor<TAccess>::databaseName() const {
    return impl::bufferOf<char, DescriptorMember<offsetof(format::DescriptorUnit, databaseName)>>(TAccess{}, image_, 0);
}

template<class TAccess>
n2io::Buffer<AccessAs<char, TAccess>> Descriptor<TAccess>::assetName() const {
    return impl::bufferOf<char, DescriptorMember<offsetof(format::DescriptorUnit, assetName)>>(TAccess{}, image_, 0);
}

template<class TAccess>
n2io::Buffer<AccessAs<char, TAccess>> Descriptor<TAccess>::fragmentName() const {
    return impl::bufferOf<char, DescriptorMember<offsetof(format::DescriptorUnit, fragmentName)>>(TAccess{}, image_, 0);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Descriptor<TAccess>::metadataKeys() const {
    return impl::bufferOf<n2io::Buffer<char>, DescriptorMember<offsetof(format::DescriptorUnit, metadataKeys)>>(TAccess{},
                                                                                                                image_,
                                                                                                                0);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Descriptor<TAccess>::metadataValues() const {
    return impl::bufferOf<n2io::Buffer<char>, DescriptorMember<offsetof(format::DescriptorUnit, metadataValues)>>(TAccess{},
                                                                                                                  image_,
                                                                                                                  0);
}

template<class TAccess>
dna3::TranslationMeasure Descriptor<TAccess>::translationMeasure() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->translationMeasure : dna3::TranslationMeasure::Invalid;
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setTranslationMeasure(dna3::TranslationMeasure value) {
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->translationMeasure = value;
    return true;
}

template<class TAccess>
dna3::RotationMeasure Descriptor<TAccess>::rotationMeasure() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->rotationMeasure : dna3::RotationMeasure::Invalid;
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setRotationMeasure(dna3::RotationMeasure value) {
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->rotationMeasure = value;
    return true;
}

template<class TAccess>
tdm::coord_sys Descriptor<TAccess>::coordinateSystem() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->coordinateSystem : tdm::coord_sys{};
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setCoordinateSystem(tdm::coord_sys value) {
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->coordinateSystem = value;
    return true;
}

template<class TAccess>
tdm::rot_seq Descriptor<TAccess>::rotationSequence() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->rotationSequence : tdm::rot_seq::xyz;
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setRotationSequence(tdm::rot_seq value) {
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->rotationSequence = value;
    return true;
}

template<class TAccess>
tdm::rot_sign Descriptor<TAccess>::rotationSigns() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->rotationSigns : tdm::rot_sign{};
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setRotationSigns(tdm::rot_sign value) {
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->rotationSigns = value;
    return true;
}

template<class TAccess>
dna3::FaceWinding Descriptor<TAccess>::faceWindingOrder() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->faceWindingOrder : dna3::FaceWinding::Invalid;
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setFaceWindingOrder(dna3::FaceWinding value) {
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->faceWindingOrder = value;
    return true;
}

template<class TAccess>
std::uint32_t Descriptor<TAccess>::numLODs() const {
    const auto* unit = impl::readyDescriptorOf(image_);
    return unit != nullptr ? unit->numLODs : 0u;
}

template<class TAccess>
template<class, class>
bool Descriptor<TAccess>::setNumLODs(std::uint32_t value) {
    if (value > kMaxNumLODs) {
        return false;
    }
    auto* unit = materialiseDescriptor(image_);
    if (unit == nullptr) {
        return false;
    }
    unit->numLODs = value;
    return true;
}

template<class TAccess>
n2io::Buffer<AccessAs<LODRange, TAccess>> Descriptor<TAccess>::lodSpans() const {
    return impl::bufferOf<LODRange, DescriptorMember<offsetof(format::DescriptorUnit, lodSpans)>>(TAccess{}, image_, 0);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Descriptor<TAccess>::lodGapOffsets() const {
    return impl::bufferOf<std::uint32_t, DescriptorMember<offsetof(format::DescriptorUnit, lodGapOffsets)>>(TAccess{}, image_, 0);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Descriptor<TAccess>::lodGapLengths() const {
    return impl::bufferOf<std::uint32_t, DescriptorMember<offsetof(format::DescriptorUnit, lodGapLengths)>>(TAccess{}, image_, 0);
}

template<class TAccess>
n2io::Buffer<AccessAs<LODRange, TAccess>> Descriptor<TAccess>::lodGaps() const {
    return impl::bufferOf<LODRange, DescriptorMember<offsetof(format::DescriptorUnit, lodGaps)>>(TAccess{}, image_, 0);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Descriptor<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Descriptor<ReadOnly>;

template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setTranslationMeasure<ReadWrite, void>(
    dna3::TranslationMeasure);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setRotationMeasure<ReadWrite, void>(dna3::RotationMeasure);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setCoordinateSystem<ReadWrite, void>(tdm::coord_sys);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setRotationSequence<ReadWrite, void>(tdm::rot_seq);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setRotationSigns<ReadWrite, void>(tdm::rot_sign);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setFaceWindingOrder<ReadWrite, void>(dna3::FaceWinding);
template DNA3API_TEMPLATE_FUNCTION_DEFN bool Descriptor<ReadWrite>::setNumLODs<ReadWrite, void>(std::uint32_t);

}  // namespace dna3
