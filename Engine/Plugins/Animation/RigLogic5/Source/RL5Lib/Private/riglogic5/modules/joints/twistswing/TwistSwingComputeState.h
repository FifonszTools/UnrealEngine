// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/LaneListsState.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <cstddef>

namespace rl5 {

// The lane list of every LOD of the rig the unit is dispatched at, filled by the LOD's Prepare chunk once per lane
// generation; the kernels write the Transform values in place and need no scratch. `compatible`: the same lane
// count and a unit of the `numLODs` the lists were made for.
class TwistSwingComputeState final : public LaneListsState {
public:
    TwistSwingComputeState(const TwistSwingComputeUnit& unit, Lane lanes_, MemoryResource* memRes);
    ~TwistSwingComputeState() override;

    bool compatible(const ComputeUnit* unit, Lane numLanes) const override;
};

}  // namespace rl5
