// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/TransformConstraints.h"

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
TransformConstraints<TAccess>::TransformConstraints(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> TransformConstraints<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::TransformConstraintIdTableUnit>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> TransformConstraints<TAccess>::names() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::TransformConstraintIdTableUnit, offsetof(format::TransformConstraintIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> TransformConstraints<TAccess>::constrainedJointIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, constrainedJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<dna3::JointAttribute, TAccess>>> TransformConstraints<TAccess>::attributes() const {
    return impl::bufferOf<n2io::Buffer<dna3::JointAttribute>,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, attributes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> TransformConstraints<TAccess>::targetJointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, targetJointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> TransformConstraints<TAccess>::targetWeights() const {
    return impl::bufferOf<n2io::Buffer<float>,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, targetWeights)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> TransformConstraints<TAccess>::targetWeightControlIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, targetWeightControlIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<dna3::TransformOffset, TAccess>>> TransformConstraints<TAccess>::targetOffsets() const {
    return impl::bufferOf<n2io::Buffer<dna3::TransformOffset>,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, targetOffsets)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::TransformOffset, TAccess>> TransformConstraints<TAccess>::offsets() const {
    return impl::bufferOf<
        dna3::TransformOffset,
        n2io::TableColumnOf<format::TransformConstraintIdTableUnit, offsetof(format::TransformConstraintIdTableUnit, offsets)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::OffsetSource, TAccess>> TransformConstraints<TAccess>::offsetSources() const {
    return impl::bufferOf<dna3::OffsetSource,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, offsetSources)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template<class TAccess>
n2io::Buffer<AccessAs<dna3::InterpolationMode, TAccess>> TransformConstraints<TAccess>::interpolationModes() const {
    return impl::bufferOf<dna3::InterpolationMode,
                          n2io::TableColumnOf<format::TransformConstraintIdTableUnit,
                                              offsetof(format::TransformConstraintIdTableUnit, interpolationModes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::TransformConstraint);
}

template class DNA3API_TEMPLATE_CLASS_DEFN TransformConstraints<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN TransformConstraints<ReadOnly>;

}  // namespace dna3
