// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// The GUIToRaw Singleton unit of a fragment as its compile left it: whether the fragment's guiIdTable holds the configured
// mapping set, GUIToRawComputeUnit::GUIEntries Held or None.
struct CompiledGUIToRawSingletonUnit
    : n2io::UnitDef<units::compiledGUIToRawSingleton, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Singleton, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledGUIToRawSingleton";
    }

    std::uint32_t mappingSet;
    std::uint32_t tailPadding;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::GUIIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledGUIToRawSingletonUnit) == 8u && alignof(CompiledGUIToRawSingletonUnit) == 4u,
              "the compiled GUIToRaw Singleton unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledGUIToRawSingletonUnit> {
    using Unit = rl5::format::CompiledGUIToRawSingletonUnit;

    struct MappingSet : Field<Unit, decltype(Unit::mappingSet), &Unit::mappingSet> {
        static const std::size_t kOffset = offsetof(Unit, mappingSet);
        static constexpr const char* name() {
            return "mappingSet";
        }
    };
    struct TailPadding : Field<Unit, decltype(Unit::tailPadding), &Unit::tailPadding> {
        static const std::size_t kOffset = offsetof(Unit, tailPadding);
        static constexpr const char* name() {
            return "tailPadding";
        }
    };
    using Fields = reflect::FieldList<MappingSet, TailPadding>;
};

}  // namespace n2io
