// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MLControls.h"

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
MLControls<TAccess>::MLControls(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MLControls<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::MLControlIdTableUnit>>(TAccess{},
                                                                                              image_,
                                                                                              unitId_,
                                                                                              objects::MLControl);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> MLControls<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::MLControlIdTableUnit, offsetof(format::MLControlIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MLControl);
}

template class DNA3API_TEMPLATE_CLASS_DEFN MLControls<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN MLControls<ReadOnly>;

}  // namespace dna3
