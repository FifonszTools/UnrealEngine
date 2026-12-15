// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeState.h"
#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeUnit.h"

#include <cstddef>

namespace rl5 {

AnimatedMapsState::AnimatedMapsState(std::size_t numLODs_, Lane lanes_, const LaneTiling& tiling_, MemoryResource* memRes) :
    TiledLaneListsState{numLODs_, lanes_, tiling_, memRes} {
}

bool AnimatedMapsState::compatible(const ComputeUnit* unit, Lane numLanes) const {
    const auto& compiled = *static_cast<const AnimatedMapsUnit*>(unit);
    return (numLanes == lanes) && (compiled.laneTiling == tiling) && (compiled.numLODs == laneLists.size());
}

AnimatedMapsState::~AnimatedMapsState() = default;

}  // namespace rl5
