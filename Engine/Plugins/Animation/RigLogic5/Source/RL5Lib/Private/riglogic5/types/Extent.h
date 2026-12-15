// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <cstdint>

namespace rl5 {

struct Extent {
    std::uint32_t rows;
    std::uint32_t cols;

    std::uint32_t size() const {
        return rows * cols;
    }
};

}  // namespace rl5
