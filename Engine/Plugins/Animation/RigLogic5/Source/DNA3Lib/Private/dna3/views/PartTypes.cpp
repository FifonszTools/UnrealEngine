// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/PartTypes.h"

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
PartTypes<TAccess>::PartTypes(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> PartTypes<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::PartTypeIdTableUnit>>(TAccess{},
                                                                                             image_,
                                                                                             0u,
                                                                                             objects::PartType);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> PartTypes<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::PartTypeIdTableUnit, offsetof(format::PartTypeIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::PartType);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> PartTypes<TAccess>::vocabularyIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::PartTypeIdTableUnit, offsetof(format::PartTypeIdTableUnit, vocabularyIds)>>(
        TAccess{},
        image_,
        0u,
        objects::PartType);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> PartTypes<TAccess>::allowedParentIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::PartTypeIdTableUnit, offsetof(format::PartTypeIdTableUnit, allowedParentIds)>>(
        TAccess{},
        image_,
        0u,
        objects::PartType);
}

template<class TAccess>
n2io::Buffer<AccessAs<PartTypeRequirement, TAccess>> PartTypes<TAccess>::requirements() const {
    return impl::bufferOf<PartTypeRequirement,
                          n2io::TableColumnOf<format::PartTypeIdTableUnit, offsetof(format::PartTypeIdTableUnit, requirements)>>(
        TAccess{},
        image_,
        0u,
        objects::PartType);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<SymmetrySide, TAccess>>> PartTypes<TAccess>::allowedSides() const {
    return impl::bufferOf<n2io::Buffer<SymmetrySide>,
                          n2io::TableColumnOf<format::PartTypeIdTableUnit, offsetof(format::PartTypeIdTableUnit, allowedSides)>>(
        TAccess{},
        image_,
        0u,
        objects::PartType);
}

template class DNA3API_TEMPLATE_CLASS_DEFN PartTypes<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN PartTypes<ReadOnly>;

}  // namespace dna3
