// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3algo/Validation.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cmath>
#include <limits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

// Every finite magnitude lies below it: a scan bounded by it tests
// std::isfinite to the bit.
constexpr float kFiniteBound = std::numeric_limits<float>::infinity();

// `bound`: the magnitude a value stays below. A value below it is skipped;
// report(i) is called for each value the search stops at and answers
// whether the walk goes on: false ends the scan and is returned; a
// non-finite value ends the scan alone; after a finite one the bound
// becomes kFiniteBound, so only a non-finite value is still looked for. The
// search holds nothing but the index: one compare a value. `values` by
// reference: a copy of the view costs its caller's every call (measured,
// callgrind of validate).
template<class TReport>
bool scanBoundedFloats(const n2io::Buffer<const float>& values, float bound, TReport&& report) {
    const auto length = values.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        while (i < length && std::fabs(values[i]) < bound) {
            ++i;
        }
        if (i == length) {
            return true;
        }
        if (!report(i)) {
            return false;
        }
        if (!std::isfinite(values[i])) {
            return true;
        }
        bound = kFiniteBound;
    }
    return true;
}

// An ML network layer's float columns in order, each under its bound:
// report(field, column, i) answers as scanBoundedFloats's report, and a
// false ends the layer's scan: no later column is read.
template<class TLayer, class TReport>
void scanLayerColumns(const TLayer& layer, TReport&& report) {
    const auto scan = [&report](const char* field, const n2io::Buffer<const float>& column, float bound) {
        return scanBoundedFloats(column, bound, [&](n2io::LengthType i) { return report(field, column, i); });
    };
    N2IO_UNUSED(scan("activationParams", layer.activationParams(), kFiniteBound) &&
                scan("biases", layer.biases(), kHalfFloatInfinityFrom) &&
                scan("weights", layer.weights(), kHalfFloatInfinityFrom));
}

}  // namespace validation

}  // namespace dna3algo
