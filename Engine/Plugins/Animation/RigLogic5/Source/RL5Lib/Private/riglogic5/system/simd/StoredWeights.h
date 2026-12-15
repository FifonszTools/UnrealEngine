// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

// What a lane kernel broadcasts of a storage's value type T: `Rows` four consecutive weights from a column's row (a
// last block's run on past its column), `at` one.
// Floats are read where they are stored; half floats are converted at the load by the set's 128-bit vector TF128,
// each to the float it is exactly, the value the one-lane kernels' block loads compute with.
template<typename T, typename TF128>
struct StoredWeights;

template<typename TF128>
struct StoredWeights<float, TF128> {
    using value_type = float;

    struct Rows {
        FORCE_INLINE explicit Rows(const float* source) :
            values{source} {
        }

        FORCE_INLINE float operator[](std::size_t row) const {
            return values[row];
        }

        const float* values;
    };

    static FORCE_INLINE float at(const float* source) {
        return *source;
    }
};

template<typename TF128>
struct StoredWeights<std::uint16_t, TF128> {
    using value_type = std::uint16_t;

    static_assert(TF128::size() == 4ul, "the converted weights are the 128-bit vector's four lanes");

    struct Rows {
        FORCE_INLINE explicit Rows(const std::uint16_t* source) {
            TF128::fromUnalignedSource(source).alignedStore(values);
        }

        FORCE_INLINE float operator[](std::size_t row) const {
            return values[row];
        }

        alignas(TF128::alignment()) float values[4];
    };

    // The four-weight load over the half zero extended to its eight bytes, the half first as the little-endian sets
    // lay it: nothing past the stored half is read, and the vector's single-half load, which gcc 11.1 and 11.2
    // miscompile on x86, is spared.
    static FORCE_INLINE float at(const std::uint16_t* source) {
        const std::uint64_t extended = *source;
        std::uint16_t halves[4];
        std::memcpy(halves, &extended, sizeof(halves));
        return Rows{halves}[0];
    }
};

}  // namespace rl5
