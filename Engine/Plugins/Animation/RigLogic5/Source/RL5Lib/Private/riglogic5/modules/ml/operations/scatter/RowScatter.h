// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace ml {

// Whether every lane of the range accepts its rows: participating in the step (`states`) with a nonzero weight.
// The lane forms judge it once per range (a span of whole vectors or the narrow vector): no scatter writes
// the flags, but as far as the compiler sees their bytes and floats could alias the row stores, so a test
// inside the row loop reloads them per row. An 8-lane range, lane 5 out of the step (`-`), lane 6 under a
// zero weight (`0`), and the same range with every lane accepting:
//
//   lane            0 1 2 3 4 5 6 7        0 1 2 3 4 5 6 7
//   accepts         . . . . . - 0 .        . . . . . . . .
//   control row r   dst[l] += src[l] for   dst[0..7] += src[0..7], no test per lane
//                   l in {0 1 2 3 4 7},
//                   dst[6] += default,
//                   dst[5] untouched
template<typename TFVec>
bool allAccept(const float* weights, const LaneState* states, LaneRange lanes) {
    bool all = true;
    for (Lane l = lanes.offset; l < lanes.offset + lanes.numLanes; ++l) {
        all = all && (states[l] == LaneState::Participating) && (weights[l] != 0.0f);
    }
    return all;
}

// The control rows over a lane vector.
template<typename TFVec>
RL5_NOINLINE void scatterControlsLanes(const MLControlRow* rows,
                                       std::uint32_t numRows,
                                       const float* outputs,
                                       float* controls,
                                       Lane laneStride,
                                       LaneRange lanes,
                                       const float* weights,
                                       const LaneState* states) {
    const bool accepted = allAccept<TFVec>(weights, states, lanes);
    const Lane end = lanes.offset + lanes.numLanes;
    for (std::uint32_t r = 0u; r < numRows; ++r) {
        const float* src = outputs + static_cast<std::size_t>(rows[r].source) * laneStride;
        float* dst = controls + address(rows[r].slot, 0u, laneStride);
        if (accepted) {
            for (Lane l = lanes.offset; l < end; ++l) {
                dst[l] += src[l];
            }
            continue;
        }
        for (Lane l = lanes.offset; l < end; ++l) {
            if (states[l] == LaneState::Participating) {
                dst[l] += (weights[l] == 0.0f) ? rows[r].defaultValue : src[l];
            }
        }
    }
}

// The `numRows` control rows over the range, from the network's output rows (`outputs` the first, the rows
// `laneStride` apart) added onto the lanes' Control slots (`controls` the store's first lane; no other
// built-in writes ML controls, so the sum is the value); a lane receives its row where it participates, the
// default where its weight is zero. One listed lane participates by its listing;
// its rows are one indexed read-modify-write each, its weight judged once.
template<typename TFVec>
void scatterControls(const MLControlRow* rows,
                     std::uint32_t numRows,
                     const float* outputs,
                     float* controls,
                     Lane laneStride,
                     LaneRange lanes,
                     const float* weights,
                     const LaneState* states) {
    if (lanes.numLanes == 1u) {
        const Lane lane = lanes.offset;
        const bool defaults = (weights[lane] == 0.0f);
        const float* laneOutputs = outputs + lane;
        for (std::uint32_t r = 0u; r < numRows; ++r) {
            controls[address(rows[r].slot, lane, laneStride)] +=
                defaults ? rows[r].defaultValue : laneOutputs[static_cast<std::size_t>(rows[r].source) * laneStride];
        }
        return;
    }
    scatterControlsLanes<TFVec>(rows, numRows, outputs, controls, laneStride, lanes, weights, states);
}

// One lane's additive rows (`outputs` and `transforms` the lane's first values).
template<typename TFVec, bool Strided>
void
scatterAdditiveLane(const MLAdditiveRow* rows, std::uint32_t numRows, const float* outputs, float* transforms, Lane laneStride) {
    const Lane step = Strided ? laneStride : 1u;
    for (std::uint32_t r = 0u; r < numRows; ++r) {
        transforms[address(rows[r].slot, 0u, step)] += rows[r].factor * outputs[static_cast<std::size_t>(rows[r].source) * step];
    }
}

// The additive rows over a lane vector.
template<typename TFVec>
RL5_NOINLINE void scatterAdditiveLanes(const MLAdditiveRow* rows,
                                       std::uint32_t numRows,
                                       const float* outputs,
                                       float* transforms,
                                       Lane laneStride,
                                       LaneRange lanes,
                                       const float* weights,
                                       const LaneState* states) {
    const bool accepted = allAccept<TFVec>(weights, states, lanes);
    const Lane end = lanes.offset + lanes.numLanes;
    for (std::uint32_t r = 0u; r < numRows; ++r) {
        const float* src = outputs + static_cast<std::size_t>(rows[r].source) * laneStride;
        float* dst = transforms + address(rows[r].slot, 0u, laneStride);
        if (accepted) {
            for (Lane l = lanes.offset; l < end; ++l) {
                dst[l] += rows[r].factor * src[l];
            }
            continue;
        }
        for (Lane l = lanes.offset; l < end; ++l) {
            if ((states[l] == LaneState::Participating) && (weights[l] != 0.0f)) {
                dst[l] += rows[r].factor * src[l];
            }
        }
    }
}

// The `numRows` additive rows of a transform scatter over the range, from the network's output rows onto
// the lanes' Transform slots (`transforms` the store's first lane); a lane receives its rows where it
// participates and its weight is not zero.
template<typename TFVec>
void scatterAdditive(const MLAdditiveRow* rows,
                     std::uint32_t numRows,
                     const float* outputs,
                     float* transforms,
                     Lane laneStride,
                     LaneRange lanes,
                     const float* weights,
                     const LaneState* states) {
    if (lanes.numLanes == 1u) {
        const Lane lane = lanes.offset;
        if (weights[lane] == 0.0f) {
            return;
        }
        scatterAdditiveLane<TFVec, true>(rows, numRows, outputs + lane, transforms + lane, laneStride);
        return;
    }
    scatterAdditiveLanes<TFVec>(rows, numRows, outputs, transforms, laneStride, lanes, weights, states);
}

}  // namespace ml

}  // namespace rl5
