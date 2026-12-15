// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/PartMembers.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/PersistentId.h>
#include <n2io/Schema.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

template<class TAccess>
PartMembers<TAccess>::PartMembers(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> PartMembers<TAccess>::partIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::MemberOf<format::PartMembersUnit, offsetof(format::PartMembersUnit, partIds)>>(TAccess{},
                                                                                                               image_,
                                                                                                               0u);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::ObjectType, TAccess>> PartMembers<TAccess>::objectTypes() const {
    return impl::bufferOf<n2io::ObjectType,
                          n2io::MemberOf<format::PartMembersUnit, offsetof(format::PartMembersUnit, objectTypes)>>(TAccess{},
                                                                                                                   image_,
                                                                                                                   0u);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> PartMembers<TAccess>::memberIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::MemberOf<format::PartMembersUnit, offsetof(format::PartMembersUnit, memberIds)>>(TAccess{},
                                                                                                                 image_,
                                                                                                                 0u);
}

template class DNA3API_TEMPLATE_CLASS_DEFN PartMembers<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN PartMembers<ReadOnly>;

}  // namespace dna3
