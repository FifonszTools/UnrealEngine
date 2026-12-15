// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Wire-angle <-> radian bridging: the wire stores Euler components as plain
// floats in the Descriptor's rotationMeasure; tdm's rotation math wants rad3.
// An Invalid unit reads as Degree - the source formats' convention.

#include <dna3/DNA.h>

#include <tdm/Ang.h>
#include <tdm/Types.h>
#include <tdm/Vec.h>

namespace dna3algo {
namespace impl {

inline float toRadians(float value, dna3::RotationMeasure unit) {
    return unit == dna3::RotationMeasure::Radian ? value : tdm::radians(value);
}

inline float fromRadians(float value, dna3::RotationMeasure unit) {
    return unit == dna3::RotationMeasure::Radian ? value : tdm::degrees(value);
}

inline tdm::frad3 toRadians(const tdm::fvec3& euler, dna3::RotationMeasure unit) {
    return tdm::frad3{tdm::frad{toRadians(euler.values[0], unit)},
                      tdm::frad{toRadians(euler.values[1], unit)},
                      tdm::frad{toRadians(euler.values[2], unit)}};
}

inline tdm::fvec3 fromRadians(const tdm::frad3& euler, dna3::RotationMeasure unit) {
    return tdm::fvec3{fromRadians(euler.values[0].value, unit),
                      fromRadians(euler.values[1].value, unit),
                      fromRadians(euler.values[2].value, unit)};
}

}  // namespace impl
}  // namespace dna3algo
