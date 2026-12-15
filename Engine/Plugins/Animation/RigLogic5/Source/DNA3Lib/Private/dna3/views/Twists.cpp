// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Twists.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Schema.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

template<class TAccess>
Twists<TAccess>::Twists(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Twists<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::TwistIdTableUnit>>(TAccess{},
                                                                                          image_,
                                                                                          unitId_,
                                                                                          objects::Twist);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Twists<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::TwistIdTableUnit, offsetof(format::TwistIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Twist);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::TwistAxis, TAccess>> Twists<TAccess>::axes() const {
    return impl::bufferOf<dna3::TwistAxis,
                          n2io::TableColumnOf<format::TwistIdTableUnit, offsetof(format::TwistIdTableUnit, axes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Twist);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Twists<TAccess>::inputJointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::TwistIdTableUnit, offsetof(format::TwistIdTableUnit, inputJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Twist);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Twists<TAccess>::outputJointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::TwistIdTableUnit, offsetof(format::TwistIdTableUnit, outputJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Twist);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<dna3::TwistWeight, TAccess>>> Twists<TAccess>::blendWeights() const {
    return impl::bufferOf<n2io::Buffer<dna3::TwistWeight>,
                          n2io::TableColumnOf<format::TwistIdTableUnit, offsetof(format::TwistIdTableUnit, blendWeights)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Twist);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::BlendType, TAccess>> Twists<TAccess>::forms() const {
    return impl::bufferOf<dna3::BlendType,
                          n2io::TableColumnOf<format::TwistIdTableUnit, offsetof(format::TwistIdTableUnit, forms)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Twist);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Twists<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Twists<ReadOnly>;

}  // namespace dna3
