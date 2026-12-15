// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <cstdint>

namespace rl5 {

// The set bits of `word`, counted in registers: under gcc, std::bitset::count is a call into libgcc on an x86 build
// without POPCNT. The byte sums fold by shifts and adds, never a 64-bit multiply: cl 19.43 vectorizes a loop over
// one under /arch:AVX2 into vpmullq, an AVX-512 instruction.
inline std::uint32_t numSetBits(std::uint64_t word) {
    word -= (word >> 1u) & 0x5555555555555555ull;
    word = (word & 0x3333333333333333ull) + ((word >> 2u) & 0x3333333333333333ull);
    word = (word + (word >> 4u)) & 0x0F0F0F0F0F0F0F0Full;
    word += word >> 8u;
    word += word >> 16u;
    word += word >> 32u;
    return static_cast<std::uint32_t>(word & 0x7Full);
}

}  // namespace rl5
