// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

namespace impl {

// An image's identity: the database id its header carries and the asset
// and fragment its identity caches hold - the triple a PersistentId
// assigned in it names.
struct ImageIdentity {
    DatabaseId databaseId;
    AssetId assetId;
    FragmentId fragmentId;
};

// Rewrites every reachable `PersistentId` cell whose full triple matches
// the old identity - definitions, references and bookkeeping ids alike;
// graph classifications never cause remap omissions. The kernel prunes
// PID-free branches and skips ordinalToSlot (slot indices, never identities).
struct PersistentIdRemapper : walk::PolicyBase<PersistentIdRemapper> {
    ImageIdentity from;
    ImageIdentity to;
    SizeType rewritten = 0;

    PersistentIdRemapper(const ImageIdentity& from_, const ImageIdentity& to_) :
        from(from_),
        to(to_) {
    }

    static const bool kSlotMapIdentity = true;
    static const bool kSlotMapBookkeeping = false;

    template<class TField>
    struct Wants : std::integral_constant<bool, walk::ContainsPids<typename TField::Value>::value> {};

    void rewrite(PersistentId& id) {
        // All-zero is the NULL sentinel, not an identity match: on a
        // (0,0,0)-identity image the triple test alone would restamp null
        // references as if they were its ids. Nulls stay uncounted.
        if (id == PersistentId{}) {
            return;
        }
        if (id.databaseId() == from.databaseId && id.assetId() == from.assetId && id.fragmentId() == from.fragmentId) {
            id = id.remapped(to.databaseId, to.assetId, to.fragmentId);
            ++rewritten;
        }
    }

    walk::Control leaf(PersistentId& id, const PathComponent& /*component*/) {
        rewrite(id);
        return walk::Control::Continue;
    }

    template<typename T>
    walk::Control leaf(T&, const PathComponent&) {
        return walk::Control::Continue;  // non-PID content inside a PID-bearing branch
    }

    walk::Control leafSpan(PersistentId* ids, LengthType length, const PathComponent& /*component*/) {
        for (LengthType i = 0; i < length; ++i) {
            rewrite(ids[i]);
        }
        return walk::Control::Continue;
    }

    template<typename T>
    walk::Control leafSpan(T*, LengthType, const PathComponent&) {
        return walk::Control::Continue;  // non-PID spans inside a PID-bearing branch
    }
};

}  // namespace impl

// Every refusal mutated nothing, generations included.
enum class RemapStatus : std::uint8_t {
    Remapped,  // may have moved no entry and restamped no PersistentId
    NotMutable,
    Uninitialized,  // no manifest to remap
    IdOutOfRange,   // a new asset or fragment id past the 24-bit wire fields
    // Two entries would carry one (type, version, assetId, fragmentId, id):
    // a map sending two entries of different versions of one type to one
    // unit id is not refused.
    Present,
};

// The counts are zero behind a refusal.
struct RemapResult {
    RemapStatus status;
    SizeType rewritten;
    // Index entries whose (type, version) TSchema does not declare, counted
    // by the walk of an identity change: moved with the rest, their ids
    // never walked. The caller's other schema layers must cover them, or the
    // caller refuses the remap up front. Zero where the identity stays.
    LengthType undeclaredUnits;
};

namespace impl {

// The unit-id map of a remap that moves no unit id, known by its type.
struct KeepUnitIds {
    UnitId operator()(LengthType /*slot*/, const Index& entry) const {
        return entry.id;
    }
};

// Where a remap sends one entry: its asset id, fragment id and unit id; type
// and version stay.
struct RemapTarget {
    AssetId assetId;
    FragmentId fragmentId;
    UnitId id;
};

inline bool movesTo(const Index& entry, const RemapTarget& target) {
    return target.assetId != entry.assetId || target.fragmentId != entry.fragmentId || target.id != entry.id;
}

// An entry of the old pair takes the new one; every entry takes the unit id
// `unitIds` answers.
template<class TUnitIds>
struct Remapping {
    AssetId oldAssetId;
    FragmentId oldFragmentId;
    AssetId newAssetId;
    FragmentId newFragmentId;
    const TUnitIds* unitIds;
    bool movesPair;  // the new pair is not the old

    bool inOldPair(const Index& entry) const {
        return entry.assetId == oldAssetId && entry.fragmentId == oldFragmentId;
    }

    RemapTarget targetOf(LengthType slot, const Index& entry) const {
        const bool moved = inOldPair(entry);
        return RemapTarget{moved ? newAssetId : entry.assetId, moved ? newFragmentId : entry.fragmentId, (*unitIds)(slot, entry)};
    }

    // Sends the entry to its target; a moved entry is marked Dirty.
    void send(LengthType slot, Index* entry) const {
        const RemapTarget target = targetOf(slot, *entry);
        if (movesTo(*entry, target)) {
            entry->assetId = target.assetId;
            entry->fragmentId = target.fragmentId;
            entry->id = target.id;
            entry->flags |= flags::Dirty;
        }
    }
};

// Every unit id kept: the old pair's entries move, and only under an identity
// change, whose walk marks every entry Dirty.
template<>
inline void Remapping<KeepUnitIds>::send(LengthType /*slot*/, Index* entry) const {
    if (inOldPair(*entry)) {
        entry->assetId = newAssetId;
        entry->fragmentId = newFragmentId;
    }
}

// A wider asset or fragment id would truncate silently in a PersistentId and
// fail the next load in an Index entry.
inline bool fitsWireFields(AssetId assetId, FragmentId fragmentId) {
    return (assetId & ~static_cast<AssetId>(PersistentId::kAssetIdMask)) == 0u &&
           (fragmentId & ~static_cast<FragmentId>(PersistentId::kFragmentIdMask)) == 0u;
}

inline Index remappedKeyOf(const Index& entry, const RemapTarget& target) {
    return impl::keyOf(UnitKey{entry.type, entry.version, target.id}, target.assetId, target.fragmentId);
}

// A moved entry landing on an entry that stays: found by lookup in the
// table as it stands, which is sorted.
template<class TUnitIds>
bool landsOnUnmoved(const IndexTable& indexTable, const Remapping<TUnitIds>& remapping) {
    const LengthType numIndices = indexTable.indices.length();
    for (LengthType i = 0; i < numIndices; ++i) {
        const Index& entry = indexTable.indices[i];
        const RemapTarget target = remapping.targetOf(i, entry);
        if (!movesTo(entry, target)) {
            continue;
        }
        const Index* hit = indexTable.get(UnitKey{entry.type, entry.version, target.id}, target.assetId, target.fragmentId);
        if (hit != nullptr && !movesTo(*hit, remapping.targetOf(static_cast<LengthType>(hit - &indexTable.indices[0]), *hit))) {
            return true;
        }
    }
    return false;
}

// Two moved entries landing on one tuple, where their keys do not ascend in
// slot order: sorted aside.
template<class TUnitIds, class TAllocator>
bool movedCollide(const IndexTable& indexTable, const Remapping<TUnitIds>& remapping, const TAllocator& alloc) {
    using TIndexAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<Index>;
    std::vector<Index, TIndexAlloc> keys{TIndexAlloc{alloc}};
    const LengthType numIndices = indexTable.indices.length();
    for (LengthType i = 0; i < numIndices; ++i) {
        const Index& entry = indexTable.indices[i];
        const RemapTarget target = remapping.targetOf(i, entry);
        if (movesTo(entry, target)) {
            keys.push_back(remappedKeyOf(entry, target));
        }
    }
    std::sort(keys.begin(), keys.end());
    return std::adjacent_find(keys.begin(), keys.end()) != keys.end();
}

// What a remap found before its first write.
struct RemapPlan {
    bool moves;     // an entry takes another place
    bool reorders;  // the table is re-sorted and the units re-packed
};

// The plan of a caller's map: it reorders only where the keys in slot order
// do not strictly ascend - ascending keys are distinct and keep every entry's
// position: one pass, no lookup. Reads only: nothing is written before it
// answers.
template<class TUnitIds, class TAllocator>
RemapStatus planRemap(const IndexTable& indexTable,
                      const Remapping<TUnitIds>& remapping,
                      RemapPlan* plan,
                      const TAllocator& alloc) {
    const LengthType numIndices = indexTable.indices.length();
    *plan = RemapPlan{false, false};
    bool movedAscend = true;
    Index lastMovedKey{};
    Index previousKey{};
    for (LengthType i = 0; i < numIndices; ++i) {
        const Index& entry = indexTable.indices[i];
        const RemapTarget target = remapping.targetOf(i, entry);
        const Index key = remappedKeyOf(entry, target);
        if (movesTo(entry, target)) {
            movedAscend = movedAscend && (!plan->moves || lastMovedKey < key);
            plan->moves = true;
            lastMovedKey = key;
        }
        plan->reorders = plan->reorders || (i != 0u && !(previousKey < key));
        previousKey = key;
    }
    if (!plan->reorders) {
        return RemapStatus::Remapped;
    }
    if (landsOnUnmoved(indexTable, remapping) || (!movedAscend && movedCollide(indexTable, remapping, alloc))) {
        return RemapStatus::Present;
    }
    return RemapStatus::Remapped;
}

// The plan where every unit id stays: the moved entries are the old pair's,
// in order among themselves, so a collision is one of them found under the
// new pair - never a moved entry, the pairs differing - and the order may
// break only where moved and unmoved entries mix: such a mix is re-packed
// without asking whether it breaks. One pass, forced inline as the remap it
// plans is.
template<class TAllocator>
N2IO_FORCE_INLINE RemapStatus
planRemap(const IndexTable& indexTable, const Remapping<KeepUnitIds>& remapping, RemapPlan* plan, const TAllocator& /*alloc*/) {
    *plan = RemapPlan{false, false};
    if (!remapping.movesPair) {
        return RemapStatus::Remapped;
    }
    bool anyUnmoved = false;
    for (const auto& entry : indexTable) {
        if (!remapping.inOldPair(entry)) {
            anyUnmoved = true;
            continue;
        }
        if (indexTable.get(UnitKey{entry.type, entry.version, entry.id}, remapping.newAssetId, remapping.newFragmentId) !=
            nullptr) {
            return RemapStatus::Present;
        }
        plan->moves = true;
    }
    plan->reorders = plan->moves && anyUnmoved;
    return RemapStatus::Remapped;
}

inline std::size_t payloadBytesOf(const IndexTable& indexTable) {
    std::size_t total = 0;
    for (const auto& idx : indexTable) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        total += static_cast<std::size_t>(idx.size);
        N2IO_IGNORE_USELESS_CAST_POP
    }
    return total;
}

// The units re-emitted back to back in table order from the first unit
// alignment past the entries, through `temp` (every payload's size), the
// slack the relayout orphans trimmed. Each entry's ptr still names its
// ORIGINAL payload (IndexTable::sort keeps the link). Forced inline: out of
// line it costs a re-pack instructions (callgrind).
N2IO_FORCE_INLINE void repackInTableOrder(ResidentImage* image, IndexTable* indexTable, char* temp, std::size_t totalPayload) {
    const LengthType numIndices = indexTable->indices.length();
    const std::size_t indicesFieldPos = sizeof(ImageHeader) + offsetof(IndexTable, indices);
    N2IO_IGNORE_USELESS_CAST_PUSH
    const std::size_t indicesStart =
        indicesFieldPos + static_cast<std::size_t>(static_cast<RelOffType>(indexTable->indices.relOffset));
    const std::size_t indicesEnd = indicesStart + static_cast<std::size_t>(numIndices) * sizeof(Index);
    N2IO_IGNORE_USELESS_CAST_POP
    const AbsOffType firstUnitStart = aligned<std::size_t>(indicesEnd, N2IO_DEFAULT_ALIGNMENT);

    std::size_t cursor = 0;
    for (LengthType i = 0; i < numIndices; ++i) {
        const auto& idx = indexTable->indices[i];
        std::memcpy(temp + cursor, image->get(idx.offset(image->get(0))), static_cast<std::size_t>(idx.size));
        cursor += static_cast<std::size_t>(idx.size);
    }
    std::memcpy(image->get(firstUnitStart), temp, totalPayload);

    AbsOffType newOff = firstUnitStart;
    for (LengthType i = 0; i < numIndices; ++i) {
        auto& idx = indexTable->indices[i];
        // Back-to-back packing relies on every canonical writer keeping
        // unit footprints 64-aligned.
        assert(idx.size % N2IO_DEFAULT_ALIGNMENT == 0u &&
               "unit payload size lost 64-alignment - packed relayout would misalign later units");
        idx.ptr.set(image->get(newOff));
        newOff += idx.size;
    }
    image->resize(firstUnitStart + totalPayload);
}

// The one remap behind every entry point. Where the identity changes, the
// header, the identity caches and every stored PersistentId of the old
// triple take the new one. A remap that changes neither identity nor unit
// id writes and advances nothing.
//
// Held Buffers and views read empty after a remap that wrote: the image
// generation and every unit's advance. A Unit handle names a slot and is
// re-enumerated. manifestHash stays stale until save's clean. Forced inline
// into each entry point: as a call of its own it costs every remap
// instructions (callgrind).
template<class TSchema, class TUnitIds, class TAllocator>
N2IO_FORCE_INLINE RemapResult remap(ResidentImage* image,
                                    const ImageIdentity& from,
                                    const ImageIdentity& to,
                                    const TUnitIds& unitIds,
                                    const TAllocator& alloc) {
    // The entry writes and the walk go through non-const get(), which is
    // null on ReadOnly.
    if ((image->traits() & traits::Mutable) == 0u) {
        return RemapResult{RemapStatus::NotMutable, 0u, 0u};
    }
    if (!validation::hasValidIndexLength(image)) {
        return RemapResult{RemapStatus::Uninitialized, 0u, 0u};
    }
    const bool movesPair = from.assetId != to.assetId || from.fragmentId != to.fragmentId;
    const bool identityChanges = movesPair || from.databaseId != to.databaseId;
    // Judged on the new pair itself, which the identity caches take even
    // where no entry carries the old one.
    if (identityChanges && !fitsWireFields(to.assetId, to.fragmentId)) {
        return RemapResult{RemapStatus::IdOutOfRange, 0u, 0u};
    }
    const Remapping<TUnitIds> remapping{from.assetId, from.fragmentId, to.assetId, to.fragmentId, &unitIds, movesPair};
    auto* indexTable = indexTableOf(image);
    RemapPlan plan{};
    const RemapStatus planned = planRemap(*indexTable, remapping, &plan, alloc);
    if (planned != RemapStatus::Remapped || (!identityChanges && !plan.moves)) {
        return RemapResult{planned, 0u, 0u};
    }
    // The relayout's buffer is allocated ahead of the first write.
    using TCharAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<char>;
    std::vector<char, TCharAlloc> temp{TCharAlloc{alloc}};
    if (plan.reorders) {
        temp.resize(payloadBytesOf(*indexTable));
    }

    const OperationScope scope{image};
    nextGeneration(image);
    image->nextUnitGenerations(0u, std::numeric_limits<AbsOffType>::max());

    if (identityChanges) {
        viewAs<ImageHeader>(image->get(0))->databaseId = to.databaseId;
    }
    const auto numIndices = indexTable->indices.length();
    for (LengthType i = 0; i < numIndices; ++i) {
        remapping.send(i, &indexTable->indices[i]);
    }

    if (plan.reorders) {
        indexTable->sort();
        repackInTableOrder(image, indexTable, temp.data(), temp.size());
        // A CROSS-UNIT shift: the relayout advances the generation itself.
        nextGeneration(image);
    }
    if (!identityChanges) {
        return RemapResult{RemapStatus::Remapped, 0u, 0u};
    }

    auto* caches = static_cast<ImageImpl*>(image);
    caches->setDatabaseId(to.databaseId);
    caches->setAssetId(to.assetId);
    caches->setFragmentId(to.fragmentId);

    PersistentIdRemapper remapper{from, to};
    indexTable = indexTableOf(image);
    LengthType undeclaredUnits = 0;
    for (LengthType i = 0; i < numIndices; ++i) {
        auto& idx = indexTable->indices[i];
        walk::UnitWalkDispatcher<PersistentIdRemapper> dispatch{image->get(idx.offset(image->get(0))), &remapper};
        if (!TSchema::forUnit(idx.type, idx.version, dispatch)) {
            ++undeclaredUnits;
        }
        // Every entry, unconditionally: cheaper than per-entry tracking, and
        // clean's re-hash is small against the risk of a stale hash.
        idx.flags |= flags::Dirty;
    }
    return RemapResult{RemapStatus::Remapped, remapper.rewritten, undeclaredUnits};
}

}  // namespace impl

// Explicit-old form: layered composition (base schema + extension deltas
// over ONE shared image) must thread the old identity through every layer -
// the first layer stamps the caches to the NEW triple, so a later layer
// re-deriving "old" from them would see old == new and no-op, leaving its
// units' PersistentIds on the retired identity.
template<class TSchema, class TAllocator>
RemapResult remap(ResidentImage* image,
                  DatabaseId oldDatabaseId,
                  AssetId oldAssetId,
                  FragmentId oldFragmentId,
                  DatabaseId newDatabaseId,
                  AssetId newAssetId,
                  FragmentId newFragmentId,
                  const TAllocator& alloc) {
    return impl::remap<TSchema>(image,
                                impl::ImageIdentity{oldDatabaseId, oldAssetId, oldFragmentId},
                                impl::ImageIdentity{newDatabaseId, newAssetId, newFragmentId},
                                impl::KeepUnitIds{},
                                alloc);
}

// Cache-derived form, single-schema callers only: the old identity is the
// image's current one.
template<class TSchema, class TAllocator>
RemapResult remap(ResidentImage* image,
                  DatabaseId newDatabaseId,
                  AssetId newAssetId,
                  FragmentId newFragmentId,
                  const TAllocator& alloc) {
    return remap<TSchema>(image,
                          image->databaseId(),
                          image->assetId(),
                          image->fragmentId(),
                          newDatabaseId,
                          newAssetId,
                          newFragmentId,
                          alloc);
}

// Unit-id form: the identity stays, and no stored PersistentId names a unit
// id, so no PersistentId is rewritten.
//
// `unitIds` is `UnitId operator()(LengthType slot, const Index& entry)
// const`: `slot` is the entry's position in the index table and `entry` the
// entry as it stands; answering `entry.id` keeps it. It is asked of a slot
// more than once, before any write and as each entry is written: a pure
// function of the two. A Singleton's place at id 0 is the caller's to keep:
// the layout gate judges it and this remap does not. TSchema names the
// image's schema as in the other forms; this form walks no unit.
template<class TSchema, class TUnitIds, class TAllocator>
RemapResult remap(ResidentImage* image, const TUnitIds& unitIds, const TAllocator& alloc) {
    const impl::ImageIdentity identity{image->databaseId(), image->assetId(), image->fragmentId()};
    return impl::remap<TSchema>(image, identity, identity, unitIds, alloc);
}

}  // namespace n2io
