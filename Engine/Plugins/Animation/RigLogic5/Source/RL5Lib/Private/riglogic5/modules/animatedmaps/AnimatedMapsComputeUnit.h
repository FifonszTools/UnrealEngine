// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"

#include <cstdint>

namespace rl5 {

// An AnimatedMaps unit's tables, in the order of its block.
struct AnimatedMapsCompiledTables {
    struct Lengths {
        std::uint32_t inputs;                    // of inputSlots                                     [3]
        ConditionalTable::Lengths conditionals;  // its outputs those of outputSlots   [{4, 2}]
    };

    static AnimatedMapsCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    ConditionalTable conditionals;  // the unit's rows over dense table indices
    ArrayView<Slot> inputSlots;     // the table's inputs' Control slots in table input order: {12, 13, 40}
    ArrayView<Slot> outputSlots;    // the table's outputs' AnimatedMap slots in table output order: {3, 7}
};

static_assert((sizeof(AnimatedMapsCompiledTables::Lengths) == 12ul) && (alignof(AnimatedMapsCompiledTables::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are");

// One animatedMapMappings unit's conditional table over its distinct controls and maps, with one chunk
// active at every LOD its chunk's set holds. A map has one writer, so the chunk stores every map outright.
class AnimatedMapsUnit : public ComputeUnit, public UnitTables<AnimatedMapsCompiledTables> {
public:
    explicit AnimatedMapsUnit(MemoryResource* memRes_);
    ~AnimatedMapsUnit() override;

    // A dispatch's pool buffer: one lane's table outputs, then on a line of its own where a vector fits the lanes the
    // lane kernel's accumulators, the table's outputs by a vector's lanes.
    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;  // the unit's, for its tables and its compile's scratch
    LaneTiling laneTiling;   // the instruction set's vector and narrow lane widths, what sizes the pool buffer: {8, 4} on AVX
    std::uint32_t numLODs;   // 2
};

}  // namespace rl5
