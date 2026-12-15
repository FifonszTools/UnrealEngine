// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Swings.h"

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
Swings<TAccess>::Swings(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Swings<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::SwingIdTableUnit>>(TAccess{},
                                                                                          image_,
                                                                                          unitId_,
                                                                                          objects::Swing);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Swings<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::SwingIdTableUnit, offsetof(format::SwingIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Swing);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::TwistAxis, TAccess>> Swings<TAccess>::axes() const {
    return impl::bufferOf<dna3::TwistAxis,
                          n2io::TableColumnOf<format::SwingIdTableUnit, offsetof(format::SwingIdTableUnit, axes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Swing);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Swings<TAccess>::inputJointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::SwingIdTableUnit, offsetof(format::SwingIdTableUnit, inputJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Swing);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Swings<TAccess>::outputJointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::SwingIdTableUnit, offsetof(format::SwingIdTableUnit, outputJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Swing);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> Swings<TAccess>::blendWeights() const {
    return impl::bufferOf<n2io::Buffer<float>,
                          n2io::TableColumnOf<format::SwingIdTableUnit, offsetof(format::SwingIdTableUnit, blendWeights)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Swing);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::BlendType, TAccess>> Swings<TAccess>::forms() const {
    return impl::bufferOf<dna3::BlendType,
                          n2io::TableColumnOf<format::SwingIdTableUnit, offsetof(format::SwingIdTableUnit, forms)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Swing);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Swings<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Swings<ReadOnly>;

}  // namespace dna3
