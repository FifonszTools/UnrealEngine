// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The one walk over the characterisation part forest - one fragment's
// parts table (FragmentForest) or the resident set's (ResidentForest, the
// frames in load order). A position is (frame, slot). A slot is KEYED
// when its frame's table resolves its own id to it; a repeat of an id
// keyed at another slot, an id stamped with another partition and a null
// slot are not, and an unkeyed slot is no one's child and no one's
// parent: the walk never enters it.
// Children come in (frame, slot) order, found by scan, so every walk is
// O(slots^2) and allocation-free - parts are tens to hundreds. The slot
// count bounds every chain, so a parent cycle ends a walk as a chain that
// reaches nothing.

#include "dna3algo/Analysis.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/views/PartMemberRoles.h>
#include <dna3/views/PartMembers.h>
#include <dna3/views/Parts.h>

#include <n2io/Buffer.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

// `frame` is the resident fragment's index; the parts table is a
// singleton, so no unit or LOD.
struct PartSlot {
    std::uint32_t frame;
    n2io::LengthType slot;
};

constexpr PartSlot kNoPartSlot{0u, n2io::kInvalidSlot};

inline bool operator==(const PartSlot& a, const PartSlot& b) {
    return a.frame == b.frame && a.slot == b.slot;
}

inline bool operator!=(const PartSlot& a, const PartSlot& b) {
    return !(a == b);
}

// The entries of the listing relation: those every column of the part
// members table holds.
inline n2io::LengthType listingLength(const n2io::Buffer<const n2io::PersistentId>& partIds,
                                      const n2io::Buffer<const n2io::ObjectType>& objectTypes,
                                      const n2io::Buffer<n2io::Buffer<const n2io::PersistentId>>& lists) {
    const n2io::LengthType length = partIds.length() < objectTypes.length() ? partIds.length() : objectTypes.length();
    return length < lists.length() ? length : lists.length();
}

// The listing relation read entry by entry: the entries of `members` whose
// partId is `part`, in stored order. `next()` moves to the following entry
// and says whether one exists; `objectType()` and `ids()` read the current
// one.
class ListingCursor {
public:
    // The empty relation: a part no fragment holds lists nothing.
    ListingCursor() = default;

    ListingCursor(const dna3::PartMembers<dna3::ReadOnly>& members, n2io::PersistentId part) :
        partIds_{members.partIds()},
        objectTypes_{members.objectTypes()},
        lists_{members.memberIds()},
        part_{part},
        numEntries_{listingLength(partIds_, objectTypes_, lists_)} {
    }

    bool next() {
        while (entry_ < numEntries_) {
            const auto e = entry_;
            ++entry_;
            if (partIds_[e] == part_) {
                current_ = e;
                return true;
            }
        }
        return false;
    }

    n2io::ObjectType objectType() const {
        return objectTypes_[current_];
    }

    n2io::Buffer<const n2io::PersistentId> ids() const {
        return lists_[current_];
    }

private:
    n2io::Buffer<const n2io::PersistentId> partIds_;
    n2io::Buffer<const n2io::ObjectType> objectTypes_;
    n2io::Buffer<n2io::Buffer<const n2io::PersistentId>> lists_;
    n2io::PersistentId part_;
    n2io::LengthType numEntries_ = 0u;
    n2io::LengthType entry_ = 0u;
    n2io::LengthType current_ = 0u;
};

// The listing relation: `visit(objectType, memberIds)` per entry, in
// stored order. Whether `visit` never returned false.
template<class TVisit>
bool forEachListing(const dna3::PartMembers<dna3::ReadOnly>& members, n2io::PersistentId part, TVisit visit) {
    ListingCursor cursor{members, part};
    while (cursor.next()) {
        if (!visit(cursor.objectType(), cursor.ids())) {
            return false;
        }
    }
    return true;
}

// The role relation: `visit(member, role)` per entry of the fragment's
// roles table that gives a role to a member of `objectType` in `part`, in
// stored order, the role as stored. Whether `visit` never returned false.
// The entries are those every column holds: the layout gate admits a
// dependent column left empty beside the anchor. A null part has none and
// a null member is of no object type.
template<class TVisit>
bool forEachRole(const dna3::Fragment& fragment, n2io::PersistentId part, n2io::ObjectType objectType, TVisit visit) {
    if (part == n2io::PersistentId{}) {
        return true;
    }
    const auto entries = fragment.partMemberRoles();
    const auto partIds = entries.partIds();
    const auto memberIds = entries.memberIds();
    const auto partRoleIds = entries.partRoleIds();
    auto numEntries = partIds.length();
    const n2io::LengthType others[2] = {memberIds.length(), partRoleIds.length()};
    for (const auto length : others) {
        numEntries = length < numEntries ? length : numEntries;
    }
    for (n2io::LengthType e = 0; e < numEntries; ++e) {
        if (partIds[e] != part || memberIds[e] == n2io::PersistentId{} || memberIds[e].objectType() != objectType) {
            continue;
        }
        if (!visit(memberIds[e], partRoleIds[e])) {
            return false;
        }
    }
    return true;
}

class FragmentForest {
public:
    explicit FragmentForest(const dna3::Fragment& fragment) :
        fragment_{&fragment} {
    }

    std::uint32_t numFrames() const {
        return 1u;
    }

    dna3::Parts<dna3::ReadOnly> parts(std::uint32_t /*frame*/) const {
        return fragment_->parts();
    }

    PartSlot resolve(n2io::PersistentId id) const {
        return PartSlot{0u, keyedSlot(fragment_->parts().ids(), id)};
    }

private:
    const dna3::Fragment* fragment_;
};

// The id's own partition names its frame.
class ResidentForest {
public:
    explicit ResidentForest(const dna3::DNA& dna) :
        dna_{&dna} {
    }

    std::uint32_t numFrames() const {
        return static_cast<std::uint32_t>(dna_->fragments().size());
    }

    dna3::Parts<dna3::ReadOnly> parts(std::uint32_t frame) const {
        return dna_->fragments()[frame]->parts();
    }

    PartSlot resolve(n2io::PersistentId id) const {
        if (id == n2io::PersistentId{}) {
            return kNoPartSlot;
        }
        const dna3::Fragment* holder = dna_->find(id.assetId(), id.fragmentId());
        if (holder == nullptr) {
            return kNoPartSlot;
        }
        const auto slot = keyedSlot(holder->parts().ids(), id);
        if (slot == n2io::kInvalidSlot) {
            return kNoPartSlot;
        }
        const auto frames = dna_->fragments();
        for (std::uint32_t f = 0; f < frames.size(); ++f) {
            if (frames[f] == holder) {
                return PartSlot{f, slot};
            }
        }
        return kNoPartSlot;
    }

private:
    const dna3::DNA* dna_;
};

template<class TForest>
n2io::SizeType numSlots(const TForest& forest) {
    n2io::SizeType total = 0;
    for (std::uint32_t f = 0; f < forest.numFrames(); ++f) {
        total += forest.parts(f).ids().length();
    }
    return total;
}

template<class TForest>
n2io::PersistentId idOf(const TForest& forest, const PartSlot& at) {
    const auto ids = forest.parts(at.frame).ids();
    return at.slot < ids.length() ? ids[at.slot] : n2io::PersistentId{};
}

// The parent cell of `at`; null past the parentIds column.
template<class TForest>
n2io::PersistentId parentIdOf(const TForest& forest, const PartSlot& at) {
    if (at == kNoPartSlot) {
        return n2io::PersistentId{};
    }
    const auto parents = forest.parts(at.frame).parentIds();
    return at.slot < parents.length() ? parents[at.slot] : n2io::PersistentId{};
}

template<class TForest>
bool isKeyed(const TForest& forest, const PartSlot& at) {
    const auto id = idOf(forest, at);
    return id != n2io::PersistentId{} && forest.resolve(id) == at;
}

// Whether a parent cell on the chain from `at` names `target`.
template<class TForest>
bool chainReaches(const TForest& forest, PartSlot at, n2io::PersistentId target) {
    const auto bound = numSlots(forest);
    for (n2io::SizeType step = 0; step < bound; ++step) {
        const auto parent = parentIdOf(forest, at);
        if (parent == n2io::PersistentId{}) {
            return false;
        }
        if (parent == target) {
            return true;
        }
        at = forest.resolve(parent);
        if (at == kNoPartSlot) {
            return false;
        }
    }
    return false;
}

// Whether the forest's preorder from its roots visits `at`: keyed, with a
// chain of keyed parents ending at a null parent cell.
template<class TForest>
bool reachesRoot(const TForest& forest, PartSlot at) {
    const auto bound = numSlots(forest);
    for (n2io::SizeType step = 0; step < bound; ++step) {
        if (!isKeyed(forest, at)) {
            return false;
        }
        const auto parent = parentIdOf(forest, at);
        if (parent == n2io::PersistentId{}) {
            return true;
        }
        at = forest.resolve(parent);
        if (at == kNoPartSlot) {
            return false;
        }
    }
    return false;
}

// The first keyed slot past `after` (none: from the start) in (frame,
// slot) order whose parent cell names `parent` and that is not `parent`
// itself; none when no more.
template<class TForest>
PartSlot nextChildOf(const TForest& forest, n2io::PersistentId parent, const PartSlot& after) {
    PartSlot at = after == kNoPartSlot ? PartSlot{0u, 0u} : PartSlot{after.frame, after.slot + 1u};
    for (; at.frame < forest.numFrames(); ++at.frame, at.slot = 0u) {
        const auto parts = forest.parts(at.frame);
        const auto ids = parts.ids();
        const auto parents = parts.parentIds();
        const auto numEntries = ids.length() < parents.length() ? ids.length() : parents.length();
        for (; at.slot < numEntries; ++at.slot) {
            if (parents[at.slot] == parent && !(ids[at.slot] == parent) && isKeyed(forest, at)) {
                return at;
            }
        }
    }
    return kNoPartSlot;
}

// Hands `visit` every strict descendant of the part `root` names in
// preorder; a root no slot keys still has the children whose parent cell
// names it. Whether `visit` never returned false. The step bound (every
// part down and up once) is a guard: a child nextChildOf accepts has, in
// the cell the ascent reads, the parent it was found under, so the walk
// never leaves the subtree.
template<class TForest, class TVisit>
bool forEachDescendant(const TForest& forest, n2io::PersistentId root, TVisit visit) {
    // A null root would claim every root of the forest as its child.
    if (root == n2io::PersistentId{} || chainReaches(forest, forest.resolve(root), root)) {
        return true;
    }
    const auto bound = 2u * numSlots(forest) + 2u;
    n2io::PersistentId current = root;
    PartSlot next = nextChildOf(forest, current, kNoPartSlot);
    for (n2io::SizeType step = 0; step < bound; ++step) {
        if (next != kNoPartSlot) {
            current = idOf(forest, next);
            if (!visit(next)) {
                return false;
            }
            next = nextChildOf(forest, current, kNoPartSlot);
            continue;
        }
        if (current == root) {
            return true;
        }
        const auto at = forest.resolve(current);
        const auto parent = parentIdOf(forest, at);
        if (parent == n2io::PersistentId{}) {
            return true;
        }
        next = nextChildOf(forest, parent, at);
        current = parent;
    }
    return true;
}

}  // namespace impl
}  // namespace dna3algo
