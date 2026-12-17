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
#include <dna3/views/JointSymmetries.h>
#include <dna3/views/Joints.h>
#include <dna3/views/SplitJoints.h>
#include <dna3/views/SplitMapMaskProxy.h>
#include <dna3/views/SplitMapMasks.h>
#include <dna3/views/TransformConstraints.h>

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

bool rotationRow(dna3::JointAttribute attr) {
    const auto value = static_cast<std::uint8_t>(attr);
    return value >= static_cast<std::uint8_t>(dna3::JointAttribute::EulerX) &&
           value <= static_cast<std::uint8_t>(dna3::JointAttribute::QuaternionW);
}

RowKinds rowKindsOf(const ValidationConfig& config) {
    return RowKinds{config.selects(IssueType::Values), config.selects(IssueType::Uniqueness), config.selects(IssueType::Shapes)};
}

bool rowFinding(PidToSlots& slotsOf,
                bool shapeHolds,
                const RowKinds& kinds,
                PersistentId joint,
                dna3::JointAttribute attr,
                IssueCode& code) {
    const auto value = static_cast<std::uint8_t>(attr);
    if (value < static_cast<std::uint8_t>(dna3::JointAttribute::TranslationX) ||
        value > static_cast<std::uint8_t>(dna3::JointAttribute::ScaleZ)) {
        code = IssueCode::UnknownDeltaGroupAttribute;
        return kinds.unknown;
    }
    if (!kinds.tracked() || !shapeHolds || isNull(joint)) {
        return false;
    }
    auto& slots = slotsOf[joint];
    if ((slots & (1u << value)) != 0u) {
        code = IssueCode::DeltaGroupDuplicateRow;
        return kinds.duplicate;
    }
    const bool mixed = impl::mixesRotationFamilies(slots, impl::familyOf(attr));
    slots |= 1u << value;
    if (mixed) {
        code = IssueCode::DeltaRowRepresentationMismatch;
        return kinds.mismatch;
    }
    return false;
}

namespace {

// A joint's components: translation, rotation (either family), scale.
constexpr std::size_t kNumComponents = 3u;

// The component a row belongs to; kNumComponents for a tag outside
// TranslationX .. ScaleZ.
std::size_t componentIndexOf(dna3::JointAttribute attr) {
    const auto value = static_cast<std::uint8_t>(attr);
    if (value < static_cast<std::uint8_t>(dna3::JointAttribute::TranslationX) ||
        value > static_cast<std::uint8_t>(dna3::JointAttribute::ScaleZ)) {
        return kNumComponents;
    }
    if (value < static_cast<std::uint8_t>(dna3::JointAttribute::EulerX)) {
        return 0u;
    }
    return value < static_cast<std::uint8_t>(dna3::JointAttribute::ScaleX) ? 1u : 2u;
}

// Per component of a joint, the block of the fragment first holding one of
// its rows, in chunk then block order, and whether a second block was
// reported.
struct ComponentBlocks {
    PersistentId group[kNumComponents];
    std::uint32_t chunk[kNumComponents];
    LengthType block[kNumComponents];
    bool held[kNumComponents];
    bool reported[kNumComponents];
};

using JointComponentBlocks = pma::UnorderedMap<PersistentId, ComponentBlocks>;

void checkComponentRowBlocks(Reporter& reporter, const Frame& frame, const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& f = *frame.fragment;
    auto blocksOf = impl::makeHashed<JointComponentBlocks>(alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        const auto blocks = f.deltaBlocks(chunk).blocks();
        const auto numBlocks = blocks.length();
        for (LengthType b = 0; b < numBlocks && reporter.keepWalking(); ++b) {
            const auto block = blocks[b];
            if (impl::groupSlotOf(f, block) == n2io::kInvalidSlot) {
                continue;
            }
            const auto attributes = block.attributes();
            const auto jointIds = block.jointIds();
            const auto rows = std::min(attributes.length(), jointIds.length());
            for (LengthType entry = 0; entry < rows && reporter.keepWalking(); ++entry) {
                const std::size_t component = componentIndexOf(attributes[entry]);
                if (component == kNumComponents || isNull(jointIds[entry])) {
                    continue;
                }
                auto found = blocksOf.find(jointIds[entry]);
                if (found == blocksOf.end()) {
                    const ComponentBlocks none = {};
                    found = blocksOf.emplace(jointIds[entry], none).first;
                }
                ComponentBlocks& first = found->second;
                if (!first.held[component]) {
                    first.held[component] = true;
                    first.group[component] = block.deltaGroupId();
                    first.chunk[component] = chunk;
                    first.block[component] = b;
                    continue;
                }
                if ((first.chunk[component] == chunk && first.block[component] == b) || first.reported[component]) {
                    continue;
                }
                first.reported[component] = true;
                Issue issue = makeIssue(IssueCode::DeltaGroupComponentRowsSplit, chunk, "attributes");
                issue.object = jointIds[entry];
                issue.reference = first.group[component];
                issue.index = b;
                issue.subIndex = entry;
                issue.measure = static_cast<float>(first.chunk[component]);
                reporter.report(issue);
            }
        }
    }
}

void checkDeltaGroupsFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const bool references = ctx.config.selects(IssueType::References);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const RowKinds rowKinds = rowKindsOf(ctx.config);
    const FragmentStamp home = stampOf(f);
    auto slotsOf = impl::makeHashed<PidToSlots>(ctx.alloc);
    auto blockOf = impl::makeHashed<PidToLength>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        const bool unitChecked = unitAdmitted(ctx, frame, dna3::units::deltaBlock, chunk);
        blockOf.clear();
        const auto blocks = f.deltaBlocks(chunk).blocks();
        const auto numBlocks = blocks.length();
        for (LengthType b = 0; b < numBlocks && reporter.keepWalking(); ++b) {
            const auto block = blocks[b];
            const auto attributes = block.attributes();
            const auto jointIds = block.jointIds();
            const auto entryLength = attributes.length();
            const auto group = block.deltaGroupId();
            const bool blockChecked = unitChecked && objectAdmitted(ctx, group);
            if (blockChecked && references && entryLength != 0u && group.objectType() == dna3::objects::DeltaGroup &&
                ofAnotherFragment(home, group)) {
                Issue issue = makeIssue(IssueCode::DeltaBlockOutsideGroupFragment, chunk, "deltaGroupId");
                issue.object = group;
                issue.index = b;
                reporter.report(issue);
            }
            if (uniqueness) {
                const auto slot = impl::groupSlotOf(f, block);
                if (slot != n2io::kInvalidSlot) {
                    const auto first = blockOf.find(group);
                    if (first == blockOf.end()) {
                        blockOf.emplace(group, b);
                    } else if (blockChecked) {
                        Issue issue = makeIssue(IssueCode::DeltaGroupDuplicateBlock, chunk, "deltaGroupId");
                        issue.object = group;
                        issue.index = b;
                        issue.subIndex = first->second;
                        reporter.report(issue);
                    }
                }
            }
            const auto controls = block.controlIds();
            const auto width = controls.length();
            const bool shapeHolds = jointIds.length() == entryLength && block.deltas().length() == entryLength * width;
            for (LengthType k = 0; blockChecked && uniqueness && k < width && reporter.keepWalking(); ++k) {
                if (impl::firstNamingOf(controls, k) == k) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::DeltaGroupDuplicateColumn, chunk, "controlIds");
                issue.object = group;
                issue.reference = controls[k];
                issue.index = b;
                issue.subIndex = k;
                reporter.report(issue);
            }
            if (!unitChecked || !rowKinds.any()) {
                continue;
            }
            slotsOf.clear();
            for (LengthType entry = 0; entry < entryLength && reporter.keepWalking(); ++entry) {
                const auto joint = entry < jointIds.length() ? jointIds[entry] : PersistentId{};
                IssueCode code;
                if (!objectAdmitted(ctx, joint) || !rowFinding(slotsOf, shapeHolds, rowKinds, joint, attributes[entry], code)) {
                    continue;
                }
                Issue issue = makeIssue(code, chunk, "attributes");
                issue.object = joint;
                issue.index = b;
                issue.subIndex = entry;
                reporter.report(issue);
            }
        }
    }
    if (ctx.config.selects(IssueType::Shapes)) {
        checkComponentRowBlocks(reporter, frame, ctx.alloc);
    }
}

}  // namespace

void checkDeltaGroups(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkDeltaGroupsFrame(ctx, reporter, ctx.frames[fx]);
    }
}

namespace {

// One unit's first write of a joint's rotation, in walk order
// (`sequence`): the writer's object and where it sits, the unit (`table`,
// `chunk`) and its activity; `own` when the fragment's joint table holds the
// joint.
struct RotationWrite {
    PersistentId joint;
    PersistentId writer;
    std::size_t frame;
    std::size_t sequence;
    n2io::UnitType table;
    dna3::LODSet activity;
    bool own;
    const char* unit;
    const char* field;
    std::uint32_t chunk;
    LengthType index;
    LengthType subIndex;
};

using RotationWrites = pma::Vector<RotationWrite>;

// A unit writing a joint another fragment holds, beside a unit of that
// fragment writing it too and active at a LOD the first is: the two writes.
struct RotationOverlay {
    const RotationWrite* other;
    const RotationWrite* own;
};

bool sameUnit(const RotationWrite& a, const RotationWrite& b) {
    return a.frame == b.frame && a.table == b.table && a.chunk == b.chunk;
}

bool unitBefore(const RotationWrite& a, const RotationWrite& b) {
    if (a.frame != b.frame) {
        return a.frame < b.frame;
    }
    return a.table != b.table ? a.table < b.table : a.chunk < b.chunk;
}

// By the overlaying unit, then the overlaid one, then joint order (the
// writes are stored in it).
bool overlaidBefore(const RotationOverlay& a, const RotationOverlay& b) {
    if (!sameUnit(*a.other, *b.other)) {
        return unitBefore(*a.other, *b.other);
    }
    return !sameUnit(*a.own, *b.own) ? unitBefore(*a.own, *b.own) : a.other < b.other;
}

// A write of `joint` by the unit (`table`, `chunk`) of `fx`, unless the
// fragment's latest write is that unit's of that joint already; a unit of
// a chunk stating no LOD writes nothing.
void addRotationWrite(RotationWrites& writes,
                      std::size_t fx,
                      n2io::UnitType table,
                      const dna3::LODSets& sets,
                      PersistentId joint,
                      PersistentId writer,
                      const char* unit,
                      const char* field,
                      std::uint32_t chunk,
                      LengthType index,
                      LengthType subIndex) {
    const dna3::LODSet activity = impl::lodSetOf(sets, true, chunk);
    if (isNull(joint) || !impl::anyLOD(activity)) {
        return;
    }
    const RotationWrite write{joint, writer, fx, writes.size(), table, activity, false, unit, field, chunk, index, subIndex};
    if (!writes.empty() && writes.back().joint == joint && sameUnit(writes.back(), write)) {
        return;
    }
    writes.push_back(write);
}

bool earlierFragment(const Context& ctx, std::size_t a, std::size_t b) {
    const dna3::Fragment& fa = *ctx.frames[a].fragment;
    const dna3::Fragment& fb = *ctx.frames[b].fragment;
    return fa.assetId() != fb.assetId() ? fa.assetId() < fb.assetId() : fa.fragmentId() < fb.fragmentId();
}

template<class TView>
void collectOutputRotations(RotationWrites& writes,
                            std::size_t fx,
                            n2io::UnitType table,
                            const dna3::LODSets& sets,
                            const char* unit,
                            std::uint32_t chunk,
                            const TView& view) {
    const auto ids = view.ids();
    const auto outputs = view.outputJointIds();
    const auto length = ids.length();
    for (LengthType t = 0; t < length; ++t) {
        if (isNull(ids[t])) {
            continue;
        }
        const auto row = impl::rowOf(outputs, t);
        const auto numRows = row.length();
        for (LengthType r = 0; r < numRows; ++r) {
            addRotationWrite(writes, fx, table, sets, row[r], ids[t], unit, "outputJointIds", chunk, t, r);
        }
    }
}

// The frame whose joint table holds each joint of the set, the earlier
// fragment's for a joint two tables hold.
PidToLength collectJointHolders(const Context& ctx) {
    auto holderOf = impl::makeHashed<PidToLength>(ctx.alloc);
    N2IO_IGNORE_USELESS_CAST_PUSH
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        const auto holder = static_cast<LengthType>(fx);
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto ids = f.joints(chunk).ids();
            const auto length = ids.length();
            for (LengthType i = 0; i < length; ++i) {
                if (isNull(ids[i])) {
                    continue;
                }
                const auto held = holderOf.emplace(ids[i], holder);
                if (!held.second && earlierFragment(ctx, fx, static_cast<std::size_t>(held.first->second))) {
                    held.first->second = holder;
                }
            }
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    return holderOf;
}

// Every rotation write of the set, each unit's first of a joint kept,
// ordered by joint, then by fragment, the earlier fragment first, then by
// unit.
RotationWrites collectRotationWrites(const Context& ctx) {
    RotationWrites writes{RotationWrites::allocator_type{ctx.alloc}};
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const dna3::Fragment& f = *frame.fragment;
        for (const auto chunk : frame.chunkIds) {
            const auto blocks = f.deltaBlocks(chunk).blocks();
            const auto numBlocks = blocks.length();
            for (LengthType b = 0; b < numBlocks; ++b) {
                const auto block = blocks[b];
                const auto attributes = block.attributes();
                const auto jointIds = block.jointIds();
                const auto rows = std::min(attributes.length(), jointIds.length());
                for (LengthType r = 0; r < rows; ++r) {
                    if (rotationRow(attributes[r])) {
                        addRotationWrite(writes,
                                         fx,
                                         dna3::units::deltaBlock,
                                         frame.sets,
                                         jointIds[r],
                                         block.deltaGroupId(),
                                         "deltaBlocks",
                                         "attributes",
                                         chunk,
                                         b,
                                         r);
                    }
                }
            }
            collectOutputRotations(writes, fx, dna3::units::twistIdTable, frame.sets, "twists", chunk, f.twists(chunk));
            collectOutputRotations(writes, fx, dna3::units::swingIdTable, frame.sets, "swings", chunk, f.swings(chunk));
            const auto scatters = f.mlTransformScatters(chunk).transformScatters();
            const auto numScatters = scatters.length();
            for (LengthType s = 0; s < numScatters; ++s) {
                const auto row = scatters[s];
                const auto joints = row.outputJointIds();
                const auto attributes = row.outputAttributes();
                const auto rows = std::min(joints.length(), attributes.length());
                for (LengthType r = 0; r < rows; ++r) {
                    if (rotationRow(attributes[r])) {
                        addRotationWrite(writes,
                                         fx,
                                         dna3::units::mlTransformScatter,
                                         frame.sets,
                                         joints[r],
                                         row.mlOperationId(),
                                         "mlTransformScatters",
                                         "outputAttributes",
                                         chunk,
                                         s,
                                         r);
                    }
                }
            }
        }
    }
    const PidToLength holderOf = collectJointHolders(ctx);
    N2IO_IGNORE_USELESS_CAST_PUSH
    for (std::size_t w = 0; w < writes.size(); ++w) {
        const auto holder = holderOf.find(writes[w].joint);
        writes[w].own = holder != holderOf.end() && static_cast<std::size_t>(holder->second) == writes[w].frame;
    }
    N2IO_IGNORE_USELESS_CAST_POP
    std::sort(writes.begin(), writes.end(), [&ctx](const RotationWrite& a, const RotationWrite& b) {
        if (a.joint.hi != b.joint.hi) {
            return a.joint.hi < b.joint.hi;
        }
        if (a.joint.lo != b.joint.lo) {
            return a.joint.lo < b.joint.lo;
        }
        if (a.frame != b.frame) {
            return earlierFragment(ctx, a.frame, b.frame);
        }
        return !sameUnit(a, b) ? unitBefore(a, b) : a.sequence < b.sequence;
    });
    const auto last = std::unique(writes.begin(), writes.end(), [](const RotationWrite& a, const RotationWrite& b) {
        return a.joint == b.joint && sameUnit(a, b);
    });
    writes.erase(last, writes.end());
    return writes;
}

void reportUnorderedWriters(const Context& ctx, Reporter& reporter, const RotationWrite& later, const RotationWrite& earlier) {
    Issue issue = makeIssue(IssueCode::JointRotationWritersUnordered, later.chunk, later.field);
    issue.severity = Severity::Warning;
    issue.unit = later.unit;
    issue.object = later.joint;
    issue.reference = earlier.writer;
    issue.index = later.index;
    issue.subIndex = later.subIndex;
    reporter.setFrame(*ctx.frames[later.frame].fragment);
    reporter.report(issue);
}

}  // namespace

void checkJointRotationWriters(const Context& ctx, Reporter& reporter) {
    if (ctx.frames.size() < 2u) {
        return;
    }
    const RotationWrites writes = collectRotationWrites(ctx);
    pma::Vector<RotationOverlay> overlays{pma::Vector<RotationOverlay>::allocator_type{ctx.alloc}};
    for (std::size_t first = 0; first < writes.size() && reporter.keepWalking();) {
        std::size_t end = first + 1u;
        while (end < writes.size() && writes[end].joint == writes[first].joint) {
            ++end;
        }
        // Per unit outside the joint's fragment: an overlay beside every
        // unit of that fragment it shares a LOD with; per such fragment, the
        // finding at its first unit sharing a LOD with one of an earlier
        // such fragment.
        bool reported = false;
        for (std::size_t w = first; w < end && reporter.keepWalking(); ++w) {
            if (writes[w].own) {
                continue;
            }
            if (w == first || writes[w - 1u].frame != writes[w].frame) {
                reported = false;
            }
            for (std::size_t o = first; o < end; ++o) {
                if (writes[o].own && impl::coActive(writes[o].activity, writes[w].activity)) {
                    overlays.push_back(RotationOverlay{&writes[w], &writes[o]});
                }
            }
            for (std::size_t e = first; e < w && writes[e].frame != writes[w].frame && !reported; ++e) {
                if (!writes[e].own && impl::coActive(writes[e].activity, writes[w].activity)) {
                    reportUnorderedWriters(ctx, reporter, writes[w], writes[e]);
                    reported = true;
                }
            }
        }
        first = end;
    }
    // Each of two units over the other, once per pair: the first joint of
    // the later fragment's unit the earlier's writes, in joint order.
    pma::Vector<RotationOverlay> overlaid{overlays, pma::Vector<RotationOverlay>::allocator_type{ctx.alloc}};
    std::sort(overlaid.begin(), overlaid.end(), &overlaidBefore);
    const auto firstOf = [&overlaid](const RotationWrite* other, const RotationWrite* own) -> const RotationOverlay* {
        const RotationOverlay key{other, own};
        const auto found =
            std::lower_bound(overlaid.begin(), overlaid.end(), key, [](const RotationOverlay& a, const RotationOverlay& b) {
                return !sameUnit(*a.other, *b.other) ? unitBefore(*a.other, *b.other)
                                                     : (!sameUnit(*a.own, *b.own) && unitBefore(*a.own, *b.own));
            });
        return (found != overlaid.end() && sameUnit(*found->other, *other) && sameUnit(*found->own, *own)) ? &*found : nullptr;
    };
    for (std::size_t a = 0; a < overlays.size() && reporter.keepWalking(); ++a) {
        const RotationOverlay& overlay = overlays[a];
        const RotationOverlay* first = firstOf(overlay.other, overlay.own);
        if (earlierFragment(ctx, overlay.other->frame, overlay.own->frame) && first != nullptr && first->other == overlay.other &&
            first->own == overlay.own && firstOf(overlay.own, overlay.other) != nullptr) {
            reportUnorderedWriters(ctx, reporter, *overlay.own, *overlay.other);
        }
    }
}

namespace {

// True when `joint` reaches a self-parented root by walking `parentOf`, or
// - on a part of its asset - a parent no frame holds, above which the root
// may be. Memoized in `reaches`, every joint walked marked unreached as it
// is met, so a chain returning to one - a parent cycle - ends there.
bool reachesRoot(const Context& ctx, PersistentId joint, const PidToPid& parentOf, PidToBool& reaches) {
    pma::Vector<bool*> path{pma::Vector<bool*>::allocator_type{reaches.get_allocator()}};
    PersistentId current = joint;
    bool result = false;
    for (;;) {
        const auto memo = reaches.find(current);
        if (memo != reaches.end()) {
            result = memo->second;
            break;
        }
        const auto parent = parentOf.find(current);
        if (parent == parentOf.end()) {
            result = !holdsWholeAsset(ctx);
            break;
        }
        if (isNull(parent->second)) {
            break;  // null parent on a non-root
        }
        if (parent->second == current) {
            result = true;  // self-parent marks the root
            reaches.emplace(current, result);
            break;
        }
        path.push_back(&reaches.emplace(current, result).first->second);
        current = parent->second;
    }
    for (std::size_t i = 0; result && i < path.size(); ++i) {
        *path[i] = true;
    }
    reaches.emplace(joint, result);
    return result;
}

// The parent cell of every joint of the set over its frames together (a
// split asset distributes the hierarchy over fragments), the first cell
// seen for an id defined twice; a null slot or one past the parentIds column
// is no joint.
PidToPid collectJointParents(const Context& ctx) {
    auto parentOf = impl::makeHashed<PidToPid>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto joints = f.joints(chunk);
            const auto ids = joints.ids();
            const auto parents = joints.parentIds();
            const auto length = ids.length();
            for (LengthType i = 0; i < length; ++i) {
                if (!isNull(ids[i]) && i < parents.length()) {
                    parentOf.emplace(ids[i], parents[i]);
                }
            }
        }
    }
    return parentOf;
}

}  // namespace

const PidToPid& Context::jointParents() const {
    return cachedJointParents.fill(*this, &collectJointParents);
}

void checkJointHierarchy(const Context& ctx, Reporter& reporter) {
    const PidToPid& parentOf = ctx.jointParents();
    if (parentOf.empty()) {
        return;
    }
    LengthType numRoots = 0;
    for (const auto& entry : parentOf) {
        numRoots += entry.first == entry.second ? 1u : 0u;
    }
    if (numRoots == 0u && holdsWholeAsset(ctx)) {
        reporter.setFrame(*ctx.frames[0].fragment);
        Issue issue = makeIssue(IssueCode::NumJointHierarchyRoots, 0u, "parentIds");
        issue.index = numRoots;
        reporter.report(issue);
        return;
    }

    auto reaches = impl::makeHashed<PidToBool>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            if (!(reporter.keepWalking())) {
                break;
            }
            if (!unitAdmitted(ctx, ctx.frames[fx], dna3::units::jointIdTable, chunk)) {
                continue;
            }
            const auto ids = f.joints(chunk).ids();
            forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType i) {
                if (!isNull(ids[i]) && !reachesRoot(ctx, ids[i], parentOf, reaches)) {
                    Issue issue = makeIssue(IssueCode::JointHierarchyUnreachable, chunk, "parentIds");
                    issue.object = ids[i];
                    issue.index = i;
                    reporter.report(issue);
                }
            });
        }
    }
}

namespace {

// A symmetry row is (jointIds[i], mirrorJointIds[i], sides[i]) - the rows
// key by their own jointIds, in any order and any count against the joint
// table; a row naming no joint is nobody's side.
void checkJointSymmetriesFrame(const Context& ctx, Reporter& reporter, const Frame& frame, const PidToPid& mirrorIds) {
    const dna3::Fragment& f = *frame.fragment;
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (!unitAdmitted(ctx, frame, dna3::units::jointSymmetry, chunk)) {
            continue;
        }
        const auto symmetries = f.jointSymmetries(chunk);
        const auto jointIds = symmetries.jointIds();
        const auto mirrors = symmetries.mirrorJointIds();
        const auto sides = symmetries.sides();
        const auto length = jointIds.length();
        if (length == 0u || mirrors.length() == 0u || sides.length() == 0u) {
            continue;
        }
        for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
            const auto joint = jointIds[i];
            if (isNull(joint) || i >= mirrors.length() || i >= sides.length() || !objectAdmitted(ctx, joint)) {
                continue;
            }
            const auto side = sides[i];
            if (mirrors[i] == joint) {
                if (side != dna3::SymmetrySide::Center && side != dna3::SymmetrySide::NoSymmetry) {
                    Issue issue = makeIssue(IssueCode::JointSymmetrySideInvalid, chunk, "sides");
                    issue.severity = Severity::Warning;
                    issue.object = joint;
                    issue.index = i;
                    reporter.report(issue);
                }
                continue;
            }
            if (side != dna3::SymmetrySide::Left && side != dna3::SymmetrySide::Right) {
                Issue issue = makeIssue(IssueCode::JointSymmetrySideInvalid, chunk, "sides");
                issue.severity = Severity::Warning;
                issue.object = joint;
                issue.index = i;
                reporter.report(issue);
            }
            const auto back = mirrorIds.find(mirrors[i]);
            if (back != mirrorIds.end() && !(back->second == joint)) {
                Issue issue = makeIssue(IssueCode::JointSymmetryNotReciprocal, chunk, "mirrorJointIds");
                issue.severity = Severity::Warning;
                issue.object = joint;
                issue.reference = mirrors[i];
                issue.index = i;
                reporter.report(issue);
            }
        }
    }
}

}  // namespace

void checkJointSymmetries(const Context& ctx, Reporter& reporter) {
    // The asset's mirror map: pairs may straddle chunks and fragments.
    auto mirrorIds = impl::makeHashed<PidToPid>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto symmetries = f.jointSymmetries(chunk);
            const auto jointIds = symmetries.jointIds();
            const auto mirrors = symmetries.mirrorJointIds();
            const auto numEntries = mirrors.length() < jointIds.length() ? mirrors.length() : jointIds.length();
            for (LengthType i = 0; i < numEntries; ++i) {
                if (!isNull(jointIds[i])) {
                    mirrorIds.emplace(jointIds[i], mirrors[i]);
                }
            }
        }
    }

    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkJointSymmetriesFrame(ctx, reporter, ctx.frames[fx], mirrorIds);
    }
}

// Unit-interval gate with float-noise tolerance: real exports carry values
// like -7.7e-11 that mean 0, not corruption. Phrased as a negated inside
// test so NaN reads as outside (every NaN comparison is false).
bool outsideUnitRange(float value) {
    const float kTolerance = 1e-6f;
    return !(value >= -kTolerance && value <= 1.0f + kTolerance);
}

bool nonUnitQuaternion(const tdm::fvec4& value) {
    for (tdm::dim_t c = 0; c < 4u; ++c) {
        if (!std::isfinite(value[c])) {
            return false;
        }
    }
    return std::fabs(value.length() - 1.0f) > 1e-3f;
}

namespace {

// The all-zero rotation field of an offset record is the identity, never
// checked.
bool nonUnitOffsetRotation(const dna3::TransformOffset& offset) {
    const auto& value = offset.rotation;
    const bool authored = value[0] != 0.0f || value[1] != 0.0f || value[2] != 0.0f || value[3] != 0.0f;
    return authored && nonUnitQuaternion(value);
}

void reportOffsetRotation(Reporter& reporter,
                          const char* unit,
                          std::uint32_t chunk,
                          const char* field,
                          PersistentId constraint,
                          LengthType slot,
                          LengthType position,
                          const dna3::TransformOffset& offset) {
    Issue issue = makeIssue(IssueCode::NonUnitQuaternion, chunk, field);
    issue.unit = unit;
    issue.object = constraint;
    issue.index = slot;
    issue.subIndex = position;
    issue.measure = offset.rotation.length();
    reporter.report(issue);
}

// The rotation field of every `offsets` record of one constraint table.
template<class TView>
void checkOffsetRotations(const Context& ctx, Reporter& reporter, const char* unit, std::uint32_t chunk, const TView& view) {
    const auto ids = view.ids();
    const auto offsets = view.offsets();
    forEachAdmittedSlot(ctx, reporter, ids, std::min(ids.length(), offsets.length()), [&](LengthType s) {
        if (nonUnitOffsetRotation(offsets[s])) {
            reportOffsetRotation(reporter, unit, chunk, "offsets", ids[s], s, 0u, offsets[s]);
        }
    });
}

// The bit of a resolved tag in a tag census; a byte outside the enum has
// none (a shift past the word would be undefined).
bool tagBit(dna3::JointAttribute tag, std::uint32_t& bit) {
    const auto value = static_cast<std::uint32_t>(tag);
    if (value > static_cast<std::uint32_t>(dna3::JointAttribute::ScaleZ)) {
        return false;
    }
    bit = 1u << value;
    return true;
}

// A record's tags, Invalid resolved to the slot's default, name the family
// rooted at `familyX` once per component.
bool recordTagsValid(const dna3::JointAttribute3& tags, dna3::JointAttribute familyX) {
    std::uint32_t seen = 0u;
    for (std::uint32_t k = 0; k < 3u; ++k) {
        std::uint32_t bit = 0u;
        if (!tagBit(impl::slotTag(tags.values[k], familyX, k), bit)) {
            return false;
        }
        seen |= bit;
    }
    return seen == impl::familySlots(impl::familyOf(familyX));
}

// A rotation record's tags name EulerX .. EulerZ once each with one slot
// unused, or QuaternionX .. QuaternionW once each.
bool rotationTagsValid(const dna3::JointAttribute4& tags) {
    std::uint32_t seen = 0u;
    std::uint32_t unused = 0u;
    for (std::uint32_t k = 0; k < 4u; ++k) {
        const auto tag = impl::slotTag(tags.values[k], dna3::JointAttribute::EulerX, k);
        if (tag == dna3::JointAttribute::Invalid) {
            ++unused;
            continue;
        }
        std::uint32_t bit = 0u;
        if (!tagBit(tag, bit)) {
            return false;
        }
        seen |= bit;
    }
    return (seen == impl::familySlots(impl::kEulerFamily) && unused == 1u) ||
           (seen == impl::familySlots(impl::kQuaternionFamily) && unused == 0u);
}

template<class TTags, class TValid>
void checkTagColumn(const Context& ctx,
                    Reporter& reporter,
                    std::uint32_t chunk,
                    const char* field,
                    n2io::Buffer<const PersistentId> ids,
                    TTags tags,
                    TValid valid) {
    forEachAdmittedSlot(ctx, reporter, ids, tags.length(), [&](LengthType i) {
        if (valid(tags[i])) {
            return;
        }
        Issue issue = makeIssue(IssueCode::NeutralAttributeInvalid, chunk, field);
        issue.object = idAt(ids, i);
        issue.index = i;
        reporter.report(issue);
    });
}

// A quaternion-stored rotation record is a unit quaternion; a record whose
// tags are invalid is NeutralAttributeInvalid's alone.
void checkUnitQuaternions(const Context& ctx,
                          Reporter& reporter,
                          std::uint32_t chunk,
                          const char* field,
                          n2io::Buffer<const PersistentId> ids,
                          n2io::Buffer<const tdm::fvec4> rotations,
                          n2io::Buffer<const dna3::JointAttribute4> tags) {
    forEachAdmittedSlot(ctx, reporter, ids, rotations.length(), [&](LengthType i) {
        const auto record = impl::tagsAt(tags, i);
        if (rotationTagsValid(record) && impl::storesQuaternion(record) && nonUnitQuaternion(rotations[i])) {
            Issue issue = makeIssue(IssueCode::NonUnitQuaternion, chunk, field);
            issue.object = idAt(ids, i);
            issue.index = i;
            issue.measure = rotations[i].length();
            reporter.report(issue);
        }
    });
}

void checkValueRangesFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (unitAdmitted(ctx, frame, dna3::units::jointIdTable, chunk)) {
            const auto joints = f.joints(chunk);
            const auto ids = joints.ids();
            checkTagColumn(
                ctx,
                reporter,
                chunk,
                "neutralTranslationAttributes",
                ids,
                joints.neutralTranslationAttributes(),
                [](const dna3::JointAttribute3& record) { return recordTagsValid(record, dna3::JointAttribute::TranslationX); });
            const auto tags = joints.neutralRotationAttributes();
            checkTagColumn(ctx, reporter, chunk, "neutralRotationAttributes", ids, tags, &rotationTagsValid);
            checkTagColumn(
                ctx,
                reporter,
                chunk,
                "neutralScaleAttributes",
                ids,
                joints.neutralScaleAttributes(),
                [](const dna3::JointAttribute3& record) { return recordTagsValid(record, dna3::JointAttribute::ScaleX); });
            checkUnitQuaternions(ctx, reporter, chunk, "neutralRotations", ids, joints.neutralRotations(), tags);
        }
        if (unitAdmitted(ctx, frame, dna3::units::splitMapMask, chunk)) {
            const auto masks = f.splitMapMasks(chunk).masks();
            const auto numMasks = masks.length();
            for (LengthType m = 0; m < numMasks && reporter.keepWalking(); ++m) {
                const auto entry = masks[m];
                if (!objectAdmitted(ctx, entry.splitMapId())) {
                    continue;
                }
                const auto weights = entry.weights();
                const auto length = weights.length();
                for (LengthType v = 0; v < length; ++v) {
                    if (outsideUnitRange(weights[v])) {
                        Issue issue = makeIssue(IssueCode::SplitMapWeightRange, chunk, "weights");
                        issue.object = entry.splitMapId();
                        issue.index = m;
                        issue.subIndex = v;
                        issue.measure = weights[v];
                        reporter.report(issue);
                    }
                }
            }
        }
        if (unitAdmitted(ctx, frame, dna3::units::transformConstraintIdTable, chunk)) {
            const auto entries = f.transformConstraints(chunk);
            checkOffsetRotations(ctx, reporter, "transformConstraints", chunk, entries);
            const auto entryIds = entries.ids();
            const auto targetOffsets = entries.targetOffsets();
            forEachAdmittedSlot(ctx, reporter, entryIds, entryIds.length(), [&](LengthType s) {
                const auto row = impl::rowOf(targetOffsets, s);
                const auto numRows = row.length();
                for (LengthType k = 0; k < numRows && reporter.keepWalking(); ++k) {
                    if (nonUnitOffsetRotation(row[k])) {
                        reportOffsetRotation(reporter, "transformConstraints", chunk, "targetOffsets", entryIds[s], s, k, row[k]);
                    }
                }
            });
        }
        if (unitAdmitted(ctx, frame, dna3::units::directionConstraintIdTable, chunk)) {
            checkOffsetRotations(ctx, reporter, "directionConstraints", chunk, f.directionConstraints(chunk));
        }
    }
    {
        const std::uint32_t unitId = 0;
        if (unitAdmitted(ctx, frame, dna3::units::splitJointIdTable, unitId)) {
            const auto splitJoints = f.splitJoints();
            const auto ids = splitJoints.ids();
            const auto multipliers = splitJoints.multipliers();
            forEachAdmittedSlot(ctx, reporter, ids, multipliers.length(), [&](LengthType i) {
                if (outsideUnitRange(multipliers[i])) {
                    Issue issue = makeIssue(IssueCode::SplitJointMultiplierRange, unitId, "multipliers");
                    issue.object = idAt(ids, i);
                    issue.index = i;
                    issue.measure = multipliers[i];
                    reporter.report(issue);
                }
            });
            const auto tags = splitJoints.rotationAttributes();
            checkTagColumn(ctx, reporter, unitId, "rotationAttributes", ids, tags, &rotationTagsValid);
            checkUnitQuaternions(ctx, reporter, unitId, "rotations", ids, splitJoints.rotations(), tags);
        }
    }
}

}  // namespace

void checkValueRanges(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkValueRangesFrame(ctx, reporter, ctx.frames[fx]);
    }
}

}  // namespace validation

}  // namespace dna3algo
