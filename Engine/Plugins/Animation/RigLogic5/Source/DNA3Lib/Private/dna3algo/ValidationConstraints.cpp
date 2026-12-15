// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>
#include <dna3/views/Swings.h>
#include <dna3/views/TransformConstraints.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <tdm/Types.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

bool offsetSourceKnown(dna3::OffsetSource source) {
    switch (source) {
    case dna3::OffsetSource::Stored:
    case dna3::OffsetSource::BindPoseTargetOffsets:
    case dna3::OffsetSource::BindPoseOffset:
        return true;
    case dna3::OffsetSource::Invalid:
        break;
    }
    return false;
}

bool worldUpModeKnown(dna3::WorldUpMode mode) {
    switch (mode) {
    case dna3::WorldUpMode::Object:
    case dna3::WorldUpMode::ObjectRotation:
    case dna3::WorldUpMode::NoUp:
        return true;
    case dna3::WorldUpMode::Invalid:
        break;
    }
    return false;
}

bool interpolationModeKnown(dna3::InterpolationMode mode) {
    switch (mode) {
    case dna3::InterpolationMode::Shortest:
    case dna3::InterpolationMode::Average:
    case dna3::InterpolationMode::Longest:
        return true;
    case dna3::InterpolationMode::Invalid:
        break;
    }
    return false;
}

bool readsUpObject(dna3::WorldUpMode mode) {
    return mode == dna3::WorldUpMode::Object || mode == dna3::WorldUpMode::ObjectRotation;
}

constexpr float kUnitVectorTolerance = 1e-3f;

// A non-finite element is NonFiniteValue's.
bool nonUnitVector(const tdm::fvec3& value) {
    for (tdm::dim_t c = 0; c < 3u; ++c) {
        if (!std::isfinite(value[c])) {
            return false;
        }
    }
    return std::fabs(value.length() - 1.0f) > kUnitVectorTolerance;
}

// |cos| of the angle between two unit-length-within-tolerance vectors: the
// dot over both lengths, so a pair exactly parallel at an admissible length
// reads 1.
bool parallelUnitVectors(const tdm::fvec3& a, const tdm::fvec3& b, float& dot) {
    dot = std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (a.length() * b.length());
    return dot > 1.0f - kUnitVectorTolerance;
}

bool storableAttribute(dna3::JointAttribute attribute) {
    const auto value = static_cast<std::uint8_t>(attribute);
    return value >= static_cast<std::uint8_t>(dna3::JointAttribute::TranslationX) &&
           value <= static_cast<std::uint8_t>(dna3::JointAttribute::ScaleZ);
}

std::uint32_t attributeBit(dna3::JointAttribute attribute) {
    return 1u << static_cast<std::uint32_t>(attribute);
}

bool listsRotation(n2io::Buffer<const dna3::JointAttribute> attributes) {
    const auto length = attributes.length();
    for (LengthType k = 0; k < length; ++k) {
        if (rotationRow(attributes[k])) {
            return true;
        }
    }
    return false;
}

// A constraint table's unit, its label and whether its entries solve a
// direction.
struct ConstraintTable {
    n2io::UnitType type;
    const char* unit;
    bool aim;
};

constexpr ConstraintTable kTransformConstraints{dna3::units::transformConstraintIdTable, "transformConstraints", false};
constexpr ConstraintTable kDirectionConstraints{dna3::units::directionConstraintIdTable, "directionConstraints", true};

// The constraint holding a (joint, attribute) slot and where it sits.
struct ConstraintWriter {
    PersistentId constraint;
    const char* unit;
    std::uint32_t chunk;
    LengthType slot;
};

// The slots of one joint the constraints claim: a bit per attribute tag
// and the writer behind each set bit.
struct ClaimedAttributes {
    std::uint32_t slots = 0u;
    ConstraintWriter writers[dna3::kNumJointAttributes];
};

using ConstraintClaims = pma::UnorderedMap<PersistentId, ClaimedAttributes>;

// A constraint writing a joint and the tag bits it lists for it, a writer
// refused as a duplicate included: the consumer orders every entry by what
// it reads and writes, so the cycle walk sees every entry's edges, not the
// slot holders' alone.
struct JointWriter {
    PersistentId constraint;
    std::uint32_t slots;
};

using JointWriters = pma::UnorderedMap<PersistentId, pma::Vector<JointWriter>>;

void recordWriter(JointWriters& writers, PersistentId joint, PersistentId constraint, dna3::JointAttribute attribute) {
    auto& list = writers[joint];
    for (auto& known : list) {
        if (known.constraint == constraint) {
            known.slots |= attributeBit(attribute);
            return;
        }
    }
    list.push_back(JointWriter{constraint, attributeBit(attribute)});
}

const ConstraintWriter* lowestWriter(const ClaimedAttributes& claimed, std::uint32_t mask) {
    const auto overlap = claimed.slots & mask;
    if (overlap == 0u) {
        return nullptr;
    }
    std::uint32_t index = 0u;
    while (((overlap >> index) & 1u) == 0u) {
        ++index;
    }
    return &claimed.writers[index];
}

// The writer holding `attribute` on the joint, or the one holding the
// rotation representation it excludes; null when the slot is free.
const ConstraintWriter* claimedWriter(const ClaimedAttributes& claimed, dna3::JointAttribute attribute) {
    const ConstraintWriter* exact = lowestWriter(claimed, attributeBit(attribute));
    if (exact != nullptr) {
        return exact;
    }
    const auto family = impl::familyOf(attribute);
    if (family == impl::kEulerFamily) {
        return lowestWriter(claimed, impl::familySlots(impl::kQuaternionFamily));
    }
    if (family == impl::kQuaternionFamily) {
        return lowestWriter(claimed, impl::familySlots(impl::kEulerFamily));
    }
    return nullptr;
}

// The writer holding any rotation attribute of the joint: what a
// whole-rotation writer collides with.
const ConstraintWriter* rotationWriter(const ClaimedAttributes& claimed) {
    return lowestWriter(claimed, impl::familySlots(impl::kEulerFamily) | impl::familySlots(impl::kQuaternionFamily));
}

Issue constraintIssue(IssueCode code,
                      const ConstraintTable& table,
                      std::uint32_t chunk,
                      const char* field,
                      PersistentId constraint,
                      LengthType slot) {
    Issue issue = makeIssue(code, chunk, field);
    issue.unit = table.unit;
    issue.object = constraint;
    issue.index = slot;
    return issue;
}

void reportAttributesInvalid(Reporter& reporter,
                             const ConstraintTable& table,
                             const ConstraintWriter& writer,
                             LengthType position) {
    Issue issue = constraintIssue(IssueCode::ConstraintAttributesInvalid,
                                  table,
                                  writer.chunk,
                                  "attributes",
                                  writer.constraint,
                                  writer.slot);
    issue.subIndex = position;
    reporter.report(issue);
}

// One slot claimed for `writer`; a slot another writer holds reports, the
// refused writer recorded as the joint's all the same into `writers`, null
// where no selected type reads them.
void claimConstraintSlot(Reporter& reporter,
                         ConstraintClaims& claims,
                         JointWriters* writers,
                         PersistentId joint,
                         dna3::JointAttribute attribute,
                         const ConstraintWriter& writer,
                         LengthType position) {
    if (isNull(joint)) {
        return;
    }
    if (writers != nullptr) {
        recordWriter(*writers, joint, writer.constraint, attribute);
    }
    auto& claimed = claims[joint];
    const ConstraintWriter* holder = claimedWriter(claimed, attribute);
    if (holder != nullptr) {
        Issue issue = makeIssue(IssueCode::ConstraintOutputDuplicate, writer.chunk, "attributes");
        issue.unit = writer.unit;
        issue.object = joint;
        issue.reference = holder->constraint;
        issue.index = writer.slot;
        issue.subIndex = position;
        reporter.report(issue);
        return;
    }
    claimed.slots |= attributeBit(attribute);
    claimed.writers[static_cast<std::size_t>(attribute)] = writer;
}

// Every entry's attributes list of one table, checked position by position
// and claimed for the entry; a position reported malformed claims nothing.
// Every entry claims (the claims feed the Whole-extent codes); `checked` =
// the list's own findings are wanted.
template<class TView>
void claimConstraintAttributes(Reporter& reporter,
                               const ConstraintTable& table,
                               std::uint32_t chunk,
                               const TView& view,
                               bool checked,
                               ConstraintClaims& claims,
                               JointWriters* writers) {
    const auto ids = view.ids();
    const auto constrained = view.constrainedJointIds();
    const auto attributes = view.attributes();
    const auto idsLength = ids.length();
    for (LengthType s = 0; s < idsLength && reporter.keepWalking(); ++s) {
        if (isNull(ids[s])) {
            continue;
        }
        const ConstraintWriter writer{ids[s], table.unit, chunk, s};
        const auto list = impl::rowOf(attributes, s);
        const auto length = list.length();
        if (length == 0u) {
            if (checked) {
                reportAttributesInvalid(reporter, table, writer, 0u);
            }
            continue;
        }
        const auto joint = idAt(constrained, s);
        std::uint32_t listed = 0u;
        LengthType quaternionAt[4] = {0u, 0u, 0u, 0u};
        std::size_t numQuaternions = 0u;
        for (LengthType k = 0; k < length && reporter.keepWalking(); ++k) {
            const auto attribute = list[k];
            if (!storableAttribute(attribute)) {
                if (checked) {
                    reportAttributesInvalid(reporter, table, writer, k);
                }
                continue;
            }
            const auto bit = attributeBit(attribute);
            const auto family = impl::familyOf(attribute);
            if ((listed & bit) != 0u || impl::mixesRotationFamilies(listed, family) || (table.aim && !rotationRow(attribute))) {
                if (checked) {
                    reportAttributesInvalid(reporter, table, writer, k);
                }
                continue;
            }
            listed |= bit;
            if (family == impl::kQuaternionFamily) {
                quaternionAt[numQuaternions] = k;
                ++numQuaternions;
                continue;
            }
            claimConstraintSlot(reporter, claims, writers, joint, attribute, writer, k);
        }
        if (numQuaternions == 0u) {
            continue;
        }
        if ((listed & impl::familySlots(impl::kQuaternionFamily)) != impl::familySlots(impl::kQuaternionFamily)) {
            if (checked) {
                reportAttributesInvalid(reporter, table, writer, quaternionAt[0]);
            }
            continue;
        }
        for (std::size_t q = 0; q < numQuaternions && reporter.keepWalking(); ++q) {
            claimConstraintSlot(reporter, claims, writers, joint, list[quaternionAt[q]], writer, quaternionAt[q]);
        }
    }
}

// One dependency edge from `constraint` to `writer`, once per pair.
void addConstraintEdge(AdjacencyMap& edges, PersistentId constraint, PersistentId writer) {
    auto& list = edges[constraint];
    for (const auto& known : list) {
        if (known == writer) {
            return;
        }
    }
    list.push_back(writer);
}

// The dependency edges from `constraint` to every constraint writing
// `joint`; a joint no constraint writes is no edge.
void addConstraintEdges(AdjacencyMap& edges, const JointWriters& writers, PersistentId constraint, PersistentId joint) {
    const auto found = writers.find(joint);
    if (found == writers.end()) {
        return;
    }
    for (const auto& writer : found->second) {
        addConstraintEdge(edges, constraint, writer.constraint);
    }
}

// The parent cell of `joint`: null for a joint no table defines.
PersistentId jointParentOf(const PidToPid& parentOf, PersistentId joint) {
    const auto found = parentOf.find(joint);
    return found == parentOf.end() ? PersistentId{} : found->second;
}

constexpr std::size_t kNoDepth = ~std::size_t{0};

// The steps from `joint` up to its root; kNoDepth when no root is reached
// within the set's joint count (a dangling parent, a parent cycle).
std::size_t chainDepth(const PidToPid& parentOf, PersistentId joint) {
    const std::size_t bound = parentOf.size();
    for (std::size_t depth = 0; depth <= bound; ++depth) {
        const auto parent = jointParentOf(parentOf, joint);
        if (isNull(parent)) {
            return kNoDepth;
        }
        if (parent == joint) {
            return depth;
        }
        joint = parent;
    }
    return kNoDepth;
}

// The deepest common ancestor of two joints whose chains reach a root
// (`aDepth`, `bDepth` their depths): null when their roots differ.
PersistentId commonAncestor(const PidToPid& parentOf, PersistentId a, std::size_t aDepth, PersistentId b, std::size_t bDepth) {
    for (; aDepth > bDepth; --aDepth) {
        a = jointParentOf(parentOf, a);
    }
    for (; bDepth > aDepth; --bDepth) {
        b = jointParentOf(parentOf, b);
    }
    while (a != b) {
        if (aDepth == 0u) {
            return PersistentId{};
        }
        a = jointParentOf(parentOf, a);
        b = jointParentOf(parentOf, b);
        --aDepth;
    }
    return a;
}

// `joint`'s chain up to `stop`, exclusive - the whole chain, root
// included, for a null `stop` - handed to `onJoint` until it returns false,
// the walk's verdict; `joint`'s chain reaches a root and `stop` is on it or
// null.
template<class TOnJoint>
bool forEachChainJoint(const PidToPid& parentOf, PersistentId joint, PersistentId stop, TOnJoint&& onJoint) {
    while (joint != stop) {
        if (!onJoint(joint)) {
            return false;
        }
        const auto parent = jointParentOf(parentOf, joint);
        if (parent == joint) {
            return true;
        }
        joint = parent;
    }
    return true;
}

// The frame a constrained joint's reads compose into: its parent and the
// parent's depth; a root's is null at depth 0.
struct ParentFrame {
    PersistentId joint;
    std::size_t depth;
};

// The joints a read of `joint` composes through into `frame`, handed to
// `onJoint` until it returns false, the walk's verdict, the read joint's
// side first; nothing when the read joint's chain reaches no root. A read of
// the frame's own joint takes the frame's depth: the parent read climbs
// nothing it does not emit.
template<class TOnJoint>
bool forEachPathJoint(const PidToPid& parentOf, PersistentId joint, const ParentFrame& frame, TOnJoint&& onJoint) {
    const auto jointDepth = joint == frame.joint ? frame.depth : chainDepth(parentOf, joint);
    if (jointDepth == kNoDepth) {
        return true;
    }
    const PersistentId ancestor =
        isNull(frame.joint) ? PersistentId{} : commonAncestor(parentOf, joint, jointDepth, frame.joint, frame.depth);
    if (!forEachChainJoint(parentOf, joint, ancestor, onJoint)) {
        return false;
    }
    return isNull(frame.joint) || forEachChainJoint(parentOf, frame.joint, ancestor, onJoint);
}

// One chunk's walk of its constraint paths: every joint a path composes
// through is a step, an edge of the cycle walk's where `writers` is not
// null, counted where `counted`, which stops the walk past
// kMaxNumConstraintPathSteps.
struct PathWalk {
    const JointWriters* writers;
    AdjacencyMap* edges;
    bool counted;
    std::uint64_t numSteps;
};

bool walkStep(PathWalk& walk, PersistentId constraint, PersistentId read) {
    if (walk.writers != nullptr && !isNull(constraint)) {
        addConstraintEdges(*walk.edges, *walk.writers, constraint, read);
    }
    if (!walk.counted) {
        return true;
    }
    ++walk.numSteps;
    return walk.numSteps <= kMaxNumConstraintPathSteps;
}

// False for a joint no table defines, one with a null parent cell and one
// whose parent's chain reaches no root: its reads are no edge.
bool parentFrameOf(const PidToPid& parentOf, PersistentId joint, ParentFrame& frame) {
    const auto parent = jointParentOf(parentOf, joint);
    if (isNull(parent)) {
        return false;
    }
    frame.joint = parent == joint ? PersistentId{} : parent;
    frame.depth = isNull(frame.joint) ? 0u : chainDepth(parentOf, frame.joint);
    return frame.depth != kNoDepth;
}

// Every keyed entry of one table seeds the cycle walk where `walk` takes
// edges, and every entry's targets' paths are walked; false once the walk
// stops.
template<class TView>
bool walkTargetPaths(pma::Vector<PersistentId>& seeds, PathWalk& walk, const PidToPid& parentOf, const TView& view) {
    const auto ids = view.ids();
    const auto constrained = view.constrainedJointIds();
    const auto targets = view.targetJointIds();
    const auto length = ids.length();
    for (LengthType s = 0; s < length; ++s) {
        if (isNull(ids[s]) && !walk.counted) {
            continue;
        }
        if (!isNull(ids[s]) && walk.writers != nullptr) {
            seeds.push_back(ids[s]);
        }
        ParentFrame frame;
        if (!parentFrameOf(parentOf, idAt(constrained, s), frame)) {
            continue;
        }
        const auto onJoint = [&](PersistentId read) { return walkStep(walk, ids[s], read); };
        const auto row = impl::rowOf(targets, s);
        const auto numRows = row.length();
        for (LengthType k = 0; k < numRows; ++k) {
            if (!forEachPathJoint(parentOf, row[k], frame, onJoint)) {
                return false;
            }
        }
    }
    return true;
}

void checkTransformConstraintConfigs(const Context& ctx,
                                     Reporter& reporter,
                                     std::uint32_t chunk,
                                     const dna3::TransformConstraints<dna3::ReadOnly>& entries) {
    const auto ids = entries.ids();
    const auto sources = entries.offsetSources();
    const auto modes = entries.interpolationModes();
    const auto attributes = entries.attributes();
    forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
        if (isNull(ids[s])) {
            return;
        }
        if (!offsetSourceKnown(cellAt(sources, s))) {
            reporter.report(
                constraintIssue(IssueCode::ConstraintConfigInvalid, kTransformConstraints, chunk, "offsetSources", ids[s], s));
        }
        if (listsRotation(impl::rowOf(attributes, s)) && !interpolationModeKnown(cellAt(modes, s))) {
            reporter.report(constraintIssue(IssueCode::ConstraintConfigInvalid,
                                            kTransformConstraints,
                                            chunk,
                                            "interpolationModes",
                                            ids[s],
                                            s));
        }
    });
}

// One aim entry's up object under the modes that read it.
void checkAimUpObject(Reporter& reporter,
                      std::uint32_t chunk,
                      const dna3::DirectionConstraints<dna3::ReadOnly>& aims,
                      LengthType slot) {
    const auto mode = cellAt(aims.worldUpModes(), slot);
    if (worldUpModeKnown(mode) && readsUpObject(mode) && isNull(idAt(aims.upObjectJointIds(), slot))) {
        reporter.report(constraintIssue(IssueCode::ConstraintUpObjectAbsent,
                                        kDirectionConstraints,
                                        chunk,
                                        "upObjectJointIds",
                                        aims.ids()[slot],
                                        slot));
    }
}

// One aim entry's offset source, directions and mode, then its up object.
void checkDirectionConstraint(Reporter& reporter,
                              std::uint32_t chunk,
                              const dna3::DirectionConstraints<dna3::ReadOnly>& aims,
                              LengthType slot,
                              bool values,
                              bool references) {
    if (!values) {
        if (references) {
            checkAimUpObject(reporter, chunk, aims, slot);
        }
        return;
    }
    const auto constraint = aims.ids()[slot];
    const auto source = cellAt(aims.offsetSources(), slot);
    if (!offsetSourceKnown(source) || source == dna3::OffsetSource::BindPoseTargetOffsets) {
        reporter.report(
            constraintIssue(IssueCode::ConstraintConfigInvalid, kDirectionConstraints, chunk, "offsetSources", constraint, slot));
    }
    const auto aim = cellAt(aims.aimVectors(), slot);
    const auto up = cellAt(aims.upVectors(), slot);
    const bool aimUnit = !nonUnitVector(aim);
    const bool upUnit = !nonUnitVector(up);
    if (!aimUnit) {
        Issue issue =
            constraintIssue(IssueCode::ConstraintAimVectorInvalid, kDirectionConstraints, chunk, "aimVectors", constraint, slot);
        issue.measure = aim.length();
        reporter.report(issue);
    }
    if (!upUnit) {
        Issue issue =
            constraintIssue(IssueCode::ConstraintAimVectorInvalid, kDirectionConstraints, chunk, "upVectors", constraint, slot);
        issue.measure = up.length();
        reporter.report(issue);
    }
    float dot = 0.0f;
    if (aimUnit && upUnit && parallelUnitVectors(aim, up, dot)) {
        Issue issue =
            constraintIssue(IssueCode::ConstraintAimVectorInvalid, kDirectionConstraints, chunk, "upVectors", constraint, slot);
        issue.measure = dot;
        reporter.report(issue);
    }
    const auto mode = cellAt(aims.worldUpModes(), slot);
    if (!worldUpModeKnown(mode)) {
        reporter.report(
            constraintIssue(IssueCode::ConstraintConfigInvalid, kDirectionConstraints, chunk, "worldUpModes", constraint, slot));
        return;
    }
    if (mode == dna3::WorldUpMode::ObjectRotation) {
        const auto worldUp = cellAt(aims.worldUpVectors(), slot);
        if (nonUnitVector(worldUp)) {
            Issue issue = constraintIssue(IssueCode::ConstraintAimVectorInvalid,
                                          kDirectionConstraints,
                                          chunk,
                                          "worldUpVectors",
                                          constraint,
                                          slot);
            issue.measure = worldUp.length();
            reporter.report(issue);
        }
    }
    if (references) {
        checkAimUpObject(reporter, chunk, aims, slot);
    }
}

void checkDirectionConstraints(const Context& ctx,
                               Reporter& reporter,
                               std::uint32_t chunk,
                               const dna3::DirectionConstraints<dna3::ReadOnly>& aims,
                               bool values,
                               bool references) {
    const auto ids = aims.ids();
    forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
        if (!isNull(ids[s])) {
            checkDirectionConstraint(reporter, chunk, aims, s, values, references);
        }
    });
}

// Every keyed aim entry's edges to the translation writers of its own
// joint where `walk` takes edges, and every aim entry's up object's path
// under the modes that read it; a mode outside the enum reads nothing.
void walkAimReads(PathWalk& walk, const PidToPid& parentOf, const dna3::DirectionConstraints<dna3::ReadOnly>& aims) {
    const auto ids = aims.ids();
    const auto constrained = aims.constrainedJointIds();
    const auto length = ids.length();
    for (LengthType s = 0; s < length; ++s) {
        if (isNull(ids[s]) && !walk.counted) {
            continue;
        }
        const auto joint = idAt(constrained, s);
        const bool edged = walk.writers != nullptr && !isNull(ids[s]);
        const auto written = edged ? walk.writers->find(joint) : JointWriters::const_iterator{};
        if (edged && written != walk.writers->end()) {
            for (const auto& writer : written->second) {
                if (writer.constraint != ids[s] && (writer.slots & impl::familySlots(impl::kTranslationFamily)) != 0u) {
                    addConstraintEdge(*walk.edges, ids[s], writer.constraint);
                }
            }
        }
        const auto mode = cellAt(aims.worldUpModes(), s);
        ParentFrame frame;
        if (!worldUpModeKnown(mode) || !readsUpObject(mode) || !parentFrameOf(parentOf, joint, frame)) {
            continue;
        }
        const auto onJoint = [&](PersistentId read) { return walkStep(walk, ids[s], read); };
        if (!forEachPathJoint(parentOf, idAt(aims.upObjectJointIds(), s), frame, onJoint)) {
            return;
        }
    }
}

void reportConstraintOutputDuplicate(Reporter& reporter,
                                     const char* unit,
                                     const char* field,
                                     std::uint32_t chunk,
                                     PersistentId joint,
                                     const ConstraintWriter& holder,
                                     LengthType index,
                                     LengthType subIndex) {
    Issue issue = makeIssue(IssueCode::ConstraintOutputDuplicate, chunk, field);
    issue.unit = unit;
    issue.object = joint;
    issue.reference = holder.constraint;
    issue.index = index;
    issue.subIndex = subIndex;
    reporter.report(issue);
}

// Every output joint of a twist or swing table against the claims: the
// entry writes the joint's whole rotation.
template<class TView>
void checkRotationWritersAgainstClaims(Reporter& reporter,
                                       const char* unit,
                                       std::uint32_t chunk,
                                       const TView& view,
                                       const ConstraintClaims& claims) {
    const auto ids = view.ids();
    const auto outputs = view.outputJointIds();
    const auto length = ids.length();
    for (LengthType t = 0; t < length && reporter.keepWalking(); ++t) {
        if (isNull(ids[t])) {
            continue;
        }
        const auto row = impl::rowOf(outputs, t);
        const auto numRows = row.length();
        for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
            const auto found = isNull(row[r]) ? claims.end() : claims.find(row[r]);
            const ConstraintWriter* holder = found == claims.end() ? nullptr : rotationWriter(found->second);
            if (holder != nullptr) {
                reportConstraintOutputDuplicate(reporter, unit, "outputJointIds", chunk, row[r], *holder, t, r);
            }
        }
    }
}

// The twist, swing and ML transform scatter outputs of one frame against
// the claims, then its delta block rows.
void checkClaimsAgainstOtherWriters(Reporter& reporter, const Frame& frame, const ConstraintClaims& claims) {
    const dna3::Fragment& f = *frame.fragment;
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        checkRotationWritersAgainstClaims(reporter, "twists", chunk, f.twists(chunk), claims);
        checkRotationWritersAgainstClaims(reporter, "swings", chunk, f.swings(chunk), claims);
        const auto scatters = f.mlTransformScatters(chunk).transformScatters();
        const auto numScatters = scatters.length();
        for (LengthType s = 0; s < numScatters && reporter.keepWalking(); ++s) {
            const auto row = scatters[s];
            const auto joints = row.outputJointIds();
            const auto attrs = row.outputAttributes();
            const auto numRows = std::min(joints.length(), attrs.length());
            for (LengthType r = 0; r < numRows && reporter.keepWalking(); ++r) {
                if (!storableAttribute(attrs[r])) {
                    continue;
                }
                const auto found = isNull(joints[r]) ? claims.end() : claims.find(joints[r]);
                const ConstraintWriter* holder = found == claims.end() ? nullptr : claimedWriter(found->second, attrs[r]);
                if (holder != nullptr) {
                    reportConstraintOutputDuplicate(reporter,
                                                    "mlTransformScatters",
                                                    "outputAttributes",
                                                    chunk,
                                                    joints[r],
                                                    *holder,
                                                    s,
                                                    r);
                }
            }
        }
        const auto blocks = f.deltaBlocks(chunk).blocks();
        const auto numBlocks = blocks.length();
        for (LengthType b = 0; b < numBlocks && reporter.keepWalking(); ++b) {
            const auto block = blocks[b];
            const auto jointIds = block.jointIds();
            const auto attributes = block.attributes();
            const auto rows = std::min(jointIds.length(), attributes.length());
            for (LengthType r = 0; r < rows && reporter.keepWalking(); ++r) {
                if (!storableAttribute(attributes[r])) {
                    continue;
                }
                const auto found = isNull(jointIds[r]) ? claims.end() : claims.find(jointIds[r]);
                const ConstraintWriter* holder = found == claims.end() ? nullptr : claimedWriter(found->second, attributes[r]);
                if (holder == nullptr) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::ConstraintOutputRowDuplicate, chunk, "jointIds");
                issue.unit = "deltaBlocks";
                issue.object = holder->constraint;
                issue.reference = jointIds[r];
                issue.index = b;
                issue.subIndex = r;
                reporter.report(issue);
            }
        }
    }
}

}  // namespace

// Pass one checks every admitted entry's attributes list and claims every
// entry's slots in walk order; pass two checks each admitted table's
// configuration cells and walks each chunk's paths once, its steps the
// read edges against the claims and, Shapes selected, against the
// ceiling; pass three the twist, swing, scatter and delta block writers
// against them; the edges, collected once some entry claims a slot (no
// writer, no edge), close with the cycle walk. The claims and the edges
// span the set whatever the scope: the codes they feed are Whole-extent.
void checkConstraints(const Context& ctx, Reporter& reporter) {
    const bool values = ctx.config.selects(IssueType::Values);
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool references = ctx.config.selects(IssueType::References);
    const bool graphs = ctx.config.selects(IssueType::Graphs);
    const bool writersChecked = ctx.config.selects(IssueType::Writers);
    auto claims = impl::makeHashed<ConstraintClaims>(ctx.alloc);
    auto writers = impl::makeHashed<JointWriters>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const dna3::Fragment& f = *frame.fragment;
        reporter.setFrame(f);
        for (const auto chunk : frame.chunkIds) {
            if (!(reporter.keepWalking())) {
                break;
            }
            claimConstraintAttributes(reporter,
                                      kTransformConstraints,
                                      chunk,
                                      f.transformConstraints(chunk),
                                      values && unitAdmitted(ctx, frame, kTransformConstraints.type, chunk),
                                      claims,
                                      graphs ? &writers : nullptr);
            claimConstraintAttributes(reporter,
                                      kDirectionConstraints,
                                      chunk,
                                      f.directionConstraints(chunk),
                                      values && unitAdmitted(ctx, frame, kDirectionConstraints.type, chunk),
                                      claims,
                                      graphs ? &writers : nullptr);
        }
    }
    auto seeds = impl::makeVec<PersistentId>(ctx.alloc);
    auto edges = impl::makeHashed<AdjacencyMap>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const dna3::Fragment& f = *frame.fragment;
        reporter.setFrame(f);
        for (const auto chunk : frame.chunkIds) {
            if (!(reporter.keepWalking())) {
                break;
            }
            const auto entries = f.transformConstraints(chunk);
            if (values && unitAdmitted(ctx, frame, kTransformConstraints.type, chunk)) {
                checkTransformConstraintConfigs(ctx, reporter, chunk, entries);
            }
            const auto aims = f.directionConstraints(chunk);
            if ((values || references) && unitAdmitted(ctx, frame, kDirectionConstraints.type, chunk)) {
                checkDirectionConstraints(ctx, reporter, chunk, aims, values, references);
            }
            const bool held = entries.ids().length() != 0u || aims.ids().length() != 0u;
            const bool edged = graphs && !claims.empty();
            PathWalk walk{edged ? &writers : nullptr, &edges, shapes && held && activeAnywhere(frame, chunk), 0u};
            if (held && (edged || walk.counted)) {
                const PidToPid& parentOf = ctx.jointParents();
                if (walkTargetPaths(seeds, walk, parentOf, entries) && walkTargetPaths(seeds, walk, parentOf, aims)) {
                    walkAimReads(walk, parentOf, aims);
                }
            }
            if (walk.numSteps > kMaxNumConstraintPathSteps) {
                Issue issue = makeIssue(IssueCode::NumConstraintPathSteps, chunk, "targetJointIds");
                issue.subIndex = walk.numSteps;
                issue.measure = static_cast<float>(kMaxNumConstraintPathSteps);
                reporter.report(issue);
            }
        }
    }
    if (claims.empty()) {
        return;
    }
    if (writersChecked) {
        for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
            const dna3::Fragment& f = *ctx.frames[fx].fragment;
            reporter.setFrame(f);
            checkClaimsAgainstOtherWriters(reporter, ctx.frames[fx], claims);
        }
    }
    if (graphs) {
        detectCycles(reporter, seeds, edges, IssueCode::ConstraintDependencyCycle, "constrainedJointIds", ctx.alloc);
    }
}

}  // namespace validation

}  // namespace dna3algo
