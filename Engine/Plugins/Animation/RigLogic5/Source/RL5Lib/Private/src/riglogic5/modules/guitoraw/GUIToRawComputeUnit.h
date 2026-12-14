// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"

#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

// A GUIToRaw unit's tables, in the order of its block.
struct GUIToRawCompiledTables {
    struct Lengths {
        std::uint32_t inputs;             // of inputSlots                           [2]
        std::uint32_t chunks;             // outputSlots holds a table's outputs a chunk   [1]
        ConditionalTable::Lengths table;  //                                        [{3, 3}]
    };

    static GUIToRawCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    ConditionalTable table;       // the set's entries at the id as its columns
    ArrayView<Slot> inputSlots;   // per table input: the GUI control's slot                   (address)  [17 42]
    ArrayView<Slot> outputSlots;  // per chunk x table output: the raw control's slot  (address)  [120 121 122]
};

static_assert((sizeof(GUIToRawCompiledTables::Lengths) == 16ul) && (alignof(GUIToRawCompiledTables::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are");

// One unit id of a fragment under the mapping set, built by compile and immutable afterwards: a chunk per span of
// consecutive LODs of its chunk's set storing the same outputs.
class GUIToRawComputeUnit : public ComputeUnit, public UnitTables<GUIToRawCompiledTables> {
public:
    // Whether a unit was read and, where it was, whether it holds the configured mapping set or an entry of it.
    enum class GUIEntries : std::uint8_t {
        Uncaptured,
        None,
        Held
    };

    explicit GUIToRawComputeUnit(MemoryResource* memRes_);
    ~GUIToRawComputeUnit() override;

    // A dispatch's pool buffer: one lane's table outputs, then on a line of its own where a vector fits the lanes a
    // vector's lanes of them.
    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;  // the unit's, for its tables and its compile's scratch
    n2io::UnitId unit;       // the DNA3 unit id, the compilation's chunk                             [3]
    LaneTiling tiling;       // the module's lane kernel's, what sizes the pool buffer
    std::uint32_t numLODs;   //                                                                       [4]
    // What finer compiles read here: of the guiToRawMapping unit at the id, where one is listed; of the guiIdTable
    // unit, in the fragment's Singleton unit alone.
    GUIEntries entries;
    GUIEntries mappingSet;
};

}  // namespace rl5
