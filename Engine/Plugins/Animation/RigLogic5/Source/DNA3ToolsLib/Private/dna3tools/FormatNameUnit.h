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

// One entry per (object, format), ascending by format: the format's
// spelling of the object. The key is an owner reference to an object of any
// type, so the entry is erased with its object.
struct FormatNameUnit : n2io::UnitDef<n2io::sid4("fmnm"), n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "formatNames";
    }

    n2io::Array<n2io::PersistentId> objectIds;
    n2io::Array<Format> formatTags;
    n2io::Array<n2io::String> names;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<dna3::format::FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3tools

namespace n2io {

template<>
struct Reflect<dna3tools::format::FormatNameUnit> {
    struct ObjectIds : Field<dna3tools::format::FormatNameUnit,
                             decltype(dna3tools::format::FormatNameUnit::objectIds),
                             &dna3tools::format::FormatNameUnit::objectIds> {
        using Column = RefColumn<ObjectIds, Anchor>;
        using Reference = ReferenceSpec<OwnerRef>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatNameUnit, objectIds);
        static constexpr const char* name() {
            return "objectIds";
        }
    };
    struct FormatTags : Field<dna3tools::format::FormatNameUnit,
                              decltype(dna3tools::format::FormatNameUnit::formatTags),
                              &dna3tools::format::FormatNameUnit::formatTags> {
        using Column = DataColumn<FormatTags, ParallelTo<ObjectIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatNameUnit, formatTags);
        static constexpr const char* name() {
            return "formatTags";
        }
    };
    struct Names : Field<dna3tools::format::FormatNameUnit,
                         decltype(dna3tools::format::FormatNameUnit::names),
                         &dna3tools::format::FormatNameUnit::names> {
        using Column = DataColumn<Names, ParallelTo<ObjectIds, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatNameUnit, names);
        static constexpr const char* name() {
            return "names";
        }
    };
    using Fields = reflect::FieldList<ObjectIds, FormatTags, Names>;
};

}  // namespace n2io
