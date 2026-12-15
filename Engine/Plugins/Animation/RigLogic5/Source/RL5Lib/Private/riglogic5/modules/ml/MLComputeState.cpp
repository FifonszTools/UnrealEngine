// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/ml/MLComputeState.h"

#include "riglogic5/TypeDefs.h"

#include <cstdint>

namespace rl5 {

namespace {

std::uint64_t rotationBlocksLength(const MLComputeUnit& unit, Lane lanes, std::uint32_t threads) {
    return (unit.rotationGroups.size() == 0ul) ? std::uint64_t{0u} : std::uint64_t{threads} * lanes;
}

}  // namespace

MLComputeState::MLComputeState(const MLComputeUnit& unit, Lane lanes_, std::uint32_t threads_, MemoryResource* memRes) :
    lanes{lanes_},
    threads{threads_},
    tiling{unit.laneTiling},
    laneLists{unit.numLODs, lanes, tiling, memRes},
    rotationBlocks{memRes} {
    rotationBlocks.resize(lengthOf<MLRotationBlock>(rotationBlocksLength(unit, lanes, threads)));
}

MLComputeState::~MLComputeState() = default;

// At the lanes and tiling the state was made for, the regions follow the `numLODs` and whether the unit holds
// rotation groups.
bool MLComputeState::compatible(const ComputeUnit* computeUnit, Lane numLanes) const {
    const auto& unit = *static_cast<const MLComputeUnit*>(computeUnit);
    return (numLanes == lanes) && (unit.laneTiling == tiling) && (laneLists.size() == unit.numLODs) &&
           (rotationBlocks.size() == rotationBlocksLength(unit, lanes, threads));
}

}  // namespace rl5
