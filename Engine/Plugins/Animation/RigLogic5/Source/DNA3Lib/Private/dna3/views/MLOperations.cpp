// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/MLOperations.h"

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
MLOperations<TAccess>::MLOperations(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MLOperations<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::MLOperationIdTableUnit>>(TAccess{},
                                                                                                image_,
                                                                                                unitId_,
                                                                                                objects::MLOperation);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> MLOperations<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::MLOperationIdTableUnit, offsetof(format::MLOperationIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MLOperation);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> MLOperations<TAccess>::mlGraphIds() const {
    return impl::bufferOf<
        n2io::PersistentId,
        n2io::TableColumnOf<format::MLOperationIdTableUnit, offsetof(format::MLOperationIdTableUnit, mlGraphIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MLOperation);
}

template<class TAccess>
n2io::Buffer<AccessAs<MLOperationType, TAccess>> MLOperations<TAccess>::types() const {
    return impl::bufferOf<MLOperationType,
                          n2io::TableColumnOf<format::MLOperationIdTableUnit, offsetof(format::MLOperationIdTableUnit, types)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MLOperation);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> MLOperations<TAccess>::meshRegionIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::MLOperationIdTableUnit, offsetof(format::MLOperationIdTableUnit, meshRegionIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MLOperation);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> MLOperations<TAccess>::dependencyOperationIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::MLOperationIdTableUnit, offsetof(format::MLOperationIdTableUnit, dependencyOperationIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::MLOperation);
}

template class DNA3API_TEMPLATE_CLASS_DEFN MLOperations<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN MLOperations<ReadOnly>;

}  // namespace dna3
