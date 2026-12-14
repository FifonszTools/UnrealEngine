// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/guitoraw/GUIToRawComputeUnit.h"

#include <cstddef>

namespace rl5 {

GUIToRawCompiledTables GUIToRawCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    GUIToRawCompiledTables tables{};
    tables.table = ConditionalTable::layOut(lengths.table, layout);
    tables.inputSlots = layout->place<Slot>(lengths.inputs);
    // A product past the most a size holds is no length a block holds.
    const std::size_t outputs = std::size_t{lengths.chunks} * std::size_t{lengths.table.outputs};
    tables.outputSlots = layout->place<Slot>(
        ((lengths.table.outputs == 0u) || ((outputs / lengths.table.outputs) == lengths.chunks)) ? outputs : ~std::size_t{0});
    return tables;
}

GUIToRawComputeUnit::GUIToRawComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    tiling{},
    numLODs{},
    entries{GUIEntries::Uncaptured},
    mappingSet{GUIEntries::Uncaptured} {
}

GUIToRawComputeUnit::~GUIToRawComputeUnit() {
    release(memRes);
}

ComputeUnitMetadata GUIToRawComputeUnit::metadata() const {
    const bool kept = (entries != GUIEntries::Uncaptured) || (mappingSet != GUIEntries::Uncaptured);
    const std::size_t numOutputs = table.getNumOutputs();
    const std::size_t outputs = paddedToCacheLines<float>(numOutputs);
    const std::size_t vectors = paddedToCacheLines<float>(lengthOf<float>(numOutputs, tiling.widths.tile));
    return ComputeUnitMetadata{kept ? ComputeUnitFlags::Kept : ComputeUnitFlags::None,
                               PoolBufferSize{outputs + (tiling.fits(1u) ? vectors : 0ul), outputs, 0ul, 0ul, 0ul, vectors},
                               0ul};
}

}  // namespace rl5
