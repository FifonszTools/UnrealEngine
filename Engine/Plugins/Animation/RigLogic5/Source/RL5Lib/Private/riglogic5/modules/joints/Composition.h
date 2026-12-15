// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"

#include <tdm/Quat.h>

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace joints {

// A block's quaternions, element i's four components at at[i][0], at[i][stride], at[i][2 stride] and at[i][3 stride],
// laid into the product's vectors: over a 4-lane vector each vector built from its four elements in registers, else
// gathered through memory into the block's vectors.
template<typename TVec>
FORCE_INLINE tdm::quat<TVec> gatheredQuads(const float* const* at, Lane stride, std::true_type /*fourLanes*/) {
    const std::size_t y = stride;
    const std::size_t z = 2ul * stride;
    const std::size_t w = 3ul * stride;
    return tdm::quat<TVec>{TVec{at[0][0], at[1][0], at[2][0], at[3][0]},
                           TVec{at[0][y], at[1][y], at[2][y], at[3][y]},
                           TVec{at[0][z], at[1][z], at[2][z], at[3][z]},
                           TVec{at[0][w], at[1][w], at[2][w], at[3][w]}};
}

template<typename TVec>
FORCE_INLINE tdm::quat<TVec> gatheredQuads(const float* const* at, Lane stride, std::false_type /*fourLanes*/) {
    constexpr std::size_t width = TVec::size();
    alignas(TVec::alignment()) float block[4][width];
    for (std::size_t i = 0ul; i < width; ++i) {
        for (std::size_t c = 0ul; c < 4ul; ++c) {
            block[c][i] = at[i][c * stride];
        }
    }
    return tdm::quat<TVec>{TVec::fromAlignedSource(block[0]),
                           TVec::fromAlignedSource(block[1]),
                           TVec::fromAlignedSource(block[2]),
                           TVec::fromAlignedSource(block[3])};
}

// A block's written quaternions, each quad's four floats contiguous at its scratch: over a 4-lane vector each quad loaded
// whole and the four transposed into the product's vectors, else gathered.
template<typename TVec>
FORCE_INLINE tdm::quat<TVec> writtenQuads(const float* const* at, std::true_type /*fourLanes*/) {
    TVec x = TVec::fromUnalignedSource(at[0]);
    TVec y = TVec::fromUnalignedSource(at[1]);
    TVec z = TVec::fromUnalignedSource(at[2]);
    TVec w = TVec::fromUnalignedSource(at[3]);
    transpose(x, y, z, w);
    return tdm::quat<TVec>{x, y, z, w};
}

template<typename TVec>
FORCE_INLINE tdm::quat<TVec> writtenQuads(const float* const* at, std::false_type /*fourLanes*/) {
    return gatheredQuads<TVec>(at, 1u, std::false_type{});
}

// One lane's group outputs composed onto their Transform slots, which the core cleared to neutral and an earlier
// co-writer may have written since: the `numAdds` added attributes (addedRowOf) add their deltas, the `numQuads`
// converted rotations (quadOf, the four floats at the quad's scratch) left-multiply the slot's quaternion, as RigLogic 4's ML
// adapter composes. The quads go TVec::size() at a time through tdm over the kernel's lane vector, so every multiplication and
// addition runs inside the kernel TU's model region and TVec carries the arm's FP-model tag into the symbol; the quads past the
// last full block multiply one by one through tdm over TLane, the vector's one-lane form of the same tag (a padded block costs
// its gathers and its width). Every stride runs the one block loop: one copy of the product, which a fast floating-point
// model could contract or reorder differently in a second, so a one-lane instance stores the bits of a gathered lane.
//
//   five quads over a 4-lane vector, slot quaternions s_i, the lane's written quads w_i:
//     written  x: [w0.x w1.x w2.x w3.x]      current  x: [s0.x s1.x s2.x s3.x]
//              y: [w0.y w1.y w2.y w3.y]               y: [s0.y s1.y s2.y s3.y]
//              z: [w0.z w1.z w2.z w3.z]               z: [s0.z s1.z s2.z s3.z]
//              w: [w0.w w1.w w2.w w3.w]               w: [s0.w s1.w s2.w s3.w]
//     composed = written * current goes back to s_0..s_3; w4 * s_4 runs over the one-lane form.
template<JointGroupKind Kind, typename TVec, typename TLane>
void composeLane(float* transforms,
                 const float* outputs,
                 const Slot* rowSlots,
                 const GroupView& view,
                 std::uint32_t numAdds,
                 std::uint32_t numQuads,
                 Lane lane,
                 Lane stride) {
    for (std::uint32_t i = 0u; i < numAdds; ++i) {
        const std::uint32_t row = addedRowOf<Kind>(i);
        transforms[address(rowSlots[row], lane, stride)] += outputs[row];
    }
    constexpr std::size_t width = TVec::size();
    using FourLanes = std::integral_constant<bool, (width == 4ul)>;
    const std::size_t blocked = numQuads - (numQuads % width);
    for (std::size_t first = 0ul; first < blocked; first += width) {
        const float* written[width];
        float* current[width];
        for (std::size_t i = 0ul; i < width; ++i) {
            const ScratchSlot quad = quadOf<Kind>(rowSlots, view, static_cast<std::uint32_t>(first + i));
            written[i] = outputs + quad.scratch;
            current[i] = transforms + address(quad.slot, lane, stride);
        }
        const tdm::quat<TVec> composed =
            writtenQuads<TVec>(written, FourLanes{}) * gatheredQuads<TVec>(current, stride, FourLanes{});
        alignas(TVec::alignment()) float result[4][width];
        composed.x.alignedStore(result[0]);
        composed.y.alignedStore(result[1]);
        composed.z.alignedStore(result[2]);
        composed.w.alignedStore(result[3]);
        for (std::size_t i = 0ul; i < width; ++i) {
            for (std::size_t c = 0ul; c < 4ul; ++c) {
                current[i][c * stride] = result[c][i];
            }
        }
    }
    for (std::size_t i = blocked; i < numQuads; ++i) {
        const ScratchSlot quad = quadOf<Kind>(rowSlots, view, static_cast<std::uint32_t>(i));
        const float* w = outputs + quad.scratch;
        float* x = transforms + address(quad.slot, lane, stride);
        const tdm::quat<TLane> composed =
            tdm::quat<TLane>{TLane{w[0]}, TLane{w[1]}, TLane{w[2]}, TLane{w[3]}} *
            tdm::quat<TLane>{TLane{x[0]}, TLane{x[stride]}, TLane{x[2ul * stride]}, TLane{x[3ul * stride]}};
        composed.x.alignedStore(x);
        composed.y.alignedStore(x + stride);
        composed.z.alignedStore(x + 2ul * stride);
        composed.w.alignedStore(x + 3ul * stride);
    }
}

}  // namespace joints

}  // namespace rl5
