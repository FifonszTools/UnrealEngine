// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

// A half float's value: every one is a float exactly; a NaN keeps its sign and payload, quieted.
// Integer code but one exact product (a subnormal's mantissa by 2^-24, no subnormal float in it), free of branches so a
// loop over it vectorizes; internal linkage: a unit of each instruction set holds a copy of its own, never one COMDAT.
static inline float halfToFloat(std::uint16_t half) {
    const std::uint32_t magnitude = half & 0x7FFFu;
    // Each mask all ones where the half is of its class, else zero: the classes are selected without a branch.
    const std::uint32_t special = 0u - static_cast<std::uint32_t>(magnitude >= 0x7C00u);
    const std::uint32_t nan = 0u - static_cast<std::uint32_t>(magnitude > 0x7C00u);
    const std::uint32_t subnormal = 0u - static_cast<std::uint32_t>(magnitude < 0x400u);
    const std::uint32_t normal = ((magnitude << 13u) + 0x38000000u + (special & 0x38000000u)) | (nan & 0x00400000u);
    const float scaled = static_cast<float>(static_cast<std::int32_t>(magnitude)) * 5.9604644775390625e-8f;
    std::uint32_t scaledBits = 0u;
    std::memcpy(&scaledBits, &scaled, sizeof(scaledBits));
    const std::uint32_t bits = (normal & ~subnormal) | (scaledBits & subnormal) | ((half & 0x8000u) << 16u);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct FloatArray {
    DefaultInitVector<float> fp32;
    DefaultInitVector<std::uint16_t> fp16;

    explicit FloatArray(MemoryResource* memRes) :
        fp32{memRes},
        fp16{memRes} {
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, float>::value, T*>::type data() {
        return fp32.data();
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, std::uint16_t>::value, T*>::type data() {
        return fp16.data();
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, float>::value, const T*>::type data() const {
        return fp32.data();
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, std::uint16_t>::value, const T*>::type data() const {
        return fp16.data();
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, float>::value, std::size_t>::type size() const {
        return fp32.size();
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, std::uint16_t>::value, std::size_t>::type size() const {
        return fp16.size();
    }

    // `newSize` values of an empty array: the first `overwritten` of them as allocated, for the caller to write before any
    // read, the rest zero.
    template<typename T>
    typename std::enable_if<std::is_same<T, float>::value, void>::type resize(std::size_t newSize,
                                                                              std::size_t overwritten = 0ul) {
        resizeOf(&fp32, newSize, overwritten);
    }

    template<typename T>
    typename std::enable_if<std::is_same<T, std::uint16_t>::value, void>::type resize(std::size_t newSize,
                                                                                      std::size_t overwritten = 0ul) {
        resizeOf(&fp16, newSize, overwritten);
    }

private:
    template<typename TVector>
    static void resizeOf(TVector* values, std::size_t newSize, std::size_t overwritten) {
        assert(values->empty() && (overwritten <= newSize));
        values->resize(newSize);
        if (newSize != overwritten) {
            std::memset(values->data() + overwritten, 0, (newSize - overwritten) * sizeof(typename TVector::value_type));
        }
    }
};

}  // namespace rl5
