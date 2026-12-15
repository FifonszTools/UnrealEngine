// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace linear {

// Whether a group's last block is a half block with a full block ahead of it, the two laid as one interleaved block
// (layOutBlocks). The full blocks end short of the rows only there: a last block over half the block
// height is masked off, its full blocks ending past the rows (regionOf).
static FORCE_INLINE bool laysInterleavedBlock(const Region& region) {
    return (region.rows.sizePaddedToLastFullBlock != 0u) && (region.rows.sizePaddedToLastFullBlock < region.rows.size);
}

// The last full block and the half block laid behind each four of its columns, the one address every walker of the
// block reads: column c's chunk starts (c & ~3) columns of both blocks in, its full rows (c & 3) block heights into the
// chunk, its half rows past the chunk's full rows, (c & 3) half strides in. `fullHeight` is the block height, a
// constant where the walk's vector fixes it (std::integral_constant), else the group's; `halfStride` is the half
// block's rows, its lanes past them read past the column and dropped. A block laid whole is the case `halfStride` 0:
// column c at c block heights in.
template<typename T, typename THeight>
struct InterleavedBlock {
    const T* values;
    THeight fullHeight;
    std::size_t halfStride;
    std::uint32_t numColumns;

    FORCE_INLINE std::size_t chunkStride() const {
        return 4ul * (static_cast<std::size_t>(fullHeight) + halfStride);
    }

    FORCE_INLINE std::size_t chunkOf(std::uint32_t column) const {
        return static_cast<std::size_t>(column & ~3u) * (static_cast<std::size_t>(fullHeight) + halfStride);
    }

    FORCE_INLINE const T* full(std::uint32_t column) const {
        return values + chunkOf(column) + static_cast<std::size_t>(column & 3u) * static_cast<std::size_t>(fullHeight);
    }

    // The column past the last of `column`'s chunk.
    FORCE_INLINE std::uint32_t chunkEndOf(std::uint32_t column) const {
        return std::min((column & ~3u) + 4u, numColumns);
    }

    // The half rows of the chunk at `chunk`, of `inChunk` columns.
    FORCE_INLINE const T* halfRowsOf(const T* chunk, std::size_t inChunk) const {
        return chunk + inChunk * static_cast<std::size_t>(fullHeight);
    }

    FORCE_INLINE const T* half(std::uint32_t column) const {
        const std::size_t inChunk = chunkEndOf(column) - (column & ~3u);
        return halfRowsOf(values + chunkOf(column), inChunk) + static_cast<std::size_t>(column & 3u) * halfStride;
    }
};

}  // namespace linear

}  // namespace rl5
