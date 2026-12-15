// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingSource.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One twistIdTable or swingIdTable unit's compute unit's tables as its compile left them, one array a table of
// rl5::TwistSwingCompiledTables in the order of its block; nothing the machine chose (the kernels, the convention and
// its scales are formed again).
template<typename TWeight>
struct CompiledTwistSwingUnit : n2io::UnitDef<TwistSwingTable<TWeight>::compiledUnitType,
                                              n2io::rev(1, 0),
                                              n2io::rev(3, 0),
                                              n2io::Partitioned,
                                              n2io::Derived> {
    static constexpr const char* unitLabel() {
        return TwistSwingTable<TWeight>::compiledUnitLabel();
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<TwistSwingEntry> entries;
    n2io::Array<TWeight> weights;
    n2io::Array<Slot> slots;

    using DependsOn = n2io::DependencyList<n2io::Dependency<typename TwistSwingTable<TWeight>::IdTableUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

using CompiledTwistUnit = CompiledTwistSwingUnit<dna3::TwistWeight>;
using CompiledSwingUnit = CompiledTwistSwingUnit<float>;

static_assert((sizeof(CompiledTwistUnit) == 80u) && (alignof(CompiledTwistUnit) == 8u) && (sizeof(CompiledSwingUnit) == 80u) &&
                  (alignof(CompiledSwingUnit) == 8u),
              "the compiled Twist and Swing units are laid as they are");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::TwistSwingEntry> {
    using Record = rl5::TwistSwingEntry;

    struct Axis : Field<Record, decltype(Record::axis), &Record::axis> {
        static const std::size_t kOffset = offsetof(Record, axis);
        static constexpr const char* name() {
            return "axis";
        }
    };
    struct Form : Field<Record, decltype(Record::form), &Record::form> {
        static const std::size_t kOffset = offsetof(Record, form);
        static constexpr const char* name() {
            return "form";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct DriverSlots : Field<Record, decltype(Record::driverSlots), &Record::driverSlots> {
        static const std::size_t kOffset = offsetof(Record, driverSlots);
        static constexpr const char* name() {
            return "driverSlots";
        }
    };
    struct OutputSlots : Field<Record, decltype(Record::outputSlots), &Record::outputSlots> {
        static const std::size_t kOffset = offsetof(Record, outputSlots);
        static constexpr const char* name() {
            return "outputSlots";
        }
    };
    struct OutputsFirst : Field<Record, decltype(Record::outputsFirst), &Record::outputsFirst> {
        static const std::size_t kOffset = offsetof(Record, outputsFirst);
        static constexpr const char* name() {
            return "outputsFirst";
        }
    };
    struct NumOutputs : Field<Record, decltype(Record::numOutputs), &Record::numOutputs> {
        static const std::size_t kOffset = offsetof(Record, numOutputs);
        static constexpr const char* name() {
            return "numOutputs";
        }
    };
    using Fields = reflect::FieldList<Axis, Form, Padding, DriverSlots, OutputSlots, OutputsFirst, NumOutputs>;
};

template<typename TWeight>
struct Reflect<rl5::format::CompiledTwistSwingUnit<TWeight>> {
    using Unit = rl5::format::CompiledTwistSwingUnit<TWeight>;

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
    struct Entries : Field<Unit, decltype(Unit::entries), &Unit::entries> {
        static const std::size_t kOffset = offsetof(Unit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    struct Weights : Field<Unit, decltype(Unit::weights), &Unit::weights> {
        static const std::size_t kOffset = offsetof(Unit, weights);
        static constexpr const char* name() {
            return "weights";
        }
    };
    struct Slots : Field<Unit, decltype(Unit::slots), &Unit::slots>, rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Unit, slots);
        static constexpr const char* name() {
            return "slots";
        }
    };
    using Fields = reflect::FieldList<SlotTables, SlotObjects, Entries, Weights, Slots>;
};

}  // namespace n2io
