// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// The dna3algo object walks driven by a callable, visit(id, at) -> bool,
// false stopping the delivery: the converters' id -> position maps and
// ordinal orders are filled from what a walk hands out, never from a
// per-unit pass over the key columns. The converters address a per-LOD
// table by a 16-bit LOD index, so an object a walk reports at a unit past
// that index (an IndexTable listing a unit no LOD axis reaches) is not
// delivered: it has no place in their maps and would fold into another
// unit's index.

#include "dna3tools/Containers.h"

#include <dna3algo/Objects.h>
#include <dna3algo/Types.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
#include <limits>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

// Read-only view of a mutable import target. Lookups and PID gathers must go
// through this: the mutable accessors auto-create units on a miss, stranding
// empty units (and inflating unitIdSpan()) at every queried chunk.
inline const dna3::Fragment& asConst(dna3::Fragment& fragment) {
    return fragment;
}

// The entry of a column at `slot`, `absent` where the column is short of
// it.
template<class TColumn, class TEntry>
inline TEntry entryAt(const TColumn& column, n2io::LengthType slot, TEntry absent) {
    return slot < column.length() ? column[slot] : absent;
}

// The entries of the span [offset, offset + length) a pool of `pool`
// entries holds: the one bound of a span a lookup column states over a
// pool, which is sized apart from it and indexed in 64 bits - a span's end
// can pass 32.
inline std::uint32_t heldLength(std::uint32_t offset, std::uint32_t length, n2io::LengthType pool) {
    if (offset >= pool) {
        return 0u;
    }
    const n2io::LengthType left = pool - offset;
    return length < left ? length : static_cast<std::uint32_t>(left);
}

template<class TVisit>
class ObjectEnumeratorOf final : public dna3algo::ObjectEnumerator {
public:
    explicit ObjectEnumeratorOf(TVisit& visit) :
        visit_{&visit} {
    }

    bool visit(n2io::PersistentId id, const dna3algo::ObjectSlot& at) override {
        if (at.unit > std::numeric_limits<std::uint16_t>::max()) {
            return true;
        }
        return (*visit_)(id, at);
    }

private:
    TVisit* visit_;
};

template<class TVisit>
inline void forEachDefinedObject(const dna3::Fragment& fragment, n2io::ObjectType type, TVisit&& visit) {
    ObjectEnumeratorOf<typename std::remove_reference<TVisit>::type> enumerator{visit};
    dna3algo::definedObjects(fragment, type, &enumerator);
}

template<class TVisit>
inline dna3algo::Result forEachActiveObject(const dna3::Fragment& fragment,
                                            n2io::ObjectType type,
                                            std::uint32_t lod,
                                            TVisit&& visit) {
    ObjectEnumeratorOf<typename std::remove_reference<TVisit>::type> enumerator{visit};
    return dna3algo::activeObjects(fragment, type, lod, &enumerator);
}

// The chunk holding each defined object of `type`: where an entry naming
// one object of the type is stored, so the entry is active where the
// object is.
inline impl::PidIndexMap objectChunks(const dna3::Fragment& fragment,
                                      n2io::ObjectType type,
                                      const pma::PolyAllocator<char>& alloc) {
    auto chunks = impl::makeHashed<impl::PidIndexMap>(alloc);
    forEachDefinedObject(fragment, type, [&chunks](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        chunks.emplace(id, at.unit);
        return true;
    });
    return chunks;
}

// The chunk an entry naming `object` is stored in: the object's, chunk 0
// for one `chunks` does not hold.
inline n2io::UnitId entryChunk(const impl::PidIndexMap& chunks, n2io::PersistentId object) {
    const auto chunk = chunks.find(object);
    return chunk != chunks.end() ? chunk->second : 0u;
}

// Every defined object of `type` and where it sits, keyed by id.
using ObjectSlots = pma::UnorderedMap<n2io::PersistentId, dna3algo::ObjectSlot>;

inline ObjectSlots objectSlots(const dna3::Fragment& fragment, n2io::ObjectType type, const pma::PolyAllocator<char>& alloc) {
    auto slots = impl::makeHashed<ObjectSlots>(alloc);
    forEachDefinedObject(fragment, type, [&slots](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        slots.emplace(id, at);
        return true;
    });
    return slots;
}

// The input list of delta group `group`: its blocks' control lists joined,
// coarsest set first (dna3algo::deltaGroupControls).
inline pma::Vector<n2io::PersistentId> deltaGroupControlIds(const dna3::Fragment& fragment,
                                                            n2io::PersistentId group,
                                                            const pma::PolyAllocator<char>& alloc) {
    pma::Vector<n2io::PersistentId> ids{pma::PolyAllocator<n2io::PersistentId>{alloc}};
    auto collect = [&ids](n2io::PersistentId id, const dna3algo::ObjectSlot& /*at*/) {
        ids.push_back(id);
        return true;
    };
    ObjectEnumeratorOf<decltype(collect)> enumerator{collect};
    dna3algo::deltaGroupControls(fragment, group, &enumerator);
    return ids;
}

}  // namespace dna3tools
