// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The model region of the RBF kernels, whose solve each float here repeats operation for operation: a value on a cut
// there is on it here.
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

#include "riglogic5/modules/rbf/RBFSolveJacobian.h"

#include "riglogic5/modules/rbf/RBFMetric.h"
#include "riglogic5/modules/rbf/RBFSolve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace rl5 {

namespace rbf {

namespace {

// The tag the metric forms are instantiated under here: a type of this TU alone, so their bodies are this region's.
struct OwnLane {};

// d(kernel weight)/d(squared distance) of a driver exactly on a pose under a kernel whose slope at zero distance is not
// zero. It is unbounded there while the squared distance's own slopes are nothing: their product is taken as nothing,
// the symmetric derivative of a cone even about the pose, which any finite value here answers.
constexpr double kConeSlopeOnAPose = 0.0;

// The half chord of a half turn, where the kernel cuts it: no arc exceeds pi.
constexpr float kHalfChordOfAHalfTurn = 0.70710678f;

// Whether the policy keeps a kernel's slope past its radius, where the kernel clips the weight to zero.
bool keepsPastTheRadius(ClampSlope clampSlope) {
    return clampSlope == ClampSlope::Keep;
}

// Whether the policy keeps an output weight's slope at or below the threshold, where the solve cuts it to zero.
bool keepsUnderTheThreshold(ClampSlope clampSlope) {
    return clampSlope == ClampSlope::Keep;
}

std::size_t axisIndex(TwistAxis axis) {
    return (axis == TwistAxis::Y) ? 1ul : ((axis == TwistAxis::Z) ? 2ul : 0ul);
}

// One quaternion's arc squared as the kernel measures it, (4 asin(c))^2 of the half chord c from the pose to the nearer
// of the input and its negation, and its slopes over the input's four components: over the squared chord
// 4 (asin(c) / c) / sqrt(1 - c^2), its limit four on the pose, times -2 (t - x) of the chord to the input or 2 (t + x)
// of the one to its negation, whichever the kernel's min took (the second where they are equal); nothing where the
// half chord is cut. `squared` is the kernel's float and the arms are its; `exact` and `slopes` are in double. The
// float goes through a store, never a return: 32-bit x86 MSVC returns a float product at the x87 register's precision,
// a named local's too, and the caller's sum then rounds once where the kernel rounds the square and then the sum.
void arcSquared(const float* target, std::size_t poseStride, const float* input, float* squared, double* exact, double* slopes) {
    float apart = (target[0] - input[0]) * (target[0] - input[0]);
    float opposed = (target[0] + input[0]) * (target[0] + input[0]);
    double exactApart = 0.0;
    double exactOpposed = 0.0;
    for (std::size_t c = 0ul; c < 4ul; ++c) {
        const float t = target[c * poseStride];
        if (c != 0ul) {
            apart += (t - input[c]) * (t - input[c]);
            opposed += (t + input[c]) * (t + input[c]);
        }
        const double difference = static_cast<double>(t) - static_cast<double>(input[c]);
        const double sum = static_cast<double>(t) + static_cast<double>(input[c]);
        exactApart += difference * difference;
        exactOpposed += sum * sum;
    }
    const bool opposes = !(apart < opposed);
    const float half = std::sqrt(0.25f * (opposes ? opposed : apart));
    const bool cut = kHalfChordOfAHalfTurn < half;
    const float arc = 4.0f * std::asin(cut ? kHalfChordOfAHalfTurn : half);
    const double exactHalf =
        cut ? static_cast<double>(kHalfChordOfAHalfTurn) : std::sqrt(0.25 * (opposes ? exactOpposed : exactApart));
    const double exactArc = 4.0 * std::asin(exactHalf);
    *exact = exactArc * exactArc;
    double over = 0.0;
    if (!cut) {
        over = (exactHalf == 0.0) ? 4.0 : (4.0 * (std::asin(exactHalf) / exactHalf) / std::sqrt(1.0 - exactHalf * exactHalf));
    }
    for (std::size_t c = 0ul; c < 4ul; ++c) {
        const double t = static_cast<double>(target[c * poseStride]);
        const double x = static_cast<double>(input[c]);
        slopes[c] = over * (opposes ? (2.0 * (t + x)) : (-2.0 * (t - x)));
    }
    *squared = arc * arc;
}

// d(swing)/d(quaternion) of `toSwing`, rows and columns in component order: where the twist component and the scalar
// part do not both vanish the map -(w a - t b, w b + t a, sqrt(t^2 + w^2)) / sqrt(t^2 + w^2) over the two other
// components a and b; where they do, the arm the kernel takes there, the two other components negated.
void swingRows(const float* q, std::size_t along, double* rows) {
    const std::size_t next = (along + 1ul) % 3ul;
    const std::size_t last = (along + 2ul) % 3ul;
    std::fill(rows, rows + 16ul, 0.0);
    if (std::sqrt(q[along] * q[along] + q[3] * q[3]) == 0.0f) {
        rows[next * 4ul + next] = -1.0;
        rows[last * 4ul + last] = -1.0;
        return;
    }
    const double t = static_cast<double>(q[along]);
    const double a = static_cast<double>(q[next]);
    const double b = static_cast<double>(q[last]);
    const double w = static_cast<double>(q[3]);
    const double magnitude = std::sqrt(t * t + w * w);
    const double cubed = magnitude * magnitude * magnitude;
    const double onLast = w * b + t * a;
    const double onNext = w * a - t * b;
    rows[3ul * 4ul + along] = -t / magnitude;
    rows[3ul * 4ul + 3ul] = -w / magnitude;
    rows[last * 4ul + last] = -w / magnitude;
    rows[last * 4ul + next] = -t / magnitude;
    rows[last * 4ul + along] = (-a / magnitude) + (onLast * t / cubed);
    rows[last * 4ul + 3ul] = (-b / magnitude) + (onLast * w / cubed);
    rows[next * 4ul + next] = -w / magnitude;
    rows[next * 4ul + last] = t / magnitude;
    rows[next * 4ul + along] = (b / magnitude) + (onNext * t / cubed);
    rows[next * 4ul + 3ul] = (-a / magnitude) + (onNext * w / cubed);
}

// d(twist angle form)/d(quaternion) of `toTwist` then `toTwistAngleForm`: the angle 2 atan2(t, w) lands in the first
// row whatever the axis, the same slope on either side of its seam; nothing where both vanish and the kernel reads
// the identity.
void twistAngleRows(const float* q, std::size_t along, double* rows) {
    std::fill(rows, rows + 16ul, 0.0);
    if (std::sqrt(q[along] * q[along] + q[3] * q[3]) == 0.0f) {
        return;
    }
    const double t = static_cast<double>(q[along]);
    const double w = static_cast<double>(q[3]);
    const double squared = t * t + w * w;
    rows[along] = 2.0 * w / squared;
    rows[3ul] = -2.0 * t / squared;
}

}  // namespace

SolveJacobian::SolveJacobian(MemoryResource* memRes) :
    weights{memRes},
    rows{memRes},
    form{memRes},
    formRows{memRes},
    kernel{memRes},
    kernelRows{memRes},
    weightRows{memRes},
    sumRow{memRes} {
}

void SolveJacobian::reserve(std::size_t numPoses, std::size_t numMetrics) {
    weights.resize(std::max(weights.size(), numPoses));
    kernel.resize(std::max(kernel.size(), numPoses));
    form.resize(std::max(form.size(), numMetrics));
    sumRow.resize(std::max(sumRow.size(), numMetrics));
    formRows.resize(std::max<std::size_t>(formRows.size(), (numMetrics / 4ul) * 16ul));
    const std::size_t rowsLength = lengthOf<double>(numPoses, numMetrics);
    rows.resize(std::max(rows.size(), rowsLength));
    kernelRows.resize(std::max(kernelRows.size(), rowsLength));
    weightRows.resize(std::max(weightRows.size(), rowsLength));
}

void
differentiateSolve(const RBFSolver& solver, const float* values, const float* metric, ClampSlope clampSlope, SolveJacobian* out) {
    const std::size_t numPoses = solver.numPoses;
    const std::size_t numMetrics = solver.numMetrics;
    const std::size_t poseStride = solver.poseStride;
    const std::size_t numQuaternions = numMetrics / 4ul;
    const float* targets = values + solver.targetOffset;
    const float* scales = values + solver.scaleOffset;
    float* form = out->form.data();
    std::copy(metric, metric + numMetrics, form);
    toMetricForm<OwnLane>(solver.distanceMethod, solver.twistAxis, form, numMetrics, 1ul);
    const bool swings = (solver.distanceMethod == RBFDistanceMethod::SwingAngle);
    const bool twists = (solver.distanceMethod == RBFDistanceMethod::TwistAngle);
    if (swings || twists) {
        const std::size_t along = axisIndex(solver.twistAxis);
        for (std::size_t q = 0ul; q < numQuaternions; ++q) {
            if (swings) {
                swingRows(metric + q * 4ul, along, out->formRows.data() + q * 16ul);
            } else {
                twistAngleRows(metric + q * 4ul, along, out->formRows.data() + q * 16ul);
            }
        }
    }
    float* kernel = out->kernel.data();
    for (std::size_t j = 0ul; j < numPoses; ++j) {
        double* row = out->kernelRows.data() + j * numMetrics;
        std::fill(row, row + numMetrics, 0.0);
        float sum = 0.0f;
        double exactSum = 0.0;
        switch (solver.distanceMethod) {
        case RBFDistanceMethod::Euclidean:
            for (std::size_t r = 0ul; r < numMetrics; ++r) {
                const float difference = targets[r * poseStride + j] - form[r];
                sum += difference * difference;
                const double exact = static_cast<double>(targets[r * poseStride + j]) - static_cast<double>(form[r]);
                exactSum += exact * exact;
                row[r] = -2.0 * exact;
            }
            break;
        case RBFDistanceMethod::Quaternion:
        case RBFDistanceMethod::SwingAngle:
            for (std::size_t q = 0ul; q < numQuaternions; ++q) {
                float squared = 0.0f;
                double exact = 0.0;
                arcSquared(targets + q * 4ul * poseStride + j, poseStride, form + q * 4ul, &squared, &exact, row + q * 4ul);
                sum += squared;
                exactSum += exact;
            }
            break;
        case RBFDistanceMethod::TwistAngle:
            for (std::size_t q = 0ul; q < numQuaternions; ++q) {
                const float target = targets[q * 4ul * poseStride + j];
                const float difference = target - form[q * 4ul];
                sum += difference * difference;
                const double exact = static_cast<double>(target) - static_cast<double>(form[q * 4ul]);
                exactSum += exact * exact;
                row[q * 4ul] = -2.0 * exact;
            }
            break;
        case RBFDistanceMethod::Invalid:
        default:
            break;
        }
        const float distance = std::sqrt(sum);
        const double exactDistance = std::sqrt(exactSum);
        const bool onAPose = (sum == 0.0f) || (exactSum == 0.0);
        const double radius = static_cast<double>(solver.radius);
        // A kernel of no radius (the Gaussian's is its square) is zero off its pose and no number on it: nothing for
        // either policy to keep.
        const bool withoutARadius =
            (solver.weightFunction == RBFFunctionType::Gaussian) ? (solver.radiusSquared == 0.0f) : (solver.radius == 0.0f);
        // d(kernel weight)/d(squared distance): the kernel's slope over the distance, over twice the distance.
        double slope = 0.0;
        switch (solver.weightFunction) {
        case RBFFunctionType::Gaussian:
            kernel[j] = std::exp(-distance / solver.radiusSquared);
            slope = onAPose
                        ? kConeSlopeOnAPose
                        : (-static_cast<double>(kernel[j]) / (2.0 * static_cast<double>(solver.radiusSquared) * exactDistance));
            break;
        case RBFFunctionType::Exponential:
            kernel[j] = std::exp(-2.0f * distance / solver.radius);
            slope = onAPose ? kConeSlopeOnAPose : (-static_cast<double>(kernel[j]) / (radius * exactDistance));
            break;
        case RBFFunctionType::Linear: {
            const float value = 1.0f - (distance / solver.radius);
            const bool inside = value > 0.0f;
            kernel[j] = inside ? value : 0.0f;
            if (inside || keepsPastTheRadius(clampSlope)) {
                slope = onAPose ? kConeSlopeOnAPose : (-1.0 / (2.0 * radius * exactDistance));
            }
            break;
        }
        case RBFFunctionType::Cubic: {
            const float ratio = distance / solver.radius;
            const float value = 1.0f - (ratio * (ratio * ratio));
            const bool inside = value > 0.0f;
            kernel[j] = inside ? value : 0.0f;
            if (inside || keepsPastTheRadius(clampSlope)) {
                slope = -3.0 * exactDistance / (2.0 * radius * radius * radius);
            }
            break;
        }
        case RBFFunctionType::Quintic: {
            const float ratio = distance / solver.radius;
            const float value = 1.0f - (ratio * (ratio * (ratio * (ratio * ratio))));
            const bool inside = value > 0.0f;
            kernel[j] = inside ? value : 0.0f;
            if (inside || keepsPastTheRadius(clampSlope)) {
                const double ratioExact = exactDistance / radius;
                slope = -5.0 * ratioExact * ratioExact * ratioExact / (2.0 * radius * radius);
            }
            break;
        }
        case RBFFunctionType::Invalid:
        default:
            kernel[j] = 0.0f;
            break;
        }
        if (withoutARadius) {
            slope = 0.0;
        }
        for (std::size_t r = 0ul; r < numMetrics; ++r) {
            row[r] *= slope;
        }
    }
    // A sum on a bound of the Interpolative clamp passes, as the kernel passes it.
    float* weights = out->weights.data();
    double* weightRows = out->weightRows.data();
    if (solver.solverType == RBFSolverType::Interpolative) {
        const float* coefficients = values + solver.coefficientOffset;
        for (std::size_t t = 0ul; t < numPoses; ++t) {
            double* row = weightRows + t * numMetrics;
            std::fill(row, row + numMetrics, 0.0);
            float sum = 0.0f;
            for (std::size_t j = 0ul; j < numPoses; ++j) {
                sum += coefficients[j * poseStride + t] * kernel[j];
            }
            const float positive = (sum < 0.0f) ? 0.0f : sum;
            weights[t] = (1.0f < positive) ? 1.0f : positive;
            if ((sum < 0.0f) || (1.0f < sum)) {
                if (clampSlope != ClampSlope::Keep) {
                    continue;
                }
            }
            for (std::size_t j = 0ul; j < numPoses; ++j) {
                const double coefficient = static_cast<double>(coefficients[j * poseStride + t]);
                const double* kernelRow = out->kernelRows.data() + j * numMetrics;
                for (std::size_t r = 0ul; r < numMetrics; ++r) {
                    row[r] += coefficient * kernelRow[r];
                }
            }
        }
    } else {
        std::copy(kernel, kernel + numPoses, weights);
        std::copy(out->kernelRows.data(), out->kernelRows.data() + numPoses * numMetrics, weightRows);
    }
    float sumWeight = 0.0f;
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        sumWeight += weights[t];
    }
    const bool normalized = (sumWeight > 1.0f) || (solver.normalizeMethod == RBFNormalizeMethod::AlwaysNormalize);
    // The solve's lift.
    const bool lifted = normalized && (sumWeight < std::numeric_limits<float>::min()) && (sumWeight > 0.0f);
    const float ratio = normalized ? (1.0f / (lifted ? (sumWeight * kSubnormalSumLift) : sumWeight)) : 1.0f;
    double* sumRow = out->sumRow.data();
    std::fill(sumRow, sumRow + numMetrics, 0.0);
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        for (std::size_t r = 0ul; r < numMetrics; ++r) {
            sumRow[r] += weightRows[t * numMetrics + r];
        }
    }
    // A sum that is zero or no number: the solve's weights are then zero by the cut, with no slope either policy
    // could keep.
    const bool overAZeroSum = normalized && !(sumWeight > 0.0f);
    // The quotient's rows over the sum itself and not the float reciprocal the weights take: a lone weight, which
    // the division turns to a constant, then answers exactly nothing, and a lifted sum's rows take no lift, a factor
    // of both the quotient's terms.
    const double sum = static_cast<double>(sumWeight);
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        double* row = weightRows + t * numMetrics;
        const double unnormalized = static_cast<double>(weights[t]);
        const float weight = (lifted ? ((weights[t] * kSubnormalSumLift) * ratio) : (weights[t] * ratio)) * scales[t];
        const bool passes = weight > solver.weightThreshold;
        weights[t] = passes ? weight : 0.0f;
        if (overAZeroSum || (!passes && !keepsUnderTheThreshold(clampSlope))) {
            std::fill(row, row + numMetrics, 0.0);
            continue;
        }
        const double scale = static_cast<double>(scales[t]);
        for (std::size_t r = 0ul; r < numMetrics; ++r) {
            row[r] = normalized ? (scale * (((row[r] * sum) - (unnormalized * sumRow[r])) / (sum * sum))) : (scale * row[r]);
        }
    }
    double* rows = out->rows.data();
    if (!(swings || twists)) {
        std::copy(weightRows, weightRows + numPoses * numMetrics, rows);
        return;
    }
    std::fill(rows, rows + numPoses * numMetrics, 0.0);
    for (std::size_t t = 0ul; t < numPoses; ++t) {
        for (std::size_t q = 0ul; q < numQuaternions; ++q) {
            const double* formRows = out->formRows.data() + q * 16ul;
            const double* over = weightRows + t * numMetrics + q * 4ul;
            double* onto = rows + t * numMetrics + q * 4ul;
            for (std::size_t k = 0ul; k < 4ul; ++k) {
                for (std::size_t c = 0ul; c < 4ul; ++c) {
                    onto[c] += over[k] * formRows[k * 4ul + c];
                }
            }
        }
    }
}

}  // namespace rbf

}  // namespace rl5

TRIMD_PRECISE_FP_END
