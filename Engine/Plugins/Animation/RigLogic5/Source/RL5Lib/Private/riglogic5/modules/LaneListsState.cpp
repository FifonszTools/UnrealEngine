// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/LaneListsState.h"

#include <cstddef>

namespace rl5 {

LaneListsState::LaneListsState(std::size_t numLODs, Lane lanes_, const LaneTiling& tiling, MemoryResource* memRes) :
    laneLists{numLODs, lanes_, tiling, memRes},
    lanes{lanes_} {
}

LaneListsState::~LaneListsState() = default;

TiledLaneListsState::TiledLaneListsState(std::size_t numLODs, Lane lanes_, const LaneTiling& tiling_, MemoryResource* memRes) :
    LaneListsState{numLODs, lanes_, tiling_, memRes},
    tiling{tiling_} {
}

TiledLaneListsState::~TiledLaneListsState() = default;

}  // namespace rl5
