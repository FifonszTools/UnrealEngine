// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsComputeUnit.h"

#include "riglogic5/modules/joints/JointsComputeState.h"

namespace rl5 {

JointsComputeUnit::JointsComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    storage{memRes_},
    dense{memRes_},
    tilings{memRes_},
    inputSlots{},
    inputFirsts{memRes_},
    incidences{memRes_},
    linear{},
    quaternion{},
    conversion{},
    numLODs{},
    laneScratchRows{},
    activeWords{},
    activeCeiling{},
    activeDenseSlots{},
    tiles{},
    oneLaneLengths{},
    severalLanesLengths{},
    rotationSequence{},
    deltaGroups{} {
}

JointsComputeUnit::~JointsComputeUnit() = default;

ComputeUnitMetadata JointsComputeUnit::metadata() const {
    // A tiling whose tail vector fits one lane stages and panels at one lane too.
    const LaneTiling tiling = tilings.empty() ? LaneTiling{} : tilings.front();
    const std::size_t oneLaneTile =
        std::size_t{laneScratchRows} * tiling.vectorLanes(1u) + tileFloatsOf(oneLaneLengths, tiling.panelLanes(1u));
    return ComputeUnitMetadata{(deltaGroups.get() != nullptr) ? ComputeUnitFlags::Kept : ComputeUnitFlags::None,
                               PoolBufferSize{floatsOf(oneLaneLengths) + oneLaneTile,
                                              floatsOf(severalLanesLengths),
                                              0ul,
                                              laneScratchRows,
                                              severalLanesLengths.panel,
                                              columnInputsFloatsOf(severalLanesLengths)},
                               carriedSizeOf(*this)};
}

}  // namespace rl5
