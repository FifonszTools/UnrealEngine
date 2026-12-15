// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableKernels.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace conditionaltable {

// The table's outputs summed in `scratch` for one vector, clamped to [0, 1] and stored to their slots on the
// vector's lanes: the participating lanes alone where `Participating` (the Masked store form), the lanes whose
// `lanes` mask is set blended over the others' values otherwise. The choice is the vector's, made once outside the
// outputs.
template<typename TFVec, bool Participating>
static FORCE_INLINE void storeOutputs(const float* scratch,
                                      std::size_t numOutputs,
                                      float* outputs,
                                      const Slot* outputSlots,
                                      std::size_t laneStride,
                                      Lane laneOffset,
                                      const TFVec& lanes) {
    constexpr std::size_t w = TFVec::size();
    const TFVec zero{};
    const TFVec one{1.0f};
    const auto bits = trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(lanes);
    for (std::size_t o = 0ul; o < numOutputs; ++o) {
        if (outputSlots[o] == kInvalidSlot) {
            continue;
        }
        TFVec value = TFVec::fromAlignedSource(scratch + o * w);
        value = trimd::andnot(value < zero, value);
        const TFVec above = (value > one);
        value = (one & above) | trimd::andnot(above, value);
        float* dest = outputs + static_cast<std::size_t>(outputSlots[o]) * laneStride + laneOffset;
        if (Participating) {
            value.alignedStore(dest, bits);
        } else {
            ((value & lanes) | trimd::andnot(lanes, TFVec::fromAlignedSource(dest))).alignedStore(dest);
        }
    }
}

template<typename TFVec>
RL5_NOINLINE void calculateForwardLanes(const ConditionalTable& table,
                                        const float* inputs,
                                        const Slot* inputSlots,
                                        float* outputs,
                                        const Slot* outputSlots,
                                        std::size_t laneStride,
                                        ConstArrayView<Lane> vectorOffsets,
                                        const float* mask,
                                        const StoreForm* forms,
                                        float* scratch) {
    constexpr std::size_t w = TFVec::size();
    const std::uint16_t* inputIndices = table.inputIndices.data();
    const std::uint16_t* outputIndices = table.outputIndices.data();
    const std::uint16_t* intervalsRemaining = table.intervalsRemaining.data();
    const float* fromValues = table.fromValues.data();
    const float* toValues = table.toValues.data();
    const float* slopeValues = table.slopeValues.data();
    const float* cutValues = table.cutValues.data();
    const std::uint16_t numRows = table.getNumRows();
    const std::size_t numOutputs = table.getNumOutputs();
    for (const Lane laneOffset : vectorOffsets) {
        std::fill_n(scratch, numOutputs * w, 0.0f);
        // The first matching band of an interval group takes the group's row on a lane; the group's
        // later rows add +0.0 there, which leaves every partial sum's bits unchanged (a sum that starts
        // at +0.0 is never -0.0).
        TFVec matched{};
        for (std::uint16_t row = 0u; row < numRows; ++row) {
            if ((row != 0u) && (intervalsRemaining[row - 1u] == 0u)) {
                matched = TFVec{};
            }
            const TFVec in = TFVec::fromAlignedSource(
                inputs + static_cast<std::size_t>(inputSlots[inputIndices[row]]) * laneStride + laneOffset);
            const TFVec from{fromValues[row]};
            const TFVec to{toValues[row]};
            const TFVec active = trimd::andnot(matched, (from <= in) & (in <= to));
            const TFVec slope{slopeValues[row]};
            const TFVec cut{cutValues[row]};
            float* sum = scratch + static_cast<std::size_t>(outputIndices[row]) * w;
            (TFVec::fromAlignedSource(sum) + ((slope * in + cut) & active)).alignedStore(sum);
            matched |= active;
        }
        const TFVec lanes = TFVec::fromAlignedSource(mask + laneOffset);
        if (forms[laneOffset] == StoreForm::Masked) {
            storeOutputs<TFVec, true>(scratch, numOutputs, outputs, outputSlots, laneStride, laneOffset, lanes);
        } else {
            storeOutputs<TFVec, false>(scratch, numOutputs, outputs, outputSlots, laneStride, laneOffset, lanes);
        }
    }
}

// The tiled vectors, then the narrow one where a vector of it is set.
template<typename TFVec, typename TNarrow>
void lanes(const ConditionalTable& table,
           const float* inputs,
           const Slot* inputSlots,
           float* outputs,
           const Slot* outputSlots,
           Lane laneStride,
           const TiledLanes& lanes,
           float* scratch) {
    calculateForwardLanes<TFVec>(table,
                                 inputs,
                                 inputSlots,
                                 outputs,
                                 outputSlots,
                                 laneStride,
                                 lanes.vectorOffsets,
                                 lanes.mask,
                                 lanes.forms,
                                 scratch);
    if (lanes.narrowOffset != kNoLane) {
        calculateForwardLanes<TNarrow>(table,
                                       inputs,
                                       inputSlots,
                                       outputs,
                                       outputSlots,
                                       laneStride,
                                       ConstArrayView<Lane>{&lanes.narrowOffset, 1ul},
                                       lanes.mask,
                                       lanes.forms,
                                       scratch);
    }
}

template<typename TFVec, typename TNarrow>
ConditionalTableKernels kernelsOver() {
    const LaneWidths widths{static_cast<Lane>(TFVec::size()), static_cast<Lane>(TNarrow::size())};
    const LaneThresholds thresholds{conditionalTableLaneThreshold(widths.tile), conditionalTableLaneThreshold(widths.tail)};
    return ConditionalTableKernels{&lanes<TFVec, TNarrow>, LaneTiling{widths, thresholds}};
}

// A set's kernels over its WidestNativeVec and TailVec.
template<typename ISA>
struct ISAKernels {
    static ConditionalTableKernels of() {
        return kernelsOver<WidestNativeVec<typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>,
                           TailVec<typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>>();
    }
};

}  // namespace conditionaltable

}  // namespace rl5
