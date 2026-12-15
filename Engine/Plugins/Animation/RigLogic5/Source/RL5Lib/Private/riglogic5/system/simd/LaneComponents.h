// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <type_traits>

namespace rl5 {

template<typename TF>
using OneLane = std::integral_constant<bool, TF::size() == 1ul>;

// One component of the `numLanes` lanes' slots, the elements past `numLanes` `spare`, the row filled with `spare` before the
// lanes' loads (gcc 7 cannot see a tail loop from `numLanes` completing the fill). One lane reads its slot as the lane
// itself: staged through a row, each component costs the SSE one-lane lane a store-forwarded load, and the one-lane
// quaternion-output Twist step read 14.4 (Precise) and 15.6 (Fast) percent slower than over the scalar lane, 17.9
// percent faster read as the lane (Zen 4, a body rig, five idle-gated rounds).
template<typename TF>
FORCE_INLINE TF gatherComponent(const float* values,
                                Slot slot,
                                const Lane* lanes,
                                std::size_t numLanes,
                                Lane stride,
                                float spare,
                                std::false_type /*oneLane*/) {
    alignas(TF::alignment()) float row[TF::size()];
    TF{spare}.alignedStore(row);
    for (std::size_t l = 0ul; l < numLanes; ++l) {
        row[l] = values[address(slot, lanes[l], stride)];
    }
    return TF::fromAlignedSource(row);
}

template<typename TF>
FORCE_INLINE TF gatherComponent(const float* values,
                                Slot slot,
                                const Lane* lanes,
                                std::size_t /*unused*/,
                                Lane stride,
                                float /*unused*/,
                                std::true_type /*oneLane*/) {
    return TF{values[address(slot, lanes[0], stride)]};
}

// `value`'s first `numLanes` elements onto the lanes' slot, scattered or accumulated. One body for both forms: on the one-lane
// lane the one-float row and its store fold into the slot's own store (dumpbin, MSVC; gcc and clang unmeasured), where
// the gather's reload above did not.
template<typename TF>
FORCE_INLINE void
scatterComponent(float* values, Slot slot, const Lane* lanes, std::size_t numLanes, Lane stride, const TF& value) {
    alignas(TF::alignment()) float row[TF::size()];
    value.alignedStore(row);
    for (std::size_t l = 0ul; l < numLanes; ++l) {
        values[address(slot, lanes[l], stride)] = row[l];
    }
}

template<typename TF>
FORCE_INLINE void
accumulateComponent(float* values, Slot slot, const Lane* lanes, std::size_t numLanes, Lane stride, const TF& value) {
    alignas(TF::alignment()) float row[TF::size()];
    value.alignedStore(row);
    for (std::size_t l = 0ul; l < numLanes; ++l) {
        values[address(slot, lanes[l], stride)] += row[l];
    }
}

}  // namespace rl5
