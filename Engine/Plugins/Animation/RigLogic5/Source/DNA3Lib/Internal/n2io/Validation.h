// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// DELIBERATELY PARALLEL IMPLEMENTATION - do not deduplicate against
// Reflection.h / Layout.h / Schema.h helpers. Validation re-derives the
// layout arithmetic, dispatch glue, and manifest-extent math on purpose:
// a bug introduced in the central machinery must not also blind the
// validator to it. Divergence between this file and the central
// implementations is a signal, not a cleanup opportunity. One derivation is
// shared by ruling: what padding IS comes from reflect::PaddingOf, the
// derivation compact zeroes by; the padding gate's walk is its own.

#include "n2io/Filter.h"
#include "n2io/Hash.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/UnitRanges.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// Five gates, ordered cheap-to-expensive:
//   1. isValidHeader<TSchema>     - ImageHeader fields
//   2. isValidIndexTable          - manifest arithmetic, per-Index envelope
//                                   bounds, inter-Index disjointness
//   3. isValidUnitLayout<TSchema> - per-Unit Array/Pointer bounds and
//                                   intra-Unit disjointness, plus the
//                                   stored-value checks keyed access
//                                   relies on and the local group lengths
//   4. isValidPadding<TSchema>    - every byte of a unit or of the manifest
//                                   head no field occupies is zero and none
//                                   trails a unit's last slot
//   5. isValidHash                - manifestHash + per-Index hash, or the
//                                   per-Index hashes alone (HashPolicy)
//                                   (integrity only: forgery can recompute)
// (1)+(2) are MANIFEST memory-safety and run unconditionally at load. (3)
// to (5) walk payloads and would defeat lazy loading, so they are
// caller-controlled.
//
// READ PRECONDITION: typed reads dereference unit-interior relOffsets/
// lengths that only (3) bounds - run it before the first typed read on
// untrusted bytes. MUTATION PRECONDITION: the in-place mutators trust
// Unit-interior layout without re-bounding it, so an image built from
// UNTRUSTED bytes must pass (3) before mutation. Images built through the
// n2io API are valid by construction.

namespace n2io {
namespace validation {

// `isValidHeader` gates the buffer base against `alignof(ImageHeader)`;
// these pin the relative-offset invariants that keep every downstream
// interior cast aligned, so a re-layout fails the build instead of a
// release-mode SIGBUS.
static_assert(alignof(IndexTable) <= alignof(ImageHeader),
              "IndexTable alignment must not exceed ImageHeader's - the buffer base alignment "
              "isValidHeader gates must cover the IndexTable interior cast");
static_assert(alignof(Index) <= alignof(ImageHeader),
              "Index alignment must not exceed ImageHeader's - the buffer base alignment "
              "isValidHeader gates must cover the per-Index cast");
static_assert(sizeof(ImageHeader) % alignof(IndexTable) == 0,
              "sizeof(ImageHeader) must be a multiple of alignof(IndexTable) so that the "
              "IndexTable cast at offset sizeof(ImageHeader) is aligned");
static_assert(sizeof(Index) % alignof(Index) == 0,
              "sizeof(Index) must be a multiple of alignof(Index) so that successive entries "
              "at stride sizeof(Index) all share the same alignment");

// Only the GENERATION (high16 of `version`) must match: the format is
// forward- and backward-compatible within a generation via per-Unit
// FileVersion. `flags` high 16 bits are REQUIRED features (any bit outside
// TSchema::kKnownRequiredFeatures rejects); the low 16 are OPTIONAL and
// ignored. `databaseId` is validated by the aggregator, not here.
template<class TSchema>
bool isValidHeader(const char* buffer, std::size_t size) {
    if (size < sizeof(ImageHeader)) {
        return false;
    }
    // reinterpret_cast on misaligned memory is UB (SIGBUS on
    // strict-alignment platforms); alignof(ImageHeader) is the strictest the
    // load chain dereferences, so this one gate covers every downstream cast.
    if (reinterpret_cast<std::uintptr_t>(buffer) % alignof(ImageHeader) != 0u) {
        return false;
    }
    const auto* header = viewAs<ImageHeader>(buffer);
    if (header->endianness.status() != HeaderStatus::Valid) {
        return false;
    }
    const auto expected = TSchema::expectedHeader();
    if (header->signature != expected.signature) {
        return false;
    }
    if (high16(header->version) != high16(expected.version)) {
        return false;
    }
    constexpr FlagsType kRequiredFlagsMask = 0xFFFF0000u;
    if ((header->flags & kRequiredFlagsMask) & ~TSchema::kKnownRequiredFeatures) {
        return false;
    }
    for (std::size_t i = 0; i < sizeof(header->reserved); ++i) {
        if (header->reserved[i] != 0u) {
            return false;
        }
    }
    return true;
}

// An image's extent as a bound on the bytes this host addresses: one past
// TBound's range bounds as the whole of it. A Streaming backing's extent
// counts units that are not resident, so on a 32-bit host it passes
// std::size_t with every byte held addressable, and cut to its low bits it
// would bound the manifest by less than the manifest holds.
N2IO_IGNORE_USELESS_CAST_PUSH
template<typename TBound>
constexpr TBound addressableExtent(SizeType extent) {
    return static_cast<SizeType>(static_cast<TBound>(extent)) == extent ? static_cast<TBound>(extent)
                                                                        : std::numeric_limits<TBound>::max();
}
N2IO_IGNORE_USELESS_CAST_POP

// The `indices` extent alone: reads only the header and the IndexTable;
// `size` bounds where the entries may end, not what is read. The entries
// begin, aligned, at or behind those two. All the byte-order converter can
// ask of a table whose entries it has yet to swap.
inline bool hasValidIndexLength(const char* manifest, std::size_t size) {
    if (size < sizeof(ImageHeader) + sizeof(IndexTable)) {
        return false;
    }
    const auto* indexTable = viewAs<IndexTable>(manifest + sizeof(ImageHeader));
    const auto indicesRelOffset = indexTable->indices.relOffset;
    if (indicesRelOffset < 0) {
        return false;
    }
    const std::size_t indicesFieldPos = sizeof(ImageHeader) + offsetof(IndexTable, indices);
    if (static_cast<std::uint64_t>(indicesRelOffset) > size - indicesFieldPos) {
        return false;
    }
    const std::size_t indicesStart = indicesFieldPos + static_cast<std::size_t>(indicesRelOffset);
    // Inside the fixed prefix the entries would alias the header / table
    // fields they are validated by.
    if (indicesStart < sizeof(ImageHeader) + sizeof(IndexTable)) {
        return false;
    }
    // Each Index cast is aligned iff indicesStart is (the stride preserves
    // alignment).
    if (indicesStart % alignof(Index) != 0u) {
        return false;
    }
    return indexTable->indices.numElements <= (size - indicesStart) / sizeof(Index);
}

// The same of an image's store: one it refuses holds no manifest. A store
// never initialised - empty, or grown by resize alone, which zero-fills -
// is one, as is one resize cut through its entries, and a mutable one
// answers get() past its end with no null, so every whole-image operation
// asks this ahead of its first walk: compact, convert, remap, clean,
// evict, enumerate, the resident size, the padding scan, the saves, a
// merged save of each source and a swap. It judges the table and where
// its entries lie, not the units they name: a store resize cut through a unit
// is its caller's defect. Load, init and the byte-order swap gate the
// bytes they are handed, units included, and a Streaming backing holds
// none but those its init gated. Handles, status and the table walks do
// not ask it: theirs is an image initialised or loaded. An empty store is
// not asked for its bytes: an always-resident backing asserts on get(0)
// there.
inline bool hasValidIndexLength(const Image* image) {
    const SizeType size = image->size();
    return size != 0u && hasValidIndexLength(image->get(0), addressableExtent<std::size_t>(size));
}

// Two extents because streaming separates "bytes dereferenceable in
// memory" (`manifestSize`, bounds the manifest arithmetic) from "bytes the
// backing claims to hold" (`backingSize`, bounds the payload ranges); a
// resident load passes `size, size`. Required on every load path: a
// crafted blob can keep the manifest valid while advertising payload sizes
// past the backing, driving a multi-GB allocation - and inter-entry
// disjointness sits here rather than in UnitLayout because overlapping
// claims are the same DoS lever.
inline bool isValidIndexTable(const char* manifest, std::size_t manifestSize, std::uint64_t backingSize) {
    if (backingSize < manifestSize || !hasValidIndexLength(manifest, manifestSize)) {
        return false;
    }
    const auto& indices = viewAs<IndexTable>(manifest + sizeof(ImageHeader))->indices;
    const std::size_t indicesStart =
        sizeof(ImageHeader) + offsetof(IndexTable, indices) + static_cast<std::size_t>(indices.relOffset);
    const auto numIndices = indices.numElements;
    // Disjointness + offset-monotone gate as one linear sweep of the running
    // max unit-end: a legitimate save has payload offsets monotone in index
    // order, so scrambled blobs reject alongside actual overlap. The sweep
    // starts at the manifest end so the first unit cannot alias Index bytes.
    std::uint64_t prevUnitEnd = indicesStart;
    prevUnitEnd += static_cast<std::uint64_t>(numIndices) * sizeof(Index);
    for (LengthType i = 0; i < numIndices; ++i) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const std::size_t entryPos = indicesStart + static_cast<std::size_t>(i) * sizeof(Index);
        N2IO_IGNORE_USELESS_CAST_POP
        const auto* idx = viewAs<Index>(manifest + entryPos);
        const auto ptrRel = idx->ptr.relOffset;
        if (ptrRel <= 0) {
            return false;  // a stored entry always has a unit; null is the runtime Unfetched sentinel
        }
        const std::size_t ptrFieldPos = entryPos + offsetof(Index, ptr);
        if (static_cast<std::uint64_t>(ptrRel) > backingSize - static_cast<std::uint64_t>(ptrFieldPos)) {
            return false;
        }
        const std::uint64_t unitStart = static_cast<std::uint64_t>(ptrFieldPos) + static_cast<std::uint64_t>(ptrRel);
        if (static_cast<std::uint64_t>(idx->size) > backingSize - unitStart) {
            return false;
        }
        // Save invariant: unit start and size are multiples of
        // N2IO_DEFAULT_ALIGNMENT, which keeps the per-Unit `viewAs<TUnit>`
        // cast aligned.
        if (unitStart % N2IO_DEFAULT_ALIGNMENT != 0u) {
            return false;
        }
        if (static_cast<std::uint64_t>(idx->size) % N2IO_DEFAULT_ALIGNMENT != 0u) {
            return false;
        }
        // A payload always covers at least its aligned struct prefix, so a
        // zero-size entry is craft-only; downstream walks would otherwise
        // form get() addresses at end-of-image for an entry with no bytes.
        if (idx->size == 0u) {
            return false;
        }
        // Persistent-REQUIRED flag bits (16-23): none defined, so any set
        // bit is a feature this reader cannot honor. Optional bits (0-15)
        // pass whatever the entry's type declares, the declared bits
        // (kDeclaredFlagsMask) among them.
        // Runtime bits (24-31) pass: Verbatim blobs legitimately persist
        // Dirty, and validate() runs this gate on live manifests.
        if ((idx->flags & kPersistentRequiredMask) != 0u) {
            return false;
        }
        // PersistentId holds assetId / fragmentId in 24-bit fields; higher
        // bits would silently truncate when the cascade encodes the tags.
        if (static_cast<std::uint64_t>(idx->assetId) > PersistentId::kAssetIdMask) {
            return false;
        }
        if (static_cast<std::uint64_t>(idx->fragmentId) > PersistentId::kFragmentIdMask) {
            return false;
        }
        // Overlaps its predecessor or out of order - both reject.
        if (unitStart < prevUnitEnd) {
            return false;
        }
        prevUnitEnd = unitStart + static_cast<std::uint64_t>(idx->size);
        // Sort invariant `IndexTable::get`'s binary search relies on; strict
        // ordering catches out-of-order AND duplicate tuples. In this walk,
        // measured: a walk of its own costs a DNA load 54 to 299 instructions
        // more under gcc-11 and 144 to 800 under clang-14.
        if (i + 1u < numIndices && !(idx[0] < idx[1])) {
            return false;
        }
    }
    return true;
}

// The ImageMetadata of a stream of `streamSize` bytes, judged from its first
// `size` and reading none behind them. Refuses (`*metadata` untouched) a null
// argument, bytes past `streamSize` or short of the header and the IndexTable,
// a header or an `indices` extent their gates refuse, and, once the bytes hold
// the manifest whole, an IndexTable its gate refuses.
template<class TSchema>
bool detectImageMetadata(const char* bytes, std::size_t size, std::uint64_t streamSize, ImageMetadata* metadata) {
    static_assert(HasRequiredUnitsFirst<TSchema>::value,
                  "detectImageMetadata answers one leading span: the schema's Required unit types are its lowest");
    if (bytes == nullptr || metadata == nullptr || streamSize < size || size < sizeof(ImageHeader) + sizeof(IndexTable) ||
        !isValidHeader<TSchema>(bytes, size) || !hasValidIndexLength(bytes, addressableExtent<std::size_t>(streamSize))) {
        return false;
    }
    const auto& indices = viewAs<IndexTable>(bytes + sizeof(ImageHeader))->indices;
    const std::uint64_t indicesStart =
        sizeof(ImageHeader) + offsetof(IndexTable, indices) + static_cast<std::uint64_t>(indices.relOffset);
    ImageMetadata answer{indicesStart + static_cast<std::uint64_t>(indices.numElements) * sizeof(Index), 0u};
    if (answer.manifestSize <= size) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        if (!isValidIndexTable(bytes, static_cast<std::size_t>(answer.manifestSize), streamSize)) {
            return false;
        }
        answer.requiredUnitsSize = answer.manifestSize;
        // The IndexTable gate made the units ascend: the last Required entry's
        // unit ends furthest, whatever types TSchema does not declare lie among.
        for (LengthType i = 0; i < indices.numElements; ++i) {
            const std::size_t entryPos = static_cast<std::size_t>(indicesStart) + static_cast<std::size_t>(i) * sizeof(Index);
            const auto* idx = viewAs<Index>(bytes + entryPos);
            if (!isRequiredUnit<TSchema>(idx->type)) {
                continue;
            }
            answer.requiredUnitsSize = static_cast<std::uint64_t>(entryPos + offsetof(Index, ptr)) +
                                       static_cast<std::uint64_t>(idx->ptr.relOffset) + static_cast<std::uint64_t>(idx->size);
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }
    *metadata = answer;
    return true;
}

// Each Array/Pointer's data must EXACTLY match the DFS-preorder `cursor`
// (declared-order placement) and lie within [unitStart, unitEnd); the
// monotone cursor subsumes overlap detection. Subtraction-form arithmetic
// avoids overflow false-positives. A member's offset is its unit's plus its
// place in the unit's own bytes: no backing is asked to hold a unit at its
// offset from the image's first byte.
struct UnitLayoutValidator : reflect::Walker<UnitLayoutValidator> {
    const char* unitBytes;
    AbsOffType unitStart;
    AbsOffType unitEnd;  // exclusive
    AbsOffType cursor;
    bool ok{true};

    UnitLayoutValidator(const char* unitBytes_, AbsOffType unitStart_, AbsOffType unitEnd_, AbsOffType cursor_) :
        unitBytes(unitBytes_),
        unitStart(unitStart_),
        unitEnd(unitEnd_),
        cursor(cursor_) {
    }

    using reflect::Walker<UnitLayoutValidator>::operator();

    // Early-exit SlotMap drill plus the VALUE checks the layout gate owns,
    // run after the span checks so the element reads are known in-bounds.
    // Ordinals are attacker bytes and bound the ordinalToSlot page table the
    // edit engine grows to cover them on adopt.
    template<std::uint16_t OTV, class Owner>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, Owner& /*owner*/) {
        if (!ok) {
            return;
        }
        (*this)("ids", slotMap.ids, slotMap);
        if (!ok) {
            return;
        }
        (*this)("ordinalToSlot", slotMap.ordinalToSlot, slotMap);
        if (!ok) {
            return;
        }
        // An empty column has no data to validate (its offset may sit at the
        // image end).
        const PersistentId* ids = nullptr;
        if (slotMap.ids.numElements > 0u) {
            const auto idsAbs = unitStart + offsetOf(unitBytes, slotMap.ids) + static_cast<AbsOffType>(slotMap.ids.relOffset);
            ids = reinterpret_cast<const PersistentId*>(unitBytes + (idsAbs - unitStart));
            for (LengthType i = 0; i < slotMap.ids.numElements; ++i) {
                if (ids[i].objectType() == ObjectType{OTV} && ids[i].ordinal() > kMaxOrdinal) {
                    ok = false;
                    return;
                }
            }
        }
        // The directory is the inverse of the id column and the gate owns
        // both its bounds and its ownership: the page table is bounded by
        // the ordinal ceiling, a page stores at most kSlotMapPageSpan
        // entries (write-direction bound - the write side authors any
        // prefix), and every non-tombstone cell at page p, index i names a
        // slot below the ids length whose id carries ordinal (p << bits) + i
        // under the table's ObjectType. Keyed access consumes cells as raw
        // column indices, so a cell past the length is an out-of-bounds
        // access through the typed API; a stray or a duplicate cell cannot
        // pass. The clause judges cells, not ids: a live id whose cell is a
        // tombstone or absent is a semantic finding.
        if (slotMap.ordinalToSlot.numElements > (kMaxOrdinal >> kSlotMapPageBits) + 1u) {
            ok = false;
            return;
        }
        if (slotMap.ordinalToSlot.numElements > 0u) {
            const auto outerAbs =
                unitStart + offsetOf(unitBytes, slotMap.ordinalToSlot) + static_cast<AbsOffType>(slotMap.ordinalToSlot.relOffset);
            const auto* pages = reinterpret_cast<const Array<LengthType>*>(unitBytes + (outerAbs - unitStart));
            for (LengthType p = 0; p < slotMap.ordinalToSlot.numElements; ++p) {
                if (pages[p].numElements == 0u) {
                    continue;
                }
                if (pages[p].numElements > kSlotMapPageSpan) {
                    ok = false;
                    return;
                }
                const auto pageAbs = unitStart + offsetOf(unitBytes, pages[p]) + static_cast<AbsOffType>(pages[p].relOffset);
                const auto* slots = reinterpret_cast<const LengthType*>(unitBytes + (pageAbs - unitStart));
                for (LengthType i = 0; i < pages[p].numElements; ++i) {
                    if (slots[i] == kInvalidSlot) {
                        continue;
                    }
                    if (slots[i] >= slotMap.ids.numElements) {
                        ok = false;
                        return;
                    }
                    const auto ordinal = static_cast<std::uint32_t>((static_cast<std::uint32_t>(p) << kSlotMapPageBits) + i);
                    if (ids[slots[i]].objectType() != ObjectType{OTV} || ids[slots[i]].ordinal() != ordinal) {
                        ok = false;
                        return;
                    }
                }
            }
        }
    }

    // Forced inline where the walk does not enter the elements, measured:
    // nothing lies below such an Array, the visit is its span checks, and
    // gcc leaves it out of line, a call per Array, once a translation
    // unit's inline growth is spent. Forced on an entered Array, clang's
    // gate is slower; no compiler leaves the Pointer visit out of line.
    template<typename U, class Owner, typename std::enable_if<!reflect::IsEntered<U>::value, int>::type = 0>
    N2IO_FORCE_INLINE void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        visitArray(array, owner);
    }

    template<typename U, class Owner, typename std::enable_if<reflect::IsEntered<U>::value, int>::type = 0>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        visitArray(array, owner);
    }

    template<typename U, class Owner>
    N2IO_FORCE_INLINE void visitArray(Array<U>& array, Owner& owner) {
        if (!ok) {
            return;
        }
        // An EMPTY Array still carries a sentinel relOffset to its cursor
        // (the writers sentinel-init new interiors), so zero is never valid:
        // the cursor check below would refuse it anyway.
        if (array.relOffset <= 0) {
            ok = false;
            return;
        }
        const auto arrayAbs = unitStart + offsetOf(unitBytes, array);
        const auto relU = static_cast<AbsOffType>(array.relOffset);
        if (relU > unitEnd - arrayAbs) {
            ok = false;
            return;
        }
        const auto targetAbs = arrayAbs + relU;
        if (targetAbs < unitStart) {
            ok = false;
            return;
        }
        const auto bytesAvail = unitEnd - targetAbs;
        if (array.numElements > bytesAvail / sizeOf<U>()) {
            ok = false;
            return;
        }
        if (targetAbs != cursor) {
            ok = false;
            return;
        }
        const auto dataBytes = static_cast<SizeType>(array.numElements) * sizeOf<U>();
        cursor += aligned<SizeType>(dataBytes, N2IO_DEFAULT_ALIGNMENT);
        reflect::descendArray(*this, array, owner);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (!ok) {
            return;
        }
        if (pointer.isNull()) {
            return;  // null Pointer occupies no slot; cursor doesn't advance
        }
        if (pointer.relOffset < 0) {
            ok = false;
            return;
        }
        const auto pointerAbs = unitStart + offsetOf(unitBytes, pointer);
        const auto relU = static_cast<AbsOffType>(pointer.relOffset);
        if (relU > unitEnd - pointerAbs) {
            ok = false;
            return;
        }
        const auto targetAbs = pointerAbs + relU;
        if (targetAbs < unitStart) {
            ok = false;
            return;
        }
        if (sizeOf<U>() > unitEnd - targetAbs) {
            ok = false;
            return;
        }
        if (targetAbs != cursor) {
            ok = false;
            return;
        }
        cursor += aligned<SizeType>(sizeOf<U>(), N2IO_DEFAULT_ALIGNMENT);
        reflect::descendPointer(*this, pointer, owner);
    }
};

// Local structural groups, checked per owner INSTANCE from the Column
// declarations alone (the Column type of each descriptor, never the
// engine's derived tables): every key-parallel column of a keyed owner is
// as long as its key (a disposed nested column included); every ParallelTo
// member is as long as its Anchor or EMPTY (an absent optional column); a
// Matrix holds rows x columns cells or is EMPTY - rows x (length / rows)
// while its columns anchor is absent; beside a key the ParallelTo and
// Matrix rules hold per entry over the inner lists; Pool, Anchor and scalar
// columns bind nothing. A persisted image must not carry a diverged group -
// Propagation::Off may only TRANSIT inconsistent states in memory. Nested
// records are checked at every instance the walk reaches (array elements,
// pointer targets), after the layout gate proved their bytes readable.

template<class TOwner, class TList>
struct GroupKeyIn;

template<class TOwner>
struct GroupKeyIn<TOwner, TypeList<>> {
    static const bool kFound = false;

    static LengthType length(const TOwner&) {
        return 0;
    }
};

template<class TField, bool Declared = n2io::impl::DeclaresColumn<TField>::value>
struct GroupFieldIsKey : std::false_type {};

template<class TField>
struct GroupFieldIsKey<TField, true> : n2io::impl::IsKeyColumn<typename TField::Column> {};

template<class TOwner, class THead, class... TTail>
struct GroupKeyIn<TOwner, TypeList<THead, TTail...>> {
    typedef GroupKeyIn<TOwner, TypeList<TTail...>> Rest;
    static const bool kFound = GroupFieldIsKey<THead>::value || Rest::kFound;

    static LengthType length(const TOwner& owner) {
        return length(owner, std::integral_constant<bool, GroupFieldIsKey<THead>::value>{});
    }

    static LengthType length(const TOwner& owner, std::true_type) {
        return THead::of(owner).ids.length();
    }

    static LengthType length(const TOwner& owner, std::false_type) {
        return Rest::length(owner);
    }
};

template<class TValue>
struct GroupLengthOf {
    static const bool kArray = false;

    static LengthType length(const TValue&) {
        return 0;
    }
};

template<class U>
struct GroupLengthOf<Array<U>> {
    static const bool kArray = true;

    static LengthType length(const Array<U>& array) {
        return array.length();
    }
};

// One column's rule against its owner instance; unmatched types (the key,
// scalars, Pool) bind nothing.
template<class TOwner, class TKey, class TColumn>
struct GroupRule {
    static bool agrees(const TOwner&) {
        return true;
    }
};

// The keyed outer rule: an Array column follows the key.
template<class TOwner, class TKey, class TF, bool KeyParallelArray>
struct KeyParallelRule {
    static bool agrees(const TOwner&) {
        return true;
    }
};

template<class TOwner, class TKey, class TF>
struct KeyParallelRule<TOwner, TKey, TF, true> {
    static bool agrees(const TOwner& owner) {
        return TF::of(owner).length() == TKey::length(owner);
    }
};

template<class TOwner, class TKey, class TF>
struct GroupRule<TOwner, TKey, DataColumn<TF>>
    : KeyParallelRule<TOwner,
                      TKey,
                      TF,
                      GroupLengthOf<typename std::remove_cv<typename TF::Value>::type>::kArray && TKey::kFound> {};

template<class TOwner, class TKey, class TF>
struct GroupRule<TOwner, TKey, DataColumn<TF, Anchor>>
    : KeyParallelRule<TOwner,
                      TKey,
                      TF,
                      GroupLengthOf<typename std::remove_cv<typename TF::Value>::type>::kArray && TKey::kFound> {};

inline bool parallelLengthAgrees(LengthType length, LengthType anchorLength) {
    return length == 0u || length == anchorLength;
}

inline bool matrixLengthAgrees(LengthType length, LengthType rows, LengthType columns) {
    if (length == 0u) {
        return true;
    }
    // A product leaving the length domain is a shape no stored list holds;
    // an empty columns anchor leaves rows x 0 = 0 cells.
    return columns != 0u && rows <= ~LengthType{0} / columns && length == rows * columns;
}

// The inner list at `entry` of a keyed owner's nested column, or an empty
// length past the outer length (the key rule reports that divergence).
template<class U>
inline LengthType innerLengthAt(const Array<Array<U>>& column, LengthType entry) {
    return entry < column.length() ? column.data()[entry].length() : 0u;
}

template<class TOwner, class TKey, class TF, class TA, bool Keyed = TKey::kFound>
struct ParallelToRule {
    static bool agrees(const TOwner& owner) {
        return parallelLengthAgrees(TF::of(owner).length(), TA::of(owner).length());
    }
};

template<class TOwner, class TKey, class TF, class TA>
struct ParallelToRule<TOwner, TKey, TF, TA, true> {
    static bool agrees(const TOwner& owner) {
        if (TF::of(owner).length() != TKey::length(owner)) {
            return false;
        }
        const auto& lists = TF::of(owner);
        for (LengthType e = 0; e < lists.length(); ++e) {
            if (!parallelLengthAgrees(lists.data()[e].length(), innerLengthAt(TA::of(owner), e))) {
                return false;
            }
        }
        return true;
    }
};

template<class TOwner, class TKey, class TF, class TA, class... TR>
struct GroupRule<TOwner, TKey, DataColumn<TF, ParallelTo<TA, TR...>>> : ParallelToRule<TOwner, TKey, TF, TA> {};

template<class TOwner, class TKey, class TF, class TR, class TC, bool Keyed = TKey::kFound>
struct MatrixRule {
    static bool agrees(const TOwner& owner) {
        return matrixLengthAgrees(TF::of(owner).length(), TR::of(owner).length(), TC::of(owner).length());
    }
};

template<class TOwner, class TKey, class TF, class TR, class TC>
struct MatrixRule<TOwner, TKey, TF, TR, TC, true> {
    static bool agrees(const TOwner& owner) {
        if (TF::of(owner).length() != TKey::length(owner)) {
            return false;
        }
        const auto& cells = TF::of(owner);
        for (LengthType e = 0; e < cells.length(); ++e) {
            if (!matrixLengthAgrees(cells.data()[e].length(), innerLengthAt(TR::of(owner), e), innerLengthAt(TC::of(owner), e))) {
                return false;
            }
        }
        return true;
    }
};

template<class TOwner, class TKey, class TF, class TR, class TC, class... TQ>
struct GroupRule<TOwner, TKey, DataColumn<TF, Matrix<TR, TC, TQ...>>> : MatrixRule<TOwner, TKey, TF, TR, TC> {};

template<class TOwner, class TKey, class TF, class... TD>
struct GroupRule<TOwner, TKey, RefColumn<TF, TD...>> : GroupRule<TOwner, TKey, DataColumn<TF, TD...>> {};

template<class TOwner, class TKey, class TField, bool Declared = n2io::impl::DeclaresColumn<TField>::value>
struct GroupFieldRule {
    static bool agrees(const TOwner&) {
        return true;
    }
};

template<class TOwner, class TKey, class TField>
struct GroupFieldRule<TOwner, TKey, TField, true> : GroupRule<TOwner, TKey, typename TField::Column> {};

template<class TOwner, class TList>
struct GroupRules;

template<class TOwner, class... TFields>
struct GroupRules<TOwner, TypeList<TFields...>> {
    typedef GroupKeyIn<TOwner, TypeList<TFields...>> Key;

    static bool agree(const TOwner& owner) {
        N2IO_UNUSED(owner);
        bool ok = true;
        using expander = int[];
        (void)expander{0, (ok = ok && GroupFieldRule<TOwner, Key, TFields>::agrees(owner), 0)...};
        return ok;
    }
};

template<class TOwner, bool Described = reflect::HasFields<TOwner>::value>
struct LocalGroupsOf {
    static bool agree(const TOwner&) {
        return true;
    }
};

template<class TOwner>
struct LocalGroupsOf<TOwner, true> : GroupRules<TOwner, typename Reflect<TOwner>::Fields::List> {};

// Reaches every record instance below the unit: direct members, native-array
// elements, array elements and pointer targets at any depth, each validated by
// its own type's rules before its fields.
struct LocalGroupValidator : reflect::Walker<LocalGroupValidator> {
    bool ok{true};

    LocalGroupValidator() = default;

    using reflect::Walker<LocalGroupValidator>::operator();

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        if (!ok) {
            return;
        }
        reflect::descendArray(*this, array, owner);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (!ok) {
            return;
        }
        reflect::descendPointer(*this, pointer, owner);
    }

    template<typename TField, class Owner>
    void enter(const char* /*name*/, TField& field, Owner& /*owner*/, reflect::Descent /*descent*/, std::size_t /*subscript*/) {
        validate(field, std::integral_constant<bool, reflect::IsReflectable<TField>::value>{});
    }

    template<class TRecord>
    void instance(TRecord& record) {
        validate(record, std::true_type{});
        if (ok) {
            reflect::applyFields(record, *this);
        }
    }

private:
    template<class TRecord>
    void validate(TRecord& record, std::true_type /*a described record*/) {
        if (ok && !LocalGroupsOf<TRecord>::agree(record)) {
            ok = false;
        }
    }

    template<typename TField>
    void validate(TField& /*container*/, std::false_type) {
    }
};

template<class TUnit>
inline bool hasConsistentLocalGroups(const char* unitBytes) {
    auto* unit = reinterpret_cast<TUnit*>(const_cast<char*>(unitBytes));
    LocalGroupValidator validator;
    validator.instance(*unit);
    return validator.ok;
}

// Declared singletons exist only at unit id 0.
template<class TUnit>
inline bool hasValidSingletonId(std::true_type, UnitId unitId) {
    return unitId == 0u;
}

template<class TUnit>
inline bool hasValidSingletonId(std::false_type, UnitId) {
    return true;
}

// Unknown unit types leave `ok` at true, mirroring the schema's
// unknown-unit preservation at load.
template<class TSchema>
struct UnitLayoutDispatch {
    // The unit's first byte, at `unitOffset`.
    const char* unitBytes;
    AbsOffType unitOffset;
    AbsOffType unitEnd;
    UnitId unitId;
    bool ok{true};

    UnitLayoutDispatch(const char* unitBytes_, AbsOffType unitOffset_, AbsOffType unitEnd_, UnitId unitId_) :
        unitBytes(unitBytes_),
        unitOffset(unitOffset_),
        unitEnd(unitEnd_),
        unitId(unitId_) {
    }

    template<class TUnit>
    void operator()() {
        // idx.size must cover the whole struct before the walk reads any
        // member out of it; a crafted undersized unit would place members
        // past unitEnd (past the backing for the last unit). Once this holds
        // every field address is < unitEnd, so the `unitEnd - fieldAbs`
        // bounds cannot wrap.
        if (unitEnd - unitOffset < static_cast<AbsOffType>(sizeOf<TUnit>())) {
            ok = false;
            return;
        }
        // The const_cast is sound because the overloads only read.
        auto* unit = reinterpret_cast<TUnit*>(const_cast<char*>(unitBytes));
        const auto unitDataStart =
            unitOffset + static_cast<AbsOffType>(aligned<SizeType>(sizeOf<TUnit>(), N2IO_DEFAULT_ALIGNMENT));
        UnitLayoutValidator validator{unitBytes, unitOffset, unitEnd, unitDataStart};
        n2io::reflect::applyFields(*unit, validator);
        ok = validator.ok;
        // The value gates run after the layout gate so their reads are known
        // in-bounds.
        if (ok) {
            ok = hasConsistentLocalGroups<TUnit>(unitBytes);
        }
        if (ok) {
            ok = hasValidSingletonId<TUnit>(std::integral_constant<bool, n2io::impl::HasSingletonUnit<TUnit>::value>{}, unitId);
        }
    }
};

// Which Index entries a payload gate validates: every entry, or one
// partition's - an aggregate backing holds sibling partitions whose bytes
// are not the validating fragment's to pass or fail - and of those the
// units a non-null `filter` names (the selector load, fetch and evict
// take). An admitted entry is judged as it stands: a streaming backing's
// cold slot refuses the gate, so a caller gating what it fetched names
// those units.
struct EntryScope {
    bool whole;
    AssetId assetId;
    FragmentId fragmentId;
    const ImageFilter* filter;

    // `unit`, an entry's query, formed under the declarations of the gate's
    // schema: every gate asks one scope the same query of one entry.
    bool admits(const UnitQuery& unit) const {
        if (!whole && (unit.assetId != assetId || unit.fragmentId != fragmentId)) {
            return false;
        }
        if (filter == nullptr) {
            return true;
        }
        const bool needed = filter->isUnitNeeded(unit, nullptr);
        assert((!needed || n2io::impl::holdsKey(filter->keyRange(), UnitKey{unit.type, unit.version, unit.id})) &&
               "EntryScope: a filter needs a unit outside its keyRange()");
        return needed;
    }
};

// The entries [first, end) of `table` a gate walks, asking `scope` of each;
// none where end <= first.
struct EntrySpan {
    const IndexTable* table;
    LengthType first;
    LengthType end;
};

// The first position of `indexTable` whose entry `before` is false for:
// `before` holds over a prefix of the table in the order isValidIndexTable
// checks. Reads no entry outside the table's length.
template<class TBefore>
inline LengthType lowerBoundOf(const IndexTable& indexTable, TBefore before) {
    LengthType lo = 0u;
    LengthType hi = indexTable.indices.length();
    while (lo < hi) {
        const LengthType mid = lo + (hi - lo) / 2u;
        if (before(indexTable.indices[mid])) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo;
}

// The entries between the ends of `range` placed in the partition of
// `scope`, in index order: every entry of the partition whose key `range`
// holds, and of a range spanning several (type, version) pairs the other
// partitions' entries between, which `scope` refuses. The span is bisected
// over the sort order isValidIndexTable checks,
// and every gate walking it presumes that gate passed: on a table sorted
// in that order, strictly or not, a version twin or a repeated key lies
// inside the span and a range holding no entry is an empty span, so the walk
// judges what a walk of the whole table judges, and a reversed range ends
// at or before its first entry. On a table out of that order the span may
// miss an entry the scope admits. Out of line, measured: inlined into a
// gate it costs the gate's walk registers under gcc-11.
N2IO_NO_INLINE EntrySpan spanOfKeyRange(const IndexTable& indexTable, EntryScope scope, UnitKeyRange range) {
    Index first{};
    first.type = range.first.type;
    first.version = range.first.version;
    first.assetId = scope.assetId;
    first.fragmentId = scope.fragmentId;
    first.id = range.first.id;
    Index last{};
    last.type = range.last.type;
    last.version = range.last.version;
    last.assetId = scope.assetId;
    last.fragmentId = scope.fragmentId;
    last.id = range.last.id;
    const LengthType from = lowerBoundOf(indexTable, [&first](const Index& idx) { return idx < first; });
    const LengthType end = lowerBoundOf(indexTable, [&last](const Index& idx) { return !(last < idx); });
    return EntrySpan{&indexTable, from, end};
}

// The whole table, or under a partition's scope with a filter whose
// keyRange() bounds a key the span of that range. A range holding every key
// is not bisected: measured, its two bisections cost a gate over a suite
// rig's table about 250 instructions a call under gcc-11.
inline EntrySpan spanOf(const IndexTable& indexTable, EntryScope scope) {
    const EntrySpan whole{&indexTable, 0u, indexTable.indices.length()};
    if (scope.whole || scope.filter == nullptr) {
        return whole;
    }
    const UnitKeyRange range = scope.filter->keyRange();
    const UnitKeyRange every = everyUnitKey();
    if (!(every.first < range.first) && !(range.last < every.last)) {
        return whole;
    }
    return spanOfKeyRange(indexTable, scope, range);
}

// Every entry of `span` Ready as it stands: at once on a backing that is not
// Reloadable; on one, each answering by slot, under the image's lock.
// `image` is a backing.
inline bool holdsReadyEntries(const Image* image, EntrySpan span) {
    const auto* backing = static_cast<const ResidentImage*>(image);
    if ((backing->traitsCached() & traits::Reloadable) == 0u) {
        return true;
    }
    for (LengthType i = span.first; i < span.end; ++i) {
        if (backing->status(i) != UnitStatus::Ready) {
            return false;
        }
    }
    return true;
}

inline EntryScope wholeImage(const ImageFilter* filter) {
    return EntryScope{true, AssetId{0}, FragmentId{0}, filter};
}

inline EntryScope wholeImage() {
    return wholeImage(nullptr);
}

inline EntryScope partitionOf(AssetId assetId, FragmentId fragmentId, const ImageFilter* filter) {
    return EntryScope{false, assetId, fragmentId, filter};
}

inline EntryScope partitionOf(AssetId assetId, FragmentId fragmentId) {
    return partitionOf(assetId, fragmentId, nullptr);
}

// A non-Ready unit the scope admits returns false.
//
// PRECONDITION: isValidIndexTable has passed. This gate is NOT
// standalone-safe - it trusts the IndexTable envelope and derives
// unitOffset/unitEnd from it without re-checking, so an ungated buffer can
// read out of bounds. Every image construction/load/init path gates on
// isValidHeader + isValidIndexTable before an image becomes usable, so the
// envelope is always validated by the time this runs. (Contrast
// isValidHash, which presumes no other gate.)
template<class TSchema>
bool isValidUnitLayout(const Image* image, EntryScope scope) {
    const auto* indexTable = viewAs<IndexTable>(image->get(sizeof(ImageHeader)));
    if (indexTable == nullptr) {
        return true;  // uninitialized image: vacuously valid
    }
    const EntrySpan span = spanOf(*indexTable, scope);
    const auto* const backing = static_cast<const ImageImpl*>(image);
    n2io::impl::IndexQuery query{indexTable};
    for (LengthType i = span.first; i < span.end; ++i) {
        const auto& idx = indexTable->indices[i];
        if (!scope.admits(query.of<TSchema>(idx))) {
            continue;
        }
        const CapturedUnit captured = backing->captureUnit(i);
        const char* const unitBytes = captured.bytes;
        if (captured.status != UnitStatus::Ready || unitBytes == nullptr) {
            return false;
        }
        const AbsOffType unitOffset = captured.offset;
        const auto unitEnd = unitOffset + static_cast<AbsOffType>(idx.size);
        // Unknown (type, version) is skipped, interior unchecked. Permissive
        // is load-bearing: unknown units round-trip verbatim by design
        // (extension units under a base-schema reader, newer versions under
        // an older one). The cost: no interior bounds check on a forged
        // version of an otherwise-known type.
        UnitLayoutDispatch<TSchema> dispatch{unitBytes, unitOffset, unitEnd, idx.id};
        TSchema::forUnit(idx.type, idx.version, dispatch);
        if (!dispatch.ok) {
            return false;
        }
    }
    return true;
}

template<class TSchema>
bool isValidUnitLayout(const Image* image) {
    return isValidUnitLayout<TSchema>(image, wholeImage());
}

// The padding gate's own walk over the bytes of a unit no field occupies:
// the padding of every described instance below it, and the alignment tail
// behind the root and behind every slot, are zero, and the unit ends where
// its last slot does. A unit written under a longer
// declaration leaves its surplus there - a trailing column's header in the
// root's tail, a longer record's bytes in its slot's, the cells behind the
// last slot. A member holding neither padding nor offsets at any depth is
// not descended.
//
// The walk judges a slot's place before it reads a byte of it, by rules of
// its own, so it may run where no layout gate has: each slot starts where
// the one before it ends - the root at the unit's start - and ends inside
// the unit. A misplaced slot, a gap between slots and an overlap are
// refused, which no unit the layout gate passes holds. The start is judged
// by equality, not bounded: a slot at its cursor is a structural invariant,
// the one the layout gate establishes.
struct PaddingValidator : reflect::Unframed {
    // The unit's bytes, as its Index entry records them; or the manifest's
    // header and IndexTable, whose slot `manifest` checks.
    const char* start;
    std::uint64_t size;
    // Where the slots visited end, from `start`.
    std::uint64_t end{0u};
    bool ok{true};

    PaddingValidator(const char* start_, std::uint64_t size_) :
        start(start_),
        size(size_) {
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        if (!ok) {
            return;
        }
        const std::uint64_t at = positionOf(&array, array.relOffset);
        std::uint64_t padded = 0u;
        if (!holds<U>(at, array.numElements, &padded)) {
            ok = false;
            return;
        }
        slot(at, array.numElements * sizeof(U), padded);
        if (ok) {
            descend(array, owner, std::integral_constant<bool, HoldsUnfielded<U>::value>{});
        }
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (!ok || pointer.isNull()) {
            return;
        }
        const std::uint64_t at = positionOf(&pointer, pointer.relOffset);
        std::uint64_t padded = 0u;
        if (!holds<U>(at, 1u, &padded)) {
            ok = false;
            return;
        }
        slot(at, sizeof(U), padded);
        if (ok) {
            descend(pointer, owner, std::integral_constant<bool, HoldsUnfielded<U>::value>{});
        }
    }

    template<std::uint16_t OTV, class Owner>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, Owner& /*owner*/) {
        (*this)(nullptr, slotMap.ids, slotMap);
        (*this)(nullptr, slotMap.ordinalToSlot, slotMap);
    }

    template<
        typename T,
        class Owner,
        typename std::enable_if<!reflect::IsSlotMap<T>::value && !reflect::IsArray<T>::value && !reflect::IsPointer<T>::value,
                                int>::type = 0>
    void operator()(const char* /*name*/, T& field, Owner& owner) {
        direct(field, owner, std::integral_constant<bool, HoldsUnfielded<T>::value>{});
    }

    template<typename T, class Owner>
    void enter(const char* /*name*/, T& field, Owner& /*owner*/, reflect::Descent /*descent*/, std::size_t /*subscript*/) {
        validate(field);
    }

    template<class T>
    void instance(T& described) {
        validate(described);
        if (ok) {
            reflect::applyFields(described, *this);
        }
    }

    template<class TUnit>
    void unit(TUnit& root) {
        // A size off the alignment would leave a last slot's tail past the
        // unit: the slots' fit is judged on their cells alone.
        if (size % N2IO_DEFAULT_ALIGNMENT != 0u) {
            ok = false;
            return;
        }
        std::uint64_t padded = 0u;
        if (!holds<TUnit>(0u, 1u, &padded)) {
            ok = false;
            return;
        }
        slot(0u, sizeof(TUnit), padded);
        if (ok) {
            instance(root);
        }
        ok = ok && end == size;
    }

    // Over the manifest's header and IndexTable: their slot's tail is the
    // head's padding, and the entries lie at its end - checked before a byte
    // is read: in front of it, the tail would be theirs and the image may end
    // at them.
    void manifest(const IndexTable& table) {
        const std::uint64_t padded = (size + N2IO_DEFAULT_ALIGNMENT - 1u) / N2IO_DEFAULT_ALIGNMENT * N2IO_DEFAULT_ALIGNMENT;
        if (positionOf(&table.indices, table.indices.relOffset) != padded) {
            ok = false;
            return;
        }
        slot(0u, size, padded);
    }

private:
    template<typename T>
    struct HoldsUnfielded : std::integral_constant<bool, reflect::HasPadding<T>::value || reflect::HasOwnedOffsets<T>::value> {};

    struct Ranges {
        const char* bytes;
        bool zero;

        // Read as words.
        void operator()(PaddingRange padding) {
            const char* at = bytes + padding.offset;
            std::size_t left = padding.size;
            std::uint64_t seen = 0u;
            while (left >= sizeof(std::uint64_t)) {
                seen |= read<std::uint64_t>(&at, &left);
            }
            if (left >= sizeof(std::uint32_t)) {
                seen |= read<std::uint32_t>(&at, &left);
            }
            if (left >= sizeof(std::uint16_t)) {
                seen |= read<std::uint16_t>(&at, &left);
            }
            if (left >= sizeof(std::uint8_t)) {
                seen |= read<std::uint8_t>(&at, &left);
            }
            zero = zero && seen == 0u;
        }

        template<typename TWord>
        static std::uint64_t read(const char** at, std::size_t* left) {
            TWord value;
            std::memcpy(&value, *at, sizeof(value));
            *at += sizeof(value);
            *left -= sizeof(value);
            return value;
        }
    };

    // Where `relOffset` from `header`, a header inside the unit, lands, from
    // `start`. A target in front of the unit wraps past every position
    // inside it: the sum is the two offsets' modulo 2^64.
    std::uint64_t positionOf(const void* header, RelOffType relOffset) const {
        return static_cast<std::uint64_t>(static_cast<const char*>(header) - start) + static_cast<std::uint64_t>(relOffset);
    }

    // Whether a slot of `numElements` elements of U at `at` is where the walk
    // stands and its cells fit the unit, `*padded` its bytes with the
    // alignment tail. The length is bounded in division form, so a wrapped
    // product never passes. Forced inline, measured: unforced, the gate runs
    // 5,034,035 instructions over the N2IOPadding tests under gcc-11 at -O3,
    // against 4,382,191.
    template<typename U>
    N2IO_FORCE_INLINE bool holds(std::uint64_t at, LengthType numElements, std::uint64_t* padded) const {
        if (at != end) {
            return false;
        }
        if (numElements > (size - at) / sizeof(U)) {
            return false;
        }
        *padded = (numElements * sizeof(U) + N2IO_DEFAULT_ALIGNMENT - 1u) / N2IO_DEFAULT_ALIGNMENT * N2IO_DEFAULT_ALIGNMENT;
        return true;
    }

    // A slot holds `held` bytes of fields from `at` and its tail to `padded`,
    // whose fit `holds` judged.
    void slot(std::uint64_t at, std::uint64_t held, std::uint64_t padded) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        Ranges tail{start + static_cast<std::size_t>(at), true};
        tail(PaddingRange{static_cast<std::size_t>(held), static_cast<std::size_t>(padded - held)});
        N2IO_IGNORE_USELESS_CAST_POP
        ok = ok && tail.zero;
        end = at + padded;
    }

    template<typename T>
    void validate(T& described) {
        Ranges ranges{reinterpret_cast<const char*>(&described), true};
        reflect::PaddingOf<T>::each(ranges);
        ok = ok && ranges.zero;
    }

    template<typename TContainer, class Owner>
    void descend(TContainer& /*container*/, Owner& /*owner*/, std::false_type) {
    }

    template<typename U, class Owner>
    void descend(Array<U>& array, Owner& owner, std::true_type) {
        reflect::descendArray(*this, array, owner);
    }

    template<typename U, class Owner>
    void descend(Pointer<U>& pointer, Owner& owner, std::true_type) {
        reflect::descendPointer(*this, pointer, owner);
    }

    template<typename T, class Owner>
    void direct(T& /*field*/, Owner& /*owner*/, std::false_type) {
    }

    template<typename T, class Owner>
    void direct(T& record, Owner& /*owner*/, std::true_type) {
        validate(record);
        if (ok) {
            reflect::applyFields(record, *this);
        }
    }

    template<typename T, std::size_t N, class Owner>
    void direct(T (&rows)[N], Owner& owner, std::true_type) {
        for (auto& row : rows) {
            (*this)(nullptr, row, owner);
        }
    }
};

struct PaddingDispatch {
    const char* unitBytes;
    SizeType unitSize;
    bool ok;

    template<class TUnit>
    void operator()() {
        PaddingValidator validator{unitBytes, unitSize};
        validator.unit(*reinterpret_cast<TUnit*>(const_cast<char*>(unitBytes)));
        ok = validator.ok;
    }
};

// Every admitted unit is its fields, zeros and nothing else, and so is the
// manifest head, whatever the scope: the stored form compact leaves. A live
// image may hold other bytes in a unit until its next compact - a by-value
// write copies the caller's padding, a cleared Pointer no dispatcher claimed
// leaves its target behind the last slot - and a load carries the stream's
// manifest head, so a refusal there says nothing against its content.
//
// PRECONDITION: isValidIndexTable has passed - each entry's offset and size
// are taken as recorded.
template<class TSchema>
bool isValidPadding(const Image* image, EntryScope scope) {
    const auto* indexTable = viewAs<IndexTable>(image->get(sizeof(ImageHeader)));
    if (indexTable == nullptr) {
        return true;
    }
    PaddingValidator head{reinterpret_cast<const char*>(indexTable) - sizeof(ImageHeader),
                          sizeof(ImageHeader) + sizeof(IndexTable)};
    head.manifest(*indexTable);
    if (!head.ok) {
        return false;
    }
    const EntrySpan span = spanOf(*indexTable, scope);
    const auto* const backing = static_cast<const ImageImpl*>(image);
    n2io::impl::IndexQuery query{indexTable};
    for (LengthType i = span.first; i < span.end; ++i) {
        const auto& idx = indexTable->indices[i];
        if (!scope.admits(query.of<TSchema>(idx))) {
            continue;
        }
        const CapturedUnit captured = backing->captureUnit(i);
        const char* const unitBytes = captured.bytes;
        if (captured.status != UnitStatus::Ready || unitBytes == nullptr) {
            return false;
        }
        PaddingDispatch dispatch{unitBytes, idx.size, true};
        TSchema::forUnit(idx.type, idx.version, dispatch);
        if (!dispatch.ok) {
            return false;
        }
    }
    return true;
}

template<class TSchema>
bool isValidPadding(const Image* image) {
    return isValidPadding<TSchema>(image, wholeImage());
}

// Which stored hashes validate the image. A streaming backing's live manifest
// is compacted and pointer-cleared at init: the stored manifest hash is the
// stream's, whose manifest the live one equals only where init dropped no
// entry, every unit is Ready and the stream lays its units end to end behind
// its manifest, as the image's own offsets do. Over a Reloadable backing Full
// answers false unless every unit of the table is Ready, each asked under the
// image's lock before a byte of the manifest is hashed.
enum class HashPolicy : std::uint8_t {
    Full,      // manifestHash, then every per-Index payload hash
    Payloads,  // per-Index payload hashes only
};

// Integrity gate (forgery can recompute). Every admitted Unit must be Ready.
// Safe on an image no other gate passed: it tests the alignment of the
// bytes, runs hasValidIndexLength and bounds every entry it reads in
// subtraction form; presuming no order, it walks the whole table under any
// scope. The manifest hash is the whole image's and is validated
// whatever the scope. A scope's filter is asked about each entry under
// TSchema's declaration, as the layout and padding gates ask.
template<class TSchema>
bool isValidHash(const Image* image, HashPolicy policy, EntryScope scope) {
    const auto extent = image->size();
    const auto* base = extent == 0u ? nullptr : image->get(0);
    if (base == nullptr || reinterpret_cast<std::uintptr_t>(base) % alignof(ImageHeader) != 0u) {
        return false;
    }
    if (!hasValidIndexLength(base, addressableExtent<std::size_t>(extent))) {
        return false;
    }
    const auto* indexTable = viewAs<IndexTable>(base + sizeof(ImageHeader));
    const EntrySpan whole = spanOf(*indexTable, wholeImage());
    // Beside the loop's reads, which come after the manifest and answer the admitted entries alone.
    if (policy == HashPolicy::Full && !holdsReadyEntries(image, whole)) {
        return false;
    }

    if (policy == HashPolicy::Full) {
        // `manifestHash` covers the manifest with its own field treated as zero.
        const std::size_t manifestEnd = sizeof(ImageHeader) + offsetof(IndexTable, indices) +
                                        static_cast<std::size_t>(indexTable->indices.relOffset) +
                                        static_cast<std::size_t>(indexTable->indices.numElements) * sizeof(Index);
        const auto* header = viewAs<ImageHeader>(base);
        constexpr std::size_t kHashFieldOffset = offsetof(ImageHeader, manifestHash);
        constexpr std::size_t kHashFieldEnd = kHashFieldOffset + sizeof(HashType);
        const std::uint8_t kZeroHash[sizeof(HashType)] = {};
        HashType h = fnv1a64qword(base, kHashFieldOffset);
        h = fnv1a64qword(reinterpret_cast<const char*>(kZeroHash), sizeof(HashType), h);
        h = fnv1a64qword(base + kHashFieldEnd, manifestEnd - kHashFieldEnd, h);
        if (h != header->manifestHash) {
            return false;
        }
    }

    const auto* const backing = static_cast<const ImageImpl*>(image);
    n2io::impl::IndexQuery query{indexTable};
    for (LengthType i = whole.first; i < whole.end; ++i) {
        const auto& idx = indexTable->indices[i];
        if (!scope.admits(query.of<TSchema>(idx))) {
            continue;
        }
        const CapturedUnit captured = backing->captureUnit(i);
        const char* const unitBytes = captured.bytes;
        if (captured.status != UnitStatus::Ready || unitBytes == nullptr) {
            return false;
        }
        const AbsOffType unitOffset = captured.offset;
        // No backing captures a block past `extent`; the gate keeps its own
        // bound for the subtraction below, sharing none with the capture.
        if (unitOffset > static_cast<AbsOffType>(extent)) {
            return false;
        }
        if (static_cast<std::uint64_t>(idx.size) > static_cast<std::uint64_t>(extent) - unitOffset) {
            return false;
        }
        // isValidIndexTable's check, which this gate does not presume.
        if (idx.size == 0u) {
            return false;
        }
        if (fnv1a64qword(unitBytes, static_cast<std::size_t>(idx.size)) != idx.hash) {
            return false;
        }
    }
    return true;
}

// Unscoped, the gate asks no filter: no declaration is looked up.
inline bool isValidHash(const Image* image, HashPolicy policy) {
    return isValidHash<ImageSchema<0u, 0u>>(image, policy, wholeImage());
}

}  // namespace validation
}  // namespace n2io
