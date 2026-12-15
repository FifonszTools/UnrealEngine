// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeState.h"
#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeUnit.h"

namespace rl5 {

BlendShapeChannelsState::BlendShapeChannelsState(std::size_t numLODs_, Lane lanes_, MemoryResource* memRes) :
    LaneListsState{numLODs_, lanes_, blendShapeChannelsLaneTiling, memRes} {
}

BlendShapeChannelsState::~BlendShapeChannelsState() = default;

bool BlendShapeChannelsState::compatible(const ComputeUnit* unit, Lane numLanes) const {
    return (numLanes == lanes) && (static_cast<const BlendShapeChannelsUnit*>(unit)->numLODs == laneLists.size());
}

}  // namespace rl5
