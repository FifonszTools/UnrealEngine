// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/types/Aliases.h"

#include <algorithm>
#include <cstdint>

namespace rl5 {

// The connected components of `numElements` items under `unite`, each named by its smallest member.
class Components {
public:
    Components(std::uint32_t numElements, MemoryResource* memRes) :
        parent{numElements, 0u, memRes} {
        for (std::uint32_t i = 0u; i < numElements; ++i) {
            parent[i] = i;
        }
    }

    std::uint32_t rootOf(std::uint32_t item) {
        while (parent[item] != item) {
            parent[item] = parent[parent[item]];
            item = parent[item];
        }
        return item;
    }

    void unite(std::uint32_t a, std::uint32_t b) {
        a = rootOf(a);
        b = rootOf(b);
        if (a != b) {
            parent[std::max(a, b)] = std::min(a, b);
        }
    }

private:
    Vector<std::uint32_t> parent;
};

}  // namespace rl5
