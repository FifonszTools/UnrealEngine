// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Extent.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace linear {

// The block height of a group of `rows` among the instruction set's `heights`, widest first: the one whose walk
// reads the fewest rows (the rows padded to half the block height: the vectors over a last block read that many,
// whatever fewer it stores), a block below sixteen
// rows weighing six to a wider block's four (measured: a quarter-width block must at least halve the rows to win),
// ties to the widest.
std::uint32_t blockHeightOf(std::uint32_t rows, ConstArrayView<std::uint32_t> heights);

// The zeroed values JointStorage::values ends with: the most a walk at the height blockHeightOf selects reads past a
// group's last column, the rows it reads less the group's. Among the heights weighed alike the selection reads the
// fewest, so the narrowest of the lightest bounds it at half its height less one (reached a row past a block), and a
// heavier height wins only where it reads fewer still; the tile reads at most three past. None without heights.
std::uint32_t slackOf(ConstArrayView<std::uint32_t> heights);

// The rows of a group laid in the block order at `blockHeight` ahead of its interleaved block (laysInterleavedBlock),
// every row where it has none: the one derivation of whether layOutBlocks interleaves. A function of the block height
// alone, so every instruction set and storage that walks the height reads one order.
std::uint32_t aheadRowsOf(Extent dimensions, std::uint32_t blockHeight);

// A group's row-major values in TWriter's block order at TWriter::blockHeight(), the rows aheadRowsOf names whole, the
// rows behind them as one interleaved block four columns at a time: a chunk's full rows, column after column, then its
// half rows (the last chunk's columns % 4 alike), which is TWriter's block order over the chunk's columns alone, so
// every value is written once. Inside a set's target region it calls TWriter, whose type carries the set, and
// out-of-line functions of baseline translation units, never an inline function shared with baseline code: that is one
// symbol over units of different sets, the linker keeping any set's copy for every caller.
template<typename TWriter, typename T, typename TSource>
void layOutBlocks(T* values, const TSource* rowMajor, Extent dimensions) {
    const std::uint32_t aheadRows = aheadRowsOf(dimensions, TWriter::blockHeight());
    T* chunk = values + TWriter::optimize(values, rowMajor, Extent{aheadRows, dimensions.cols}, dimensions.cols);
    if (aheadRows == dimensions.rows) {
        return;
    }
    const TSource* const interleaved = rowMajor + static_cast<std::size_t>(aheadRows) * dimensions.cols;
    const std::uint32_t interleavedRows = dimensions.rows - aheadRows;
    for (std::uint32_t first = 0u; first < dimensions.cols; first += 4u) {
        const std::uint32_t left = dimensions.cols - first;
        const Extent inChunk{interleavedRows, (left < 4u) ? left : 4u};
        chunk += TWriter::optimize(chunk, interleaved + first, inChunk, dimensions.cols);
    }
}

// The order a block writer lays `dimensions` row-major values in (Optimizer<TFVec, blockHeight, padTo, stride>):
// per block and column its rows, `stride` passes of every stride-th row, a last block short of `blockHeight` padded
// to `padTo` rows a column.
struct BlockShape {
    Extent dimensions;
    std::uint32_t blockHeight;
    std::uint32_t padTo;
    std::uint32_t stride;
};

// Row-major values at `values`, `rowStride` apart a row.
template<typename T>
struct RowMajorView {
    T* values;
    std::uint32_t rowStride;
};

// The inverse of the writer of `shape`: each value it lays at `values` into its row-major place in `rowMajor`, a pad
// read by none; the values the writer lays, pads included. A reader of a block layout at run-time heights, so a unit
// laid at any height a set lays is read by every set's restore. Defined for float and std::uint16_t.
template<typename T>
std::uint32_t readBlockOrder(const T* values, const BlockShape& shape, RowMajorView<T> rowMajor);

// The inverse of layOutBlocks at the writer of `shape`: a Linear group's `shape.dimensions` values laid at `values` (its
// walked columns: the rows aheadRowsOf names in block order, then each four columns' interleaved block) into `rowMajor`.
// Defined for float and std::uint16_t.
template<typename T>
void rowMajorOf(const T* values, const BlockShape& shape, RowMajorView<T> rowMajor);

}  // namespace linear

}  // namespace rl5
