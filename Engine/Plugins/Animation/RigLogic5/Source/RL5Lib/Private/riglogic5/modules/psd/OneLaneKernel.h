// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/psd/PSDComputeUnit.h"
#include "riglogic5/types/AddressSpace.h"

#include <tdm/Computations.h>

#include <algorithm>
#include <cstddef>

namespace rl5 {

namespace psd {

constexpr float kMinValue = 0.0f;
constexpr float kMaxValue = 1.0f;

// One lane of one chunk in place on the Control store (slot-major, `laneStride` lanes per slot): the
// chunk's inputs clamped into `clamped` by position, each of its nets stored to its slot, its inputs
// multiplied in index order, the bits the lane kernel reproduces. The views' pointers are read into
// locals first: a store into the Control store would otherwise reload them (MSVC assumes it may alias).
inline void
evaluateOneLane(const PSDComputeUnit& unit, const PSDChunk& chunk, float* controls, Lane lane, Lane laneStride, float* clamped) {
    const PSDNet* nets = unit.nets.data();
    const std::uint16_t* inputIndices = unit.inputIndices.data();
    const Slot* inputSlots = unit.inputSlots.data();
    const Slot* outputSlots = unit.outputSlots.data();
    const std::uint32_t numInputs = chunk.numInputs;
    const std::uint32_t end = chunk.netsOffset + chunk.numNets;
    for (std::uint32_t p = 0u; p < numInputs; ++p) {
        clamped[p] = tdm::clamp(controls[address(inputSlots[p], lane, laneStride)], kMinValue, kMaxValue);
    }
    for (std::uint32_t n = chunk.netsOffset; n < end; ++n) {
        const PSDNet& net = nets[n];
        float product = net.weight;
        for (std::uint32_t j = net.offset; j < net.offset + net.size; ++j) {
            product *= clamped[inputIndices[j]];
        }
        controls[address(outputSlots[n], lane, laneStride)] = std::min(kMaxValue, product);
    }
}

}  // namespace psd

}  // namespace rl5
