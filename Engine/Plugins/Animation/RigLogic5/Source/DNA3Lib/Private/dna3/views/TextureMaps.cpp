// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/TextureMaps.h"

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
TextureMaps<TAccess>::TextureMaps(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> TextureMaps<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::TextureMapIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               0u,
                                                                                               objects::TextureMap);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> TextureMaps<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::TextureMapIdTableUnit, offsetof(format::TextureMapIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::TextureMap);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> TextureMaps<TAccess>::textureMapTypeIds() const {
    return impl::bufferOf<
        n2io::PersistentId,
        n2io::TableColumnOf<format::TextureMapIdTableUnit, offsetof(format::TextureMapIdTableUnit, textureMapTypeIds)>>(
        TAccess{},
        image_,
        0u,
        objects::TextureMap);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint8_t, TAccess>> TextureMaps<TAccess>::isBaseFlags() const {
    return impl::bufferOf<
        std::uint8_t,
        n2io::TableColumnOf<format::TextureMapIdTableUnit, offsetof(format::TextureMapIdTableUnit, isBaseFlags)>>(
        TAccess{},
        image_,
        0u,
        objects::TextureMap);
}

template class DNA3API_TEMPLATE_CLASS_DEFN TextureMaps<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN TextureMaps<ReadOnly>;

}  // namespace dna3
