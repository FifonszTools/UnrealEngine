// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/EulerConvention.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/TDM.h>

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace rbf {

// The first element of a lane vector; the scalar itself.
inline float firstElement(float value) {
    return value;
}

template<typename T>
float firstElement(const T& value) {
    alignas(T::alignment()) float elements[T::size()];
    value.alignedStore(elements);
    return elements[0];
}

// The quaternion of an Euler triple in the rig's unit over the element type `T`: `float`, or a kernel's tagged lane
// type with the triple in every element, through tdm's run-time sequence dispatch: `buildTables` converts a solver's
// pose targets once at compile.
template<typename T>
tdm::quat<T> quaternionOf(const float* angles, const EulerConvention& convention) {
    tdm::rad3<T> radians{};
    for (std::size_t i = 0ul; i < 3ul; ++i) {
        const T angle{angles[i]};
        radians[i] = convention.degrees ? tdm::rad<T>{tdm::deg<T>{angle}} : tdm::rad<T>{angle};
    }
    return tdm::quat<T>{radians, convention.sequence, convention.signs};
}

// Whether the metric's vector is the input vector as it is.
inline bool metricIsInput(const RBFSolver& solver) {
    return (solver.mapsMetric == 0u) && (solver.numMetrics == solver.numInputs);
}

// The metric's vector of an input vector that is not it as it is, a rotation metric's quaternions
// (`numMetrics` is four per quaternion), `rows` the solver's metric rows; `stride` is the distance between consecutive
// rows of both (1 for a contiguous vector, the lane width of a lane-major block). An Euler triple's quaternion is left
// at the identity for the caller to fill: the kernel over its lane vector, `buildTables` over `T`.
template<typename T>
void toMetricVector(const RBFSolver& solver, const std::uint16_t* rows, const float* inputs, float* metric, std::size_t stride) {
    for (std::size_t q = 0ul; q + 4ul <= solver.numMetrics; q += 4ul) {
        metric[q * stride] = 0.0f;
        metric[(q + 1ul) * stride] = 0.0f;
        metric[(q + 2ul) * stride] = 0.0f;
        metric[(q + 3ul) * stride] = 1.0f;
    }
    for (std::size_t i = 0ul; i < solver.numMetrics; ++i) {
        if (rows[i] != kNoRow) {
            metric[i * stride] = inputs[rows[i] * stride];
        }
    }
}

// The conversions below read and write a quaternion's components at `q[0]`, `q[stride]`, `q[2 * stride]`,
// `q[3 * stride]`.

// The swing of a rotation about Axis as RigLogic 4's SwingAngle metric holds it: the rotation
// times the inverse of its twist, negated (the scalar part is -sqrt(t^2 + w^2), never positive).
// At a half turn about an axis perpendicular to Axis (t and w both zero, the one zero divisor)
// the twist is the identity and the swing is the whole rotation, in the hemisphere the rotations
// short of the half turn (w > 0) converge to: the two other components negated, the scalar part
// -0; the rotations past it (w < 0) converge to the negation, the same rotation under the
// arc-length metric. RigLogic 4 divides by the zero there and answers NaN (infinities where t is
// not zero but its square underflowed): the "swing at a perpendicular half-turn" parity class.
template<typename TF, TwistAxis Axis>
inline void toSwing(float* q, std::size_t stride) {
    // dna3::TwistAxis counts X, Y, Z from 1.
    constexpr std::size_t along = static_cast<std::size_t>(Axis) - 1ul;
    constexpr std::size_t next = (along + 1ul) % 3ul;
    constexpr std::size_t last = (along + 2ul) % 3ul;
    const float t = q[along * stride];
    const float a = q[next * stride];
    const float b = q[last * stride];
    const float w = q[3ul * stride];
    const float magnitude = std::sqrt(t * t + w * w);
    q[3ul * stride] = -magnitude;
    q[along * stride] = 0.0f;
    if (magnitude == 0.0f) {
        q[last * stride] = -b;
        q[next * stride] = -a;
        return;
    }
    q[last * stride] = (w * b + t * a) / -magnitude;
    q[next * stride] = (w * a - t * b) / -magnitude;
}

// Keeps the twist about Axis only: the other two vector slots are zeroed and (twist, w)
// renormalized; a pure 180-degree swing about a perpendicular axis has no twist and reads as the
// identity.
template<typename TF, TwistAxis Axis>
inline void toTwist(float* q, std::size_t stride) {
    constexpr std::size_t twist = static_cast<std::size_t>(Axis) - 1ul;
    float& component = q[twist * stride];
    float& w = q[3ul * stride];
    q[((twist + 1ul) % 3ul) * stride] = 0.0f;
    q[((twist + 2ul) % 3ul) * stride] = 0.0f;
    const float magnitude = std::sqrt(component * component + w * w);
    if (magnitude == 0.0f) {
        component = 0.0f;
        w = 1.0f;
        return;
    }
    component /= magnitude;
    w /= magnitude;
}

// Angle form of a twist quaternion: slot 0 the unwound twist angle in [-pi, pi] radians, the other
// three zero, so a TwistAngle distance is |a - b| on angles (up to 2pi, as UE's
// RBFDistanceMetric::TwistAngle), not the arc length of the twist quaternions, which is
// sign-invariant and wraps at pi (targets at +120 and -120 degrees would sit 120 apart instead of
// 240). The seam at +-180 degrees is by design: without it +120 and -120 could not be told apart.
// The Twist module's twist angle is (-pi, pi]: the two differ at exactly -pi, each its oracle's.
template<typename TF>
inline void toTwistAngleForm(float* q, std::size_t stride) {
    constexpr float pi = static_cast<float>(tdm::pi());
    // One vector slot is non-zero after toTwist, so the sum is the twist component; 2 * atan2 lies
    // in (-2pi, 2pi] and one correction unwinds it.
    float angle = 2.0f * std::atan2(q[0] + q[stride] + q[2ul * stride], q[3ul * stride]);
    if (angle > pi) {
        angle -= 2.0f * pi;
    } else if (angle < -pi) {
        angle += 2.0f * pi;
    }
    q[0] = angle;
    q[stride] = 0.0f;
    q[2ul * stride] = 0.0f;
    q[3ul * stride] = 0.0f;
}

template<typename TF, TwistAxis Axis>
FORCE_INLINE void toMetricForm(RBFDistanceMethod method, float* values, std::size_t numRows, std::size_t stride) {
    const std::size_t numQuaternions = numRows / 4ul;
    if (method == RBFDistanceMethod::SwingAngle) {
        for (std::size_t q = 0ul; q < numQuaternions; ++q) {
            toSwing<TF, Axis>(values + q * 4ul * stride, stride);
        }
    } else if (method == RBFDistanceMethod::TwistAngle) {
        for (std::size_t q = 0ul; q < numQuaternions; ++q) {
            toTwist<TF, Axis>(values + q * 4ul * stride, stride);
            toTwistAngleForm<TF>(values + q * 4ul * stride, stride);
        }
    }
}

// A metric's vector (a pose or an input, `numRows` rows `stride` apart, quaternions four rows wide)
// into the metric's form in place: swing quaternions for SwingAngle, the angle form for TwistAngle,
// as it is otherwise.
template<typename TF>
FORCE_INLINE void toMetricForm(RBFDistanceMethod method, TwistAxis axis, float* values, std::size_t numRows, std::size_t stride) {
    switch (axis) {
    case TwistAxis::Y:
        toMetricForm<TF, TwistAxis::Y>(method, values, numRows, stride);
        break;
    case TwistAxis::Z:
        toMetricForm<TF, TwistAxis::Z>(method, values, numRows, stride);
        break;
    case TwistAxis::X:
    case TwistAxis::Invalid:
    default:
        toMetricForm<TF, TwistAxis::X>(method, values, numRows, stride);
        break;
    }
}

}  // namespace rbf

}  // namespace rl5
