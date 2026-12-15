// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/LaneListsState.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <cstddef>

namespace rl5 {

// Lanes copied together as one group: a group's span of a row is 32 bytes, one AVX register or two
// SSE ones, copied as one where every lane of the group participates.
constexpr LaneTiling blendShapeChannelsLaneTiling{LaneWidths{8u, 8u}, LaneThresholds{8u, 8u}};

// Per LOD of the rig, the groups whose every lane participates as the tiled vectors, every other participating
// lane listed.
class BlendShapeChannelsState final : public LaneListsState {
public:
    BlendShapeChannelsState(std::size_t numLODs_, Lane lanes_, MemoryResource* memRes);
    ~BlendShapeChannelsState() override;

    bool compatible(const ComputeUnit* unit, Lane numLanes) const override;
};

}  // namespace rl5
