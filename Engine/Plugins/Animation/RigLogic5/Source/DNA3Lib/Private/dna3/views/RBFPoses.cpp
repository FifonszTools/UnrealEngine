// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/RBFPoses.h"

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
RBFPoses<TAccess>::RBFPoses(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> RBFPoses<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::RBFPoseIdTableUnit>>(TAccess{},
                                                                                            image_,
                                                                                            unitId_,
                                                                                            objects::RBFPose);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> RBFPoses<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::RBFPoseIdTableUnit, offsetof(format::RBFPoseIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFPose);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> RBFPoses<TAccess>::scales() const {
    return impl::bufferOf<float, n2io::TableColumnOf<format::RBFPoseIdTableUnit, offsetof(format::RBFPoseIdTableUnit, scales)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFPose);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> RBFPoses<TAccess>::inputControlIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::RBFPoseIdTableUnit, offsetof(format::RBFPoseIdTableUnit, inputControlIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFPose);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> RBFPoses<TAccess>::outputRBFControlIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::RBFPoseIdTableUnit, offsetof(format::RBFPoseIdTableUnit, outputRBFControlIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFPose);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> RBFPoses<TAccess>::outputControlWeights() const {
    return impl::bufferOf<
        n2io::Buffer<float>,
        n2io::TableColumnOf<format::RBFPoseIdTableUnit, offsetof(format::RBFPoseIdTableUnit, outputControlWeights)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFPose);
}

template class DNA3API_TEMPLATE_CLASS_DEFN RBFPoses<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN RBFPoses<ReadOnly>;

}  // namespace dna3
