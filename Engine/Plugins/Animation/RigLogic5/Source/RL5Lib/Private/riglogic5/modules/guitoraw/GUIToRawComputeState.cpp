// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/guitoraw/GUIToRawComputeState.h"

namespace rl5 {

GUIToRawComputeState::GUIToRawComputeState(const GUIToRawComputeUnit& unit, Lane lanes_, MemoryResource* memRes) :
    TiledLaneListsState{unit.numLODs, lanes_, unit.tiling, memRes} {
}

GUIToRawComputeState::~GUIToRawComputeState() = default;

bool GUIToRawComputeState::compatible(const ComputeUnit* unit, Lane numLanes) const {
    const auto& mapping = *static_cast<const GUIToRawComputeUnit*>(unit);
    return (numLanes == lanes) && (mapping.tiling == tiling) && (mapping.numLODs == laneLists.size());
}

}  // namespace rl5
