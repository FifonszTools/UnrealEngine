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

// One AnimatedMaps compute unit's tables as its compile left them, one array a table of rl5::AnimatedMapsCompiledTables
// in the order of its block; its one chunk's LODs are the span of the set the fragment states for the unit's id.
struct CompiledAnimatedMapsUnit
    : n2io::UnitDef<units::compiledAnimatedMaps, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledAnimatedMaps";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<float> fromValues;
    n2io::Array<float> toValues;
    n2io::Array<float> slopeValues;
    n2io::Array<float> cutValues;
    n2io::Array<std::uint16_t> intervalsRemaining;
    n2io::Array<std::uint16_t> inputIndices;
    n2io::Array<std::uint16_t> outputIndices;
    n2io::Array<Slot> inputSlots;
    n2io::Array<Slot> outputSlots;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::AnimatedMapMappingUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledAnimatedMapsUnit) == 176u && alignof(CompiledAnimatedMapsUnit) == 8u,
              "the compiled AnimatedMaps unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledAnimatedMapsUnit> {
    using Unit = rl5::format::CompiledAnimatedMapsUnit;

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
    struct FromValues : Field<Unit, decltype(Unit::fromValues), &Unit::fromValues> {
        static const std::size_t kOffset = offsetof(Unit, fromValues);
        static constexpr const char* name() {
            return "fromValues";
        }
    };
    struct ToValues : Field<Unit, decltype(Unit::toValues), &Unit::toValues> {
        static const std::size_t kOffset = offsetof(Unit, toValues);
        static constexpr const char* name() {
            return "toValues";
        }
    };
    struct SlopeValues : Field<Unit, decltype(Unit::slopeValues), &Unit::slopeValues> {
        static const std::size_t kOffset = offsetof(Unit, slopeValues);
        static constexpr const char* name() {
            return "slopeValues";
        }
    };
    struct CutValues : Field<Unit, decltype(Unit::cutValues), &Unit::cutValues> {
        static const std::size_t kOffset = offsetof(Unit, cutValues);
        static constexpr const char* name() {
            return "cutValues";
        }
    };
    struct IntervalsRemaining : Field<Unit, decltype(Unit::intervalsRemaining), &Unit::intervalsRemaining> {
        static const std::size_t kOffset = offsetof(Unit, intervalsRemaining);
        static constexpr const char* name() {
            return "intervalsRemaining";
        }
    };
    struct InputIndices : Field<Unit, decltype(Unit::inputIndices), &Unit::inputIndices> {
        static const std::size_t kOffset = offsetof(Unit, inputIndices);
        static constexpr const char* name() {
            return "inputIndices";
        }
    };
    struct OutputIndices : Field<Unit, decltype(Unit::outputIndices), &Unit::outputIndices> {
        static const std::size_t kOffset = offsetof(Unit, outputIndices);
        static constexpr const char* name() {
            return "outputIndices";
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
                         rl5::format::SlotsOf<rl5::AddressSpace::AnimatedMap> {
        static const std::size_t kOffset = offsetof(Unit, outputSlots);
        static constexpr const char* name() {
            return "outputSlots";
        }
    };
    using Fields = reflect::FieldList<SlotTables,
                                      SlotObjects,
                                      FromValues,
                                      ToValues,
                                      SlopeValues,
                                      CutValues,
                                      IntervalsRemaining,
                                      InputIndices,
                                      OutputIndices,
                                      InputSlots,
                                      OutputSlots>;
};

}  // namespace n2io
