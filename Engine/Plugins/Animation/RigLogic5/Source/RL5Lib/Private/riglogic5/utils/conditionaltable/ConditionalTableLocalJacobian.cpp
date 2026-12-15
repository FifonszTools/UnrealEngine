// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The model region of the table's one-lane kernel, whose sum each sum here repeats term for term under BandEnd::Taken:
// a sum on a bound of the clamp there is on it here.
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

#include "riglogic5/utils/conditionaltable/ConditionalTableLocalJacobian.h"

#include "riglogic5/utils/DerivativePolicy.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace rl5 {

ConditionalTableLocalJacobian::ConditionalTableLocalJacobian(std::size_t numOutputs, MemoryResource* memRes) :
    LocalJacobian{memRes},
    sums{numOutputs, 0.0f, memRes} {
}

ConditionalTableLocalJacobian::~ConditionalTableLocalJacobian() = default;

namespace {

// A band as a BandEnd reads it.
struct ClosedBand {
    static bool holds(float from, float in, float to) {
        return (from <= in) && (in <= to);
    }
};

struct UpperOpenBand {
    static bool holds(float from, float in, float to) {
        return (from <= in) && (in < to);
    }
};

struct LowerOpenBand {
    static bool holds(float from, float in, float to) {
        return (from < in) && (in <= to);
    }
};

// The walk of the lane whose inputs stand at `in`, over the sums `out` holds at zero, inlined at each use: under a
// constant `clampSlope` it carries no judgement of it. Under Keep no sum is taken: only a clamp that holds reads one.
template<typename TBand>
FORCE_INLINE Result differentiateBands(const ConditionalTable& table,
                                       const float* in,
                                       const Slot* inputSlots,
                                       Lane laneStride,
                                       ClampSlope clampSlope,
                                       ConditionalTableLocalJacobian* out) {
    const std::uint16_t* inputIndices = table.inputIndices.data();
    const std::uint16_t* outputIndices = table.outputIndices.data();
    const std::uint16_t* intervalsRemaining = table.intervalsRemaining.data();
    const float* fromValues = table.fromValues.data();
    const float* toValues = table.toValues.data();
    const float* slopeValues = table.slopeValues.data();
    const float* cutValues = table.cutValues.data();
    const std::uint16_t numRows = table.getNumRows();
    float* sums = out->sums.data();
    const bool keeps = (clampSlope == ClampSlope::Keep);
    if (!keeps) {
        for (std::uint16_t row = {}; row < numRows; ++row) {
            const float inValue = in[static_cast<std::size_t>(inputSlots[inputIndices[row]]) * laneStride];
            if (TBand::holds(fromValues[row], inValue, toValues[row])) {
                sums[outputIndices[row]] += (slopeValues[row] * inValue + cutValues[row]);
                row = static_cast<std::uint16_t>(row + intervalsRemaining[row]);
            }
        }
    }
    // The first row the walk looks at again, past the intervals a taken row leaves out.
    std::uint32_t next = 0u;
    for (std::uint16_t row = {}; row < numRows; ++row) {
        const float inValue = in[static_cast<std::size_t>(inputSlots[inputIndices[row]]) * laneStride];
        float slope = 0.0f;
        if ((row >= next) && TBand::holds(fromValues[row], inValue, toValues[row])) {
            const float sum = sums[outputIndices[row]];
            if (keeps || !((sum < 0.0f) || (sum > 1.0f))) {
                slope = slopeValues[row];
            }
            next = static_cast<std::uint32_t>(row) + intervalsRemaining[row] + 1u;
        }
        const Result added = out->add(outputIndices[row], inputIndices[row], slope);
        if (!added) {
            return added;
        }
    }
    return Status::Ok;
}

// Every policy but {Zero, Taken}, out of line and handed the options that told it.
RL5_NOINLINE Result differentiateUnderPolicy(const ConditionalTable& table,
                                             const float* in,
                                             const Slot* inputSlots,
                                             Lane laneStride,
                                             DerivativeOptions options,
                                             ConditionalTableLocalJacobian* out) {
    assert(((options.clampSlope == ClampSlope::Zero) || (options.clampSlope == ClampSlope::Keep)) &&
           ((options.bandEnd == BandEnd::UpperOpen) || (options.bandEnd == BandEnd::LowerOpen) ||
            (policyOf(options) == policyOf(ClampSlope::Keep, BandEnd::Taken))));
    if (policyOf(options) == policyOf(ClampSlope::Keep, BandEnd::Taken)) {
        return differentiateBands<ClosedBand>(table, in, inputSlots, laneStride, ClampSlope::Keep, out);
    }
    if (options.bandEnd == BandEnd::UpperOpen) {
        return differentiateBands<UpperOpenBand>(table, in, inputSlots, laneStride, options.clampSlope, out);
    }
    return differentiateBands<LowerOpenBand>(table, in, inputSlots, laneStride, options.clampSlope, out);
}

}  // namespace

Result differentiateLane(const ConditionalTable& table,
                         const float* inputs,
                         const Slot* inputSlots,
                         Lane laneStride,
                         Lane lane,
                         ConditionalTableLocalJacobian* out) {
    std::fill_n(out->sums.data(), table.getNumOutputs(), 0.0f);
    const DerivativeOptions& options = out->options();
    // {Zero, Taken}, the default, is told first and walked here under its constants, alone in this function, the sums
    // zeroed ahead of the read. A measured exception to one dispatch ahead of one walk: counted in the instructions of
    // one Differentiator::differentiate call (lower is better) on AnimatedMap requests over the raw controls of
    // rig5bf663, rigdd3bab and rig76ecec, that dispatch is above the closed walk with no policy to tell, and this form
    // at or below it, under Zero and under Keep.
    if (policyOf(options) == policyOf(ClampSlope::Zero, BandEnd::Taken)) {
        return differentiateBands<ClosedBand>(table, inputs + lane, inputSlots, laneStride, ClampSlope::Zero, out);
    }
    return differentiateUnderPolicy(table, inputs + lane, inputSlots, laneStride, options, out);
}

}  // namespace rl5

TRIMD_PRECISE_FP_END
