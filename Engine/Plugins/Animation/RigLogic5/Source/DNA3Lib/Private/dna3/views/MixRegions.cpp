// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MixRegions.h"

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
MixRegions<TAccess>::MixRegions(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MixRegions<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::MixRegionIdTableUnit>>(TAccess{},
                                                                                              image_,
                                                                                              unitId_,
                                                                                              objects::MixRegion);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> MixRegions<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::MixRegionIdTableUnit, offsetof(format::MixRegionIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MixRegion);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> MixRegions<TAccess>::jointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::MixRegionIdTableUnit, offsetof(format::MixRegionIdTableUnit, jointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MixRegion);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> MixRegions<TAccess>::jointWeights() const {
    return impl::bufferOf<
        n2io::Buffer<float>,
        n2io::TableColumnOf<format::MixRegionIdTableUnit, offsetof(format::MixRegionIdTableUnit, jointWeights)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MixRegion);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> MixRegions<TAccess>::splitMapIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::MixRegionIdTableUnit, offsetof(format::MixRegionIdTableUnit, splitMapIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MixRegion);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MixRegions<TAccess>::mixRegionSetIds() const {
    return impl::bufferOf<
        n2io::PersistentId,
        n2io::TableColumnOf<format::MixRegionIdTableUnit, offsetof(format::MixRegionIdTableUnit, mixRegionSetIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MixRegion);
}

template class DNA3API_TEMPLATE_CLASS_DEFN MixRegions<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN MixRegions<ReadOnly>;

}  // namespace dna3
