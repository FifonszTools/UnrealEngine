// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeUnit.h"

namespace rl5 {

BlendShapeChannelsCompiledTables BlendShapeChannelsCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    BlendShapeChannelsCompiledTables tables{};
    tables.inputSlots = layout->place<Slot>(lengths.rows);
    tables.outputSlots = layout->place<Slot>(lengths.rows);
    return tables;
}

BlendShapeChannelsUnit::BlendShapeChannelsUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    numLODs{} {
}

BlendShapeChannelsUnit::~BlendShapeChannelsUnit() {
    release(memRes);
}

}  // namespace rl5
