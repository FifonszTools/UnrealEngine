// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/PartRoles.h"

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
PartRoles<TAccess>::PartRoles(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> PartRoles<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::PartRoleIdTableUnit>>(TAccess{},
                                                                                             image_,
                                                                                             0u,
                                                                                             objects::PartRole);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> PartRoles<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::PartRoleIdTableUnit, offsetof(format::PartRoleIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::PartRole);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> PartRoles<TAccess>::vocabularyIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::PartRoleIdTableUnit, offsetof(format::PartRoleIdTableUnit, vocabularyIds)>>(
        TAccess{},
        image_,
        0u,
        objects::PartRole);
}

template<class TAccess>
n2io::Buffer<AccessAs<PartRoleType, TAccess>> PartRoles<TAccess>::types() const {
    return impl::bufferOf<PartRoleType,
                          n2io::TableColumnOf<format::PartRoleIdTableUnit, offsetof(format::PartRoleIdTableUnit, types)>>(
        TAccess{},
        image_,
        0u,
        objects::PartRole);
}

template class DNA3API_TEMPLATE_CLASS_DEFN PartRoles<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN PartRoles<ReadOnly>;

}  // namespace dna3
