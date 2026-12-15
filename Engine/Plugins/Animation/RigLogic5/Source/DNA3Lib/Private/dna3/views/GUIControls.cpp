// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/GUIControls.h"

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
GUIControls<TAccess>::GUIControls(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> GUIControls<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::GUIControlIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               unitId_,
                                                                                               objects::GUIControl);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> GUIControls<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::GUIControlIdTableUnit, offsetof(format::GUIControlIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::GUIControl);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> GUIControls<TAccess>::minValues() const {
    return impl::bufferOf<float,
                          n2io::TableColumnOf<format::GUIControlIdTableUnit, offsetof(format::GUIControlIdTableUnit, minValues)>>(
        TAccess{},
        image_,
        unitId_,
        objects::GUIControl);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> GUIControls<TAccess>::maxValues() const {
    return impl::bufferOf<float,
                          n2io::TableColumnOf<format::GUIControlIdTableUnit, offsetof(format::GUIControlIdTableUnit, maxValues)>>(
        TAccess{},
        image_,
        unitId_,
        objects::GUIControl);
}

template class DNA3API_TEMPLATE_CLASS_DEFN GUIControls<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN GUIControls<ReadOnly>;

}  // namespace dna3
