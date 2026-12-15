// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeUnit.h"

#include <cstddef>

namespace rl5 {

AnimatedMapsCompiledTables AnimatedMapsCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    AnimatedMapsCompiledTables tables{};
    tables.conditionals = ConditionalTable::layOut(lengths.conditionals, layout);
    tables.inputSlots = layout->place<Slot>(lengths.inputs);
    tables.outputSlots = layout->place<Slot>(lengths.conditionals.outputs);
    return tables;
}

AnimatedMapsUnit::AnimatedMapsUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    laneTiling{},
    numLODs{} {
}

AnimatedMapsUnit::~AnimatedMapsUnit() {
    release(memRes);
}

ComputeUnitMetadata AnimatedMapsUnit::metadata() const {
    const std::size_t numOutputs = outputSlots.size();
    const std::size_t outputs = paddedToCacheLines<float>(numOutputs);
    const std::size_t vectors = paddedToCacheLines<float>(lengthOf<float>(numOutputs, laneTiling.widths.tile));
    return ComputeUnitMetadata{ComputeUnitFlags::None,
                               PoolBufferSize{outputs + (laneTiling.fits(1u) ? vectors : 0ul), outputs, 0ul, 0ul, 0ul, vectors},
                               0ul};
}

}  // namespace rl5
