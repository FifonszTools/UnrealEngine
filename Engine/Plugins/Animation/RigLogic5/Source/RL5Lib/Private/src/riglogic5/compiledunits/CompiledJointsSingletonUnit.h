// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"

#include <dna3/Schema.h>

#include <n2io/PersistentId.h>
#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// The Joints Singleton unit of a fragment as its compile left it: the fragment's deltaGroupIdTable, its ids ascending
// and the table's position of each.
struct CompiledJointsSingletonUnit
    : n2io::UnitDef<units::compiledJointsSingleton, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledJointsSingleton";
    }

    n2io::Array<n2io::PersistentId> deltaGroupIds;
    n2io::Array<std::uint32_t> deltaGroupSlots;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DeltaGroupIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledJointsSingletonUnit) == 32u && alignof(CompiledJointsSingletonUnit) == 8u,
              "the compiled Joints Singleton unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledJointsSingletonUnit> {
    using Unit = rl5::format::CompiledJointsSingletonUnit;

    struct DeltaGroupIds : Field<Unit, decltype(Unit::deltaGroupIds), &Unit::deltaGroupIds> {
        static const std::size_t kOffset = offsetof(Unit, deltaGroupIds);
        static constexpr const char* name() {
            return "deltaGroupIds";
        }
    };
    struct DeltaGroupSlots : Field<Unit, decltype(Unit::deltaGroupSlots), &Unit::deltaGroupSlots> {
        static const std::size_t kOffset = offsetof(Unit, deltaGroupSlots);
        static constexpr const char* name() {
            return "deltaGroupSlots";
        }
    };
    using Fields = reflect::FieldList<DeltaGroupIds, DeltaGroupSlots>;
};

}  // namespace n2io
