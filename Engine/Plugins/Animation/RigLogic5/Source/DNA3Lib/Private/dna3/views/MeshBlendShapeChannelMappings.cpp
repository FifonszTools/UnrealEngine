// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MeshBlendShapeChannelMappings.h"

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
MeshBlendShapeChannelMappings<TAccess>::MeshBlendShapeChannelMappings(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<MeshBlendShapeChannelMapping, TAccess>> MeshBlendShapeChannelMappings<TAccess>::mappings() const {
    return impl::bufferOf<
        MeshBlendShapeChannelMapping,
        n2io::MemberOf<format::MeshBlendShapeChannelMappingUnit, offsetof(format::MeshBlendShapeChannelMappingUnit, entries)>>(
        TAccess{},
        image_,
        unitId_);
}

template class DNA3API_TEMPLATE_CLASS_DEFN MeshBlendShapeChannelMappings<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN MeshBlendShapeChannelMappings<ReadOnly>;

}  // namespace dna3
