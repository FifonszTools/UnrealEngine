// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/DirectionConstraints.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Schema.h>

#include <tdm/Vec.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

template<class TAccess>
DirectionConstraints<TAccess>::DirectionConstraints(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> DirectionConstraints<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::DirectionConstraintIdTableUnit>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> DirectionConstraints<TAccess>::names() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::DirectionConstraintIdTableUnit, offsetof(format::DirectionConstraintIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> DirectionConstraints<TAccess>::constrainedJointIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, constrainedJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<dna3::JointAttribute, TAccess>>> DirectionConstraints<TAccess>::attributes() const {
    return impl::bufferOf<n2io::Buffer<dna3::JointAttribute>,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, attributes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> DirectionConstraints<TAccess>::targetJointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, targetJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> DirectionConstraints<TAccess>::targetWeights() const {
    return impl::bufferOf<n2io::Buffer<float>,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, targetWeights)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> DirectionConstraints<TAccess>::targetWeightControlIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, targetWeightControlIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec3, TAccess>> DirectionConstraints<TAccess>::aimVectors() const {
    return impl::bufferOf<tdm::fvec3,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, aimVectors)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec3, TAccess>> DirectionConstraints<TAccess>::upVectors() const {
    return impl::bufferOf<
        tdm::fvec3,
        n2io::TableColumnOf<format::DirectionConstraintIdTableUnit, offsetof(format::DirectionConstraintIdTableUnit, upVectors)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::WorldUpMode, TAccess>> DirectionConstraints<TAccess>::worldUpModes() const {
    return impl::bufferOf<dna3::WorldUpMode,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, worldUpModes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> DirectionConstraints<TAccess>::upObjectJointIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, upObjectJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec3, TAccess>> DirectionConstraints<TAccess>::worldUpVectors() const {
    return impl::bufferOf<tdm::fvec3,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, worldUpVectors)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::TransformOffset, TAccess>> DirectionConstraints<TAccess>::offsets() const {
    return impl::bufferOf<
        dna3::TransformOffset,
        n2io::TableColumnOf<format::DirectionConstraintIdTableUnit, offsetof(format::DirectionConstraintIdTableUnit, offsets)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::OffsetSource, TAccess>> DirectionConstraints<TAccess>::offsetSources() const {
    return impl::bufferOf<dna3::OffsetSource,
                          n2io::TableColumnOf<format::DirectionConstraintIdTableUnit,
                                              offsetof(format::DirectionConstraintIdTableUnit, offsetSources)>>(
        TAccess{},
        image_,
        unitId_,
        objects::DirectionConstraint);
}

template class DNA3API_TEMPLATE_CLASS_DEFN DirectionConstraints<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN DirectionConstraints<ReadOnly>;

}  // namespace dna3
