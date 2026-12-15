// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/JointSymmetries.h>
#include <dna3/views/Joints.h>
#include <dna3/views/PartMemberRoles.h>
#include <dna3/views/PartMembers.h>
#include <dna3/views/PartRoles.h>
#include <dna3/views/PartTypes.h>
#include <dna3/views/Parts.h>
#include <dna3/views/Vocabularies.h>

#include <n2io/Buffer.h>
#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

PidToPart collectParts(const Context& ctx) {
    auto partOf = impl::makeHashed<PidToPart>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const auto parts = ctx.frames[fx].fragment->parts();
        const auto ids = parts.ids();
        const auto parents = parts.parentIds();
        const auto length = ids.length();
        for (LengthType i = 0; i < length; ++i) {
            if (!isNull(ids[i])) {
                const PartRecord record{static_cast<std::uint32_t>(fx), i, idAt(parents, i)};
                partOf.emplace(ids[i], record);
            }
        }
    }
    return partOf;
}

// The list each loaded part type of the asset names; a null cell maps to
// the null id.
PidToPid collectPartTypeLists(const Context& ctx) {
    auto listOf = impl::makeHashed<PidToPid>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const auto types = ctx.frames[fx].fragment->partTypes();
        const auto ids = types.ids();
        const auto lists = types.vocabularyIds();
        const auto length = ids.length();
        for (LengthType i = 0; i < length; ++i) {
            if (!isNull(ids[i])) {
                // Not const: a const value shares the PidToPid emplace
                // instantiation of the other sites, which gcc then leaves
                // out of line - 20 instructions more per part type.
                PersistentId list = idAt(lists, i);
                listOf.emplace(ids[i], list);
            }
        }
    }
    return listOf;
}

void collectJointActivity(const Context& ctx, PartJointIndex& index) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            const dna3::LODSet placed = entryActivity(frame, chunk);
            const auto ids = frame.fragment->joints(chunk).ids();
            const auto length = ids.length();
            for (LengthType i = 0; i < length; ++i) {
                if (!isNull(ids[i])) {
                    const auto keyed = index.activityOf.emplace(ids[i], placed);
                    keyed.first->second = placed;
                }
            }
        }
    }
}

void collectCoarsestListed(const Context& ctx, PartJointIndex& index) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const auto members = ctx.frames[fx].fragment->partMembers();
        const auto partIds = members.partIds();
        const auto objectTypes = members.objectTypes();
        const auto lists = members.memberIds();
        const auto numEntries = partIds.length();
        if (objectTypes.length() != numEntries || lists.length() != numEntries) {
            continue;
        }
        for (LengthType e = 0; e < numEntries; ++e) {
            if (objectTypes[e] != dna3::objects::Joint) {
                continue;
            }
            const auto list = lists[e];
            const auto length = list.length();
            for (LengthType i = 0; i < length; ++i) {
                const auto joint = index.activityOf.find(list[i]);
                if (joint == index.activityOf.end()) {
                    continue;
                }
                n2io::UnitId unit = 0u;
                if (!highestLODOf(joint->second, &unit)) {
                    continue;
                }
                const auto listed = index.coarsestOf.emplace(partIds[e], unit);
                if (listed.first->second < unit) {
                    listed.first->second = unit;
                }
            }
        }
    }
}

PartJointIndex collectPartJoints(const Context& ctx) {
    PartJointIndex index{impl::makeHashed<PidToActivity>(ctx.alloc), impl::makeHashed<PidToUnit>(ctx.alloc)};
    collectJointActivity(ctx, index);
    collectCoarsestListed(ctx, index);
    return index;
}

}  // namespace

const PidToPart& Context::parts() const {
    return cachedParts.fill(*this, &collectParts);
}

const PidToPid& Context::partTypeLists() const {
    return cachedPartTypeLists.fill(*this, &collectPartTypeLists);
}

const PartJointIndex& Context::partJointIndex() const {
    return cachedPartJointIndex.fill(*this, &collectPartJoints);
}

namespace {

// The record of a part that is not a root, end() for a root: a null parent
// or a parent naming no part of the set (DanglingReference owns that
// cell). Shared by the cycle walk and the list checks so all check one
// notion of root.
PidToPart::const_iterator parentEntryOf(PersistentId part, const PidToPart& partOf) {
    const auto record = partOf.find(part);
    if (record == partOf.end() || isNull(record->second.parent) || partOf.count(record->second.parent) == 0u) {
        return partOf.end();
    }
    return record;
}

bool partIsRoot(PersistentId part, const PidToPart& partOf) {
    return parentEntryOf(part, partOf) == partOf.end();
}

// The asset-wide walk of the part forest the part checks share: the top of
// each part's parent chain, memoized.
struct PartRoots {
    const PidToPart& partOf;
    PidToPid topOf;
    pma::Vector<PersistentId> walk;

    PartRoots(const PidToPart& partOf_, const pma::PolyAllocator<char>& alloc) :
        partOf{partOf_},
        topOf{impl::makeHashed<PidToPid>(alloc)},
        walk{impl::makeVec<PersistentId>(alloc)} {
    }

    // The part ending the parent chain of `part` - a root, itself for one;
    // null for a part on or under a parent cycle. Every part walked is
    // marked as it is met, so a chain returning to one ends there and each
    // part is walked once over the whole call.
    PersistentId topAbove(PersistentId part) {
        walk.clear();
        PersistentId current = part;
        PersistentId top{};
        for (;;) {
            const auto memo = topOf.find(current);
            if (memo != topOf.end()) {
                top = memo->second;
                break;
            }
            const auto parent = parentEntryOf(current, partOf);
            if (parent == partOf.end()) {
                top = current;
                break;
            }
            const PersistentId unset{};
            topOf.emplace(current, unset);
            walk.push_back(current);
            current = parent->second.parent;
        }
        for (std::size_t i = 0; i < walk.size(); ++i) {
            topOf[walk[i]] = top;
        }
        return top;
    }

    // The root whose list `part` follows: the top of its chain when that is
    // a true root. Null where none can be read: under a parent cycle, and
    // where the chain ends at a parent no fragment of the set holds - the
    // root is then in a fragment that is not loaded.
    PersistentId rootAbove(PersistentId part) {
        const PersistentId top = topAbove(part);
        const auto record = partOf.find(top);
        return record != partOf.end() && !isNull(record->second.parent) ? PersistentId{} : top;
    }

    // The cell naming the list of `root`; null for the null id or an id
    // that is no part of the set.
    PersistentId listOf(const Context& ctx, PersistentId root) const {
        const auto rootPart = partOf.find(root);
        if (rootPart == partOf.end()) {
            return PersistentId{};
        }
        return idAt(ctx.frames[rootPart->second.frame].fragment->parts().vocabularyIds(), rootPart->second.slot);
    }
};

struct PartMemberKey {
    PersistentId part;
    PersistentId member;
    n2io::ObjectType objectType;

    bool operator==(const PartMemberKey& other) const {
        return part == other.part && member == other.member && objectType == other.objectType;
    }
};

struct PartMemberKeyHash {
    std::size_t operator()(const PartMemberKey& key) const {
        const std::hash<PersistentId> hashId;
        return combineHash(combineHash(hashId(key.part), hashId(key.member)), key.objectType.value);
    }
};

using PartMemberSet = impl::Set<PartMemberKey, PartMemberKeyHash>;

struct PartPairKey {
    PersistentId part;
    n2io::ObjectType objectType;

    bool operator==(const PartPairKey& other) const {
        return part == other.part && objectType == other.objectType;
    }
};

struct PartPairKeyHash {
    std::size_t operator()(const PartPairKey& key) const {
        const std::hash<PersistentId> hashId;
        return combineHash(hashId(key.part), key.objectType.value);
    }
};

// An entry per (part, object type) pair.
using PartPairMap = impl::Map<PartPairKey, LengthType, PartPairKeyHash>;
using PidToSide = pma::UnorderedMap<PersistentId, dna3::SymmetrySide>;

// What the asset-wide first pass over the parts hands the per-frame checks:
// `sideOf` per part; `jointSideOf` per joint with an authored JointSymmetry
// side, built only when a part declares a side.
struct PartSides {
    PidToSide sideOf;
    PidToSide jointSideOf;
    bool anyDeclared;

    explicit PartSides(const pma::PolyAllocator<char>& alloc) :
        sideOf{impl::makeHashed<PidToSide>(alloc)},
        jointSideOf{impl::makeHashed<PidToSide>(alloc)},
        anyDeclared{false} {
    }
};

bool sideDeclared(dna3::SymmetrySide side) {
    return side == dna3::SymmetrySide::Left || side == dna3::SymmetrySide::Right || side == dna3::SymmetrySide::Center;
}

bool sideInEnum(dna3::SymmetrySide side) {
    return static_cast<std::uint8_t>(side) <= static_cast<std::uint8_t>(dna3::SymmetrySide::Center);
}

dna3::SymmetrySide sideAt(n2io::Buffer<const dna3::SymmetrySide> sides, LengthType ord) {
    return ord < sides.length() ? sides[ord] : dna3::SymmetrySide::Invalid;
}

// Every joint with an authored symmetry side, read by the symmetry rows'
// jointIds key from the joint's own chunk - the one whose joint table holds
// it; a row naming a joint of another chunk is not that joint's side, so
// chunk order never decides. The first row of the owner chunk wins; a joint
// two frames hold - one adopting it - takes the first frame's.
void collectJointSides(const Context& ctx, PidToSide& jointSideOf) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            const auto owned = frame.fragment->joints(chunk).ids();
            const auto symmetries = frame.fragment->jointSymmetries(chunk);
            const auto jointIds = symmetries.jointIds();
            const auto sides = symmetries.sides();
            const auto numEntries = jointIds.length() < sides.length() ? jointIds.length() : sides.length();
            for (LengthType i = 0; i < numEntries; ++i) {
                if (slotOf(owned, jointIds[i]) != n2io::kInvalidSlot) {
                    jointSideOf.emplace(jointIds[i], sides[i]);
                }
            }
        }
    }
}

bool sideContradicts(dna3::SymmetrySide part, dna3::SymmetrySide joint) {
    switch (part) {
    case dna3::SymmetrySide::Left:
        return joint == dna3::SymmetrySide::Right;
    case dna3::SymmetrySide::Right:
        return joint == dna3::SymmetrySide::Left;
    case dna3::SymmetrySide::Center:
        return joint == dna3::SymmetrySide::Left || joint == dna3::SymmetrySide::Right;
    case dna3::SymmetrySide::Invalid:
    case dna3::SymmetrySide::NoSymmetry:
        return false;
    }
    return false;
}

// The identity a fragment stamps its ids with.
struct FragmentStamp {
    n2io::DatabaseId databaseId;
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;
};

FragmentStamp stampOf(const dna3::Fragment& f) {
    return FragmentStamp{f.databaseId(), f.assetId(), f.fragmentId()};
}

// `id` is stamped by another fragment of the asset `home` stamps.
bool ofAnotherFragment(const FragmentStamp& home, PersistentId id) {
    return !foreignAsset(id, home.databaseId, home.assetId) && id.fragmentId() != home.fragmentId;
}

void checkPartEntryFragment(Reporter& reporter,
                            const FragmentStamp& home,
                            const char* unit,
                            PersistentId part,
                            LengthType entry) {
    if (part.objectType() != dna3::objects::Part || !ofAnotherFragment(home, part)) {
        return;
    }
    Issue issue = makeIssue(IssueCode::PartEntryOutsidePartFragment, 0u, "partIds");
    issue.unit = unit;
    issue.object = part;
    issue.index = entry;
    reporter.report(issue);
}

// A split joint's first lister and the frame of that listing.
struct SplitJointLister {
    PersistentId part;
    std::uint32_t frame;
};

using PidToLister = pma::UnorderedMap<PersistentId, SplitJointLister>;

// The parts containing joints: those with a Joint-typed members entry in
// any fragment of the set and every ancestor of one. Every step of a
// listing part's parent walk inserts a new id, so the walk ends at a root
// or at the first id already in the set - whose own chain is in - and a
// parent cycle ends at its revisit.
void collectJointContainment(const Context& ctx, const PidToPart& partOf, PidSet& containsJoints) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const auto members = ctx.frames[fx].fragment->partMembers();
        const auto partIds = members.partIds();
        const auto objectTypes = members.objectTypes();
        const auto numEntries = partIds.length() < objectTypes.length() ? partIds.length() : objectTypes.length();
        for (LengthType e = 0; e < numEntries; ++e) {
            if (objectTypes[e] != dna3::objects::Joint || isNull(partIds[e])) {
                continue;
            }
            PersistentId current = partIds[e];
            while (containsJoints.insert(current).second) {
                const auto parent = parentEntryOf(current, partOf);
                if (parent == partOf.end()) {
                    break;
                }
                current = parent->second.parent;
            }
        }
    }
}

// What the asset's listings say of a part beyond its own entries; each is
// filled only while the kind reading it is selected. `listerOf` grows with
// the member walk, whose order puts a split joint's first lister ahead of
// every other listing of it. A part absent from `containsJoints` contains
// none only where the frames are the asset `whole`: a part under it may
// list them in a fragment outside the set.
struct PartListings {
    PidToLister listerOf;
    PidSet containsJoints;
    bool whole;
};

// False when the frame's listings are unshaped (a dependent column
// absent), so nothing downstream reads them as the parts' listings. The
// member cells are walked only for an entry a selected kind checks and,
// under Uniqueness, for a resident part's SplitJoint entry: one the scope
// leaves out still gives its split joints their part.
bool checkPartMembersFrame(const Context& ctx,
                           Reporter& reporter,
                           const Frame& frame,
                           const PartSides& sides,
                           const PidToPart& partOf,
                           PartListings& listings) {
    const dna3::Fragment& f = *frame.fragment;
    const auto members = f.partMembers();
    const auto partIds = members.partIds();
    const auto objectTypes = members.objectTypes();
    const auto lists = members.memberIds();
    const auto numEntries = partIds.length();
    if (objectTypes.length() != numEntries || lists.length() != numEntries) {
        return false;
    }
    const bool references = ctx.config.selects(IssueType::References);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const bool symmetry = ctx.config.selects(IssueType::Symmetry);
    const bool unitChecked = unitAdmitted(ctx, frame, dna3::units::partMembers, 0u);
    const FragmentStamp home = stampOf(f);
    const auto frameIndex = static_cast<std::uint32_t>(frameIndexOf(ctx, frame));
    auto seen = impl::makeHashed<PartMemberSet>(ctx.alloc);
    for (LengthType e = 0; e < numEntries && reporter.keepWalking(); ++e) {
        const bool checked = unitChecked && objectAdmitted(ctx, partIds[e]);
        if (isNull(partIds[e])) {
            if (checked && references) {
                Issue issue = makeIssue(IssueCode::PartMembersUnowned, 0u, "partIds");
                issue.index = e;
                reporter.report(issue);
            }
            continue;
        }
        if (checked && references) {
            checkPartEntryFragment(reporter, home, "partMembers", partIds[e], e);
        }
        const n2io::ObjectType objectType = objectTypes[e];
        const bool typeValid = objectType != dna3::objects::Invalid && objectType != dna3::objects::Part &&
                               objectType.value <= dna3::objects::kExtensionLast.value;
        if (!typeValid && checked && values) {
            Issue issue = makeIssue(IssueCode::PartMemberObjectTypeInvalid, 0u, "objectTypes");
            issue.object = partIds[e];
            issue.index = e;
            reporter.report(issue);
        }
        const auto list = lists[e];
        const auto length = list.length();
        dna3::SymmetrySide partSide = dna3::SymmetrySide::Invalid;
        if (objectType == dna3::objects::Joint && sides.anyDeclared) {
            const auto found = sides.sideOf.find(partIds[e]);
            partSide = found != sides.sideOf.end() ? found->second : dna3::SymmetrySide::Invalid;
        }
        const bool sidesChecked = checked && symmetry && sideDeclared(partSide);
        const bool drivesJoints = objectType == dna3::objects::SplitJoint || objectType == dna3::objects::ExpressionPhase;
        const bool partResident = drivesJoints && partOf.count(partIds[e]) != 0u;
        const bool listsSplitJoints = uniqueness && partResident && objectType == dna3::objects::SplitJoint;
        const bool withoutJoints =
            unitChecked && references && listings.whole && partResident && listings.containsJoints.count(partIds[e]) == 0u;
        if (!(checked && (uniqueness || references)) && !sidesChecked && !withoutJoints && !listsSplitJoints) {
            continue;
        }
        const SplitJointLister lister{partIds[e], frameIndex};
        for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
            if (isNull(list[i])) {
                continue;
            }
            // Where the first lister holds its split joint in the frame of
            // that first listing, the lister record answers the repeat in
            // place of `seen`, by measurement: asking `seen` there as well
            // costs 589 to 626 instructions more per listed split joint
            // cell, 1.3 to 3.3 percent of validate on a rig imported from
            // RDF.
            bool ambiguous = false;
            bool ofTheLister = false;
            bool repeated = false;
            if (listsSplitJoints && list[i].objectType() == dna3::objects::SplitJoint) {
                const auto placed = listings.listerOf.emplace(list[i], lister);
                const SplitJointLister& first = placed.first->second;
                ambiguous = checked && !(first.part == lister.part);
                ofTheLister = first.part == lister.part && first.frame == lister.frame;
                repeated = !placed.second && checked;
            }
            if (!ofTheLister && checked && uniqueness) {
                repeated = !seen.insert(PartMemberKey{partIds[e], list[i], objectType}).second;
            }
            if (sidesChecked) {
                const auto jointSide = sides.jointSideOf.find(list[i]);
                if (jointSide != sides.jointSideOf.end() && sideContradicts(partSide, jointSide->second)) {
                    Issue issue = makeIssue(IssueCode::PartSideContradictsMembers, 0u, "sides");
                    issue.severity = Severity::Warning;
                    issue.object = partIds[e];
                    issue.reference = list[i];
                    issue.index = e;
                    issue.subIndex = i;
                    reporter.report(issue);
                }
            }
            if (checked && references && typeValid && list[i].objectType() != objectType &&
                !foreignAsset(list[i], home.databaseId, home.assetId)) {
                Issue issue = makeIssue(IssueCode::PartMemberObjectTypeMismatch, 0u, "memberIds");
                issue.object = partIds[e];
                issue.reference = list[i];
                issue.index = e;
                issue.subIndex = i;
                reporter.report(issue);
            }
            if (repeated) {
                Issue issue = makeIssue(IssueCode::PartMemberDuplicate, 0u, "memberIds");
                issue.object = partIds[e];
                issue.reference = list[i];
                issue.index = e;
                issue.subIndex = i;
                reporter.report(issue);
            }
            if (ambiguous) {
                Issue issue = makeIssue(IssueCode::SplitJointPartAmbiguous, 0u, "memberIds");
                issue.object = partIds[e];
                issue.reference = list[i];
                issue.index = e;
                issue.subIndex = i;
                reporter.report(issue);
            }
            if (withoutJoints && list[i].objectType() == objectType && ctx.defined.count(list[i]) != 0u) {
                Issue issue = makeIssue(IssueCode::PartReferenceWithoutJoints, 0u, "memberIds");
                issue.object = list[i];
                issue.reference = partIds[e];
                issue.index = e;
                issue.subIndex = i;
                reporter.report(issue);
            }
        }
    }
    return true;
}

}  // namespace

// The length cast is needed on 32-bit hosts and useless on LP64.
N2IO_IGNORE_USELESS_CAST_PUSH
bool textReads(n2io::Buffer<const char> cell, const char* text) {
    const std::size_t length = std::strlen(text);
    return static_cast<std::size_t>(cell.length()) == length && std::memcmp(cell.data(), text, length) == 0;
}
N2IO_IGNORE_USELESS_CAST_POP

namespace {

// What a loaded role is to the member-role checks: the list it names and
// its type.
struct RoleFact {
    PersistentId list;
    dna3::PartRoleType type;
};

// The asset's loaded roles, collected by the first frame that holds a
// role entry.
struct LoadedRoles {
    pma::UnorderedMap<PersistentId, RoleFact> factOf;
    bool collected;

    explicit LoadedRoles(const pma::PolyAllocator<char>& alloc) :
        factOf{impl::makeHashed<pma::UnorderedMap<PersistentId, RoleFact>>(alloc)},
        collected{false} {
    }

    // A null list cell reads as the null id, a types cell the column does
    // not hold as Invalid.
    void collect(const Context& ctx) {
        if (collected) {
            return;
        }
        collected = true;
        for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
            const auto roles = ctx.frames[fx].fragment->partRoles();
            const auto ids = roles.ids();
            const auto lists = roles.vocabularyIds();
            const auto types = roles.types();
            const auto length = ids.length();
            for (LengthType i = 0; i < length; ++i) {
                if (!isNull(ids[i])) {
                    const RoleFact fact{idAt(lists, i), cellAt(types, i)};
                    factOf.emplace(ids[i], fact);
                }
            }
        }
    }
};

bool isRoleType(dna3::PartRoleType type) {
    return type == dna3::PartRoleType::Plain || type == dna3::PartRoleType::ChainStart || type == dna3::PartRoleType::ChainEnd;
}

// The (part, member) pairs the frame's role entries name that no listing
// of the part in the frame holds. The listings are walked only for the
// parts an entry names.
RoleMemberSet collectUnlistedRoleMembers(const Context& ctx, const dna3::Fragment& f) {
    auto unlisted = impl::makeHashed<RoleMemberSet>(ctx.alloc);
    const auto roles = f.partMemberRoles();
    const auto roleParts = roles.partIds();
    const auto roleMembers = roles.memberIds();
    const auto numRoles = roleParts.length() < roleMembers.length() ? roleParts.length() : roleMembers.length();
    auto owners = impl::makeHashed<PidSet>(ctx.alloc);
    for (LengthType e = 0; e < numRoles; ++e) {
        if (isNull(roleParts[e]) || isNull(roleMembers[e])) {
            continue;
        }
        unlisted.insert(RoleMemberKey{roleParts[e], roleMembers[e]});
        owners.insert(roleParts[e]);
    }
    const auto members = f.partMembers();
    const auto partIds = members.partIds();
    const auto lists = members.memberIds();
    const auto numEntries = partIds.length() < lists.length() ? partIds.length() : lists.length();
    for (LengthType e = 0; e < numEntries && !unlisted.empty(); ++e) {
        if (owners.count(partIds[e]) == 0u) {
            continue;
        }
        const auto list = lists[e];
        const auto length = list.length();
        for (LengthType i = 0; i < length && !unlisted.empty(); ++i) {
            unlisted.erase(RoleMemberKey{partIds[e], list[i]});
        }
    }
    return unlisted;
}

// The pair is claimed whether or not the scope admits the entry's unit, so
// a later entry the scope admits reports nothing a whole run does not.
void checkEndpoint(Context& ctx, Reporter& reporter, PersistentId part, PersistentId joint, LengthType entry, bool unitChecked) {
    const PartJointIndex& index = ctx.partJointIndex();
    const auto placed = index.activityOf.find(joint);
    const auto coarsest = index.coarsestOf.find(part);
    if (placed == index.activityOf.end() || coarsest == index.coarsestOf.end() || placed->second.activeAt(coarsest->second) ||
        !ctx.claimedEndpoints.insert(RoleMemberKey{part, joint}).second || !unitChecked) {
        return;
    }
    Issue issue = makeIssue(IssueCode::PartEndpointInactiveAtLOD, 0u, "memberIds");
    issue.lod = coarsest->second;
    issue.severity = Severity::Warning;
    issue.object = joint;
    issue.reference = part;
    issue.index = entry;
    reporter.report(issue);
}

// Whether the scope admits the role entries of a frame after `frame`: only
// then does a claim made in a unit it refuses reach a checked entry.
bool rolesCheckedAfter(const Context& ctx, const Frame& frame) {
    for (std::size_t fx = frameIndexOf(ctx, frame) + 1u; fx < ctx.frames.size(); ++fx) {
        if (unitAdmitted(ctx, ctx.frames[fx], dna3::units::partMemberRoles, 0u)) {
            return true;
        }
    }
    return false;
}

// A non-null member is checked against the listings of the entry's part in
// the entry's own fragment, whether or not the scope admits their unit;
// with `listingsShaped` false that check abstains (the listings' own
// finding stands for it). A null member is reported either way.
void checkPartMemberRolesFrame(Context& ctx,
                               Reporter& reporter,
                               const Frame& frame,
                               bool listingsShaped,
                               PartRoots& roots,
                               LoadedRoles& roles) {
    const dna3::Fragment& f = *frame.fragment;
    const auto entries = f.partMemberRoles();
    const auto partIds = entries.partIds();
    const auto memberIds = entries.memberIds();
    const auto partRoleIds = entries.partRoleIds();
    const auto numEntries = partIds.length();
    if (numEntries == 0u || memberIds.length() != numEntries || partRoleIds.length() != numEntries) {
        return;
    }
    const bool endpoints = ctx.config.selects(IssueType::LODClosure);
    const bool unitChecked = unitAdmitted(ctx, frame, dna3::units::partMemberRoles, 0u);
    if (!unitChecked && !(endpoints && rolesCheckedAfter(ctx, frame))) {
        return;
    }
    const bool references = ctx.config.selects(IssueType::References);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    roles.collect(ctx);
    const FragmentStamp home = stampOf(f);
    const auto unlisted = unitChecked && references && listingsShaped ? collectUnlistedRoleMembers(ctx, f)
                                                                      : impl::makeHashed<RoleMemberSet>(ctx.alloc);
    auto firstChainStart = impl::makeHashed<PartPairMap>(ctx.alloc);
    auto firstChainEnd = impl::makeHashed<PartPairMap>(ctx.alloc);
    for (LengthType e = 0; e < numEntries && reporter.keepWalking(); ++e) {
        const auto loaded = roles.factOf.find(partRoleIds[e]);
        if (endpoints && loaded != roles.factOf.end() && !isNull(partIds[e]) &&
            (loaded->second.type == dna3::PartRoleType::ChainStart || loaded->second.type == dna3::PartRoleType::ChainEnd)) {
            checkEndpoint(ctx, reporter, partIds[e], memberIds[e], e, unitChecked);
        }
        if (!unitChecked || !objectAdmitted(ctx, partIds[e])) {
            continue;
        }
        if (isNull(partIds[e])) {
            if (references) {
                Issue issue = makeIssue(IssueCode::PartMemberRolesUnowned, 0u, "partIds");
                issue.index = e;
                reporter.report(issue);
            }
            continue;
        }
        if (references) {
            checkPartEntryFragment(reporter, home, "partMemberRoles", partIds[e], e);
        }
        const PersistentId member = memberIds[e];
        if (references && (isNull(member) || unlisted.count(RoleMemberKey{partIds[e], member}) != 0u)) {
            Issue issue = makeIssue(IssueCode::PartMemberRoleUnlisted, 0u, "memberIds");
            issue.object = partIds[e];
            issue.reference = member;
            issue.index = e;
            reporter.report(issue);
        }
        const PersistentId role = partRoleIds[e];
        if (isNull(role)) {
            if (references) {
                Issue issue = makeIssue(IssueCode::PartMemberRoleEmpty, 0u, "partRoleIds");
                issue.object = partIds[e];
                issue.index = e;
                reporter.report(issue);
            }
            continue;
        }
        if (loaded == roles.factOf.end()) {
            continue;
        }
        if (references) {
            const PersistentId roleList = loaded->second.list;
            const PersistentId rootList = roots.listOf(ctx, roots.rootAbove(partIds[e]));
            if (roleList.objectType() == dna3::objects::Vocabulary && rootList.objectType() == dna3::objects::Vocabulary &&
                !(roleList == rootList)) {
                Issue issue = makeIssue(IssueCode::PartMemberRoleOutsideVocabulary, 0u, "partRoleIds");
                issue.object = partIds[e];
                issue.reference = role;
                issue.index = e;
                reporter.report(issue);
            }
        }
        const dna3::PartRoleType type = loaded->second.type;
        if (!uniqueness || isNull(member) || (type != dna3::PartRoleType::ChainStart && type != dna3::PartRoleType::ChainEnd)) {
            continue;
        }
        auto& first = type == dna3::PartRoleType::ChainStart ? firstChainStart : firstChainEnd;
        const PartPairKey pair{partIds[e], member.objectType()};
        const auto placed = first.emplace(pair, e);
        if (!placed.second) {
            Issue issue = makeIssue(IssueCode::PartMemberRoleTypeDuplicate, 0u, "partRoleIds");
            issue.object = partIds[e];
            issue.index = e;
            issue.subIndex = placed.first->second;
            reporter.report(issue);
        }
    }
}

void collectListed(const Context& ctx, const PidToPart& partOf, PidSet& listed) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const auto members = ctx.frames[fx].fragment->partMembers();
        const auto partIds = members.partIds();
        const auto lists = members.memberIds();
        const auto numEntries = partIds.length() < lists.length() ? partIds.length() : lists.length();
        for (LengthType e = 0; e < numEntries; ++e) {
            if (isNull(partIds[e]) || partOf.count(partIds[e]) == 0u) {
                continue;
            }
            const auto list = lists[e];
            const auto length = list.length();
            for (LengthType i = 0; i < length; ++i) {
                if (!isNull(list[i])) {
                    listed.insert(list[i]);
                }
            }
        }
    }
}

constexpr n2io::ObjectType kCoverageExempt[] = {
    dna3::objects::Part,
    dna3::objects::Composition,
    dna3::objects::Vocabulary,
    dna3::objects::PartType,
    dna3::objects::PartRole,
    dna3::objects::UVSet,
    dna3::objects::TextureMapType,
    dna3::objects::MLGraph,
    dna3::objects::DeltaGroup,
    dna3::objects::GUI,
    dna3::objects::MixRegionSet,
};

bool coverageExempt(n2io::ObjectType type) {
    for (const n2io::ObjectType exempt : kCoverageExempt) {
        if (type == exempt) {
            return true;
        }
    }
    return false;
}

bool holdsAPart(const Frame& frame) {
    const auto ids = frame.fragment->parts().ids();
    const auto length = ids.length();
    for (LengthType i = 0; i < length; ++i) {
        if (!isNull(ids[i])) {
            return true;
        }
    }
    return false;
}

void checkPartCoverageFrame(Reporter& reporter, const Frame& frame, const PidSet& listed) {
    if (!holdsAPart(frame)) {
        return;
    }
    auto visit = [&](const n2io::KeyTableMetadata& metadata,
                     n2io::Buffer<const n2io::PersistentId> ids,
                     n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                     n2io::KeyColumns /*references*/) -> bool {
        if (coverageExempt(metadata.assigns)) {
            return reporter.keepWalking();
        }
        const auto length = ids.length();
        for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
            if (isNull(ids[i]) || listed.count(ids[i]) != 0u) {
                continue;
            }
            Issue issue = makeIssue(IssueCode::PartObjectUncovered, metadata.partitioned ? metadata.unitId : 0u, metadata.table);
            issue.severity = Severity::Warning;
            issue.object = ids[i];
            issue.index = i;
            reporter.report(issue);
        }
        return reporter.keepWalking();
    };
    N2IO_UNUSED(impl::forEachKeyTable(*frame.fragment, visit));
}

// A list's word table - its types or its roles: every entry names a list
// of its own fragment and carries a word no other entry of that list
// carries.
struct ListWordCodes {
    n2io::UnitType unit;
    IssueCode withoutVocabulary;
    IssueCode outsideFragment;
    IssueCode nameEmpty;
    IssueCode nameDuplicate;
};

// The columns the keyed passes read of a list's types and of its roles.
struct PartTypeColumns {
    n2io::Buffer<const PersistentId> ids;
    n2io::Buffer<const PersistentId> lists;
    n2io::Buffer<n2io::Buffer<const char>> names;
    n2io::Buffer<const dna3::PartTypeRequirement> requirements;
    n2io::Buffer<n2io::Buffer<const dna3::SymmetrySide>> allowedSides;
    n2io::Buffer<n2io::Buffer<const PersistentId>> allowedParentIds;
};

struct PartRoleColumns {
    n2io::Buffer<const PersistentId> ids;
    n2io::Buffer<const PersistentId> lists;
    n2io::Buffer<n2io::Buffer<const char>> names;
    n2io::Buffer<const dna3::PartRoleType> types;
};

PartRoleColumns roleColumnsOf(const dna3::PartRoles<dna3::ReadOnly>& roles) {
    return PartRoleColumns{roles.ids(), roles.vocabularyIds(), roles.names(), roles.types()};
}

// `checkEntry(words, slot)` checks what its table alone asks of an entry: a
// role's type cell, a type's rule cells.
template<class TTableOf, class TColumnsOf, class TCheckEntry>
void checkListWords(const Context& ctx,
                    Reporter& reporter,
                    const ListWordCodes& codes,
                    TTableOf tableOf,
                    TColumnsOf columnsOf,
                    TCheckEntry checkEntry) {
    using Words = decltype(columnsOf(tableOf(std::declval<const dna3::Fragment&>())));
    const bool references = ctx.config.selects(IssueType::References);
    const bool values = ctx.config.selects(IssueType::Values);
    checkKeyedEntries(
        ctx,
        reporter,
        0u,
        ctx.frames.size(),
        codes.unit,
        codes.nameDuplicate,
        "names",
        tableOf,
        columnsOf,
        [&](const Words& words, LengthType i, pma::String<char>& key) {
            const PersistentId list = idAt(words.lists, i);
            if (list.objectType() != dna3::objects::Vocabulary) {
                return false;
            }
            pairKey(list, impl::rowOf(words.names, i), key);
            return true;
        },
        [&](const dna3::Fragment& stored, const Words& words, LengthType i) {
            const PersistentId entry = words.ids[i];
            const PersistentId list = idAt(words.lists, i);
            if (references && isNull(list)) {
                reportRecord(reporter, codes.withoutVocabulary, 0u, "vocabularyIds", entry, PersistentId{}, i, 0u);
            } else if (references && list.objectType() == dna3::objects::Vocabulary && ofAnotherFragment(stampOf(stored), list)) {
                reportRecord(reporter, codes.outsideFragment, 0u, "vocabularyIds", entry, list, i, 0u);
            }
            if (values && impl::rowOf(words.names, i).length() == 0u) {
                reportRecord(reporter, codes.nameEmpty, 0u, "names", entry, PersistentId{}, i, 0u);
            }
            checkEntry(words, i);
        });
}

bool requirementInEnum(dna3::PartTypeRequirement requirement) {
    return static_cast<std::uint8_t>(requirement) <= static_cast<std::uint8_t>(dna3::PartTypeRequirement::Required);
}

// A part type's rule cells, checked against the list alone: every enum cell
// within its enumerators, every allowed parent a type of the type's own
// list.
void checkPartTypeRules(const Context& ctx, Reporter& reporter, const PartTypeColumns& types, LengthType slot) {
    const PersistentId type = types.ids[slot];
    if (ctx.config.selects(IssueType::Values)) {
        if (!requirementInEnum(cellAt(types.requirements, slot))) {
            reportRecord(reporter, IssueCode::PartTypeConfigInvalid, 0u, "requirements", type, PersistentId{}, slot, 0u);
        }
        const auto sides = impl::rowOf(types.allowedSides, slot);
        for (LengthType k = 0; k < sides.length() && reporter.keepWalking(); ++k) {
            if (!sideInEnum(sides[k])) {
                reportRecord(reporter, IssueCode::PartTypeConfigInvalid, 0u, "allowedSides", type, PersistentId{}, slot, k);
            }
        }
    }
    const PersistentId list = idAt(types.lists, slot);
    if (!ctx.config.selects(IssueType::References) || list.objectType() != dna3::objects::Vocabulary) {
        return;
    }
    const auto parents = impl::rowOf(types.allowedParentIds, slot);
    if (parents.length() == 0u) {
        return;
    }
    const PidToPid& typeLists = ctx.partTypeLists();
    for (LengthType k = 0; k < parents.length() && reporter.keepWalking(); ++k) {
        const auto parentList = typeLists.find(parents[k]);
        if (parentList != typeLists.end() && parentList->second.objectType() == dna3::objects::Vocabulary &&
            !(parentList->second == list)) {
            reportRecord(reporter, IssueCode::VocabularyEntryOutside, 0u, "allowedParentIds", type, parents[k], slot, k);
        }
    }
}

}  // namespace

// Per asset: an entry is checked wherever it is stored - a type or a role in
// another fragment than its list, two copies of one list in two fragments.
void checkVocabularies(const Context& ctx, Reporter& reporter) {
    const bool values = ctx.config.selects(IssueType::Values);
    using Lists = dna3::Vocabularies<dna3::ReadOnly>;
    struct ListColumns {
        n2io::Buffer<const PersistentId> ids;
        n2io::Buffer<n2io::Buffer<const char>> names;
        n2io::Buffer<n2io::Buffer<const char>> versions;
    };
    checkKeyedEntries(
        ctx,
        reporter,
        0u,
        ctx.frames.size(),
        dna3::units::vocabularyIdTable,
        IssueCode::VocabularyDuplicate,
        "names",
        [](const dna3::Fragment& f) { return f.vocabularies(); },
        [](const Lists& lists) { return ListColumns{lists.ids(), lists.names(), lists.versions()}; },
        [&](const ListColumns& lists, LengthType i, pma::String<char>& key) {
            pairKey(impl::rowOf(lists.names, i), impl::rowOf(lists.versions, i), key);
            return true;
        },
        [&](const dna3::Fragment&, const ListColumns& lists, LengthType i) {
            if (values && impl::rowOf(lists.names, i).length() == 0u) {
                Issue issue = makeIssue(IssueCode::VocabularyNameEmpty, 0u, "names");
                issue.object = lists.ids[i];
                issue.index = i;
                reporter.report(issue);
            }
        });
    const ListWordCodes types{dna3::units::partTypeIdTable,
                              IssueCode::PartTypeWithoutVocabulary,
                              IssueCode::PartTypeOutsideVocabularyFragment,
                              IssueCode::PartTypeNameEmpty,
                              IssueCode::PartTypeNameDuplicate};
    checkListWords(
        ctx,
        reporter,
        types,
        [](const dna3::Fragment& f) { return f.partTypes(); },
        [](const dna3::PartTypes<dna3::ReadOnly>& table) {
            return PartTypeColumns{table.ids(),
                                   table.vocabularyIds(),
                                   table.names(),
                                   table.requirements(),
                                   table.allowedSides(),
                                   table.allowedParentIds()};
        },
        [&](const PartTypeColumns& columns, LengthType i) { checkPartTypeRules(ctx, reporter, columns, i); });
    const ListWordCodes roles{dna3::units::partRoleIdTable,
                              IssueCode::PartRoleWithoutVocabulary,
                              IssueCode::PartRoleOutsideVocabularyFragment,
                              IssueCode::PartRoleNameEmpty,
                              IssueCode::PartRoleNameDuplicate};
    checkListWords(
        ctx,
        reporter,
        roles,
        [](const dna3::Fragment& f) { return f.partRoles(); },
        &roleColumnsOf,
        [&](const PartRoleColumns& columns, LengthType i) {
            if (values && i < columns.types.length() && !isRoleType(columns.types[i])) {
                reportRecord(reporter, IssueCode::PartRoleTypeInvalid, 0u, "types", columns.ids[i], PersistentId{}, i, 0u);
            }
        });
    // A list's chain roles, keyed by the list and the chain type: the
    // repeat is all the pass checks.
    if (ctx.config.selects(IssueType::Uniqueness)) {
        checkKeyedEntries(
            ctx,
            reporter,
            0u,
            ctx.frames.size(),
            dna3::units::partRoleIdTable,
            IssueCode::PartRoleTypeDuplicate,
            "types",
            [](const dna3::Fragment& f) { return f.partRoles(); },
            &roleColumnsOf,
            [](const PartRoleColumns& columns, LengthType i, pma::String<char>& key) {
                const dna3::PartRoleType type = cellAt(columns.types, i);
                if (type != dna3::PartRoleType::ChainStart && type != dna3::PartRoleType::ChainEnd) {
                    return false;
                }
                const PersistentId list = idAt(columns.lists, i);
                if (list.objectType() != dna3::objects::Vocabulary) {
                    return false;
                }
                key.resize(sizeof(PersistentId) + 1u);
                std::memcpy(&key[0], &list, sizeof(PersistentId));
                key[sizeof(PersistentId)] = static_cast<char>(type);
                return true;
            },
            [](const dna3::Fragment&, const PartRoleColumns&, LengthType) {});
    }
}

// The asset's part, mirror and listing maps: a split asset may place a
// part's parent, its mirror, a second lister of a split joint or the child
// listing a part's joints in another fragment. Each map is built only
// while a kind reading it is selected, the joint containment and the
// coverage listing only off a whole asset.
void checkParts(Context& ctx, Reporter& reporter) {
    const bool references = ctx.config.selects(IssueType::References);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const bool hierarchy = ctx.config.selects(IssueType::Hierarchy);
    const bool symmetry = ctx.config.selects(IssueType::Symmetry);
    const bool conventions = ctx.config.selects(IssueType::Conventions);
    const bool whole = holdsWholeAsset(ctx);
    const bool coverage = whole && ctx.config.selects(IssueType::Coverage);
    const PidToPart& partOf = ctx.parts();
    auto mirrorIds = impl::makeHashed<PidToPid>(ctx.alloc);
    PartListings listings{impl::makeHashed<PidToLister>(ctx.alloc), impl::makeHashed<PidSet>(ctx.alloc), whole};
    if (references && whole) {
        collectJointContainment(ctx, partOf, listings.containsJoints);
    }
    PartSides sides{ctx.alloc};
    for (std::size_t fx = 0; fx < ctx.frames.size() && symmetry; ++fx) {
        const auto parts = ctx.frames[fx].fragment->parts();
        const auto ids = parts.ids();
        const auto mirrors = parts.mirrorIds();
        const auto partSides = parts.sides();
        const auto length = ids.length();
        for (LengthType i = 0; i < length; ++i) {
            if (isNull(ids[i])) {
                continue;
            }
            const auto mirror = idAt(mirrors, i);
            mirrorIds.emplace(ids[i], mirror);
            const auto side = sideAt(partSides, i);
            sides.sideOf.emplace(ids[i], side);
            sides.anyDeclared = sides.anyDeclared || sideDeclared(side);
        }
    }
    if (sides.anyDeclared) {
        collectJointSides(ctx, sides.jointSideOf);
    }

    PartRoots roots{partOf, ctx.alloc};
    LoadedRoles loadedRoles{ctx.alloc};
    auto listed = impl::makeHashed<PidSet>(ctx.alloc);
    if (coverage) {
        collectListed(ctx, partOf, listed);
    }
    const bool partsChecked = references || values || uniqueness || hierarchy || symmetry || conventions;
    const bool membersChecked = references || values || uniqueness || symmetry;
    const bool rolesChecked = references || uniqueness || ctx.config.selects(IssueType::LODClosure);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        const auto parts = f.parts();
        const auto ids = parts.ids();
        const auto mirrors = parts.mirrorIds();
        const auto partSides = parts.sides();
        const auto types = parts.partTypeIds();
        const auto lists = parts.vocabularyIds();
        const auto length =
            partsChecked && unitAdmitted(ctx, ctx.frames[fx], dna3::units::partIdTable, 0u) ? ids.length() : LengthType{0};
        forEachAdmittedSlot(ctx, reporter, ids, length, [&](LengthType i) {
            if (isNull(ids[i])) {
                return;
            }
            if (hierarchy && isNull(roots.topAbove(ids[i]))) {
                Issue issue = makeIssue(IssueCode::PartParentCycle, 0u, "parentIds");
                issue.object = ids[i];
                issue.index = i;
                reporter.report(issue);
            }
            if (values && !sideInEnum(sideAt(partSides, i))) {
                Issue issue = makeIssue(IssueCode::PartSideInvalid, 0u, "sides");
                issue.severity = Severity::Warning;
                issue.object = ids[i];
                issue.index = i;
                reporter.report(issue);
            }
            const auto mirror = idAt(mirrors, i);
            if (symmetry && !isNull(mirror)) {
                const auto back = mirrorIds.find(mirror);
                if (mirror == ids[i] || (back != mirrorIds.end() && !(back->second == ids[i]))) {
                    Issue issue = makeIssue(IssueCode::PartMirrorAsymmetric, 0u, "mirrorIds");
                    issue.severity = Severity::Warning;
                    issue.object = ids[i];
                    issue.reference = mirror;
                    issue.index = i;
                    reporter.report(issue);
                }
                const auto side = sideAt(partSides, i);
                const auto opposite = side == dna3::SymmetrySide::Left    ? dna3::SymmetrySide::Right
                                      : side == dna3::SymmetrySide::Right ? dna3::SymmetrySide::Left
                                                                          : dna3::SymmetrySide::Invalid;
                const auto mirrorSide = sides.sideOf.find(mirror);
                const bool bothDeclared =
                    sideDeclared(side) && mirrorSide != sides.sideOf.end() && sideDeclared(mirrorSide->second);
                if (bothDeclared && mirrorSide->second != opposite) {
                    Issue issue = makeIssue(IssueCode::PartMirrorSideMismatch, 0u, "sides");
                    issue.object = ids[i];
                    issue.reference = mirror;
                    issue.index = i;
                    reporter.report(issue);
                }
            }
            const PersistentId list = idAt(lists, i);
            if (conventions && list.objectType() == dna3::objects::Vocabulary && !partIsRoot(ids[i], partOf)) {
                Issue issue = makeIssue(IssueCode::PartVocabularyNotOnRoot, 0u, "vocabularyIds");
                issue.severity = Severity::Warning;
                issue.object = ids[i];
                issue.reference = list;
                issue.index = i;
                reporter.report(issue);
            }
            const PersistentId type = idAt(types, i);
            if (!(references || conventions) || type.objectType() != dna3::objects::PartType) {
                return;
            }
            const PersistentId root = roots.rootAbove(ids[i]);
            if (isNull(root)) {
                return;
            }
            const PersistentId rootList = roots.listOf(ctx, root);
            if (isNull(rootList)) {
                if (conventions) {
                    Issue issue = makeIssue(IssueCode::PartVocabularyUndeclared, 0u, "partTypeIds");
                    issue.severity = Severity::Warning;
                    issue.object = ids[i];
                    issue.reference = root;
                    issue.index = i;
                    reporter.report(issue);
                }
                return;
            }
            if (!references) {
                return;
            }
            const PidToPid& typeLists = ctx.partTypeLists();
            const auto typeList = typeLists.find(type);
            if (rootList.objectType() == dna3::objects::Vocabulary && typeList != typeLists.end() &&
                typeList->second.objectType() == dna3::objects::Vocabulary && !(typeList->second == rootList)) {
                Issue issue = makeIssue(IssueCode::PartTypeOutsideVocabulary, 0u, "partTypeIds");
                issue.object = ids[i];
                issue.reference = type;
                issue.index = i;
                reporter.report(issue);
            }
        });
        const bool listingsShaped =
            membersChecked && checkPartMembersFrame(ctx, reporter, ctx.frames[fx], sides, partOf, listings);
        if (rolesChecked) {
            checkPartMemberRolesFrame(ctx, reporter, ctx.frames[fx], listingsShaped, roots, loadedRoles);
        }
        if (coverage) {
            checkPartCoverageFrame(reporter, ctx.frames[fx], listed);
        }
    }
}

// Defined in this file by measurement: beside checkDuplicateNames a second
// caller of the key string's reserve stops the compiler inlining it into
// the name scan every validate runs. The helper is not named pairKey: in
// the unnamed namespace it would hide the overloads from the templates
// above on a compiler that looks names up at instantiation.
namespace {

void spansKey(const char* first, std::size_t firstLength, const char* second, std::size_t secondLength, pma::String<char>& pair) {
    pair.clear();
    // A reserve below the capacity reallocates on the older standard libraries.
    if (pair.capacity() < firstLength + secondLength + 22u) {
        pair.reserve(firstLength + secondLength + 22u);
    }
    std::size_t length = firstLength;
    do {
        pair.push_back(static_cast<char>('0' + (length % 10u)));
        length /= 10u;
    } while (length != 0u);
    pair.push_back(':');
    pair.append(first, firstLength);
    pair.append(second, secondLength);
}

}  // namespace

N2IO_IGNORE_USELESS_CAST_PUSH
void pairKey(n2io::Buffer<const char> first, n2io::Buffer<const char> second, pma::String<char>& key) {
    spansKey(first.data(),
             static_cast<std::size_t>(first.length()),
             second.data(),
             static_cast<std::size_t>(second.length()),
             key);
}

void pairKey(PersistentId first, n2io::Buffer<const char> second, pma::String<char>& key) {
    char bytes[sizeof(PersistentId)];
    std::memcpy(bytes, &first, sizeof(PersistentId));
    spansKey(bytes, sizeof(PersistentId), second.data(), static_cast<std::size_t>(second.length()), key);
}
N2IO_IGNORE_USELESS_CAST_POP

}  // namespace validation

}  // namespace dna3algo
