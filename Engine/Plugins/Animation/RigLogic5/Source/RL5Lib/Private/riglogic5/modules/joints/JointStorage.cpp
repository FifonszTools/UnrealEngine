// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointStorage.h"

#include "riglogic5/modules/joints/linear/LaneTileKernel.h"

#include <algorithm>

namespace rl5 {

JointStorage::JointStorage(MemoryResource* memRes) :
    values{memRes},
    groups{memRes},
    rowSlots{memRes},
    rotationElements{memRes} {
}

std::size_t JointStorage::bytes() const {
    return values.fp32.size() * sizeof(float) + values.fp16.size() * sizeof(std::uint16_t) + groups.size() * sizeof(JointGroup) +
           rowSlots.size() * sizeof(Slot) + rotationElements.size() * sizeof(std::uint8_t);
}

void RowPermutation::apply(ConstArrayView<std::uint16_t> order, ArrayView<float> values) {
    const std::size_t width = (order.size() == 0ul) ? 0ul : values.size() / order.size();
    std::fill_n(placed.begin(), order.size(), std::uint8_t{0u});
    for (std::size_t start = 0ul; start < order.size(); ++start) {
        if ((placed[start] != 0u) || (order[start] == start)) {
            continue;
        }
        std::copy_n(values.data() + start * width, width, displaced.data());
        std::size_t r = start;
        for (std::size_t from = order[r]; from != start; r = from, from = order[r]) {
            std::copy_n(values.data() + from * width, width, values.data() + r * width);
            placed[r] = 1u;
        }
        std::copy_n(displaced.data(), width, values.data() + r * width);
        placed[r] = 1u;
    }
}

void ColumnPairs::form(std::uint32_t columns) {
    std::fill_n(partners.begin(), columns, kNoPartner);
    // Open addressing over at least twice the columns, indexed by a key's high bits times the golden ratio: a lookup
    // ends at an empty entry.
    std::uint32_t shift = 32u;
    while ((std::uint32_t{1u} << (32u - shift)) < 2u * columns) {
        --shift;
    }
    const std::uint32_t mask = (std::uint32_t{1u} << (32u - shift)) - 1u;
    std::fill_n(table.begin(), std::size_t{mask} + 1ul, kNoPartner);
    numMergedPairs = 0u;
    for (std::uint32_t c = 0u; c < columns; ++c) {
        if (keys[c] == 0u) {
            continue;
        }
        std::uint32_t at = (keys[c] * 0x9E3779B1u) >> shift;
        for (; table[at] != kNoPartner; at = (at + 1u) & mask) {
            const std::uint32_t held = table[at];
            if ((numMergedPairs < kMaxMergedPairs) && (partners[held] == kNoPartner) && (keys[held] == keys[c])) {
                partners[held] = static_cast<std::uint16_t>(c);
                partners[c] = static_cast<std::uint16_t>(held);
                ++numMergedPairs;
                break;
            }
        }
        if (partners[c] == kNoPartner) {
            table[at] = static_cast<std::uint16_t>(c);
        }
    }
    if (numMergedPairs != 0u) {
        layOrder(columns);
    }
}

void ColumnPairs::layOrder(std::uint32_t columns) {
    std::uint32_t single = 0u;
    std::uint32_t pair = columns - 2u * numMergedPairs;
    for (std::uint32_t c = 0u; c < columns; ++c) {
        if (partners[c] == kNoPartner) {
            order[single++] = static_cast<std::uint16_t>(c);
        } else if (partners[c] > c) {
            order[pair] = static_cast<std::uint16_t>(c);
            order[pair + numMergedPairs] = partners[c];
            ++pair;
        }
    }
}

void ColumnPairs::reduce(ArrayView<float> rowMajor, std::uint32_t rows, std::uint32_t columns) {
    const std::uint32_t walked = columns - numMergedPairs;
    for (std::size_t r = 0ul; r < rows; ++r) {
        std::copy_n(rowMajor.data() + r * columns, columns, row.data());
        float* reduced = rowMajor.data() + r * walked;
        for (std::uint32_t k = 0u; k < walked; ++k) {
            reduced[k] = row[order[k]];
        }
    }
}

bool mergePays(std::uint32_t rows, std::uint32_t columns, std::uint32_t numMergedPairs, std::uint32_t blockHeight) {
    constexpr std::uint64_t kGatherCost = 4u;
    constexpr std::uint64_t kSumCost = 3u;
    constexpr std::uint64_t kColumnHalfBlockCost = 3u;
    if (rows < linear::kLanePanelRows) {
        return false;
    }
    const std::uint32_t halfHeight = blockHeight / 2u;
    const std::uint64_t halfBlocks = (rows + halfHeight - 1u) / halfHeight;
    const std::uint64_t walked = columns - numMergedPairs;
    return kColumnHalfBlockCost * halfBlocks * numMergedPairs > kGatherCost * walked + kSumCost * numMergedPairs;
}

}  // namespace rl5
