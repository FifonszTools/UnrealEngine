// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/SplitJoints.h"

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
SplitJoints<TAccess>::SplitJoints(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> SplitJoints<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::SplitJointIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               0u,
                                                                                               objects::SplitJoint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> SplitJoints<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::SplitJointIdTableUnit, offsetof(format::SplitJointIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::SplitJoint);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> SplitJoints<TAccess>::multipliers() const {
    return impl::
        bufferOf<float, n2io::TableColumnOf<format::SplitJointIdTableUnit, offsetof(format::SplitJointIdTableUnit, multipliers)>>(
            TAccess{},
            image_,
            0u,
            objects::SplitJoint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec4, TAccess>> SplitJoints<TAccess>::rotations() const {
    return impl::bufferOf<tdm::fvec4,
                          n2io::TableColumnOf<format::SplitJointIdTableUnit, offsetof(format::SplitJointIdTableUnit, rotations)>>(
        TAccess{},
        image_,
        0u,
        objects::SplitJoint);
}

template<class TAccess>
n2io::Buffer<AccessAs<JointAttribute4, TAccess>> SplitJoints<TAccess>::rotationAttributes() const {
    return impl::bufferOf<
        JointAttribute4,
        n2io::TableColumnOf<format::SplitJointIdTableUnit, offsetof(format::SplitJointIdTableUnit, rotationAttributes)>>(
        TAccess{},
        image_,
        0u,
        objects::SplitJoint);
}

template class DNA3API_TEMPLATE_CLASS_DEFN SplitJoints<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN SplitJoints<ReadOnly>;

}  // namespace dna3
