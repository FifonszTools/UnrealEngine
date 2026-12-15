// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <dna3tools/Convert.h>
#include <dna3tools/Report.h>

#include "dna3tools/Activity.h"
#include "dna3tools/Containers.h"
#include "dna3tools/DNAConversion.h"
#include "dna3tools/DescriptorConventions.h"
#include "dna3tools/DriverActivity.h"
#include "dna3tools/FormatOrder.h"
#include "dna3tools/FormatSchema.h"
#include "dna3tools/HalfRotations.h"
#include "dna3tools/Ids.h"
#include "dna3tools/ReportAccess.h"

#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/Types.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>

#include <dna3algo/Pipeline.h>

#include <arrayview/ArrayView.h>

#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

#include <pma/PolyAllocator.h>
#include <pma/ScopedPtr.h>
#include <pma/TypeDefs.h>

#include <tdm/Ang.h>
#include <tdm/Computations.h>
#include <tdm/Quat.h>
#include <tdm/Types.h>

#include <trio/streams/MemoryStream.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

using impl::isNull;

bool contains(const pma::Vector<n2io::PersistentId>& ids, const n2io::PersistentId& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// Where an object sits on the unit-id axis; `chunk == chunks` when absent.
struct Slot {
    std::uint32_t chunk;
    n2io::LengthType index;
};

template<class ViewFn>
Slot slotOf(ViewFn view, std::uint32_t chunks, const n2io::PersistentId& id) {
    if (!isNull(id)) {
        for (std::uint32_t L = 0; L < chunks; ++L) {
            const auto ids = view(L).ids();
            for (n2io::LengthType i = 0; i < ids.length(); ++i) {
                if (ids[i] == id) {
                    return Slot{L, i};
                }
            }
        }
    }
    return Slot{chunks, 0u};
}

impl::String stringOf(n2io::Buffer<const char> text, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    return impl::makeString(text.data(), static_cast<std::size_t>(text.length()), alloc);
    N2IO_IGNORE_USELESS_CAST_POP
}

double inRadians(double value, dna3::RotationMeasure unit) {
    return unit == dna3::RotationMeasure::Radian ? value : tdm::radians(value);
}

// A quaternion row at `weight` as the legacy evaluator forms it: lerped
// from identity on the row's own hemisphere.
tdm::fvec4 lerpFromIdentity(const tdm::fvec4& q, float weight) {
    const float bias = q[3] >= 0.0f ? 1.0f : -1.0f;
    const tdm::fquat lerped = tdm::lerp(tdm::fquat{0.0f, 0.0f, 0.0f, bias}, tdm::fquat{q[0], q[1], q[2], q[3]}, weight);
    return tdm::fvec4{lerped.x, lerped.y, lerped.z, lerped.w};
}

// Unwound twist angle (radians, [-pi, pi]) of a quaternion about component
// `axis`, read as the legacy evaluator reads a TwistAngle target: in float,
// where an Euler-authored half turn lands exactly on +-pi, folded as
// tdm::twist_angle folds, with an exact -pi kept on the negative side - the
// sign is the pose's law bucket. The arctangent is taken in double and
// narrowed once.
double twistAngle(const tdm::fvec4& q, std::uint32_t axis) {
    if (q[axis] == 0.0f && q[3] == 0.0f) {
        return 0.0;
    }
    const float halfTurn = static_cast<float>(tdm::pi());
    float theta = 2.0f * static_cast<float>(std::atan2(static_cast<double>(q[axis]), static_cast<double>(q[3])));
    if (theta > halfTurn) {
        theta -= 2.0f * halfTurn;
    } else if (theta <= -halfTurn) {
        theta += 2.0f * halfTurn;
    }
    if (theta == halfTurn && q[axis] < 0.0f) {
        theta = -theta;
    }
    return static_cast<double>(theta);
}

// Angle of the rotation left once the twist about `axis` is taken out.
double swingAngle(const tdm::fvec4& q, std::uint32_t axis) {
    double norm = 0.0;
    double offAxis = 0.0;
    for (std::uint32_t c = 0; c < 4u; ++c) {
        const double v = static_cast<double>(q[c]);
        norm += v * v;
        if (c < 3u && c != axis) {
            offAxis += v * v;
        }
    }
    if (norm == 0.0) {
        return 0.0;
    }
    return 2.0 * std::asin(std::min(1.0, std::sqrt(offAxis / norm)));
}

// Angle of a whole rotation (radians, [0, pi]): the vector part against the
// scalar through atan2, so a rotation of 1e-8 reads as 1e-8 where
// acos(|w| / norm) rounds it to zero; a zero quaternion reads as zero.
double rotationAngle(const tdm::fvec4& q) {
    const double vector = tdm::length(tdm::vec3<double>{q[0], q[1], q[2]});
    return 2.0 * std::atan2(vector, std::fabs(static_cast<double>(q[3])));
}

const char* axisLetter(std::uint32_t axis) {
    return axis == 0u ? "X" : (axis == 1u ? "Y" : "Z");
}

// A pose's translation or scale row on one joint.
struct LinearRow {
    n2io::PersistentId joint;
    dna3::JointAttribute attribute;
    double value;
};

// A pose's rotation rows on one joint, the family's components as stored,
// and the block that holds them: its chunk, its index there and the pose
// control's column in it.
struct RotationRows {
    n2io::PersistentId joint;
    bool quaternion;
    tdm::fvec4 values;
    std::uint32_t seen;  // bit per component already driven
    std::uint32_t chunk;
    n2io::LengthType block;
    n2io::LengthType column;
};

// The rotation a pose's rows put on a joint at `weight`, formed as the legacy
// evaluator forms it: Euler components scaled before they compose.
tdm::fvec4 rotationAt(const RotationRows& rows, float weight, const RotationConventions& conventions) {
    if (rows.quaternion) {
        return lerpFromIdentity(rows.values, weight);
    }
    return quaternionOfEuler(tdm::fvec3{rows.values[0] * weight, rows.values[1] * weight, rows.values[2] * weight}, conventions);
}

// The turn an Euler pose's `axis` component states at `weight`, which a
// quaternion cannot carry, under the axis's rotation sign, as the quaternion
// composed it.
double storedTwistAt(const RotationRows& rows, float weight, std::uint32_t axis, const RotationConventions& conventions) {
    const tdm::rot_dir direction = axis == 0u ? conventions.signs.x : (axis == 1u ? conventions.signs.y : conventions.signs.z);
    return static_cast<double>(static_cast<int>(direction)) *
           inRadians(static_cast<double>(rows.values[axis] * weight), conventions.unit);
}

// The twist of rotationAt about `axis`, an Euler pose's on the winding of
// its stored component.
double twistAt(const RotationRows& rows, float weight, std::uint32_t axis, const RotationConventions& conventions) {
    double twist = twistAngle(rotationAt(rows, weight, conventions), axis);
    if (!rows.quaternion) {
        twist += 2.0 * tdm::pi() * std::round((storedTwistAt(rows, weight, axis, conventions) - twist) / (2.0 * tdm::pi()));
    }
    return twist;
}

// A listed pose as the solver weighs it: the twist of its target, the scale
// its solver weight takes, the control it writes with the weight the control
// takes of it, and the rotations that control's rows put on each joint.
struct SolverPose {
    double theta;
    double scale;
    n2io::PersistentId control;
    double controlWeight;
    pma::Vector<RotationRows> rotations;
};

// The angles a rewrite's entry states, in the rig's rotation unit.
struct SolverDifference {
    double betweenPoses;
    double positiveHalfTurn;
    double negativeHalfTurn;

    SolverDifference() :
        betweenPoses{0.0},
        positiveHalfTurn{0.0},
        negativeHalfTurn{0.0} {
    }
};

// Row-major inverse of the row-major n x n `matrix`, by Gauss-Jordan
// elimination with partial pivoting; empty where a pivot is zero.
pma::Vector<double> inverseOf(pma::Vector<double> matrix, std::size_t n, const pma::PolyAllocator<char>& alloc) {
    auto inverse = impl::makeVec<double>(alloc);
    inverse.assign(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        inverse[i * n + i] = 1.0;
    }
    for (std::size_t column = 0; column < n; ++column) {
        std::size_t pivot = column;
        for (std::size_t row = column + 1u; row < n; ++row) {
            if (std::fabs(matrix[row * n + column]) > std::fabs(matrix[pivot * n + column])) {
                pivot = row;
            }
        }
        if (pivot != column) {
            for (std::size_t k = 0; k < n; ++k) {
                std::swap(matrix[pivot * n + k], matrix[column * n + k]);
                std::swap(inverse[pivot * n + k], inverse[column * n + k]);
            }
        }
        const double diagonal = matrix[column * n + column];
        if (diagonal == 0.0) {
            inverse.clear();
            return inverse;
        }
        for (std::size_t k = 0; k < n; ++k) {
            matrix[column * n + k] /= diagonal;
            inverse[column * n + k] /= diagonal;
        }
        for (std::size_t row = 0; row < n; ++row) {
            const double factor = matrix[row * n + column];
            if (row == column || factor == 0.0) {
                continue;
            }
            for (std::size_t k = 0; k < n; ++k) {
                matrix[row * n + k] -= factor * matrix[column * n + k];
                inverse[row * n + k] -= factor * inverse[column * n + k];
            }
        }
    }
    return inverse;
}

// Largest absolute row sum of the row-major n x n `matrix`.
double rowSumNormOf(const pma::Vector<double>& matrix, std::size_t n) {
    double norm = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        double sum = 0.0;
        for (std::size_t j = 0; j < n; ++j) {
            sum += std::fabs(matrix[i * n + j]);
        }
        norm = std::max(norm, sum);
    }
    return norm;
}

// The legacy evaluator's kernel of a driver twist against a pose's target:
// in float, as it computes it - past what float resolves of the driver's
// twist the solver holds its output in steps.
double kernelOf(double theta, double target, double radius) {
    const float distance = std::fabs(static_cast<float>(target) - static_cast<float>(theta));
    const float kernel = 1.0f - distance / static_cast<float>(radius);
    return kernel > 0.0f ? static_cast<double>(kernel) : 0.0;
}

// Row-major matrix of the poses' kernels against one another.
pma::Vector<double> kernelMatrixOf(const pma::Vector<SolverPose>& poses, double radius, const pma::PolyAllocator<char>& alloc) {
    const std::size_t n = poses.size();
    auto matrix = impl::makeVec<double>(alloc);
    matrix.assign(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            matrix[i * n + j] = kernelOf(poses[i].theta, poses[j].theta, radius);
        }
    }
    return matrix;
}

// A solver's rotation of one joint about the twist axis over the driver's
// twist, as the legacy evaluator evaluates an Interpolative, always-
// normalizing solver of Linear kernels: the kernels of the unwound twist
// distances through the inverse of the poses' kernel matrix, each weight
// clamped to [0, 1], normalized, scaled by its pose and cut at the weight
// threshold; a control takes its poses' weights, each times the weight it
// takes of the pose, and its rows on the joint that sum; Euler components
// add, quaternion deltas multiply in the column order of the one block the
// judge holds the joint's rows to - the evaluator's where it moves no column
// (one empty at a coarser LOD goes behind the others). The kernels are the
// evaluator's floats; the weights from them are in double, the evaluator's
// in float.
struct SolverTwist {
    // A control's rows on the joint, with the first pose that writes the control.
    struct JointRows {
        const RotationRows* rows;
        std::size_t writer;
    };

    const pma::Vector<SolverPose>& poses;
    n2io::PersistentId joint;
    std::uint32_t axis;
    RotationConventions conventions;
    double kernelRadius;
    double weightThreshold;
    const pma::Vector<double>& inverse;  // of the poses' kernel matrix, as the judge inverted it
    pma::Vector<double> kernels;
    pma::Vector<double> weights;
    pma::Vector<std::size_t> writers;   // per pose: the first pose that writes its control
    pma::Vector<double> controlValues;  // a control's, at that pose
    pma::Vector<JointRows> jointRows;   // in the order they compose

    SolverTwist(const pma::Vector<SolverPose>& posesIn,
                n2io::PersistentId jointIn,
                std::uint32_t axisIn,
                const RotationConventions& conventionsIn,
                double kernelRadiusIn,
                double weightThresholdIn,
                const pma::Vector<double>& inverseIn,
                const pma::PolyAllocator<char>& alloc) :
        poses{posesIn},
        joint{jointIn},
        axis{axisIn},
        conventions{conventionsIn},
        kernelRadius{kernelRadiusIn},
        weightThreshold{weightThresholdIn},
        inverse{inverseIn},
        kernels{impl::makeVec<double>(alloc)},
        weights{impl::makeVec<double>(alloc)},
        writers{impl::makeVec<std::size_t>(alloc)},
        controlValues{impl::makeVec<double>(alloc)},
        jointRows{impl::makeVec<JointRows>(alloc)} {
        const std::size_t n = poses.size();
        kernels.assign(n, 0.0);
        weights.assign(n, 0.0);
        controlValues.assign(n, 0.0);
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t writer = i;
            for (std::size_t j = 0; j < i; ++j) {
                if (poses[j].control == poses[i].control) {
                    writer = j;
                    break;
                }
            }
            writers.push_back(writer);
            if (writer != i) {
                continue;
            }
            for (std::size_t r = 0; r < poses[i].rotations.size(); ++r) {
                const RotationRows& rows = poses[i].rotations[r];
                if (rows.joint == joint && !(rows.quaternion && isZeroRecord(rows.values))) {
                    jointRows.push_back(JointRows{&rows, i});
                }
            }
        }
        std::sort(jointRows.begin(), jointRows.end(), [](const JointRows& a, const JointRows& b) {
            return a.rows->column < b.rows->column;
        });
    }

    // Each pose's weight at `theta`, as the evaluator scales it.
    void weigh(double theta) {
        const std::size_t n = poses.size();
        for (std::size_t j = 0; j < n; ++j) {
            kernels[j] = kernelOf(theta, poses[j].theta, kernelRadius);
        }
        double sum = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            double weight = 0.0;
            for (std::size_t j = 0; j < n; ++j) {
                weight += inverse[i * n + j] * kernels[j];
            }
            weights[i] = std::min(1.0, std::max(0.0, weight));
            sum += weights[i];
        }
        for (std::size_t i = 0; i < n; ++i) {
            weights[i] = weights[i] / sum * poses[i].scale;
        }
    }

    // The joint's twist under the weights last weighed: that of the composed
    // rotation, on the winding the controls' own twists sum to - a lone row's
    // own twist.
    double twistOfWeights() {
        std::fill(controlValues.begin(), controlValues.end(), 0.0);
        for (std::size_t i = 0; i < poses.size(); ++i) {
            if (!(weights[i] > weightThreshold)) {
                continue;
            }
            controlValues[writers[i]] += weights[i] * poses[i].controlWeight;
        }
        tdm::fvec3 euler{};
        tdm::fquat composed{0.0f, 0.0f, 0.0f, 1.0f};
        bool eulerRows = false;
        std::size_t composing = 0;
        double wound = 0.0;
        for (std::size_t i = 0; i < jointRows.size(); ++i) {
            if (controlValues[jointRows[i].writer] == 0.0) {
                continue;
            }
            const RotationRows& rows = *jointRows[i].rows;
            const float value = static_cast<float>(controlValues[jointRows[i].writer]);
            wound += twistAt(rows, value, axis, conventions);
            ++composing;
            if (rows.quaternion) {
                const tdm::fvec4 delta = rotationAt(rows, value, conventions);
                composed = tdm::fquat{delta[0], delta[1], delta[2], delta[3]} * composed;
            } else {
                euler = tdm::fvec3{euler[0] + rows.values[0] * value,
                                   euler[1] + rows.values[1] * value,
                                   euler[2] + rows.values[2] * value};
                eulerRows = true;
            }
        }
        if (composing < 2u) {
            return wound;
        }
        const double twist = twistAngle(eulerRows ? quaternionOfEuler(euler, conventions)
                                                  : tdm::fvec4{composed.x, composed.y, composed.z, composed.w},
                                        axis);
        return twist + 2.0 * tdm::pi() * std::round((wound - twist) / (2.0 * tdm::pi()));
    }

    double at(double theta) {
        weigh(theta);
        return twistOfWeights();
    }

    // Against a twist of weights `positive` / `negative`. Between two
    // neighbouring poses the angle is sampled and the largest sample refined
    // by golden section; a positive weight threshold's cut of the far pose's
    // weight beside either pose, a step the samples straddle, is read where
    // that weight - the pose's share of the span between the two, under the
    // kernels the judge admits - meets the threshold, with the pose cut:
    // float kernels leave the weight on either side of the threshold there.
    SolverDifference differenceFrom(double positive, double negative, const pma::PolyAllocator<char>& alloc) {
        const auto off = [positive, negative](double theta, double twist) {
            const double w = theta > 0.0 ? positive : negative;
            return std::fabs(std::remainder(twist + (1.0 - w) * theta, 2.0 * tdm::pi()));
        };
        const auto offTwist = [this, &off](double theta) { return off(theta, at(theta)); };
        const auto offTwistCutting = [this, &off](std::size_t pose, double theta) {
            weigh(theta);
            weights[pose] = 0.0;
            return off(theta, twistOfWeights());
        };
        auto sorted = impl::makeVec<std::size_t>(alloc);
        for (std::size_t i = 0; i < poses.size(); ++i) {
            sorted.push_back(i);
        }
        std::sort(sorted.begin(), sorted.end(), [this](std::size_t a, std::size_t b) { return poses[a].theta < poses[b].theta; });
        constexpr std::uint32_t kSamples = 64u;
        constexpr std::uint32_t kRefinements = 24u;
        const double golden = 0.5 * (std::sqrt(5.0) - 1.0);
        double largest = 0.0;
        // A pose's own sample ends one span and begins the next.
        double atPose = sorted.empty() ? 0.0 : offTwist(poses[sorted[0]].theta);
        for (std::size_t s = 0; s + 1u < sorted.size(); ++s) {
            const SolverPose& from = poses[sorted[s]];
            const SolverPose& to = poses[sorted[s + 1u]];
            const double span = to.theta - from.theta;
            const double step = span / static_cast<double>(kSamples);
            double best = atPose;
            double bestTheta = from.theta;
            for (std::uint32_t i = 1; i <= kSamples; ++i) {
                const double theta = from.theta + step * static_cast<double>(i);
                atPose = offTwist(theta);
                if (atPose > best) {
                    best = atPose;
                    bestTheta = theta;
                }
            }
            if (weightThreshold > 0.0 && weightThreshold < to.scale) {
                best = std::max(best, offTwistCutting(sorted[s + 1u], from.theta + span * weightThreshold / to.scale));
            }
            if (weightThreshold > 0.0 && weightThreshold < from.scale) {
                best = std::max(best, offTwistCutting(sorted[s], to.theta - span * weightThreshold / from.scale));
            }
            double low = std::max(from.theta, bestTheta - step);
            double high = std::min(to.theta, bestTheta + step);
            double lowProbe = high - golden * (high - low);
            double highProbe = low + golden * (high - low);
            double lowAngle = offTwist(lowProbe);
            double highAngle = offTwist(highProbe);
            for (std::uint32_t k = 0; k < kRefinements; ++k) {
                if (lowAngle < highAngle) {
                    low = lowProbe;
                    lowProbe = highProbe;
                    lowAngle = highAngle;
                    highProbe = low + golden * (high - low);
                    highAngle = offTwist(highProbe);
                } else {
                    high = highProbe;
                    highProbe = lowProbe;
                    highAngle = lowAngle;
                    lowProbe = high - golden * (high - low);
                    lowAngle = offTwist(lowProbe);
                }
            }
            largest = std::max(largest, std::max(best, std::max(lowAngle, highAngle)));
        }
        SolverDifference out;
        out.betweenPoses = inRotationMeasure(largest, conventions.unit);
        out.positiveHalfTurn = inRotationMeasure(offTwist(tdm::pi()), conventions.unit);
        out.negativeHalfTurn = inRotationMeasure(offTwist(-tdm::pi()), conventions.unit);
        return out;
    }
};

// What the poses' quaternion rows turn one joint beside the twist the
// candidate keeps, summed over the poses.
struct JointTurn {
    n2io::PersistentId joint;
    double turn;
};

// A rest pose's twist on one joint, held to the law once the output is known;
// a null joint is every joint the pose has no rotation row on, at no twist.
struct RestPoseTwist {
    n2io::PersistentId joint;
    impl::String pose;
    double theta;
    double twist;
};

// The largest row dropped, per kind.
struct Residue {
    double translation;
    double rotation;
    double scale;

    Residue() :
        translation{0.0},
        rotation{0.0},
        scale{0.0} {
    }
};

Residue maxOf(const Residue& a, const Residue& b) {
    Residue out;
    out.translation = std::max(a.translation, b.translation);
    out.rotation = std::max(a.rotation, b.rotation);
    out.scale = std::max(a.scale, b.scale);
    return out;
}

// What a legacy format states of the outputs of `controls` beside the delta
// rows: the expression phases they drive and the expressions every phase of
// which is one of those - records that describe the controls and go with
// them. `edges` counts the cells naming a phase from inside the set (each
// phase's drivingControlIds and the cells of those expressions' phases
// lists); an expression listing such a phase beside another is not in the
// set, so its cell is a reference the budget does not hold.
struct DrivenExpressions {
    pma::Vector<n2io::PersistentId> phases;
    pma::Vector<n2io::PersistentId> expressions;
    n2io::SizeType edges;
};

// What one TwistAngle solver was judged to be. A refusal names the first
// failing clause; `measure` / `unit` carry its evidence when it has any.
struct Candidate {
    n2io::PersistentId solver;
    impl::String solverName;
    std::uint32_t chunk;  // the solver's, and the twist's: active over the same prefix
    n2io::PersistentId driver;
    n2io::PersistentId output;
    std::uint32_t axis;  // component index of `twistAxis`
    dna3::TwistAxis twistAxis;
    float positive;
    float negative;
    std::uint32_t numPoses;
    Residue residue;                      // of the rows the candidate itself drops
    pma::Vector<SolverPose> solverPoses;  // every listed pose, rest poses included
    float kernelRadius;                   // radians
    pma::Vector<double> kernelInverse;    // of the poses' kernel matrix, row-major
    float weightThreshold;
    pma::Vector<n2io::PersistentId> privatePoses;
    pma::Vector<n2io::PersistentId> privateControls;
    DrivenExpressions driven;  // of privateControls
    pma::Vector<n2io::PersistentId> sharedRestPoses;
    pma::Vector<Residue> sharedRestResidues;  // per shared rest pose: the rows only its removal drops
    const char* refusal;
    const char* subjectKind;
    impl::String subject;
    double measure;
    const char* unit;

    explicit Candidate(const pma::PolyAllocator<char>& alloc) :
        solver{},
        solverName{alloc},
        chunk{0u},
        driver{},
        output{},
        axis{0u},
        twistAxis{dna3::TwistAxis::Invalid},
        positive{0.0f},
        negative{0.0f},
        numPoses{0u},
        residue{},
        solverPoses{impl::makeVec<SolverPose>(alloc)},
        kernelRadius{0.0f},
        kernelInverse{impl::makeVec<double>(alloc)},
        weightThreshold{0.0f},
        privatePoses{impl::makeVec<n2io::PersistentId>(alloc)},
        privateControls{impl::makeVec<n2io::PersistentId>(alloc)},
        driven{impl::makeVec<n2io::PersistentId>(alloc), impl::makeVec<n2io::PersistentId>(alloc), 0u},
        sharedRestPoses{impl::makeVec<n2io::PersistentId>(alloc)},
        sharedRestResidues{impl::makeVec<Residue>(alloc)},
        refusal{nullptr},
        subjectKind{nullptr},
        subject{alloc},
        measure{0.0},
        unit{nullptr} {
    }

    bool refuse(const char* why) {
        if (refusal == nullptr) {
            refusal = why;
        }
        return false;
    }

    bool refuse(const char* why, double measureIn, const char* unitIn) {
        if (refusal == nullptr) {
            refusal = why;
            measure = measureIn;
            unit = unitIn;
        }
        return false;
    }

    bool refuse(const char* why, const char* kind, const impl::String& subjectIn) {
        if (refusal == nullptr) {
            refusal = why;
            subjectKind = kind;
            subject = subjectIn;
        }
        return false;
    }

    bool refuse(const char* why, const char* kind, const impl::String& subjectIn, double measureIn, const char* unitIn) {
        if (refusal == nullptr) {
            refusal = why;
            subjectKind = kind;
            subject = subjectIn;
            measure = measureIn;
            unit = unitIn;
        }
        return false;
    }
};

struct Judge {
    const dna3::Fragment& cfrag;
    std::uint32_t chunks;
    std::uint16_t numLODs;
    double tolerance;
    RotationConventions conventions;
    const pma::PolyAllocator<char>& alloc;
    pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>> dnaListings;
    pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>> rdfListings;

    double toleranceRadians() const {
        return conventions.unit == dna3::RotationMeasure::Radian ? tolerance : tdm::radians(tolerance);
    }

    impl::String jointName(const n2io::PersistentId& joint) const {
        const Slot at = slotOf([this](std::uint32_t L) { return cfrag.joints(L); }, chunks, joint);
        return at.chunk == chunks ? impl::makeString("?", 1u, alloc) : stringOf(cfrag.joints(at.chunk).names()[at.index], alloc);
    }

    // Solvers other than `self` whose rbfPoseIds list `pose`.
    bool poseSharedBeyond(const n2io::PersistentId& self, const n2io::PersistentId& pose) const {
        for (std::uint32_t L = 0; L < chunks; ++L) {
            const auto solvers = cfrag.rbfSolvers(L);
            const auto ids = solvers.ids();
            const auto rbfPoseIds = solvers.rbfPoseIds();
            const auto length = ids.length();
            for (n2io::LengthType s = 0; s < length; ++s) {
                if (ids[s] == self) {
                    continue;
                }
                const auto row = rbfPoseIds[s];
                for (n2io::LengthType k = 0; k < row.length(); ++k) {
                    if (row[k] == pose) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // Every delta-group row the control `control` drives, scaled by `weight`,
    // sorted into the pose's rotation rows per joint and the residue of its
    // translation / scale rows. False on a refusal.
    bool gatherRows(Candidate& out,
                    const impl::String& poseName,
                    const n2io::PersistentId& control,
                    double weight,
                    pma::Vector<RotationRows>& rotations,
                    pma::Vector<LinearRow>& linear) const {
        const auto groupIds = cfrag.deltaGroups().ids();
        for (std::uint32_t L = 0; L < chunks; ++L) {
            const auto blocks = cfrag.deltaBlocks(L).blocks();
            for (n2io::LengthType b = 0; b < blocks.length(); ++b) {
                const auto block = blocks[b];
                const auto groupSlot = groupIds.slot(block.deltaGroupId());
                const auto controlIds = block.controlIds();
                const auto jointIds = block.jointIds();
                const auto attributes = block.attributes();
                const auto deltas = block.deltas();
                const n2io::LengthType columns = controlIds.length();
                const n2io::LengthType rows = jointIds.length();
                if (columns == 0u) {
                    continue;
                }
                for (n2io::LengthType k = 0; k < columns; ++k) {
                    if (!(controlIds[k] == control)) {
                        continue;
                    }
                    // The block's group and row group are judged here: the UnitLayout
                    // gate is opt-in, so a loaded image may carry the divergence, and
                    // the strip meets every block the control's column is in.
                    if (groupSlot == n2io::kInvalidSlot) {
                        return out.refuse("drives a delta block naming no delta group", "pose", poseName);
                    }
                    if (attributes.length() != rows) {
                        return out.refuse("drives a delta group whose joints and attributes disagree in length",
                                          "pose",
                                          poseName);
                    }
                    if (deltas.length() != rows * columns) {
                        return out.refuse("drives a delta group whose matrix is not rows x columns", "pose", poseName);
                    }
                    // The strip compacts one block per group per unit.
                    for (n2io::LengthType other = 0; other < blocks.length(); ++other) {
                        if (other != b && blocks[other].deltaGroupId() == block.deltaGroupId()) {
                            return out.refuse("drives a delta group with two blocks in one unit", "pose", poseName);
                        }
                    }
                    for (n2io::LengthType r = 0; r < rows; ++r) {
                        const dna3::JointAttribute attribute = attributes[r];
                        const double value = static_cast<double>(deltas[r * columns + k]);
                        if (!(std::fabs(value * weight) <= static_cast<double>(std::numeric_limits<float>::max()))) {
                            return out.refuse("drives a row that is not finite or that float does not hold at the pose's weight",
                                              "pose",
                                              poseName);
                        }
                        if (inFamily(attribute, dna3::JointAttribute::EulerX, 3u) ||
                            inFamily(attribute, dna3::JointAttribute::QuaternionX, 4u)) {
                            const bool quaternion = inFamily(attribute, dna3::JointAttribute::QuaternionX, 4u);
                            const std::uint32_t component = quaternion
                                                                ? componentOf(attribute, dna3::JointAttribute::QuaternionX, 4u)
                                                                : componentOf(attribute, dna3::JointAttribute::EulerX, 3u);
                            std::size_t index = rotations.size();
                            for (std::size_t i = 0; i < rotations.size(); ++i) {
                                if (rotations[i].joint == jointIds[r]) {
                                    index = i;
                                    break;
                                }
                            }
                            if (index == rotations.size()) {
                                // A joint has one representation: no evaluator composes
                                // Euler rows of one pose with quaternion rows of another.
                                for (std::size_t i = 0; i < out.solverPoses.size(); ++i) {
                                    const auto& earlier = out.solverPoses[i].rotations;
                                    for (std::size_t j = 0; j < earlier.size(); ++j) {
                                        if (earlier[j].joint == jointIds[r] && earlier[j].quaternion != quaternion) {
                                            return out.refuse("drives one joint's rotation in two families", "pose", poseName);
                                        }
                                    }
                                }
                                RotationRows fresh;
                                fresh.joint = jointIds[r];
                                fresh.quaternion = quaternion;
                                fresh.values = tdm::fvec4{};
                                fresh.seen = 0u;
                                fresh.chunk = L;
                                fresh.block = b;
                                fresh.column = k;
                                rotations.push_back(fresh);
                            }
                            if (rotations[index].quaternion != quaternion) {
                                return out.refuse("drives one joint's rotation in two families", "pose", poseName);
                            }
                            // The legacy evaluator writes a row's cell block by block, the last
                            // block's standing, and a row in two units has a value per LOD: one
                            // row from two blocks has no one value to judge.
                            if ((rotations[index].seen & (1u << component)) != 0u) {
                                return out.refuse("drives one row from two delta blocks", "pose", poseName);
                            }
                            // Nor has a rotation whose components sit in two blocks one
                            // rotation to judge.
                            if (rotations[index].chunk != L || rotations[index].block != b) {
                                return out.refuse("drives one joint's rotation from two delta blocks", "pose", poseName);
                            }
                            rotations[index].seen |= 1u << component;
                            rotations[index].values[component] = static_cast<float>(value);
                            continue;
                        }
                        if (!inFamily(attribute, dna3::JointAttribute::TranslationX, 3u) &&
                            !inFamily(attribute, dna3::JointAttribute::ScaleX, 3u)) {
                            return out.refuse("drives a row of unknown attribute", "pose", poseName);
                        }
                        for (std::size_t i = 0; i < linear.size(); ++i) {
                            if (linear[i].joint == jointIds[r] && linear[i].attribute == attribute) {
                                return out.refuse("drives one row from two delta blocks", "pose", poseName);
                            }
                        }
                        LinearRow fresh;
                        fresh.joint = jointIds[r];
                        fresh.attribute = attribute;
                        fresh.value = value;
                        linear.push_back(fresh);
                    }
                }
            }
        }
        // The translation and scale rows against the tolerance.
        for (std::size_t i = 0; i < linear.size(); ++i) {
            const double magnitude = std::fabs(linear[i].value * weight);
            const bool translation = inFamily(linear[i].attribute, dna3::JointAttribute::TranslationX, 3u);
            const char* kind = translation ? "translation" : "scale";
            double& residue = translation ? out.residue.translation : out.residue.scale;
            residue = std::max(residue, magnitude);
            if (magnitude > tolerance) {
                return out.refuse("drives another row above tolerance", "pose", poseName, magnitude, kind);
            }
        }
        return true;
    }

    bool judge(std::uint32_t chunk, n2io::LengthType slot, Candidate& out) const {
        const auto solvers = cfrag.rbfSolvers(chunk);
        out.solver = solvers.ids()[slot];
        out.solverName = stringOf(solvers.names()[slot], alloc);
        out.chunk = chunk;
        if (solvers.solverTypes()[slot] != dna3::RBFSolverType::Interpolative) {
            return out.refuse("the solver is not Interpolative, so its poses are not its outputs");
        }
        // The twist is the law -(1 - w) theta at every driver angle. Linear
        // kernels unclamped over the whole driver range interpolate the poses
        // as hat functions - between neighbours the output is their linear
        // blend, on the law when every pose is and the signs meet at the
        // origin - and an always-normalizing solver holds its extreme pose
        // past it, where the twist continues the law: with the weight
        // threshold's cut of a neighbour's weight near a pose and the bend of
        // a quaternion row's normalized lerp between poses, the deviations
        // the rewrite accepts. Another kernel shape bends between the poses;
        // normalizing above one alone decays past the extreme pose.
        if (solvers.functionTypes()[slot] != dna3::RBFFunctionType::Linear) {
            return out.refuse("the kernel is not Linear, so the poses do not interpolate linearly");
        }
        if (solvers.normalizeMethods()[slot] != dna3::RBFNormalizeMethod::AlwaysNormalize) {
            return out.refuse("does not always normalize, so it decays past its extreme pose where a twist continues the law");
        }
        // A twist is active at the LODs its chunk states, so the solver must
        // be: placed in a chunk below numLODs (the import's chunk c states LODs
        // 0 to c) and listed by no format at other LODs than its placement is
        // active at.
        if (chunk >= numLODs) {
            return out.refuse("is active at no LOD");
        }
        if (dnaListings.count(out.solver) != 0u || rdfListings.count(out.solver) != 0u) {
            return out.refuse("is active at LODs other than the prefix of its unit, which a twist's placement cannot express");
        }
        out.twistAxis = solvers.axes()[slot];
        switch (out.twistAxis) {
        case dna3::TwistAxis::X:
            out.axis = 0u;
            break;
        case dna3::TwistAxis::Y:
            out.axis = 1u;
            break;
        case dna3::TwistAxis::Z:
            out.axis = 2u;
            break;
        case dna3::TwistAxis::Invalid:
        default:
            return out.refuse("the twist axis is Invalid");
        }

        // Driver rows: one joint's quaternion, one row per component.
        const auto rowJoints = solvers.jointIds()[slot];
        const auto rowAttributes = solvers.attributes()[slot];
        const auto rbfPoseIds = solvers.rbfPoseIds()[slot];
        const auto deltas = solvers.deltas()[slot];
        if (rowJoints.length() != rowAttributes.length()) {
            return out.refuse("the driver rows' joints and attributes disagree in length");
        }
        const n2io::LengthType numRows = rowJoints.length();
        n2io::LengthType componentRow[4] = {numRows, numRows, numRows, numRows};
        if (numRows != 4u) {
            return out.refuse("the driver rows are not one joint's quaternion");
        }
        out.driver = rowJoints[0];
        for (n2io::LengthType r = 0; r < numRows; ++r) {
            if (!(rowJoints[r] == out.driver) || isNull(rowJoints[r]) ||
                !inFamily(rowAttributes[r], dna3::JointAttribute::QuaternionX, 4u)) {
                return out.refuse("the driver rows are not one joint's quaternion");
            }
            const std::uint32_t component = componentOf(rowAttributes[r], dna3::JointAttribute::QuaternionX, 4u);
            if (componentRow[component] != numRows) {
                return out.refuse("the driver rows are not one joint's quaternion");
            }
            componentRow[component] = r;
        }
        const n2io::LengthType numPoses = rbfPoseIds.length();
        if (deltas.length() != numRows * numPoses) {
            return out.refuse("the driver matrix is not rows x poses");
        }
        if (!std::isfinite(solvers.weightThresholds()[slot])) {
            return out.refuse("has a weight threshold that is not finite");
        }

        const double tolRadians = toleranceRadians();
        auto rotations = impl::makeVec<RotationRows>(alloc);
        auto linear = impl::makeVec<LinearRow>(alloc);
        auto thetas = impl::makeVec<double>(alloc);
        auto phis = impl::makeVec<double>(alloc);
        auto positive = impl::makeVec<double>(alloc);
        auto negative = impl::makeVec<double>(alloc);
        auto restTwists = impl::makeVec<RestPoseTwist>(alloc);
        auto turns = impl::makeVec<JointTurn>(alloc);
        bool hasRest = false;
        for (n2io::LengthType p = 0; p < numPoses; ++p) {
            tdm::fvec4 target{};
            for (std::uint32_t c = 0; c < 4u; ++c) {
                target[c] = deltas[componentRow[c] * numPoses + p];
                if (!std::isfinite(target[c])) {
                    return out.refuse("has a driver target that is not finite");
                }
            }
            // Two targets for one pose are two laws; one target listed twice is
            // two equal rows of the interpolation matrix, which the evaluator
            // cannot invert.
            for (n2io::LengthType q = 0; q < p; ++q) {
                if (!(rbfPoseIds[q] == rbfPoseIds[p])) {
                    continue;
                }
                for (std::uint32_t c = 0; c < 4u; ++c) {
                    if (deltas[componentRow[c] * numPoses + q] != target[c]) {
                        return out.refuse("is listed twice with different driver targets");
                    }
                }
                return out.refuse("is listed twice, so the interpolation matrix is singular");
            }
            const double theta = twistAngle(target, out.axis);
            const bool rest = std::fabs(theta) <= tolRadians;
            for (std::size_t i = 0; i < out.solverPoses.size(); ++i) {
                if (out.solverPoses[i].theta == theta) {
                    return out.refuse("shares its twist angle with another pose, so the interpolation matrix is singular");
                }
            }
            hasRest = hasRest || rest;

            const Slot at = slotOf([this](std::uint32_t L) { return cfrag.rbfPoses(L); }, chunks, rbfPoseIds[p]);
            if (at.chunk == chunks) {
                return out.refuse("names a pose that does not resolve");
            }
            const auto poses = cfrag.rbfPoses(at.chunk);
            const impl::String poseName = stringOf(poses.names()[at.index], alloc);
            if (poses.inputControlIds()[at.index].length() != 0u) {
                return out.refuse("has input-control multipliers", "pose", poseName);
            }
            const bool shared = poseSharedBeyond(out.solver, rbfPoseIds[p]);
            if (shared && !rest) {
                return out.refuse("is shared with another solver", "pose", poseName);
            }
            const auto outputs = poses.outputRBFControlIds()[at.index];
            const auto weights = poses.outputControlWeights()[at.index];
            if (outputs.length() > 1u) {
                return out.refuse("drives more than one control", "pose", poseName);
            }
            const double scale = static_cast<double>(poses.scales()[at.index]);
            rotations.clear();
            linear.clear();
            // The pose's own residue, folded in below unless its rows outlive the candidate.
            const Residue residueBefore = out.residue;
            out.residue = Residue{};
            n2io::PersistentId control{};
            double controlWeight = 0.0;
            if (outputs.length() == 1u && !isNull(outputs[0])) {
                control = outputs[0];
                controlWeight = weights.length() != 0u ? static_cast<double>(weights[0]) : 1.0;
            }
            if (!std::isfinite(scale) || !std::isfinite(controlWeight)) {
                return out.refuse("has a scale or a control weight that is not finite", "pose", poseName);
            }
            if (!(std::fabs(scale * controlWeight) <= static_cast<double>(std::numeric_limits<float>::max()))) {
                return out.refuse("has a scale and a control weight whose product float does not hold", "pose", poseName);
            }
            // At its own target a pose's solver weight is its scale, which the
            // evaluator keeps only above the weight threshold, in float. Under a
            // threshold that is not negative a pose cut there is cut at every
            // driver twist, so the rows of a rest pose the solver alone lists then
            // weigh nothing; under a negative one its weight returns between the
            // poses, and a pose another solver lists has its control cleared by
            // every solver that writes it, so the last one's value of it stands.
            const float threshold = solvers.weightThresholds()[slot];
            const bool cut = !(poses.scales()[at.index] > threshold);
            if (cut && (!rest || shared || threshold < 0.0f)) {
                return out.refuse("is cut at the solver's weight threshold at its own target", "pose", poseName);
            }
            const double weight = cut ? 0.0 : scale * controlWeight;
            if (!isNull(control) && !gatherRows(out, poseName, control, weight, rotations, linear)) {
                return false;
            }
            out.solverPoses.push_back(SolverPose{theta, scale, control, controlWeight, rotations});

            // The rotation each driven joint receives, as twist about the axis and the swing left over.
            n2io::PersistentId driven{};
            double phi = 0.0;
            for (std::size_t i = 0; i < rotations.size(); ++i) {
                const RotationRows& rows = rotations[i];
                const float w = static_cast<float>(weight);
                double swing = 0.0;
                bool halfTurnOnTheWay = false;
                if (!rows.quaternion) {
                    // The other components' turns bound the swing at every weight up
                    // to the pose's; the swing composed at the pose alone reads a full
                    // turn, back at identity there, as none.
                    for (std::uint32_t c = 0; c < 3u; ++c) {
                        if (c != out.axis) {
                            swing += std::fabs(inRadians(static_cast<double>(rows.values[c] * w), conventions.unit));
                        }
                    }
                } else if (rows.seen != 0xFu) {
                    // An undriven w reads a small component as a half turn.
                    return out.refuse("drives part of a joint's quaternion", "pose", poseName);
                } else if (isZeroRecord(rows.values)) {
                    continue;
                } else {
                    // The lerp's swing grows with the weight until the identity's share
                    // cancels the row's w, at 1 / (1 - |w|), and shrinks past it: a pose
                    // weighted beyond that point swings most on the way, as the row's
                    // vector part alone.
                    const double wAbs = std::fabs(static_cast<double>(rows.values[3]));
                    halfTurnOnTheWay = weight * (1.0 - wAbs) >= 1.0;
                    swing = halfTurnOnTheWay
                                ? swingAngle(tdm::fvec4{rows.values[0], rows.values[1], rows.values[2], 0.0f}, out.axis)
                                : swingAngle(rotationAt(rows, w, conventions), out.axis);
                }
                const double twist = twistAt(rows, w, out.axis, conventions);
                // Near a half turn the component cannot name the winding: a pose
                // that twists from its other axes (two near-half turns compose a
                // twist its own component does not carry) is no twist pose - its
                // interpolation swings wide - and is refused rather than read on
                // either winding.
                if (!rows.quaternion && std::fabs(twist - storedTwistAt(rows, w, out.axis, conventions)) > 0.5 * tdm::pi()) {
                    return out.refuse("twists beyond its twist-axis component's turn", "pose", poseName);
                }
                const double swingInUnit = inRotationMeasure(swing, conventions.unit);
                out.residue.rotation = std::max(out.residue.rotation, swingInUnit);
                if (swing > tolRadians) {
                    return out.refuse("drives another row above tolerance", "pose", poseName, swingInUnit, "rotation");
                }
                double dropped = swing;
                if (std::fabs(twist) > tolRadians) {
                    if (!isNull(driven)) {
                        return out.refuse("drives the twist-axis rotation of two joints", "pose", poseName);
                    }
                    driven = rows.joint;
                    phi = twist;
                } else {
                    // A rotation the candidate drops is bounded as the evaluator makes
                    // it at every weight up to the pose's: Euler rows, which scale with
                    // the weight, by the sum of their components' turns; a quaternion
                    // row by its angle, a half turn where the lerp runs past the
                    // cancellation.
                    if (!rows.quaternion) {
                        dropped = swing + std::fabs(storedTwistAt(rows, w, out.axis, conventions));
                    } else if (halfTurnOnTheWay) {
                        dropped = tdm::pi();
                    } else if (swing != 0.0 && twist != 0.0) {
                        dropped = rotationAngle(rotationAt(rows, w, conventions));
                    } else {
                        dropped = swing + std::fabs(twist);
                    }
                    const double droppedInUnit = inRotationMeasure(dropped, conventions.unit);
                    out.residue.rotation = std::max(out.residue.rotation, droppedInUnit);
                    if (dropped > tolRadians) {
                        return out.refuse("drives another row above tolerance", "pose", poseName, droppedInUnit, "rotation");
                    }
                    if (rest) {
                        restTwists.push_back(RestPoseTwist{rows.joint, poseName, theta, twist});
                    }
                }
                // Euler rows of several poses add before they compose, so what each
                // pose is held to holds between them; quaternion deltas compose, and
                // a joint turns beside the twist by no more than the sum of what
                // each pose turns it.
                if (rows.quaternion) {
                    std::size_t entry = 0;
                    while (entry < turns.size() && !(turns[entry].joint == rows.joint)) {
                        ++entry;
                    }
                    if (entry == turns.size()) {
                        turns.push_back(JointTurn{rows.joint, 0.0});
                    }
                    turns[entry].turn += dropped;
                    if (turns[entry].turn > tolRadians) {
                        return out.refuse("is turned by dropped rows of the poses that compose above tolerance",
                                          "joint",
                                          jointName(rows.joint),
                                          inRotationMeasure(turns[entry].turn, conventions.unit),
                                          "rotation");
                    }
                }
            }
            if (rest) {
                if (!isNull(driven)) {
                    return out.refuse("is the rest pose yet drives the output", "pose", poseName);
                }
                restTwists.push_back(RestPoseTwist{n2io::PersistentId{}, poseName, theta, 0.0});
                if (!shared) {
                    out.privatePoses.push_back(rbfPoseIds[p]);
                    if (outputs.length() == 1u && !isNull(outputs[0]) && !contains(out.privateControls, outputs[0])) {
                        out.privateControls.push_back(outputs[0]);
                    }
                } else {
                    // The rows stay with the pose; the sweep that removes it drops them.
                    if (!contains(out.sharedRestPoses, rbfPoseIds[p])) {
                        out.sharedRestPoses.push_back(rbfPoseIds[p]);
                        out.sharedRestResidues.push_back(out.residue);
                    }
                    out.residue = residueBefore;
                    continue;
                }
            }
            out.residue = maxOf(residueBefore, out.residue);
            if (rest) {
                continue;
            }
            if (isNull(driven)) {
                return out.refuse("drives no twist-axis rotation", "pose", poseName);
            }
            if (!isNull(out.output) && !(out.output == driven)) {
                return out.refuse("drives a different joint than the other poses", "pose", poseName);
            }
            out.output = driven;
            out.privatePoses.push_back(rbfPoseIds[p]);
            if (!contains(out.privateControls, outputs[0])) {
                out.privateControls.push_back(outputs[0]);
            }
            thetas.push_back(theta);
            phis.push_back(phi);
            (theta > 0.0 ? positive : negative).push_back(1.0 + phi / theta);
            ++out.numPoses;
        }
        if (positive.empty()) {
            return out.refuse("has no pose with a positive twist angle");
        }
        if (negative.empty()) {
            return out.refuse("has no pose with a negative twist angle");
        }
        // What holds for one row of one pose holds for the output's rotation
        // across the poses: rows in two blocks are not all in what the
        // evaluator writes.
        {
            const RotationRows* first = nullptr;
            for (std::size_t i = 0; i < out.solverPoses.size(); ++i) {
                const auto& rows = out.solverPoses[i].rotations;
                for (std::size_t j = 0; j < rows.size(); ++j) {
                    if (!(rows[j].joint == out.output)) {
                        continue;
                    }
                    if (first == nullptr) {
                        first = &rows[j];
                    } else if (rows[j].chunk != first->chunk || rows[j].block != first->block) {
                        return out.refuse("the poses drive the output joint's rotation from more than one delta block");
                    }
                }
            }
        }
        // Without a rest pose the blend of the nearest poses across the signs
        // is the line through them, off the law by its value at the origin.
        if (!hasRest) {
            std::size_t nearestNegative = thetas.size();
            std::size_t nearestPositive = thetas.size();
            for (std::size_t i = 0; i < thetas.size(); ++i) {
                if (thetas[i] < 0.0 && (nearestNegative == thetas.size() || thetas[i] > thetas[nearestNegative])) {
                    nearestNegative = i;
                }
                if (thetas[i] > 0.0 && (nearestPositive == thetas.size() || thetas[i] < thetas[nearestPositive])) {
                    nearestPositive = i;
                }
            }
            const double thetaN = thetas[nearestNegative];
            const double thetaP = thetas[nearestPositive];
            const double atOrigin =
                phis[nearestNegative] + (-thetaN) / (thetaP - thetaN) * (phis[nearestPositive] - phis[nearestNegative]);
            if (std::fabs(atOrigin) > tolRadians) {
                return out.refuse("blends its nearest poses across the signs off the law at the origin",
                                  inRotationMeasure(std::fabs(atOrigin), conventions.unit),
                                  "rotation");
            }
        }
        // The kernel radius as the evaluator reads it - the authored angle in
        // radians, or the mean distance over every pair of targets under an
        // automatic radius - must keep every pose's kernel unclamped out to
        // the half turn on the far side of the origin; compared in float, as
        // the evaluator computes.
        {
            float reach = 0.0f;
            double meanDistance = 0.0;
            for (std::size_t i = 0; i < out.solverPoses.size(); ++i) {
                reach = std::max(reach, static_cast<float>(tdm::pi() + std::fabs(out.solverPoses[i].theta)));
                for (std::size_t j = i + 1u; j < out.solverPoses.size(); ++j) {
                    meanDistance += std::fabs(out.solverPoses[i].theta - out.solverPoses[j].theta);
                }
            }
            const std::size_t pairs = out.solverPoses.size() * (out.solverPoses.size() - 1u) / 2u;
            meanDistance /= static_cast<double>(pairs);
            const float radius =
                solvers.automaticRadiusModes()[slot] == dna3::AutomaticRadiusMode::On
                    ? static_cast<float>(meanDistance)
                    : static_cast<float>(inRadians(static_cast<double>(solvers.radii()[slot]), conventions.unit));
            out.kernelRadius = radius;
            if (!(radius >= reach)) {
                return out.refuse("the kernel radius leaves a pose's kernel clamped within the driver's range, so the solver "
                                  "bends between its poses or past them");
            }
            // The evaluator inverts its matrix of float kernels in float: past a
            // condition of the reciprocal of the square root of float's epsilon
            // the inverse keeps fewer than half of float's digits, and its weights
            // are not the interpolation the poses state.
            const std::size_t n = out.solverPoses.size();
            const auto matrix = kernelMatrixOf(out.solverPoses, static_cast<double>(radius), alloc);
            out.kernelInverse = inverseOf(matrix, n, alloc);
            if (out.kernelInverse.empty() || !(rowSumNormOf(matrix, n) * rowSumNormOf(out.kernelInverse, n) <
                                               1.0 / std::sqrt(static_cast<double>(std::numeric_limits<float>::epsilon())))) {
                return out.refuse("the kernel radius, or two poses too close under it, leaves the evaluator's interpolation "
                                  "matrix beyond what float inverts to half its digits");
            }
        }
        double meanPositive = 0.0;
        double meanNegative = 0.0;
        for (std::size_t i = 0; i < positive.size(); ++i) {
            meanPositive += positive[i];
        }
        for (std::size_t i = 0; i < negative.size(); ++i) {
            meanNegative += negative[i];
        }
        meanPositive /= static_cast<double>(positive.size());
        meanNegative /= static_cast<double>(negative.size());
        // Each pose must sit on its sign's law within the tolerance, as an angle.
        for (std::size_t i = 0; i < thetas.size(); ++i) {
            const double w = thetas[i] > 0.0 ? meanPositive : meanNegative;
            const double deviation = std::fabs(phis[i] + (1.0 - w) * thetas[i]);
            if (deviation > tolRadians) {
                return out.refuse("the poses disagree on the retained fraction",
                                  inRotationMeasure(deviation, conventions.unit),
                                  "rotation");
            }
        }
        // A rest pose too, on the output joint: its target off the origin and
        // its output off zero by up to the tolerance each, and a fraction
        // beyond [0, 1] stretches the law's value at the target past that.
        for (std::size_t i = 0; i < restTwists.size(); ++i) {
            if (isNull(restTwists[i].joint)) {
                bool rowed = false;
                for (std::size_t j = 0; j < restTwists.size(); ++j) {
                    rowed = rowed || (restTwists[j].theta == restTwists[i].theta && restTwists[j].joint == out.output);
                }
                if (rowed) {
                    continue;
                }
            } else if (!(restTwists[i].joint == out.output)) {
                continue;
            }
            const double w = restTwists[i].theta > 0.0 ? meanPositive : meanNegative;
            const double deviation = std::fabs(restTwists[i].twist + (1.0 - w) * restTwists[i].theta);
            if (deviation > tolRadians) {
                return out.refuse("is the rest pose yet drives the output off the law at its target",
                                  "pose",
                                  restTwists[i].pose,
                                  inRotationMeasure(deviation, conventions.unit),
                                  "rotation");
            }
        }
        out.positive = static_cast<float>(meanPositive + 0.0);
        out.negative = static_cast<float>(meanNegative + 0.0);
        out.weightThreshold = solvers.weightThresholds()[slot];

        // The output is a co-located, co-oriented child of the driver.
        const Slot outputAt = slotOf([this](std::uint32_t L) { return cfrag.joints(L); }, chunks, out.output);
        if (outputAt.chunk == chunks) {
            return out.refuse("the output joint does not resolve");
        }
        if (outputAt.chunk < chunk) {
            return out.refuse("leaves the LOD axis before the solver does", "output joint", jointName(out.output));
        }
        const auto joints = cfrag.joints(outputAt.chunk);
        if (!(joints.parentIds()[outputAt.index] == out.driver)) {
            return out.refuse("the output joint is not a child of the driver joint");
        }
        const tdm::fvec3 translation = joints.neutralTranslations()[outputAt.index];
        for (std::uint32_t c = 0; c < 3u; ++c) {
            if (!(std::fabs(static_cast<double>(translation[c])) <= tolerance)) {
                return out.refuse("is not co-located with the driver",
                                  "output joint",
                                  jointName(out.output),
                                  std::fabs(static_cast<double>(translation[c])),
                                  "translation");
            }
        }
        const tdm::fvec4 rotation = joints.neutralRotations()[outputAt.index];
        const dna3::JointAttribute4 tags = joints.neutralRotationAttributes()[outputAt.index];
        const tdm::fvec4 neutral = quaternionRotationTags(tags)
                                       ? quaternionOfTaggedRecord(rotation, tags)
                                       : quaternionOfEuler(eulerOfTaggedRecord(rotation, tags), conventions);
        const double neutralAngle = rotationAngle(neutral);
        if (!(neutralAngle <= tolRadians)) {
            return out.refuse("is not co-oriented with the driver",
                              "output joint",
                              jointName(out.output),
                              inRotationMeasure(neutralAngle, conventions.unit),
                              "rotation");
        }
        return true;
    }
};

// Counts the reference cells naming any of `subjects`; `foreign` is the first
// field outside the solver's own rows and the expressions its pose controls
// drive that names one. The cells of the conversion's units - a list's
// slots, the owner key of a name, a LOD set or a mesh count, each nulled or
// erased with its object - are neither counted nor foreign. `types` holds one bit per object type among the subjects
// (its code modulo 64): a cell naming an object of no such type - most of
// a rig's cells name joints, meshes and raw controls - is passed without
// the search.
struct ReferenceCensus : n2io::ReferenceVisitor {
    const pma::Vector<n2io::PersistentId>* subjects;
    std::uint64_t types;
    n2io::SizeType edges;
    const char* foreign;
    bool conversionUnit;

    static std::uint64_t typeBit(const n2io::PersistentId& id) {
        return std::uint64_t{1} << (id.objectType().value & 63u);
    }

    ReferenceCensus(const pma::Vector<n2io::PersistentId>* subjectsIn) :
        subjects{subjectsIn},
        types{0u},
        edges{0u},
        foreign{nullptr},
        conversionUnit{false} {
        for (std::size_t i = 0; i < subjects->size(); ++i) {
            types |= typeBit((*subjects)[i]);
        }
    }

    void onUnitBegin(n2io::UnitKey unit) override {
        n2io::UnitDispatchDetector declared;
        conversionUnit = FormatUnitsSchema::forUnit(unit.type, unit.version, declared);
    }

    bool onEdge(const n2io::PersistentId& /*owner*/,
                const n2io::PersistentId& ref,
                const n2io::ReferenceMetadata& metadata) override {
        if (conversionUnit || (types & typeBit(ref)) == 0u || !contains(*subjects, ref)) {
            return true;
        }
        ++edges;
        const bool own =
            std::strcmp(metadata.field, "rbfPoseIds") == 0 || std::strcmp(metadata.field, "outputRBFControlIds") == 0 ||
            std::strcmp(metadata.field, "outputMLControlIds") == 0 || std::strcmp(metadata.field, "controlIds") == 0 ||
            std::strcmp(metadata.field, "drivingControlIds") == 0 || std::strcmp(metadata.field, "expressionPhaseIds") == 0;
        if (!own && foreign == nullptr) {
            foreign = metadata.field;
        }
        return true;
    }
};

DrivenExpressions drivenExpressionsOf(const dna3::Fragment& cfrag,
                                      const pma::Vector<n2io::PersistentId>& controls,
                                      const pma::PolyAllocator<char>& alloc) {
    DrivenExpressions driven{impl::makeVec<n2io::PersistentId>(alloc), impl::makeVec<n2io::PersistentId>(alloc), 0u};
    {
        const auto phases = cfrag.expressionPhases();
        const auto ids = phases.ids();
        const auto driving = phases.drivingControlIds();
        for (n2io::LengthType p = 0; p < ids.length() && p < driving.length(); ++p) {
            if (!isNull(ids[p]) && contains(controls, driving[p])) {
                driven.phases.push_back(ids[p]);
            }
        }
    }
    if (driven.phases.empty()) {
        return driven;
    }
    driven.edges = driven.phases.size();
    const auto expressions = cfrag.expressions();
    const auto ids = expressions.ids();
    const auto lists = expressions.expressionPhaseIds();
    for (n2io::LengthType e = 0; e < ids.length() && e < lists.length(); ++e) {
        const auto list = lists[e];
        bool every = list.length() != 0u && !isNull(ids[e]);
        for (n2io::LengthType k = 0; k < list.length() && every; ++k) {
            every = contains(driven.phases, list[k]);
        }
        if (every) {
            driven.expressions.push_back(ids[e]);
            N2IO_IGNORE_USELESS_CAST_PUSH
            driven.edges += static_cast<n2io::SizeType>(list.length());
            N2IO_IGNORE_USELESS_CAST_POP
        }
    }
    return driven;
}

// One Loss entry per expression of `driven` and per phase of it no
// expression lists: `owner` names the solver or the pose they went with.
void reportDrivenExpressions(Report& report,
                             const dna3::Fragment& cfrag,
                             const DrivenExpressions& driven,
                             const char* owner,
                             const pma::PolyAllocator<char>& alloc) {
    const char* const why = "alone drove and went with it into the twist, which drives no expression; an RDF export does not "
                            "state it";
    auto listed = impl::makeVec<n2io::PersistentId>(alloc);
    {
        const auto expressions = cfrag.expressions();
        const auto ids = expressions.ids();
        const auto names = expressions.names();
        const auto lists = expressions.expressionPhaseIds();
        for (n2io::LengthType e = 0; e < ids.length() && e < names.length() && e < lists.length(); ++e) {
            if (!contains(driven.expressions, ids[e])) {
                continue;
            }
            const auto list = lists[e];
            listed.insert(listed.end(), list.begin(), list.end());
            char note[512];
            std::snprintf(note,
                          sizeof(note),
                          "expression \"%s\": removed with its %u phase(s), which pose controls of %s %s",
                          stringOf(names[e], alloc).c_str(),
                          static_cast<unsigned>(lists[e].length()),
                          owner,
                          why);
            addNote(report, Report::Code::ExpressionDrivenByRewrittenSolverAlone, note);
        }
    }
    const auto phases = cfrag.expressionPhases();
    const auto ids = phases.ids();
    const auto names = phases.names();
    for (n2io::LengthType p = 0; p < ids.length() && p < names.length(); ++p) {
        if (!contains(driven.phases, ids[p]) || contains(listed, ids[p])) {
            continue;
        }
        char note[512];
        std::snprintf(note,
                      sizeof(note),
                      "expression phase \"%s\": removed - no expression lists it, and a pose control of %s %s",
                      stringOf(names[p], alloc).c_str(),
                      owner,
                      why);
        addNote(report, Report::Code::ExpressionPhaseDrivenByRewrittenSolverAlone, note);
    }
}

// The clause a Rewrite entry ends with where `driven` holds anything; empty
// otherwise.
void drivenExpressionsText(const DrivenExpressions& driven, char* out, std::size_t size) {
    out[0] = '\0';
    if (!driven.phases.empty()) {
        std::snprintf(out,
                      size,
                      ", and %u expressions with %u phases those controls drove",
                      static_cast<unsigned>(driven.expressions.size()),
                      static_cast<unsigned>(driven.phases.size()));
    }
}

// Delta block columns the candidate's private controls key and the cells of
// the expressions those controls drive, with the solver's own rbfPoseIds and
// the poses' outputRBFControlIds the only other references the fragment may
// hold to what the rewrite removes.
struct ReferenceBudget {
    n2io::SizeType expected;
    n2io::SizeType columns;
};

ReferenceBudget referenceBudget(const dna3::Fragment& cfrag, std::uint32_t chunks, const Candidate& cand) {
    ReferenceBudget budget{cand.driven.edges, 0u};
    {
        const Slot at = slotOf([&cfrag](std::uint32_t L) { return cfrag.rbfSolvers(L); }, chunks, cand.solver);
        const auto row = cfrag.rbfSolvers(at.chunk).rbfPoseIds()[at.index];
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            if (contains(cand.privatePoses, row[k])) {
                ++budget.expected;
            }
        }
    }
    for (std::size_t i = 0; i < cand.privatePoses.size(); ++i) {
        const Slot at = slotOf([&cfrag](std::uint32_t L) { return cfrag.rbfPoses(L); }, chunks, cand.privatePoses[i]);
        const auto row = cfrag.rbfPoses(at.chunk).outputRBFControlIds()[at.index];
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            if (contains(cand.privateControls, row[k])) {
                ++budget.expected;
            }
        }
    }
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto blocks = cfrag.deltaBlocks(L).blocks();
        for (n2io::LengthType b = 0; b < blocks.length(); ++b) {
            const auto columns = blocks[b].controlIds();
            for (n2io::LengthType k = 0; k < columns.length(); ++k) {
                if (contains(cand.privateControls, columns[k])) {
                    ++budget.columns;
                }
            }
        }
    }
    budget.expected += budget.columns;
    return budget;
}

// Strip the columns `controls` key from every delta block, then the rows
// those columns alone drove; a block left without rows is erased, and a
// group left without a block joins `emptied` (its entry goes with the
// removal transaction). `dropped` counts the rows erased; false when a
// block edit refused, the edits before it in place.
bool stripColumns(dna3::Fragment& fragment,
                  std::uint32_t chunks,
                  const pma::Vector<n2io::PersistentId>& controls,
                  pma::Vector<n2io::PersistentId>& emptied,
                  n2io::SizeType& dropped,
                  const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const dna3::Fragment& cfrag = fragment;
    dropped = 0u;
    auto touched = impl::makeVec<n2io::PersistentId>(alloc);
    for (std::uint32_t L = 0; L < chunks; ++L) {
        for (n2io::LengthType blockIndex = cfrag.deltaBlocks(L).blocks().length(); blockIndex > 0; --blockIndex) {
            const n2io::LengthType b = blockIndex - 1u;
            auto keptColumns = impl::makeVec<n2io::LengthType>(alloc);
            auto keptControls = impl::makeVec<n2io::PersistentId>(alloc);
            auto keptJoints = impl::makeVec<n2io::PersistentId>(alloc);
            auto keptAttributes = impl::makeVec<dna3::JointAttribute>(alloc);
            auto keptDeltas = impl::makeVec<float>(alloc);
            n2io::PersistentId deltaGroupId{};
            {
                const auto block = cfrag.deltaBlocks(L).blocks()[b];
                deltaGroupId = block.deltaGroupId();
                const auto columnIds = block.controlIds();
                const auto jointIds = block.jointIds();
                const auto attributes = block.attributes();
                const auto deltas = block.deltas();
                const n2io::LengthType columns = columnIds.length();
                auto stripped = impl::makeVec<bool>(alloc);
                for (n2io::LengthType k = 0; k < columns; ++k) {
                    stripped.push_back(contains(controls, columnIds[k]));
                    if (!stripped.back()) {
                        keptColumns.push_back(k);
                        keptControls.push_back(columnIds[k]);
                    }
                }
                if (keptColumns.size() == columns) {
                    continue;
                }
                const n2io::LengthType rows = jointIds.length();
                // The recognizer refused every candidate driving a misshapen block.
                assert(attributes.length() == rows && deltas.length() == rows * columns &&
                       "stripColumns on a matrix the recognizer did not judge");
                if (attributes.length() != rows || deltas.length() != rows * columns) {
                    continue;
                }
                for (n2io::LengthType r = 0; r < rows; ++r) {
                    bool keptNonZero = false;
                    bool strippedNonZero = false;
                    for (n2io::LengthType k = 0; k < columns; ++k) {
                        const bool nonZero = deltas[r * columns + k] != 0.0f;
                        if (stripped[static_cast<std::size_t>(k)]) {
                            strippedNonZero = strippedNonZero || nonZero;
                        } else {
                            keptNonZero = keptNonZero || nonZero;
                        }
                    }
                    const bool dead = !keptNonZero && (strippedNonZero || keptColumns.empty());
                    if (dead) {
                        ++dropped;
                        continue;
                    }
                    keptJoints.push_back(jointIds[r]);
                    keptAttributes.push_back(attributes[r]);
                    for (std::size_t c = 0; c < keptColumns.size(); ++c) {
                        keptDeltas.push_back(deltas[r * columns + keptColumns[c]]);
                    }
                }
            }
            if (!contains(touched, deltaGroupId)) {
                touched.push_back(deltaGroupId);
            }
            // A block stays while a column survives the strip, a zero-row block
            // once every row died: it stores the group's input order.
            if (keptJoints.empty() && keptControls.empty()) {
                if (!fragment.deltaBlocks(L).blocks().remove(b)) {
                    std::fprintf(stderr,
                                 "rewriteHalfRotationsAsTwists: erasing the emptied delta block %u at LOD %u refused; the "
                                 "pass stops\n",
                                 static_cast<unsigned>(b),
                                 L);
                    return false;
                }
                continue;
            }
            // Without propagation, the block refetched after every resize (each
            // may relocate the unit).
            if (!fragment.deltaBlocks(L).blocks()[b].jointIds().resize(keptJoints.size(), n2io::Propagation::Off)) {
                std::fprintf(stderr,
                             "rewriteHalfRotationsAsTwists: resizing the joint rows of delta block %u at LOD %u refused; the "
                             "pass stops\n",
                             static_cast<unsigned>(b),
                             L);
                return false;
            }
            if (!fragment.deltaBlocks(L).blocks()[b].attributes().resize(keptAttributes.size(), n2io::Propagation::Off)) {
                std::fprintf(stderr,
                             "rewriteHalfRotationsAsTwists: resizing the attribute rows of delta block %u at LOD %u refused; "
                             "the pass stops\n",
                             static_cast<unsigned>(b),
                             L);
                return false;
            }
            if (!fragment.deltaBlocks(L).blocks()[b].controlIds().resize(keptControls.size(), n2io::Propagation::Off)) {
                std::fprintf(stderr,
                             "rewriteHalfRotationsAsTwists: resizing the columns of delta block %u at LOD %u refused; the "
                             "pass stops\n",
                             static_cast<unsigned>(b),
                             L);
                return false;
            }
            if (!fragment.deltaBlocks(L).blocks()[b].deltas().resize(keptDeltas.size(), n2io::Propagation::Off)) {
                std::fprintf(stderr,
                             "rewriteHalfRotationsAsTwists: resizing the deltas of delta block %u at LOD %u refused; the pass "
                             "stops\n",
                             static_cast<unsigned>(b),
                             L);
                return false;
            }
            {
                auto column = fragment.deltaBlocks(L).blocks()[b].jointIds();
                for (std::size_t i = 0; i < keptJoints.size(); ++i) {
                    column[i] = keptJoints[i];
                }
            }
            {
                auto column = fragment.deltaBlocks(L).blocks()[b].attributes();
                for (std::size_t i = 0; i < keptAttributes.size(); ++i) {
                    column[i] = keptAttributes[i];
                }
            }
            {
                auto column = fragment.deltaBlocks(L).blocks()[b].controlIds();
                for (std::size_t i = 0; i < keptControls.size(); ++i) {
                    column[i] = keptControls[i];
                }
            }
            {
                auto column = fragment.deltaBlocks(L).blocks()[b].deltas();
                for (std::size_t i = 0; i < keptDeltas.size(); ++i) {
                    column[i] = keptDeltas[i];
                }
            }
        }
    }
    // A touched group with no block left anywhere is emptied.
    for (std::size_t t = 0; t < touched.size(); ++t) {
        bool remains = false;
        for (std::uint32_t L = 0; L < chunks && !remains; ++L) {
            const auto blocks = cfrag.deltaBlocks(L).blocks();
            for (n2io::LengthType b = 0; b < blocks.length() && !remains; ++b) {
                remains = blocks[b].deltaGroupId() == touched[t];
            }
        }
        if (!remains && !contains(emptied, touched[t])) {
            emptied.push_back(touched[t]);
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

// Detach and remove `removed` (dna3algo, transactional; the attached
// extension's recorded slots null with them). False when the pipeline
// refuses.
bool removeObjects(dna3::Fragment& fragment, const pma::Vector<n2io::PersistentId>& removed, pma::MemoryResource* memRes) {
    const auto result =
        dna3algo::remove(&fragment,
                         dna3algo::Select{memRes}.ids(av::ConstArrayView<n2io::PersistentId>{removed.data(), removed.size()}),
                         dna3algo::OnEmpty::Refuse,
                         nullptr,
                         memRes);
    if (result.status != dna3algo::Status::Ok) {
        std::fprintf(stderr,
                     "rewriteHalfRotationsAsTwists: removing %u object(s) refused (%s); the pass stops\n",
                     static_cast<unsigned>(removed.size()),
                     dna3algo::statusName(result.status));
        return false;
    }
    return true;
}

// False when authoring the entry refuses.
bool authorTwist(dna3::Fragment& fragment, const Candidate& cand, const pma::PolyAllocator<char>& alloc) {
    auto inputs = impl::makeVec<n2io::PersistentId>(alloc);
    inputs.push_back(cand.driver);
    auto outputs = impl::makeVec<n2io::PersistentId>(alloc);
    outputs.push_back(cand.output);
    auto weights = impl::makeVec<dna3::TwistWeight>(alloc);
    {
        dna3::TwistWeight weight;
        weight.positive = cand.positive;
        weight.negative = cand.negative;
        weights.push_back(weight);
    }
    // The pass records no legacy order: an unrecorded entry exports after
    // the recorded setups.
    n2io::PersistentId id{};
    return dna3tools::authorTwist(fragment,
                                  cand.chunk,
                                  cand.solverName.data(),
                                  cand.solverName.size(),
                                  cand.twistAxis,
                                  inputs,
                                  outputs,
                                  weights,
                                  dna3::BlendType::CounterRotation,
                                  id);
}

// "units" where the descriptor names no unit.
const char* translationMeasureName(dna3::TranslationMeasure unit) {
    switch (unit) {
    case dna3::TranslationMeasure::CM:
        return "cm";
    case dna3::TranslationMeasure::M:
        return "m";
    case dna3::TranslationMeasure::Invalid:
    default:
        return "units";
    }
}

const char* rotationMeasureName(dna3::RotationMeasure unit) {
    switch (unit) {
    case dna3::RotationMeasure::Degree:
        return "degrees";
    case dna3::RotationMeasure::Radian:
        return "radians";
    case dna3::RotationMeasure::Invalid:
    default:
        return "units";
    }
}

// The unit a residue or a refusal's measure of `kind` is in, empty for a
// scale.
const char* unitOf(const char* kind, const char* translationMeasure, const char* rotationMeasure) {
    return std::strcmp(kind, "translation") == 0 ? translationMeasure
                                                 : (std::strcmp(kind, "rotation") == 0 ? rotationMeasure : "");
}

// The largest residue dropped per kind, each in its unit, the kinds that saw
// none left out: "none" or
// "0.0095 cm (translation), 1.1e-06 degrees (rotation), 1e-07 (scale)".
void
residueText(const Residue& dropped, const char* translationMeasure, const char* rotationMeasure, char* out, std::size_t size) {
    const double values[] = {dropped.translation, dropped.rotation, dropped.scale};
    const char* const kinds[] = {"translation", "rotation", "scale"};
    std::size_t written = 0;
    for (std::size_t i = 0; i < 3u && written < size; ++i) {
        if (values[i] == 0.0) {
            continue;
        }
        const char* const unit = unitOf(kinds[i], translationMeasure, rotationMeasure);
        const int n = std::snprintf(out + written,
                                    size - written,
                                    "%s%.6g%s%s (%s)",
                                    written == 0u ? "" : ", ",
                                    values[i],
                                    unit[0] == '\0' ? "" : " ",
                                    unit,
                                    kinds[i]);
        if (n < 0) {
            break;
        }
        written += static_cast<std::size_t>(n);
    }
    if (written == 0u) {
        std::snprintf(out, size, "none");
    }
}

// A weight at five decimals; float noise below that prints as zero, not as -0.
double shownWeight(float weight) {
    return std::floor(static_cast<double>(weight) * 1e5 + 0.5) / 1e5 + 0.0;
}

bool listsJoint(const n2io::Buffer<n2io::Buffer<const n2io::PersistentId>>& outputs, const n2io::PersistentId& joint) {
    for (n2io::LengthType i = 0; i < outputs.length(); ++i) {
        const auto row = outputs[i];
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            if (row[k] == joint) {
                return true;
            }
        }
    }
    return false;
}

// True when a twist entry in any chunk drives `joint`.
bool twistDrives(const dna3::Fragment& cfrag, std::uint32_t chunks, const n2io::PersistentId& joint) {
    for (std::uint32_t L = 0; L < chunks; ++L) {
        if (listsJoint(cfrag.twists(L).outputJointIds(), joint)) {
            return true;
        }
    }
    return false;
}

bool swingDrives(const dna3::Fragment& cfrag, std::uint32_t chunks, const n2io::PersistentId& joint) {
    for (std::uint32_t L = 0; L < chunks; ++L) {
        if (listsJoint(cfrag.swings(L).outputJointIds(), joint)) {
            return true;
        }
    }
    return false;
}

// True when a swing entry in any chunk reads `joint` about an axis other
// than `axis`: the legacy evaluator folds a twist into the setup of a swing
// on the same input and derives its twist from the swing's axis.
bool swingReadsOnAnotherAxis(const dna3::Fragment& cfrag,
                             std::uint32_t chunks,
                             const n2io::PersistentId& joint,
                             dna3::TwistAxis axis) {
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto swings = cfrag.swings(L);
        const auto inputs = swings.inputJointIds();
        const auto axes = swings.axes();
        const auto n = inputs.length() < axes.length() ? inputs.length() : axes.length();
        for (n2io::LengthType s = 0; s < n; ++s) {
            if (axes[s] == axis) {
                continue;
            }
            const auto row = inputs[s];
            for (n2io::LengthType k = 0; k < row.length(); ++k) {
                if (row[k] == joint) {
                    return true;
                }
            }
        }
    }
    return false;
}

// True when a constraint entry of `entries` on `joint` lists a rotation
// attribute, Euler or quaternion.
template<class TView>
bool constraintRotates(const TView& entries, const n2io::PersistentId& joint) {
    const auto constrained = entries.constrainedJointIds();
    const auto attributes = entries.attributes();
    const auto n = constrained.length() < attributes.length() ? constrained.length() : attributes.length();
    for (n2io::LengthType s = 0; s < n; ++s) {
        if (constrained[s] != joint) {
            continue;
        }
        const auto list = attributes[s];
        for (n2io::LengthType k = 0; k < list.length(); ++k) {
            if (list[k] >= dna3::JointAttribute::EulerX && list[k] <= dna3::JointAttribute::QuaternionW) {
                return true;
            }
        }
    }
    return false;
}

// True when a transform or direction constraint entry in any chunk writes
// `joint`'s rotation.
bool constraintDrives(const dna3::Fragment& cfrag, std::uint32_t chunks, const n2io::PersistentId& joint) {
    for (std::uint32_t L = 0; L < chunks; ++L) {
        if (constraintRotates(cfrag.transformConstraints(L), joint)) {
            return true;
        }
        if (constraintRotates(cfrag.directionConstraints(L), joint)) {
            return true;
        }
    }
    return false;
}

// The refusal the candidate's output joint's non-zero rotation rows earn,
// or null: a row in a column of a control other than the private ones - a
// shared rest pose's included, as the sweep may keep it - rotates the joint
// under another claimant (a block whose matrix is not rows x columns, or
// naming no group, counts as one); a private control's row in a chunk below
// the solver's leaves the LOD axis before the solver does, so the solver
// drove nothing there at the LODs above the row's, where the twist would.
const char* outputRotationRefusal(const dna3::Fragment& cfrag, std::uint32_t chunks, const Candidate& cand) {
    const auto groupIds = cfrag.deltaGroups().ids();
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto blocks = cfrag.deltaBlocks(L).blocks();
        for (n2io::LengthType b = 0; b < blocks.length(); ++b) {
            const auto block = blocks[b];
            const auto groupSlot = groupIds.slot(block.deltaGroupId());
            const auto jointIds = block.jointIds();
            const auto attributes = block.attributes();
            const auto deltas = block.deltas();
            const auto controlIds = block.controlIds();
            const n2io::LengthType columns = groupSlot == n2io::kInvalidSlot ? 0u : controlIds.length();
            const n2io::LengthType rows = std::min(jointIds.length(), attributes.length());
            const bool shaped =
                groupSlot != n2io::kInvalidSlot && jointIds.length() == attributes.length() && deltas.length() == rows * columns;
            for (n2io::LengthType r = 0; r < rows; ++r) {
                if (!(jointIds[r] == cand.output) || !(inFamily(attributes[r], dna3::JointAttribute::EulerX, 3u) ||
                                                       inFamily(attributes[r], dna3::JointAttribute::QuaternionX, 4u))) {
                    continue;
                }
                if (!shaped) {
                    return "rotates under rows of a control the solver does not own";
                }
                for (n2io::LengthType k = 0; k < columns; ++k) {
                    if (deltas[r * columns + k] == 0.0f) {
                        continue;
                    }
                    if (!contains(cand.privateControls, controlIds[k])) {
                        return "rotates under rows of a control the solver does not own";
                    }
                    if (L < cand.chunk) {
                        return "has rotation rows that leave the LOD axis before the solver does";
                    }
                }
            }
        }
    }
    return nullptr;
}

// `rbfSolver "S": not rewritten - [<subject kind> "<subject>" ]<refusal>[ (<measure> > <tolerance>, <kind>)]`,
// the measure and the tolerance each with the unit of the measure's kind.
void reportRefusal(Report& report,
                   const Candidate& cand,
                   double tolerance,
                   const char* translationMeasure,
                   const char* rotationMeasure) {
    char who[256];
    if (cand.subjectKind != nullptr) {
        std::snprintf(who, sizeof(who), "%s \"%s\" ", cand.subjectKind, cand.subject.c_str());
    } else {
        who[0] = '\0';
    }
    char evidence[128];
    if (cand.unit != nullptr) {
        const char* const unit = unitOf(cand.unit, translationMeasure, rotationMeasure);
        const char* const gap = unit[0] == '\0' ? "" : " ";
        std::snprintf(evidence,
                      sizeof(evidence),
                      " (%.6g%s%s > %.6g%s%s, %s)",
                      cand.measure,
                      gap,
                      unit,
                      tolerance,
                      gap,
                      unit,
                      cand.unit);
    } else {
        evidence[0] = '\0';
    }
    char note[640];
    std::snprintf(note,
                  sizeof(note),
                  "rbfSolver \"%s\": not rewritten - %s%s%s",
                  cand.solverName.c_str(),
                  who,
                  cand.refusal,
                  evidence);
    addNote(report, Report::Code::RBFSolverLeftAsItWas, note);
}

const char* const kOwnCellOfAnotherObject =
    "a rbfPoseIds, outputRBFControlIds, outputMLControlIds, controlIds, drivingControlIds or expressionPhaseIds cell of "
    "another object";

}  // namespace

bool rewriteHalfRotations(dna3::Fragment& fragment, float tolerance, Report& report, pma::MemoryResource* memRes) {
    if (!halfRotationToleranceValid(tolerance)) {
        std::fprintf(stderr, "rewriteHalfRotationsAsTwists: the tolerance must be finite and non-negative; refusing\n");
        return false;
    }
    const pma::PolyAllocator<char> alloc{memRes};
    if (!conversionGated(fragment, "rewriteHalfRotationsAsTwists", "pass")) {
        return false;
    }
    const dna3::Fragment& cfrag = fragment;
    {
        const auto descriptor = cfrag.descriptor();
        if (!rotationConventionKnown(descriptor.rotationMeasure(), descriptor.rotationSequence(), descriptor.rotationSigns())) {
            std::fprintf(stderr,
                         "rewriteHalfRotationsAsTwists: the descriptor's rotation unit, sequence or signs name no known value; "
                         "the pass refuses\n");
            return false;
        }
    }
    const auto formatExtension = attachFormatExtension(fragment, memRes);
    const std::uint32_t chunks = cfrag.unitIdSpan();
    // The pass reads a solver's, a pose's and a joint's columns at the slot
    // their ids give: each chunk's tables are shaped to their ids first. One
    // resize of a table refuses where any of its columns diverges from its
    // ids and moves no byte of a whole one.
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto numSolvers = cfrag.rbfSolvers(L).ids().length();
        const auto numPoses = cfrag.rbfPoses(L).ids().length();
        const auto numJoints = cfrag.joints(L).ids().length();
        if ((numSolvers != 0u && !fragment.rbfSolvers(L).names().resize(numSolvers)) ||
            (numPoses != 0u && !fragment.rbfPoses(L).names().resize(numPoses)) ||
            (numJoints != 0u && !fragment.joints(L).names().resize(numJoints))) {
            std::fprintf(stderr,
                         "rewriteHalfRotationsAsTwists: shaping the RBF solvers, RBF poses or joints of chunk %u to their ids "
                         "refused; the pass refuses\n",
                         L);
            return false;
        }
    }
    // The LOD axis, resolved once: a candidate's removal takes poses and
    // controls, never a joint, so the count could not drift mid-rewrite,
    // and one resolution reads as one.
    const std::uint16_t numLODs = resolveNumLODs(cfrag);
    const Judge recognizer{cfrag,
                           chunks,
                           numLODs,
                           static_cast<double>(tolerance),
                           rotationConventionsOf(cfrag),
                           alloc,
                           readFormatLODSets(cfrag, Format::DNA, alloc),
                           readFormatLODSets(cfrag, Format::RDF, alloc)};
    const char* const translationMeasure = translationMeasureName(cfrag.descriptor().translationMeasure());
    const char* const rotationMeasure = rotationMeasureName(recognizer.conventions.unit);

    // Judged first, all of them, through const views: a fragment without an
    // accepted candidate is never marked, let alone changed.
    auto accepted = impl::makeVec<Candidate>(alloc);
    for (std::uint32_t L = 0; L < chunks; ++L) {
        const auto solvers = cfrag.rbfSolvers(L);
        const auto ids = solvers.ids();
        const auto methods = solvers.distanceMethods();
        const n2io::LengthType length = ids.length();
        for (n2io::LengthType s = 0; s < length; ++s) {
            if (methods[s] != dna3::RBFDistanceMethod::TwistAngle || isNull(ids[s])) {
                continue;
            }
            Candidate cand{alloc};
            if (!recognizer.judge(L, s, cand)) {
                reportRefusal(report, cand, static_cast<double>(tolerance), translationMeasure, rotationMeasure);
                continue;
            }
            // Nothing beyond the solver's own rows, the expressions its pose
            // controls alone drive and the conversion's units may name what
            // the rewrite removes.
            cand.driven = drivenExpressionsOf(cfrag, cand.privateControls, alloc);
            auto removed = impl::makeVec<n2io::PersistentId>(alloc);
            removed.push_back(cand.solver);
            removed.insert(removed.end(), cand.privatePoses.begin(), cand.privatePoses.end());
            removed.insert(removed.end(), cand.privateControls.begin(), cand.privateControls.end());
            removed.insert(removed.end(), cand.driven.phases.begin(), cand.driven.phases.end());
            removed.insert(removed.end(), cand.driven.expressions.begin(), cand.driven.expressions.end());
            ReferenceCensus census{&removed};
            if (dna3::introspect(cfrag, &census).status != dna3::Status::Ok) {
                std::fprintf(stderr, "rewriteHalfRotationsAsTwists: the reference walk refused; the pass stops\n");
                return false;
            }
            const ReferenceBudget budget = referenceBudget(cfrag, chunks, cand);
            if (census.edges != budget.expected) {
                char note[512];
                std::snprintf(note,
                              sizeof(note),
                              "rbfSolver \"%s\": not rewritten - it, a pose or a pose control of it, or an expression phase "
                              "such a control drives, is referenced outside the solver's own rows (%s)",
                              cand.solverName.c_str(),
                              census.foreign != nullptr ? census.foreign : kOwnCellOfAnotherObject);
                addNote(report, Report::Code::RBFSolverLeftAsItWas, note);
                continue;
            }
            accepted.push_back(cand);
        }
    }
    // One driver per output joint's rotation: the legacy evaluator summed
    // every row on the joint, while a twist entry overwrites its rotation -
    // a twist or swing entry, a constraint writing the rotation, another
    // TwistAngle solver or a row of a control the solver does not own
    // leaves every claimant alone; a swing reading the driver on another
    // axis would lend the twist its axis, and rows gone at a LOD the solver
    // was active at would gain a rotation there.
    {
        auto kept = impl::makeVec<Candidate>(alloc);
        for (std::size_t i = 0; i < accepted.size(); ++i) {
            Candidate& cand = accepted[i];
            bool twice = false;
            for (std::size_t j = 0; j < accepted.size() && !twice; ++j) {
                twice = j != i && accepted[j].output == cand.output;
            }
            if (twistDrives(cfrag, chunks, cand.output)) {
                cand.refuse("is already a twist entry's output", "joint", recognizer.jointName(cand.output));
            } else if (swingDrives(cfrag, chunks, cand.output)) {
                cand.refuse("is already a swing entry's output", "joint", recognizer.jointName(cand.output));
            } else if (swingReadsOnAnotherAxis(cfrag, chunks, cand.driver, cand.twistAxis)) {
                cand.refuse("is a swing entry's input on another axis", "joint", recognizer.jointName(cand.driver));
            } else if (constraintDrives(cfrag, chunks, cand.output)) {
                cand.refuse("has a constraint entry writing its rotation", "joint", recognizer.jointName(cand.output));
            } else if (twice) {
                cand.refuse("is the output of another TwistAngle solver too", "joint", recognizer.jointName(cand.output));
            } else if (const char* rows = outputRotationRefusal(cfrag, chunks, cand)) {
                cand.refuse(rows, "joint", recognizer.jointName(cand.output));
            } else {
                kept.push_back(cand);
                continue;
            }
            reportRefusal(report, cand, static_cast<double>(tolerance), translationMeasure, rotationMeasure);
        }
        accepted.swap(kept);
    }

    if (accepted.empty()) {
        return true;
    }
    // The rewrite is one transaction over every accepted candidate: the
    // fragment is captured before the first write and restored if any step
    // refuses, so false never leaves a half-rewritten rig. Each sweep's
    // removals - the candidates', then the dead rest poses' - go as one
    // dna3algo transaction after its loop; a refusal there is the pass's.
    auto snapshot = pma::makeScoped<trio::MemoryStream>(memRes);
    if (fragment.save(snapshot.get()).status != dna3::Status::Ok) {
        std::fprintf(stderr, "rewriteHalfRotationsAsTwists: capturing the fragment refused; the pass stops\n");
        return false;
    }
    // The report rolls back with it: the verdicts stay, the rewrite notes go;
    // a restore that refuses leaves the one entry that says so.
    const std::size_t recorded = report.length();
    const auto restore = [&fragment, &snapshot, &report, recorded]() {
        snapshot->seek(0);
        const bool restored = fragment.load(snapshot.get()).supported();
        ReportAccess::withdrawFrom(report, recorded);
        if (!restored) {
            addNote(report,
                    Report::Code::FragmentNotRestored,
                    "fragment: not restored - reloading the capture refused after a rewrite step did; the fragment is "
                    "unusable and must be discarded");
        }
        return false;
    };
    // A removed pose, solver, control or group keeps its index in every
    // format that numbered it.
    if (!materializeIndexOrders(fragment, alloc)) {
        return restore();
    }

    auto sharedRestPoses = impl::makeVec<n2io::PersistentId>(alloc);
    auto sharedRestResidues = impl::makeVec<Residue>(alloc);
    auto removed = impl::makeVec<n2io::PersistentId>(alloc);
    auto emptied = impl::makeVec<n2io::PersistentId>(alloc);
    for (std::size_t i = 0; i < accepted.size(); ++i) {
        const Candidate& cand = accepted[i];
        for (std::size_t k = 0; k < cand.sharedRestPoses.size(); ++k) {
            if (!contains(sharedRestPoses, cand.sharedRestPoses[k])) {
                sharedRestPoses.push_back(cand.sharedRestPoses[k]);
                sharedRestResidues.push_back(cand.sharedRestResidues[k]);
            }
        }
        const impl::String driverName = recognizer.jointName(cand.driver);
        const impl::String outputName = recognizer.jointName(cand.output);
        emptied.clear();
        n2io::SizeType rowsDropped = 0u;
        if (!stripColumns(fragment, chunks, cand.privateControls, emptied, rowsDropped, alloc)) {
            return restore();
        }
        const n2io::SizeType groupsErased = emptied.size();
        const DrivenExpressions& driven = cand.driven;
        removed.push_back(cand.solver);
        removed.insert(removed.end(), cand.privatePoses.begin(), cand.privatePoses.end());
        removed.insert(removed.end(), cand.privateControls.begin(), cand.privateControls.end());
        removed.insert(removed.end(), driven.phases.begin(), driven.phases.end());
        removed.insert(removed.end(), driven.expressions.begin(), driven.expressions.end());
        removed.insert(removed.end(), emptied.begin(), emptied.end());
        if (!authorTwist(fragment, cand, alloc)) {
            return restore();
        }
        char residue[160];
        residueText(cand.residue, translationMeasure, rotationMeasure, residue, sizeof(residue));
        const SolverDifference difference =
            SolverTwist{cand.solverPoses,
                        cand.output,
                        cand.axis,
                        recognizer.conventions,
                        static_cast<double>(cand.kernelRadius),
                        static_cast<double>(cand.weightThreshold),
                        cand.kernelInverse,
                        alloc}
                .differenceFrom(static_cast<double>(cand.positive), static_cast<double>(cand.negative), alloc);
        char drivenText[96];
        drivenExpressionsText(driven, drivenText, sizeof(drivenText));
        char note[1280];
        std::snprintf(
            note,
            sizeof(note),
            "rbfSolver \"%s\" -> twist \"%s\": driver \"%s\", output \"%s\", axis %s, CounterRotation, weights positive "
            "%.5f negative %.5f from %u poses, residue dropped %s; the solver only interpolates the half rotation the "
            "twist is: as the legacy evaluator runs it, about the twist axis it is off the twist by up to %.4g %s between "
            "its poses, %.4g %s at the positive half turn and %.4g %s at the negative - the solver's interpolation, not an "
            "error of the conversion; %u poses, %u pose controls, %u delta-group rows and %u delta groups removed%s",
            cand.solverName.c_str(),
            cand.solverName.c_str(),
            driverName.c_str(),
            outputName.c_str(),
            axisLetter(cand.axis),
            shownWeight(cand.positive),
            shownWeight(cand.negative),
            cand.numPoses,
            residue,
            difference.betweenPoses,
            rotationMeasure,
            difference.positiveHalfTurn,
            rotationMeasure,
            difference.negativeHalfTurn,
            rotationMeasure,
            static_cast<unsigned>(cand.privatePoses.size()),
            static_cast<unsigned>(cand.privateControls.size()),
            static_cast<unsigned>(rowsDropped),
            static_cast<unsigned>(groupsErased),
            drivenText);
        addNote(report, Report::Code::RBFSolverReexpressedAsTwist, note);
        char owner[320];
        std::snprintf(owner, sizeof(owner), "rbfSolver \"%s\"", cand.solverName.c_str());
        reportDrivenExpressions(report, cfrag, driven, owner, alloc);
    }
    if (!removeObjects(fragment, removed, memRes)) {
        return restore();
    }
    removed.clear();

    // A rest pose every rewritten solver shared and nothing else lists is
    // dead once they are gone: removed with its controls, by the same budget;
    // one still referenced stays, its rows with it, under an entry of its own.
    for (std::size_t i = 0; i < sharedRestPoses.size(); ++i) {
        const Slot at = slotOf([&cfrag](std::uint32_t L) { return cfrag.rbfPoses(L); }, chunks, sharedRestPoses[i]);
        if (at.chunk == chunks) {
            continue;
        }
        const impl::String poseName = stringOf(cfrag.rbfPoses(at.chunk).names()[at.index], alloc);
        auto subject = impl::makeVec<n2io::PersistentId>(alloc);
        auto controls = impl::makeVec<n2io::PersistentId>(alloc);
        subject.push_back(sharedRestPoses[i]);
        n2io::SizeType expected = 0u;
        {
            const auto outputs = cfrag.rbfPoses(at.chunk).outputRBFControlIds()[at.index];
            for (n2io::LengthType k = 0; k < outputs.length(); ++k) {
                if (!isNull(outputs[k])) {
                    ++expected;
                    if (!contains(controls, outputs[k])) {
                        controls.push_back(outputs[k]);
                    }
                }
            }
        }
        subject.insert(subject.end(), controls.begin(), controls.end());
        const DrivenExpressions driven = drivenExpressionsOf(cfrag, controls, alloc);
        subject.insert(subject.end(), driven.phases.begin(), driven.phases.end());
        subject.insert(subject.end(), driven.expressions.begin(), driven.expressions.end());
        expected += driven.edges;
        for (std::uint32_t L = 0; L < chunks; ++L) {
            const auto blocks = cfrag.deltaBlocks(L).blocks();
            for (n2io::LengthType b = 0; b < blocks.length(); ++b) {
                const auto columns = blocks[b].controlIds();
                for (n2io::LengthType k = 0; k < columns.length(); ++k) {
                    expected += contains(controls, columns[k]) ? 1u : 0u;
                }
            }
        }
        ReferenceCensus census{&subject};
        if (dna3::introspect(cfrag, &census).status != dna3::Status::Ok) {
            std::fprintf(stderr, "rewriteHalfRotationsAsTwists: the reference walk refused; the pass stops\n");
            return restore();
        }
        if (census.edges != expected) {
            char residue[160];
            residueText(sharedRestResidues[i], translationMeasure, rotationMeasure, residue, sizeof(residue));
            char note[512];
            std::snprintf(note,
                          sizeof(note),
                          "rbfPose \"%s\": kept - referenced beyond the rewritten solvers (%s); its rows stay, residue kept %s",
                          poseName.c_str(),
                          census.foreign != nullptr ? census.foreign : kOwnCellOfAnotherObject,
                          residue);
            addNote(report, Report::Code::RBFPoseReferencedBeyondItsSolvers, note);
            continue;
        }
        emptied.clear();
        n2io::SizeType rowsDropped = 0u;
        if (!stripColumns(fragment, chunks, controls, emptied, rowsDropped, alloc)) {
            return restore();
        }
        const n2io::SizeType groupsErased = emptied.size();
        removed.insert(removed.end(), subject.begin(), subject.end());
        removed.insert(removed.end(), emptied.begin(), emptied.end());
        char residue[160];
        residueText(sharedRestResidues[i], translationMeasure, rotationMeasure, residue, sizeof(residue));
        char drivenText[96];
        drivenExpressionsText(driven, drivenText, sizeof(drivenText));
        char note[512];
        std::snprintf(note,
                      sizeof(note),
                      "rbfPose \"%s\": removed - every solver that listed it was rewritten; residue dropped %s; %u pose "
                      "controls, %u delta-group rows and %u delta groups removed%s",
                      poseName.c_str(),
                      residue,
                      static_cast<unsigned>(controls.size()),
                      static_cast<unsigned>(rowsDropped),
                      static_cast<unsigned>(groupsErased),
                      drivenText);
        addNote(report, Report::Code::RBFPoseRemovedWithItsSolvers, note);
        char owner[320];
        std::snprintf(owner, sizeof(owner), "rbfPose \"%s\"", poseName.c_str());
        reportDrivenExpressions(report, cfrag, driven, owner, alloc);
    }
    if (!removed.empty() && !removeObjects(fragment, removed, memRes)) {
        return restore();
    }
    if (!pruneFormatUnits(fragment, alloc)) {
        return restore();
    }
    // A twist's joints are CoActive where a delta row's are not: the driver
    // pass gives them the LODs the twists are active at; a refused pass rolls the
    // rewrite back. The pass imports no joint list.
    if (impl::authorDriverActivity(fragment, nullptr, report, alloc) != impl::DriverVerdict::Applied) {
        std::fprintf(stderr, "rewriteHalfRotationsAsTwists: the driver pass refused; the rewrite is rolled back\n");
        return restore();
    }
    if (!pruneFormatUnits(fragment, alloc)) {
        return restore();
    }
    return true;
}

bool halfRotationToleranceValid(float tolerance) {
    return std::isfinite(tolerance) && tolerance >= 0.0f;
}

bool rewriteHalfRotationsAsTwists(dna3::Fragment* fragment, float tolerance, Report* report, pma::MemoryResource* memRes) {
    if (fragment == nullptr) {
        std::fprintf(stderr, "rewriteHalfRotationsAsTwists: no fragment; the pass refuses\n");
        return false;
    }
    Report ownReport{memRes};
    return rewriteHalfRotations(*fragment, tolerance, report != nullptr ? *report : ownReport, memRes);
}

}  // namespace dna3tools
