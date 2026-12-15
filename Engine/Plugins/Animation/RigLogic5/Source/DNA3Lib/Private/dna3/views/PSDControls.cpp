// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/PSDControls.h"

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
PSDControls<TAccess>::PSDControls(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> PSDControls<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::PSDControlIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               unitId_,
                                                                                               objects::PSDControl);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> PSDControls<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::PSDControlIdTableUnit, offsetof(format::PSDControlIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::PSDControl);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> PSDControls<TAccess>::inputControlIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::PSDControlIdTableUnit, offsetof(format::PSDControlIdTableUnit, inputControlIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::PSDControl);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> PSDControls<TAccess>::multipliers() const {
    return impl::bufferOf<
        n2io::Buffer<float>,
        n2io::TableColumnOf<format::PSDControlIdTableUnit, offsetof(format::PSDControlIdTableUnit, multipliers)>>(
        TAccess{},
        image_,
        unitId_,
        objects::PSDControl);
}
template class DNA3API_TEMPLATE_CLASS_DEFN PSDControls<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN PSDControls<ReadOnly>;

}  // namespace dna3
