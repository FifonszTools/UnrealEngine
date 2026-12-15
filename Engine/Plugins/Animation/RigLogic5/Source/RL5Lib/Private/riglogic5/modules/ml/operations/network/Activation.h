// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <dna3/Types.h>

#include <cmath>
#include <cstddef>

namespace rl5 {

namespace ml {

// The activation F over one vector of biased sums, one specialisation per function so a block walk
// instantiated for F carries no branch: ReLU and LeakyReLU as masks (`params[0]` the slope), Tanh and
// Sigmoid through libm element by element, so a lane's value is the same whatever vector width carried
// it; Linear the sum. The layer's enum selects the instantiation once per layer (OneLaneKernel.h,
// LaneTileKernel.h).
template<dna3::MLActivationFunctionType F>
struct Activation {
    template<typename TFVec>
    static FORCE_INLINE TFVec apply(const float* /*unused*/, TFVec sum) {
        return sum;
    }
};

template<>
struct Activation<dna3::MLActivationFunctionType::ReLU> {
    template<typename TFVec>
    static FORCE_INLINE TFVec apply(const float* /*unused*/, TFVec sum) {
        const TFVec zero{};
        return trimd::andnot(sum < zero, sum);
    }
};

template<>
struct Activation<dna3::MLActivationFunctionType::LeakyReLU> {
    template<typename TFVec>
    static FORCE_INLINE TFVec apply(const float* params, TFVec sum) {
        const TFVec alpha{params[0]};
        const TFVec zero{};
        const TFVec mask = (sum < zero);
        const TFVec multiplied = (sum * alpha);
        return trimd::andnot(mask, sum) | (multiplied & mask);
    }
};

template<>
struct Activation<dna3::MLActivationFunctionType::Tanh> {
    template<typename TFVec>
    static FORCE_INLINE TFVec apply(const float* /*unused*/, TFVec sum) {
        alignas(TFVec::alignment()) float values[TFVec::size()];
        sum.alignedStore(values);
        for (std::size_t i = 0ul; i < TFVec::size(); ++i) {
            values[i] = std::tanh(values[i]);
        }
        sum.alignedLoad(values);
        return sum;
    }
};

template<>
struct Activation<dna3::MLActivationFunctionType::Sigmoid> {
    template<typename TFVec>
    static FORCE_INLINE TFVec apply(const float* /*unused*/, TFVec sum) {
        alignas(TFVec::alignment()) float values[TFVec::size()];
        sum.alignedStore(values);
        for (std::size_t i = 0ul; i < TFVec::size(); ++i) {
            values[i] = 1.0f / (1.0f + std::exp(-values[i]));
        }
        sum.alignedLoad(values);
        return sum;
    }
};

}  // namespace ml

}  // namespace rl5
