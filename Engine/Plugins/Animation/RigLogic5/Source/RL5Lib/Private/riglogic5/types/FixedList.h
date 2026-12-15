// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/types/Aliases.h"

#include <array>
#include <cassert>
#include <cstddef>

namespace rl5 {

// At most TCapacity values in the order they were pushed, held in place: no allocation. A push past TCapacity is a
// defect (a guard: the holder states its capacity from what it counts), dropped, never written.
template<class T, std::size_t TCapacity>
class FixedList {
public:
    static constexpr std::size_t kCapacity = TCapacity;

    FixedList() :
        length{} {
    }

    void push_back(const T& value) {
        assert(length < TCapacity);
        if (length < TCapacity) {
            values[length] = value;
            ++length;
        }
    }

    void clear() {
        length = 0u;
    }

    std::size_t size() const {
        return length;
    }

    bool empty() const {
        return length == 0u;
    }

    const T* data() const {
        return values.data();
    }

    T* begin() {
        return values.data();
    }

    T* end() {
        return values.data() + length;
    }

    const T* begin() const {
        return values.data();
    }

    const T* end() const {
        return values.data() + length;
    }

    const T& operator[](std::size_t index) const {
        return values[index];
    }

    ConstArrayView<T> view() const {
        return ConstArrayView<T>{values.data(), length};
    }

private:
    std::array<T, TCapacity> values;
    std::size_t length;
};

}  // namespace rl5
