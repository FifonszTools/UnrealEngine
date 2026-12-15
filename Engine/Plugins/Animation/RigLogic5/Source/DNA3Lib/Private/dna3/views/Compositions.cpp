// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Compositions.h"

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
Compositions<TAccess>::Compositions(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Compositions<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::CompositionIdTableUnit>>(TAccess{},
                                                                                                image_,
                                                                                                0u,
                                                                                                objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Compositions<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Compositions<TAccess>::attachmentParentPartIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, attachmentParentPartIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Compositions<TAccess>::attachmentChildPartIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, attachmentChildPartIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Compositions<TAccess>::followerPartIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, followerPartIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Compositions<TAccess>::providerPartIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, providerPartIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<CorrespondenceMode, TAccess>>> Compositions<TAccess>::correspondenceModes() const {
    return impl::bufferOf<
        n2io::Buffer<CorrespondenceMode>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, correspondenceModes)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::AssetId, TAccess>>> Compositions<TAccess>::memberAssetIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::AssetId>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, memberAssetIds)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<n2io::Buffer<AccessAs<std::uint32_t, TAccess>>>> Compositions<TAccess>::memberLods() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::Buffer<std::uint32_t>>,
        n2io::TableColumnOf<format::CompositionIdTableUnit, offsetof(format::CompositionIdTableUnit, memberLods)>>(
        TAccess{},
        image_,
        0u,
        objects::Composition);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Compositions<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Compositions<ReadOnly>;

}  // namespace dna3
