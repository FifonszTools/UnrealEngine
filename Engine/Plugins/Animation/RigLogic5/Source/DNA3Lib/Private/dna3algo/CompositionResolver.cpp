// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Characterization.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/PartForest.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/types/Objects.h>
#include <dna3/views/Compositions.h>
#include <dna3/views/Descriptor.h>
#include <dna3/views/Joints.h>
#include <dna3/views/PartMembers.h>
#include <dna3/views/PartRoles.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/Unit.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dna3algo {

FragmentEnumerator::~FragmentEnumerator() = default;

BindingEnumerator::~BindingEnumerator() = default;

namespace {

using impl::isNull;

Partition partitionOf(n2io::PersistentId id) {
    return Partition{id.assetId(), id.fragmentId()};
}

// The resident fragment whose parts table keys `part`; nullptr when none
// does.
const dna3::Fragment* holderOf(const dna3::DNA& dna, n2io::PersistentId part) {
    const auto at = impl::ResidentForest{dna}.resolve(part);
    return at == impl::kNoPartSlot ? nullptr : dna.fragments()[at.frame];
}

// `visit(part) -> bool` for `root` and every part under it in preorder;
// the root is visited whether or not a resident fragment holds it.
// Whether `visit` never returned false.
template<typename TVisit>
bool forEachPartUnder(const dna3::DNA& dna, n2io::PersistentId root, TVisit&& visit) {
    if (!visit(root)) {
        return false;
    }
    const impl::ResidentForest forest{dna};
    return impl::forEachDescendant(forest, root, [&](const impl::PartSlot& at) { return visit(impl::idOf(forest, at)); });
}

// The listing relation over a resident part, from its own fragment; a
// part none holds lists nothing.
template<typename TVisit>
bool forEachListing(const dna3::DNA& dna, n2io::PersistentId part, TVisit&& visit) {
    const dna3::Fragment* holder = holderOf(dna, part);
    return holder == nullptr || impl::forEachListing(holder->partMembers(), part, visit);
}

// The resident attachment children of the composition at `slot`, in edge
// order: `visit(child) -> bool`. Whether `visit` never returned false.
template<typename TVisit>
bool forEachResidentChild(const dna3::DNA& dna, const dna3::Fragment& owner, n2io::LengthType slot, TVisit&& visit) {
    const auto childLists = owner.compositions().attachmentChildPartIds();
    if (slot >= childLists.length()) {
        return true;
    }
    const auto children = childLists[slot];
    const auto length = children.length();
    for (n2io::LengthType k = 0; k < length; ++k) {
        if (holderOf(dna, children[k]) != nullptr && !visit(children[k])) {
            return false;
        }
    }
    return true;
}

// `visit(rank, joint)` over the part's direct Joint listing, the entries
// concatenated in stored order, placeholders counted; returns its length.
template<typename TVisit>
n2io::LengthType forEachRankedJoint(const dna3::DNA& dna, n2io::PersistentId part, TVisit&& visit) {
    n2io::LengthType rank = 0;
    forEachListing(dna, part, [&](n2io::ObjectType listed, n2io::Buffer<const n2io::PersistentId> ids) {
        if (listed != dna3::objects::Joint) {
            return true;
        }
        const auto length = ids.length();
        for (n2io::LengthType i = 0; i < length; ++i) {
            visit(rank, ids[i]);
            ++rank;
        }
        return true;
    });
    return rank;
}

// The part's direct Joint listing read rank by rank - the entries
// concatenated in stored order, placeholders counted - so a pairing walks
// the two listings once; past the listing null.
class RankedJointCursor {
public:
    RankedJointCursor(const dna3::DNA& dna, n2io::PersistentId part) :
        holder_{holderOf(dna, part)},
        cursor_{holder_ != nullptr ? impl::ListingCursor{holder_->partMembers(), part} : impl::ListingCursor{}},
        offset_{0u},
        inEntry_{false} {
    }

    n2io::PersistentId next() {
        if (holder_ == nullptr) {
            return n2io::PersistentId{};
        }
        while (true) {
            if (inEntry_ && offset_ < cursor_.ids().length()) {
                return cursor_.ids()[offset_++];
            }
            inEntry_ = false;
            offset_ = 0u;
            do {
                if (!cursor_.next()) {
                    return n2io::PersistentId{};
                }
            } while (cursor_.objectType() != dna3::objects::Joint);
            inEntry_ = true;
        }
    }

private:
    const dna3::Fragment* holder_;
    impl::ListingCursor cursor_;
    n2io::LengthType offset_;
    bool inEntry_;
};

// Where an id stands against the resident set.
enum class Presence : std::uint8_t {
    Held,    // a resident fragment keys it
    Absent,  // its fragment is not resident
    Unheld,  // its fragment is resident and does not key it
};

// A role as the resolver reads it: where it stands, and the word and the
// type of its entry in the resident fragment keying it - a Plain role of
// no word where none does, and Invalid where the entry's types cell is
// not held.
struct RoleRead {
    Presence presence;
    n2io::Buffer<const char> word;
    dna3::PartRoleType type;
};

// Reads roles one fragment's table at a time: the roles a part gives come
// in spans of one fragment, which share the table's views.
class RoleReader {
public:
    explicit RoleReader(const dna3::DNA& dna) :
        dna_{&dna},
        at_{},
        holder_{nullptr},
        known_{false} {
    }

    RoleRead read(n2io::PersistentId id) {
        const Partition at = partitionOf(id);
        if (!known_ || at != at_) {
            at_ = at;
            known_ = true;
            holder_ = dna_->find(id.assetId(), id.fragmentId());
            if (holder_ != nullptr) {
                const auto roles = holder_->partRoles();
                ids_ = roles.ids();
                names_ = roles.names();
                types_ = roles.types();
            }
        }
        RoleRead role{Presence::Absent, n2io::Buffer<const char>{}, dna3::PartRoleType::Plain};
        if (holder_ == nullptr) {
            return role;
        }
        const auto slot = ids_.slot(id);
        if (slot >= ids_.length() || ids_[slot] != id) {
            role.presence = Presence::Unheld;
            return role;
        }
        role.presence = Presence::Held;
        if (slot < names_.length()) {
            role.word = names_[slot];
        }
        role.type = slot < types_.length() ? types_[slot] : dna3::PartRoleType::Invalid;
        return role;
    }

private:
    const dna3::DNA* dna_;
    Partition at_;
    const dna3::Fragment* holder_;
    bool known_;
    n2io::Buffer<const n2io::PersistentId> ids_;
    n2io::Buffer<n2io::Buffer<const char>> names_;
    n2io::Buffer<const dna3::PartRoleType> types_;
};

// Whether two roles are one under CorrespondenceMode::Role.
N2IO_IGNORE_USELESS_CAST_PUSH
bool sameRole(const RoleRead& a, const RoleRead& b) {
    if (a.type != b.type) {
        return false;
    }
    if (a.type != dna3::PartRoleType::Plain) {
        return true;
    }
    return a.word.length() == b.word.length() &&
           (a.word.length() == 0u || std::memcmp(a.word.data(), b.word.data(), static_cast<std::size_t>(a.word.length())) == 0);
}
N2IO_IGNORE_USELESS_CAST_POP

// `visit(joint, role)` over the role entries of the part's fragment that
// give a Joint of `part` a role, in stored order; an entry whose role
// cell is null gives none.
template<typename TVisit>
void forEachJointRole(const dna3::DNA& dna, n2io::PersistentId part, TVisit&& visit) {
    const dna3::Fragment* holder = holderOf(dna, part);
    if (holder == nullptr) {
        return;
    }
    impl::forEachRole(*holder, part, dna3::objects::Joint, [&](n2io::PersistentId joint, n2io::PersistentId role) {
        if (!isNull(role)) {
            visit(joint, role);
        }
        return true;
    });
}

// A joint a part's role entry gives a role, the role read once: a pair
// compares every role of one side with every role of the other.
struct JointRole {
    n2io::PersistentId joint;
    RoleRead role;
};

using JointRoles = pma::Vector<JointRole>;

// The roles of the part's entries a resident fragment keys; whether no
// entry names a role of a fragment that is not resident.
bool collectJointRoles(const dna3::DNA& dna, n2io::PersistentId part, JointRoles& roles) {
    bool whole = true;
    RoleReader reader{dna};
    forEachJointRole(dna, part, [&](n2io::PersistentId joint, n2io::PersistentId role) {
        const RoleRead read = reader.read(role);
        whole = whole && read.presence != Presence::Absent;
        if (read.presence == Presence::Held) {
            roles.push_back(JointRole{joint, read});
        }
    });
    return whole;
}

bool givesPlainRole(const JointRoles& roles) {
    for (const auto& given : roles) {
        if (given.role.type == dna3::PartRoleType::Plain) {
            return true;
        }
    }
    return false;
}

// Whether two entries give joints one Plain role.
bool repeatsARole(const JointRoles& roles) {
    for (std::size_t entry = 0; entry < roles.size(); ++entry) {
        if (roles[entry].role.type != dna3::PartRoleType::Plain) {
            continue;
        }
        for (std::size_t other = 0; other < entry; ++other) {
            if (sameRole(roles[entry].role, roles[other].role)) {
                return true;
            }
        }
    }
    return false;
}

// The first entry whose role is `role`; null when none.
const JointRole* firstInRole(const JointRoles& roles, const RoleRead& role) {
    for (const auto& given : roles) {
        if (sameRole(given.role, role)) {
            return &given;
        }
    }
    return nullptr;
}

// The parent part's endpoint; null when undecided and when `pending`.
// Two resident ChainEnd entries are undecided whatever else the part
// gives; short of them a role of a fragment that is not resident leaves
// the endpoint pending - what the role means cannot be read until it is.
n2io::PersistentId endpointOf(const dna3::DNA& dna, n2io::PersistentId part, bool& pending) {
    std::uint32_t chainEnds = 0;
    n2io::PersistentId end;
    bool absent = false;
    RoleReader reader{dna};
    forEachJointRole(dna, part, [&](n2io::PersistentId joint, n2io::PersistentId role) {
        const RoleRead read = reader.read(role);
        absent = absent || read.presence == Presence::Absent;
        if (read.type == dna3::PartRoleType::ChainEnd) {
            ++chainEnds;
            end = joint;
        }
    });
    pending = absent && chainEnds < 2u;
    if (pending || chainEnds > 1u) {
        return n2io::PersistentId{};
    }
    if (chainEnds == 1u) {
        return end;
    }
    n2io::PersistentId only;
    n2io::LengthType listed = 0;
    forEachRankedJoint(dna, part, [&](n2io::LengthType /*rank*/, n2io::PersistentId joint) {
        if (!isNull(joint)) {
            ++listed;
            only = joint;
        }
    });
    return listed == 1u ? only : n2io::PersistentId{};
}

Presence partPresence(const dna3::DNA& dna, n2io::PersistentId part) {
    if (dna.find(part.assetId(), part.fragmentId()) == nullptr) {
        return Presence::Absent;
    }
    return holderOf(dna, part) != nullptr ? Presence::Held : Presence::Unheld;
}

// Whether `fragment` keys `joint` in one of its joint tables, by a walk
// over its resident joint id-table units - one per chunk, no scratch - so
// compositionComplete and the resolver's sweep share it; the binding
// paths locate through the cached chunk axis.
bool keysJoint(const dna3::Fragment& fragment, n2io::PersistentId joint) {
    struct Scan : n2io::Enumerator {
        const dna3::Fragment* of;
        const n2io::PersistentId* id;
        bool keyed;
        bool visit(n2io::Unit u) override {
            keyed = u.type() == dna3::units::jointIdTable && of->joints(u.id()).ids().has(*id);
            return !keyed;
        }
    };
    Scan scan;
    scan.of = &fragment;
    scan.id = &joint;
    scan.keyed = false;
    fragment.enumerate(&scan);
    return scan.keyed;
}

Presence jointPresence(const dna3::DNA& dna, n2io::PersistentId joint) {
    const dna3::Fragment* holder = dna.find(joint.assetId(), joint.fragmentId());
    if (holder == nullptr) {
        return Presence::Absent;
    }
    return keysJoint(*holder, joint) ? Presence::Held : Presence::Unheld;
}

// The joint table slot a resident fragment keys a joint at; `fragment`
// null when none does.
struct JointSlot {
    const dna3::Fragment* fragment;
    std::uint32_t chunk;
    n2io::LengthType slot;
};

// The resident chunk axis of one fragment, gathered once per resolution.
struct ChunkAxis {
    const dna3::Fragment* fragment;
    pma::Vector<std::uint32_t> chunkIds;
};

using JointSet = pma::UnorderedSet<n2io::PersistentId>;
using JointMap = pma::UnorderedMap<n2io::PersistentId, n2io::PersistentId>;

// The bindings keyed by their destination joint: a joint attaches once
// (first occurrence kept) and a follower copies one provider.
struct Resolution {
    const dna3::DNA& dna;
    pma::PolyAllocator<char> alloc;
    pma::Vector<Attachment> attachments;
    pma::Vector<Following> followers;
    JointSet attached;
    JointMap followed;
    pma::Vector<ChunkAxis> axes;
    bool pending;

    Resolution(const dna3::DNA& dna_, dna3::MemoryResource* memRes) :
        dna{dna_},
        alloc{memRes},
        attachments{impl::makeVec<Attachment>(alloc)},
        followers{impl::makeVec<Following>(alloc)},
        attached{impl::makeHashed<JointSet>(alloc)},
        followed{impl::makeHashed<JointMap>(alloc)},
        axes{impl::makeVec<ChunkAxis>(alloc)},
        pending{false} {
    }
};

JointSlot locateJoint(Resolution& r, n2io::PersistentId joint) {
    JointSlot found{nullptr, 0u, 0u};
    const dna3::Fragment* holder = r.dna.find(joint.assetId(), joint.fragmentId());
    if (holder == nullptr) {
        return found;
    }
    const pma::Vector<std::uint32_t>* axis = nullptr;
    for (const auto& a : r.axes) {
        if (a.fragment == holder) {
            axis = &a.chunkIds;
            break;
        }
    }
    if (axis == nullptr) {
        r.axes.push_back(ChunkAxis{holder, impl::chunkIds(*holder, r.alloc)});
        axis = &r.axes.back().chunkIds;
    }
    std::uint32_t chunk = 0;
    n2io::LengthType slot = 0;
    if (impl::findJointSlot(*holder, *axis, joint, chunk, slot)) {
        found = JointSlot{holder, chunk, slot};
    }
    return found;
}

bool located(Resolution& r, n2io::PersistentId joint, JointSlot& where) {
    where = locateJoint(r, joint);
    return where.fragment != nullptr;
}

// Every object a closure part lists that names a fragment not loaded
// leaves the resolution pending - the same sweep compositionComplete
// checks Partial by, so the two verdicts agree.
void markAbsentListings(Resolution& r, const dna3::Fragment& owner, n2io::LengthType slot) {
    forEachResidentChild(r.dna, owner, slot, [&](n2io::PersistentId child) {
        return forEachPartUnder(r.dna, child, [&](n2io::PersistentId part) {
            return forEachListing(r.dna, part, [&](n2io::ObjectType /*listed*/, n2io::Buffer<const n2io::PersistentId> ids) {
                const auto length = ids.length();
                for (n2io::LengthType i = 0; i < length && !r.pending; ++i) {
                    r.pending = !isNull(ids[i]) && r.dna.find(ids[i].assetId(), ids[i].fragmentId()) == nullptr;
                }
                return !r.pending;
            });
        });
    });
}

bool isRootJoint(const JointSlot& where, n2io::PersistentId joint) {
    const auto parents = where.fragment->joints(where.chunk).parentIds();
    return where.slot < parents.length() && parents[where.slot] == joint;
}

// The attachments of one edge whose parts resident fragments hold; false
// when the parent's endpoint is undecided. A joint not located here is a
// pending one, as is an edge whose endpoint is: readCellsHeld refused the
// unheld ones.
bool attachEdge(Resolution& r, n2io::PersistentId parent, n2io::PersistentId child) {
    bool pending = false;
    const auto endpoint = endpointOf(r.dna, parent, pending);
    if (pending) {
        return true;
    }
    if (isNull(endpoint)) {
        return false;
    }
    JointSlot endpointSlot{nullptr, 0u, 0u};
    if (!located(r, endpoint, endpointSlot)) {
        return true;
    }
    forEachPartUnder(r.dna, child, [&](n2io::PersistentId part) {
        forEachRankedJoint(r.dna, part, [&](n2io::LengthType /*rank*/, n2io::PersistentId joint) {
            if (isNull(joint)) {
                return;
            }
            JointSlot where{nullptr, 0u, 0u};
            if (!located(r, joint, where) || !isRootJoint(where, joint)) {
                return;
            }
            if (!r.attached.insert(joint).second) {
                return;
            }
            r.attachments.push_back(Attachment{joint, endpoint});
        });
        return true;
    });
    return true;
}

// One following; false when `follower` would copy a second provider. A
// joint not located here is a pending one, as in attachEdge.
bool follow(Resolution& r, n2io::PersistentId follower, n2io::PersistentId provider) {
    if (isNull(follower) || isNull(provider)) {
        return true;
    }
    JointSlot followerSlot{nullptr, 0u, 0u};
    JointSlot providerSlot{nullptr, 0u, 0u};
    if (!located(r, follower, followerSlot) || !located(r, provider, providerSlot)) {
        return true;
    }
    const auto inserted = r.followed.emplace(follower, provider);
    if (!inserted.second) {
        return inserted.first->second == provider;
    }
    r.followers.push_back(Following{inserted.first->first, inserted.first->second});
    return true;
}

// The followings of one pair whose parts resident fragments hold, under
// the pair's declared mode; false on a correspondence violation. A
// resident Plain role repeated within one side is one whatever else the
// pair gives; short of it a Role pair with a side giving a role not
// resident is pending.
bool followPair(Resolution& r, n2io::PersistentId follower, n2io::PersistentId provider, dna3::CorrespondenceMode mode) {
    if (mode == dna3::CorrespondenceMode::Role) {
        auto followerRoles = impl::makeVec<JointRole>(r.alloc);
        auto providerRoles = impl::makeVec<JointRole>(r.alloc);
        const bool followerWhole = collectJointRoles(r.dna, follower, followerRoles);
        const bool providerWhole = collectJointRoles(r.dna, provider, providerRoles);
        if (repeatsARole(followerRoles) || repeatsARole(providerRoles)) {
            return false;
        }
        if (!followerWhole || !providerWhole) {
            return true;
        }
        if (!givesPlainRole(followerRoles) || !givesPlainRole(providerRoles)) {
            return false;
        }
        for (const auto& provided : providerRoles) {
            if (provided.role.type == dna3::PartRoleType::Plain && firstInRole(followerRoles, provided.role) == nullptr) {
                return false;
            }
        }
        for (const auto& given : followerRoles) {
            const JointRole* provided = firstInRole(providerRoles, given.role);
            if (provided == nullptr) {
                if (given.role.type == dna3::PartRoleType::Plain) {
                    return false;
                }
                continue;
            }
            if (!follow(r, given.joint, provided->joint)) {
                return false;
            }
        }
        return true;
    }
    const auto followerLength =
        forEachRankedJoint(r.dna, follower, [](n2io::LengthType /*rank*/, n2io::PersistentId /*joint*/) {});
    const auto providerLength =
        forEachRankedJoint(r.dna, provider, [](n2io::LengthType /*rank*/, n2io::PersistentId /*joint*/) {});
    if (followerLength != providerLength) {
        return false;
    }
    bool matched = true;
    RankedJointCursor provided{r.dna, provider};
    forEachRankedJoint(r.dna, follower, [&](n2io::LengthType /*rank*/, n2io::PersistentId joint) {
        matched = matched && follow(r, joint, provided.next());
    });
    return matched;
}

// One composition's inner lists; an edge, a pair or a LOD-map row counts
// only while every list of its group holds it.
struct Cells {
    n2io::Buffer<const n2io::PersistentId> parents;
    n2io::Buffer<const n2io::PersistentId> children;
    n2io::Buffer<const n2io::PersistentId> followers;
    n2io::Buffer<const n2io::PersistentId> providers;
    n2io::Buffer<const dna3::CorrespondenceMode> modes;
    n2io::Buffer<const n2io::AssetId> assets;
    n2io::Buffer<n2io::Buffer<const std::uint32_t>> rows;
    n2io::LengthType numEdges;
    n2io::LengthType numPairs;
    n2io::LengthType numRows;
};

Cells cellsOf(const dna3::Compositions<dna3::ReadOnly>& compositions, n2io::LengthType slot) {
    Cells cells{};
    const auto parents = compositions.attachmentParentPartIds();
    const auto children = compositions.attachmentChildPartIds();
    const auto followers = compositions.followerPartIds();
    const auto providers = compositions.providerPartIds();
    const auto modes = compositions.correspondenceModes();
    const auto assets = compositions.memberAssetIds();
    const auto rows = compositions.memberLods();
    if (slot < parents.length()) {
        cells.parents = parents[slot];
    }
    if (slot < children.length()) {
        cells.children = children[slot];
    }
    if (slot < followers.length()) {
        cells.followers = followers[slot];
    }
    if (slot < providers.length()) {
        cells.providers = providers[slot];
    }
    if (slot < modes.length()) {
        cells.modes = modes[slot];
    }
    if (slot < assets.length()) {
        cells.assets = assets[slot];
    }
    if (slot < rows.length()) {
        cells.rows = rows[slot];
    }
    cells.numEdges = cells.parents.length() < cells.children.length() ? cells.parents.length() : cells.children.length();
    cells.numPairs = cells.followers.length() < cells.providers.length() ? cells.followers.length() : cells.providers.length();
    cells.numPairs = cells.numPairs < cells.modes.length() ? cells.numPairs : cells.modes.length();
    cells.numRows = cells.assets.length() < cells.rows.length() ? cells.assets.length() : cells.rows.length();
    return cells;
}

bool isCorrespondenceMode(dna3::CorrespondenceMode mode) {
    return mode == dna3::CorrespondenceMode::Positional || mode == dna3::CorrespondenceMode::Role;
}

bool isPartRoleType(dna3::PartRoleType type) {
    return type == dna3::PartRoleType::Plain || type == dna3::PartRoleType::ChainStart || type == dna3::PartRoleType::ChainEnd;
}

// Whether each dependent column is its anchor's length.
bool columnsParallel(const Cells& cells) {
    if (cells.parents.length() != cells.children.length()) {
        return false;
    }
    if (cells.followers.length() != cells.providers.length()) {
        return false;
    }
    if (cells.followers.length() != cells.modes.length()) {
        return false;
    }
    return cells.assets.length() == cells.rows.length();
}

// The numLODs the first resident fragment of `asset` declaring one
// declares; 0 when none does. `*unfetched`, where given, is set where none
// does and a fragment of the asset holds its descriptor not loaded: the
// axis may then be declared.
std::uint32_t declaredLodsOf(const dna3::DNA& dna, const impl::AssetKey& asset, bool* unfetched = nullptr) {
    bool cold = false;
    for (const dna3::Fragment* f : dna.fragments()) {
        if (!impl::sameAsset(*f, asset)) {
            continue;
        }
        const std::uint32_t numLODs = f->descriptor().numLODs();
        if (numLODs != 0u) {
            return numLODs;
        }
        // The unit may land between the read and the ask: read again.
        if (unfetched != nullptr && impl::descriptorHeldUnloaded(*f)) {
            cold = true;
        } else if (unfetched != nullptr && f->descriptor().numLODs() != 0u) {
            return f->descriptor().numLODs();
        }
    }
    if (unfetched != nullptr) {
        *unfetched = cold;
    }
    return 0u;
}

// One member asset's side of the LOD correspondence: its stored row
// (empty when the composition holds none) and its declared numLODs (0
// when no resident fragment declares one).
struct MemberAxis {
    n2io::Buffer<const std::uint32_t> row;
    std::uint32_t declared;
};

// The memberLods entry of `member` among `cells`, the lists of a
// composition `composing` holds: that of the first memberAssetIds cell
// listing it, empty where none does.
n2io::Buffer<const std::uint32_t> memberEntryOf(const dna3::Fragment& composing,
                                                const Cells& cells,
                                                const impl::AssetKey& member) {
    n2io::Buffer<const std::uint32_t> entry;
    for (n2io::LengthType a = 0; a < cells.numRows; ++a) {
        if (cells.assets[a] == member.assetId) {
            if (impl::sameDatabase(composing, member)) {
                entry = cells.rows[a];
            }
            break;
        }
    }
    return entry;
}

// memberLodOf's rule: the cell `entry` holds for `lod`, else `lod` clamped
// to the member's declared numLODs, `declared()`, read only then.
template<typename TDeclared>
std::uint32_t memberLodAt(const n2io::Buffer<const std::uint32_t>& entry, std::uint32_t lod, TDeclared&& declared) {
    if (lod < entry.length()) {
        return entry[lod];
    }
    const std::uint32_t span = declared();
    if (span == 0u) {
        return lod;
    }
    return lod < span ? lod : span - 1u;
}

std::uint32_t memberLodAt(const MemberAxis& axis, std::uint32_t lod) {
    return memberLodAt(axis.row, lod, [&] { return axis.declared; });
}

// The axis of the asset the member fragment `of` is of.
MemberAxis memberAxisOf(const dna3::DNA& dna, const dna3::Fragment& composing, const Cells& cells, const dna3::Fragment& of) {
    const auto member = impl::assetOf(of);
    return MemberAxis{memberEntryOf(composing, cells, member), declaredLodsOf(dna, member)};
}

// The verdict the LODs of a pair's two joints give, each joint's activity
// read from its own fragment: Ok, the binding left pending where a joint's
// fragment holds its descriptor unfetched, as a joint not located does -
// its activity cannot be read; ValidationFailed where a joint's fragment's
// LOD sets cannot be read (lodsOf); InactiveAtLOD where, at a LOD of
// the character's axis, `destination` is active at the member LOD its
// asset pairs with it and `source` is not at the one its own asset pairs
// with it. `composing` holds the composition `cells` are of.
Status pairedActivity(Resolution& r,
                      const dna3::Fragment& composing,
                      const Cells& cells,
                      std::uint32_t characterLods,
                      const JointSlot& source,
                      const JointSlot& destination) {
    dna3::LODSets sourceSets{source.fragment->descriptor()};
    dna3::LODSets destinationSets{destination.fragment->descriptor()};
    if (impl::lodSetsUnfetched(*source.fragment, &sourceSets) ||
        impl::lodSetsUnfetched(*destination.fragment, &destinationSets)) {
        r.pending = true;
        return Status::Ok;
    }
    if (!sourceSets.readable() || !destinationSets.readable()) {
        return Status::ValidationFailed;
    }
    const auto sourceAxis = memberAxisOf(r.dna, composing, cells, *source.fragment);
    const auto destinationAxis = memberAxisOf(r.dna, composing, cells, *destination.fragment);
    dna3::LODSet sourceSet{};
    dna3::LODSet destinationSet{};
    sourceSet = impl::lodSetOf(sourceSets, true, source.chunk);
    destinationSet = impl::lodSetOf(destinationSets, true, destination.chunk);
    for (std::uint32_t k = 0u; k < characterLods; ++k) {
        if (!destinationSet.activeAt(memberLodAt(destinationAxis, k))) {
            continue;
        }
        if (!sourceSet.activeAt(memberLodAt(sourceAxis, k))) {
            return Status::InactiveAtLOD;
        }
    }
    return Status::Ok;
}

bool bothHeld(const dna3::DNA& dna, n2io::PersistentId a, n2io::PersistentId b) {
    return holderOf(dna, a) != nullptr && holderOf(dna, b) != nullptr;
}

// `visit(joint)` over every non-null joint the resolver reads: for an
// edge whose parts resident fragments hold, the parent's endpoint and
// every entry of the child's subtree Joint listings; for a pair whose
// parts they hold, every entry of the two parts' Joint listings and, under
// Role, every joint their role entries name. The one enumeration of them,
// so every reader takes a joint alike; a pair part need not be in the
// closure.
template<typename TVisit>
void forEachJointRead(const dna3::DNA& dna, const Cells& cells, TVisit&& visit) {
    const auto listed = [&](n2io::PersistentId part) {
        forEachRankedJoint(dna, part, [&](n2io::LengthType /*rank*/, n2io::PersistentId joint) {
            if (!isNull(joint)) {
                visit(joint);
            }
        });
    };
    const auto inRoles = [&](n2io::PersistentId part) {
        forEachJointRole(dna, part, [&](n2io::PersistentId joint, n2io::PersistentId /*role*/) { visit(joint); });
    };
    for (n2io::LengthType e = 0; e < cells.numEdges; ++e) {
        if (!bothHeld(dna, cells.parents[e], cells.children[e])) {
            continue;
        }
        bool pending = false;
        const auto endpoint = endpointOf(dna, cells.parents[e], pending);
        if (!isNull(endpoint)) {
            visit(endpoint);
        }
        forEachPartUnder(dna, cells.children[e], [&](n2io::PersistentId part) {
            listed(part);
            return true;
        });
    }
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (bothHeld(dna, cells.followers[k], cells.providers[k])) {
            listed(cells.followers[k]);
            listed(cells.providers[k]);
            if (cells.modes[k] == dna3::CorrespondenceMode::Role) {
                inRoles(cells.followers[k]);
                inRoles(cells.providers[k]);
            }
        }
    }
}

// `visit(role)` over every role the resolver reads: for an edge whose
// parts resident fragments hold, the roles the parent gives its joints -
// its endpoint is read from them; for a Role pair whose parts they hold,
// the roles the two parts give theirs. The one enumeration of them.
template<typename TVisit>
void forEachRoleRead(const dna3::DNA& dna, const Cells& cells, TVisit&& visit) {
    const auto given = [&](n2io::PersistentId part) {
        forEachJointRole(dna, part, [&](n2io::PersistentId /*joint*/, n2io::PersistentId role) { visit(role); });
    };
    for (n2io::LengthType e = 0; e < cells.numEdges; ++e) {
        if (bothHeld(dna, cells.parents[e], cells.children[e])) {
            given(cells.parents[e]);
        }
    }
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (cells.modes[k] == dna3::CorrespondenceMode::Role && bothHeld(dna, cells.followers[k], cells.providers[k])) {
            given(cells.followers[k]);
            given(cells.providers[k]);
        }
    }
}

// Every joint and every role the resolver reads, checked as a cell is: one
// its resident fragment does not key refuses (false), one of a fragment
// not loaded leaves its binding pending.
bool readCellsHeld(Resolution& r, const Cells& cells) {
    bool held = true;
    const auto check = [&](Presence presence) {
        held = held && presence != Presence::Unheld;
        r.pending = r.pending || presence == Presence::Absent;
    };
    RoleReader reader{r.dna};
    forEachRoleRead(r.dna, cells, [&](n2io::PersistentId role) {
        if (held) {
            check(reader.read(role).presence);
        }
    });
    forEachJointRead(r.dna, cells, [&](n2io::PersistentId joint) {
        if (held) {
            check(jointPresence(r.dna, joint));
        }
    });
    return held;
}

bool partWithin(const dna3::DNA& dna, n2io::PersistentId root, n2io::PersistentId part) {
    return !forEachPartUnder(dna, root, [&](n2io::PersistentId visited) { return visited != part; });
}

// A pair's standing in the cycle walk: a checked pair is one whose parts
// are both held; every checked pair of one follower carries that part's
// mark.
enum class PairMark : std::uint8_t {
    Unchecked,
    Unvisited,
    OnPath,
    Done,
};

N2IO_IGNORE_USELESS_CAST_PUSH
// The mark of `part`: that of the first checked pair it follows in, Done
// for a part following in none.
PairMark markOf(const pma::Vector<PairMark>& marks, const Cells& cells, n2io::PersistentId part) {
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (marks[static_cast<std::size_t>(k)] != PairMark::Unchecked && cells.followers[k] == part) {
            return marks[static_cast<std::size_t>(k)];
        }
    }
    return PairMark::Done;
}

void mark(pma::Vector<PairMark>& marks, const Cells& cells, n2io::PersistentId part, PairMark value) {
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (marks[static_cast<std::size_t>(k)] != PairMark::Unchecked && cells.followers[k] == part) {
            marks[static_cast<std::size_t>(k)] = value;
        }
    }
}

// The first checked pair at or past `from` whose follower is `part`;
// numPairs when none.
n2io::LengthType nextPairOf(const pma::Vector<PairMark>& marks,
                            const Cells& cells,
                            n2io::PersistentId part,
                            n2io::LengthType from) {
    for (n2io::LengthType k = from; k < cells.numPairs; ++k) {
        if (marks[static_cast<std::size_t>(k)] != PairMark::Unchecked && cells.followers[k] == part) {
            return k;
        }
    }
    return cells.numPairs;
}

// Whether the follower -> provider graph over the checked pairs is cyclic:
// a depth-first walk from every follower whose out-edges are EVERY checked
// pair it follows in, a provider met while on the walk's path the cycle.
// Each pair is advanced past once, so the walk is numPairs^2 compares on
// any cells; the marks and the path are the resolution's scratch.
bool followerGraphCyclic(const Resolution& r, const Cells& cells) {
    struct Step {
        n2io::PersistentId part;
        n2io::LengthType next;
    };
    auto marks = impl::makeVec<PairMark>(r.alloc);
    auto path = impl::makeVec<Step>(r.alloc);
    marks.reserve(static_cast<std::size_t>(cells.numPairs));
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        const bool checked = bothHeld(r.dna, cells.followers[k], cells.providers[k]);
        marks.push_back(checked ? PairMark::Unvisited : PairMark::Unchecked);
    }
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (marks[static_cast<std::size_t>(k)] != PairMark::Unvisited) {
            continue;
        }
        mark(marks, cells, cells.followers[k], PairMark::OnPath);
        path.push_back(Step{cells.followers[k], 0u});
        while (!path.empty()) {
            Step& top = path.back();
            const auto pair = nextPairOf(marks, cells, top.part, top.next);
            if (pair == cells.numPairs) {
                mark(marks, cells, top.part, PairMark::Done);
                path.pop_back();
                continue;
            }
            top.next = pair + 1u;
            const auto provider = cells.providers[pair];
            const auto state = markOf(marks, cells, provider);
            if (state == PairMark::OnPath) {
                return true;
            }
            if (state == PairMark::Done) {
                continue;
            }
            mark(marks, cells, provider, PairMark::OnPath);
            path.push_back(Step{provider, 0u});
        }
    }
    return false;
}
N2IO_IGNORE_USELESS_CAST_POP

bool doubleTransform(const dna3::DNA& dna, const Cells& cells) {
    for (n2io::LengthType e = 0; e < cells.numEdges; ++e) {
        if (!bothHeld(dna, cells.parents[e], cells.children[e])) {
            continue;
        }
        for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
            if (cells.providers[k] == cells.parents[e] && bothHeld(dna, cells.followers[k], cells.providers[k]) &&
                partWithin(dna, cells.children[e], cells.followers[k])) {
                return true;
            }
        }
    }
    return false;
}

// Whether a non-null cell of `ids` names a fragment the DNA does not hold.
bool namesAbsentFragment(const dna3::DNA& dna, n2io::Buffer<const n2io::PersistentId> ids) {
    const auto length = ids.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        if (!isNull(ids[i]) && dna.find(ids[i].assetId(), ids[i].fragmentId()) == nullptr) {
            return true;
        }
    }
    return false;
}

// Whether a part of the composition's resident closure lists an object of
// a fragment the DNA does not hold.
bool closureListsAbsentFragment(const dna3::DNA& dna, const dna3::Fragment& owner, n2io::LengthType slot) {
    return !forEachResidentChild(dna, owner, slot, [&](n2io::PersistentId child) {
        return forEachPartUnder(dna, child, [&](n2io::PersistentId part) {
            return forEachListing(dna, part, [&](n2io::ObjectType /*listed*/, n2io::Buffer<const n2io::PersistentId> ids) {
                return !namesAbsentFragment(dna, ids);
            });
        });
    });
}

// The composition's slot in `owner`'s table; kInvalidSlot when `owner` is
// not resident or does not key it.
n2io::LengthType compositionSlot(const dna3::DNA& dna, n2io::PersistentId composition, const dna3::Fragment*& owner) {
    owner = dna.find(composition.assetId(), composition.fragmentId());
    return owner == nullptr ? n2io::kInvalidSlot : owner->compositions().ids().slot(composition);
}

// Whether a joint or a role the resolver reads names a fragment the DNA
// does not hold. The ids come in spans of one fragment: the DNA is asked
// once per span.
bool readsAbsentFragment(const dna3::DNA& dna, const Cells& cells) {
    bool absent = false;
    bool known = false;
    Partition last{};
    const auto check = [&](n2io::PersistentId id) {
        const Partition at = partitionOf(id);
        if (known && at == last) {
            return;
        }
        last = at;
        known = true;
        absent = absent || dna.find(id.assetId(), id.fragmentId()) == nullptr;
    };
    forEachRoleRead(dna, cells, check);
    forEachJointRead(dna, cells, check);
    return absent;
}

// A composition a walk of its fragments reads: the fragment keying it,
// its slot there and its lists.
struct Composed {
    const dna3::Fragment* owner;
    n2io::LengthType slot;
    Cells cells;
};

// Whether `composition`, read as `composed`, names `partition`: its own,
// a non-null cell's, a closure part's, a listed object's or that of a
// joint or a role the resolver reads.
bool names(const dna3::DNA& dna, const Composed& composed, n2io::PersistentId composition, const Partition& partition) {
    if (partitionOf(composition) == partition) {
        return true;
    }
    const auto& owner = *composed.owner;
    const auto slot = composed.slot;
    const auto& cells = composed.cells;
    const n2io::Buffer<const n2io::PersistentId> columns[4] = {cells.parents, cells.children, cells.followers, cells.providers};
    for (const auto& column : columns) {
        const auto length = column.length();
        for (n2io::LengthType k = 0; k < length; ++k) {
            if (!isNull(column[k]) && partitionOf(column[k]) == partition) {
                return true;
            }
        }
    }
    const bool inClosure = !forEachResidentChild(dna, owner, slot, [&](n2io::PersistentId child) {
        return forEachPartUnder(dna, child, [&](n2io::PersistentId part) {
            if (partitionOf(part) == partition) {
                return false;
            }
            return forEachListing(dna, part, [&](n2io::ObjectType /*listed*/, n2io::Buffer<const n2io::PersistentId> ids) {
                const auto length = ids.length();
                for (n2io::LengthType i = 0; i < length; ++i) {
                    if (!isNull(ids[i]) && partitionOf(ids[i]) == partition) {
                        return false;
                    }
                }
                return true;
            });
        });
    });
    if (inClosure) {
        return true;
    }
    bool read = false;
    forEachRoleRead(dna, cells, [&](n2io::PersistentId role) { read = read || partitionOf(role) == partition; });
    forEachJointRead(dna, cells, [&](n2io::PersistentId joint) { read = read || partitionOf(joint) == partition; });
    return read;
}

// The gates of a read of the composition. False, nothing to read: a null
// id, a composing fragment the DNA does not hold (`delivery` incomplete),
// one that does not key it. True: `composed` is set.
bool composedOf(const dna3::DNA& dna, n2io::PersistentId composition, Composed* composed, impl::Delivery* delivery) {
    if (isNull(composition)) {
        return false;
    }
    composed->slot = compositionSlot(dna, composition, composed->owner);
    if (composed->owner == nullptr) {
        delivery->incomplete = true;
        return false;
    }
    if (composed->slot == n2io::kInvalidSlot) {
        return false;
    }
    composed->cells = cellsOf(composed->owner->compositions(), composed->slot);
    return true;
}

// Whether `composed` names a fragment the DNA does not hold.
bool namesAbsentFragment(const dna3::DNA& dna, const Composed& composed) {
    const auto& cells = composed.cells;
    return namesAbsentFragment(dna, cells.parents) || namesAbsentFragment(dna, cells.children) ||
           namesAbsentFragment(dna, cells.followers) || namesAbsentFragment(dna, cells.providers) ||
           closureListsAbsentFragment(dna, *composed.owner, composed.slot) || readsAbsentFragment(dna, cells);
}

// The resident fragments `composed` names, in load order:
// visit(const dna3::Fragment&) -> bool, false stops.
template<class TVisit>
void forEachFragmentOf(const dna3::DNA& dna, n2io::PersistentId composition, const Composed& composed, TVisit&& visit) {
    for (const dna3::Fragment* fragment : dna.fragments()) {
        const Partition partition{fragment->assetId(), fragment->fragmentId()};
        if (names(dna, composed, composition, partition) && !visit(*fragment)) {
            return;
        }
    }
}

}  // namespace

Result membersOf(const dna3::DNA& dna,
                 n2io::PersistentId composition,
                 n2io::ObjectType objectType,
                 MemberEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    Composed composed{};
    if (!composedOf(dna, composition, &composed, &delivery)) {
        return delivery.verdict();
    }
    delivery.incomplete = namesAbsentFragment(dna, composed.cells.children);
    delivery.stopped = !forEachResidentChild(dna, *composed.owner, composed.slot, [&](n2io::PersistentId child) {
        return forEachPartUnder(dna, child, [&](n2io::PersistentId part) {
            return forEachListing(dna, part, [&](n2io::ObjectType listed, n2io::Buffer<const n2io::PersistentId> ids) {
                if (listed != objectType) {
                    return true;
                }
                const auto length = ids.length();
                for (n2io::LengthType i = 0; i < length; ++i) {
                    if (isNull(ids[i])) {
                        continue;
                    }
                    ++delivery.delivered;
                    if (!enumerator->visit(part, ids[i])) {
                        return false;
                    }
                }
                return true;
            });
        });
    });
    return delivery.verdict();
}

Result fragmentsOf(const dna3::DNA& dna, n2io::PersistentId composition, FragmentEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    Composed composed{};
    if (!composedOf(dna, composition, &composed, &delivery)) {
        return delivery.verdict();
    }
    delivery.incomplete = namesAbsentFragment(dna, composed);
    forEachFragmentOf(dna, composition, composed, [&](const dna3::Fragment& fragment) {
        ++delivery.delivered;
        delivery.stopped = !enumerator->visit(Partition{fragment.assetId(), fragment.fragmentId()});
        return !delivery.stopped;
    });
    return delivery.verdict();
}

std::uint32_t memberLodOf(const dna3::DNA& dna, n2io::PersistentId composition, n2io::AssetId memberAsset, std::uint32_t lod) {
    const impl::AssetKey member{composition.databaseId(), memberAsset};
    n2io::Buffer<const std::uint32_t> entry;
    const dna3::Fragment* owner = dna.find(composition.assetId(), composition.fragmentId());
    if (owner != nullptr) {
        const auto compositions = owner->compositions();
        const auto slot = compositions.ids().slot(composition);
        if (slot != n2io::kInvalidSlot) {
            entry = memberEntryOf(*owner, cellsOf(compositions, slot), member);
        }
    }
    return memberLodAt(entry, lod, [&] { return declaredLodsOf(dna, member); });
}

Result inactiveObjects(const dna3::DNA& dna,
                       n2io::PersistentId composition,
                       av::ConstArrayView<std::uint32_t> lods,
                       ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (lods.size() == 0u) {
        return Result{Status::InvalidConfig, 0u};
    }
    impl::Delivery delivery;
    Composed composed{};
    if (!composedOf(dna, composition, &composed, &delivery)) {
        return delivery.verdict();
    }
    delivery.incomplete = namesAbsentFragment(dna, composed);
    const auto composing = impl::assetOf(*composed.owner);
    bool unfetched = false;
    const auto characterLods = declaredLodsOf(dna, composing, &unfetched);
    if (characterLods == 0u) {
        delivery.incomplete = delivery.incomplete || unfetched;
        return delivery.verdict();
    }
    bool readable = true;
    forEachFragmentOf(dna, composition, composed, [&](const dna3::Fragment& member) {
        readable = dna3::LODSets{member.descriptor()}.readable();
        return readable;
    });
    if (!readable) {
        return Result{Status::ValidationFailed, 0u};
    }
    // The last member read on no axis: an asset's descriptors are asked
    // once per span of its fragments.
    const dna3::Fragment* undeclared = nullptr;
    forEachFragmentOf(dna, composition, composed, [&](const dna3::Fragment& member) {
        auto axis = memberAxisOf(dna, *composed.owner, composed.cells, member);
        if (axis.declared == 0u) {
            if (undeclared != nullptr && impl::sameAsset(*undeclared, member)) {
                return true;
            }
            if (!delivery.incomplete) {
                bool cold = false;
                axis.declared = declaredLodsOf(dna, impl::assetOf(member), &cold);
                delivery.incomplete = cold;
            }
            if (axis.declared == 0u) {
                undeclared = &member;
                return true;
            }
        }
        dna3::LODSets sets{member.descriptor()};
        if (impl::lodSetsUnfetched(member, &sets)) {
            delivery.incomplete = true;
            return true;
        }
        // Sets the pass above read readable or unloaded and that landed
        // unreadable since: their objects are not delivered, and the next
        // call refuses ValidationFailed delivering nothing.
        if (!sets.readable()) {
            delivery.incomplete = true;
            return true;
        }
        impl::forEachInactiveObject(
            member,
            sets,
            lods.size(),
            [&](std::size_t k, std::uint32_t* lod) {
                if (lods[k] >= characterLods) {
                    return false;
                }
                *lod = memberLodAt(axis, lods[k]);
                return true;
            },
            enumerator,
            &delivery);
        return !delivery.stopped && delivery.refusal == Status::Ok;
    });
    return delivery.verdict();
}

Completeness compositionComplete(const dna3::DNA& dna, n2io::PersistentId composition) {
    const dna3::Fragment* owner = dna.find(composition.assetId(), composition.fragmentId());
    if (owner == nullptr) {
        return Completeness::Partial;
    }
    const auto compositions = owner->compositions();
    const auto slot = compositions.ids().slot(composition);
    if (slot == n2io::kInvalidSlot) {
        return Completeness::Broken;
    }
    Completeness worst = Completeness::Complete;
    const auto check = [&](Presence presence) {
        if (presence == Presence::Unheld) {
            worst = Completeness::Broken;
        } else if (presence == Presence::Absent && worst == Completeness::Complete) {
            worst = Completeness::Partial;
        }
    };
    const auto checkPart = [&](n2io::PersistentId part) {
        if (!isNull(part)) {
            check(partPresence(dna, part));
        }
    };
    const auto cells = cellsOf(compositions, slot);
    const n2io::Buffer<const n2io::PersistentId> columns[4] = {cells.parents, cells.children, cells.followers, cells.providers};
    for (const auto& column : columns) {
        const auto length = column.length();
        for (n2io::LengthType k = 0; k < length; ++k) {
            checkPart(column[k]);
        }
    }
    RoleReader reader{dna};
    forEachRoleRead(dna, cells, [&](n2io::PersistentId role) { check(reader.read(role).presence); });
    forEachJointRead(dna, cells, [&](n2io::PersistentId joint) { check(jointPresence(dna, joint)); });
    if (worst == Completeness::Complete && closureListsAbsentFragment(dna, *owner, slot)) {
        worst = Completeness::Partial;
    }
    return worst;
}

Result bindingsOf(const dna3::DNA& dna,
                  n2io::PersistentId composition,
                  BindingEnumerator* enumerator,
                  dna3::MemoryResource* memRes) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    Result verdict{Status::InvalidTarget, 0u};
    const dna3::Fragment* owner = nullptr;
    const auto slot = compositionSlot(dna, composition, owner);
    if (owner == nullptr && !isNull(composition)) {
        return Result{Status::Incomplete, 0u};
    }
    if (slot == n2io::kInvalidSlot) {
        return verdict;
    }
    const auto cells = cellsOf(owner->compositions(), slot);
    // The structural facts the resolver checks: a column not its anchor's
    // length is refused, never read to the shorter list, so is a pair whose
    // mode cell names no pairing rule and a role it reads whose types cell
    // names no role type, and a character axis declared past the ceiling is
    // refused before the walk over it.
    if (!columnsParallel(cells)) {
        verdict.status = Status::ValidationFailed;
        return verdict;
    }
    const auto characterLods = declaredLodsOf(dna, impl::assetOf(*owner));
    if (characterLods > dna3::kMaxNumLODs) {
        verdict.status = Status::ValidationFailed;
        return verdict;
    }
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (!isCorrespondenceMode(cells.modes[k])) {
            verdict.status = Status::ValidationFailed;
            return verdict;
        }
    }
    bool roleTyped = true;
    RoleReader reader{dna};
    forEachRoleRead(dna, cells, [&](n2io::PersistentId role) {
        roleTyped = roleTyped && isPartRoleType(reader.read(role).type);
    });
    if (!roleTyped) {
        verdict.status = Status::ValidationFailed;
        return verdict;
    }
    Resolution r{dna, memRes};
    const n2io::Buffer<const n2io::PersistentId> columns[4] = {cells.parents, cells.children, cells.followers, cells.providers};
    for (const auto& column : columns) {
        const auto length = column.length();
        for (n2io::LengthType k = 0; k < length; ++k) {
            if (isNull(column[k])) {
                continue;
            }
            const auto presence = partPresence(dna, column[k]);
            if (presence == Presence::Unheld) {
                verdict.status = Status::MemberNotHeld;
                return verdict;
            }
            r.pending = r.pending || presence == Presence::Absent;
        }
    }
    if (!readCellsHeld(r, cells)) {
        verdict.status = Status::MemberNotHeld;
        return verdict;
    }
    markAbsentListings(r, *owner, slot);
    for (n2io::LengthType e = 0; e < cells.numEdges; ++e) {
        if (bothHeld(dna, cells.parents[e], cells.children[e]) && !attachEdge(r, cells.parents[e], cells.children[e])) {
            verdict.status = Status::EndpointUndecided;
            return verdict;
        }
    }
    if (followerGraphCyclic(r, cells)) {
        verdict.status = Status::FollowerCycle;
        return verdict;
    }
    for (n2io::LengthType k = 0; k < cells.numPairs; ++k) {
        if (bothHeld(dna, cells.followers[k], cells.providers[k]) &&
            !followPair(r, cells.followers[k], cells.providers[k], cells.modes[k])) {
            verdict.status = Status::FollowerCorrespondence;
            return verdict;
        }
    }
    if (doubleTransform(dna, cells)) {
        verdict.status = Status::DoubleTransform;
        return verdict;
    }
    for (const auto& attachment : r.attachments) {
        const auto parent = locateJoint(r, attachment.parentJoint);
        const auto child = locateJoint(r, attachment.childJoint);
        verdict.status = pairedActivity(r, *owner, cells, characterLods, parent, child);
        if (verdict.status != Status::Ok) {
            return verdict;
        }
    }
    for (const auto& following : r.followers) {
        const auto provider = locateJoint(r, following.providerJoint);
        const auto follower = locateJoint(r, following.followerJoint);
        verdict.status = pairedActivity(r, *owner, cells, characterLods, provider, follower);
        if (verdict.status != Status::Ok) {
            return verdict;
        }
    }
    impl::Delivery delivery;
    for (const auto& attachment : r.attachments) {
        ++delivery.delivered;
        if (!enumerator->visit(attachment)) {
            delivery.stopped = true;
            return delivery.verdict();
        }
    }
    for (const auto& following : r.followers) {
        ++delivery.delivered;
        if (!enumerator->visit(following)) {
            delivery.stopped = true;
            return delivery.verdict();
        }
    }
    return Result{r.pending ? Status::Incomplete : Status::Ok, delivery.delivered};
}

}  // namespace dna3algo
