// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <cstdint>

namespace rl5 {

// The unit's working state in one instance. Per LOD of the rig, the lane lists its Prepare chunk fills for the
// chunks behind it. Per thread and lane, the one-lane path's held rotation groups.
class MLComputeState : public ComputeState {
public:
    MLComputeState(const MLComputeUnit& unit, Lane lanes_, std::uint32_t threads_, MemoryResource* memRes);
    ~MLComputeState() override;

    bool compatible(const ComputeUnit* unit, Lane numLanes) const override;

    Lane lanes;                                     // the instance's                                         [16]
    std::uint32_t threads;                          // the instance's                                         [1]
    LaneTiling tiling;                              // the unit's                                             [{8, 8, 5, 5}]
    ChunkLaneLists laneLists;                       // per LOD of the rig: its tiled vectors and listed lanes
    AlignedVector<MLRotationBlock> rotationBlocks;  // per thread and lane, the one-lane path's held rotation groups; none
                                                    // for a unit without rotation groups
};

}  // namespace rl5
