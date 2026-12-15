// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/ExpressionPhases.h"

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
ExpressionPhases<TAccess>::ExpressionPhases(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> ExpressionPhases<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::ExpressionPhaseIdTableUnit>>(TAccess{},
                                                                                                    image_,
                                                                                                    0u,
                                                                                                    objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> ExpressionPhases<TAccess>::names() const {
    return impl::bufferOf<
        n2io::Buffer<char>,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> ExpressionPhases<TAccess>::flags() const {
    return impl::bufferOf<
        std::uint32_t,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, flags)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> ExpressionPhases<TAccess>::drivingControlIds() const {
    return impl::bufferOf<
        n2io::PersistentId,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, drivingControlIds)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<AccessAs<ExpressionFunctionType, TAccess>> ExpressionPhases<TAccess>::functionTypes() const {
    return impl::bufferOf<
        ExpressionFunctionType,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, functionTypes)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> ExpressionPhases<TAccess>::inputPhaseIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, inputPhaseIds)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> ExpressionPhases<TAccess>::multipliers() const {
    return impl::bufferOf<
        n2io::Buffer<float>,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, multipliers)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> ExpressionPhases<TAccess>::splitJointIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, splitJointIds)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> ExpressionPhases<TAccess>::splitMapIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::TableColumnOf<format::ExpressionPhaseIdTableUnit, offsetof(format::ExpressionPhaseIdTableUnit, splitMapIds)>>(
        TAccess{},
        image_,
        0u,
        objects::ExpressionPhase);
}

template class DNA3API_TEMPLATE_CLASS_DEFN ExpressionPhases<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN ExpressionPhases<ReadOnly>;

}  // namespace dna3
