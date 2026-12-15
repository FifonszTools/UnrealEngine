// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Meshes.h"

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
Meshes<TAccess>::Meshes(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Meshes<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::MeshIdTableUnit>>(TAccess{},
                                                                                         image_,
                                                                                         unitId_,
                                                                                         objects::Mesh);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Meshes<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::MeshIdTableUnit, offsetof(format::MeshIdTableUnit, names)>>(TAccess{},
                                                                                                                  image_,
                                                                                                                  unitId_,
                                                                                                                  objects::Mesh);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Meshes<TAccess>::flags() const {
    return impl::bufferOf<std::uint32_t, n2io::TableColumnOf<format::MeshIdTableUnit, offsetof(format::MeshIdTableUnit, flags)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Mesh);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Meshes<TAccess>::numVertices() const {
    return impl::bufferOf<std::uint32_t,
                          n2io::TableColumnOf<format::MeshIdTableUnit, offsetof(format::MeshIdTableUnit, numVertices)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Mesh);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Meshes<TAccess>::numUVs() const {
    return impl::bufferOf<std::uint32_t, n2io::TableColumnOf<format::MeshIdTableUnit, offsetof(format::MeshIdTableUnit, numUVs)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Mesh);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Meshes<TAccess>::numFaces() const {
    return impl::bufferOf<std::uint32_t,
                          n2io::TableColumnOf<format::MeshIdTableUnit, offsetof(format::MeshIdTableUnit, numFaces)>>(
        TAccess{},
        image_,
        unitId_,
        objects::Mesh);
}

template<class TAccess>
n2io::Buffer<AccessAs<std::uint32_t, TAccess>> Meshes<TAccess>::maxInfluencesPerVertex() const {
    return impl::bufferOf<
        std::uint32_t,
        n2io::TableColumnOf<format::MeshIdTableUnit, offsetof(format::MeshIdTableUnit, maxInfluencesPerVertex)>>(TAccess{},
                                                                                                                 image_,
                                                                                                                 unitId_,
                                                                                                                 objects::Mesh);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Meshes<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Meshes<ReadOnly>;

}  // namespace dna3
