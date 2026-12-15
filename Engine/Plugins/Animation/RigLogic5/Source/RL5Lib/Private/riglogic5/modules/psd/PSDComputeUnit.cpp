// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/psd/PSDComputeUnit.h"

namespace rl5 {

PSDCompiledTables PSDCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    PSDCompiledTables tables{};
    tables.nets = layout->place<PSDNet>(lengths.nets);
    tables.chunks = layout->place<PSDChunk>(lengths.chunks);
    tables.inputSlots = layout->place<Slot>(lengths.inputs);
    tables.outputSlots = layout->place<Slot>(lengths.nets);
    tables.inputIndices = layout->place<std::uint16_t>(lengths.inputIndices);
    return tables;
}

PSDComputeUnit::PSDComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    tiling{},
    numLODs{} {
}

PSDComputeUnit::~PSDComputeUnit() {
    release(memRes);
}

ComputeUnitMetadata PSDComputeUnit::metadata() const {
    const std::size_t numInputs = inputSlots.size();
    const std::size_t clamped = paddedToCacheLines<float>(numInputs);
    const std::size_t vectors = paddedToCacheLines<float>(lengthOf<float>(numInputs, tiling.widths.tile));
    return ComputeUnitMetadata{ComputeUnitFlags::None,
                               PoolBufferSize{clamped + (tiling.fits(1u) ? vectors : 0ul), clamped, 0ul, 0ul, 0ul, vectors},
                               0ul};
}

}  // namespace rl5
