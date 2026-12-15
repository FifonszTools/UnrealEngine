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

// One entry per format that authored the fragment, ascending and a format
// at most once: what its file's header and database state. A generation or
// version of 0 means the format states none.
struct FormatSourceUnit : n2io::UnitDef<n2io::sid4("fmsr"), n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "formatSources";
    }

    n2io::Array<Format> formatTags;
    n2io::Array<std::uint16_t> fileGenerations;
    n2io::Array<std::uint16_t> fileVersions;
    n2io::Array<std::uint16_t> databaseMaxLODs;
    n2io::Array<n2io::String> databaseComplexities;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<dna3::format::FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3tools

namespace n2io {

template<>
struct Reflect<dna3tools::format::FormatSourceUnit> {
    struct FormatTags : Field<dna3tools::format::FormatSourceUnit,
                              decltype(dna3tools::format::FormatSourceUnit::formatTags),
                              &dna3tools::format::FormatSourceUnit::formatTags> {
        using Column = DataColumn<FormatTags, Anchor>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatSourceUnit, formatTags);
        static constexpr const char* name() {
            return "formatTags";
        }
    };
    struct FileGenerations : Field<dna3tools::format::FormatSourceUnit,
                                   decltype(dna3tools::format::FormatSourceUnit::fileGenerations),
                                   &dna3tools::format::FormatSourceUnit::fileGenerations> {
        using Column = DataColumn<FileGenerations, ParallelTo<FormatTags, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatSourceUnit, fileGenerations);
        static constexpr const char* name() {
            return "fileGenerations";
        }
    };
    struct FileVersions : Field<dna3tools::format::FormatSourceUnit,
                                decltype(dna3tools::format::FormatSourceUnit::fileVersions),
                                &dna3tools::format::FormatSourceUnit::fileVersions> {
        using Column = DataColumn<FileVersions, ParallelTo<FormatTags, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatSourceUnit, fileVersions);
        static constexpr const char* name() {
            return "fileVersions";
        }
    };
    struct DatabaseMaxLODs : Field<dna3tools::format::FormatSourceUnit,
                                   decltype(dna3tools::format::FormatSourceUnit::databaseMaxLODs),
                                   &dna3tools::format::FormatSourceUnit::databaseMaxLODs> {
        using Column = DataColumn<DatabaseMaxLODs, ParallelTo<FormatTags, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatSourceUnit, databaseMaxLODs);
        static constexpr const char* name() {
            return "databaseMaxLODs";
        }
    };
    struct DatabaseComplexities : Field<dna3tools::format::FormatSourceUnit,
                                        decltype(dna3tools::format::FormatSourceUnit::databaseComplexities),
                                        &dna3tools::format::FormatSourceUnit::databaseComplexities> {
        using Column = DataColumn<DatabaseComplexities, ParallelTo<FormatTags, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatSourceUnit, databaseComplexities);
        static constexpr const char* name() {
            return "databaseComplexities";
        }
    };
    using Fields = reflect::FieldList<FormatTags, FileGenerations, FileVersions, DatabaseMaxLODs, DatabaseComplexities>;
};

}  // namespace n2io
