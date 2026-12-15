// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"

#include <cstdint>

namespace rl5 {

// A BlendShapeChannels unit's tables, in the order of its block.
struct BlendShapeChannelsCompiledTables {
    struct Lengths {
        std::uint32_t rows;  // of both tables   [3]
    };

    static BlendShapeChannelsCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    ArrayView<Slot> inputSlots;   // per row, the Control slot read: {4, 5, 7}
    ArrayView<Slot> outputSlots;  // per row, the BlendShapeWeight slot written: {2, 3, 5}
};

static_assert((sizeof(BlendShapeChannelsCompiledTables::Lengths) == 4ul) &&
                  (alignof(BlendShapeChannelsCompiledTables::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are");

// One blendShapeChannelIdTable unit's driven channels, the control slot read and the channel slot written
// per row, with one chunk active at every LOD its chunk's set holds, which copies every row.
class BlendShapeChannelsUnit : public ComputeUnit, public UnitTables<BlendShapeChannelsCompiledTables> {
public:
    explicit BlendShapeChannelsUnit(MemoryResource* memRes_);
    ~BlendShapeChannelsUnit() override;

    MemoryResource* memRes;  // the unit's, for its tables and its compile's scratch
    std::uint32_t numLODs;   // 2 for unit 1
};

}  // namespace rl5
