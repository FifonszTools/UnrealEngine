// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <dna3/Schema.h>

#include <n2io/PersistentId.h>
#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>

#include <cstddef>
#include <cstdint>

namespace dna3tools {
namespace format {

// The blend shape channel count RDF states for a mesh, where it is not the
// tally of the fragment's MeshBlendShapeChannelMapping entries naming that
// mesh: RDF lists no pair, so the count of a mesh no other format describes
// is held nowhere else. A mesh without an entry states the tally, and an
// import leaves no unit without an entry. An entry is erased with its mesh.
struct RDFMeshUnit : n2io::UnitDef<n2io::sid4("rdms"), n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "rdfMeshes";
    }

    n2io::Array<n2io::PersistentId> meshIds;
    n2io::Array<std::uint32_t> numBlendShapeChannels;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<dna3::format::FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3tools

namespace n2io {

template<>
struct Reflect<dna3tools::format::RDFMeshUnit> {
    struct MeshIds : Field<dna3tools::format::RDFMeshUnit,
                           decltype(dna3tools::format::RDFMeshUnit::meshIds),
                           &dna3tools::format::RDFMeshUnit::meshIds> {
        using Column = RefColumn<MeshIds, Anchor>;
        using Reference = ReferenceSpec<Target<dna3::format::MeshIdTableUnit>, OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3tools::format::RDFMeshUnit, meshIds);
        static constexpr const char* name() {
            return "meshIds";
        }
    };
    struct NumBlendShapeChannels : Field<dna3tools::format::RDFMeshUnit,
                                         decltype(dna3tools::format::RDFMeshUnit::numBlendShapeChannels),
                                         &dna3tools::format::RDFMeshUnit::numBlendShapeChannels> {
        using Column = DataColumn<NumBlendShapeChannels, ParallelTo<MeshIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::RDFMeshUnit, numBlendShapeChannels);
        static constexpr const char* name() {
            return "numBlendShapeChannels";
        }
    };
    using Fields = reflect::FieldList<MeshIds, NumBlendShapeChannels>;
};

}  // namespace n2io
