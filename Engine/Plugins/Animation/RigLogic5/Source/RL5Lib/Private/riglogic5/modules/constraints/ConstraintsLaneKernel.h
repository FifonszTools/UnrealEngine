// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/modules/constraints/ConstraintsKernels.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/LaneComponents.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Ang.h>
#include <tdm/Computations.h>
#include <tdm/Mat.h>
#include <tdm/Quat.h>
#include <tdm/Transforms.h>
#include <tdm/Vec.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace rl5 {

namespace constraints {

// The lanes where a divisor is under the smallest normal float: there it and the numerators over it are lifted by 2^64,
// exact on both. A fast floating point model takes a quotient as the numerator times the divisor's reciprocal, which
// overflows from 2^-128 down; lifted, no reciprocal does, and a quotient's bits are those of the division. Elsewhere a
// value is selected as it is, so that the Jacobian's dual lane keeps every slope's bits. Lifted, not read in subnormal
// units: the numerators are signed and normal, weights of both signs can sum to a subnormal divisor, and a dual lane's
// slope is a normal number the units form cannot hold.
template<typename TF>
FORCE_INLINE TF liftsDivisor(const TF& divisor) {
    const TF least{std::numeric_limits<float>::min()};
    return (divisor < least) & (divisor > -least);
}

template<typename TF>
FORCE_INLINE TF lifted(const TF& value, const TF& lifts) {
    return select(lifts, value * TF{18446744073709551616.0f}, value);
}

template<typename TF>
FORCE_INLINE tdm::vec3<TF> lifted(const tdm::vec3<TF>& value, const TF& lifts) {
    return tdm::vec3<TF>{lifted(value[0], lifts), lifted(value[1], lifts), lifted(value[2], lifts)};
}

// The lanes of `values` that are no number, judged on the bits: a fast floating point model answers a comparison with no
// number as it likes.
template<typename TF>
FORCE_INLINE TF lanesOfNoNumber(const TF& values) {
    alignas(64) float lanes[TF::size()];
    values.alignedStore(lanes);
    std::uint32_t noNumber = 0u;
    for (std::size_t lane = 0ul; lane < TF::size(); ++lane) {
        noNumber |= (isNoNumber(lanes[lane]) ? 1u : 0u) << lane;
    }
    return trimd::convert<TF>(trimd::Mask<TF::size(), typename TF::meta>{noNumber});
}

// A unit quaternion from a quaternion of any positive norm, the identity from the zero one.
template<typename TF>
FORCE_INLINE tdm::quat<TF> unitOf(const tdm::quat<TF>& q) {
    const TF zero{};
    const tdm::quat<TF> identity{zero, zero, zero, TF{1.0f}};
    const TF degenerate = tdm::dot(q, q) == zero;
    return tdm::select(degenerate, identity, tdm::normalize<tdm::scale_policy::normal>(tdm::select(degenerate, identity, q)));
}

// A joint's current local over a block of lanes and the reciprocal of its scale, a collapsed axis mapping to
// zero both ways.
template<typename TF>
struct Local {
    tdm::vec3<TF> translation;
    tdm::quat<TF> rotation;
    tdm::vec3<TF> scale;
    tdm::vec3<TF> inverseScale;

    // User-provided so it is defined inside the TU's target region: gcc defines an implicit member at the default
    // target, where the vectors' always_inline constructors refuse to inline.
    FORCE_INLINE Local() :
        translation{},
        rotation{},
        scale{},
        inverseScale{} {
    }
};

// Where the local of `joint` stands in `scratch`.
template<typename TF>
FORCE_INLINE float* localAt(float* scratch, std::size_t joint) {
    return scratch + joint * kLocalFloats * TF::size();
}

template<typename TF>
FORCE_INLINE void storeLocal(float* scratch, std::size_t joint, const Local<TF>& local) {
    static_assert(sizeof(Local<TF>) == kLocalFloats * sizeof(TF), "a local is kLocalFloats lane vectors");
    float* at = localAt<TF>(scratch, joint);
    const TF* components[kLocalFloats] = {&local.translation[0],
                                          &local.translation[1],
                                          &local.translation[2],
                                          &local.rotation.x,
                                          &local.rotation.y,
                                          &local.rotation.z,
                                          &local.rotation.w,
                                          &local.scale[0],
                                          &local.scale[1],
                                          &local.scale[2],
                                          &local.inverseScale[0],
                                          &local.inverseScale[1],
                                          &local.inverseScale[2]};
    for (std::size_t c = 0ul; c < kLocalFloats; ++c) {
        components[c]->alignedStore(at + c * TF::size());
    }
}

template<typename TF>
FORCE_INLINE Local<TF> loadLocal(const float* scratch, std::size_t joint) {
    const float* at = scratch + joint * kLocalFloats * TF::size();
    TF components[kLocalFloats];
    for (std::size_t c = 0ul; c < kLocalFloats; ++c) {
        components[c] = TF::fromAlignedSource(at + c * TF::size());
    }
    Local<TF> local;
    local.translation = {components[0], components[1], components[2]};
    local.rotation = {components[3], components[4], components[5], components[6]};
    local.scale = {components[7], components[8], components[9]};
    local.inverseScale = {components[10], components[11], components[12]};
    return local;
}

// The rotation delta at `slots` of the lanes as a unit quaternion: the four quaternion slots, or the Euler triple
// in the rig's unit through its convention.
template<typename TF>
FORCE_INLINE tdm::quat<TF> gatherRotationDelta(const ConstraintsComputeUnit& unit,
                                               const float* transforms,
                                               Slot first,
                                               const Lane* lanes,
                                               std::size_t numLanes,
                                               Lane stride) {
    const Slot slot = static_cast<Slot>(first + unit.layout.rotationOffset);
    if (unit.layout.rotationType == RotationType::Quaternions) {
        return {gatherComponent<TF>(transforms, slot, lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
                gatherComponent<TF>(transforms, static_cast<Slot>(slot + 1u), lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
                gatherComponent<TF>(transforms, static_cast<Slot>(slot + 2u), lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
                gatherComponent<TF>(transforms, static_cast<Slot>(slot + 3u), lanes, numLanes, stride, 1.0f, OneLane<TF>{})};
    }
    const TF toRadians{unit.angleScale};
    const tdm::rad3<TF> angles{
        tdm::rad<TF>{toRadians * gatherComponent<TF>(transforms, slot, lanes, numLanes, stride, 0.0f, OneLane<TF>{})},
        tdm::rad<TF>{toRadians *
                     gatherComponent<TF>(transforms, static_cast<Slot>(slot + 1u), lanes, numLanes, stride, 0.0f, OneLane<TF>{})},
        tdm::rad<TF>{
            toRadians *
            gatherComponent<TF>(transforms, static_cast<Slot>(slot + 2u), lanes, numLanes, stride, 0.0f, OneLane<TF>{})}};
    return tdm::quat<TF>{angles, unit.convention.sequence, unit.convention.signs};
}

template<typename TF>
FORCE_INLINE tdm::vec3<TF> gatherVector(const float* values, Slot first, const Lane* lanes, std::size_t numLanes, Lane stride) {
    return {gatherComponent<TF>(values, first, lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
            gatherComponent<TF>(values, static_cast<Slot>(first + 1u), lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
            gatherComponent<TF>(values, static_cast<Slot>(first + 2u), lanes, numLanes, stride, 0.0f, OneLane<TF>{})};
}

template<typename TF>
FORCE_INLINE Local<TF> localOf(const ConstraintsTransform& neutral,
                               const tdm::vec3<TF>& translationDelta,
                               const tdm::quat<TF>& rotationDelta,
                               const tdm::vec3<TF>& scaleDelta) {
    Local<TF> local;
    local.translation = broadcast<TF>(neutral.translation) + translationDelta;
    local.rotation = broadcast<TF>(neutral.rotation) * rotationDelta;
    local.scale = broadcast<TF>(neutral.scale) + scaleDelta;
    const TF zero{};
    const TF one{1.0f};
    for (tdm::dim_t c = 0u; c < 3u; ++c) {
        const TF collapsed = local.scale[c] == zero;
        local.inverseScale[c] = select(collapsed, zero, one / select(collapsed, one, local.scale[c]));
    }
    return local;
}

// Joint `j`'s current local from the Transform values of the lanes, stored at `local`.
template<typename TF>
RL5_NOINLINE void gatherLocal(const ConstraintsComputeUnit& unit,
                              std::uint32_t j,
                              const float* transforms,
                              const Lane* lanes,
                              std::size_t numLanes,
                              Lane stride,
                              float* local) {
    const ConstraintsJoint& joint = unit.joints[j];
    const Slot translation = static_cast<Slot>(joint.first + unit.layout.translationOffset);
    const Slot scale = static_cast<Slot>(joint.first + unit.layout.scaleOffset);
    storeLocal<TF>(local,
                   0ul,
                   localOf<TF>(joint.neutral,
                               gatherVector<TF>(transforms, translation, lanes, numLanes, stride),
                               gatherRotationDelta<TF>(unit, transforms, joint.first, lanes, numLanes, stride),
                               gatherVector<TF>(transforms, scale, lanes, numLanes, stride)));
}

// A joint's neutral as its local: every delta zero.
template<typename TF>
FORCE_INLINE Local<TF> neutralLocal(const ConstraintsTransform& neutral) {
    const TF zero{};
    return localOf<TF>(neutral,
                       tdm::vec3<TF>{zero, zero, zero},
                       tdm::quat<TF>{zero, zero, zero, TF{1.0f}},
                       tdm::vec3<TF>{zero, zero, zero});
}

// A frame in the constrained joint's parent frame: a position and a rotation carried along a path. No scale: a
// constraint never writes one (the requester's document: a parent constraint's joint keeps its own scale, a point
// and an aim write position and rotation), so none is blended and the offsets' scale fields go unread.
template<typename TF>
struct Frame {
    tdm::vec3<TF> position;
    tdm::quat<TF> rotation;
};

// `frame`, given in the frame a path starts in (its target's or up object's own), expressed in the parent frame:
// each forward step maps through the joint's local (scale, rotate, translate), each inverse step through the
// local's inverse; a non-uniform scale on a rotated path moves positions exactly and leaves rotations as the rigid
// chain's. `Reversed` walks the steps from the last, each the other way round: the inverse map, from the parent
// frame to the frame the path starts in, but for a collapsed axis, which has no inverse and holds zero.
template<typename TF, bool Reversed = false>
FORCE_INLINE Frame<TF> alongPath(const ConstraintsComputeUnit& unit,
                                 const float* scratch,
                                 std::uint32_t pathFirst,
                                 std::uint32_t numPathSteps,
                                 Frame<TF> frame) {
    for (std::uint32_t k = 0u; k < numPathSteps; ++k) {
        const ConstraintsPathStep& step = unit.steps[pathFirst + (Reversed ? numPathSteps - 1u - k : k)];
        const Local<TF> local = loadLocal<TF>(scratch, step.joint);
        if ((step.inverse != 0u) != Reversed) {
            const tdm::quat<TF> inverse = tdm::conjugate(local.rotation);
            frame.position = tdm::rotate(frame.position - local.translation, inverse) * local.inverseScale;
            frame.rotation = inverse * frame.rotation;
        } else {
            frame.position = tdm::rotate(frame.position * local.scale, local.rotation) + local.translation;
            frame.rotation = local.rotation * frame.rotation;
        }
    }
    return frame;
}

template<typename TF>
FORCE_INLINE Frame<TF> frameOf(const ConstraintsTransform& offset) {
    return {broadcast<TF>(offset.translation), broadcast<TF>(offset.rotation)};
}

template<typename TF>
FORCE_INLINE Frame<TF> originFrame() {
    const TF zero{};
    const TF one{1.0f};
    return {tdm::vec3<TF>{zero, zero, zero}, tdm::quat<TF>{zero, zero, zero, one}};
}

// The solve of a transform entry before its post offset, in the constrained joint's parent frame:
//
//   w_i             = weightOf(i), read once into `weights`, the scratch behind the joints' locals
//   W               = sum(w_i)
//   t_i, r_i        = target i's offset carried along its path: its translation and rotation
//   result.position = sum(w_i * t_i) / W
//   result.rotation = Average:           unitOf(sum(w_i * r_i)), no r_i negated
//                     Shortest, Longest: unitOf(b) after a walk of the targets in list order, b the identity before
//                                        it, as the authoring tool was measured to walk them:
//                                          s_i = r_i, negated where dot(b, r_i) < 0 (Shortest) or > 0 (Longest)
//                                          b   = b where w_i = 0, else s_i at the first target of non-zero weight,
//                                                else slerp(b, s_i, w_i / W) along the arc as given
//                     the identity where the entry writes no rotation
//   degenerate      = W = 0
template<typename TF, class TWeightOf>
RL5_NOINLINE void solveTransform(const ConstraintsComputeUnit& unit,
                                 const ConstraintsEntry& entry,
                                 const float* scratch,
                                 float* weights,
                                 TWeightOf weightOf,
                                 Frame<TF>* result,
                                 TF* degenerate) {
    const TF zero{};
    const TF one{1.0f};
    TF weightSum{};
    for (std::uint32_t i = 0u; i < entry.numTargets; ++i) {
        const TF weight = weightOf(i);
        weight.alignedStore(weights + i * TF::size());
        weightSum += weight;
    }
    *degenerate = weightSum == zero;
    const TF unlifted = select(*degenerate, one, weightSum);
    const TF lifts = liftsDivisor(unlifted);
    const TF divisor = lifted(unlifted, lifts);
    TF walking{};
    tdm::vec3<TF> translation{zero, zero, zero};
    tdm::quat<TF> averaged{zero, zero, zero, zero};
    tdm::quat<TF> blended{zero, zero, zero, one};
    for (std::uint32_t i = 0u; i < entry.numTargets; ++i) {
        const ConstraintsTarget& target = unit.targets[entry.targetsFirst + i];
        const TF weight = TF::fromAlignedSource(weights + i * TF::size());
        const Frame<TF> frame = alongPath<TF>(unit, scratch, target.pathFirst, target.numPathSteps, frameOf<TF>(target.offset));
        translation += frame.position * weight;
        if (!entry.writesRotation) {
            continue;
        }
        if (entry.interpolation == dna3::InterpolationMode::Average) {
            averaged += frame.rotation * weight;
            continue;
        }
        const TF dotted = tdm::dot(blended, frame.rotation);
        const TF flip = (entry.interpolation == dna3::InterpolationMode::Longest) ? (dotted > zero) : (dotted < zero);
        const tdm::quat<TF> oriented = tdm::select(flip, tdm::negate(frame.rotation), frame.rotation);
        const TF contributes = weight != zero;
        blended = tdm::select(contributes,
                              tdm::select(walking,
                                          tdm::slerp<tdm::arc_policy::given>(blended, oriented, lifted(weight, lifts) / divisor),
                                          oriented),
                              blended);
        walking = walking | contributes;
    }
    result->position = lifted(translation, lifts) / divisor;
    result->rotation = (entry.interpolation == dna3::InterpolationMode::Average) ? unitOf(averaged) : unitOf(blended);
}

// The solve of an aim entry before its post offset, in the constrained joint's parent frame:
//
//   w_i        = weightOf(i)
//   t_i        = target i's origin carried along its path: its translation
//   g          = sum(w_i * t_i) / sum(w_i)
//   p          = `constrainedPosition`, the constrained joint's own translation
//   d          = normalize(g - p)
//   swing      = the swing taking `aimBasis[0]` onto d, both in the parent frame, the half turn about
//                `aimBasis[1]` where d is its opposite and the swing has no axis; the authoring tool's `none` up
//                type as measured, no up direction and no neutral entering
//   v          = Object:         the up object's translation - p
//                ObjectRotation: `worldUp` rotated by the up object's rotation
//   u          = normalize(v - d * dot(v, d))
//   result     = NoUp:                   swing
//                Object, ObjectRotation: the rotation taking the frame `aimBasis` onto (d, u, d x u); swing where v
//                                        is zero or along d, as the authoring tool was measured to give there, or
//                                        too short for a float to hold its projection's squared length
//   degenerate = sum(w_i) = 0, or g = p
template<typename TF, class TWeightOf>
RL5_NOINLINE void solveAim(const ConstraintsComputeUnit& unit,
                           const ConstraintsEntry& entry,
                           const float* scratch,
                           TWeightOf weightOf,
                           const tdm::vec3<TF>& constrainedPosition,
                           tdm::quat<TF>* result,
                           TF* degenerate) {
    const TF zero{};
    const TF one{1.0f};
    TF weightSum{};
    tdm::vec3<TF> goal{zero, zero, zero};
    for (std::uint32_t i = 0u; i < entry.numTargets; ++i) {
        const ConstraintsTarget& target = unit.targets[entry.targetsFirst + i];
        const TF weight = weightOf(i);
        const Frame<TF> frame = alongPath<TF>(unit, scratch, target.pathFirst, target.numPathSteps, originFrame<TF>());
        goal += frame.position * weight;
        weightSum += weight;
    }
    TF failed = weightSum == zero;
    const TF divisor = select(failed, one, weightSum);
    const TF lifts = liftsDivisor(divisor);
    tdm::vec3<TF> aim = lifted(goal, lifts) / lifted(divisor, lifts) - constrainedPosition;
    const TF aimLength2 = tdm::dot(aim, aim);
    // An aim that is no number is answered as its own NaN, past every comparison below.
    const TF noNumber = lanesOfNoNumber(aimLength2);
    const tdm::quat<TF> noRotation{aimLength2, aimLength2, aimLength2, aimLength2};
    failed = failed | select(noNumber, zero, aimLength2 == zero);
    aim /= sqrt(select(failed, one, aimLength2));
    const tdm::vec3<TF> localAim = broadcast<TF>(entry.aimBasis[0]);
    const tdm::vec3<TF> localUp = broadcast<TF>(entry.aimBasis[1]);
    // The swing's axis and 1 + cosine both from the sum of the two unit vectors: beside the antipode the sum is small
    // and keeps the float steps of its own length, which the cross and the dot of the two vectors lose to terms near 1.
    const tdm::vec3<TF> sum = localAim + aim;
    const tdm::vec3<TF> axis = tdm::cross(localAim, sum);
    const TF onePlusCosine = tdm::dot(sum, sum) * TF{0.5f};
    const tdm::quat<TF> swung{axis[0], axis[1], axis[2], onePlusCosine};
    const tdm::quat<TF> halfTurn{localUp[0], localUp[1], localUp[2], zero};
    // The axis vanishes (within 1e-6 of a unit axis) at both poles and under a zero aim. Behind, 1 + cosine is a
    // rounding residue too and the swing has no direction; in front it is 2 and under a zero aim 1/2, the identity.
    const TF antipode = (tdm::dot(axis, axis) <= TF{1e-12f}) & (onePlusCosine < TF{0.25f});
    const tdm::quat<TF> swing = unitOf(tdm::select(antipode, halfTurn, swung));
    *degenerate = failed;
    if (entry.upMode == dna3::WorldUpMode::NoUp) {
        *result = tdm::select(noNumber, noRotation, swing);
        return;
    }
    const Frame<TF> upObject = alongPath<TF>(unit, scratch, entry.upPathFirst, entry.numUpPathSteps, originFrame<TF>());
    tdm::vec3<TF> up = (entry.upMode == dna3::WorldUpMode::Object) ? upObject.position - constrainedPosition
                                                                   : tdm::rotate(broadcast<TF>(entry.worldUp), upObject.rotation);
    const TF upSpan2 = tdm::dot(up, up);
    up -= aim * tdm::dot(up, aim);
    const TF residue2 = tdm::dot(up, up);
    // One projection leaves a float step of the whole up vector along the aim, a share of the projected vector that
    // grows as the two align; projected again, what is left along the aim is a float step of the projected vector.
    up -= aim * tdm::dot(up, aim);
    const TF upLength2 = tdm::dot(up, up);
    // An up vector along the aim projects to a rounding residue (1e-6 of its length), no direction; a zero one to
    // zero, and one so short that float holds its projection's squared length as zero has no length to divide by.
    const TF upless = (residue2 <= upSpan2 * TF{1e-12f}) | (upLength2 == zero);
    up /= sqrt(select(upless, one, upLength2));
    // Rows are the parent-frame axes (tdm's row-vector matrix); the local frame's inverse applies first.
    const tdm::quat<TF> world = tdm::mat2quat(tdm::mat3<TF>{aim, up, tdm::cross(aim, up)});
    const tdm::quat<TF> local = tdm::mat2quat(tdm::mat3<TF>{localAim, localUp, broadcast<TF>(entry.aimBasis[2])});
    *result = tdm::select(noNumber, noRotation, tdm::select(upless, swing, world * tdm::conjugate(local)));
}

// The constrained joint's slots in `entry.writes` from the solve's `result`:
//
//   translation = result.position + entry.offset.translation
//   rotation    = result.rotation * entry.offset.rotation
//   a degenerate lane takes `entry.neutral` for both
//   written     = translation - entry.neutral.translation
//                 conjugate(entry.neutral.rotation) * rotation, as quaternion components or Euler angles in the
//                 rig's unit
template<typename TF>
RL5_NOINLINE void writeEntry(const ConstraintsComputeUnit& unit,
                             const ConstraintsEntry& entry,
                             Frame<TF> result,
                             const TF& degenerate,
                             float* transforms,
                             const Lane* lanes,
                             std::size_t numLanes,
                             Lane stride) {
    result.position = result.position + broadcast<TF>(entry.offset.translation);
    result.rotation = result.rotation * broadcast<TF>(entry.offset.rotation);
    const Frame<TF> neutral = frameOf<TF>(entry.neutral);
    result.position = tdm::select(degenerate, neutral.position, result.position);
    result.rotation = tdm::select(degenerate, neutral.rotation, result.rotation);
    const TransformLayout& layout = unit.layout;
    if (entry.writesTranslation) {
        const tdm::vec3<TF> delta = result.position - neutral.position;
        for (tdm::dim_t c = 0u; c < 3u; ++c) {
            const Slot slot = entry.writes[layout.translationOffset + c];
            if (slot != kInvalidSlot) {
                scatterComponent<TF>(transforms, slot, lanes, numLanes, stride, delta[c]);
            }
        }
    }
    if (entry.writesRotation) {
        const tdm::quat<TF> delta = tdm::conjugate(neutral.rotation) * result.rotation;
        if (layout.rotationType == RotationType::Quaternions) {
            const TF components[4] = {delta.x, delta.y, delta.z, delta.w};
            for (std::size_t c = 0ul; c < 4ul; ++c) {
                const Slot slot = entry.writes[layout.rotationOffset + c];
                if (slot != kInvalidSlot) {
                    scatterComponent<TF>(transforms, slot, lanes, numLanes, stride, components[c]);
                }
            }
        } else {
            const tdm::rad3<TF> angles = delta.euler(unit.convention.sequence, unit.convention.signs);
            const TF toUnit{unit.unitScale};
            for (tdm::dim_t c = 0u; c < 3u; ++c) {
                const Slot slot = entry.writes[layout.rotationOffset + c];
                if (slot != kInvalidSlot) {
                    scatterComponent<TF>(transforms, slot, lanes, numLanes, stride, toUnit * angles[c].value);
                }
            }
        }
    }
}

// Target i's weight of an entry over a block of lanes: the stored one, times its control's value where it has one.
// A named type holding the entry's targets by measure (callgrind over the Constraints asset's 18 cells, gcc-11): over
// the unit and the entry every cell costs 52 to 654 instructions a frame more, as a lambda in solveEntry 14 of them
// 312 to 1180.
template<typename TF>
struct TargetWeight {
    const ConstraintsTarget* targets;
    const float* controls;
    const Lane* lanes;
    std::size_t numLanes;
    Lane stride;

    FORCE_INLINE TF operator()(std::uint32_t i) const {
        const ConstraintsTarget& target = targets[i];
        const TF stored{target.weight};
        return (target.weightControl == kInvalidSlot)
                   ? stored
                   : stored * gatherComponent<TF>(controls, target.weightControl, lanes, numLanes, stride, 0.0f, OneLane<TF>{});
    }
};

// One entry over a block of lanes, the locals its paths read standing in `scratch` and `weights` the scratch behind
// them: solved, written to the values and, when a later entry's path reads its joint, that joint's local built from
// the values it wrote.
template<typename TF>
FORCE_INLINE void solveEntry(const ConstraintsComputeUnit& unit,
                             const ConstraintsEntry& entry,
                             float* transforms,
                             const float* controls,
                             Lane stride,
                             const Lane* lanes,
                             std::size_t numLanes,
                             float* scratch,
                             float* weights) {
    const TargetWeight<TF> weightOf{unit.targets.data() + entry.targetsFirst, controls, lanes, numLanes, stride};
    Frame<TF> result = originFrame<TF>();
    TF degenerate{};
    if (entry.type == ConstraintKind::Transform) {
        solveTransform<TF>(unit, entry, scratch, weights, weightOf, &result, &degenerate);
    } else {
        const tdm::vec3<TF> position = broadcast<TF>(entry.neutral.translation) +
                                       gatherVector<TF>(transforms, entry.constrainedTranslation[0], lanes, numLanes, stride);
        solveAim<TF>(unit, entry, scratch, weightOf, position, &result.rotation, &degenerate);
    }
    writeEntry<TF>(unit, entry, result, degenerate, transforms, lanes, numLanes, stride);
    if (entry.constrained != kNoConstraintJoint) {
        gatherLocal<TF>(unit, entry.constrained, transforms, lanes, numLanes, stride, localAt<TF>(scratch, entry.constrained));
    }
}

// One block of up to TF::size() lanes over the groups [groupBegin, groupEnd): every local the range gathers, then the
// groups' entries in order. The per-joint gather, the two solves and the write stay out of line: one body each per
// vector width, so the compiler inlines the lane math inside them (inlined into one block function, MSVC left
// trimd's per-element lambdas out of line, which the FP-model check refuses).
template<typename TF>
RL5_NOINLINE void solveBlock(const ConstraintsComputeUnit& unit,
                             std::uint32_t groupBegin,
                             std::uint32_t groupEnd,
                             float* transforms,
                             const float* controls,
                             Lane stride,
                             const Lane* lanes,
                             std::size_t numLanes,
                             float* scratch) {
    float* weights = scratch + unit.joints.size() * kLocalFloats * TF::size();
    const ConstraintsGroup& first = unit.groups[groupBegin];
    const ConstraintsGroup& last = unit.groups[groupEnd - 1u];
    const ConstraintsGroupJoint* const listedEnd = unit.groupJoints.data() + last.jointsFirst + last.numJoints;
    for (const ConstraintsGroupJoint* listed = unit.groupJoints.data() + first.jointsFirst; listed != listedEnd; ++listed) {
        // No group of the range: a group ahead of groupBegin wraps, kNoConstraintGroup stands past every range.
        if ((listed->listedBy - groupBegin) >= (groupEnd - groupBegin)) {
            gatherLocal<TF>(unit, listed->joint, transforms, lanes, numLanes, stride, localAt<TF>(scratch, listed->joint));
        }
    }
    const std::uint32_t* const entriesEnd = unit.groupEntries.data() + last.entriesFirst + last.numEntries;
    for (const std::uint32_t* entry = unit.groupEntries.data() + first.entriesFirst; entry != entriesEnd; ++entry) {
        solveEntry<TF>(unit, unit.entries[*entry], transforms, controls, stride, lanes, numLanes, scratch, weights);
    }
}

// The groups [groupBegin, groupEnd) over the step's listed lanes: blocks of up to TF256::size() lanes on the wide vector
// while more than TF128::size() remain (on a set whose wide vector is its narrow one, blocks of the narrow vector),
// a tail of two to TF128::size() on the narrow one, one lane on the narrow vector's one-lane lane of the same tag;
// each block builds in `scratch` the locals it reads and the weights of the transform entry it is solving; an aim's
// are not kept.
template<typename TF256, typename TF128>
void solve(const ConstraintsComputeUnit& unit,
           std::uint32_t groupBegin,
           std::uint32_t groupEnd,
           float* transforms,
           const float* controls,
           Lane stride,
           const Lane* lanes,
           std::size_t numLanes,
           float* scratch) {
    using TFLane = trimd::LaneOf<TF128>;
    std::size_t done = 0ul;
    while ((numLanes - done) > TF128::size()) {
        const std::size_t taken = std::min(TF256::size(), numLanes - done);
        solveBlock<TF256>(unit, groupBegin, groupEnd, transforms, controls, stride, lanes + done, taken, scratch);
        done += taken;
    }
    if ((numLanes - done) > 1ul) {
        solveBlock<TF128>(unit, groupBegin, groupEnd, transforms, controls, stride, lanes + done, numLanes - done, scratch);
    } else if ((numLanes - done) == 1ul) {
        solveBlock<TFLane>(unit, groupBegin, groupEnd, transforms, controls, stride, lanes + done, 1ul, scratch);
    }
}

// `constraints::neutral` on the one-lane lane of TF128, every joint of the entry's group at its neutral and w_i the
// stored weight of target i, no control read; an output is skipped where its pointer is null:
//
//   beforePost.position = entry.neutral.translation - entry.offset.translation
//   beforePost.rotation = entry.neutral.rotation * conjugate(entry.offset.rotation)
//   targetOffsets[i]    = beforePost walked back along target i's path (alongPath, Reversed)
//   result              = solveTransform's result, or solveAim's rotation over a zero position;
//                         `entry.neutral` where degenerate
//
// `targetOffsets` reads no target offset and `result` no post offset. `scratch` takes the group's joints' neutral
// locals and the entry's weights.
template<typename TF128>
void neutral(const ConstraintsComputeUnit& unit,
             std::uint32_t groupIndex,
             std::uint32_t entryIndex,
             ConstraintsTransform* targetOffsets,
             ConstraintsTransform* result,
             float* scratch) {
    using TFLane = trimd::LaneOf<TF128>;
    const ConstraintsGroup& group = unit.groups[groupIndex];
    const ConstraintsEntry& entry = unit.entries[entryIndex];
    const ConstraintsGroupJoint* joints = unit.groupJoints.data() + group.jointsFirst;
    for (std::uint32_t j = 0u; j < group.numJoints; ++j) {
        storeLocal<TFLane>(scratch, joints[j].joint, neutralLocal<TFLane>(unit.joints[joints[j].joint].neutral));
    }
    const auto toTransform = [](const Frame<TFLane>& frame) {
        return ConstraintsTransform{
            {frame.position[0].value(), frame.position[1].value(), frame.position[2].value()},
            {frame.rotation.x.value(), frame.rotation.y.value(), frame.rotation.z.value(), frame.rotation.w.value()},
            {1.0f, 1.0f, 1.0f}};
    };
    const Frame<TFLane> neutralFrame = frameOf<TFLane>(entry.neutral);
    if (targetOffsets != nullptr) {
        const Frame<TFLane> beforePost{neutralFrame.position - broadcast<TFLane>(entry.offset.translation),
                                       neutralFrame.rotation * tdm::conjugate(broadcast<TFLane>(entry.offset.rotation))};
        for (std::uint32_t i = 0u; i < entry.numTargets; ++i) {
            const ConstraintsTarget& target = unit.targets[entry.targetsFirst + i];
            targetOffsets[i] =
                toTransform(alongPath<TFLane, true>(unit, scratch, target.pathFirst, target.numPathSteps, beforePost));
        }
    }
    if (result == nullptr) {
        return;
    }
    const auto weightOf = [&unit, &entry](std::uint32_t i) { return TFLane{unit.targets[entry.targetsFirst + i].weight}; };
    Frame<TFLane> solved = originFrame<TFLane>();
    TFLane degenerate{};
    if (entry.type == ConstraintKind::Transform) {
        solveTransform<TFLane>(unit,
                               entry,
                               scratch,
                               scratch + unit.joints.size() * kLocalFloats * TFLane::size(),
                               weightOf,
                               &solved,
                               &degenerate);
    } else {
        solveAim<TFLane>(unit,
                         entry,
                         scratch,
                         weightOf,
                         broadcast<TFLane>(entry.neutral.translation),
                         &solved.rotation,
                         &degenerate);
    }
    solved.position = tdm::select(degenerate, neutralFrame.position, solved.position);
    solved.rotation = tdm::select(degenerate, neutralFrame.rotation, solved.rotation);
    *result = toTransform(solved);
}

template<typename TF256, typename TF128>
ConstraintsKernels kernelsWith() {
    static_assert((TF256::size() == 2ul * TF128::size()) || std::is_same<TF256, TF128>::value,
                  "the wide vector is two narrow ones, or the set's one vector");
    ConstraintsKernels kernels{};
    kernels.solve = &solve<TF256, TF128>;
    kernels.laneWidth = static_cast<Lane>(TF256::size());
    return kernels;
}

// A set's table over its 256- and 128-bit vectors on every set.
template<typename ISA>
struct ISAKernels {
    static ConstraintsKernels of() {
        return kernelsWith<typename ISA::TF256, typename ISA::TF128>();
    }
};

}  // namespace constraints

}  // namespace rl5
