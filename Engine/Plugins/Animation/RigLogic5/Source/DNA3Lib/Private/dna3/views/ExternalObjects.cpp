// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/ExternalObjects.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/PersistentId.h>
#include <n2io/Schema.h>

#include <cstddef>

namespace dna3 {

template<class TAccess>
ExternalObjects<TAccess>::ExternalObjects(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> ExternalObjects<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::ExternalObjectIdTableUnit>>(TAccess{},
                                                                                                   image_,
                                                                                                   0u,
                                                                                                   objects::ExternalObject);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> ExternalObjects<TAccess>::names() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::ExternalObjectIdTableUnit, offsetof(format::ExternalObjectIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::ExternalObject);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> ExternalObjects<TAccess>::types() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::ExternalObjectIdTableUnit, offsetof(format::ExternalObjectIdTableUnit, types)>>(
        TAccess{},
        image_,
        0u,
        objects::ExternalObject);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> ExternalObjects<TAccess>::keys() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::ExternalObjectIdTableUnit, offsetof(format::ExternalObjectIdTableUnit, keys)>>(
        TAccess{},
        image_,
        0u,
        objects::ExternalObject);
}

template class DNA3API_TEMPLATE_CLASS_DEFN ExternalObjects<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN ExternalObjects<ReadOnly>;

}  // namespace dna3
