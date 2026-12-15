// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/LaneListsState.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"

namespace rl5 {

// The unit's working memory in one instance: per LOD of the rig the lane lists of its chunk.
class GUIToRawComputeState final : public TiledLaneListsState {
public:
    GUIToRawComputeState(const GUIToRawComputeUnit& unit, Lane lanes_, MemoryResource* memRes);
    ~GUIToRawComputeState() override;

    bool compatible(const ComputeUnit* unit, Lane numLanes) const override;
};

}  // namespace rl5
