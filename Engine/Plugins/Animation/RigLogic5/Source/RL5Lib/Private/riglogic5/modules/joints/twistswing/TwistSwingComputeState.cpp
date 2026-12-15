// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/twistswing/TwistSwingComputeState.h"

namespace rl5 {

TwistSwingComputeState::TwistSwingComputeState(const TwistSwingComputeUnit& unit, Lane lanes_, MemoryResource* memRes) :
    LaneListsState{unit.numLODs, lanes_, kListEveryLane, memRes} {
}

TwistSwingComputeState::~TwistSwingComputeState() = default;

bool TwistSwingComputeState::compatible(const ComputeUnit* unit, Lane numLanes) const {
    return (lanes == numLanes) && (laneLists.size() == static_cast<const TwistSwingComputeUnit*>(unit)->numLODs);
}

}  // namespace rl5
