// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// A conditional table's rows over a unit's block, each of its arrays one entry a row, in the order of the block.
struct ConditionalTable {
    struct Lengths {
        std::uint32_t rows;     // at most 65535   [4]
        std::uint32_t outputs;  // at most 65535   [2]
    };

    static ConditionalTable layOut(const Lengths& lengths, BlockLayout* layout);

    // The rows every column holds, at most 65535: the rows a table over the columns holds.
    static std::uint16_t rowsOf(ConstArrayView<std::uint16_t> inputIndices_,
                                ConstArrayView<std::uint16_t> outputIndices_,
                                ConstArrayView<float> fromValues_,
                                ConstArrayView<float> toValues_,
                                ConstArrayView<float> slopeValues_,
                                ConstArrayView<float> cutValues_);

    // The table's rows taken from the first rows of the columns, which hold at least as many, and its interval skip
    // map built over them.
    void assign(ConstArrayView<std::uint16_t> inputIndices_,
                ConstArrayView<std::uint16_t> outputIndices_,
                ConstArrayView<float> fromValues_,
                ConstArrayView<float> toValues_,
                ConstArrayView<float> slopeValues_,
                ConstArrayView<float> cutValues_);
    // Whether every index the kernels follow lies in the table as `assign` lays it: each row's input below
    // `numInputs`, its output below numOutputs, and its interval skip the one `assign` builds over the rows.
    bool bounded(std::size_t numInputs) const;

    std::uint16_t getNumRows() const {
        return static_cast<std::uint16_t>(inputIndices.size());
    }

    std::uint16_t getNumOutputs() const {
        return numOutputs;
    }

    // The rows summed onto zeroed outputs, every output clamped to [0, 1].
    void calculateForward(const float* inputs, float* outputs) const;
    void calculateForward(const float* inputs, float* outputs, std::uint16_t numRows) const;

    // A row's band, its ends as stored: ascending, validation reports a band stored descending.
    ArrayView<float> fromValues;
    ArrayView<float> toValues;
    ArrayView<float> slopeValues;
    ArrayView<float> cutValues;
    ArrayView<std::uint16_t> intervalsRemaining;
    ArrayView<std::uint16_t> inputIndices;
    ArrayView<std::uint16_t> outputIndices;
    std::uint16_t numOutputs;
};

static_assert((sizeof(ConditionalTable::Lengths) == 8ul) && (alignof(ConditionalTable::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are");

}  // namespace rl5
