// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <dna3tools/Format.h>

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

// One entry per (object, format), ascending by format: the LODs the format
// lists the object at, ascending. The key is an owner reference to an
// object of any type, so the entry is erased with its object.
struct FormatLODSetUnit : n2io::UnitDef<n2io::sid4("fmls"), n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "formatLODSets";
    }

    n2io::Array<n2io::PersistentId> objectIds;
    n2io::Array<Format> formatTags;
    n2io::Array<n2io::Array<n2io::UnitId>> lodSets;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<dna3::format::FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3tools

namespace n2io {

template<>
struct Reflect<dna3tools::format::FormatLODSetUnit> {
    struct ObjectIds : Field<dna3tools::format::FormatLODSetUnit,
                             decltype(dna3tools::format::FormatLODSetUnit::objectIds),
                             &dna3tools::format::FormatLODSetUnit::objectIds> {
        using Column = RefColumn<ObjectIds, Anchor>;
        using Reference = ReferenceSpec<OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatLODSetUnit, objectIds);
        static constexpr const char* name() {
            return "objectIds";
        }
    };
    struct FormatTags : Field<dna3tools::format::FormatLODSetUnit,
                              decltype(dna3tools::format::FormatLODSetUnit::formatTags),
                              &dna3tools::format::FormatLODSetUnit::formatTags> {
        using Column = DataColumn<FormatTags, ParallelTo<ObjectIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatLODSetUnit, formatTags);
        static constexpr const char* name() {
            return "formatTags";
        }
    };
    struct LODSets : Field<dna3tools::format::FormatLODSetUnit,
                           decltype(dna3tools::format::FormatLODSetUnit::lodSets),
                           &dna3tools::format::FormatLODSetUnit::lodSets> {
        using Column = DataColumn<LODSets, ParallelTo<ObjectIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatLODSetUnit, lodSets);
        static constexpr const char* name() {
            return "lodSets";
        }
    };
    using Fields = reflect::FieldList<ObjectIds, FormatTags, LODSets>;
};

}  // namespace n2io
