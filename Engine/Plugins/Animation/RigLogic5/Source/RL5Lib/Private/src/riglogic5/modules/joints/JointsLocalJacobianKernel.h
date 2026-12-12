// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/modules/joints/JointsLocalJacobian.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/Macros.h"
#include "riglogic5/utils/RotationProduct.h"

#include <tdm/Ang.h>
#include <tdm/Quat.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace joints {

// A Linear group converting rotations: an added row's entries are its weights, read a column at a time through the
// group's own kernel with the rotations left as their Euler rows. A converted rotation's quad is tdm's conversion of
// the rig's sequence over the lane's Euler triple in radians, run here over the triple with its slopes, a float as
// the kernels compute it over the one-lane form TFLane, whose arm an instantiation is: a quad's entries are those
// slopes times the triple's weights.
template<typename TFLane>
Result differentiateConverted(const JointsComputeUnit& unit, const JointGroup& group, JointsLocalJacobian* out) {
    using EulerAngle = Dual<TFLane, 3ul>;
    JointsLocalJacobian& scratch = *out;
    const GroupView& view = group.view;
    const std::uint16_t* dense = unit.dense.data();
    const JointConversion& conversion = unit.conversion;
    unit.linear.oneLane(view, dense, dense, conversion, scratch.inputs.data(), scratch.values.data());
    const EulerAngle toRadians{conversion.toRadians};
    // A rotation's places in the write list, which are its present elements' rows (RotationPlaces).
    RotationPlaces stated{view};
    for (std::uint32_t q = 0u; q < view.rotations; ++q) {
        const std::uint32_t elements = elementsOf(view, q);
        std::uint32_t places[4];
        stated.next(q, elements, places);
        tdm::rad3<EulerAngle> angles{};
        for (std::size_t e = 0ul; e < 3ul; ++e) {
            const float angle = (((elements >> e) & 1u) == 0u) ? 0.0f : scratch.values[places[e]];
            angles[e] = tdm::rad<EulerAngle>{toRadians * EulerAngle::input(angle, e)};
        }
        const tdm::quat<EulerAngle> quad{angles, unit.rotationSequence, conversion.rotationSigns};
        const EulerAngle* components[4] = {&quad.x, &quad.y, &quad.z, &quad.w};
        float* slopes = scratch.quadSlopes.data() + 12ul * q;
        for (std::size_t k = 0ul; k < 4ul; ++k) {
            for (std::size_t e = 0ul; e < 3ul; ++e) {
                slopes[3ul * k + e] = components[k]->tangents[e];
            }
        }
        const float rotation[4] = {quad.x.value, quad.y.value, quad.z.value, quad.w.value};
        const Result multiplied = out->multiply(places[0], rotation);
        if (!multiplied) {
            return multiplied;
        }
    }
    GroupView unconverted = view;
    unconverted.rotations = 0u;
    const std::uint32_t walked = view.region.columns.size;
    for (std::uint32_t c = 0u; c < walked; ++c) {
        const auto column = static_cast<std::uint16_t>(c);
        unit.linear
            .oneLaneActive(unconverted, dense, dense, conversion, &column, 1u, scratch.ones.data(), scratch.weights.data());
        // The column's weights are the derivative of each read it sums.
        for (std::uint32_t read = c, next = secondReadOf(walked, group.view.numMergedPairs, c); read != kNoRead;
             read = next, next = kNoRead) {
            for (std::uint32_t i = 0u; i < group.numAdds; ++i) {
                if (scratch.weights[i] == 0.0f) {
                    continue;
                }
                const Result added = out->add(i, read, scratch.weights[i]);
                if (!added) {
                    return added;
                }
            }
            RotationPlaces weighedPlaces{view};
            for (std::uint32_t q = 0u; q < view.rotations; ++q) {
                const std::uint32_t elements = elementsOf(view, q);
                std::uint32_t places[4];
                weighedPlaces.next(q, elements, places);
                const float* slopes = scratch.quadSlopes.data() + 12ul * q;
                // A quad over a column none of its angles weighs is no entry, at any value.
                bool weighed = false;
                for (std::size_t e = 0ul; e < 3ul; ++e) {
                    weighed = weighed || ((((elements >> e) & 1u) != 0u) && (scratch.weights[places[e]] != 0.0f));
                }
                if (!weighed) {
                    continue;
                }
                for (std::uint32_t k = 0u; k < 4u; ++k) {
                    float slope = 0.0f;
                    for (std::size_t e = 0ul; e < 3ul; ++e) {
                        if (((elements >> e) & 1u) != 0u) {
                            slope += slopes[3ul * k + e] * scratch.weights[places[e]];
                        }
                    }
                    const Result added = out->add(places[k], read, slope);
                    if (!added) {
                        return added;
                    }
                }
            }
        }
    }
    return Status::Ok;
}

// One column's blend of a joint as the kernel forms it, over the column's weight with its slope: the lerp from the
// identity on the side of the stored delta's scalar part, which no input moves, times the reciprocal root of its
// squared length, the root itself. False where that length is none; a blend with a slope that is not finite is held
// at its value, with none.
template<typename TFLane>
FORCE_INLINE bool blendOf(const float* delta, float input, tdm::quat<Dual<TFLane, 1ul>>* blend) {
    using Weight = Dual<TFLane, 1ul>;
    const Weight weight = Weight::input(input, 0ul);
    const float bias = (delta[3] >= 0.0f) ? 1.0f : -1.0f;
    const Weight aws = Weight{bias} * (Weight{1.0f} - weight);
    tdm::quat<Weight> q{Weight{delta[0]} * weight,
                        Weight{delta[1]} * weight,
                        Weight{delta[2]} * weight,
                        Weight{delta[3]} * weight + aws};
    const Weight sum = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!hasLength(sum.value)) {
        return false;
    }
    const Weight reciprocal = Weight{1.0f} / tdm::element<Weight>::sqrt(sum);
    q.x *= reciprocal;
    q.y *= reciprocal;
    q.z *= reciprocal;
    q.w *= reciprocal;
    const bool sloped = isFinite(q.x) && isFinite(q.y) && isFinite(q.z) && isFinite(q.w);
    *blend = sloped ? q : held(q);
    return true;
}

// A Quaternion group's joint is the product of its columns' blends, each on the left of those before it. A
// quaternion rig's four rows are the product's components; an Euler rig's three are tdm's angles of it in the rig's
// sequence and unit, the arm its extraction takes at the lane's values. A joint with a blend of no length adds zeros
// in its rows' places and states zero; one with a blend held at its value adds zeros over that blend's column and
// states its product.
template<typename TFLane>
Result differentiateQuaternion(const JointsComputeUnit& unit,
                               const JointGroup& group,
                               bool quaternionRig,
                               JointsLocalJacobian* out) {
    using Weight = Dual<TFLane, 1ul>;
    JointsLocalJacobian& scratch = *out;
    const GroupView& view = group.view;
    const std::uint32_t columns = view.region.columns.size;
    const std::size_t rows = view.region.rows.size;
    const std::uint32_t span = quaternionRig ? 4u : 3u;
    for (std::uint32_t c = 0u; c < columns; ++c) {
        unit.quaternion.readColumn(view, c, scratch.deltas.data() + c * rows);
    }
    float* blends = scratch.blends.data();
    float* blended = scratch.blended.data();
    for (std::uint32_t j = 0u; j < rows / 4ul; ++j) {
        tdm::quat<TFLane> before{};
        std::uint32_t formed = 0u;
        for (; formed < columns; ++formed) {
            tdm::quat<Weight> blend{};
            if (!blendOf(scratch.deltas.data() + formed * rows + 4ul * j, scratch.inputs[formed], &blend)) {
                break;
            }
            const Weight* components[4] = {&blend.x, &blend.y, &blend.z, &blend.w};
            for (std::size_t k = 0ul; k < 4ul; ++k) {
                blends[8ul * formed + k] = components[k]->value;
                blends[8ul * formed + 4ul + k] = components[k]->tangents[0];
            }
            multiplyIn(blend, &before, blended + 4ul * formed);
        }
        const bool blendedWhole = (formed == columns);
        // An Euler rig holds no quad: a composing chunk adds its angles onto the slots, as its rows add.
        if (quaternionRig) {
            const float rotation[4] = {blendedWhole ? before.x.value() : 0.0f,
                                       blendedWhole ? before.y.value() : 0.0f,
                                       blendedWhole ? before.z.value() : 0.0f,
                                       blendedWhole ? before.w.value() : 0.0f};
            const Result stated = out->multiply(4u * j, rotation);
            if (!stated) {
                return stated;
            }
        }
        tdm::quat<TFLane> after{};
        for (std::uint32_t c = columns; c-- > 0u;) {
            float slopes[4] = {};
            if (blendedWhole) {
                const float* b = blends + 8ul * c;
                tdm::quat<Weight> blend = held<TFLane, 1ul>(b);
                blend.x.tangents[0] = b[4];
                blend.y.tangents[0] = b[5];
                blend.z.tangents[0] = b[6];
                blend.w.tangents[0] = b[7];
                const tdm::quat<Weight> joint = productOver(blend, blended + 4ul * c, &after);
                const Weight* components[4] = {&joint.x, &joint.y, &joint.z, &joint.w};
                for (std::size_t k = 0ul; k < 4ul; ++k) {
                    slopes[k] = components[k]->tangents[0];
                }
                if (!quaternionRig) {
                    const tdm::rad3<Weight> angles = joint.euler(unit.rotationSequence, unit.conversion.rotationSigns);
                    for (tdm::dim_t k = 0u; k < 3u; ++k) {
                        slopes[k] = unit.conversion.toUnit * angles[k].value.tangents[0];
                    }
                }
            }
            for (std::uint32_t k = 0u; k < span; ++k) {
                const Result added = out->add(span * j + k, c, slopes[k]);
                if (!added) {
                    return added;
                }
            }
        }
    }
    return Status::Ok;
}

// One arm's table over the scalar set's one-lane form.
template<typename ISA>
JacobianKernels jacobianKernelsOf() {
    using TFLane = trimd::LaneOf<typename ISA::TF128>;
    return JacobianKernels{&differentiateConverted<TFLane>, &differentiateQuaternion<TFLane>};
}

}  // namespace joints

}  // namespace rl5
