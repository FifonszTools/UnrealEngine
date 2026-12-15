// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One BlendShapeChannels compute unit's tables as its compile left them, one array a table of
// rl5::BlendShapeChannelsCompiledTables in the order of its block; its one chunk's LODs are the span of the set the fragment
// states for the unit's id.
struct CompiledBlendShapeChannelsUnit
    : n2io::UnitDef<units::compiledBlendShapeChannels, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledBlendShapeChannels";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<Slot> inputSlots;
    n2io::Array<Slot> outputSlots;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::BlendShapeChannelIdTableUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledBlendShapeChannelsUnit) == 64u && alignof(CompiledBlendShapeChannelsUnit) == 8u,
              "the compiled BlendShapeChannels unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledBlendShapeChannelsUnit> {
    using Unit = rl5::format::CompiledBlendShapeChannelsUnit;

    struct SlotTables : Field<Unit, decltype(Unit::slotTables), &Unit::slotTables> {
        static const std::size_t kOffset = offsetof(Unit, slotTables);
        static constexpr const char* name() {
            return "slotTables";
        }
    };
    struct SlotObjects : Field<Unit, decltype(Unit::slotObjects), &Unit::slotObjects> {
        static const std::size_t kOffset = offsetof(Unit, slotObjects);
        static constexpr const char* name() {
            return "slotObjects";
        }
    };
    struct InputSlots : Field<Unit, decltype(Unit::inputSlots), &Unit::inputSlots>,
                        rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, inputSlots);
        static constexpr const char* name() {
            return "inputSlots";
        }
    };
    struct OutputSlots : Field<Unit, decltype(Unit::outputSlots), &Unit::outputSlots>,
                         rl5::format::SlotsOf<rl5::AddressSpace::BlendShapeWeight> {
        static const std::size_t kOffset = offsetof(Unit, outputSlots);
        static constexpr const char* name() {
            return "outputSlots";
        }
    };
    using Fields = reflect::FieldList<SlotTables, SlotObjects, InputSlots, OutputSlots>;
};

}  // namespace n2io
