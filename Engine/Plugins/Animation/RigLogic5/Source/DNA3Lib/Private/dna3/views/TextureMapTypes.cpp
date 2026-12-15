// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/TextureMapTypes.h"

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
TextureMapTypes<TAccess>::TextureMapTypes(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> TextureMapTypes<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::TextureMapTypeIdTableUnit>>(TAccess{},
                                                                                                   image_,
                                                                                                   0u,
                                                                                                   objects::TextureMapType);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> TextureMapTypes<TAccess>::names() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::TextureMapTypeIdTableUnit, offsetof(format::TextureMapTypeIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::TextureMapType);
}

template class DNA3API_TEMPLATE_CLASS_DEFN TextureMapTypes<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN TextureMapTypes<ReadOnly>;

}  // namespace dna3
