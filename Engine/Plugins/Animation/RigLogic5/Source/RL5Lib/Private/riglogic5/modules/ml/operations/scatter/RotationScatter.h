// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/EulerConvention.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Ang.h>
#include <tdm/BasisMap.h>
#include <tdm/Computations.h>
#include <tdm/Mat.h>
#include <tdm/Quat.h>
#include <tdm/Transforms.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace ml {

// The sequence's conversions over the lane vector, out of line: one body per (vector, sequence), shared by every form
// of the scatter that calls it direct.
template<typename TFVec, tdm::rot_seq Order>
RL5_NOINLINE tdm::rad3<TFVec> eulerOf(const tdm::quat<TFVec>& q, const tdm::rot_sign& signs) {
    return q.template euler<Order>(signs);
}

template<typename TFVec, tdm::rot_seq Order>
RL5_NOINLINE tdm::quat<TFVec> quaternionOf(const tdm::rad3<TFVec>& euler, const tdm::rot_sign& signs) {
    return tdm::quat<TFVec>::template from_euler<Order>(euler, signs);
}

// tdm::convert_rotation's conjugation with the destination's extraction of the rig's sequence direct: the model's
// sequence is the record's, so its matrix dispatches on it per block.
template<typename TFVec, tdm::rot_seq Order>
RL5_NOINLINE tdm::rad3<TFVec> reexpressed(const tdm::rad3<TFVec>& euler,
                                          const MLTransformScatter& scatter,
                                          const tdm::rot_sign& signs) {
    tdm::mat3<TFVec> changeOfBasis;
    for (tdm::dim_t row = 0u; row < 3u; ++row) {
        for (tdm::dim_t column = 0u; column < 3u; ++column) {
            changeOfBasis(row, column) = TFVec{scatter.changeOfBasis[row][column]};
        }
    }
    const tdm::mat3<TFVec> model = tdm::euler2mat(euler, sequenceOf(scatter), signsOf(scatter));
    return tdm::mat2euler<Order>(tdm::transpose(changeOfBasis) * model * changeOfBasis, signs);
}

/*
 * Rotation records written TFVec::size() at a time from the components of a block (the one-lane path's MLRotationBlock,
 * TFVec::size() groups of it, or the lane form's RotationBlock over its own vector): quaternion records (the all-zero
 * record, no rotation authored, contributing nothing) remapped into the rig's axes under a converted convention and each
 * normalised, Euler records (the first three rows, the model's angles in the operation's measure) remapped or re-expressed
 * under a converted convention; each then converted in one vector pass through tdm's conversions of the rig's sequence
 * Order over the lane vector and composed onto its joint's rotation slots: Euler angles in the rig's measure added, quaternions
 * left-multiplied. `target(i)` is element i's first rotation slot with the attributes `stride` apart, `accepts(i)` whether the
 * element is written at all; distinct targets make the gathered compositions commute with the stores, and a target two
 * elements name is one in-range slot loaded and stored twice: the later store's value stands, never an access outside. The
 * measure scales are one vector multiply each, by one under radians. Every element's result is its own (the vector math is
 * elementwise), so a group lands the same bits whatever block it rides in.
 */
template<typename TFVec, tdm::rot_seq Order>
struct RotationBlock {
    static constexpr std::size_t width = TFVec::size();

    alignas(TFVec::alignment()) float x[width];
    alignas(TFVec::alignment()) float y[width];
    alignas(TFVec::alignment()) float z[width];
    alignas(TFVec::alignment()) float w[width];

    RotationBlock() {
        for (std::size_t i = 0ul; i < width; ++i) {
            x[i] = 0.0f;
            y[i] = 0.0f;
            z[i] = 0.0f;
            w[i] = 1.0f;
        }
    }

    template<typename TBlock>
    static tdm::quat<TFVec> quaternions(const TBlock& block) {
        return {TFVec::fromAlignedSource(block.x),
                TFVec::fromAlignedSource(block.y),
                TFVec::fromAlignedSource(block.z),
                TFVec::fromAlignedSource(block.w)};
    }

    // The Euler records' angles as radians in the rig's convention: the model's remapped or re-expressed where the
    // conventions differ.
    template<typename TBlock>
    static tdm::rad3<TFVec> eulerAngles(const TBlock& block,
                                        const MLTransformScatter& scatter,
                                        const EulerConvention& convention) {
        const TFVec toRadians{scatter.degrees ? static_cast<float>(tdm::pi() / 180.0) : 1.0f};
        tdm::rad3<TFVec> euler{tdm::rad<TFVec>{toRadians * TFVec::fromAlignedSource(block.x)},
                               tdm::rad<TFVec>{toRadians * TFVec::fromAlignedSource(block.y)},
                               tdm::rad<TFVec>{toRadians * TFVec::fromAlignedSource(block.z)}};
        if (scatter.convert) {
            if (scatter.remap) {
                euler = tdm::remap_rotation(euler, basisMapOf(scatter));
            } else {
                euler = reexpressed<TFVec, Order>(euler, scatter, convention.signs);
            }
        }
        return euler;
    }

    // Each quaternion left-multiplied onto its target's rotation, the order RigLogic 4's quaternion writers compose
    // in.
    template<typename TTarget, typename TAccepts>
    static void composeAll(const tdm::quat<TFVec>& q, Lane stride, TTarget target, TAccepts accepts) {
        RotationBlock current;
        for (std::size_t i = 0ul; i < width; ++i) {
            if (!accepts(i)) {
                continue;
            }
            const float* slots = target(i);
            current.x[i] = slots[0];
            current.y[i] = slots[stride];
            current.z[i] = slots[2ul * stride];
            current.w[i] = slots[3ul * stride];
        }
        const tdm::quat<TFVec> composed = q * quaternions(current);
        alignas(TFVec::alignment()) float result[4][width];
        composed.x.alignedStore(result[0]);
        composed.y.alignedStore(result[1]);
        composed.z.alignedStore(result[2]);
        composed.w.alignedStore(result[3]);
        for (std::size_t i = 0ul; i < width; ++i) {
            if (!accepts(i)) {
                continue;
            }
            float* slots = target(i);
            slots[0] = result[0][i];
            slots[stride] = result[1][i];
            slots[2ul * stride] = result[2][i];
            slots[3ul * stride] = result[3][i];
        }
    }

    // composeAll where a target's four components are contiguous (stride 1, a one-lane flush): the block's quaternions
    // left-multiplied four at a time over THalf, a 4-lane vector of TFVec's model, each target's current quaternion
    // loaded whole and the four transposed into the product's vectors and back, rather than gathered through memory into
    // a block whose vector loads wait for the narrower stores to retire. `holds(i)` names an element with a target
    // (element 0 has one: a flush holds a group), `writes(i)` one whose product is stored; an element without a target
    // reads element 0's and stores nothing. The same values reach composeAll's product.
    template<typename THalf, typename TTarget, typename THolds, typename TWrites>
    static bool composeContiguous(const tdm::quat<TFVec>& q,
                                  TTarget target,
                                  THolds holds,
                                  TWrites writes,
                                  std::true_type /*fourLaneHalves*/) {
        assert(holds(0ul));
        alignas(TFVec::alignment()) float rotations[4][width];
        q.x.alignedStore(rotations[0]);
        q.y.alignedStore(rotations[1]);
        q.z.alignedStore(rotations[2]);
        q.w.alignedStore(rotations[3]);
        float* const first = target(0ul);
        for (std::size_t h = 0ul; h < width; h += 4ul) {
            float* at[4];
            for (std::size_t i = 0ul; i < 4ul; ++i) {
                at[i] = holds(h + i) ? target(h + i) : first;
            }
            THalf c0 = THalf::fromUnalignedSource(at[0]);
            THalf c1 = THalf::fromUnalignedSource(at[1]);
            THalf c2 = THalf::fromUnalignedSource(at[2]);
            THalf c3 = THalf::fromUnalignedSource(at[3]);
            transpose(c0, c1, c2, c3);
            const tdm::quat<THalf> composed = tdm::quat<THalf>{THalf::fromAlignedSource(rotations[0] + h),
                                                               THalf::fromAlignedSource(rotations[1] + h),
                                                               THalf::fromAlignedSource(rotations[2] + h),
                                                               THalf::fromAlignedSource(rotations[3] + h)} *
                                              tdm::quat<THalf>{c0, c1, c2, c3};
            THalf products[4] = {composed.x, composed.y, composed.z, composed.w};
            transpose(products[0], products[1], products[2], products[3]);
            for (std::size_t i = 0ul; i < 4ul; ++i) {
                if (writes(h + i)) {
                    products[i].unalignedStore(at[i]);
                }
            }
        }
        return true;
    }

    template<typename THalf, typename TTarget, typename THolds, typename TWrites>
    static bool composeContiguous(const tdm::quat<TFVec>& /*unused*/,
                                  TTarget /*unused*/,
                                  THolds /*unused*/,
                                  TWrites /*unused*/,
                                  std::false_type /*fourLaneHalves*/) {
        return false;
    }

    // Each quaternion left-multiplied onto its target's rotation where `writes`: contiguously at stride 1 where THalf
    // splits the block into 4-lane vectors, else gathered (composeAll).
    template<typename THalf, typename TTarget, typename THolds, typename TWrites>
    static void compose(const tdm::quat<TFVec>& q, Lane stride, TTarget target, THolds holds, TWrites writes) {
        using Halves = std::integral_constant<bool, (THalf::size() == 4ul) && ((width % 4ul) == 0ul)>;
        if ((stride == 1u) && composeContiguous<THalf>(q, target, holds, writes, Halves{})) {
            return;
        }
        composeAll(q, stride, target, writes);
    }

    // Each Euler triple, in radians, added onto its target's angles in the rig's unit.
    template<typename TTarget, typename TAccepts>
    static void add(const tdm::rad3<TFVec>& e, const EulerConvention& convention, Lane stride, TTarget target, TAccepts accepts) {
        const TFVec toUnit{convention.degrees ? static_cast<float>(180.0 / tdm::pi()) : 1.0f};
        alignas(TFVec::alignment()) float angles[3][width];
        (toUnit * e[0].value).alignedStore(angles[0]);
        (toUnit * e[1].value).alignedStore(angles[1]);
        (toUnit * e[2].value).alignedStore(angles[2]);
        for (std::size_t i = 0ul; i < width; ++i) {
            if (!accepts(i)) {
                continue;
            }
            float* slots = target(i);
            slots[0] += angles[0][i];
            slots[stride] += angles[1][i];
            slots[2ul * stride] += angles[2][i];
        }
    }

    // The block's quaternion records remapped into the rig's axes under a converted convention and each normalised, beside
    // each record's squared length as read (zero for the all-zero record).
    struct Normalized {
        tdm::quat<TFVec> q;
        TFVec length2;
    };

    template<typename TBlock>
    static Normalized normalized(const TBlock& block, const MLTransformScatter& scatter) {
        tdm::quat<TFVec> q = quaternions(block);
        const TFVec length2 = q.length2();
        if (scatter.convert) {
            q = tdm::remap_rotation(q, basisMapOf(scatter));
        }
        return Normalized{tdm::normalize(q), length2};
    }

    // The block's quaternion records as the rig's family onto their targets.
    template<typename THalf, typename TBlock, typename TTarget, typename TAccepts>
    static void scatterQuaternions(const TBlock& block,
                                   const MLTransformScatter& scatter,
                                   RotationType rotationType,
                                   const EulerConvention& convention,
                                   Lane stride,
                                   TTarget target,
                                   TAccepts accepts) {
        const Normalized normal = normalized(block, scatter);
        const tdm::quat<TFVec>& q = normal.q;
        alignas(TFVec::alignment()) float length2[width];
        normal.length2.alignedStore(length2);
        const auto contributes = [&length2, accepts](std::size_t i) { return accepts(i) && (length2[i] != 0.0f); };
        if (rotationType == RotationType::Quaternions) {
            compose<THalf>(q, stride, target, accepts, contributes);
            return;
        }
        add(eulerOf<TFVec, Order>(q, convention.signs), convention, stride, target, contributes);
    }

    // The block's Euler records as the rig's family onto their targets.
    template<typename THalf, typename TBlock, typename TTarget, typename TAccepts>
    static void scatterEulers(const TBlock& block,
                              const MLTransformScatter& scatter,
                              RotationType rotationType,
                              const EulerConvention& convention,
                              Lane stride,
                              TTarget target,
                              TAccepts accepts) {
        const tdm::rad3<TFVec> euler = eulerAngles(block, scatter, convention);
        if (rotationType == RotationType::EulerAngles) {
            add(euler, convention, stride, target, accepts);
            return;
        }
        compose<THalf>(quaternionOf<TFVec, Order>(euler, convention.signs), stride, target, accepts, accepts);
    }
};

// The held groups of one lane written onto their targets (the attributes `laneStride` apart) under the
// convention of the scatter that filled them, and the block emptied; nothing where none is held.
template<typename TFVec, typename THalf, tdm::rot_seq Order>
RL5_NOINLINE void flushRotations(MLRotationBlock* held,
                                 RotationType rotationType,
                                 const EulerConvention& convention,
                                 Lane laneStride) {
    using Block = RotationBlock<TFVec, Order>;
    static_assert(Block::width <= kFullBlock, "MLRotationBlock holds the table's TF256 at its widest, kFullBlock groups");
    static_assert(TFVec::alignment() <= 32ul, "MLRotationBlock aligns its components to 32 bytes");
    const std::uint32_t filled = held->filled;
    if (filled == 0u) {
        return;
    }
    const auto target = [held](std::size_t i) { return held->targets[i]; };
    const auto accepts = [filled](std::size_t i) { return i < filled; };
    if (held->quaternion) {
        Block::template scatterQuaternions<THalf>(*held, *held->scatter, rotationType, convention, laneStride, target, accepts);
    } else {
        Block::template scatterEulers<THalf>(*held, *held->scatter, rotationType, convention, laneStride, target, accepts);
    }
    held->filled = 0u;
}

// One lane's rotation groups of one kind (`groups` the unit's, `first` and `numGroups` the scatter's span of that kind)
// filled into the lane's held block from the network's output rows at lane `lane` (`outputs` the first row, the
// rows `laneStride` apart), each target its rotation slots (`transforms` the store's first lane, the attributes
// `laneStride` apart), the block written whenever it fills; a block holding the other kind is written first. On data
// dna3algo::validate passes the targets held at once are distinct (one group per joint per scatter, one ML writer a
// joint's rotation), so the groups of a block commute; on other data two held groups may name one slot.
template<typename TFVec, typename THalf, bool Strided, bool Quaternion, tdm::rot_seq Order>
void holdRotationSpan(const MLTransformScatter& scatter,
                      const MLRotationGroup* groups,
                      std::uint32_t first,
                      std::uint32_t numGroups,
                      RotationType rotationType,
                      const EulerConvention& convention,
                      const float* outputs,
                      float* transforms,
                      Lane laneStride,
                      Lane lane,
                      MLRotationBlock* held) {
    constexpr std::size_t width = TFVec::size();
    const Lane step = Strided ? laneStride : 1u;
    const float* rows = outputs + lane;
    // Local, so it is this specialization's: a free inline function here would be one copy shared with the plain TUs,
    // compiled under whichever TU's instruction set the linker keeps.
    const auto sourceOr = [=](std::int32_t source, float absent) {
        return (source < 0) ? absent : rows[static_cast<std::size_t>(source) * step];
    };
    if (held->quaternion != Quaternion) {
        flushRotations<TFVec, THalf, Order>(held, rotationType, convention, laneStride);
        held->quaternion = Quaternion;
    }
    held->scatter = &scatter;
    std::size_t filled = held->filled;
    for (std::uint32_t g = first; g < first + numGroups; ++g) {
        const MLRotationGroup& group = groups[g];
        held->x[filled] = sourceOr(group.sources[0], 0.0f);
        held->y[filled] = sourceOr(group.sources[1], 0.0f);
        held->z[filled] = sourceOr(group.sources[2], 0.0f);
        if (Quaternion) {
            held->w[filled] = sourceOr(group.sources[3], 1.0f);
        }
        held->targets[filled] = transforms + address(group.slot, lane, step);
        if (++filled == width) {
            held->filled = static_cast<std::uint32_t>(filled);
            flushRotations<TFVec, THalf, Order>(held, rotationType, convention, laneStride);
            filled = 0ul;
        }
    }
    held->filled = static_cast<std::uint32_t>(filled);
}

// One lane's rotation groups of a scatter into the lane's held block: its quaternion records, then its Euler
// records, a kind the scatter has none of skipped.
template<typename TFVec, typename THalf, bool Strided, tdm::rot_seq Order>
void holdRotationGroups(const MLTransformScatter& scatter,
                        const MLRotationGroup* groups,
                        RotationType rotationType,
                        const EulerConvention& convention,
                        const float* outputs,
                        float* transforms,
                        Lane laneStride,
                        Lane lane,
                        MLRotationBlock* held) {
    if (scatter.numQuaternions != 0u) {
        holdRotationSpan<TFVec, THalf, Strided, true, Order>(scatter,
                                                             groups,
                                                             scatter.rotations,
                                                             scatter.numQuaternions,
                                                             rotationType,
                                                             convention,
                                                             outputs,
                                                             transforms,
                                                             laneStride,
                                                             lane,
                                                             held);
    }
    if (scatter.numQuaternions != scatter.numRotations) {
        holdRotationSpan<TFVec, THalf, Strided, false, Order>(scatter,
                                                              groups,
                                                              scatter.rotations + scatter.numQuaternions,
                                                              scatter.numRotations - scatter.numQuaternions,
                                                              rotationType,
                                                              convention,
                                                              outputs,
                                                              transforms,
                                                              laneStride,
                                                              lane,
                                                              held);
    }
}

// The rotation groups of a scatter over one tiled lane vector (the TFVec::size() lanes at `offset`, the rows
// vector-aligned and `laneStride` whole vectors) onto the lanes' rotation slots: a lane out of the step or under a
// zero weight receives nothing.
template<typename TFVec, tdm::rot_seq Order>
void scatterRotationLanes(const MLTransformScatter& scatter,
                          const MLRotationGroup* groups,
                          RotationType rotationType,
                          const EulerConvention& convention,
                          const float* outputs,
                          float* transforms,
                          Lane laneStride,
                          Lane offset,
                          const float* weights,
                          const LaneState* states) {
    // Its targets are lanes, not a quad's four contiguous floats, yet its own vector as THalf (4 lanes on a 4-lane set)
    // lets compose take the contiguous form at stride 1; a lane form spans two lanes at least, so its stride is never 1.
    assert(laneStride != 1u);
    using Block = RotationBlock<TFVec, Order>;
    const auto accepts = [weights, states, offset](std::size_t i) {
        return (states[offset + i] == LaneState::Participating) && (weights[offset + i] != 0.0f);
    };
    const auto row = [outputs, laneStride, offset](std::int32_t source) {
        return outputs + static_cast<std::size_t>(source) * laneStride + offset;
    };
    for (std::uint32_t g = scatter.rotations; g < scatter.rotations + scatter.numRotations; ++g) {
        const MLRotationGroup& group = groups[g];
        float* rotation = transforms + address(group.slot, offset, laneStride);
        const auto target = [rotation](std::size_t i) { return rotation + i; };
        Block block;
        float* components[4] = {block.x, block.y, block.z, block.w};
        const std::size_t sources = group.quaternion ? 4ul : 3ul;
        for (std::size_t c = 0ul; c < sources; ++c) {
            if (group.sources[c] >= 0) {
                TFVec::fromAlignedSource(row(group.sources[c])).alignedStore(components[c]);
            }
        }
        if (group.quaternion) {
            Block::template scatterQuaternions<TFVec>(block, scatter, rotationType, convention, laneStride, target, accepts);
        } else {
            Block::template scatterEulers<TFVec>(block, scatter, rotationType, convention, laneStride, target, accepts);
        }
    }
}

// The scatter's rotation groups over a lane range: one lane as the group-blocked form over TBlock (the table's
// TF256, TBlock::size() groups a block) into the lane's held block (`held` the chunk's, one per lane), a span of
// whole vectors as the lane form over TFVec vector by vector, the narrow vector over TNarrow; a lane out of the
// step or under a zero weight receives nothing.
template<typename TBlock, typename THalf, typename TFVec, typename TNarrow, tdm::rot_seq Order>
void scatterRotations(const MLTransformScatter& scatter,
                      const MLRotationGroup* groups,
                      RotationType rotationType,
                      const EulerConvention& convention,
                      const float* outputs,
                      float* transforms,
                      Lane laneStride,
                      LaneRange lanes,
                      const float* weights,
                      const LaneState* states,
                      MLRotationBlock* held) {
    if (lanes.numLanes == 1u) {
        if ((weights[lanes.offset] == 0.0f) || (scatter.numRotations == 0u)) {
            return;
        }
        if (laneStride == 1u) {
            holdRotationGroups<TBlock, THalf, false, Order>(scatter,
                                                            groups,
                                                            rotationType,
                                                            convention,
                                                            outputs,
                                                            transforms,
                                                            laneStride,
                                                            lanes.offset,
                                                            held + lanes.offset);
        } else {
            holdRotationGroups<TBlock, THalf, true, Order>(scatter,
                                                           groups,
                                                           rotationType,
                                                           convention,
                                                           outputs,
                                                           transforms,
                                                           laneStride,
                                                           lanes.offset,
                                                           held + lanes.offset);
        }
        return;
    }
    if ((lanes.numLanes % static_cast<Lane>(TFVec::size())) == 0u) {
        for (Lane offset = lanes.offset; offset < lanes.offset + lanes.numLanes; offset += static_cast<Lane>(TFVec::size())) {
            scatterRotationLanes<TFVec, Order>(scatter,
                                               groups,
                                               rotationType,
                                               convention,
                                               outputs,
                                               transforms,
                                               laneStride,
                                               offset,
                                               weights,
                                               states);
        }
        return;
    }
    scatterRotationLanes<TNarrow, Order>(scatter,
                                         groups,
                                         rotationType,
                                         convention,
                                         outputs,
                                         transforms,
                                         laneStride,
                                         lanes.offset,
                                         weights,
                                         states);
}

// Whether THalf's model rounds each product before its sum: the Precise model's where the build pins the models'
// regions. The joint-major kernel exists, and the operations' loop over THalf enters it, only where this holds: the
// farm's fusing cl rounded a joint-major quaternion one unit in the last place away from the general scatter's.
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
template<typename THalf>
using RoundsProducts = std::integral_constant<bool, THalf::model() == trimd::FPModel::Precise>;
#else
template<typename THalf>
using RoundsProducts = std::false_type;
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)

// A joint's three additive rows onto its three translation slots under a joint-major scatter's factors (`rows` its
// first three): one 4-lane sum whose fourth lane, the joint's first rotation slot, is stored back as loaded.
template<typename THalf>
struct JointTranslation {
    THalf factors;
    THalf lanes;

    explicit JointTranslation(const MLAdditiveRow* rows) {
        alignas(THalf::alignment()) const float scaled[4] = {rows[0].factor, rows[1].factor, rows[2].factor, 0.0f};
        alignas(THalf::alignment()) const float translation[4] = {1.0f, 1.0f, 1.0f, 0.0f};
        factors = THalf::fromAlignedSource(scaled);
        lanes = THalf::fromAlignedSource(translation) != THalf{0.0f};
    }

    FORCE_INLINE void add(float* slots, const float* source) const {
        const THalf current = THalf::fromUnalignedSource(slots);
        select(lanes, current + factors * THalf::fromUnalignedSource(source), current).unalignedStore(slots);
    }
};

// The quaternion records of a block of joint-major joints, `TBlock::size()` of them a block, each read whole where it
// lies: the components of the joint at `from[i]` in element i of x, y, z and w.
template<typename TBlock>
struct JointRecords {
    static constexpr std::size_t width = TBlock::size();

    alignas(TBlock::alignment()) float x[width];
    alignas(TBlock::alignment()) float y[width];
    alignas(TBlock::alignment()) float z[width];
    alignas(TBlock::alignment()) float w[width];

    template<typename THalf>
    void read(const float* const* from) {
        for (std::size_t h = 0ul; h < width; h += 4ul) {
            THalf qx = THalf::fromUnalignedSource(from[h]);
            THalf qy = THalf::fromUnalignedSource(from[h + 1ul]);
            THalf qz = THalf::fromUnalignedSource(from[h + 2ul]);
            THalf qw = THalf::fromUnalignedSource(from[h + 3ul]);
            transpose(qx, qy, qz, qw);
            qx.alignedStore(x + h);
            qy.alignedStore(y + h);
            qz.alignedStore(z + h);
            qw.alignedStore(w + h);
        }
    }
};

// A block of a joint-major scatter's joints, `numJoints` of `joints` (a whole block inlined with its width constant;
// each element past them repeats the first and writes nothing): their translations, then their rotations through
// RotationBlock's quaternion body over TBlock, the one a flush of held groups runs (it reads no rotation sequence: any).
template<typename TBlock, typename THalf>
FORCE_INLINE void scatterJointBlock(const MLRotationGroup* joints,
                                    std::size_t numJoints,
                                    const JointTranslation<THalf>& translation,
                                    const MLTransformScatter& scatter,
                                    const float* outputs,
                                    float* transforms) {
    using Block = RotationBlock<TBlock, tdm::rot_seq::xyz>;
    constexpr std::size_t width = TBlock::size();
    float* at[width];
    const float* from[width];
    for (std::size_t i = 0ul; i < width; ++i) {
        const MLRotationGroup& joint = joints[(i < numJoints) ? i : 0ul];
        at[i] = transforms + joint.slot;
        from[i] = outputs + joint.sources[0];
    }
    for (std::size_t i = 0ul; i < numJoints; ++i) {
        translation.add(at[i] - 3, from[i] - 3);
    }
    JointRecords<TBlock> records;
    records.template read<THalf>(from);
    const typename Block::Normalized normal = Block::normalized(records, scatter);
    alignas(TBlock::alignment()) float length2[width];
    normal.length2.alignedStore(length2);
    const auto target = [&at](std::size_t i) { return at[i]; };
    const auto holds = [numJoints](std::size_t i) { return i < numJoints; };
    const auto contributes = [numJoints, &length2](std::size_t i) { return (i < numJoints) && (length2[i] != 0.0f); };
    Block::template compose<THalf>(normal.q, 1u, target, holds, contributes);
}

// A scatter ml::jointMajor holds for, one lane at stride 1 (`groups` and `rows` the unit's, `outputs` its
// producer's rows, `transforms` the Transform slots), THalf a 4-lane vector whose model rounds each product: the bits
// of scatterAdditive, then holdRotationGroups and flushRotations, over the scatter, with no group held. A joint's
// rotation is the same at any width, so its blocks are THalf's four joints, each record read whole where it lies.
template<typename THalf>
void scatterJoints(const MLTransformScatter& scatter,
                   const MLRotationGroup* groups,
                   const MLAdditiveRow* rows,
                   const float* outputs,
                   float* transforms) {
    static_assert(THalf::size() == 4ul, "a joint's quaternion is one 4-lane vector");
    constexpr std::size_t width = THalf::size();
    const MLRotationGroup* const first = groups + scatter.rotations;
    const JointTranslation<THalf> translation{rows + scatter.additive};
    const std::size_t numJoints = scatter.numRotations;
    std::size_t j = 0ul;
    for (; j + width <= numJoints; j += width) {
        scatterJointBlock<THalf, THalf>(first + j, width, translation, scatter, outputs, transforms);
    }
    if (j != numJoints) {
        scatterJointBlock<THalf, THalf>(first + j, numJoints - j, translation, scatter, outputs, transforms);
    }
}

}  // namespace ml

}  // namespace rl5
