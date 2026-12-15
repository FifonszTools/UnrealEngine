// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingKernels.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/LaneComponents.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Ang.h>
#include <tdm/Computations.h>
#include <tdm/Quat.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <type_traits>

namespace rl5 {

namespace twistswing {

// dna3 counts the axes from one; tdm's are the vector's indices.
inline tdm::dim_t axisIndex(dna3::TwistAxis axis) {
    return static_cast<tdm::dim_t>(static_cast<unsigned>(axis) - 1u);
}

// The twist angle and the rotation about an axis: tdm's forms over a lane vector, and over the one-lane lane
// (`width == 1`) scalar forms with libm's atan2, sin and cos and a branch where tdm selects. Measured at one element
// (cl /O2 /arch:AVX, the build's TDM knobs): tdm's twist_angle over the one-lane lane 17.2 ns against 6.7 for the
// scalar form (fastatan2 over the lane 37.7 ns, libm's atan2 21.4, the knob's polynomial costing what it saves only
// across a vector's elements); rotation_about and the quaternion product read alike (9.9 and 2.5 ns). On a body rig the
// one-lane Twist and Swing steps read 0.4 us with the scalar forms and 0.8 us over tdm's lane forms, the whole rig
// 5-10 percent slower at one lane; the vector forms read 30-55 percent faster than the scalar forms at 64 lanes. The
// power of a rotation takes tdm's pow in both lane forms, where the twist angle and the rotation about an axis take
// the scalar forms.
template<typename TF>
FORCE_INLINE TF twistAngleOf(const tdm::quat<TF>& driver, tdm::dim_t axis, std::false_type /*oneLane*/) {
    return tdm::twist_angle(driver, axis).value;
}

template<typename TF>
FORCE_INLINE TF twistAngleOf(const tdm::quat<TF>& driver, tdm::dim_t axis, std::true_type /*oneLane*/) {
    const float component = ((axis == 0u) ? driver.x : ((axis == 1u) ? driver.y : driver.z)).value();
    const float w = driver.w.value();
    if ((component == 0.0f) && (w == 0.0f)) {
        return TF{};
    }
    constexpr float pi = static_cast<float>(tdm::pi());
    float theta = 2.0f * std::atan2(component, w);
    if (theta > pi) {
        theta -= 2.0f * pi;
    } else if (theta <= -pi) {
        theta += 2.0f * pi;
    }
    return TF{theta};
}

template<typename TF>
FORCE_INLINE tdm::quat<TF> rotationAboutOf(tdm::dim_t axis, const TF& angle, std::false_type /*oneLane*/) {
    return tdm::rotation_about(axis, tdm::rad<TF>{angle});
}

template<typename TF>
FORCE_INLINE tdm::quat<TF> rotationAboutOf(tdm::dim_t axis, const TF& angle, std::true_type /*oneLane*/) {
    const float s = std::sin(0.5f * angle.value());
    const TF zero{};
    return tdm::quat<TF>{(axis == 0u) ? TF{s} : zero,
                         (axis == 1u) ? TF{s} : zero,
                         (axis == 2u) ? TF{s} : zero,
                         TF{std::cos(0.5f * angle.value())}};
}

// The rotation family the Transform slots hold, a kernel's compile-time choice: how the `numLanes` lanes' rotations at
// `slots` are gathered as quaternions, one per element and the identity past `numLanes`, and how a rotation is composed
// onto them. Quaternion slots are left-multiplied, the order RigLogic 4's quaternion writers compose in; a rotation
// about one axis alone composes as a quaternion.
struct QuaternionRotations {
    template<typename TF>
    static FORCE_INLINE tdm::quat<TF> gather(TF /*unused*/,
                                             const TwistSwingComputeUnit& /*unused*/,
                                             const float* transforms,
                                             const Slot* slots,
                                             const Lane* lanes,
                                             std::size_t numLanes,
                                             Lane stride) {
        return {gatherComponent<TF>(transforms, slots[0], lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
                gatherComponent<TF>(transforms, slots[1], lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
                gatherComponent<TF>(transforms, slots[2], lanes, numLanes, stride, 0.0f, OneLane<TF>{}),
                gatherComponent<TF>(transforms, slots[3], lanes, numLanes, stride, 1.0f, OneLane<TF>{})};
    }

    template<typename TF>
    static FORCE_INLINE void compose(const TwistSwingComputeUnit& unit,
                                     float* transforms,
                                     const Slot* slots,
                                     const Lane* lanes,
                                     std::size_t numLanes,
                                     Lane stride,
                                     const tdm::quat<TF>& rotation) {
        const tdm::quat<TF> composed = rotation * gather(TF{}, unit, transforms, slots, lanes, numLanes, stride);
        scatterComponent<TF>(transforms, slots[0], lanes, numLanes, stride, composed.x);
        scatterComponent<TF>(transforms, slots[1], lanes, numLanes, stride, composed.y);
        scatterComponent<TF>(transforms, slots[2], lanes, numLanes, stride, composed.z);
        scatterComponent<TF>(transforms, slots[3], lanes, numLanes, stride, composed.w);
    }

    template<typename TF>
    static FORCE_INLINE void composeAbout(const TwistSwingComputeUnit& unit,
                                          float* transforms,
                                          const Slot* slots,
                                          const Lane* lanes,
                                          std::size_t numLanes,
                                          Lane stride,
                                          dna3::TwistAxis axis,
                                          const TF& angle) {
        compose(unit, transforms, slots, lanes, numLanes, stride, rotationAboutOf<TF>(axisIndex(axis), angle, OneLane<TF>{}));
    }
};

// Euler slots of the sequence Order, the angles in the rig's unit: gathered through tdm's conversion of that sequence over
// the lane vector, a rotation composed as its angles in the sequence added onto the slots, a rotation about one axis alone as
// that axis's angle (its sign, the rig's unit) added and nothing on the other two. The vector widths take `gather` and
// `compose` out of line, one body per vector and sequence, so a block kernel is instantiated per sequence without its
// conversion inlined into each; the one-lane lane inlines them: the gather and a compose per output out of line read the
// Cortex-A57's one-lane Euler Swing step 1.0-3.3 percent and its one-lane Twist step 0.9-3.3 percent slower (a body rig,
// LOD 0-2, clang 18), the wide blocks within their spread.
template<tdm::rot_seq Order>
struct EulerRotations {
    template<typename TF>
    static FORCE_INLINE tdm::quat<TF> gather(TF /*unused*/,
                                             const TwistSwingComputeUnit& unit,
                                             const float* transforms,
                                             const Slot* slots,
                                             const Lane* lanes,
                                             std::size_t numLanes,
                                             Lane stride) {
        return gather(TF{}, unit, transforms, slots, lanes, numLanes, stride, OneLane<TF>{});
    }

    template<typename TF>
    static FORCE_INLINE void compose(const TwistSwingComputeUnit& unit,
                                     float* transforms,
                                     const Slot* slots,
                                     const Lane* lanes,
                                     std::size_t numLanes,
                                     Lane stride,
                                     const tdm::quat<TF>& rotation) {
        compose(unit, transforms, slots, lanes, numLanes, stride, rotation, OneLane<TF>{});
    }

    template<typename TF>
    static FORCE_INLINE tdm::quat<TF> gather(TF /*unused*/,
                                             const TwistSwingComputeUnit& unit,
                                             const float* transforms,
                                             const Slot* slots,
                                             const Lane* lanes,
                                             std::size_t numLanes,
                                             Lane stride,
                                             std::true_type /*inlined*/) {
        const TF toRadians{unit.angleScale};
        const tdm::rad3<TF> angles{
            tdm::rad<TF>{toRadians * gatherComponent<TF>(transforms, slots[0], lanes, numLanes, stride, 0.0f, OneLane<TF>{})},
            tdm::rad<TF>{toRadians * gatherComponent<TF>(transforms, slots[1], lanes, numLanes, stride, 0.0f, OneLane<TF>{})},
            tdm::rad<TF>{toRadians * gatherComponent<TF>(transforms, slots[2], lanes, numLanes, stride, 0.0f, OneLane<TF>{})}};
        return tdm::quat<TF>::template from_euler<Order>(angles, unit.convention.signs);
    }

    template<typename TF>
    static RL5_NOINLINE tdm::quat<TF> gather(TF /*unused*/,
                                             const TwistSwingComputeUnit& unit,
                                             const float* transforms,
                                             const Slot* slots,
                                             const Lane* lanes,
                                             std::size_t numLanes,
                                             Lane stride,
                                             std::false_type /*inlined*/) {
        return gather(TF{}, unit, transforms, slots, lanes, numLanes, stride, std::true_type{});
    }

    template<typename TF>
    static FORCE_INLINE void compose(const TwistSwingComputeUnit& unit,
                                     float* transforms,
                                     const Slot* slots,
                                     const Lane* lanes,
                                     std::size_t numLanes,
                                     Lane stride,
                                     const tdm::quat<TF>& rotation,
                                     std::true_type /*inlined*/) {
        const tdm::rad3<TF> angles = rotation.template euler<Order>(unit.convention.signs);
        const TF toUnit{unit.unitScale};
        for (tdm::dim_t c = 0u; c < 3u; ++c) {
            accumulateComponent<TF>(transforms, slots[c], lanes, numLanes, stride, toUnit * angles[c].value);
        }
    }

    template<typename TF>
    static RL5_NOINLINE void compose(const TwistSwingComputeUnit& unit,
                                     float* transforms,
                                     const Slot* slots,
                                     const Lane* lanes,
                                     std::size_t numLanes,
                                     Lane stride,
                                     const tdm::quat<TF>& rotation,
                                     std::false_type /*inlined*/) {
        compose(unit, transforms, slots, lanes, numLanes, stride, rotation, std::true_type{});
    }

    template<typename TF>
    static FORCE_INLINE void composeAbout(const TwistSwingComputeUnit& unit,
                                          float* transforms,
                                          const Slot* slots,
                                          const Lane* lanes,
                                          std::size_t numLanes,
                                          Lane stride,
                                          dna3::TwistAxis axis,
                                          const TF& angle) {
        const tdm::dim_t index = axisIndex(axis);
        const tdm::rot_sign& signs = unit.convention.signs;
        const tdm::rot_dir direction = (index == 0u) ? signs.x : ((index == 1u) ? signs.y : signs.z);
        const TF toUnit{unit.unitScale};
        accumulateComponent<TF>(transforms,
                                slots[index],
                                lanes,
                                numLanes,
                                stride,
                                toUnit * (angle * TF{static_cast<float>(direction)}));
    }
};

// base^(1 - w) for base = inverse(twist) or twist is the rotation about the twist axis by -(1 - w) theta or
// (1 - w) theta, theta the driver's twist angle: the analytic law, one angle per output, the weight per lane the
// sign of theta picks. Out of line: the table's entry stays a light loop over the entries and their blocks, the
// vector bodies of the three widths behind it; TRotations is the slots' family above.
template<typename TF, class TRotations>
RL5_NOINLINE void twistBlock(const TwistComputeUnit& unit,
                             const TwistSwingEntry& entry,
                             float* transforms,
                             Lane stride,
                             const Lane* lanes,
                             std::size_t numLanes) {
    const Slot* slots = unit.slots.data();
    const tdm::quat<TF> driver = TRotations::gather(TF{}, unit, transforms, slots + entry.driverSlots, lanes, numLanes, stride);
    const TF theta = twistAngleOf<TF>(driver, axisIndex(entry.axis), OneLane<TF>{});
    const TF positive = theta >= TF{};
    const TF direction{(entry.form == dna3::BlendType::CounterRotation) ? -1.0f : 1.0f};
    const TF one{1.0f};
    const std::size_t span = unit.rotationSpan;
    const dna3::TwistWeight* weights = unit.weights.data() + entry.outputsFirst;
    for (std::size_t i = 0ul; i < entry.numOutputs; ++i) {
        const TF weight = select(positive, TF{weights[i].positive}, TF{weights[i].negative});
        TRotations::composeAbout(unit,
                                 transforms,
                                 slots + entry.outputSlots + i * span,
                                 lanes,
                                 numLanes,
                                 stride,
                                 entry.axis,
                                 direction * (one - weight) * theta);
    }
}

// The swing is the driver with its twist removed; under CounterRotation an output receives inverse(twist) times
// inverse(swing)^(1 - w), under Direct swing^(1 - w), the power along the shorter arc as slerp to the identity
// walks it.
template<typename TF, class TRotations>
RL5_NOINLINE void swingBlock(const SwingComputeUnit& unit,
                             const TwistSwingEntry& entry,
                             float* transforms,
                             Lane stride,
                             const Lane* lanes,
                             std::size_t numLanes) {
    const Slot* slots = unit.slots.data();
    const tdm::quat<TF> driver = TRotations::gather(TF{}, unit, transforms, slots + entry.driverSlots, lanes, numLanes, stride);
    const tdm::quat<TF> invTwist = tdm::conjugate(tdm::twist(driver, axisIndex(entry.axis)));
    const tdm::quat<TF> swing = driver * invTwist;
    const bool counterRotation = (entry.form == dna3::BlendType::CounterRotation);
    const tdm::quat<TF> invSwing = tdm::inverse(swing);
    const TF one{1.0f};
    const std::size_t span = unit.rotationSpan;
    const float* weights = unit.weights.data() + entry.outputsFirst;
    for (std::size_t i = 0ul; i < entry.numOutputs; ++i) {
        TRotations::compose(unit,
                            transforms,
                            slots + entry.outputSlots + i * span,
                            lanes,
                            numLanes,
                            stride,
                            counterRotation ? invTwist * tdm::pow(invSwing, one - TF{weights[i]})
                                            : tdm::pow(swing, one - TF{weights[i]}));
    }
}

// One chunk's entries, each over the step's listed lanes: blocks of up to eight lanes on the wide vector while more
// than TF128::size() remain, a tail of two to TF128::size() on the narrow one, one lane on the narrow vector's
// one-lane lane of the same tag (`trimd::LaneOf`), whose twist angle and rotation about an axis take the scalar
// forms above. Where the wide vector is the narrow one (`OneVector`) a block of eight is two narrow blocks, the
// second one of a lone lane where the count leaves one, so a lane lands in the form it takes on the 8-wide sets
// (the vector form's and the one-lane lane's bits differ within the declared class).
//
//   8 entries e0..e7, 10 listed lanes [0 1 2 3 4 6 7 8 9 10], AVX (TF256 8 wide, TF128 4 wide):
//     e0: block [0 1 2 3 4 6 7 8] on TF256, tail [9 10] on TF128 (numLanes 2 of 4, the spare elements the identity)
//     e1 .. e7: the same two blocks
//   one listed lane [0]: e0 .. e7 on trimd::LaneOf<TF128>
template<typename TF256, typename TF128, bool OneVector, class TUnit, class TBlock>
FORCE_INLINE void walkEntries(const TUnit& unit,
                              const TwistSwingChunk& chunk,
                              float* transforms,
                              Lane stride,
                              const Lane* lanes,
                              std::size_t numLanes,
                              TBlock block) {
    using TFLane = trimd::LaneOf<TF128>;
    constexpr std::size_t wide = 2ul * TF128::size();
    const TwistSwingEntry* entries = unit.entries.data() + chunk.entriesFirst;
    for (std::uint32_t e = 0u; e < chunk.numEntries; ++e) {
        const TwistSwingEntry& entry = entries[e];
        std::size_t done = 0ul;
        while ((numLanes - done) > TF128::size()) {
            const std::size_t taken = std::min(wide, numLanes - done);
            if (OneVector) {
                const std::size_t first = std::min(TF128::size(), taken);
                block(TF128{}, unit, entry, transforms, stride, lanes + done, first);
                if (taken > first) {
                    block(TF128{}, unit, entry, transforms, stride, lanes + done + first, taken - first);
                }
            } else {
                block(TF256{}, unit, entry, transforms, stride, lanes + done, taken);
            }
            done += taken;
        }
        if ((numLanes - done) > 1ul) {
            block(TF128{}, unit, entry, transforms, stride, lanes + done, numLanes - done);
        } else if ((numLanes - done) == 1ul) {
            block(TFLane{}, unit, entry, transforms, stride, lanes + done, 1ul);
        }
    }
}

template<class TRotations>
struct TwistBlock {
    template<typename TF>
    void operator()(TF /*unused*/,
                    const TwistComputeUnit& unit,
                    const TwistSwingEntry& entry,
                    float* transforms,
                    Lane stride,
                    const Lane* lanes,
                    std::size_t numLanes) const {
        twistBlock<TF, TRotations>(unit, entry, transforms, stride, lanes, numLanes);
    }
};

template<class TRotations>
struct SwingBlock {
    template<typename TF>
    void operator()(TF /*unused*/,
                    const SwingComputeUnit& unit,
                    const TwistSwingEntry& entry,
                    float* transforms,
                    Lane stride,
                    const Lane* lanes,
                    std::size_t numLanes) const {
        swingBlock<TF, TRotations>(unit, entry, transforms, stride, lanes, numLanes);
    }
};

template<typename TF256, typename TF128, class TRotations>
void twist(const TwistComputeUnit& unit,
           const TwistSwingChunk& chunk,
           float* transforms,
           Lane stride,
           const Lane* lanes,
           std::size_t numLanes) {
    walkEntries<TF256, TF128, std::is_same<TF256, TF128>::value>(unit,
                                                                 chunk,
                                                                 transforms,
                                                                 stride,
                                                                 lanes,
                                                                 numLanes,
                                                                 TwistBlock<TRotations>{});
}

template<typename TF256, typename TF128, class TRotations>
void swing(const SwingComputeUnit& unit,
           const TwistSwingChunk& chunk,
           float* transforms,
           Lane stride,
           const Lane* lanes,
           std::size_t numLanes) {
    walkEntries<TF256, TF128, std::is_same<TF256, TF128>::value>(unit,
                                                                 chunk,
                                                                 transforms,
                                                                 stride,
                                                                 lanes,
                                                                 numLanes,
                                                                 SwingBlock<TRotations>{});
}

template<typename TF256, typename TF128, class TRotations>
TwistSwingKernels kernelsWith() {
    static_assert((TF256::size() == 2ul * TF128::size()) || std::is_same<TF256, TF128>::value,
                  "the wide vector is two narrow ones, or the narrow one itself");
    TwistSwingKernels kernels{};
    kernels.twist = &twist<TF256, TF128, TRotations>;
    kernels.swing = &swing<TF256, TF128, TRotations>;
    return kernels;
}

// The six RL5_BUILD_WITH_*_ROTATION_ORDER toggles are the cases, an instruction set TU instantiating them for its
// vectors: quaternion slots convert nothing and take no sequence; an Euler rig of a sequence the build left out gets
// the empty table.
template<typename TF256, typename TF128>
TwistSwingKernels kernelsOf(RotationType rotationType, tdm::rot_seq sequence) {
    if (rotationType == RotationType::Quaternions) {
        return kernelsWith<TF256, TF128, QuaternionRotations>();
    }
#ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xyz) {
        return kernelsWith<TF256, TF128, EulerRotations<tdm::rot_seq::xyz>>();
    }
#endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xzy) {
        return kernelsWith<TF256, TF128, EulerRotations<tdm::rot_seq::xzy>>();
    }
#endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yxz) {
        return kernelsWith<TF256, TF128, EulerRotations<tdm::rot_seq::yxz>>();
    }
#endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yzx) {
        return kernelsWith<TF256, TF128, EulerRotations<tdm::rot_seq::yzx>>();
    }
#endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zxy) {
        return kernelsWith<TF256, TF128, EulerRotations<tdm::rot_seq::zxy>>();
    }
#endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zyx) {
        return kernelsWith<TF256, TF128, EulerRotations<tdm::rot_seq::zyx>>();
    }
#endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
#if !defined(RL5_BUILD_WITH_XYZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_XZY_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_ZYX_ROTATION_ORDER)
    RL5_UNUSED(sequence);
#endif
    return TwistSwingKernels{};
}

// A set's table over its 256- and 128-bit vectors on every set.
template<typename ISA>
struct ISAKernels {
    static TwistSwingKernels of(RotationType rotationType, tdm::rot_seq sequence) {
        return kernelsOf<typename ISA::TF256, typename ISA::TF128>(rotationType, sequence);
    }
};

}  // namespace twistswing

}  // namespace rl5
