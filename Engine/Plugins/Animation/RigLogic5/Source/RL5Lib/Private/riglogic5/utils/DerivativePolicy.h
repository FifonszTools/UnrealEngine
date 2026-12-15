// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Modules.h"

#include <cstdint>
#include <cstring>

namespace rl5 {

// The options as one number, their two bytes: two policies compare, and one is told, in one comparison, which costs
// a conditional table's walk under gcc-11 fewer instructions than a comparison of each member. The assertion fails the
// build when the options outgrow the number.
inline std::uint16_t policyOf(const DerivativeOptions& options) {
    static_assert(sizeof(DerivativeOptions) == sizeof(std::uint16_t), "DerivativeOptions is two bytes, none of them padding");
    std::uint16_t policy;
    std::memcpy(&policy, &options, sizeof(policy));
    return policy;
}

inline std::uint16_t policyOf(ClampSlope clampSlope, BandEnd bandEnd) {
    DerivativeOptions options;
    options.clampSlope = clampSlope;
    options.bandEnd = bandEnd;
    return policyOf(options);
}

}  // namespace rl5
