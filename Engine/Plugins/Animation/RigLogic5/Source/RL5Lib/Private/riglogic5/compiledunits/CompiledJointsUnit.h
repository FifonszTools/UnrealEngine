// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One Joints compute unit as its compile left it, at the id of the deltaBlock unit it was compiled from: its values in
// the one of `values` and `halfValues` the storage type selects, without the walk's slack (a restore allocates it);
// each group's record; per rotation of a group listing them its elements; the groups' Control read lists and Transform write
// lists back to back, in group order. Nothing the machine chose beside the block layout CompiledModule records (the tilings, the
// dense indices, the derived input tables are formed again).
struct CompiledJointsUnit
    : n2io::UnitDef<units::compiledJoints, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledJoints";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<float> values;
    n2io::Array<std::uint16_t> halfValues;
    n2io::Array<CompiledJointGroup> groups;
    n2io::Array<std::uint8_t> rotationElements;
    n2io::Array<Slot> columnSlots;
    n2io::Array<Slot> writeSlots;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::DeltaBlockUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledJointsUnit) == 128u && alignof(CompiledJointsUnit) == 8u,
              "the compiled Joints unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledJointGroup> {
    using Record = rl5::format::CompiledJointGroup;

    struct ValuesOffset : Field<Record, decltype(Record::valuesOffset), &Record::valuesOffset> {
        static const std::size_t kOffset = offsetof(Record, valuesOffset);
        static constexpr const char* name() {
            return "valuesOffset";
        }
    };
    struct Rows : Field<Record, decltype(Record::rows), &Record::rows> {
        static const std::size_t kOffset = offsetof(Record, rows);
        static constexpr const char* name() {
            return "rows";
        }
    };
    struct Columns : Field<Record, decltype(Record::columns), &Record::columns> {
        static const std::size_t kOffset = offsetof(Record, columns);
        static constexpr const char* name() {
            return "columns";
        }
    };
    struct Rotations : Field<Record, decltype(Record::rotations), &Record::rotations> {
        static const std::size_t kOffset = offsetof(Record, rotations);
        static constexpr const char* name() {
            return "rotations";
        }
    };
    struct BlockHeight : Field<Record, decltype(Record::blockHeight), &Record::blockHeight> {
        static const std::size_t kOffset = offsetof(Record, blockHeight);
        static constexpr const char* name() {
            return "blockHeight";
        }
    };
    struct Type : Field<Record, decltype(Record::type), &Record::type> {
        static const std::size_t kOffset = offsetof(Record, type);
        static constexpr const char* name() {
            return "type";
        }
    };
    struct ListsElements : Field<Record, decltype(Record::listsElements), &Record::listsElements> {
        static const std::size_t kOffset = offsetof(Record, listsElements);
        static constexpr const char* name() {
            return "listsElements";
        }
    };
    struct MergedPairs : Field<Record, decltype(Record::mergedPairs), &Record::mergedPairs> {
        static const std::size_t kOffset = offsetof(Record, mergedPairs);
        static constexpr const char* name() {
            return "mergedPairs";
        }
    };
    using Fields = reflect::FieldList<ValuesOffset, Rows, Columns, Rotations, BlockHeight, Type, ListsElements, MergedPairs>;
};

template<>
struct Reflect<rl5::format::CompiledJointsUnit> {
    using Unit = rl5::format::CompiledJointsUnit;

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
    struct Values : Field<Unit, decltype(Unit::values), &Unit::values>, rl5::format::ValuesOf<rl5::FloatingPointType::Float> {
        static const std::size_t kOffset = offsetof(Unit, values);
        static constexpr const char* name() {
            return "values";
        }
    };
    struct HalfValues : Field<Unit, decltype(Unit::halfValues), &Unit::halfValues>,
                        rl5::format::ValuesOf<rl5::FloatingPointType::HalfFloat> {
        static const std::size_t kOffset = offsetof(Unit, halfValues);
        static constexpr const char* name() {
            return "halfValues";
        }
    };
    struct Groups : Field<Unit, decltype(Unit::groups), &Unit::groups> {
        static const std::size_t kOffset = offsetof(Unit, groups);
        static constexpr const char* name() {
            return "groups";
        }
    };
    struct RotationElements : Field<Unit, decltype(Unit::rotationElements), &Unit::rotationElements> {
        static const std::size_t kOffset = offsetof(Unit, rotationElements);
        static constexpr const char* name() {
            return "rotationElements";
        }
    };
    struct ColumnSlots : Field<Unit, decltype(Unit::columnSlots), &Unit::columnSlots>,
                         rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, columnSlots);
        static constexpr const char* name() {
            return "columnSlots";
        }
    };
    struct WriteSlots : Field<Unit, decltype(Unit::writeSlots), &Unit::writeSlots>,
                        rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Unit, writeSlots);
        static constexpr const char* name() {
            return "writeSlots";
        }
    };
    using Fields =
        reflect::FieldList<SlotTables, SlotObjects, Values, HalfValues, Groups, RotationElements, ColumnSlots, WriteSlots>;
};

}  // namespace n2io
