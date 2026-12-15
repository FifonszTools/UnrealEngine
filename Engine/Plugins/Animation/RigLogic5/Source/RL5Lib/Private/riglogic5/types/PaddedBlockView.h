// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <cstdint>

namespace rl5 {

template<typename T>
inline T roundUp(T number, T multiple) {
    return static_cast<T>(((number + multiple - 1) / multiple) * multiple);
}

// The first `size` entries along one axis of a matrix walked in blocks of `blockHeight` entries, the
// last block walked either full or as `halfHeight` entries, whatever fewer it stores (the joints' rows; a
// network layer's rows and its input columns): full blocks end at `sizePaddedToLastFullBlock`, and the last of them, where it
// holds entries past `size`, is masked off; `sizePaddedToSecondLastFullBlock` ends the full blocks before it, equal to
// `sizePaddedToLastFullBlock` where no mask-off is needed. The three are held as `TSize`, which the caller has checked
// holds `size` and `sizePaddedToLastFullBlock`.
template<typename TSize>
struct PaddedBlockView {
    TSize size;
    TSize sizePaddedToLastFullBlock;
    TSize sizePaddedToSecondLastFullBlock;

    PaddedBlockView() = default;
    PaddedBlockView(std::uint32_t numViewRows, std::uint32_t numPaddedRows, std::uint32_t blockHeight, std::uint32_t halfHeight) :
        size{static_cast<TSize>(numViewRows)} {
        const bool endsWithHalfBlock = (numPaddedRows % blockHeight) == halfHeight;
        const bool isViewBoundaryInLastHalfRows = (numPaddedRows - numViewRows) < halfHeight;
        const bool isViewBoundaryInLastHalfBlock = (endsWithHalfBlock && isViewBoundaryInLastHalfRows);
        const std::uint32_t halfTarget = (isViewBoundaryInLastHalfBlock ? halfHeight : blockHeight);
        const std::uint32_t numPaddedViewRows = roundUp(numViewRows, halfTarget);
        const bool isViewBoundaryOnBlockBoundary = (numPaddedViewRows == numViewRows);
        const bool maskOffLastBlock = (!isViewBoundaryOnBlockBoundary && !isViewBoundaryInLastHalfBlock);
        const std::uint32_t lastFullBlock = numPaddedViewRows - (numPaddedViewRows % blockHeight);
        sizePaddedToLastFullBlock = static_cast<TSize>(lastFullBlock);
        sizePaddedToSecondLastFullBlock = static_cast<TSize>(maskOffLastBlock ? lastFullBlock - blockHeight : lastFullBlock);
    }

    PaddedBlockView(std::uint32_t numViewRows,
                    std::uint32_t numBoundaryRowsPaddedToLastFullBlock,
                    std::uint32_t numBoundaryRowsPaddedToSecondLastFullBlock) :
        size{static_cast<TSize>(numViewRows)},
        sizePaddedToLastFullBlock{static_cast<TSize>(numBoundaryRowsPaddedToLastFullBlock)},
        sizePaddedToSecondLastFullBlock{static_cast<TSize>(numBoundaryRowsPaddedToSecondLastFullBlock)} {
    }
};

}  // namespace rl5
