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

// One entry per (format, list), ascending by format, a format's by list.
// `slotNames` is optional beside its anchor: absent beside populated
// anchors, it names no slot. The order slots are plain references with no one Target (an
// entry's list is its objectTypes cell, a list of dna3tools::objects among
// them): a removal under an attached extension nulls a slot naming the
// removed object in place, the slots after it keeping their index.
struct FormatOrderUnit : n2io::UnitDef<n2io::sid4("fmto"), n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton> {
    static constexpr const char* unitLabel() {
        return "formatOrders";
    }

    n2io::Array<Format> formatTags;
    n2io::Array<n2io::ObjectType> objectTypes;
    n2io::Array<n2io::Array<n2io::PersistentId>> orders;
    n2io::Array<n2io::Array<n2io::String>> slotNames;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DescriptorUnit, n2io::Singular>,
                                           n2io::Dependency<dna3::format::FragmentMetadataUnit, n2io::Singular>>;
};

}  // namespace format
}  // namespace dna3tools

namespace n2io {

template<>
struct Reflect<dna3tools::format::FormatOrderUnit> {
    struct FormatTags : Field<dna3tools::format::FormatOrderUnit,
                              decltype(dna3tools::format::FormatOrderUnit::formatTags),
                              &dna3tools::format::FormatOrderUnit::formatTags> {
        using Column = DataColumn<FormatTags, Anchor>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatOrderUnit, formatTags);
        static constexpr const char* name() {
            return "formatTags";
        }
    };
    struct ObjectTypes : Field<dna3tools::format::FormatOrderUnit,
                               decltype(dna3tools::format::FormatOrderUnit::objectTypes),
                               &dna3tools::format::FormatOrderUnit::objectTypes> {
        using Column = DataColumn<ObjectTypes, ParallelTo<FormatTags, Required>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatOrderUnit, objectTypes);
        static constexpr const char* name() {
            return "objectTypes";
        }
    };
    struct Orders : Field<dna3tools::format::FormatOrderUnit,
                          decltype(dna3tools::format::FormatOrderUnit::orders),
                          &dna3tools::format::FormatOrderUnit::orders> {
        using Column = RefColumn<Orders, ParallelTo<FormatTags, Required>>;
        using Reference = ReferenceSpec<>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatOrderUnit, orders);
        static constexpr const char* name() {
            return "orders";
        }
    };
    struct SlotNames : Field<dna3tools::format::FormatOrderUnit,
                             decltype(dna3tools::format::FormatOrderUnit::slotNames),
                             &dna3tools::format::FormatOrderUnit::slotNames> {
        using Column = DataColumn<SlotNames, ParallelTo<FormatTags>>;
        static const std::size_t kOffset = offsetof(dna3tools::format::FormatOrderUnit, slotNames);
        static constexpr const char* name() {
            return "slotNames";
        }
    };
    using Fields = reflect::FieldList<FormatTags, ObjectTypes, Orders, SlotNames>;
};

}  // namespace n2io
