// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/ml/MaskWeights.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace ml {

// One lane's term (`term` and `span` the lane's first rows): `span += sumWeight * term` row by row.
template<typename TFVec, bool Strided>
void accumulateLane(const float* term, float sumWeight, std::uint32_t rows, float* span, Lane laneStride) {
    for (std::size_t r = 0ul; r < rows; ++r) {
        const std::size_t at = Strided ? r * laneStride : r;
        span[at] += sumWeight * term[at];
    }
}

// The term over a lane vector. A zero-weight lane, and in a row another step reaches (`states`) an idle or a
// foreign one, is skipped, not selected around, so both arms are the one multiply-add statement the Fast arm may
// contract (a multiply-add with a select inside it, or a select on its sum, is not contracted on every compiler).
template<typename TFVec>
RL5_NOINLINE void accumulateLanes(const float* term,
                                  float sumWeight,
                                  std::uint32_t rows,
                                  float* span,
                                  Lane laneStride,
                                  LaneRange lanes,
                                  const float* weights,
                                  const LaneState* states) {
    const bool partial =
        (states != nullptr) && (storeFormOf(states, lanes.offset, lanes.offset + lanes.numLanes) != StoreForm::Whole);
    const bool whole = !anyZero<TFVec>(weights, lanes) && !partial;
    const Lane end = lanes.offset + lanes.numLanes;
    for (std::uint32_t r = 0u; r < rows; ++r) {
        const float* t = term + static_cast<std::size_t>(r) * laneStride;
        float* o = span + static_cast<std::size_t>(r) * laneStride;
        if (whole) {
            for (Lane l = lanes.offset; l < end; ++l) {
                o[l] += sumWeight * t[l];
            }
            continue;
        }
        for (Lane l = lanes.offset; l < end; ++l) {
            if ((weights[l] == 0.0f) || (partial && (states[l] != LaneState::Participating))) {
                continue;
            }
            o[l] += sumWeight * t[l];
        }
    }
}

// One term of a WeightedSum over the range of `rows` rows (`term` and `span` the spans' first rows, the
// rows `laneStride` apart): `span += sumWeight * term` lane by lane, a lane whose mask weight is zero
// adding nothing. A range without such a lane sums without the select; one lane sums its rows outright, strided:
// the lane of a stride of one takes accumulateLane's contiguous body.
template<typename TFVec>
void accumulate(const float* term,
                float sumWeight,
                std::uint32_t rows,
                float* span,
                Lane laneStride,
                LaneRange lanes,
                const float* weights,
                const LaneState* states) {
    if (lanes.numLanes == 1u) {
        const Lane lane = lanes.offset;
        if (weights[lane] == 0.0f) {
            return;
        }
        accumulateLane<TFVec, true>(term + lane, sumWeight, rows, span + lane, laneStride);
        return;
    }
    accumulateLanes<TFVec>(term, sumWeight, rows, span, laneStride, lanes, weights, states);
}

}  // namespace ml

}  // namespace rl5
