// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Shared analysis tier over a set of fragments (the "frames"): the uniform
// object-table walk validation and the operations pipeline consume.
// Everything here is subject-agnostic - WHAT exists (defined PersistentIds,
// slot lookups for the topology-bearing singletons); policy (issue
// reporting, gating) stays with the caller, injected through the walk
// callbacks.
//
// The table walks ride the TableVisitor introspect capability: the SCHEMA is
// the registry, so a new keyed unit becomes visible to the census, the
// id/name lookups and the activity walks with no edit here.

#include "dna3algo/Common.h"
#include "dna3algo/Objects.h"
#include "dna3algo/Types.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/Views.h>
#include <dna3/views/Expressions.h>
#include <dna3/views/PSDDefinitions.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/PersistentId.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace dna3algo {
namespace impl {

using PidSet = pma::UnorderedSet<n2io::PersistentId>;

// (frame, chunk, ordinal) of an object in its table - the back-reference
// the topology checks and selection machinery resolve through.
struct ObjectSlot {
    std::uint32_t frame;
    std::uint32_t unitId;
    n2io::LengthType ordinal;
};

using PidMap = pma::UnorderedMap<n2io::PersistentId, ObjectSlot>;

// Per id, the ids one direction of an edge set holds for it.
using EdgeMap = pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::PersistentId>>;

inline void link(EdgeMap& edges, n2io::PersistentId key, n2io::PersistentId value, const pma::PolyAllocator<char>& alloc) {
    auto it = edges.find(key);
    if (it == edges.end()) {
        const auto fresh = makeVec<n2io::PersistentId>(alloc);
        it = edges.emplace(key, fresh).first;
    }
    it->second.push_back(value);
}

// The per-cell null test of every walk: by reference, as OneTarget::contains.
inline bool isNull(const n2io::PersistentId& id) {
    return id == n2io::PersistentId{};
}

// The slot at which `ids` keys `id`; kInvalidSlot when the table keys it
// nowhere - a null id, and an id the slot map leads past the column or to
// the slot of another id, as bytes read without the layout gate may.
inline n2io::LengthType keyedSlot(const n2io::Buffer<const n2io::PersistentId>& ids, n2io::PersistentId id) {
    if (isNull(id)) {
        return n2io::kInvalidSlot;
    }
    const auto slot = ids.slot(id);
    return slot < ids.length() && ids[slot] == id ? slot : n2io::kInvalidSlot;
}

// An OwnerRef cell naming a keyed RECORD's owner: key-parallel (an op's
// graph) or the record's own scalar. On an Anchor column the cell
// attributes an identity-less group entry (an auxiliary row, a solver's
// driver row) to the object it names - the entry goes with the object, the
// record stays.
inline bool ownsRecord(const n2io::ReferenceMetadata& metadata) {
    return metadata.ownershipScope == n2io::OwnershipScope::Record;
}

using ParentMap = pma::UnorderedMap<n2io::PersistentId, n2io::PersistentId>;

// The parent of every joint of the fragment's resident chunks that `keep`
// accepts, added to `parents`; a slot past its table's parentIds column
// names itself. A joint is defined in exactly one chunk of a set: false at
// the first one `parents` already holds (a defect validate reports as
// DuplicateDefinition), which has no one parent to read.
template<typename TKeep>
bool collectJointParents(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc, TKeep keep, ParentMap* parents) {
    const auto residentIds = chunkIds(fragment, alloc);
    for (const auto unitId : residentIds) {
        const auto ids = fragment.joints(unitId).ids();
        const auto links = fragment.joints(unitId).parentIds();
        const auto length = ids.length();
        for (n2io::LengthType i = 0; i < length; ++i) {
            const n2io::PersistentId id = ids[i];
            if (isNull(id) || !keep(id)) {
                continue;
            }
            const auto parent = i < links.length() ? links[i] : id;
            if (!parents->emplace(id, parent).second) {
                return false;
            }
        }
    }
    return true;
}
// One fragment of the analysed set: its descriptor's authored rig numLODs
// (0 = unauthored) and its LOD sets, read once - numLODs ahead of the sets:
// a descriptor landing between the two reads gives a count of 0 beside
// stated sets. Sweeps iterate `chunkIds`, the resident axis.
struct Frame {
    Frame(const dna3::Fragment& fragment_,
          const dna3::Descriptor<dna3::ReadOnly>& descriptor,
          pma::Vector<std::uint32_t> chunkIds_) :
        fragment{&fragment_},
        numLODs{descriptor.numLODs()},
        sets{descriptor},
        chunkIds{std::move(chunkIds_)} {
    }

    const dna3::Fragment* fragment;
    std::uint32_t numLODs;
    dna3::LODSets sets;
    pma::Vector<std::uint32_t> chunkIds;
};

// Frame over one fragment: every resident chunk swept.
inline Frame frameOf(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    return Frame{fragment, fragment.descriptor(), impl::chunkIds(fragment, alloc)};
}

// Whether every unit of the fragment is loaded - what a read that runs no
// walk over the fragment, or that must not take its resident entries for
// the whole, asks first. One IndexTable pass.
inline bool everyUnitLoaded(const dna3::Fragment& fragment) {
    struct ResidencyScan : n2io::Enumerator {
        bool loaded = true;

        bool visit(n2io::Unit unit) override {
            loaded = unit.status() == n2io::UnitStatus::Ready;
            return loaded;
        }
    };
    ResidencyScan scan;
    fragment.enumerate(&scan);
    return scan.loaded;
}

// What an edit of a set answers for a fragment it cannot write, from the
// edit's verdict on that fragment with nothing written (`checked`: data 0
// where the edit would write nothing of it): the verdict's refusal as is,
// ImmutableBacking where the edit would write the fragment, Ok where it
// leaves it as it is.
inline Status immutableVerdict(const Result& checked) {
    if (checked.status != Status::Ok) {
        return checked.status;
    }
    return checked.data != 0u ? Status::ImmutableBacking : Status::Ok;
}

// The gate ahead of a set edit's first write, over the fragments of
// `fragments` (pointers, in order) whose backing is not Mutable. One
// holding a unit that is not loaded answers CommitFailed ahead of every
// verdict, wherever it stands in the set: its resident entries are not the
// whole. Else `verdict(fragment)` - Ok, ImmutableBacking or the edit's own
// refusal - is asked of each in order, the first that is not Ok returned
// and no later fragment asked. The refusing fragment goes out through
// `refusing` (null: not wanted).
template<class TFragments, class TVerdict>
Status immutableRefusal(const TFragments& fragments, TVerdict&& verdict, const dna3::Fragment** refusing = nullptr) {
    const auto refusedBy = [refusing](const dna3::Fragment& fragment, Status status) {
        if (refusing != nullptr) {
            *refusing = &fragment;
        }
        return status;
    };
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        const dna3::Fragment& fragment = *fragments[i];
        if (!isMutable(fragment) && !everyUnitLoaded(fragment)) {
            return refusedBy(fragment, Status::CommitFailed);
        }
    }
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        const dna3::Fragment& fragment = *fragments[i];
        if (isMutable(fragment)) {
            continue;
        }
        const Status one = verdict(fragment);
        if (one != Status::Ok) {
            return refusedBy(fragment, one);
        }
    }
    return Status::Ok;
}

// Run `convert(fragment, alloc)` over every fragment of `dna` whose backing
// is Mutable, atomically over the set, behind immutableRefusal over
// `check(fragment, alloc)`, immutableVerdict's `checked`, for the others,
// which stay as they are. Each fragment is checkpointed just before its own
// conversion; a refusal restores the fragments converted so far, the
// refusing one included, in order, leaves the rest untouched and is
// returned as is - SwapFailed when a restore fails. Capture is not a
// fallible condition here: a snapshot that cannot be taken is an
// allocation failure.
template<class TCheck, class TConvert>
Result convertAcrossSet(dna3::DNA* dna, dna3::MemoryResource* memRes, TCheck check, TConvert convert) {
    if (dna == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const pma::PolyAllocator<char> alloc{memRes};
    auto fragments = dna->fragments();
    const Status refusal = immutableRefusal(fragments, [&check, &alloc](const dna3::Fragment& fragment) {
        return immutableVerdict(check(fragment, alloc));
    });
    if (refusal != Status::Ok) {
        return Result{refusal, 0u};
    }
    auto snapshots = makeVec<SnapshotStream>(alloc);
    Result total{Status::Ok, 0u};
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        if (!isMutable(*fragments[i])) {
            snapshots.push_back(SnapshotStream{});
            continue;
        }
        snapshots.push_back(captureSnapshot(*fragments[i], memRes));
        const Result result = convert(*fragments[i], alloc);
        if (result.status != Status::Ok) {
            bool restored = true;
            for (std::size_t j = 0; j <= i; ++j) {
                restored = (!isMutable(*fragments[j]) || restoreSnapshot(fragments[j], snapshots[j])) && restored;
            }
            return restored ? result : Result{Status::SwapFailed, 0u};
        }
        total.data += result.data;
    }
    return total;
}

// The defined-object index: the frames under analysis (one for Fragment
// scope; every loaded fragment for DNA scope), the union of every keyed
// table's ids across all frames and chunks, and (frame, chunk, ordinal)
// lookups for the topology-bearing singletons. A reference resolves
// iff it is a member of `defined`.
struct ObjectIndex {
    pma::PolyAllocator<char> alloc;  // declared first: every member below draws from it
    pma::Vector<Frame> frames;
    PidSet defined;
    PidMap expressions;
    PidMap phases;
    PidMap psdDefinitions;

    explicit ObjectIndex(dna3::MemoryResource* memRes) :
        alloc{memRes},
        frames{impl::makeVec<Frame>(alloc)},
        defined{impl::makeHashed<PidSet>(alloc)},
        expressions{impl::makeHashed<PidMap>(alloc)},
        phases{impl::makeHashed<PidMap>(alloc)},
        psdDefinitions{impl::makeHashed<PidMap>(alloc)} {
    }
};

// Appends the frame of `fragment`.
inline void appendFrame(ObjectIndex* index, const dna3::Fragment& fragment) {
    index->frames.push_back(frameOf(fragment, index->alloc));
}
// The keyed-table walk: visit(const n2io::KeyTableMetadata&, ids, names,
// references) -> bool; returning false stops, and `stopped` remembers it
// across the units of the walk the adapter is handed. Allocation-free.
template<class TVisit>
struct KeyTableAdapter : n2io::TableVisitor {
    TVisit* visit;
    bool stopped = false;

    bool onKeyTable(const n2io::KeyTableMetadata& metadata,
                    n2io::Buffer<const n2io::PersistentId> ids,
                    n2io::Buffer<n2io::Buffer<const char>> names,
                    n2io::KeyColumns references) override {
        if (!(*visit)(metadata, ids, names, references)) {
            stopped = true;
        }
        return !stopped;
    }
};

// The keyed tables of the units `filter` admits (null: every unit); the
// table read's verdict.
template<class TVisit>
inline dna3::Result forEachKeyTable(const dna3::Fragment& f, TVisit&& visit, const n2io::ImageFilter* filter = nullptr) {
    KeyTableAdapter<typename std::remove_reference<TVisit>::type> adapter;
    adapter.visit = &visit;
    return dna3::introspect(f, &adapter, filter);
}

// The refusal a dna3algo read answers with for the table read's verdict
// `walked`: ValidationFailed for CorruptUnit, `skipped` for
// UnitNotResident, Ok - none - for every other.
inline Status tableReadRefusal(const dna3::Result& walked, Status skipped) {
    return walked.status == dna3::Status::CorruptUnit       ? Status::ValidationFailed
           : walked.status == dna3::Status::UnitNotResident ? skipped
                                                            : Status::Ok;
}

// The non-null ids at slots [first, end) of one keyed table at `unit` to
// `enumerator`, slot ascending, counted in `delivery`; false once the
// enumerator stops. `ids` by reference, a measured exception: the walk
// would otherwise copy the handle once a unit.
inline bool deliver(const n2io::Buffer<const n2io::PersistentId>& ids,
                    n2io::UnitId unit,
                    n2io::LengthType first,
                    n2io::LengthType end,
                    ObjectEnumerator* enumerator,
                    Delivery* delivery) {
    for (n2io::LengthType slot = first; slot < end; ++slot) {
        if (isNull(ids[slot])) {
            continue;
        }
        ++delivery->delivered;
        if (!enumerator->visit(ids[slot], dna3algo::ObjectSlot{unit, slot})) {
            delivery->stopped = true;
            return false;
        }
    }
    return true;
}

// inactiveObjects over `fragment` and the `sets` read from it, the LODs
// kept being those `lodAt(k, &lod)` writes for k < `length`; a k it returns
// false for is no LOD and keeps the units active at every LOD alone.
// `delivery` gathers one query's fragments, whose walk a refusal ends.
template<class TLodAt>
inline void forEachInactiveObject(const dna3::Fragment& fragment,
                                  const dna3::LODSets& sets,
                                  std::size_t length,
                                  TLodAt&& lodAt,
                                  ObjectEnumerator* enumerator,
                                  Delivery* delivery) {
    auto visit = [&](const n2io::KeyTableMetadata& metadata,
                     const n2io::Buffer<const n2io::PersistentId>& ids,
                     const n2io::Buffer<n2io::Buffer<const char>>& /*names*/,
                     const n2io::KeyColumns& /*references*/) -> bool {
        const auto unit = metadata.partitioned ? metadata.unitId : n2io::UnitId{0u};
        const dna3::LODSet set = lodSetOf(sets, metadata.partitioned, unit);
        for (std::size_t k = 0; k < length; ++k) {
            std::uint32_t lod = 0u;
            if (lodAt(k, &lod) ? set.activeAt(lod) : everyLOD(set)) {
                return true;
            }
        }
        return deliver(ids, unit, 0u, ids.length(), enumerator, delivery);
    };
    checkKeyedWalk(fragment, forEachKeyTable(fragment, visit), delivery);
}

// Register `ids` as defined objects; onDuplicate(id, ordinal, chunk, field)
// on an id seen twice.
template<class TOnDuplicate>
inline void insertDefined(ObjectIndex& index,
                          n2io::Buffer<const n2io::PersistentId> ids,
                          std::uint32_t chunk,
                          const char* field,
                          TOnDuplicate&& onDuplicate) {
    const auto length = ids.length();
    for (n2io::LengthType i = 0; i < length; ++i) {
        if (isNull(ids[i])) {
            continue;
        }
        if (!index.defined.insert(ids[i]).second) {
            onDuplicate(ids[i], i, chunk, field);
        }
    }
}

// Collect one frame's defined ids into the index; the table read's verdict.
// onDuplicate(id, ordinal, chunk, field) on an id seen twice.
template<class TOnDuplicate>
inline dna3::Result collectDefinedFrame(ObjectIndex& index, std::uint32_t frame, TOnDuplicate&& onDuplicate) {
    const dna3::Fragment& f = *index.frames[frame].fragment;
    auto visit = [&](const n2io::KeyTableMetadata& metadata,
                     n2io::Buffer<const n2io::PersistentId> ids,
                     n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                     n2io::KeyColumns /*references*/) -> bool {
        insertDefined(index, ids, metadata.partitioned ? metadata.unitId : 0u, metadata.table, onDuplicate);
        PidMap* slotsOf = nullptr;
        if (metadata.assigns == dna3::objects::Expression) {
            slotsOf = &index.expressions;
        } else if (metadata.assigns == dna3::objects::ExpressionPhase) {
            slotsOf = &index.phases;
        } else if (metadata.assigns == dna3::objects::PSDDefinition) {
            slotsOf = &index.psdDefinitions;
        }
        if (slotsOf != nullptr) {
            auto& slots = *slotsOf;
            const auto length = ids.length();
            for (n2io::LengthType i = 0; i < length; ++i) {
                if (!isNull(ids[i])) {
                    const ObjectSlot slot{frame, 0u, i};
                    slots.emplace(ids[i], slot);
                }
            }
        }
        return true;
    };
    return forEachKeyTable(f, visit);
}

// Visit every (id, name) pair of every keyed table of one fragment:
// visit(n2io::PersistentId, n2io::Buffer<const char>). Tables
// without a declared DisplayName column contribute nothing. The table
// read's verdict.
template<class TVisit>
inline dna3::Result forEachIdNamePair(const dna3::Fragment& f, TVisit&& visit) {
    auto adapter = [&](const n2io::KeyTableMetadata& /*metadata*/,
                       n2io::Buffer<const n2io::PersistentId> ids,
                       n2io::Buffer<n2io::Buffer<const char>> names,
                       n2io::KeyColumns /*references*/) -> bool {
        const auto idsLength = ids.length();
        const auto namesLength = names.length();
        const auto numEntries = idsLength < namesLength ? idsLength : namesLength;
        for (n2io::LengthType i = 0; i < numEntries; ++i) {
            if (!isNull(ids[i])) {
                visit(ids[i], names[i]);
                assert(ids.length() == idsLength && names.length() == namesLength &&
                       "fragment edited structurally from a visit of a forEachIdNamePair walk");
            }
        }
        return true;
    };
    return forEachKeyTable(f, adapter);
}

}  // namespace impl
}  // namespace dna3algo
