// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/ml/MaskWeights.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace ml {

// One lane's rows (`controls` and `span` the lane's first values), zeros where its weight is.
template<typename TFVec, bool Strided>
void gatherLane(const Slot* slots, std::uint32_t numSlots, const float* controls, float* span, Lane laneStride, bool zeros) {
    const Lane step = Strided ? laneStride : 1u;
    for (std::uint32_t i = 0u; i < numSlots; ++i) {
        span[static_cast<std::size_t>(i) * step] = zeros ? 0.0f : controls[address(slots[i], 0u, step)];
    }
}

// The gather over a lane vector: a range without a zero-weight lane copies each row, else selects per lane.
template<typename TFVec>
RL5_NOINLINE void gatherLanes(const Slot* slots,
                              std::uint32_t numSlots,
                              const float* controls,
                              float* span,
                              Lane laneStride,
                              LaneRange lanes,
                              const float* weights) {
    const bool whole = !anyZero<TFVec>(weights, lanes);
    const Lane end = lanes.offset + lanes.numLanes;
    for (std::uint32_t i = 0u; i < numSlots; ++i) {
        const float* src = controls + address(slots[i], 0u, laneStride);
        float* dst = span + static_cast<std::size_t>(i) * laneStride;
        if (whole) {
            std::memcpy(dst + lanes.offset, src + lanes.offset, static_cast<std::size_t>(lanes.numLanes) * sizeof(float));
            continue;
        }
        for (Lane l = lanes.offset; l < end; ++l) {
            dst[l] = (weights[l] == 0.0f) ? 0.0f : src[l];
        }
    }
}

// The `numSlots` Control rows at `slots` (`controls` the store's first lane, the slots `laneStride` apart)
// into the span's rows (`span` the first, the rows `laneStride` apart) over the range; a lane whose
// weight is zero receives zeros, a range without such a lane is copied, one lane's rows one float each.
// The span is the step's own, a Gather holding no row another step reaches: every lane of the range is stored.
template<typename TFVec>
void gather(const Slot* slots,
            std::uint32_t numSlots,
            const float* controls,
            float* span,
            Lane laneStride,
            LaneRange lanes,
            const float* weights) {
    if (lanes.numLanes == 1u) {
        const Lane lane = lanes.offset;
        const bool zeros = (weights[lane] == 0.0f);
        gatherLane<TFVec, true>(slots, numSlots, controls + lane, span + lane, laneStride, zeros);
        return;
    }
    gatherLanes<TFVec>(slots, numSlots, controls, span, laneStride, lanes, weights);
}

}  // namespace ml

}  // namespace rl5
