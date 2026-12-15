// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Expressions.h"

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
Expressions<TAccess>::Expressions(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Expressions<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::ExpressionIdTableUnit>>(TAccess{},
                                                                                               image_,
                                                                                               0u,
                                                                                               objects::Expression);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Expressions<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::ExpressionIdTableUnit, offsetof(format::ExpressionIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::Expression);
}

template<class TAccess>
n2io::Buffer<AccessAs<ExpressionType, TAccess>> Expressions<TAccess>::types() const {
    return impl::bufferOf<ExpressionType,
                          n2io::TableColumnOf<format::ExpressionIdTableUnit, offsetof(format::ExpressionIdTableUnit, types)>>(
        TAccess{},
        image_,
        0u,
        objects::Expression);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> Expressions<TAccess>::expressionPhaseIds() const {
    return impl::bufferOf<
        n2io::Buffer<n2io::PersistentId>,
        n2io::MemberOf<format::ExpressionIdTableUnit, offsetof(format::ExpressionIdTableUnit, expressionPhaseIds)>>(TAccess{},
                                                                                                                    image_,
                                                                                                                    0u);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Expressions<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Expressions<ReadOnly>;

}  // namespace dna3
