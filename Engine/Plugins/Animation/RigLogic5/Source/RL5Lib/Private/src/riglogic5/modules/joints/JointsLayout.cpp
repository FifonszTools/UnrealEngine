// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsLayout.h"

#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/modules/joints/linear/Layout.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/PaddedBlockView.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace rl5 {

namespace {

// A BlockWriters writer over row-major values of type T.
template<typename T>
using Writer = void (*)(ConstArrayView<T> rowMajor, Extent dimensions, std::uint32_t blockHeight, void* dest);

// The cooked values of `record` as floats: the unit's own, or its halves widened into `widened`, the group's laid
// length, in one pass over the contiguous halves (`widened` unread where the unit holds floats).
const float* valuesOf(const CookedValues& cooked, const format::CompiledJointGroup& record, ArrayView<float> widened) {
    if (cooked.halves == nullptr) {
        return cooked.floats + record.valuesOffset;
    }
    const std::uint16_t* halves = cooked.halves + record.valuesOffset;
    for (std::size_t i = 0ul; i < widened.size(); ++i) {
        widened[i] = halfToFloat(halves[i]);
    }
    return widened.data();
}

// The cooked halves of `record`, read in place.
const std::uint16_t* valuesOf(const CookedValues& cooked,
                              const format::CompiledJointGroup& record,
                              ArrayView<std::uint16_t> /*unused*/) {
    return cooked.halves + record.valuesOffset;
}

Writer<float> writerOf(const BlockWriters& writers, const float* /*rowMajor*/) {
    return writers.floats;
}

Writer<std::uint16_t> writerOf(const BlockWriters& writers, const std::uint16_t* /*rowMajor*/) {
    return writers.halves;
}

// The order `record` is laid in under `quaternion`: its walked columns at its block height, as its type's writer pads
// and strides them.
linear::BlockShape laidShapeOf(const format::CompiledJointGroup& record, const quaternion::Kernels& quaternion) {
    return linear::BlockShape{Extent{record.rows, numWalkedColumnsOf(record)},
                              record.blockHeight,
                              padToOf(record.type, quaternion),
                              (record.type == JointGroupKind::Linear) ? 1u : quaternion::kQuaternionStride};
}

// `rowMajor`'s rows of `from.cols` columns made `to` columns wide in place: where wider, each pair's second column
// doubled from its first, the read list laying the pairs' firsts ahead of their seconds at its end; where narrower,
// the seconds dropped.
template<typename T>
void reshapeColumns(T* rowMajor, Extent from, std::uint32_t to) {
    if (to > from.cols) {
        const std::uint32_t numPairs = to - from.cols;
        for (std::uint32_t r = from.rows; r-- > 0u;) {
            T* row = rowMajor + static_cast<std::size_t>(r) * to;
            std::memmove(row, rowMajor + static_cast<std::size_t>(r) * from.cols, from.cols * sizeof(T));
            std::copy_n(row + from.cols - numPairs, numPairs, row + from.cols);
        }
        return;
    }
    for (std::uint32_t r = 1u; (to < from.cols) && (r < from.rows); ++r) {
        std::memmove(rowMajor + static_cast<std::size_t>(r) * to,
                     rowMajor + static_cast<std::size_t>(r) * from.cols,
                     to * sizeof(T));
    }
}

// layAgain over row-major values of type T into `values`, the rig's storage of type TStored.
template<typename T, typename TStored>
void layAgainAs(const CookedValues& cooked, const RunningLayout& running, TStored* values) {
    const quaternion::Kernels& quaternion = running.kernels.quaternion;
    std::size_t largestGroup = 0ul;
    std::size_t largestLaid = 0ul;
    for (const format::CompiledJointGroup& record : cooked.groups) {
        largestGroup = std::max(largestGroup, std::size_t{record.rows} * record.columns);
        largestLaid = std::max(largestLaid, laidLengthOf(record, quaternion));
    }
    // Each written whole before it is read: the read covers every row-major value, the widening every laid one.
    DefaultInitVector<T> rowMajor{running.memRes};
    rowMajor.resize(largestGroup);
    DefaultInitVector<T> widened{running.memRes};
    widened.resize((std::is_same<T, float>::value && (cooked.halves != nullptr)) ? largestLaid : 0ul);
    for (std::size_t g = 0ul; g < running.laid.size(); ++g) {
        const format::CompiledJointGroup& laid = running.laid[g];
        const std::uint32_t walked = numWalkedColumnsOf(laid);
        const format::CompiledJointGroup& record = cooked.groups[g];
        const linear::BlockShape shape = laidShapeOf(record, quaternion);
        const std::size_t widenedLength = widened.empty() ? 0ul : laidLengthOf(record, quaternion);
        const T* const cookedValues = valuesOf(cooked, record, ArrayView<T>{widened.data(), widenedLength});
        const linear::RowMajorView<T> read{rowMajor.data(), shape.dimensions.cols};
        if (record.type == JointGroupKind::Linear) {
            linear::rowMajorOf(cookedValues, shape, read);
        } else {
            linear::readBlockOrder(cookedValues, shape, read);
        }
        reshapeColumns(rowMajor.data(), Extent{laid.rows, numWalkedColumnsOf(record)}, walked);
        const BlockWriters& writers = (laid.type == JointGroupKind::Linear) ? *running.kernels.linear.layOut : *quaternion.layOut;
        writerOf(writers, rowMajor.data())(ConstArrayView<T>{rowMajor.data(), std::size_t{laid.rows} * walked},
                                           Extent{laid.rows, walked},
                                           laid.blockHeight,
                                           values + laid.valuesOffset);
    }
}

}  // namespace

std::uint32_t laidHeightOf(const format::CompiledJointGroup& record, const JointKernels& kernels) {
    return (record.type == JointGroupKind::Linear) ? linear::blockHeightOf(record.rows, kernels.linear.blockHeights)
                                                   : kernels.quaternion.blockHeight;
}

std::size_t placeGroups(ArrayView<format::CompiledJointGroup> laid, const JointKernels& kernels) {
    constexpr std::size_t kSizeCeiling = std::numeric_limits<JointTypes::SizeType>::max();
    std::size_t valuesLength = 0ul;
    for (format::CompiledJointGroup& stored : laid) {
        const std::uint32_t blockHeight = laidHeightOf(stored, kernels);
        const std::uint32_t halfHeight = halfHeightOf(stored.type, blockHeight, kernels.quaternion);
        // The end of the walk's last full block, a record's width.
        if (PaddedBlockView<std::uint32_t>{stored.rows, paddedRowsOf(stored.rows, halfHeight), blockHeight, halfHeight}
                .sizePaddedToLastFullBlock > kSizeCeiling) {
            return 0ul;
        }
        stored.blockHeight = static_cast<JointTypes::SizeType>(blockHeight);
        // A group's block starts aligned to its walk's half block, so every aligned kernel load within it stays aligned.
        valuesLength = roundUp(valuesLength, static_cast<std::size_t>(halfHeight));
        stored.valuesOffset = static_cast<JointTypes::OffsetType>(valuesLength);
        valuesLength += laidLengthOf(stored, kernels.quaternion);
    }
    valuesLength += linear::slackOf(kernels.linear.blockHeights);
    return (valuesLength > std::numeric_limits<std::uint32_t>::max()) ? 0ul : valuesLength;
}

bool laidAsRun(ConstArrayView<format::CompiledJointGroup> laid, const JointKernels& kernels) {
    return std::all_of(laid.begin(), laid.end(), [&kernels](const format::CompiledJointGroup& record) {
        return record.blockHeight == laidHeightOf(record, kernels);
    });
}

void layAgain(const CookedValues& cooked, const RunningLayout& running, FloatArray* values) {
    if (running.valueType != FloatingPointType::HalfFloat) {
        layAgainAs<float>(cooked, running, values->data<float>());
    } else if (cooked.halves != nullptr) {
        layAgainAs<std::uint16_t>(cooked, running, values->data<std::uint16_t>());
    } else {
        layAgainAs<float>(cooked, running, values->data<std::uint16_t>());
    }
}

}  // namespace rl5
