// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/UVSets.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/PersistentId.h>
#include <n2io/Schema.h>

#include <cstddef>

namespace dna3 {

template<class TAccess>
UVSets<TAccess>::UVSets(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> UVSets<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::UVSetIdTableUnit>>(TAccess{}, image_, 0u, objects::UVSet);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> UVSets<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::UVSetIdTableUnit, offsetof(format::UVSetIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::UVSet);
}

template class DNA3API_TEMPLATE_CLASS_DEFN UVSets<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN UVSets<ReadOnly>;

}  // namespace dna3
