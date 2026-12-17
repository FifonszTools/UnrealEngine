// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The always-resident manifest region every image starts with: ImageHeader,
// Index and IndexTable are STORED BYTES (wire format), plus their byte-level
// detection and lookups. Nothing here is generated from the schema DSL.

#include "n2io/Flags.h"
#include "n2io/Hash.h"
#include "n2io/Image.h"
#include "n2io/Macros.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

using SignatureType = std::uint32_t;

// Header at byte 0, IndexTable immediately after (one Index per Unit);
// payloads live elsewhere, reached via Index::offset.

inline std::uint32_t byteswap32(std::uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
}

enum class HeaderStatus : std::uint8_t {
    Valid,
    EndianMismatch,  // opposite-endian writer; load rejects
    Invalid,         // neither kBOM nor byteswap32(kBOM)
};

// Byte-order marker, written in writer-native order. 0x01020304 is
// non-palindromic, so every byte permutation is distinct and the value is
// self-documenting on a hex dump.
struct Endianness {
    std::uint32_t marker;

    static constexpr std::uint32_t kBOM = 0x01020304u;

    static Endianness native() {
        return {kBOM};
    }

    HeaderStatus status() const {
        if (marker == kBOM) {
            return HeaderStatus::Valid;
        }
        if (marker == byteswap32(kBOM)) {
            return HeaderStatus::EndianMismatch;
        }
        return HeaderStatus::Invalid;
    }
};

// 64-byte image header - one cache line, and N2IO_DEFAULT_ALIGNMENT so the
// IndexTable starts aligned with no implicit pad. Field order leaves no
// hidden compiler padding; the endianness marker stays at offset 8 where
// detection reads it.
//
//   signature    4 B   sid4 schema family id.
//   version      4 B   schema generation+major pair.
//   endianness   4 B   byte-order marker.
//   flags        4 B   image-level feature flags: high 16 bits REQUIRED
//                      (readers reject unknown bits - the schema's
//                      kKnownRequiredFeatures lists the understood ones),
//                      low 16 bits OPTIONAL (readers ignore unknown).
//   manifestHash 8 B   FNV-1a 64 over [0, manifestEnd): header, IndexTable
//                      struct, the pad before the entries and the entries,
//                      this field zeroed during compute. A canonical layout
//                      ends its entries unit-aligned, so the range reaches
//                      the first unit; only a non-canonical indices offset
//                      leaves pad bytes before it uncovered. Set at save;
//                      verified by the Hash gate.
//   databaseId   4 B   the DatabaseId (independent of any human-readable
//                      database name stored by the schema).
//   reserved    36 B   always zero on write; `isValidHeader` rejects
//                      non-zero.
//
// The set of subsystems contributing Units is NOT stored: it is derived at
// query time from the IndexTable, since a stored set would go stale under
// load-time filters.
struct ImageHeader {
    SignatureType signature;
    VersionType version;
    Endianness endianness;
    FlagsType flags;
    HashType manifestHash;
    DatabaseId databaseId;
    std::uint8_t reserved[36];

    VersionComponentType generation() const {
        return high16(version);
    }

    VersionComponentType majorVersion() const {
        return low16(version);
    }
};
static_assert(sizeof(ImageHeader) == 64, "ImageHeader layout invariant - update layout comment if intentional");
static_assert(sizeof(ImageHeader) % alignof(ImageHeader) == 0, "ImageHeader must be size-aligned");

// 64-byte per-Unit IndexTable entry. `ptr` names the unit's first byte by its
// offset in the image, `offset(imageBase)`, which `Image::get` resolves:
// stored self-relative, it is that byte's address on a backing of one block
// alone.
// `hash` is FNV-1a 64 over the payload, set at save.
// Field order leaves no hidden compiler padding: six 32-bit fields, then
// 64-bit-aligned ptr/size/hash, then reserved[16].
struct Index {
    UnitType type;
    VersionType version;
    AssetId assetId;
    FragmentId fragmentId;
    UnitId id;
    FlagsType flags;
    Pointer<char> ptr;
    SizeType size;
    HashType hash;
    // Read by no gate and zeroed by every canonical save; a field claimed here
    // is announced by a flags bit.
    std::uint8_t reserved[16];

    // Pure relOffset arithmetic: `this` and `imageBase` share the manifest
    // allocation under every backing. A null entry has no unit start; callers
    // check `status()` first.
    AbsOffType offset(const char* imageBase) const {
        assert(reinterpret_cast<const char*>(this) >= imageBase &&
               "Index sits before image base - corrupt manifest slipped past manifestHash check");
        assert(!ptr.isNull() && "Index::offset on a null entry - check status() before asking for a unit start");
        N2IO_IGNORE_NULL_DEREFERENCE_PUSH
        return static_cast<AbsOffType>(reinterpret_cast<const char*>(this) - imageBase) + offsetof(Index, ptr) +
               static_cast<AbsOffType>(ptr.offset());
        N2IO_IGNORE_NULL_DEREFERENCE_POP
    }

    // Ready = `ptr` non-null, else Unfetched; a Pending bit in `flags` is
    // noise every consumer disregards alike. Pending (a fetch in flight) and
    // Discarded (an absent entry) are reported by `Residency::status`, never
    // by an entry.
    UnitStatus status() const {
        return ptr.isNull() ? UnitStatus::Unfetched : UnitStatus::Ready;
    }

    // Lexicographic order on the identity tuple (type, version, assetId,
    // fragmentId, id) - the IndexTable sort key, total because the tuple
    // is unique (insert collision check + load-time disjointness gate).
    bool operator<(const Index& other) const {
        if (type != other.type) {
            return type < other.type;
        }
        if (version != other.version) {
            return version < other.version;
        }
        if (assetId != other.assetId) {
            return assetId < other.assetId;
        }
        if (fragmentId != other.fragmentId) {
            return fragmentId < other.fragmentId;
        }
        return id < other.id;
    }

    bool operator==(const Index& other) const {
        return type == other.type && version == other.version && assetId == other.assetId && fragmentId == other.fragmentId &&
               id == other.id;
    }

    bool operator>(const Index& other) const {
        return other < *this;
    }
};
static_assert(sizeof(Index) == 64, "Index layout invariant - update layout comment if intentional");
static_assert(sizeof(Index) % alignof(Index) == 0, "Index must be size-aligned");

namespace impl {

// The entry carrying exactly this identity tuple and nothing else: the key
// every identity search compares against.
inline Index keyOf(UnitKey unit, AssetId assetId, FragmentId fragmentId) {
    Index key{};
    key.type = unit.type;
    key.version = unit.version;
    key.assetId = assetId;
    key.fragmentId = fragmentId;
    key.id = unit.id;
    return key;
}

}  // namespace impl

// Invariant: `indices` is sorted ascending by the identity tuple at every
// API boundary: insert / evict splice in place, remap re-sorts before it
// returns, and the tail slots of a unit insertion in progress - zero until
// its merge, which writes the table from the back and consults no lookup
// before it completes - are the one transient; save emits sorted, loaders
// consume sorted.
struct IndexTable {
    Array<Index> indices;

    // Slot where the identity sits, or - if absent - where it WOULD sit to
    // keep the array sorted.
    LengthType position(UnitType type, VersionType version, UnitId id, AssetId assetId, FragmentId fragmentId) const {
        return lowerBound(impl::keyOf(UnitKey{type, version, id}, assetId, fragmentId), indices.length());
    }

    // `position` among the first `length` entries alone - the sorted
    // prefix of a unit insertion in progress, whose zero tail past it is
    // not consulted.
    LengthType lowerBound(const Index& key, LengthType length) const {
        return bound(0u, length, [&key](const Index& entry) { return entry < key; });
    }

    // The first slot at or after `from` (at most `length`) whose entry lies
    // above the identity, or `length` when no such slot precedes it;
    // galloped from `from`, so it costs about the log of its distance from it.
    LengthType upperBound(const Index& key, LengthType from, LengthType length) const {
        return gallop(from, length, [&key](const Index& entry) { return !(key < entry); });
    }

    // Exact identity lookup; nullptr when absent.
    Index* get(UnitKey unit, AssetId assetId, FragmentId fragmentId) {
        const Index key = impl::keyOf(unit, assetId, fragmentId);
        const LengthType pos = lowerBound(key, indices.length());
        if (pos < indices.length() && indices[pos] == key) {
            return &indices[pos];
        }
        return nullptr;
    }

    const Index* get(UnitKey unit, AssetId assetId, FragmentId fragmentId) const {
        return const_cast<IndexTable*>(this)->get(unit, assetId, fragmentId);
    }

    // Version-agnostic lookup (the caller reads the version FROM the entry).
    // Authoring keeps one version per coordinate, but the sort gate only
    // rejects full-tuple duplicates, so a crafted table may carry version
    // twins - ambiguity REFUSES (nullptr) rather than guessing. Version
    // sorts second, so each version of the type is one span, galloped for
    // the identity and then left by a gallop to the next version's first
    // entry: the cost follows the type's versions and the log of its
    // entries, not its entries.
    Index* get(UnitType type, UnitId id, AssetId assetId, FragmentId fragmentId) {
        Index key{};
        key.type = type;
        const LengthType length = indices.length();
        LengthType at = lowerBound(key, length);
        key.assetId = assetId;
        key.fragmentId = fragmentId;
        key.id = id;
        Index* found = nullptr;
        while (at < length && indices[at].type == type) {
            key.version = indices[at].version;
            const LengthType pos = gallop(at, length, [&key](const Index& entry) { return entry < key; });
            if (pos < length && indices[pos] == key) {
                if (found != nullptr) {
                    return nullptr;
                }
                found = &indices[pos];
            }
            Index last = key;
            last.assetId = std::numeric_limits<AssetId>::max();
            last.fragmentId = std::numeric_limits<FragmentId>::max();
            last.id = std::numeric_limits<UnitId>::max();
            at = upperBound(last, pos, length);
        }
        return found;
    }

    const Index* get(UnitType type, UnitId id, AssetId assetId, FragmentId fragmentId) const {
        return const_cast<IndexTable*>(this)->get(type, id, assetId, fragmentId);
    }

    // Restore the sort invariant after a mutation that can break it (remap
    // changes an entry's asset, fragment or unit id). Allocation-free
    // insertion sort with adjacent swaps only, so each swap's
    // `ptr.relOffset` re-encode is a constant delta and every entry keeps
    // pointing at its ORIGINAL payload. O(N^2) in the entries: a caller's
    // unit-id map may reverse the whole table.
    void sort() {
        Index* data = indices.data();
        const LengthType n = indices.length();
        if (n <= 1) {
            return;
        }
        for (LengthType i = 1; i < n; ++i) {
            for (LengthType j = i; j > 0 && data[j] < data[j - 1]; --j) {
                swap(data[j - 1], data[j]);
            }
        }
    }

    // Position of the first Index whose unit ends past `offset` - a null
    // sentinel counting as one; the length when none does. Binary search
    // is valid because index order matches payload-offset order (the load
    // gate refuses out-of-order or overlapping payloads and stored null
    // pointers; insert lands a unit at its identity neighbour's end, a remap
    // that reorders re-packs payloads in sorted order, evict and compact
    // keep the order)
    // and because the only nulls a resident table ever holds are the zero
    // tail slots of a unit insertion in progress, behind every live entry.
    // The streaming image's Unfetched sentinels are interior nulls, but it
    // never consults this lookup (it is not a ReadWriteImage). A zero-size
    // unit owns no byte: an offset at its start belongs to the unit whose
    // bytes begin there (none, when it is last); the advancer validates it
    // only as a unit a splice at or before its start may re-base.
    LengthType lowerBound(AbsOffType offset, const char* imageBase) const {
        LengthType lo = 0, hi = indices.length();
        while (lo < hi) {
            const LengthType mid = lo + (hi - lo) / 2;
            const auto& m = indices[mid];
            N2IO_IGNORE_USELESS_CAST_PUSH
            if (!m.ptr.isNull() && m.offset(imageBase) + static_cast<AbsOffType>(m.size) <= offset) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
            N2IO_IGNORE_USELESS_CAST_POP
        }
        return lo;
    }

    // The Index whose unit covers `targetOffset`: the lower bound, when its
    // unit also starts at or before the offset.
    Index* get(AbsOffType targetOffset, const char* imageBase) {
        const LengthType pos = lowerBound(targetOffset, imageBase);
        if (pos < indices.length()) {
            auto& m = indices[pos];
            if (!m.ptr.isNull() && m.offset(imageBase) <= targetOffset) {
                return &m;
            }
        }
        return nullptr;
    }

    const Index* get(AbsOffType targetOffset, const char* imageBase) const {
        return const_cast<IndexTable*>(this)->get(targetOffset, imageBase);
    }

    // Shift every Index whose unit starts strictly AFTER `targetOffset` by
    // `delta`. Strict-greater so the unit CONTAINING the resized array -
    // whose start equals `targetOffset` when the field sits at unit offset
    // 0 - is not relocated. Null slots (Unfetched sentinels, the zero
    // tail of a unit insertion in progress) stay null: shifting one would
    // forge a non-null pointer.
    void shiftIndicesAfter(AbsOffType targetOffset, RelOffType delta, const char* imageBase) {
        for (auto& index : indices) {
            if (index.ptr.isNull()) {
                continue;
            }
            if (index.offset(imageBase) > targetOffset) {
                index.ptr.shiftBy(delta);
            }
        }
    }

    Index* begin() {
        return indices.begin();
    }

    Index* end() {
        return indices.end();
    }

    const Index* begin() const {
        return indices.begin();
    }

    const Index* end() const {
        return indices.end();
    }

private:
    // `bound` over the slots [from, length), stepped out from `from` by
    // doubling strides.
    template<class TBefore>
    LengthType gallop(LengthType from, LengthType length, TBefore before) const {
        LengthType lo = from;
        LengthType hi = from;
        for (LengthType step = 1u; hi < length && before(indices[hi]); step *= 2u) {
            lo = hi + 1u;
            hi = length - hi > step ? hi + step : length;
        }
        return bound(lo, hi, before);
    }

    // The first of the slots [lo, hi) whose entry `before` is false for, `hi`
    // when there is none; `before` holds over a prefix of them.
    template<class TBefore>
    LengthType bound(LengthType lo, LengthType hi, TBefore before) const {
        while (lo < hi) {
            const LengthType mid = lo + (hi - lo) / 2;
            if (before(indices[mid])) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return lo;
    }

    // Swap adjacent entries (`b` at the higher address) and re-encode their
    // `ptr.relOffset`: the entry now at `a` moved down by sizeof(Index), so
    // its relOffset grows by that delta; the one at `b` shrinks by it. Null
    // sentinels stay null.
    static void swap(Index& a, Index& b) {
        Index tmp = a;
        a = b;
        b = tmp;
        constexpr RelOffType delta = static_cast<RelOffType>(sizeof(Index));
        if (!a.ptr.isNull()) {
            a.ptr.shiftBy(delta);
        }
        if (!b.ptr.isNull()) {
            b.ptr.shiftBy(-delta);
        }
    }
};

// The engine's home of the IndexTable address and manifest-extent
// arithmetic; Validation.h keeps its own copy by design - the validators
// stay independent of the machinery they validate.
inline IndexTable* indexTableOf(Image* image) {
    return viewAs<IndexTable>(image->get(sizeof(ImageHeader)));
}

inline const IndexTable* indexTableOf(const Image* image) {
    return viewAs<IndexTable>(image->get(sizeof(ImageHeader)));
}

inline IndexTable* indexTableOf(char* base) {
    return viewAs<IndexTable>(base + sizeof(ImageHeader));
}

inline const IndexTable* indexTableOf(const char* base) {
    return viewAs<IndexTable>(base + sizeof(ImageHeader));
}

// What is known ABOUT an image, read from its own manifest bytes; each size
// counts the stream's leading bytes from its first. requiredUnitsSize is 0
// while not known yet - the bytes judged do not hold the manifest whole;
// known, it is the end of the last unit of a Required type, never below
// manifestSize and equal to it where the stream holds no Required unit.
struct ImageMetadata {
    std::uint64_t manifestSize;
    std::uint64_t requiredUnitsSize;
};

namespace impl {

// Where every writer lays the first entry: the header and the IndexTable
// struct, aligned. The bytes between are the manifest head's padding, zero
// in the canonical form.
constexpr AbsOffType kManifestPrefixSize = aligned<AbsOffType>(sizeof(ImageHeader) + sizeof(IndexTable), N2IO_DEFAULT_ALIGNMENT);

// The byte after the last Index entry - unaligned; the first unit starts at
// the next N2IO_DEFAULT_ALIGNMENT boundary. Trusts a manifest gated before.
inline AbsOffType manifestEnd(const char* base) {
    const auto* indexTable = indexTableOf(base);
    const AbsOffType indicesStart =
        sizeof(ImageHeader) + offsetof(IndexTable, indices) + static_cast<AbsOffType>(indexTable->indices.relOffset);
    return indicesStart + static_cast<AbsOffType>(indexTable->indices.numElements) * sizeof(Index);
}

// manifestEnd IS the normative definition of the hashed extent.
inline void refreshManifestHash(ResidentImage* image) {
    const AbsOffType manifestExtent = manifestEnd(image->get(0));
    auto* hdr = viewAs<ImageHeader>(image->get(0));
    hdr->manifestHash = 0;
    hdr->manifestHash = fnv1a64qword(image->get(0), static_cast<std::size_t>(manifestExtent));
}

}  // namespace impl

}  // namespace n2io
