// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/JointSymmetries.h"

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
JointSymmetries<TAccess>::JointSymmetries(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> JointSymmetries<TAccess>::jointIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::MemberOf<format::JointSymmetryUnit, offsetof(format::JointSymmetryUnit, jointIds)>>(TAccess{},
                                                                                                                    image_,
                                                                                                                    unitId_);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> JointSymmetries<TAccess>::mirrorJointIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::MemberOf<format::JointSymmetryUnit, offsetof(format::JointSymmetryUnit, mirrorJointIds)>>(
        TAccess{},
        image_,
        unitId_);
}

template<class TAccess>
n2io::Buffer<AccessAs<SymmetrySide, TAccess>> JointSymmetries<TAccess>::sides() const {
    return impl::bufferOf<SymmetrySide, n2io::MemberOf<format::JointSymmetryUnit, offsetof(format::JointSymmetryUnit, sides)>>(
        TAccess{},
        image_,
        unitId_);
}

template class DNA3API_TEMPLATE_CLASS_DEFN JointSymmetries<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN JointSymmetries<ReadOnly>;

}  // namespace dna3
