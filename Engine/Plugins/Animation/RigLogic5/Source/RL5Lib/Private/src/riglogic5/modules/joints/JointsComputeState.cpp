// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsComputeState.h"

#include "riglogic5/modules/joints/linear/LaneTileKernel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

GroupLengths widestOf(const JointsComputeUnit& unit, bool gathers, bool tiled) {
    const bool tiles = unit.tiles;
    GroupLengths lengths{};
    for (const JointGroup& stored : unit.storage.groups) {
        const std::uint32_t tileRows = tiledRowsOf(unit.linear.lanes != nullptr, stored);
        const std::uint32_t columns = stored.view.region.columns.size;
        const std::uint32_t none = 0u;
        const std::uint32_t outputs = std::uint32_t{stored.view.region.rows.size} + 4u * std::uint32_t{stored.view.rotations};
        const bool gathered = gathers || (stored.view.numMergedPairs != 0u);
        lengths.outputs = std::max(lengths.outputs, gathered ? inputsOffsetOf(stored) + columns : outputs);
        lengths.panel = std::max(lengths.panel, linear::panelled(tileRows, stored.view.numMergedPairs) ? columns : none);
        lengths.columnInputs = std::max(lengths.columnInputs, (tiled && tiles && (tileRows != 0u)) ? columns : none);
    }
    return lengths;
}

std::size_t columnInputsFloatsOf(const GroupLengths& lengths) {
    return paddedToCacheLines<const float*>(lengths.columnInputs) * (sizeof(const float*) / sizeof(float));
}

std::size_t tileFloatsOf(const GroupLengths& lengths, Lane panelLanes) {
    return (panelLanes == 0u) ? 0ul : std::max(columnInputsFloatsOf(lengths), std::size_t{lengths.panel} * panelLanes);
}

void measurePoolBuffer(JointsComputeUnit* unit) {
    const LaneTiling tiling = unit->tilings.empty() ? LaneTiling{} : unit->tilings.front();
    const GroupLengths oneLane = widestOf(*unit, tiling.stride(1u) != 1u, tiling.vectorLanes(1u) != 0u);
    const GroupLengths severalLanes = widestOf(*unit, true, tiling.widths.tile != 0u);
    std::uint32_t staged = 0u;
    for (const JointGroup& stored : unit->storage.groups) {
        const std::uint32_t none = 0u;
        staged =
            std::max(staged, (tiledRowsOf(unit->linear.lanes != nullptr, stored) != 0u) ? convertedRowsOf(stored.view) : none);
    }
    unit->oneLaneLengths = oneLane;
    unit->severalLanesLengths = severalLanes;
    unit->laneScratchRows = staged;
}

JointsComputeState::JointsComputeState(const JointsComputeUnit& unit, Lane lanes_, MemoryResource* memRes) :
    laneLists{unit.numLODs, lanes_, unit.tilings.empty() ? LaneTiling{} : unit.tilings.front(), memRes},
    panelLanes{unit.tilings.empty() ? Lane{0u} : unit.tilings.front().panelLanes(lanes_)},
    lanes{lanes_},
    tiling{unit.tilings.empty() ? LaneTiling{} : unit.tilings.front()} {
}

JointsComputeState::~JointsComputeState() = default;

bool JointsComputeState::compatible(const ComputeUnit* unit, Lane numLanes) const {
    const auto& joints = *static_cast<const JointsComputeUnit*>(unit);
    const LaneTiling theirs = joints.tilings.empty() ? LaneTiling{} : joints.tilings.front();
    return (numLanes == lanes) && (joints.numLODs == laneLists.size()) && (theirs == tiling);
}

}  // namespace rl5
