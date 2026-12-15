// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Parts.h"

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
Parts<TAccess>::Parts(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Parts<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::PartIdTableUnit>>(TAccess{}, image_, 0u, objects::Part);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Parts<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::PartIdTableUnit, offsetof(format::PartIdTableUnit, names)>>(TAccess{},
                                                                                                                  image_,
                                                                                                                  0u,
                                                                                                                  objects::Part);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Parts<TAccess>::partTypeIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::PartIdTableUnit, offsetof(format::PartIdTableUnit, partTypeIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Part);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Parts<TAccess>::parentIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::PartIdTableUnit, offsetof(format::PartIdTableUnit, parentIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Part);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Parts<TAccess>::mirrorIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::PartIdTableUnit, offsetof(format::PartIdTableUnit, mirrorIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Part);
}

template<class TAccess>
n2io::Buffer<AccessAs<SymmetrySide, TAccess>> Parts<TAccess>::sides() const {
    return impl::bufferOf<SymmetrySide, n2io::TableColumnOf<format::PartIdTableUnit, offsetof(format::PartIdTableUnit, sides)>>(
        TAccess{},
        image_,
        0u,
        objects::Part);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Parts<TAccess>::vocabularyIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::PartIdTableUnit, offsetof(format::PartIdTableUnit, vocabularyIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Part);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Parts<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Parts<ReadOnly>;

}  // namespace dna3
