// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace rl5 {

namespace rbf {

// The solve is a template over the vector type TF of the instantiating TU and a layout Form. PoseForm
// runs every per-pose operation on TF::size() consecutive poses of one lane's input (`poseStride`, a
// multiple of TF::size(), entries of scratch per table; no output depends on the padding past
// `numPoses`). LaneForm runs it on the TF::size() lanes of one lane vector at once, every buffer
// lane-major (`[i * TF::size() + lane]`, `numPoses * TF::size()` entries of scratch). Both keep the
// scalar form's operation order per pose and lane, so every result is bit-identical to it;
// transcendentals have no vector form and run per pose and lane. Only the normalization differs in
// algorithm between the forms.
//
// A solver of 3 poses with a 2-row metric, TF 4 wide (poseStride 4), one lane: the pose form reads
// one input row broadcast against a target row's four poses and writes the four distances at once.
//
//   targets (row-major, poseStride 4)     input (one lane)    distances[t] = sqrt(sum_r (target - input)^2)
//   row 0: t0 t1 t2 pad                   row 0: x            [d0 d1 d2 pad]   one TF op per row, 2 ops
//   row 1: t0 t1 t2 pad                   row 1: y
//
// The same solver in the lane form, TF 4 wide over lanes a..d: every buffer is lane-major, row r of
// the input is the vector of its four lanes, and pose t's distances for the four lanes are one vector.
//
//   inputs (lane-major)                   distances (lane-major)
//   row 0: xa xb xc xd                    t0: d0a d0b d0c d0d   one TF op per (row, pose), 6 ops
//   row 1: ya yb yc yd                    t1: d1a d1b d1c d1d
//                                         t2: d2a d2b d2c d2d

// A Form's `target(row, t)` is the vector of pose t of a table row, `input(vector, r)` the vector
// of row r of the input, `kWidth` the lanes one input holds, `at(t)` the scratch index of pose t, `kStep` the poses one iteration
// covers up to `bound`, `numDistances` the scratch entries of a table, `numScalars` those that hold a
// pose.
template<typename TF>
struct PoseForm {
    static constexpr std::size_t kWidth = 1ul;
    static constexpr std::size_t kStep = TF::size();
    static constexpr bool kLaneMajor = false;

    static TF target(const float* row, std::size_t t) {
        return TF::fromAlignedSource(row + t);
    }

    static TF input(const float* vector, std::size_t r) {
        return TF{vector[r]};
    }

    static std::size_t at(std::size_t t) {
        return t;
    }

    static std::size_t bound(const RBFSolver& solver) {
        return solver.poseStride;
    }

    static std::size_t numDistances(const RBFSolver& solver) {
        return solver.poseStride;
    }

    static std::size_t numScalars(const RBFSolver& solver) {
        return solver.numPoses;
    }
};

template<typename TF>
struct LaneForm {
    static constexpr std::size_t kWidth = TF::size();
    static constexpr std::size_t kStep = 1ul;
    static constexpr bool kLaneMajor = true;

    static TF target(const float* row, std::size_t t) {
        return TF{row[t]};
    }

    static TF input(const float* vector, std::size_t r) {
        return TF::fromAlignedSource(vector + r * kWidth);
    }

    static std::size_t at(std::size_t t) {
        return t * kWidth;
    }

    static std::size_t bound(const RBFSolver& solver) {
        return solver.numPoses;
    }

    static std::size_t numDistances(const RBFSolver& solver) {
        return solver.numPoses * kWidth;
    }

    static std::size_t numScalars(const RBFSolver& solver) {
        return solver.numPoses * kWidth;
    }
};

// Whether any of `length` floats is no number, counted with no way out, so that a compiler takes several at a time.
FORCE_INLINE bool holdsNoNumber(const float* values, std::size_t length) {
    std::size_t noNumber = 0ul;
    for (std::size_t i = 0ul; i < length; ++i) {
        noNumber += isNoNumber(values[i]) ? 1ul : 0ul;
    }
    return noNumber != 0ul;
}

// The distances of every lane whose metric's vector of `numMetrics` holds no number, no number.
template<typename Form>
RL5_NOINLINE void markLanesOfNoNumber(const RBFSolver& solver, const float* input, float* distances) {
    for (std::size_t lane = 0ul; lane < Form::kWidth; ++lane) {
        bool noNumber = false;
        for (std::size_t r = 0ul; r < solver.numMetrics; ++r) {
            noNumber = noNumber || isNoNumber(input[r * Form::kWidth + lane]);
        }
        for (std::size_t t = 0ul; noNumber && (t < solver.numPoses); ++t) {
            distances[Form::at(t) + lane] = std::numeric_limits<float>::quiet_NaN();
        }
    }
}

// `Distance` writes the distances of the metric's vector `input` to every pose of `targets` into
// `distances`; `chords` is scratch of the same length.
template<typename TF, RBFDistanceMethod Method, typename Form>
struct Distance;

template<typename TF, typename Form>
struct Distance<TF, RBFDistanceMethod::Euclidean, Form> {
    static void compute(const RBFSolver& solver, const float* targets, const float* input, float* distances, float* /*unused*/) {
        const std::size_t numMetrics = solver.numMetrics;
        const std::size_t poseStride = solver.poseStride;
        const std::size_t bound = Form::bound(solver);
        for (std::size_t t = 0ul; t < bound; t += Form::kStep) {
            TF sum{};
            for (std::size_t r = 0ul; r < numMetrics; ++r) {
                const TF difference = Form::target(targets + r * poseStride, t) - Form::input(input, r);
                sum += difference * difference;
            }
            sum.alignedStore(distances + Form::at(t));
        }
        const std::size_t numScalars = Form::numScalars(solver);
        for (std::size_t i = 0ul; i < numScalars; ++i) {
            distances[i] = std::sqrt(distances[i]);
        }
    }
};

// The arc length between unit quaternions, squared and summed over the quaternions of the row;
// SwingAngle rows arrive as swing quaternions and take this metric. The arc is 4 asin(c / 2) of the
// chord c from the pose to the nearer of the input and its negation, one rotation: the chord of two
// equal quaternions is exactly zero and keeps its relative precision down to it, where a cosine of
// their dot moves by 7e-4 rad per float step of the dot. A quaternion is measured as it is held,
// never renormalized: one off unit length by e reads an arc off by under 3 e, the half chord is cut
// at a half turn's (so no arc exceeds pi and a zero quaternion is 2 pi / 3 from a unit one, zero
// from another), and a NaN, judged on the bits of the input, stays NaN.
template<typename TF, typename Form>
struct Distance<TF, RBFDistanceMethod::Quaternion, Form> {
    static void compute(const RBFSolver& solver, const float* targets, const float* input, float* distances, float* chords) {
        const std::size_t numQuaternions = solver.numMetrics / 4ul;
        const std::size_t poseStride = solver.poseStride;
        const std::size_t bound = Form::bound(solver);
        const std::size_t numScalars = Form::numScalars(solver);
        const TF quarter{0.25f};
        const TF halfTurn{0.70710678f};
        std::fill(distances, distances + Form::numDistances(solver), 0.0f);
        for (std::size_t q = 0ul; q < numQuaternions; ++q) {
            const float* rows = targets + q * 4ul * poseStride;
            const TF x = Form::input(input, q * 4ul);
            const TF y = Form::input(input, q * 4ul + 1ul);
            const TF z = Form::input(input, q * 4ul + 2ul);
            const TF w = Form::input(input, q * 4ul + 3ul);
            for (std::size_t t = 0ul; t < bound; t += Form::kStep) {
                const TF tx = Form::target(rows, t);
                const TF ty = Form::target(rows + poseStride, t);
                const TF tz = Form::target(rows + 2ul * poseStride, t);
                const TF tw = Form::target(rows + 3ul * poseStride, t);
                TF apart = (tx - x) * (tx - x);
                apart += (ty - y) * (ty - y);
                apart += (tz - z) * (tz - z);
                apart += (tw - w) * (tw - w);
                TF opposed = (tx + x) * (tx + x);
                opposed += (ty + y) * (ty + y);
                opposed += (tz + z) * (tz + z);
                opposed += (tw + w) * (tw + w);
                min(halfTurn, sqrt(quarter * min(apart, opposed))).alignedStore(chords + Form::at(t));
            }
            // The loops over a transcendental stay scalar: MSVC's auto-vectorizer would call its
            // vector math library, whose exp and asin are not the scalar functions' to the bit.
#if defined(_MSC_VER) && !defined(__clang__)
    #pragma loop(no_vector)
#endif
            for (std::size_t i = 0ul; i < numScalars; ++i) {
                const float arc = 4.0f * std::asin(chords[i]);
                distances[i] += arc * arc;
            }
        }
        for (std::size_t i = 0ul; i < numScalars; ++i) {
            distances[i] = std::sqrt(distances[i]);
        }
        if (holdsNoNumber(input, solver.numMetrics * Form::kWidth)) {
            markLanesOfNoNumber<Form>(solver, input, distances);
        }
    }
};

template<typename TF, typename Form>
struct Distance<TF, RBFDistanceMethod::TwistAngle, Form> {
    static void compute(const RBFSolver& solver, const float* targets, const float* input, float* distances, float* /*unused*/) {
        const std::size_t numQuaternions = solver.numMetrics / 4ul;
        const std::size_t poseStride = solver.poseStride;
        const std::size_t bound = Form::bound(solver);
        for (std::size_t t = 0ul; t < bound; t += Form::kStep) {
            TF sum{};
            for (std::size_t q = 0ul; q < numQuaternions; ++q) {
                const TF difference = Form::target(targets + q * 4ul * poseStride, t) - Form::input(input, q * 4ul);
                sum += difference * difference;
            }
            sum.alignedStore(distances + Form::at(t));
        }
        const std::size_t numScalars = Form::numScalars(solver);
        for (std::size_t i = 0ul; i < numScalars; ++i) {
            distances[i] = std::sqrt(distances[i]);
        }
    }
};

// One whole-array pass per solve, so the switch runs once outside every loop.
template<typename TF, typename Form>
inline void computeDistances(const RBFSolver& solver, const float* targets, const float* input, float* distances, float* chords) {
    switch (solver.distanceMethod) {
    case RBFDistanceMethod::Euclidean:
        Distance<TF, RBFDistanceMethod::Euclidean, Form>::compute(solver, targets, input, distances, chords);
        break;
    case RBFDistanceMethod::Quaternion:
    case RBFDistanceMethod::SwingAngle:
        Distance<TF, RBFDistanceMethod::Quaternion, Form>::compute(solver, targets, input, distances, chords);
        break;
    case RBFDistanceMethod::TwistAngle:
        Distance<TF, RBFDistanceMethod::TwistAngle, Form>::compute(solver, targets, input, distances, chords);
        break;
    case RBFDistanceMethod::Invalid:
    default:
        std::fill(distances, distances + Form::numDistances(solver), 0.0f);
        break;
    }
}

// The kernel weight of every distance in place over `numWeights` entries (a multiple of TF::size()), the
// transcendental kernels over the first `numScalars` only (the pose form's padding gets none).
template<typename TF, RBFFunctionType Function>
struct Weight;

template<typename TF>
struct Weight<TF, RBFFunctionType::Linear> {
    static void apply(float* weights, std::size_t numWeights, std::size_t /*unused*/, const RBFSolver& solver) {
        const TF one{1.0f};
        const TF zero{};
        const TF radius{solver.radius};
        for (std::size_t t = 0ul; t < numWeights; t += TF::size()) {
            const TF value = one - (TF::fromAlignedSource(weights + t) / radius);
            (value & (value > zero)).alignedStore(weights + t);
        }
    }
};

template<typename TF>
struct Weight<TF, RBFFunctionType::Cubic> {
    static void apply(float* weights, std::size_t numWeights, std::size_t /*unused*/, const RBFSolver& solver) {
        const TF one{1.0f};
        const TF zero{};
        const TF radius{solver.radius};
        for (std::size_t t = 0ul; t < numWeights; t += TF::size()) {
            const TF ratio = TF::fromAlignedSource(weights + t) / radius;
            const TF value = one - (ratio * (ratio * ratio));
            (value & (value > zero)).alignedStore(weights + t);
        }
    }
};

template<typename TF>
struct Weight<TF, RBFFunctionType::Quintic> {
    static void apply(float* weights, std::size_t numWeights, std::size_t /*unused*/, const RBFSolver& solver) {
        const TF one{1.0f};
        const TF zero{};
        const TF radius{solver.radius};
        for (std::size_t t = 0ul; t < numWeights; t += TF::size()) {
            const TF ratio = TF::fromAlignedSource(weights + t) / radius;
            const TF value = one - (ratio * (ratio * (ratio * (ratio * ratio))));
            (value & (value > zero)).alignedStore(weights + t);
        }
    }
};

template<typename TF>
struct Weight<TF, RBFFunctionType::Gaussian> {
    static void apply(float* weights, std::size_t /*unused*/, std::size_t numScalars, const RBFSolver& solver) {
#if defined(_MSC_VER) && !defined(__clang__)
    #pragma loop(no_vector)
#endif
        for (std::size_t t = 0ul; t < numScalars; ++t) {
            weights[t] = std::exp(-weights[t] / solver.radiusSquared);
        }
    }
};

template<typename TF>
struct Weight<TF, RBFFunctionType::Exponential> {
    static void apply(float* weights, std::size_t /*unused*/, std::size_t numScalars, const RBFSolver& solver) {
#if defined(_MSC_VER) && !defined(__clang__)
    #pragma loop(no_vector)
#endif
        for (std::size_t t = 0ul; t < numScalars; ++t) {
            weights[t] = std::exp(-2.0f * weights[t] / solver.radius);
        }
    }
};

template<typename TF>
inline void applyWeights(const RBFSolver& solver, float* weights, std::size_t numWeights, std::size_t numScalars) {
    switch (solver.weightFunction) {
    case RBFFunctionType::Gaussian:
        Weight<TF, RBFFunctionType::Gaussian>::apply(weights, numWeights, numScalars, solver);
        break;
    case RBFFunctionType::Exponential:
        Weight<TF, RBFFunctionType::Exponential>::apply(weights, numWeights, numScalars, solver);
        break;
    case RBFFunctionType::Linear:
        Weight<TF, RBFFunctionType::Linear>::apply(weights, numWeights, numScalars, solver);
        break;
    case RBFFunctionType::Cubic:
        Weight<TF, RBFFunctionType::Cubic>::apply(weights, numWeights, numScalars, solver);
        break;
    case RBFFunctionType::Quintic:
        Weight<TF, RBFFunctionType::Quintic>::apply(weights, numWeights, numScalars, solver);
        break;
    case RBFFunctionType::Invalid:
    default:
        std::fill(weights, weights + numWeights, 0.0f);
        break;
    }
}

// Clamped to [0, 1] as std::min(std::max(sum, 0), 1) clamps: a NaN stays NaN.
template<typename TF>
inline TF clampedToUnit(const TF& sum) {
    const TF zero{};
    const TF one{1.0f};
    const TF positive = andnot(sum < zero, sum);
    const TF above = one < positive;
    return (above & one) | andnot(above, positive);
}

// The Interpolative output weights: the coefficient rows times the kernel weights, clamped.
template<typename TF, typename Form>
inline void interpolate(const RBFSolver& solver, const float* coefficients, const float* weights, float* outputWeights) {
    const std::size_t numPoses = solver.numPoses;
    const std::size_t poseStride = solver.poseStride;
    const std::size_t bound = Form::bound(solver);
    for (std::size_t t = 0ul; t < bound; t += Form::kStep) {
        TF sum{};
        for (std::size_t j = 0ul; j < numPoses; ++j) {
            sum += Form::target(coefficients + j * poseStride, t) * Form::input(weights, j);
        }
        clampedToUnit(sum).alignedStore(outputWeights + Form::at(t));
    }
}

// A positive sum of weights under the smallest normal float is normalized in units of the smallest subnormal, 2^-149:
// no weight is negative, so each is subnormal or zero and the sign the bits drop is positive: the bits of each, as a
// float, are its value in those units, exact. The quotients come out finite, each w / s rounded twice, the bits the lift
// of any power of two answers, with no reciprocal that overflows and no constant a fast floating point model may cancel.
// Every form decides the lift on the sum: the overflowed reciprocal is an infinity only where rounded to nearest or
// upward, and gcc 13 compiles its comparison with the largest float away. That one lane and many answer the same bits
// under a directed mode is what the tests hold on the compilers that build them, no more.
FORCE_INLINE float inSubnormalUnits(float subnormal) {
    std::uint32_t bits;
    std::memcpy(&bits, &subnormal, sizeof(bits));
    return static_cast<float>(bits & 0x7FFFFFFFu);
}

// Every output weight times the ratio and its pose's scale, those not above the threshold cut to zero.
template<typename TF>
FORCE_INLINE void scaleAndCutOff(const RBFSolver& solver, const float* scales, float* outputWeights, float normalizationRatio) {
    const TF ratio{normalizationRatio};
    const TF threshold{solver.weightThreshold};
    for (std::size_t t = 0ul; t < solver.poseStride; t += TF::size()) {
        const TF weight = (TF::fromAlignedSource(outputWeights + t) * ratio) * TF::fromAlignedSource(scales + t);
        (weight & (weight > threshold)).alignedStore(outputWeights + t);
    }
}

// The pose form's normalization by a lifted sum. Out of line and never returning into the solve, whose own code
// stays that of a normal sum: inlined, the lift costs the AVX one-lane pass 2.3 percent of its instructions on a
// body rig (gcc 11).
template<typename TF>
RL5_NOINLINE void normalizeLiftedAndCutOff(const RBFSolver& solver, const float* scales, float* outputWeights, float sumWeight) {
    for (std::size_t t = 0ul; t < solver.poseStride; ++t) {
        outputWeights[t] = inSubnormalUnits(outputWeights[t]);
    }
    scaleAndCutOff<TF>(solver, scales, outputWeights, 1.0f / inSubnormalUnits(sumWeight));
}

// Normalizes the output weights by their sum when it exceeds one (always under AlwaysNormalize),
// scales each by its pose's scale and cuts those not above the threshold to zero. The sum runs in
// pose order, as the scalar form sums; AlwaysNormalize over a zero sum gives NaN, which the cut
// (`weight > threshold` false) turns to zero.
template<typename TF>
inline void normalizeAndCutOff(const RBFSolver& solver, const float* scales, float* outputWeights) {
    const std::size_t numPoses = solver.numPoses;
    float sumWeight = 0.0f;
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        sumWeight += outputWeights[t];
    }
    float normalizationRatio = 1.0f;
    if ((sumWeight > 1.0f) || (solver.normalizeMethod == RBFNormalizeMethod::AlwaysNormalize)) {
        // Ahead of the lift's test, which does not read it: behind the test the AVX and scalar one-lane passes take
        // more instructions than the SSE one saves (gcc 11).
        normalizationRatio = 1.0f / sumWeight;
        if ((sumWeight < std::numeric_limits<float>::min()) && (sumWeight > 0.0f)) {
            normalizeLiftedAndCutOff<TF>(solver, scales, outputWeights, sumWeight);
            return;
        }
    }
    scaleAndCutOff<TF>(solver, scales, outputWeights, normalizationRatio);
}

// The lane form's normalization where a lane's sum is lifted: lane by lane in the pose form's arithmetic, out of line as
// the pose form's.
template<typename TF>
RL5_NOINLINE void laneNormalizeLiftedAndCutOff(const RBFSolver& solver,
                                               const float* scales,
                                               float* outputWeights,
                                               const TF& sumWeight,
                                               const TF& normalized) {
    constexpr std::size_t width = TF::size();
    alignas(64) float sums[width];
    sumWeight.alignedStore(sums);
    const auto normalizes = trimd::convert<trimd::Mask<width, typename TF::meta>>(normalized);
    for (std::size_t lane = 0ul; lane < width; ++lane) {
        const bool lifted = normalizes.test(lane) && (sums[lane] < std::numeric_limits<float>::min()) && (sums[lane] > 0.0f);
        const float ratio = normalizes.test(lane) ? (1.0f / (lifted ? inSubnormalUnits(sums[lane]) : sums[lane])) : 1.0f;
        for (std::size_t t = 0ul; t < solver.numPoses; ++t) {
            float* weight = outputWeights + t * width + lane;
            const float scaled = ((lifted ? inSubnormalUnits(*weight) : *weight) * ratio) * scales[t];
            *weight = (scaled > solver.weightThreshold) ? scaled : 0.0f;
        }
    }
}

// The lane form's normalization: the sum over poses per lane, the ratio of each lane selected by its own sum, a vector
// with a lane to lift sent out of line whole. A sum of zero takes the reciprocal's infinity, which the cut turns to zero
// as the pose form's (no weight is negative, so no sum is).
template<typename TF>
inline void laneNormalizeAndCutOff(const RBFSolver& solver, const float* scales, float* outputWeights) {
    constexpr std::size_t width = TF::size();
    const std::size_t numPoses = solver.numPoses;
    const TF zero{};
    const TF one{1.0f};
    TF sumWeight{};
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        sumWeight += TF::fromAlignedSource(outputWeights + t * width);
    }
    const TF normalized = (solver.normalizeMethod == RBFNormalizeMethod::AlwaysNormalize) ? (one == one) : (sumWeight > one);
    const TF lifted = normalized & (sumWeight < TF{std::numeric_limits<float>::min()}) & (sumWeight > zero);
    if (trimd::convert<trimd::Mask<width, typename TF::meta>>(lifted).any()) {
        laneNormalizeLiftedAndCutOff<TF>(solver, scales, outputWeights, sumWeight, normalized);
        return;
    }
    const TF ratio = (normalized & (one / sumWeight)) | andnot(normalized, one);
    const TF threshold{solver.weightThreshold};
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        float* lanes = outputWeights + t * width;
        const TF weight = (TF::fromAlignedSource(lanes) * ratio) * TF{scales[t]};
        (weight & (weight > threshold)).alignedStore(lanes);
    }
}

// Solves `input` (the metric's vector in the metric's form; a lane-major block of TF::size() of
// them in the lane form) against the solver's tables in `values`: the per-pose weights of the input
// are the result for an Additive solver, the interpolation of them for an Interpolative one,
// normalized and cut off. `weights`, `chords` and `outputWeights` are scratch of `Form::numDistances`
// floats; the result lives in `weights` or `outputWeights`, the returned one.
template<typename TF, typename Form>
inline float*
solve(const RBFSolver& solver, const float* values, const float* input, float* weights, float* chords, float* outputWeights) {
    computeDistances<TF, Form>(solver, values + solver.targetOffset, input, weights, chords);
    applyWeights<TF>(solver, weights, Form::numDistances(solver), Form::numScalars(solver));
    float* result = weights;
    if (solver.solverType == RBFSolverType::Interpolative) {
        interpolate<TF, Form>(solver, values + solver.coefficientOffset, weights, outputWeights);
        result = outputWeights;
    }
    if (Form::kLaneMajor) {
        laneNormalizeAndCutOff<TF>(solver, values + solver.scaleOffset, result);
    } else {
        normalizeAndCutOff<TF>(solver, values + solver.scaleOffset, result);
    }
    return result;
}

// The pose form over the pose vector the solver's `poseStride` was padded for.
template<typename TFNarrow, typename TFWide>
inline float*
poseSolve(const RBFSolver& solver, const float* values, const float* input, float* weights, float* chords, float* outputWeights) {
    static_assert(kNarrowPoseWidth % TFNarrow::size() == 0ul, "The narrow pose vector divides kNarrowPoseWidth");
    static_assert(kWidePoseWidth % TFWide::size() == 0ul, "The wide pose vector divides kWidePoseWidth");
    if (solver.poseStride == kNarrowPoseWidth) {
        return solve<TFNarrow, PoseForm<TFNarrow>>(solver, values, input, weights, chords, outputWeights);
    }
    return solve<TFWide, PoseForm<TFWide>>(solver, values, input, weights, chords, outputWeights);
}

// The lane form over one lane vector.
template<typename TF>
inline float* laneSolve(const RBFSolver& solver,
                        const float* values,
                        const float* inputs,
                        float* weights,
                        float* chords,
                        float* outputWeights) {
    return solve<TF, LaneForm<TF>>(solver, values, inputs, weights, chords, outputWeights);
}

}  // namespace rbf

}  // namespace rl5
