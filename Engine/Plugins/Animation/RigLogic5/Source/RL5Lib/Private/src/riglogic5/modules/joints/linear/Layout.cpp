// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/linear/Layout.h"

#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/linear/InterleavedBlock.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace linear {

namespace {

std::uint64_t costPerRowOf(std::uint32_t candidate) {
    return (candidate >= 16u) ? 4u : 6u;
}

// The block `block` laid at `from` read into `rowMajor`, whose first row is the block's: column after column, each
// column's rows in their `stride` passes (pass `base` its rows base, base + stride, ...), a last block's pad rows passed
// over. The values past it.
template<typename T>
const T* readBlock(const T* from, const BlockShape& block, RowMajorView<T> rowMajor) {
    const std::uint32_t rows = block.dimensions.rows;
    const std::uint32_t padded = (rows == block.blockHeight) ? rows : roundUp(rows, block.padTo);
    const std::uint32_t skipped = (padded - rows) / block.stride;
    const std::uint32_t passRows = rows / block.stride;
    const std::uint32_t longPasses = rows % block.stride;
    const std::size_t step = static_cast<std::size_t>(block.stride) * rowMajor.rowStride;
    for (std::uint32_t col = 0u; col < block.dimensions.cols; ++col) {
        for (std::uint32_t base = 0u; base < block.stride; ++base) {
            const std::uint32_t numRead = passRows + ((base < longPasses) ? 1u : 0u);
            std::size_t at = static_cast<std::size_t>(base) * rowMajor.rowStride + col;
            for (std::uint32_t k = 0u; k < numRead; ++k, at += step) {
                rowMajor.values[at] = from[k];
            }
            from += numRead + skipped;
        }
    }
    return from;
}

}  // namespace

std::uint32_t blockHeightOf(std::uint32_t rows, ConstArrayView<std::uint32_t> heights) {
    std::uint32_t blockHeight = heights[heights.size() - 1ul];
    std::uint64_t leastCost = ~std::uint64_t{};
    for (const std::uint32_t candidate : heights) {
        const std::uint64_t cost = costPerRowOf(candidate) * paddedRowsOf(rows, candidate / 2u);
        if (cost < leastCost) {
            leastCost = cost;
            blockHeight = candidate;
        }
    }
    return blockHeight;
}

std::uint32_t slackOf(ConstArrayView<std::uint32_t> heights) {
    std::uint32_t narrowest = 0u;
    std::uint64_t lightest = ~std::uint64_t{};
    for (const std::uint32_t candidate : heights) {
        if (costPerRowOf(candidate) <= lightest) {
            lightest = costPerRowOf(candidate);
            narrowest = candidate;
        }
    }
    return (narrowest == 0u) ? 0u : (narrowest / 2u) - 1u;
}

std::uint32_t aheadRowsOf(Extent dimensions, std::uint32_t blockHeight) {
    const Region region = regionOf(dimensions.rows, dimensions.cols, blockHeight, blockHeight / 2u);
    return laysInterleavedBlock(region) ? (region.rows.sizePaddedToLastFullBlock - blockHeight) : dimensions.rows;
}

template<typename T>
std::uint32_t readBlockOrder(const T* values, const BlockShape& shape, RowMajorView<T> rowMajor) {
    const T* from = values;
    for (std::uint32_t first = 0u; first < shape.dimensions.rows; first += shape.blockHeight) {
        const std::uint32_t left = shape.dimensions.rows - first;
        const BlockShape block{Extent{(left < shape.blockHeight) ? left : shape.blockHeight, shape.dimensions.cols},
                               shape.blockHeight,
                               shape.padTo,
                               shape.stride};
        const RowMajorView<T> blockRows{rowMajor.values + static_cast<std::size_t>(first) * rowMajor.rowStride,
                                        rowMajor.rowStride};
        from = readBlock(from, block, blockRows);
    }
    return static_cast<std::uint32_t>(from - values);
}

template<typename T>
void rowMajorOf(const T* values, const BlockShape& shape, RowMajorView<T> rowMajor) {
    const Extent dimensions = shape.dimensions;
    const std::uint32_t aheadRows = aheadRowsOf(dimensions, shape.blockHeight);
    const BlockShape ahead{Extent{aheadRows, dimensions.cols}, shape.blockHeight, shape.padTo, shape.stride};
    const T* chunk = values + readBlockOrder(values, ahead, rowMajor);
    T* const interleaved = rowMajor.values + static_cast<std::size_t>(aheadRows) * rowMajor.rowStride;
    const std::uint32_t interleavedRows = dimensions.rows - aheadRows;
    for (std::uint32_t first = 0u; (interleavedRows != 0u) && (first < dimensions.cols); first += 4u) {
        const std::uint32_t left = dimensions.cols - first;
        const BlockShape inChunk{Extent{interleavedRows, (left < 4u) ? left : 4u}, shape.blockHeight, shape.padTo, shape.stride};
        chunk += readBlockOrder(chunk, inChunk, RowMajorView<T>{interleaved + first, rowMajor.rowStride});
    }
}

template std::uint32_t readBlockOrder(const float* values, const BlockShape& shape, RowMajorView<float> rowMajor);
template std::uint32_t readBlockOrder(const std::uint16_t* values, const BlockShape& shape, RowMajorView<std::uint16_t> rowMajor);
template void rowMajorOf(const float* values, const BlockShape& shape, RowMajorView<float> rowMajor);
template void rowMajorOf(const std::uint16_t* values, const BlockShape& shape, RowMajorView<std::uint16_t> rowMajor);

}  // namespace linear

}  // namespace rl5
