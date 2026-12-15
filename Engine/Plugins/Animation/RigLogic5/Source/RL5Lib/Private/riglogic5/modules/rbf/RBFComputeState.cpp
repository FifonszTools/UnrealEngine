// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/rbf/RBFComputeState.h"

namespace rl5 {

RBFComputeState::RBFComputeState(const RBFComputeUnit& unit, Lane lanes_, MemoryResource* memRes) :
    TiledLaneListsState{unit.numLODs, lanes_, unit.tiling, memRes} {
}

RBFComputeState::~RBFComputeState() = default;

bool RBFComputeState::compatible(const ComputeUnit* unit, Lane numLanes) const {
    const auto& target = *static_cast<const RBFComputeUnit*>(unit);
    return (lanes == numLanes) && (laneLists.size() == target.numLODs) && (tiling == target.tiling);
}

}  // namespace rl5
