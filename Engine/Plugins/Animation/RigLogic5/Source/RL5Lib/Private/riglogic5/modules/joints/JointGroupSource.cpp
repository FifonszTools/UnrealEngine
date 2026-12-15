// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsSource.h"

#include <dna3/Views.h>
#include <n2io/Macros.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace {

constexpr std::size_t kPartHeader = 3ul;
// From a column's place to the place of the next column of the block and of the group.
constexpr std::uint32_t kNextColumn = (1u << kGroupColumnShift) | 1u;

// The spans of a part's `length` columns, from their places, into `spans`.
void columnSpansOf(const std::uint32_t* places, std::size_t length, Vector<ColumnSpan>* spans) {
    spans->clear();
    // A part has a span a column at most; reserved so, the scratch grows only for a part wider than any before it.
    spans->reserve(length);
    for (std::size_t c = 0ul; c < length; ++c) {
        if ((c != 0ul) && (places[c] == places[c - 1ul] + kNextColumn)) {
            ++spans->back().length;
        } else {
            spans->push_back(ColumnSpan{places[c] & kBlockColumnMask, places[c] >> kGroupColumnShift, 1u});
        }
    }
}

// The block's row `from` into the group's `row`, zero in the columns the part lacks: a row that is one span of the
// block's floats is copied and nothing of it zeroed.
void readRow(ConstArrayView<ColumnSpan> spans, const float* from, ArrayView<float> row) {
    if ((spans.size() != 1ul) || (spans[0].groupColumn != 0u) || (spans[0].length != row.size())) {
        std::fill(row.begin(), row.end(), 0.0f);
    }
    // A span of one column is assigned: a call to copy it costs more than the value, and a scattered part's spans are
    // mostly such.
    for (const ColumnSpan& span : spans) {
        const float* const source = from + span.blockColumn;
        if (span.length == 1u) {
            row[span.groupColumn] = *source;
        } else {
            std::copy(source, source + span.length, row.data() + span.groupColumn);
        }
    }
}

void fillIdentities(std::size_t joints, std::size_t columns, float* rowMajor) {
    for (std::size_t j = 0ul; j < joints; ++j) {
        float* record = rowMajor + j * 4ul * columns;
        for (std::size_t c = 0ul; c < columns; ++c) {
            if ((record[c] == 0.0f) && (record[columns + c] == 0.0f) && (record[2ul * columns + c] == 0.0f) &&
                (record[3ul * columns + c] == 0.0f)) {
                record[3ul * columns + c] = 1.0f;
            }
        }
    }
}

}  // namespace

JointGroupSource::JointGroupSource(MemoryResource* memRes) :
    kind{},
    group{},
    controls{memRes},
    joints{memRes},
    attributes{memRes},
    places{memRes} {
}

std::uint32_t JointGroupSource::rows() const {
    return static_cast<std::uint32_t>((kind == JointGroupKind::Quaternion) ? (4ul * joints.size()) : joints.size());
}

std::uint32_t* JointGroupSource::placePart(std::size_t block, std::size_t partRows, std::size_t partColumns) {
    places.assign(kPartHeader + partColumns + partRows, kNoBlockRow);
    places[0] = static_cast<std::uint32_t>(block);
    places[1] = static_cast<std::uint32_t>(partRows);
    places[2] = static_cast<std::uint32_t>(partColumns);
    return places.data() + kPartHeader;
}

void JointGroupSource::appendPlaces(const JointGroupSource& member, ConstArrayView<std::size_t> columns) {
    const std::size_t first = places.size();
    places.insert(places.end(), member.places.begin(), member.places.end());
    std::uint32_t* part = places.data() + first;
    const std::uint32_t* const end = places.data() + places.size();
    while (part != end) {
        const std::size_t partRows = part[1];
        const std::size_t partColumns = part[2];
        part += kPartHeader;
        for (std::size_t c = 0ul; c < partColumns; ++c) {
            part[c] = columnPlace(part[c] & kBlockColumnMask, columns[part[c] >> kGroupColumnShift]);
        }
        part += partColumns + partRows;
    }
}

// n2io lengths are 64-bit where size_t may not be: the casts are needed on one platform and useless on another.
N2IO_IGNORE_USELESS_CAST_PUSH

void JointGroupSource::readValues(const Fragment& fragment,
                                  n2io::UnitId unit,
                                  ArrayView<float> rowMajor,
                                  Vector<ColumnSpan>* spans) const {
    const std::size_t width = controls.size();
    const auto blocks = fragment.deltaBlocks(unit).blocks();
    float* row = rowMajor.data();
    const std::uint32_t* part = places.data();
    const std::uint32_t* const end = part + places.size();
    while (part != end) {
        const auto block = blocks[part[0]];
        // The matrix is fetched once a part, its handle alive past the last row read through it (a measured exception
        // to n2io's rule: a fetch a row costs a rig's create 0.12 percent).
        const auto blockDeltas = block.deltas();
        const float* const deltas = blockDeltas.data();
        const auto blockWidth = static_cast<std::size_t>(block.controlIds().length());
        const std::size_t partRows = part[1];
        columnSpansOf(part + kPartHeader, part[2], spans);
        const ConstArrayView<ColumnSpan> columns{spans->data(), spans->size()};
        const std::uint32_t* blockRows = part + kPartHeader + part[2];
        for (std::size_t r = 0ul; r < partRows; ++r, row += width) {
            if (blockRows[r] == kNoBlockRow) {
                std::fill(row, row + width, 0.0f);
            } else {
                readRow(columns, deltas + static_cast<std::size_t>(blockRows[r]) * blockWidth, ArrayView<float>{row, width});
            }
        }
        part = blockRows + partRows;
    }
    if (kind == JointGroupKind::Quaternion) {
        fillIdentities(joints.size(), width, rowMajor.data());
    }
}

void JointGroupSource::keyColumns(const Fragment& fragment, n2io::UnitId unit, ArrayView<std::uint32_t> keys) const {
    std::fill(keys.begin(), keys.end(), 0u);
    const auto blocks = fragment.deltaBlocks(unit).blocks();
    const std::uint32_t* part = places.data();
    const std::uint32_t* const end = part + places.size();
    for (std::uint32_t numbered = 1u; part != end; ++numbered) {
        const std::uint32_t* const columnPlaces = part + kPartHeader;
        const std::uint32_t* const blockRows = columnPlaces + part[2];
        const std::uint32_t* const nextPart = blockRows + part[1];
        const std::uint32_t* first = blockRows;
        while ((first != nextPart) && (*first == kNoBlockRow)) {
            ++first;
        }
        // A part of no block row keys its columns' presence alone.
        if (first == nextPart) {
            for (std::size_t c = 0ul; c < part[2]; ++c) {
                std::uint32_t& key = keys[columnPlaces[c] >> kGroupColumnShift];
                key = (key << 5u) - key + numbered;
            }
            part = nextPart;
            continue;
        }
        const auto block = blocks[part[0]];
        const auto blockDeltas = block.deltas();
        const float* const firstRow =
            blockDeltas.data() + static_cast<std::size_t>(*first) * static_cast<std::size_t>(block.controlIds().length());
        for (std::size_t c = 0ul; c < part[2]; ++c) {
            std::uint32_t bits = 0u;
            std::memcpy(&bits, firstRow + (columnPlaces[c] & kBlockColumnMask), sizeof(bits));
            std::uint32_t& key = keys[columnPlaces[c] >> kGroupColumnShift];
            key = (key << 5u) - key + (bits ^ numbered);
        }
        part = nextPart;
    }
}

void JointGroupSource::confirmPairs(const Fragment& fragment, n2io::UnitId unit, ColumnPairs* pairs) const {
    const auto numColumns = static_cast<std::uint32_t>(controls.size());
    std::uint32_t* const blockColumns = pairs->blockColumns.data();
    std::fill_n(blockColumns, numColumns, kNoBlockColumn);
    std::uint32_t refuted = 0u;
    const auto blocks = fragment.deltaBlocks(unit).blocks();
    const std::uint32_t* part = places.data();
    const std::uint32_t* const end = part + places.size();
    while ((part != end) && (refuted != pairs->numMergedPairs)) {
        const std::uint32_t* const columnPlaces = part + kPartHeader;
        const std::uint32_t* const blockRows = columnPlaces + part[2];
        const auto block = blocks[part[0]];
        const auto blockDeltas = block.deltas();
        const float* const deltas = blockDeltas.data();
        const auto blockWidth = static_cast<std::size_t>(block.controlIds().length());
        for (std::size_t c = 0ul; c < part[2]; ++c) {
            blockColumns[columnPlaces[c] >> kGroupColumnShift] = columnPlaces[c] & kBlockColumnMask;
        }
        const std::uint16_t* const firsts = pairs->order.data() + (numColumns - 2u * pairs->numMergedPairs);
        for (std::uint32_t k = 0u; k < pairs->numMergedPairs; ++k) {
            const std::uint16_t first = firsts[k];
            const std::uint16_t second = pairs->partners[first];
            if (second == kNoPartner) {
                continue;
            }
            const std::uint32_t a = blockColumns[first];
            const std::uint32_t b = blockColumns[second];
            if ((a == kNoBlockColumn) && (b == kNoBlockColumn)) {
                continue;
            }
            // A column the part lacks reads zero in its rows, as readValues fills it.
            for (std::size_t r = 0ul; r < part[1]; ++r) {
                if (blockRows[r] == kNoBlockRow) {
                    continue;
                }
                const float* const from = deltas + static_cast<std::size_t>(blockRows[r]) * blockWidth;
                const float va = (a == kNoBlockColumn) ? 0.0f : from[a];
                const float vb = (b == kNoBlockColumn) ? 0.0f : from[b];
                if (std::memcmp(&va, &vb, sizeof(float)) != 0) {
                    pairs->partners[first] = kNoPartner;
                    pairs->partners[second] = kNoPartner;
                    ++refuted;
                    break;
                }
            }
        }
        for (std::size_t c = 0ul; c < part[2]; ++c) {
            blockColumns[columnPlaces[c] >> kGroupColumnShift] = kNoBlockColumn;
        }
        part = blockRows + part[1];
    }
    if (refuted != 0u) {
        pairs->numMergedPairs -= refuted;
        pairs->layOrder(numColumns);
    }
}

std::uint32_t JointGroupSource::pairColumns(const Fragment& fragment, n2io::UnitId unit, ColumnPairs* pairs) const {
    const std::uint32_t numRows = rows();
    const auto columns = static_cast<std::uint32_t>(controls.size());
    const auto pay = [numRows, columns](std::uint32_t numPairs) {
        return (numPairs != 0u) && mergePays(numRows, columns, numPairs, kNarrowestLinearHeight);
    };
    if ((kind != JointGroupKind::Linear) || !pay(std::min(columns / 2u, kMaxMergedPairs))) {
        return 0u;
    }
    keyColumns(fragment, unit, ArrayView<std::uint32_t>{pairs->keys.data(), columns});
    pairs->form(columns);
    if (!pay(pairs->numMergedPairs)) {
        return 0u;
    }
    confirmPairs(fragment, unit, pairs);
    return pay(pairs->numMergedPairs) ? pairs->numMergedPairs : 0u;
}

void JointGroupSource::layColumns(ConstArrayView<std::uint16_t> order,
                                  Vector<PersistentId>* readList,
                                  ArrayView<std::uint16_t> positions) {
    readList->assign(controls.begin(), controls.end());
    for (std::size_t k = 0ul; k < order.size(); ++k) {
        controls[k] = (*readList)[order[k]];
        positions[order[k]] = static_cast<std::uint16_t>(k);
    }
    std::uint32_t* part = places.data();
    std::uint32_t* const end = part + places.size();
    while (part != end) {
        std::uint32_t* const columnPlaces = part + kPartHeader;
        for (std::size_t c = 0ul; c < part[2]; ++c) {
            columnPlaces[c] = columnPlace(columnPlaces[c] & kBlockColumnMask, positions[columnPlaces[c] >> kGroupColumnShift]);
        }
        part = columnPlaces + part[2] + part[1];
    }
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace rl5
