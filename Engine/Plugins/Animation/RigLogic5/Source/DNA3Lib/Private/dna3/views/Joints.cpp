// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Joints.h"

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

namespace {

using JointTable = format::JointIdTableUnit;

template<std::size_t ColumnOffset>
using JointColumn = n2io::TableColumnOf<JointTable, ColumnOffset>;

}  // namespace

template<class TAccess>
Joints<TAccess>::Joints(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Joints<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<JointTable>>(TAccess{}, image_, unitId_, objects::Joint);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Joints<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>, JointColumn<offsetof(JointTable, names)>>(TAccess{},
                                                                                        image_,
                                                                                        unitId_,
                                                                                        objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec3, TAccess>> Joints<TAccess>::neutralTranslations() const {
    return impl::bufferOf<tdm::fvec3, JointColumn<offsetof(JointTable, neutralTranslations)>>(TAccess{},
                                                                                              image_,
                                                                                              unitId_,
                                                                                              objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Joints<TAccess>::parentIds() const {
    return impl::bufferOf<n2io::PersistentId, JointColumn<offsetof(JointTable, parentIds)>>(TAccess{},
                                                                                            image_,
                                                                                            unitId_,
                                                                                            objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec4, TAccess>> Joints<TAccess>::neutralRotations() const {
    return impl::bufferOf<tdm::fvec4, JointColumn<offsetof(JointTable, neutralRotations)>>(TAccess{},
                                                                                           image_,
                                                                                           unitId_,
                                                                                           objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<tdm::fvec3, TAccess>> Joints<TAccess>::neutralScales() const {
    return impl::bufferOf<tdm::fvec3, JointColumn<offsetof(JointTable, neutralScales)>>(TAccess{},
                                                                                        image_,
                                                                                        unitId_,
                                                                                        objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<JointAttribute3, TAccess>> Joints<TAccess>::neutralTranslationAttributes() const {
    return impl::bufferOf<JointAttribute3, JointColumn<offsetof(JointTable, neutralTranslationAttributes)>>(TAccess{},
                                                                                                            image_,
                                                                                                            unitId_,
                                                                                                            objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<JointAttribute4, TAccess>> Joints<TAccess>::neutralRotationAttributes() const {
    return impl::bufferOf<JointAttribute4, JointColumn<offsetof(JointTable, neutralRotationAttributes)>>(TAccess{},
                                                                                                         image_,
                                                                                                         unitId_,
                                                                                                         objects::Joint);
}

template<class TAccess>
n2io::Buffer<AccessAs<JointAttribute3, TAccess>> Joints<TAccess>::neutralScaleAttributes() const {
    return impl::bufferOf<JointAttribute3, JointColumn<offsetof(JointTable, neutralScaleAttributes)>>(TAccess{},
                                                                                                      image_,
                                                                                                      unitId_,
                                                                                                      objects::Joint);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Joints<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Joints<ReadOnly>;

}  // namespace dna3
