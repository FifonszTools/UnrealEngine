// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingLaneKernel.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingLocalJacobian.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/RotationProduct.h"

#include <tdm/Ang.h>
#include <tdm/Computations.h>
#include <tdm/Quat.h>

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace twistswing {

// The squared length of the driver's component along the twist axis with its scalar part, which tdm's twist
// normalizes by.
template<typename TElement>
float twistLength2(const tdm::quat<TElement>& driver, tdm::dim_t axis) {
    const float along = ((axis == 0u) ? driver.x : ((axis == 1u) ? driver.y : driver.z)).value;
    return along * along + driver.w.value * driver.w.value;
}

// The rotation family the Transform slots hold, the kernels' own split: the element the rotations are differentiated
// over, a float as the kernel computes it with a slope per slot of the driver, how the driver is gathered over it,
// whether a squared length the forms divide by or take the reciprocal root of is one, and the rows an output takes
// of the rotation an entry composes onto it.
//
// An Euler rig's driver is tdm's conversion of the rig's sequence over the lane's three angles, of unit length, and
// no length of it is judged: where its twist component and scalar part both vanish tdm reads the identity for the
// twist, a constant arm. An entry adds angles in the rig's unit onto its outputs' slots: the rows are of those angles
// and add onto a co-writer's as the angles do.
template<typename TFLane>
struct EulerRows {
    using Element = Dual<TFLane, 3ul>;

    static bool hasLength(float /*unused*/) {
        return true;
    }

    static tdm::quat<Element>
    driverOf(const TwistSwingComputeUnit& unit, const float* transforms, const Slot* slots, Lane lane, Lane stride) {
        const Element toRadians{unit.angleScale};
        tdm::rad3<Element> angles{};
        for (std::size_t k = 0ul; k < 3ul; ++k) {
            const float angle = transforms[address(slots[k], lane, stride)];
            angles[k] = tdm::rad<Element>{toRadians * Element::input(angle, k)};
        }
        return tdm::quat<Element>{angles, unit.convention.sequence, unit.convention.signs};
    }

    // The rotation about `axis` by `factor` times `theta` is that angle under the axis's sign on the axis's slot alone.
    static Result addAbout(const TwistSwingComputeUnit& unit,
                           const Slot* output,
                           const Slot* driver,
                           tdm::dim_t axis,
                           float factor,
                           const Element& theta,
                           LocalJacobian* out) {
        const tdm::rot_sign& signs = unit.convention.signs;
        const tdm::rot_dir sign = (axis == 0u) ? signs.x : ((axis == 1u) ? signs.y : signs.z);
        return addRow(unit, output[axis], driver, Element{factor * static_cast<float>(sign)} * theta, out);
    }

    // tdm's angles of the rotation in the rig's sequence, the arm its extraction takes at the lane's values.
    static Result add(const TwistSwingComputeUnit& unit,
                      const Slot* output,
                      const Slot* driver,
                      const tdm::quat<Element>& rotation,
                      LocalJacobian* out) {
        const tdm::rad3<Element> angles = rotation.euler(unit.convention.sequence, unit.convention.signs);
        for (tdm::dim_t c = 0u; c < 3u; ++c) {
            const Result added = addRow(unit, output[c], driver, angles[c].value, out);
            if (!added) {
                return added;
            }
        }
        return Status::Ok;
    }

    static Result
    addRow(const TwistSwingComputeUnit& unit, Slot output, const Slot* driver, const Element& angle, LocalJacobian* out) {
        const std::uint32_t row = out->row(AddressSpace::Transform, output);
        for (std::size_t k = 0ul; k < 3ul; ++k) {
            const Result added =
                out->add(row, out->column(AddressSpace::Transform, driver[k]), unit.unitScale * angle.tangents[k]);
            if (!added) {
                return added;
            }
        }
        return Status::Ok;
    }
};

// A quaternion rig's driver is the lane's four stored components as they are, of any length, so the squared lengths
// its forms divide by are judged. An entry multiplies its rotation into its outputs' quads: the rows are of that
// rotation's four components, and the rotation is stated.
template<typename TFLane>
struct QuaternionRows {
    using Element = Dual<TFLane, 4ul>;

    static bool hasLength(float length2) {
        return rl5::hasLength(length2);
    }

    static tdm::quat<Element>
    driverOf(const TwistSwingComputeUnit& /*unused*/, const float* transforms, const Slot* slots, Lane lane, Lane stride) {
        Element components[4];
        for (std::size_t k = 0ul; k < 4ul; ++k) {
            components[k] = Element::input(transforms[address(slots[k], lane, stride)], k);
        }
        return tdm::quat<Element>{components[0], components[1], components[2], components[3]};
    }

    // tdm's rotation about `axis` by `factor` times `theta`: its component along the axis and its scalar part are all
    // that moves, over the driver's two the twist angle reads.
    static Result addAbout(const TwistSwingComputeUnit& /*unused*/,
                           const Slot* output,
                           const Slot* driver,
                           tdm::dim_t axis,
                           float factor,
                           const Element& theta,
                           LocalJacobian* out) {
        const std::size_t moving[2] = {axis, 3ul};
        return addRows(output, driver, tdm::rotation_about(axis, tdm::rad<Element>{Element{factor} * theta}), moving, 2ul, out);
    }

    static Result add(const TwistSwingComputeUnit& /*unused*/,
                      const Slot* output,
                      const Slot* driver,
                      const tdm::quat<Element>& rotation,
                      LocalJacobian* out) {
        const std::size_t every[4] = {0ul, 1ul, 2ul, 3ul};
        return addRows(output, driver, rotation, every, 4ul, out);
    }

    // The quad's components `places` over the driver's components `places`.
    static Result addRows(const Slot* output,
                          const Slot* driver,
                          const tdm::quat<Element>& rotation,
                          const std::size_t* places,
                          std::size_t numPlaces,
                          LocalJacobian* out) {
        const Element* components[4] = {&rotation.x, &rotation.y, &rotation.z, &rotation.w};
        bool number = true;
        bool sloped = true;
        for (std::size_t k = 0ul; k < 4ul; ++k) {
            number = number && std::isfinite(components[k]->value);
            sloped = sloped && isFinite(*components[k]);
        }
        const std::uint32_t row = out->row(AddressSpace::Transform, output[0]);
        for (std::size_t r = 0ul; r < numPlaces; ++r) {
            const Element& component = *components[places[r]];
            for (std::size_t c = 0ul; c < numPlaces; ++c) {
                const float slope = sloped ? component.tangents[places[c]] : 0.0f;
                const Result added = out->add(row + static_cast<std::uint32_t>(places[r]),
                                              out->column(AddressSpace::Transform, driver[places[c]]),
                                              slope);
                if (!added) {
                    return added;
                }
            }
        }
        const float stated[4] = {number ? rotation.x.value : 0.0f,
                                 number ? rotation.y.value : 0.0f,
                                 number ? rotation.z.value : 0.0f,
                                 number ? rotation.w.value : 0.0f};
        return out->multiply(row, stated);
    }
};

// An output composes the rotation about the twist axis by direction (1 - w) theta, w the weight of theta's sign as
// the kernel selects it, zero taking the positive one: over the driver that factor times the twist angle's slopes,
// tdm's own, the same on either side of the seam at a half turn, where the rotation a quaternion rig multiplies in is
// the one of the side the angle read. Without the length the twist normalizes by the angle is held as read.
template<class TRows>
Result twistRows(const TwistComputeUnit& unit,
                 const TwistSwingChunk& chunk,
                 const float* transforms,
                 Lane stride,
                 Lane lane,
                 LocalJacobian* out) {
    using Element = typename TRows::Element;
    const Slot* slots = unit.slots.data();
    const TwistSwingEntry* entries = unit.entries.data() + chunk.entriesFirst;
    for (std::uint32_t e = 0u; e < chunk.numEntries; ++e) {
        const TwistSwingEntry& entry = entries[e];
        const tdm::dim_t axis = axisIndex(entry.axis);
        const Slot* driver = slots + entry.driverSlots;
        const tdm::quat<Element> rotation = TRows::driverOf(unit, transforms, driver, lane, stride);
        const Element turned = tdm::twist_angle(rotation, axis).value;
        const Element theta = TRows::hasLength(twistLength2(rotation, axis)) ? turned : Element{turned.value};
        const bool positive = theta.value >= 0.0f;
        const float direction = (entry.form == dna3::BlendType::CounterRotation) ? -1.0f : 1.0f;
        const dna3::TwistWeight* weights = unit.weights.data() + entry.outputsFirst;
        for (std::size_t i = 0ul; i < entry.numOutputs; ++i) {
            const float weight = positive ? weights[i].positive : weights[i].negative;
            const Result added = TRows::addAbout(unit,
                                                 slots + entry.outputSlots + i * unit.rotationSpan,
                                                 driver,
                                                 axis,
                                                 direction * (1.0f - weight),
                                                 theta,
                                                 out);
            if (!added) {
                return added;
            }
        }
    }
    return Status::Ok;
}

// An output composes inverse(twist) inverse(swing)^(1 - w), or swing^(1 - w): tdm's twist, product, inverse and power
// over the driver, so each arm is the one tdm takes at the lane's values: the power's hemisphere and its linear arm
// next to the identity, and off the unit sphere the arms a quaternion rig's driver of another length takes there.
// Without the length the twist normalizes by or, under the counter-rotation, the swing's, which the inverse divides
// by, the rotation is held as composed.
template<class TRows>
Result swingRows(const SwingComputeUnit& unit,
                 const TwistSwingChunk& chunk,
                 const float* transforms,
                 Lane stride,
                 Lane lane,
                 LocalJacobian* out) {
    using Element = typename TRows::Element;
    using Rotation = tdm::quat<Element>;
    const Slot* slots = unit.slots.data();
    const TwistSwingEntry* entries = unit.entries.data() + chunk.entriesFirst;
    for (std::uint32_t e = 0u; e < chunk.numEntries; ++e) {
        const TwistSwingEntry& entry = entries[e];
        const tdm::dim_t axis = axisIndex(entry.axis);
        const Slot* driver = slots + entry.driverSlots;
        const Rotation rotation = TRows::driverOf(unit, transforms, driver, lane, stride);
        const Rotation invTwist = tdm::conjugate(tdm::twist(rotation, axis));
        const Rotation swing = rotation * invTwist;
        const Rotation invSwing = tdm::inverse(swing);
        const bool counterRotation = (entry.form == dna3::BlendType::CounterRotation);
        const bool lengthless =
            !TRows::hasLength(twistLength2(rotation, axis)) || (counterRotation && !TRows::hasLength(swing.length2().value));
        const float* weights = unit.weights.data() + entry.outputsFirst;
        for (std::size_t i = 0ul; i < entry.numOutputs; ++i) {
            const Element fraction{1.0f - weights[i]};
            const Rotation composed = counterRotation ? (invTwist * tdm::pow(invSwing, fraction)) : tdm::pow(swing, fraction);
            const Result added = TRows::add(unit,
                                            slots + entry.outputSlots + i * unit.rotationSpan,
                                            driver,
                                            lengthless ? held(composed) : composed,
                                            out);
            if (!added) {
                return added;
            }
        }
    }
    return Status::Ok;
}

// One arm's table over the rotation family `rotationType`, the rows the kernels above take as TRows.
template<typename ISA>
JacobianKernels jacobianKernelsOf(RotationType rotationType) {
    using TFLane = trimd::LaneOf<typename ISA::TF128>;
    JacobianKernels kernels{};
    if (rotationType == RotationType::EulerAngles) {
        kernels.twist = &twistRows<EulerRows<TFLane>>;
        kernels.swing = &swingRows<EulerRows<TFLane>>;
    } else {
        kernels.twist = &twistRows<QuaternionRows<TFLane>>;
        kernels.swing = &swingRows<QuaternionRows<TFLane>>;
    }
    return kernels;
}

}  // namespace twistswing

}  // namespace rl5
