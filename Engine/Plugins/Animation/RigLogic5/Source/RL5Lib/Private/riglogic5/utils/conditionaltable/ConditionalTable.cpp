// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The one-lane conditional table under FPModel::Precise, the table's only arm.
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

#include "riglogic5/TypeDefs.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"
#include "riglogic5/utils/conditionaltable/ConditionalTableKernels.h"

#include <tdm/Computations.h>

#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable : 4365 4987)
#endif
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#ifdef _MSC_VER
    #pragma warning(pop)
#endif

namespace rl5 {

namespace {

const float clampMin = 0.0f;
const float clampMax = 1.0f;

}  // namespace

ConditionalTable ConditionalTable::layOut(const Lengths& lengths, BlockLayout* layout) {
    constexpr std::uint32_t kMost = std::numeric_limits<std::uint16_t>::max();
    // A length past what the table's uint16 counts hold is no length a block holds.
    const std::size_t rows = ((lengths.rows <= kMost) && (lengths.outputs <= kMost)) ? lengths.rows : ~std::size_t{0};
    ConditionalTable table{};
    table.fromValues = layout->place<float>(rows);
    table.toValues = layout->place<float>(rows);
    table.slopeValues = layout->place<float>(rows);
    table.cutValues = layout->place<float>(rows);
    table.intervalsRemaining = layout->place<std::uint16_t>(rows);
    table.inputIndices = layout->place<std::uint16_t>(rows);
    table.outputIndices = layout->place<std::uint16_t>(rows);
    table.numOutputs = static_cast<std::uint16_t>(lengths.outputs);
    return table;
}

std::uint16_t ConditionalTable::rowsOf(ConstArrayView<std::uint16_t> inputIndices_,
                                       ConstArrayView<std::uint16_t> outputIndices_,
                                       ConstArrayView<float> fromValues_,
                                       ConstArrayView<float> toValues_,
                                       ConstArrayView<float> slopeValues_,
                                       ConstArrayView<float> cutValues_) {
    const std::size_t rows = std::min({inputIndices_.size(),
                                       outputIndices_.size(),
                                       fromValues_.size(),
                                       toValues_.size(),
                                       slopeValues_.size(),
                                       cutValues_.size()});
    // Rows are indexed as uint16_t: saturate rather than let the narrowing cast wrap (65536 rows would read as empty).
    return static_cast<std::uint16_t>(std::min(rows, static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max())));
}

void ConditionalTable::assign(ConstArrayView<std::uint16_t> inputIndices_,
                              ConstArrayView<std::uint16_t> outputIndices_,
                              ConstArrayView<float> fromValues_,
                              ConstArrayView<float> toValues_,
                              ConstArrayView<float> slopeValues_,
                              ConstArrayView<float> cutValues_) {
    const std::size_t numRows = inputIndices.size();
    std::copy_n(inputIndices_.begin(), numRows, inputIndices.begin());
    std::copy_n(outputIndices_.begin(), numRows, outputIndices.begin());
    std::copy_n(fromValues_.begin(), numRows, fromValues.begin());
    std::copy_n(toValues_.begin(), numRows, toValues.begin());
    std::copy_n(slopeValues_.begin(), numRows, slopeValues.begin());
    std::copy_n(cutValues_.begin(), numRows, cutValues.begin());
    // Each run of rows of one input and output counts down the rows left in it after each.
    for (std::size_t i = {}; i < numRows;) {
        std::uint16_t numIntervals = 1u;
        intervalsRemaining[i] = 0u;
        for (std::size_t j = i + 1ul;
             (j < numRows) && (inputIndices[i] == inputIndices[j]) && (outputIndices[i] == outputIndices[j]);
             ++j) {
            intervalsRemaining[j] = numIntervals++;
        }
        std::uint16_t* start = intervalsRemaining.data() + i;
        std::reverse(start, start + numIntervals);
        i += numIntervals;
    }
}

bool ConditionalTable::bounded(std::size_t numInputs) const {
    const std::size_t numRows = inputIndices.size();
    for (std::size_t i = 0ul; i < numRows; ++i) {
        if ((inputIndices[i] >= numInputs) || (outputIndices[i] >= numOutputs)) {
            return false;
        }
        const bool runContinues =
            (i + 1ul < numRows) && (inputIndices[i] == inputIndices[i + 1ul]) && (outputIndices[i] == outputIndices[i + 1ul]);
        const std::size_t skip = runContinues ? std::size_t{intervalsRemaining[i + 1ul]} + 1ul : 0ul;
        if (intervalsRemaining[i] != skip) {
            return false;
        }
    }
    return true;
}

void ConditionalTable::calculateForward(const float* inputs, float* outputs, std::uint16_t numRequestedRows) const {
    std::fill_n(outputs, numOutputs, 0.0f);
    const std::uint16_t numEffectiveRows = std::min(numRequestedRows, getNumRows());
    for (std::uint16_t row = {}; row < numEffectiveRows; ++row) {
        const float inValue = inputs[inputIndices[row]];
        const float from = fromValues[row];
        const float to = toValues[row];
        if ((from <= inValue) && (inValue <= to)) {
            const std::uint16_t outIndex = outputIndices[row];
            const float slope = slopeValues[row];
            const float cut = cutValues[row];
            outputs[outIndex] += (slope * inValue + cut);
            row = static_cast<std::uint16_t>(row + intervalsRemaining[row]);
        }
    }
    for (std::size_t i = 0ul; i < numOutputs; ++i) {
        outputs[i] = tdm::clamp(outputs[i], clampMin, clampMax);
    }
}

void ConditionalTable::calculateForward(const float* inputs, float* outputs) const {
    calculateForward(inputs, outputs, static_cast<std::uint16_t>(outputIndices.size()));
}

void calculateForwardLane(const ConditionalTable& table,
                          const float* inputs,
                          const Slot* inputSlots,
                          float* outputs,
                          const Slot* outputSlots,
                          Lane laneStride,
                          Lane lane,
                          float* scratch) {
    const std::uint16_t* inputIndices = table.inputIndices.data();
    const std::uint16_t* outputIndices = table.outputIndices.data();
    const std::uint16_t* intervalsRemaining = table.intervalsRemaining.data();
    const float* fromValues = table.fromValues.data();
    const float* toValues = table.toValues.data();
    const float* slopeValues = table.slopeValues.data();
    const float* cutValues = table.cutValues.data();
    const std::uint16_t numRows = table.getNumRows();
    const std::size_t numOutputs = table.getNumOutputs();
    const float* in = inputs + lane;
    std::fill_n(scratch, numOutputs, 0.0f);
    for (std::uint16_t row = {}; row < numRows; ++row) {
        const float inValue = in[static_cast<std::size_t>(inputSlots[inputIndices[row]]) * laneStride];
        const float from = fromValues[row];
        const float to = toValues[row];
        if ((from <= inValue) && (inValue <= to)) {
            scratch[outputIndices[row]] += (slopeValues[row] * inValue + cutValues[row]);
            row = static_cast<std::uint16_t>(row + intervalsRemaining[row]);
        }
    }
    // tdm::clamp's comparisons, spelled as selects: MSVC compiles them to vmaxss + vminss, tdm::clamp here to a
    // vcmpltss + vblendvps pair per comparison (dumpbin on this TU, 2026-11-16).
    float* out = outputs + lane;
    for (std::size_t o = 0ul; o < numOutputs; ++o) {
        if (outputSlots[o] == kInvalidSlot) {
            continue;
        }
        float value = scratch[o];
        value = (value < clampMin) ? clampMin : value;
        value = (value > clampMax) ? clampMax : value;
        out[static_cast<std::size_t>(outputSlots[o]) * laneStride] = value;
    }
}

}  // namespace rl5

TRIMD_PRECISE_FP_END
