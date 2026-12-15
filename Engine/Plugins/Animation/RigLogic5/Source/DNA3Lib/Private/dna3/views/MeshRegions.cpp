// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MeshRegions.h"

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
MeshRegions<TAccess>::MeshRegions(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MeshRegions<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::MeshRegionIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               unitId_,
                                                                                               objects::MeshRegion);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> MeshRegions<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::MeshRegionIdTableUnit, offsetof(format::MeshRegionIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MeshRegion);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MeshRegions<TAccess>::meshIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::MeshRegionIdTableUnit, offsetof(format::MeshRegionIdTableUnit, meshIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MeshRegion);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MeshRegions<TAccess>::splitMapIds() const {
    return impl::bufferOf<
        n2io::PersistentId,
        n2io::TableColumnOf<format::MeshRegionIdTableUnit, offsetof(format::MeshRegionIdTableUnit, splitMapIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MeshRegion);
}

template class DNA3API_TEMPLATE_CLASS_DEFN MeshRegions<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN MeshRegions<ReadOnly>;

}  // namespace dna3
