// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/types/Aliases.h"

#include <cstdint>

namespace rl5 {

inline JointAttribute attributeAt(JointAttribute first, std::uint8_t component) {
    return static_cast<JointAttribute>(static_cast<std::uint8_t>(first) + component);
}

inline bool isQuaternionFamily(JointAttribute attribute) {
    return (attribute >= JointAttribute::QuaternionX) && (attribute <= JointAttribute::QuaternionW);
}

inline bool isEulerFamily(JointAttribute attribute) {
    return (attribute >= JointAttribute::EulerX) && (attribute <= JointAttribute::EulerZ);
}

// A rotation in either representation.
inline bool isRotationFamily(JointAttribute attribute) {
    return (attribute >= JointAttribute::EulerX) && (attribute <= JointAttribute::QuaternionW);
}

// Component of a rotation attribute within its family.
inline std::uint8_t componentOf(JointAttribute attribute) {
    const JointAttribute first = isEulerFamily(attribute) ? JointAttribute::EulerX : JointAttribute::QuaternionX;
    return static_cast<std::uint8_t>(static_cast<std::uint8_t>(attribute) - static_cast<std::uint8_t>(first));
}

}  // namespace rl5
