// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Angles.h"
#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/AnimatedMapMappings.h>
#include <dna3/views/GUIToRawMappings.h>
#include <dna3/views/MLControlScatterProxy.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/RBFPoses.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/Swings.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <tdm/Ang.h>
#include <tdm/Computations.h>
#include <tdm/Quat.h>
#include <tdm/Types.h>
#include <tdm/Vec.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

bool measuresRotation(dna3::RBFDistanceMethod method) {
    return method == dna3::RBFDistanceMethod::Quaternion || method == dna3::RBFDistanceMethod::SwingAngle ||
           method == dna3::RBFDistanceMethod::TwistAngle;
}

bool twistAxisKnown(dna3::TwistAxis axis) {
    return axis == dna3::TwistAxis::X || axis == dna3::TwistAxis::Y || axis == dna3::TwistAxis::Z;
}

bool solverTypeKnown(dna3::RBFSolverType type) {
    return type == dna3::RBFSolverType::Additive || type == dna3::RBFSolverType::Interpolative;
}

bool distanceMethodKnown(dna3::RBFDistanceMethod method) {
    return method == dna3::RBFDistanceMethod::Euclidean || measuresRotation(method);
}

bool functionTypeKnown(dna3::RBFFunctionType type) {
    switch (type) {
    case dna3::RBFFunctionType::Gaussian:
    case dna3::RBFFunctionType::Exponential:
    case dna3::RBFFunctionType::Linear:
    case dna3::RBFFunctionType::Cubic:
    case dna3::RBFFunctionType::Quintic:
        return true;
    case dna3::RBFFunctionType::Invalid:
        break;
    }
    return false;
}

bool normalizeMethodKnown(dna3::RBFNormalizeMethod method) {
    return method == dna3::RBFNormalizeMethod::OnlyNormalizeAboveOne || method == dna3::RBFNormalizeMethod::AlwaysNormalize;
}

bool automaticRadiusKnown(dna3::AutomaticRadiusMode radius) {
    return radius == dna3::AutomaticRadiusMode::On || radius == dna3::AutomaticRadiusMode::Off;
}

// Every configuration cell of every solver names an enumerator.
void checkRBFSolverConfigs(const Context& ctx,
                           Reporter& reporter,
                           std::uint32_t chunk,
                           const dna3::RBFSolvers<dna3::ReadOnly>& solvers) {
    const auto ids = solvers.ids();
    forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
        const char* const invalid[] = {
            solverTypeKnown(cellAt(solvers.solverTypes(), s)) ? nullptr : "solverTypes",
            distanceMethodKnown(cellAt(solvers.distanceMethods(), s)) ? nullptr : "distanceMethods",
            functionTypeKnown(cellAt(solvers.functionTypes(), s)) ? nullptr : "functionTypes",
            normalizeMethodKnown(cellAt(solvers.normalizeMethods(), s)) ? nullptr : "normalizeMethods",
            automaticRadiusKnown(cellAt(solvers.automaticRadiusModes(), s)) ? nullptr : "automaticRadiusModes",
            twistAxisKnown(cellAt(solvers.axes(), s)) ? nullptr : "axes",
        };
        for (const char* field : invalid) {
            if (field == nullptr) {
                continue;
            }
            Issue issue = makeIssue(IssueCode::RBFSolverConfigInvalid, chunk, field);
            issue.object = ids[s];
            issue.index = s;
            reporter.report(issue);
        }
    });
}

// The evaluator's target geometry under a rotation-measuring method: each
// four values of a target in the metric's form is a quaternion (x, y, z,
// w), `axis` the solver's twist axis as a quaternion slot. Where the twist-axis
// component and the scalar part both vanish the swing is the whole
// rotation, negated: the limit the swings of rotations short of the half
// turn converge to.
void swingOf(float* q, std::uint32_t axis) {
    const std::uint32_t a = (axis + 1u) % 3u;
    const std::uint32_t b = (axis + 2u) % 3u;
    const float t = q[axis];
    const float w = q[3];
    const float qa = q[a];
    const float qb = q[b];
    const float magnitude = std::sqrt(t * t + w * w);
    q[3] = -magnitude;
    q[axis] = 0.0f;
    if (magnitude == 0.0f) {
        q[b] = -qb;
        q[a] = -qa;
        return;
    }
    q[b] = (w * qb + t * qa) / -magnitude;
    q[a] = (w * qa - t * qb) / -magnitude;
}

// Slot 0 receives the unwound twist angle in [-pi, pi], the rest 0; a pure
// 180-degree swing about a perpendicular axis has no twist. The closed
// interval is the evaluator's angle form, whose TwistAngle distance is
// |a - b| on angles: exactly -pi stays, where tdm::twist_angle's (-pi, pi]
// would put +pi.
void twistAngleOf(float* q, std::uint32_t axis) {
    const float magnitude = std::sqrt(q[axis] * q[axis] + q[3] * q[3]);
    const float t = magnitude == 0.0f ? 0.0f : q[axis] / magnitude;
    const float w = magnitude == 0.0f ? 1.0f : q[3] / magnitude;
    constexpr float pi = static_cast<float>(tdm::pi());
    float angle = 2.0f * std::atan2(t, w);
    if (angle > pi) {
        angle -= 2.0f * pi;
    } else if (angle < -pi) {
        angle += 2.0f * pi;
    }
    q[0] = angle;
    q[1] = 0.0f;
    q[2] = 0.0f;
    q[3] = 0.0f;
}

// The arc between two quaternions as held, never renormalised: four times
// the arcsine of half the chord from `a` to the nearer of `b` and its
// negation, the half chord cut at a half turn's. Equal quaternions and a
// quaternion and its negation are exactly 0 apart, two zero quaternions
// among them.
float arcLength(const float* a, const float* b) {
    float apart = 0.0f;
    float opposed = 0.0f;
    for (std::uint32_t c = 0; c < 4u; ++c) {
        apart += (a[c] - b[c]) * (a[c] - b[c]);
        opposed += (a[c] + b[c]) * (a[c] + b[c]);
    }
    const float halfTurn = 0.70710678f;
    const float halfChord = std::sqrt(0.25f * (apart < opposed ? apart : opposed));
    return 4.0f * std::asin(halfTurn < halfChord ? halfTurn : halfChord);
}

// Distance between two targets in the metric's form, `width` values each,
// in the evaluator's float arithmetic.
float targetDistance(dna3::RBFDistanceMethod method, const float* a, const float* b, std::size_t width) {
    float sum = 0.0f;
    if (method == dna3::RBFDistanceMethod::Euclidean) {
        for (std::size_t r = 0; r < width; ++r) {
            const float d = a[r] - b[r];
            sum += d * d;
        }
    } else if (method == dna3::RBFDistanceMethod::TwistAngle) {
        for (std::size_t q = 0; q + 4u <= width; q += 4u) {
            const float d = a[q] - b[q];
            sum += d * d;
        }
    } else {
        for (std::size_t q = 0; q + 4u <= width; q += 4u) {
            const float arc = arcLength(a + q, b + q);
            sum += arc * arc;
        }
    }
    return std::sqrt(sum);
}

// One rotation of a rotation-measuring solver's metric: a joint's rows of
// one family by component, n2io::kInvalidSlot where the solver holds none.
struct MetricRotation {
    PersistentId joint;
    bool euler;
    LengthType rows[4];
};

// A rotation-measuring solver's metric as the evaluator maps it: one
// rotation per joint and family in order of first row, a row placed by its
// component wherever it sits - of a repeated row the last - and the rows of
// no rotation left out. The rows naming no joint are one joint's.
// `quaternionOf` and `eulerOf` are scratch.
void mapMetricRotations(n2io::Buffer<const PersistentId> joints,
                        n2io::Buffer<const dna3::JointAttribute> attrs,
                        PidToLength& quaternionOf,
                        PidToLength& eulerOf,
                        pma::Vector<MetricRotation>& rotations) {
    quaternionOf.clear();
    eulerOf.clear();
    for (LengthType r = 0; r < attrs.length(); ++r) {
        if (!rotationRow(attrs[r])) {
            continue;
        }
        const auto family = impl::familyOf(attrs[r]);
        const bool euler = family == impl::kEulerFamily;
        const auto component = static_cast<std::uint32_t>(attrs[r]) - static_cast<std::uint32_t>(impl::familyX(family));
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto next = static_cast<LengthType>(rotations.size());
        const auto found = (euler ? eulerOf : quaternionOf).emplace(joints[r], next);
        if (found.second) {
            rotations.push_back(MetricRotation{joints[r],
                                               euler,
                                               {n2io::kInvalidSlot, n2io::kInvalidSlot, n2io::kInvalidSlot, n2io::kInvalidSlot}});
        }
        rotations[static_cast<std::size_t>(found.first->second)].rows[component] = r;
        N2IO_IGNORE_USELESS_CAST_POP
    }
}

bool holdsEuler(const pma::Vector<MetricRotation>& rotations) {
    for (const auto& rotation : rotations) {
        if (rotation.euler) {
            return true;
        }
    }
    return false;
}

// Pose `pose`'s target in the metric, a quaternion (x, y, z, w) per
// rotation: the quaternion rows as held, a Euler triple converted under
// `convention`, a component without a row the identity's.
void metricTarget(const pma::Vector<MetricRotation>& rotations,
                  n2io::Buffer<const float> deltas,
                  LengthType numPoses,
                  LengthType pose,
                  const impl::RotationConvention& convention,
                  float* target) {
    for (const auto& rotation : rotations) {
        float values[4] = {0.0f, 0.0f, 0.0f, rotation.euler ? 0.0f : 1.0f};
        for (std::uint32_t c = 0; c < 4u; ++c) {
            if (rotation.rows[c] != n2io::kInvalidSlot) {
                values[c] = deltas[rotation.rows[c] * numPoses + pose];
            }
        }
        if (rotation.euler) {
            const tdm::fquat q{impl::toRadians(tdm::fvec3{values[0], values[1], values[2]}, convention.unit),
                               convention.sequence,
                               convention.signs};
            values[0] = q.x;
            values[1] = q.y;
            values[2] = q.z;
            values[3] = q.w;
        }
        for (std::uint32_t c = 0; c < 4u; ++c) {
            target[c] = values[c];
        }
        target += 4;
    }
}

// Every pose against the first, not every pair: a zero distance is an
// equality up to float underflow (up to sign for the quaternions of a
// rotation metric), so the pairs follow, and the pairwise sum would square
// a crafted pose count. The targets go into `scratch`, pose-major, in the
// metric's form: the rows x numPoses matrix transposed under Euclidean,
// `rotations` under a rotation-measuring method, converted as the
// evaluator converts a target.
bool automaticRadiusDegenerate(dna3::RBFDistanceMethod method,
                               dna3::TwistAxis axis,
                               const impl::RotationConvention& convention,
                               LengthType numRows,
                               LengthType numPoses,
                               n2io::Buffer<const float> deltas,
                               const pma::Vector<MetricRotation>& rotations,
                               pma::Vector<float>& scratch) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto rows = static_cast<std::size_t>(numRows);
    const auto poses = static_cast<std::size_t>(numPoses);
    N2IO_IGNORE_USELESS_CAST_POP
    const bool swing = method == dna3::RBFDistanceMethod::SwingAngle;
    const bool twist = method == dna3::RBFDistanceMethod::TwistAngle;
    const std::size_t width = measuresRotation(method) ? rotations.size() * 4u : rows;
    scratch.assign(width * poses, 0.0f);
    for (std::size_t p = 0; p < poses; ++p) {
        float* target = scratch.data() + p * width;
        if (!measuresRotation(method)) {
            for (std::size_t r = 0; r < rows; ++r) {
                target[r] = deltas[r * numPoses + p];
            }
            continue;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        metricTarget(rotations, deltas, numPoses, static_cast<LengthType>(p), convention, target);
        N2IO_IGNORE_USELESS_CAST_POP
        if (swing || twist) {
            const auto slot = static_cast<std::uint32_t>(axis) - 1u;
            for (std::size_t q = 0; q + 4u <= width; q += 4u) {
                if (swing) {
                    swingOf(target + q, slot);
                } else {
                    twistAngleOf(target + q, slot);
                }
            }
        }
    }
    for (std::size_t p = 1; p < poses; ++p) {
        if (targetDistance(method, scratch.data(), scratch.data() + p * width, width) != 0.0f) {
            return false;
        }
    }
    return true;
}

// Whether every pose's target holds pose 0's values, each of them finite.
bool targetsEqual(LengthType numRows, LengthType numPoses, n2io::Buffer<const float> deltas) {
    for (LengthType r = 0; r < numRows; ++r) {
        const float first = deltas[r * numPoses];
        if (!std::isfinite(first)) {
            return false;
        }
        for (LengthType p = 1; p < numPoses; ++p) {
            if (deltas[r * numPoses + p] != first) {
                return false;
            }
        }
    }
    return true;
}

// NonUnitQuaternion over the solver's targets: the quaternion rotations of
// `rotations` that name a joint and hold all four rows.
void checkTargetQuaternions(Reporter& reporter,
                            std::uint32_t chunk,
                            PersistentId solver,
                            LengthType slot,
                            n2io::Buffer<const PersistentId> poses,
                            n2io::Buffer<const float> deltas,
                            const pma::Vector<MetricRotation>& rotations) {
    const LengthType numPoses = poses.length();
    for (LengthType p = 0; p < numPoses && reporter.keepWalking(); ++p) {
        for (const auto& rotation : rotations) {
            const LengthType* rows = rotation.rows;
            if (rotation.euler || isNull(rotation.joint) || rows[0] == n2io::kInvalidSlot || rows[1] == n2io::kInvalidSlot ||
                rows[2] == n2io::kInvalidSlot || rows[3] == n2io::kInvalidSlot) {
                continue;
            }
            const tdm::fvec4 target{deltas[rows[0] * numPoses + p],
                                    deltas[rows[1] * numPoses + p],
                                    deltas[rows[2] * numPoses + p],
                                    deltas[rows[3] * numPoses + p]};
            if (!nonUnitQuaternion(target)) {
                continue;
            }
            Issue issue = makeIssue(IssueCode::NonUnitQuaternion, chunk, "deltas");
            issue.object = solver;
            issue.reference = poses[p];
            issue.index = slot;
            issue.subIndex = p;
            issue.measure = target.length();
            reporter.report(issue);
            break;
        }
    }
}

// Each solver's rows under the row codes, then - for a rotation-measuring
// distance method - every joint's rotation rows complete in the family the
// joint uses (a quaternion row anywhere makes it the quaternion family),
// checked at the joint's first rotation row (its rotation slots clear once
// checked).
void checkRBFSolversFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool values = ctx.config.selects(IssueType::Values);
    const RowKinds rowKinds = rowKindsOf(ctx.config);
    auto slotsOf = impl::makeHashed<PidToSlots>(ctx.alloc);
    auto scratch = impl::makeVec<float>(ctx.alloc);
    auto quaternionOf = impl::makeHashed<PidToLength>(ctx.alloc);
    auto eulerOf = impl::makeHashed<PidToLength>(ctx.alloc);
    auto rotations = impl::makeVec<MetricRotation>(ctx.alloc);
    const auto convention = impl::rotationConventionOf(f);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (!unitAdmitted(ctx, frame, dna3::units::rbfSolverIdTable, chunk)) {
            continue;
        }
        const auto solvers = f.rbfSolvers(chunk);
        if (values) {
            checkRBFSolverConfigs(ctx, reporter, chunk, solvers);
        }
        const auto ids = solvers.ids();
        const auto jointIds = solvers.jointIds();
        const auto attributes = solvers.attributes();
        const auto poses = solvers.rbfPoseIds();
        const auto deltas = solvers.deltas();
        const auto methods = solvers.distanceMethods();
        const auto axes = solvers.axes();
        const auto automaticRadiusModes = solvers.automaticRadiusModes();
        if (jointIds.length() == 0u && attributes.length() == 0u && poses.length() == 0u && deltas.length() == 0u &&
            automaticRadiusModes.length() == 0u) {
            continue;  // not authored for this chunk
        }
        const auto radii = solvers.radii();
        const bool compiled = shapes && activeAnywhere(frame, chunk);
        forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
            const auto joints = impl::rowOf(jointIds, s);
            const auto attrs = impl::rowOf(attributes, s);
            const auto numRows = attrs.length();
            const auto numPoses = impl::rowOf(poses, s).length();
            if (compiled && numPoses > kMaxNumRBFSolverPoses) {
                Issue issue = makeIssue(IssueCode::NumRBFSolverPoses, chunk, "rbfPoseIds");
                issue.object = ids[s];
                issue.index = s;
                issue.subIndex = numPoses;
                issue.measure = static_cast<float>(kMaxNumRBFSolverPoses);
                reporter.report(issue);
            }
            const bool shapeHolds = joints.length() == numRows && impl::rowOf(deltas, s).length() == numRows * numPoses;
            const auto method = cellAt(methods, s);
            const auto axis = cellAt(axes, s);
            // A solver off its shape, without a row or without a pose is not
            // evaluated.
            const bool populated = shapeHolds && numRows != 0u && numPoses != 0u;
            rotations.clear();
            if (values && shapeHolds && measuresRotation(method)) {
                mapMetricRotations(joints, attrs, quaternionOf, eulerOf, rotations);
            }
            bool degenerate = false;
            if (values && s < automaticRadiusModes.length() && automaticRadiusModes[s] == dna3::AutomaticRadiusMode::On) {
                // An unreadable method or axis is RBFSolverConfigInvalid's
                // alone, a Euler triple under an unreadable convention
                // RotationConventionInvalid's.
                const bool measurable =
                    populated && distanceMethodKnown(method) &&
                    ((method != dna3::RBFDistanceMethod::SwingAngle && method != dna3::RBFDistanceMethod::TwistAngle) ||
                     twistAxisKnown(axis)) &&
                    (convention.known || !holdsEuler(rotations));
                if (numPoses < 2u) {
                    Issue issue = makeIssue(IssueCode::RBFAutomaticRadiusUndefined, chunk, "automaticRadiusModes");
                    issue.object = ids[s];
                    issue.index = s;
                    reporter.report(issue);
                } else if (measurable && automaticRadiusDegenerate(method,
                                                                   axis,
                                                                   convention,
                                                                   numRows,
                                                                   numPoses,
                                                                   impl::rowOf(deltas, s),
                                                                   rotations,
                                                                   scratch)) {
                    degenerate = true;
                    Issue issue = makeIssue(IssueCode::RBFAutomaticRadiusDegenerate, chunk, "automaticRadiusModes");
                    issue.object = ids[s];
                    issue.index = s;
                    reporter.report(issue);
                }
            } else if (values && populated && s < automaticRadiusModes.length() &&
                       automaticRadiusModes[s] == dna3::AutomaticRadiusMode::Off && s < radii.length()) {
                const float radius = radii[s];
                if (std::isfinite(radius) && radius <= 0.0f) {
                    Issue issue = makeIssue(IssueCode::RBFRadiusNotPositive, chunk, "radii");
                    issue.object = ids[s];
                    issue.index = s;
                    issue.measure = radius;
                    reporter.report(issue);
                }
            }
            checkTargetQuaternions(reporter, chunk, ids[s], s, impl::rowOf(poses, s), impl::rowOf(deltas, s), rotations);
            if (values && populated && numPoses >= 2u && !degenerate && targetsEqual(numRows, numPoses, impl::rowOf(deltas, s))) {
                Issue issue = makeIssue(IssueCode::RBFPoseTargetsAllEqual, chunk, "deltas");
                issue.severity = Severity::Warning;
                issue.object = ids[s];
                issue.index = s;
                reporter.report(issue);
            }
            slotsOf.clear();
            for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
                const auto joint = r < joints.length() ? joints[r] : PersistentId{};
                IssueCode code;
                if (!rowFinding(slotsOf, shapeHolds, rowKinds, joint, attrs[r], code)) {
                    continue;
                }
                Issue issue = makeIssue(code, chunk, "attributes");
                issue.object = ids[s];
                issue.reference = joint;
                issue.index = s;
                issue.subIndex = r;
                reporter.report(issue);
            }
            if (!shapes || !shapeHolds || !measuresRotation(method)) {
                return;
            }
            const auto eulerSlots = impl::familySlots(impl::kEulerFamily);
            const auto quaternionSlots = impl::familySlots(impl::kQuaternionFamily);
            for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
                const auto joint = joints[r];
                if (isNull(joint) || !rotationRow(attrs[r])) {
                    continue;
                }
                auto& slots = slotsOf[joint];
                const auto rotation = slots & (eulerSlots | quaternionSlots);
                if (rotation == 0u) {
                    continue;  // checked at an earlier row
                }
                slots &= ~(eulerSlots | quaternionSlots);
                const bool quaternion = (rotation & quaternionSlots) != 0u;
                if (quaternion && (rotation & eulerSlots) != 0u) {
                    continue;  // DeltaRowRepresentationMismatch's finding
                }
                const auto required = quaternion ? quaternionSlots : eulerSlots;
                if ((rotation & required) == required) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::RBFRotationRowsIncomplete, chunk, "attributes");
                issue.object = ids[s];
                issue.reference = joint;
                issue.index = s;
                issue.subIndex = r;
                reporter.report(issue);
            }
        });
    }
}

void checkAxes(const Context& ctx,
               Reporter& reporter,
               IssueCode code,
               std::uint32_t chunk,
               n2io::Buffer<const PersistentId> ids,
               n2io::Buffer<const dna3::TwistAxis> axes) {
    forEachAdmittedSlot(ctx, reporter, ids, axes.length(), [&](LengthType t) {
        if (!twistAxisKnown(axes[t])) {
            Issue issue = makeIssue(code, chunk, "axes");
            issue.object = idAt(ids, t);
            issue.index = t;
            reporter.report(issue);
        }
    });
}

// Every output joint listed once and never among the inputs; the later
// listing reports.
void checkOutputsDistinct(const Context& ctx,
                          Reporter& reporter,
                          IssueCode code,
                          std::uint32_t chunk,
                          n2io::Buffer<const PersistentId> ids,
                          n2io::Buffer<n2io::Buffer<const PersistentId>> inputs,
                          n2io::Buffer<n2io::Buffer<const PersistentId>> outputs,
                          PidSet& taken) {
    forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType t) {
        taken.clear();
        insertIds(taken, impl::rowOf(inputs, t));
        const auto out = impl::rowOf(outputs, t);
        const auto numOut = out.length();
        for (LengthType r = 0; r < numOut && reporter.keepWalking(); ++r) {
            if (isNull(out[r]) || taken.insert(out[r]).second) {
                continue;
            }
            Issue issue = makeIssue(code, chunk, "outputJointIds");
            issue.object = ids[t];
            issue.reference = out[r];
            issue.index = t;
            issue.subIndex = r;
            reporter.report(issue);
        }
    });
}

void checkForms(const Context& ctx,
                Reporter& reporter,
                IssueCode code,
                std::uint32_t chunk,
                n2io::Buffer<const PersistentId> ids,
                n2io::Buffer<const dna3::BlendType> forms) {
    forEachAdmittedSlot(ctx, reporter, ids, forms.length(), [&](LengthType t) {
        if (forms[t] != dna3::BlendType::CounterRotation && forms[t] != dna3::BlendType::Direct) {
            Issue issue = makeIssue(code, chunk, "forms");
            issue.object = idAt(ids, t);
            issue.index = t;
            reporter.report(issue);
        }
    });
}

void checkNumInputs(const Context& ctx,
                    Reporter& reporter,
                    IssueCode code,
                    std::uint32_t chunk,
                    n2io::Buffer<const PersistentId> ids,
                    n2io::Buffer<n2io::Buffer<const PersistentId>> inputs) {
    forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType t) {
        const auto listed = impl::rowOf(inputs, t).length();
        if (listed > 1u) {
            Issue issue = makeIssue(code, chunk, "inputJointIds");
            issue.object = ids[t];
            issue.index = t;
            issue.subIndex = listed;
            reporter.report(issue);
        }
    });
}

// An entry of the twist or swing tables writing a joint.
struct TwistSwingWriter {
    PersistentId entry;
    std::size_t frame;
    n2io::UnitType table;
    std::uint32_t chunk;
    LengthType slot;
    // The entry's first listing of the joint.
    LengthType position;
    dna3::LODSet active;
    // Needed for a frame's first and where the configuration does not select
    // Writers: every later writer meets it unasked.
    impl::Need need;
    // The latest writer of the joint at or ahead of this one in its list
    // not known to be unneeded when this one was listed.
    std::size_t latestNeeded;

    bool at(std::size_t fx, n2io::UnitType unit, std::uint32_t unitId, LengthType t) const {
        return frame == fx && table == unit && chunk == unitId && slot == t;
    }
};

constexpr std::size_t kNoEarlier = ~std::size_t{0u};

// The entries writing each joint in the order validate walks them: frame,
// chunk, the twists ahead of the swings, slot.
using TwistSwingWriters = pma::UnorderedMap<PersistentId, pma::Vector<TwistSwingWriter>>;

// One chunk of the twist or swing tables, its entryActivity, and the joint
// list column its reader walks: the outputs where writers are recorded, the
// inputs where drivers are checked. The caller hands in the columns it
// fetched, so no column is fetched twice.
struct TableChunk {
    std::size_t frame;
    n2io::UnitType table;
    const char* unit;
    std::uint32_t unitId;
    dna3::LODSet active;
    n2io::Buffer<const PersistentId> ids;
    n2io::Buffer<n2io::Buffer<const PersistentId>> joints;
};

const char* tableName(n2io::UnitType table) {
    return table == dna3::units::twistIdTable ? "twists" : "swings";
}

TableChunk chunkOf(const Context& ctx,
                   std::size_t fx,
                   std::uint32_t chunk,
                   n2io::UnitType table,
                   n2io::Buffer<const PersistentId> ids,
                   n2io::Buffer<n2io::Buffer<const PersistentId>> joints) {
    return TableChunk{fx, table, tableName(table), chunk, entryActivity(ctx.frames[fx], chunk), ids, joints};
}

// Whether `a` stands first in the finding of the pair it forms with `b`.
bool pairedFirst(const TwistSwingWriter& a, const TwistSwingWriter& b) {
    if (!(a.entry == b.entry)) {
        return impl::idLess(a.entry, b.entry);
    }
    const bool aTwist = a.table == dna3::units::twistIdTable;
    if (aTwist != (b.table == dna3::units::twistIdTable)) {
        return aTwist;
    }
    if (a.slot != b.slot) {
        return a.slot < b.slot;
    }
    return a.chunk < b.chunk;
}

Issue pairIssue(const TwistSwingWriter& x, const TwistSwingWriter& y) {
    const bool xFirst = pairedFirst(x, y);
    const TwistSwingWriter& a = xFirst ? x : y;
    const TwistSwingWriter& b = xFirst ? y : x;
    Issue issue = makeIssue(IssueCode::TwistSwingOutputDuplicate, a.chunk, "outputJointIds");
    issue.unit = tableName(a.table);
    issue.lod = impl::lowestCoActive(x.active, y.active).first;
    issue.object = a.entry;
    issue.reference = b.entry;
    issue.index = a.slot;
    issue.subIndex = a.position;
    return issue;
}

// `writer` paired with each writer of the joint recorded in its frame ahead
// of it that it is active with, those `latestNeeded` chains alone where
// `writer` is not needed: its need asked where it meets a writer not known
// to be needed, an earlier writer's where an unneeded one meets it. Returns
// the need of `writer` as far as the walk asked it.
impl::Need reportWritersMet(Reporter& reporter, pma::Vector<TwistSwingWriter>* listed, const TwistSwingWriter& writer) {
    const auto needed = [&reporter](const TwistSwingWriter& w) {
        return reporter.admits(IssueCode::TwistSwingOutputDuplicate, w.entry) ? impl::Need::Needed : impl::Need::Unneeded;
    };
    impl::Need own = writer.need;
    const auto latestAhead = [listed, &own](std::size_t end) {
        return end == 0u ? kNoEarlier : own != impl::Need::Unneeded ? end - 1u : (*listed)[end - 1u].latestNeeded;
    };
    for (std::size_t e = latestAhead(listed->size());
         e != kNoEarlier && (*listed)[e].frame == writer.frame && reporter.keepWalking();
         e = latestAhead(e)) {
        TwistSwingWriter& earlier = (*listed)[e];
        if (!impl::coActive(earlier.active, writer.active)) {
            continue;
        }
        if (earlier.need != impl::Need::Needed && own == impl::Need::Unasked) {
            own = needed(writer);
        }
        if (own == impl::Need::Unneeded && earlier.need == impl::Need::Unasked) {
            earlier.need = needed(earlier);
        }
        if (own != impl::Need::Unneeded || earlier.need == impl::Need::Needed) {
            reporter.report(pairIssue(earlier, writer));
        }
    }
    return own;
}

// Every joint each entry of one chunk writes recorded, the entry once per
// joint however often it lists it (an entry's own repeats are
// TwistOutputNotDistinct's or SwingOutputNotDistinct's); where `checked`,
// paired first with the writers it meets. A chunk entryActivity places nowhere writes nothing.
void recordChunkWriters(Reporter& reporter, TwistSwingWriters& writers, const TableChunk& chunk, bool checked) {
    if (!impl::anyLOD(chunk.active)) {
        return;
    }
    const auto length = chunk.ids.length();
    for (LengthType t = 0; t < length && reporter.keepWalking(); ++t) {
        const auto out = impl::rowOf(chunk.joints, t);
        const auto numOut = out.length();
        for (LengthType r = 0; r < numOut && reporter.keepWalking(); ++r) {
            if (isNull(out[r])) {
                continue;
            }
            auto& listed = writers[out[r]];
            if (!listed.empty() && listed.back().at(chunk.frame, chunk.table, chunk.unitId, t)) {
                continue;
            }
            const bool earlier = !listed.empty() && listed.back().frame == chunk.frame;
            TwistSwingWriter writer{chunk.ids[t],
                                    chunk.frame,
                                    chunk.table,
                                    chunk.unitId,
                                    t,
                                    r,
                                    chunk.active,
                                    checked && earlier ? impl::Need::Unasked : impl::Need::Needed,
                                    listed.size()};
            if (checked) {
                writer.need = reportWritersMet(reporter, &listed, writer);
            }
            if (writer.need == impl::Need::Unneeded) {
                writer.latestNeeded = listed.back().latestNeeded;
            }
            listed.push_back(writer);
        }
    }
}

void checkTwistSwingFrame(const Context& ctx, Reporter& reporter, std::size_t fx, TwistSwingWriters& writers) {
    const Frame& frame = ctx.frames[fx];
    const dna3::Fragment& f = *frame.fragment;
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const bool writersChecked = ctx.config.selects(IssueType::Writers);
    const bool collecting = writersChecked || ctx.config.selects(IssueType::Graphs);
    auto taken = impl::makeHashed<PidSet>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        const auto twists = f.twists(chunk);
        const auto ids = twists.ids();
        const bool twistsChecked = unitAdmitted(ctx, frame, dna3::units::twistIdTable, chunk);
        if (twistsChecked && values) {
            checkAxes(ctx, reporter, IssueCode::TwistAxisInvalid, chunk, ids, twists.axes());
        }
        if (twistsChecked && shapes) {
            checkNumInputs(ctx, reporter, IssueCode::NumTwistInputs, chunk, ids, twists.inputJointIds());
        }
        if (twistsChecked && uniqueness) {
            checkOutputsDistinct(ctx,
                                 reporter,
                                 IssueCode::TwistOutputNotDistinct,
                                 chunk,
                                 ids,
                                 twists.inputJointIds(),
                                 twists.outputJointIds(),
                                 taken);
        }
        if (collecting) {
            recordChunkWriters(reporter,
                               writers,
                               chunkOf(ctx, fx, chunk, dna3::units::twistIdTable, ids, twists.outputJointIds()),
                               writersChecked);
        }
        if (twistsChecked && values) {
            checkForms(ctx, reporter, IssueCode::TwistFormInvalid, chunk, ids, twists.forms());
        }
        const auto swings = f.swings(chunk);
        const bool swingsChecked = unitAdmitted(ctx, frame, dna3::units::swingIdTable, chunk);
        if (swingsChecked && values) {
            checkAxes(ctx, reporter, IssueCode::SwingAxisInvalid, chunk, swings.ids(), swings.axes());
            checkForms(ctx, reporter, IssueCode::SwingFormInvalid, chunk, swings.ids(), swings.forms());
        }
        if (swingsChecked && shapes) {
            checkNumInputs(ctx, reporter, IssueCode::NumSwingInputs, chunk, swings.ids(), swings.inputJointIds());
        }
        if (swingsChecked && uniqueness) {
            checkOutputsDistinct(ctx,
                                 reporter,
                                 IssueCode::SwingOutputNotDistinct,
                                 chunk,
                                 swings.ids(),
                                 swings.inputJointIds(),
                                 swings.outputJointIds(),
                                 taken);
        }
        if (collecting) {
            recordChunkWriters(reporter,
                               writers,
                               chunkOf(ctx, fx, chunk, dna3::units::swingIdTable, swings.ids(), swings.outputJointIds()),
                               writersChecked);
        }
    }
}

// Every driver cell of one chunk against the writers of the set, the
// entry's own outputs aside.
void checkDrivers(const Context& ctx, Reporter& reporter, const TwistSwingWriters& writers, const TableChunk& chunk) {
    if (!impl::anyLOD(chunk.active)) {
        return;
    }
    const dna3::LODSet& active = chunk.active;
    forEachAdmittedSlot(ctx, reporter, chunk.ids, chunk.ids.length(), [&](LengthType t) {
        const auto in = impl::rowOf(chunk.joints, t);
        const auto numIn = in.length();
        for (LengthType k = 0; k < numIn && reporter.keepWalking(); ++k) {
            const auto found = isNull(in[k]) ? writers.end() : writers.find(in[k]);
            if (found == writers.end()) {
                continue;
            }
            for (const TwistSwingWriter& writer : found->second) {
                if (writer.at(chunk.frame, chunk.table, chunk.unitId, t) || !impl::coActive(writer.active, active)) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::TwistSwingDependencyChain, chunk.unitId, "inputJointIds");
                issue.unit = chunk.unit;
                issue.object = chunk.ids[t];
                issue.reference = writer.entry;
                issue.index = t;
                issue.subIndex = k;
                reporter.report(issue);
                break;
            }
        }
    });
}

void checkTwistSwingChains(const Context& ctx, Reporter& reporter, const TwistSwingWriters& writers) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        reporter.setFrame(*frame.fragment);
        for (const auto chunk : frame.chunkIds) {
            if (!(reporter.keepWalking())) {
                break;
            }
            if (unitAdmitted(ctx, frame, dna3::units::twistIdTable, chunk)) {
                const auto twists = frame.fragment->twists(chunk);
                checkDrivers(ctx,
                             reporter,
                             writers,
                             chunkOf(ctx, fx, chunk, dna3::units::twistIdTable, twists.ids(), twists.inputJointIds()));
            }
            if (unitAdmitted(ctx, frame, dna3::units::swingIdTable, chunk)) {
                const auto swings = frame.fragment->swings(chunk);
                checkDrivers(ctx,
                             reporter,
                             writers,
                             chunkOf(ctx, fx, chunk, dna3::units::swingIdTable, swings.ids(), swings.inputJointIds()));
            }
        }
    }
}

}  // namespace

void checkTwistSwing(const Context& ctx, Reporter& reporter) {
    auto writers = impl::makeHashed<TwistSwingWriters>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        reporter.setFrame(*ctx.frames[fx].fragment);
        checkTwistSwingFrame(ctx, reporter, fx, writers);
    }
    if (ctx.config.selects(IssueType::Graphs) && !writers.empty() && reporter.keepWalking()) {
        checkTwistSwingChains(ctx, reporter, writers);
    }
}

namespace {

// The resident rbfPoses unit of `frame` holding `pose`, a chunk stating no
// LOD aside; false for a pose no such unit holds. `slot` indexes the pose's
// columns.
bool poseSlotOf(const Frame& frame, PersistentId pose, std::uint32_t& poseChunk, LengthType& slot) {
    for (const auto chunk : frame.chunkIds) {
        if (!activeAnywhere(frame, chunk)) {
            continue;
        }
        slot = slotOf(frame.fragment->rbfPoses(chunk).ids(), pose);
        if (slot != n2io::kInvalidSlot) {
            poseChunk = chunk;
            return true;
        }
    }
    return false;
}

// The frame holding `pose`: `own` first, then the frame the pose's
// partition names (its slot map answers in O(1)), then the other frames of
// the set in order; nullptr for a pose no frame holds.
const Frame* poseFrameOf(const Context& ctx, const Frame& own, PersistentId pose, std::uint32_t& poseChunk, LengthType& slot) {
    if (poseSlotOf(own, pose, poseChunk, slot)) {
        return &own;
    }
    const Frame* assigner = nullptr;
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& other = ctx.frames[fx];
        const dna3::Fragment& f = *other.fragment;
        if (&other != &own && pose.databaseId() == f.databaseId() && pose.assetId() == f.assetId() &&
            pose.fragmentId() == f.fragmentId()) {
            assigner = &other;
            break;
        }
    }
    if (assigner != nullptr && poseSlotOf(*assigner, pose, poseChunk, slot)) {
        return assigner;
    }
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& other = ctx.frames[fx];
        if (&other != &own && &other != assigner && poseSlotOf(other, pose, poseChunk, slot)) {
            return &other;
        }
    }
    return nullptr;
}

// A pose a solver lists, where the walk found it: the frame holding it, its
// unit and slot there, and that unit's control columns.
struct ListedPose {
    PersistentId id;
    const Frame* holder;
    std::uint32_t chunk;
    LengthType slot;
    n2io::Buffer<n2io::Buffer<const PersistentId>> inputControlIds;
    n2io::Buffer<n2io::Buffer<const PersistentId>> outputRBFControlIds;
};

// visit(solver, s, p, pose) for every pose the keyed solvers of `chunk`
// of `frame` list, in solver slot and rbfPoseIds order, until it returns
// false. A chunk stating no LOD lists nothing, and a pose no
// validated fragment holds is not visited. The columns are fetched when the
// walk enters a unit, not per pose.
template<class TVisit>
void forEachListedPose(const Context& ctx, const Frame& frame, std::uint32_t chunk, TVisit&& visit) {
    if (!activeAnywhere(frame, chunk)) {
        return;
    }
    const auto solvers = frame.fragment->rbfSolvers(chunk);
    const auto ids = solvers.ids();
    const auto rbfPoseIds = solvers.rbfPoseIds();
    const auto length = ids.length();
    ListedPose pose{};
    for (LengthType s = 0; s < length; ++s) {
        const auto solver = ids[s];
        if (isNull(solver)) {
            continue;
        }
        const auto poses = impl::rowOf(rbfPoseIds, s);
        const auto numPoses = poses.length();
        for (LengthType p = 0; p < numPoses; ++p) {
            std::uint32_t poseChunk = 0u;
            LengthType slot = n2io::kInvalidSlot;
            const Frame* holder = poseFrameOf(ctx, frame, poses[p], poseChunk, slot);
            if (holder == nullptr) {
                continue;
            }
            if (holder != pose.holder || poseChunk != pose.chunk) {
                const auto unit = holder->fragment->rbfPoses(poseChunk);
                pose.inputControlIds = unit.inputControlIds();
                pose.outputRBFControlIds = unit.outputRBFControlIds();
            }
            pose.id = poses[p];
            pose.holder = holder;
            pose.chunk = poseChunk;
            pose.slot = slot;
            if (!visit(solver, s, p, pose)) {
                return;
            }
        }
    }
}

// Every resident solver's poses in unit, solver slot, rbfPoseIds and output
// column order: a control's first writing solver claims it, any other
// solver writing it reports, under the frame holding the pose.
void checkRBFSolverWritersFrame(const Context& ctx,
                                Reporter& reporter,
                                const Frame& frame,
                                const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& f = *frame.fragment;
    auto writerOf = impl::makeHashed<PidToPid>(alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        forEachListedPose(ctx, frame, chunk, [&](PersistentId solver, LengthType, LengthType, const ListedPose& pose) {
            const auto outputs = impl::rowOf(pose.outputRBFControlIds, pose.slot);
            const auto numOutputs = outputs.length();
            for (LengthType k = 0; k < numOutputs && reporter.keepWalking(); ++k) {
                const auto control = outputs[k];
                if (isNull(control)) {
                    continue;
                }
                const auto claim = writerOf.emplace(control, solver);
                if (claim.second || claim.first->second == solver) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::RBFSolverOutputDuplicate, pose.chunk, "rbfPoses.outputRBFControlIds");
                issue.object = control;
                issue.reference = claim.first->second;
                issue.index = pose.slot;
                issue.subIndex = k;
                reporter.setFrame(*pose.holder->fragment);
                reporter.report(issue);
                reporter.setFrame(f);
            }
            return reporter.keepWalking();
        });
    }
}

// A node of the solver dependency graph: a solver or a control by its id,
// a pose by its id and the frame holding it. A pose is two nodes - its
// multipliers, which the solvers listing it read through, and its outputs,
// which they write through - or every solver would depend on itself
// through each pose it lists.
struct SolverGraphNode {
    enum class Role : std::uint32_t {
        Solver,
        Control,
        PoseMultipliers,
        PoseOutputs
    };

    PersistentId id;
    std::uint32_t frame;
    Role role;

    bool operator==(const SolverGraphNode& other) const {
        return id == other.id && frame == other.frame && role == other.role;
    }
};

struct SolverGraphNodeHash {
    std::size_t operator()(const SolverGraphNode& node) const {
        const std::hash<PersistentId> hashId;
        return combineHash(combineHash(hashId(node.id), node.frame), static_cast<std::size_t>(node.role));
    }
};

using SolverGraph = impl::Map<SolverGraphNode, pma::Vector<SolverGraphNode>, SolverGraphNodeHash>;

// Solver -> the multipliers of each pose it lists -> each control they
// name -> the outputs of each pose writing it -> each solver listing that
// pose. The relays lead only forward, multipliers to a control to outputs
// to a solver, so every cycle passes a solver and at most three relays
// lie between two solvers. A pose's cells enter at its first listing and
// every later listing is one edge each way, so the graph is linear in the
// listings and the cells however many solvers share a pose.
void checkRBFSolverCycles(const Context& ctx, Reporter& reporter) {
    auto multipliers = impl::makeHashed<PidSet>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            const auto inputs = frame.fragment->rbfPoses(chunk).inputControlIds();
            const auto numPoses = inputs.length();
            for (LengthType p = 0; p < numPoses; ++p) {
                const auto row = inputs[p];
                const auto length = row.length();
                for (LengthType k = 0; k < length; ++k) {
                    const PersistentId control = row[k];
                    if (!isNull(control)) {
                        multipliers.insert(control);
                    }
                }
            }
        }
    }
    if (multipliers.empty()) {
        return;
    }
    using Role = SolverGraphNode::Role;
    auto seeds = impl::makeVec<SolverGraphNode>(ctx.alloc);
    auto edges = impl::makeHashed<SolverGraph>(ctx.alloc);
    bool written = false;
    for (const Frame& frame : ctx.frames) {
        for (const auto chunk : frame.chunkIds) {
            forEachListedPose(ctx, frame, chunk, [&](PersistentId solver, LengthType, LengthType, const ListedPose& pose) {
                const auto holder = static_cast<std::uint32_t>(frameIndexOf(ctx, *pose.holder));
                const SolverGraphNode lister{solver, 0u, Role::Solver};
                const SolverGraphNode multiplied{pose.id, holder, Role::PoseMultipliers};
                const SolverGraphNode writing{pose.id, holder, Role::PoseOutputs};
                // Whether the pose writes a control some multiplier names.
                bool writes = false;
                auto reads = edges.find(multiplied);
                if (reads == edges.end()) {
                    const auto outputs = impl::rowOf(pose.outputRBFControlIds, pose.slot);
                    const auto numOutputs = outputs.length();
                    for (LengthType k = 0; k < numOutputs; ++k) {
                        if (multipliers.count(outputs[k]) != 0u) {
                            const SolverGraphNode control{outputs[k], 0u, Role::Control};
                            edges[control].push_back(writing);
                            writes = true;
                        }
                    }
                    auto& controls = edges[multiplied];
                    const auto inputs = impl::rowOf(pose.inputControlIds, pose.slot);
                    const auto numInputs = inputs.length();
                    for (LengthType k = 0; k < numInputs; ++k) {
                        if (!isNull(inputs[k])) {
                            const SolverGraphNode control{inputs[k], 0u, Role::Control};
                            controls.push_back(control);
                        }
                    }
                    reads = edges.find(multiplied);
                    written = written || writes;
                } else {
                    writes = edges.find(writing) != edges.end();
                }
                if (!reads->second.empty()) {
                    if (seeds.empty() || !(seeds.back() == lister)) {
                        seeds.push_back(lister);
                    }
                    edges[lister].push_back(multiplied);
                }
                if (writes) {
                    edges[writing].push_back(lister);
                }
                return true;
            });
        }
    }
    if (!written) {
        return;
    }
    // The solvers each solver was reported as depending on.
    auto reported = impl::makeHashed<pma::UnorderedMap<PersistentId, PidSet>>(ctx.alloc);
    detectCycles(
        reporter,
        seeds,
        edges,
        [](const SolverGraphNode& node) { return node.role == Role::Solver; },
        [&](const SolverGraphNode& object, const SolverGraphNode& reference) {
            // Two poses or two controls between one pair of solvers are two back edges.
            if (!reported[object.id].insert(reference.id).second) {
                return;
            }
            Issue issue = makeIssue(IssueCode::RBFSolverDependencyCycle, 0u, "rbfPoses.inputControlIds");
            issue.object = object.id;
            issue.reference = reference.id;
            reporter.report(issue);
        },
        ctx.alloc);
}

}  // namespace

void checkRBFSolvers(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        if (selectsAny(ctx.config, {IssueType::Shapes, IssueType::Values, IssueType::Uniqueness})) {
            checkRBFSolversFrame(ctx, reporter, ctx.frames[fx]);
        }
        if (ctx.config.selects(IssueType::Writers)) {
            checkRBFSolverWritersFrame(ctx, reporter, ctx.frames[fx], ctx.alloc);
        }
    }
    if (ctx.config.selects(IssueType::Graphs) && reporter.keepWalking()) {
        checkRBFSolverCycles(ctx, reporter);
    }
}

namespace {

// The fragment's identity as a PersistentId: the object half null.
PersistentId fragmentIdentity(const dna3::Fragment& f) {
    return PersistentId::make(f.databaseId(), f.assetId(), f.fragmentId(), dna3::objects::Invalid, 0u);
}

}  // namespace

void checkWriters(const Context& ctx, Reporter& reporter) {
    if (ctx.frames.size() < 2u) {
        return;
    }
    auto writerOf = impl::makeHashed<PidToLength>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        const auto write = [&](PersistentId id, std::uint32_t chunk, const char* field, LengthType index, LengthType subIndex) {
            if (isNull(id) || !reporter.keepWalking()) {
                return;
            }
            const auto found = writerOf.find(id);
            if (found == writerOf.end()) {
                writerOf.emplace(id, fx);
                return;
            }
            if (found->second == fx) {
                return;
            }
            Issue issue = makeIssue(IssueCode::DuplicateWriter, chunk, field);
            issue.object = id;
            N2IO_IGNORE_USELESS_CAST_PUSH
            issue.reference = fragmentIdentity(*ctx.frames[static_cast<std::size_t>(found->second)].fragment);
            N2IO_IGNORE_USELESS_CAST_POP
            issue.index = index;
            issue.subIndex = subIndex;
            reporter.report(issue);
        };
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            if (activeAnywhere(ctx.frames[fx], chunk)) {
                const auto entries = f.guiToRawMappings(chunk).mappings();
                const auto numEntries = entries.length();
                for (LengthType m = 0; m < numEntries; ++m) {
                    write(entries[m].rawControlId, chunk, "guiToRawMappings.rawControlId", m, 0u);
                }
            }
            // A pose writes through the solver listing it, wherever the pose
            // is stored: the write is the solver's fragment's.
            forEachListedPose(ctx, ctx.frames[fx], chunk, [&](PersistentId, LengthType s, LengthType p, const ListedPose& pose) {
                const auto row = impl::rowOf(pose.outputRBFControlIds, pose.slot);
                const auto numRows = row.length();
                for (LengthType k = 0; k < numRows; ++k) {
                    write(row[k], chunk, "rbfSolvers.rbfPoseIds", s, p);
                }
                return reporter.keepWalking();
            });
            if (activeAnywhere(ctx.frames[fx], chunk)) {
                const auto scatters = f.mlControlScatters(chunk).controlScatters();
                const auto length = scatters.length();
                for (LengthType o = 0; o < length; ++o) {
                    const auto row = scatters[o].outputMLControlIds();
                    const auto numRows = row.length();
                    for (LengthType k = 0; k < numRows; ++k) {
                        write(row[k], chunk, "mlControlScatters.outputMLControlIds", o, k);
                    }
                }
            }
            if (activeAnywhere(ctx.frames[fx], chunk)) {
                const auto entries = f.animatedMapMappings(chunk).mappings();
                const auto length = entries.length();
                for (LengthType m = 0; m < length; ++m) {
                    write(entries[m].animatedMapId, chunk, "animatedMapMappings.animatedMapId", m, 0u);
                }
            }
        }
    }
}

}  // namespace validation

}  // namespace dna3algo
