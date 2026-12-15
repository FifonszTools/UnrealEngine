// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/RawControls.h"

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
RawControls<TAccess>::RawControls(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> RawControls<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::RawControlIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               unitId_,
                                                                                               objects::RawControl);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> RawControls<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::RawControlIdTableUnit, offsetof(format::RawControlIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RawControl);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> RawControls<TAccess>::minValues() const {
    return impl::bufferOf<float,
                          n2io::TableColumnOf<format::RawControlIdTableUnit, offsetof(format::RawControlIdTableUnit, minValues)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RawControl);
}

template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> RawControls<TAccess>::maxValues() const {
    return impl::bufferOf<float,
                          n2io::TableColumnOf<format::RawControlIdTableUnit, offsetof(format::RawControlIdTableUnit, maxValues)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RawControl);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> RawControls<TAccess>::flags() const {
    return impl::bufferOf<std::uint32_t,
                          n2io::TableColumnOf<format::RawControlIdTableUnit, offsetof(format::RawControlIdTableUnit, flags)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RawControl);
}

template class DNA3API_TEMPLATE_CLASS_DEFN RawControls<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN RawControls<ReadOnly>;

}  // namespace dna3
