// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/quaternion/OneLaneKernel.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/system/simd/StoredWeights.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace quaternion {

/*
 * The lanes across the vector: one joint's blend per vector, its delta quaternion per column the broadcast and
 * the column's weights of TFLane::size() lanes one aligned load from the Control store, through the same
 * fastlerp, normalisation and left-multiplication as the one-lane kernel, element for element in the same order,
 * so the two agree to the bit under one floating point model. The one-lane kernel fills its vector with the
 * block's joints, padding to four or eight; this form fills it with lanes, so a group of one joint and three
 * columns costs three vector iterations for eight lanes where the one-lane kernel costs three per lane on a
 * quarter-full vector (riglogic5-0f1: 3.4-3.5x on a body rig's 72 Quaternion groups at 8 to 64 lanes in the kernel
 * harness, pinned; the two-joint form 7-13 percent behind this one, two lanes per pass over the joints 1.4x only).
 *
 * A group of 3 joints x 2 columns over 8 lanes, its values in the block layout of OneLaneKernel.h (one half
 * block, 12 rows padded to 16):
 *
 *   values  col 0: x0 x1 x2 0 | y0 y1 y2 0 | z0 z1 z2 0 | w0 w1 w2 0       (x y z w)_j the delta of joint j
 *           col 1: the same for column 1's deltas
 *   joint j, column c: q = broadcast(x_j, y_j, z_j, w_j) of column c, weight = controls[slot_c][lanes 0..7]
 *     acc_j = normalize(fastlerp(identity, q, weight)) * acc_j                acc starts at (0 0 0 1)
 *   quad j: acc_j.x -> transforms[rowSlots[4 j + 0]][lanes 0..7], then y, z, w, through the adapter: a
 *   quaternion rig stores or left-multiplies the four, an Euler rig converts them and stores or adds three.
 */
template<class TWeights, typename TFLane, class TAdapter, bool Exclusive, bool Masked>
FORCE_INLINE void blendJoints(const GroupView& group,
                              const std::uint16_t* columnSlots,
                              const std::uint16_t* rowSlots,
                              const JointConversion& conversion,
                              const float* controls,
                              float* transforms,
                              const float* mask,
                              const StoreForm* forms,
                              Lane stride,
                              Lane laneOffset) {
    const auto* values = static_cast<const typename TWeights::value_type*>(group.values);
    const std::uint32_t cols = group.region.columns.size;
    const std::uint32_t rows = group.region.rows.size;
    const std::uint32_t fullBlockRows = group.blockHeight;
    const std::uint32_t paddedToFullBlocks = group.region.rows.sizePaddedToLastFullBlock;
    const TFLane lanes = Masked ? TFLane::fromAlignedSource(mask + laneOffset) : TFLane{};
    // MSVC 14.0 counts `forms` unreferenced in the unmasked instantiation, where the test folds away.
    RL5_UNUSED(forms);
    const bool participating = Masked && (forms[laneOffset] == StoreForm::Masked);
    const TFLane toUnit{conversion.toUnit};
    for (std::uint32_t row = 0u; row < rows;) {
        const std::uint32_t blockRows = (row < paddedToFullBlocks) ? fullBlockRows : fullBlockRows / 2u;
        const std::uint32_t quarter = blockRows / 4u;
        const std::uint32_t joints = ((rows - row) < blockRows) ? (rows - row) / 4u : quarter;
        for (std::uint32_t j = 0u; j < joints; ++j, rowSlots += 4) {
            TFLane ax{0.0f};
            TFLane ay{0.0f};
            TFLane az{0.0f};
            TFLane aw{1.0f};
            const typename TWeights::value_type* column = values + j;
            for (std::uint32_t col = 0u; col < cols; ++col, column += blockRows) {
                const TFLane weight = TFLane::fromAlignedSource(controls + address(columnSlots[col], laneOffset, stride));
                TFLane qx{TWeights::at(column)};
                TFLane qy{TWeights::at(column + quarter)};
                TFLane qz{TWeights::at(column + 2u * quarter)};
                TFLane qw{TWeights::at(column + 3u * quarter)};
                fastlerpWithIdentity(qx, qy, qz, qw, weight);
                normalize(qx, qy, qz, qw);
                const TFLane x = (qw * ax) + (qx * aw) + (qy * az) - (qz * ay);
                const TFLane y = (qw * ay) - (qx * az) + (qy * aw) + (qz * ax);
                const TFLane z = (qw * az) + (qx * ay) - (qy * ax) + (qz * aw);
                const TFLane w = (qw * aw) - (qx * ax) - (qy * ay) - (qz * az);
                ax = x;
                ay = y;
                az = z;
                aw = w;
            }
            if (participating) {
                TAdapter::template lanes<TFLane, Exclusive, true, true>(tdm::quat<TFLane>{ax, ay, az, aw},
                                                                        rowSlots,
                                                                        transforms,
                                                                        stride,
                                                                        laneOffset,
                                                                        lanes,
                                                                        conversion.rotationSigns,
                                                                        toUnit);
            } else {
                TAdapter::template lanes<TFLane, Exclusive, Masked, false>(tdm::quat<TFLane>{ax, ay, az, aw},
                                                                           rowSlots,
                                                                           transforms,
                                                                           stride,
                                                                           laneOffset,
                                                                           lanes,
                                                                           conversion.rotationSigns,
                                                                           toUnit);
            }
        }
        values += static_cast<std::size_t>(blockRows) * cols;
        row += blockRows;
    }
}

template<class TWeights, typename TFLane, class TAdapter, bool Exclusive, bool Masked>
void blendVectors(const GroupView& group,
                  const std::uint16_t* columnSlots,
                  const std::uint16_t* rowSlots,
                  const JointConversion& conversion,
                  const float* controls,
                  float* transforms,
                  Lane stride,
                  const TiledLanes& lanes,
                  Lane vectorWidth,
                  Lane narrowWidth) {
    for (const Lane base : lanes.vectorOffsets) {
        for (Lane offset = base; offset < base + vectorWidth; offset += static_cast<Lane>(TFLane::size())) {
            blendJoints<TWeights, TFLane, TAdapter, Exclusive, Masked>(group,
                                                                       columnSlots,
                                                                       rowSlots,
                                                                       conversion,
                                                                       controls,
                                                                       transforms,
                                                                       lanes.mask,
                                                                       lanes.forms,
                                                                       stride,
                                                                       offset);
        }
    }
    if (lanes.narrowOffset != kNoLane) {
        const Lane end = lanes.narrowOffset + narrowWidth;
        for (Lane offset = lanes.narrowOffset; offset < end; offset += static_cast<Lane>(TFLane::size())) {
            blendJoints<TWeights, TFLane, TAdapter, Exclusive, Masked>(group,
                                                                       columnSlots,
                                                                       rowSlots,
                                                                       conversion,
                                                                       controls,
                                                                       transforms,
                                                                       lanes.mask,
                                                                       lanes.forms,
                                                                       stride,
                                                                       offset);
        }
    }
}

// The group over the tiled vectors (`lanes`), TFLane::size() lanes at a time, each vector's rows stored by its store
// form. TFLane is the set's 256-bit vector where that is native, its 128-bit one otherwise, never the 512-bit one:
// AVX-512's reciprocal square root is another approximation than AVX's, and the one-lane kernel blends over the
// 256-bit vector.
template<class TWeights, class TAdapter, typename TFTile, typename TFNarrow, typename TFLane>
void evaluateLanes(const GroupView& group,
                   const std::uint16_t* columnSlots,
                   const std::uint16_t* rowSlots,
                   const JointConversion& conversion,
                   const float* controls,
                   float* transforms,
                   Lane stride,
                   const TiledLanes& lanes,
                   bool exclusive) {
    // The tile and the narrow vector are whole multiples of the lane vector (InstructionSets.h: the narrow vector is the
    // 256-bit one under a 512-bit tile and the tile itself otherwise), so the TFLane steps below never leave them.
    static_assert((TFTile::size() % TFLane::size() == 0ul) && (TFNarrow::size() % TFLane::size() == 0ul),
                  "the lane vector must divide the tile and the narrow vector");
    constexpr Lane width = static_cast<Lane>(TFTile::size());
    constexpr Lane narrow = static_cast<Lane>(TFNarrow::size());
    if (exclusive) {
        if (lanes.whole) {
            blendVectors<TWeights, TFLane, TAdapter, true, false>(group,
                                                                  columnSlots,
                                                                  rowSlots,
                                                                  conversion,
                                                                  controls,
                                                                  transforms,
                                                                  stride,
                                                                  lanes,
                                                                  width,
                                                                  narrow);
        } else {
            blendVectors<TWeights, TFLane, TAdapter, true, true>(group,
                                                                 columnSlots,
                                                                 rowSlots,
                                                                 conversion,
                                                                 controls,
                                                                 transforms,
                                                                 stride,
                                                                 lanes,
                                                                 width,
                                                                 narrow);
        }
    } else if (lanes.whole) {
        blendVectors<TWeights, TFLane, TAdapter, false, false>(group,
                                                               columnSlots,
                                                               rowSlots,
                                                               conversion,
                                                               controls,
                                                               transforms,
                                                               stride,
                                                               lanes,
                                                               width,
                                                               narrow);
    } else {
        blendVectors<TWeights, TFLane, TAdapter, false, true>(group,
                                                              columnSlots,
                                                              rowSlots,
                                                              conversion,
                                                              controls,
                                                              transforms,
                                                              stride,
                                                              lanes,
                                                              width,
                                                              narrow);
    }
}

}  // namespace quaternion

}  // namespace rl5
