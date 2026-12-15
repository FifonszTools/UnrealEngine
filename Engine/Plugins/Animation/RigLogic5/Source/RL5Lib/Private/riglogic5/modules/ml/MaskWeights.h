// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace ml {

// An operation's mask weight of each lane of the range into `weights`: the product of its `numSlots` mask
// controls (`masks` the store's first lane, the slots `laneStride` apart), one without masks. The scalar
// glue takes the kernel's vector type as a template parameter alone: its arithmetic then keeps one copy per
// kernel TU, under that TU's model and instruction set, where a function without it would be one linker-chosen
// copy for all.
template<typename TFVec>
void
maskWeights(const float* masks, const Slot* slots, std::uint32_t numSlots, Lane laneStride, LaneRange lanes, float* weights) {
    const Lane end = lanes.offset + lanes.numLanes;
    for (Lane l = lanes.offset; l < end; ++l) {
        weights[l] = 1.0f;
    }
    for (std::uint32_t m = 0u; m < numSlots; ++m) {
        const float* mask = masks + address(slots[m], 0u, laneStride);
        for (Lane l = lanes.offset; l < end; ++l) {
            weights[l] *= mask[l];
        }
    }
}

// Whether some lane of the range has a zero weight and whether every lane has one: a range of ones
// copies and sums without a select per element, a range without a zero without one.
template<typename TFVec>
bool anyZero(const float* weights, LaneRange lanes) {
    bool zero = false;
    for (Lane l = lanes.offset; l < lanes.offset + lanes.numLanes; ++l) {
        zero = zero || (weights[l] == 0.0f);
    }
    return zero;
}

template<typename TFVec>
bool allOne(const float* weights, LaneRange lanes) {
    bool one = true;
    for (Lane l = lanes.offset; l < lanes.offset + lanes.numLanes; ++l) {
        one = one && (weights[l] == 1.0f);
    }
    return one;
}

// The scale over a lane vector; a range of ones is left as it is, and in a row another step reaches (`states`)
// an idle or a foreign lane.
template<typename TFVec>
RL5_NOINLINE void
scaleLanes(float* outputs, std::uint32_t rows, Lane laneStride, LaneRange lanes, const float* weights, const LaneState* states) {
    if (allOne<TFVec>(weights, lanes)) {
        return;
    }
    const bool partial =
        (states != nullptr) && (storeFormOf(states, lanes.offset, lanes.offset + lanes.numLanes) != StoreForm::Whole);
    const Lane end = lanes.offset + lanes.numLanes;
    for (std::uint32_t r = 0u; r < rows; ++r) {
        float* out = outputs + static_cast<std::size_t>(r) * laneStride;
        for (Lane l = lanes.offset; l < end; ++l) {
            if (partial && (states[l] != LaneState::Participating)) {
                continue;
            }
            out[l] = (weights[l] == 0.0f) ? 0.0f : out[l] * weights[l];
        }
    }
}

// The `rows` rows of a network's outputs (`outputs` the first, the rows `laneStride` apart) over the
// range, each lane scaled by its weight: zero clears the lane whatever it holds, one leaves the kernel's
// value (x * 1.0f is x for every value an arithmetic kernel produces; only a signalling NaN, which no
// arithmetic result is, would be quieted), a fraction multiplies.
template<typename TFVec>
void scale(float* outputs, std::uint32_t rows, Lane laneStride, LaneRange lanes, const float* weights, const LaneState* states) {
    if (lanes.numLanes == 1u) {
        const Lane lane = lanes.offset;
        const float weight = weights[lane];
        if (weight == 1.0f) {
            return;
        }
        for (std::uint32_t r = 0u; r < rows; ++r) {
            float& out = outputs[static_cast<std::size_t>(r) * laneStride + lane];
            out = (weight == 0.0f) ? 0.0f : out * weight;
        }
        return;
    }
    scaleLanes<TFVec>(outputs, rows, laneStride, lanes, weights, states);
}

}  // namespace ml

}  // namespace rl5
