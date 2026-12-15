// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/JointVisualMetadata.h"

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
JointVisualMetadata<TAccess>::JointVisualMetadata(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> JointVisualMetadata<TAccess>::jointIds() const {
    return impl::bufferOf<n2io::PersistentId,
                          n2io::MemberOf<format::JointVisualMetadataUnit, offsetof(format::JointVisualMetadataUnit, jointIds)>>(
        TAccess{},
        image_,
        unitId_);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec3, TAccess>> JointVisualMetadata<TAccess>::colors() const {
    return impl::bufferOf<tdm::fvec3,
                          n2io::MemberOf<format::JointVisualMetadataUnit, offsetof(format::JointVisualMetadataUnit, colors)>>(
        TAccess{},
        image_,
        unitId_);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> JointVisualMetadata<TAccess>::radii() const {
    return impl::bufferOf<float,
                          n2io::MemberOf<format::JointVisualMetadataUnit, offsetof(format::JointVisualMetadataUnit, radii)>>(
        TAccess{},
        image_,
        unitId_);
}

template class DNA3API_TEMPLATE_CLASS_DEFN JointVisualMetadata<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN JointVisualMetadata<ReadOnly>;

}  // namespace dna3
