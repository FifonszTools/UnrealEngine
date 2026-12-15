// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// insert<TSchema>: map runtime (UnitType, fileVersion, UnitId) keys to
// compile-time TUnits, grow the IndexTable once by their count, open their
// payload extents in one byte move and initialise the Array/Pointer
// relOffsets. A refusal (UnknownType, PredatesDeclaration, Unordered,
// Present, Unaddressable) mutates nothing, so the caller can chain
// dispatchers. sortUnitKeys<TSchema> puts a caller's list in the order
// insert requires.

#include "n2io/Flags.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Layout.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/Types.h"
#include "n2io/UnitSplice.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <limits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace impl {

// Typed setters for the on-disk format primitives.
struct FieldFill {
    template<typename T>
    static void setOffset(Array<T>& array, RelOffType offset) {
        array.relOffset = offset;
    }

    template<typename T>
    static void setLength(Array<T>& array, LengthType length) {
        array.numElements = length;
    }
};

// The declaration a key selects, as the identity entry its unit will carry
// (ptr null, `size` the payload the unit needs, `flags` those it carries by
// its declaration); Inserted when one does.
template<class TSchema>
inline UnitInsertStatus declaredUnitOf(const n2io::UnitKey& unit, AssetId assetId, FragmentId fragmentId, Index& entry) {
    const HighestSupportedVersion declared = highestSupportedVersionOf<TSchema>(unit.type, unit.version);
    if (!declared.found) {
        return declared.typeKnown ? UnitInsertStatus::PredatesDeclaration : UnitInsertStatus::UnknownType;
    }
    entry = Index{};
    entry.type = unit.type;
    entry.version = declared.highestUnitVersion;
    entry.assetId = assetId;
    entry.fragmentId = fragmentId;
    entry.id = unit.id;
    entry.size = declared.unitSize;
    entry.flags = declared.unitFlags;
    return UnitInsertStatus::Inserted;
}

// Full-init mode (rangeStart = rangeEnd = 0): every relOffset converges on
// unitDataStart, the fresh unit's end.
struct UnitLayoutInitializer {
    Image* image;

    template<class TUnit>
    void operator()(AbsOffType unitOffset) {
        const auto unitDataStart =
            unitOffset + static_cast<AbsOffType>(aligned<SizeType>(sizeOf<TUnit>(), N2IO_DEFAULT_ALIGNMENT));
        LayoutInitializer init{image, unitDataStart, 0, 0};
        reflect::applyFields(*reinterpret_cast<TUnit*>(image->get(unitOffset)), init);
    }
};

// Where slot k's unit opens, k >= 1: slot k - 1's payload end.
inline AbsOffType unitOpeningAt(const Image* image, LengthType k) {
    const auto& prev = indexTableOf(image)->indices[k - 1u];
    return prev.offset(image->get(0)) + static_cast<AbsOffType>(prev.size);
}

}  // namespace impl

// The caller's keys in place, in the order insert<TSchema> requires - the
// table order of the units they select: by type, then the unit version
// the key's file version resolves to (highest-leq), then id, file version
// last. Keys resolving to one unit are repeats: the lowest file version
// stays, the others are dropped and the compacted length returned. Keys
// TSchema does not declare keep their raw (type, version, id) order among
// the rest - a type the schema has no unit of holds its type's place, a
// file version below every declaration of its type leads that type -
// neither compacted nor judged: insert's preflight reports them, and a
// schema extending TSchema's declarations finds a list at one file
// version in its own table order. Allocates nothing: an in-place sort,
// one resolution per key beside the comparisons.
template<class TSchema>
LengthType sortUnitKeys(n2io::UnitKey* keys, LengthType numKeys) {
    if (numKeys == 0u) {
        return 0u;
    }
    n2io::UnitKey* const end = keys + numKeys;
    std::sort(keys, end);

    // In raw order a type's keys are contiguous and by file version: the
    // ones below every declaration lead, then the declared ones, those
    // resolving to one unit version forming a span (HasSortedFileVersions
    // makes highest-leq monotone in the file version). Each span re-sorts
    // by (id, file version) and compacts behind the write cursor;
    // everything else passes as it lies. `entry` resolves `*span`, carried
    // over from the probe that ended the span before it.
    const auto byIdThenVersion = [](const n2io::UnitKey& a, const n2io::UnitKey& b) {
        return a.id != b.id ? a.id < b.id : a.version < b.version;
    };
    n2io::UnitKey* write = keys;
    n2io::UnitKey* span = keys;
    Index entry{};
    UnitInsertStatus verdict = impl::declaredUnitOf<TSchema>(*span, AssetId{}, FragmentId{}, entry);
    while (span != end) {
        if (verdict != UnitInsertStatus::Inserted) {
            *write++ = *span++;
            if (span != end) {
                verdict = impl::declaredUnitOf<TSchema>(*span, AssetId{}, FragmentId{}, entry);
            }
            continue;
        }
        const Index first = entry;
        n2io::UnitKey* spanEnd = span + 1;
        for (; spanEnd != end; ++spanEnd) {
            verdict = impl::declaredUnitOf<TSchema>(*spanEnd, AssetId{}, FragmentId{}, entry);
            if (verdict != UnitInsertStatus::Inserted || entry.type != first.type || entry.version != first.version) {
                break;
            }
        }
        std::sort(span, spanEnd, byIdThenVersion);
        n2io::UnitKey* const spanWrite = write;
        for (const n2io::UnitKey* key = span; key != spanEnd; ++key) {
            if (write == spanWrite || (write - 1)->id != key->id) {
                *write++ = *key;
            }
        }
        span = spanEnd;
    }
    return static_cast<LengthType>(write - keys);
}

// Layout invariant maintained by construction: payload offsets are monotone
// in index-array order, coupled to the identity-tuple sort, so the sorted
// slot doubles as the physical position (between the neighbours' payloads)
// and no IndexTable::sort() post-step is needed. Requires the list in
// sortUnitKeys<TSchema>'s order: the preflight judges each key against its
// predecessor alone, and the splice and the merge walk the list in place
// - every key resolved three times (preflight, splice, merge; the first
// extent twice), beside a table bisection per key in the preflight and in
// the splice - so a list costs its length in resolutions and bisections
// plus the table's length in moved entries, and no refusal costs a growth.
template<class TSchema>
UnitInsertStatus insert(ResidentImage* image, const n2io::UnitKey* units, LengthType numUnits) {
    const impl::OperationScope scope{image};
    if (numUnits == 0u) {
        return UnitInsertStatus::Inserted;
    }
    const AssetId assetId = image->assetId();
    const FragmentId fragmentId = image->fragmentId();
    auto* indexTable = indexTableOf(image);
    const LengthType numOld = indexTable->indices.length();

    // Preflight, nothing written: every key is declared - the chain-continuing
    // verdicts first, UnknownType at once and PredatesDeclaration after the
    // whole list, so a layer that declares a type this one does not still
    // gets the whole list - then, in list order, the first key that offends
    // decides: one sorting before its predecessor is Unordered, one equal to
    // it or resident is Present; then the store can hold the slots and
    // payloads.
    bool predates = false;
    bool first = true;
    Index previous{};
    UnitInsertStatus offence = UnitInsertStatus::Inserted;
    bool overflows = false;
    SizeType payloadBytes = 0u;
    for (LengthType i = 0u; i < numUnits; ++i) {
        Index key{};
        const auto verdict = impl::declaredUnitOf<TSchema>(units[i], assetId, fragmentId, key);
        if (verdict == UnitInsertStatus::UnknownType) {
            return verdict;
        }
        if (verdict == UnitInsertStatus::PredatesDeclaration) {
            predates = true;
            continue;
        }
        if (offence == UnitInsertStatus::Inserted) {
            if (!first && key < previous) {
                offence = UnitInsertStatus::Unordered;
            } else if ((!first && key == previous) ||
                       indexTable->get(UnitKey{key.type, key.version, key.id}, assetId, fragmentId) != nullptr) {
                offence = UnitInsertStatus::Present;
            }
        }
        previous = key;
        first = false;
        if (key.size > std::numeric_limits<SizeType>::max() - payloadBytes) {
            overflows = true;
        } else {
            payloadBytes += key.size;
        }
    }
    if (predates) {
        return UnitInsertStatus::PredatesDeclaration;
    }
    if (offence != UnitInsertStatus::Inserted) {
        return offence;
    }
    if (overflows || numUnits > std::numeric_limits<LengthType>::max() - numOld ||
        numUnits > (std::numeric_limits<SizeType>::max() - payloadBytes) / sizeof(Index)) {
        return UnitInsertStatus::Unaddressable;
    }
    // The reservation is the last gate: a refused one leaves even the
    // store's capacity and the generation as they were, and a granted one
    // is the only relocation the path performs.
    const SizeType slotBytes = numUnits * sizeof(Index);
    if (slotBytes + payloadBytes > std::numeric_limits<SizeType>::max() - image->size() ||
        !image->reserve(image->size() + slotBytes + payloadBytes)) {
        return UnitInsertStatus::Unaddressable;
    }

    // Grow indices by `numUnits` through the schema-aware resize (its
    // IndexTable path re-points every existing Index::ptr); the new tail
    // slots are zero-init - a null sentinel the offset lookup sorts after
    // every live unit - until the merge fills them. The table is re-fetched
    // after every step that may relocate the store (the reservation
    // included).
    const LengthType grownLength = numOld + numUnits;
    const bool grown = image->resize(offsetOf(image, indexTableOf(image)->indices), &grownLength, 1u).applied;
    // A guard, not a gate: the growth re-checks domains the preflight judged
    // and reserves within the grant.
    assert(grown && "insert: the indices growth refused after a granted reservation");
    if (!grown) {
        return UnitInsertStatus::Unaddressable;
    }
    indexTable = indexTableOf(image);

    // Every extent in one byte move: key m's unit opens at its identity
    // neighbour's payload end among the live entries - before the first
    // live payload, or at the image end of an empty image, when none sorts
    // before it - equal openings stacking in key order.
    const AbsOffType firstPayload = numOld > 0u ? indexTable->indices[0].offset(image->get(0)) : image->size();
    impl::spliceUnits(image, numUnits, payloadBytes, [&](LengthType m) {
        Index key{};
        N2IO_UNUSED(impl::declaredUnitOf<TSchema>(units[m], assetId, fragmentId, key));
        const LengthType p = indexTableOf(image)->lowerBound(key, numOld);
        return impl::UnitExtent{p == 0u ? firstPayload : impl::unitOpeningAt(image, p), key.size};
    });
    indexTable = indexTableOf(image);

    // Merge from the back: slot d takes the greater of the last unplaced
    // live entry and the last unplaced key, so every entry is written once.
    // The live entries not yet placed still encode pre-splice offsets: one
    // that moves sits behind every unplaced key - its slot shifts by their
    // count, its payload by their bytes - and a key's unit opens at its
    // unplaced predecessor's payload end plus the bytes of the keys before
    // it (the first extent when none sorts before it).
    impl::UnitLayoutInitializer init{image};
    LengthType live = numOld;
    LengthType pending = numUnits;
    SizeType pendingBytes = payloadBytes;
    Index key{};
    N2IO_UNUSED(impl::declaredUnitOf<TSchema>(units[pending - 1u], assetId, fragmentId, key));
    for (LengthType d = grownLength; pending > 0u;) {
        --d;
        if (live > 0u && key < indexTable->indices[live - 1u]) {
            --live;
            indexTable->indices[d] = indexTable->indices[live];
            indexTable->indices[d].ptr.shiftBy(static_cast<RelOffType>(pendingBytes) -
                                               static_cast<RelOffType>(pending * sizeof(Index)));
            continue;
        }
        --pending;
        pendingBytes -= key.size;
        const AbsOffType opening = live == 0u ? firstPayload : impl::unitOpeningAt(image, live);
        const AbsOffType unitOffset = opening + pendingBytes;
        // The slot takes the whole key, whatever entry it held before; fresh
        // entries start Dirty so the next clean computes their hash,
        // SlotMapsOwned, and with their declaration's flags.
        Index& entry = indexTable->indices[d];
        entry = key;
        entry.ptr.set(image->get(unitOffset));
        entry.flags |= flags::Dirty | flags::SlotMapsOwned;
        N2IO_UNUSED(TSchema::forUnit(key.type, key.version, init, unitOffset));
        if (pending > 0u) {
            N2IO_UNUSED(impl::declaredUnitOf<TSchema>(units[pending - 1u], assetId, fragmentId, key));
        }
    }

    impl::nextGeneration(image);
    return UnitInsertStatus::Inserted;
}

template<class TSchema>
UnitInsertStatus insert(ResidentImage* image, UnitType type, UnitId id, VersionType fileVersion) {
    const n2io::UnitKey unit{type, fileVersion, id};
    return insert<TSchema>(image, &unit, 1u);
}

}  // namespace n2io
