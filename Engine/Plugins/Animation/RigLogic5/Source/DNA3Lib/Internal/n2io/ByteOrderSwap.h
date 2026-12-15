// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// swapImageByteOrder<TSchema>: in-place byte-order conversion of a whole
// image. The wire format is single-byte-order (`ImageHeader::endianness`
// carries the producer's BOM and every load path rejects the other order);
// this is the one operation that crosses it. A conversion that evicts no
// unit is its own inverse; every conversion recomputes both content hashes
// the way save does, so a converted image passes `validation::isValidHash`.
//
// Self-inverse holds for images whose unit interiors pass isValidUnitLayout
// (every legitimate save). A crafted interior whose element span ALIASES
// descriptor bytes inside its own unit converts memory-safely (the sandbox
// bounds every write to the unit) but not invertibly. Running the
// UnitLayout walk here would make an expensive gate implicit; callers
// needing the round-trip guarantee on untrusted bytes run it themselves.
//
// Input is untrusted and validation is layered - each layer is only
// checkable once the layer above it is in host order:
//   1. header bytes present, BOM readable, then isValidHeader<TSchema>
//   2. the IndexTable's `indices` extent (hasValidIndexLength)
//   3. entries swapped, then the full isValidIndexTable: every Unit range
//      lies behind the manifest, which so stays readable between Unit walks
//   4. Unit payloads: internal offsets cannot be validated before they are
//      swapped, so the walk is sandboxed to the owning Unit
//      (ByteOrderSwapper::escaped)
// Skipping any layer turns a truncated or crafted image into out-of-bounds
// writes at file-controlled offsets - the swap writes through every offset
// it reads.

#include "n2io/Endianness.h"
#include "n2io/Filter.h"
#include "n2io/Hash.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

namespace impl {

// Size-dispatched byte reversal. The 2/4/8 paths round-trip through the
// matching unsigned integer and the platform bswap: alignment-safe, and no
// value ever passes through an arithmetic type that could normalise it (a
// signalling NaN). The generic fallback stays byte-wise for the same
// reason; MSVC does not recognise it as a swap idiom, hence the sized paths.
template<typename T, std::size_t Size = sizeof(T)>
struct ByteReverser {
    static void reverse(T& value) {
        char* bytes = reinterpret_cast<char*>(&value);
        // GCC false positive: elements arrive via descriptor-relative offsets
        // it cannot bound, so it reads the swap as writing past the descriptor.
        N2IO_IGNORE_STRINGOP_OVERFLOW_PUSH
        for (std::size_t i = 0, j = Size - 1u; i < j; ++i, --j) {
            const char t = bytes[i];
            bytes[i] = bytes[j];
            bytes[j] = t;
        }
        N2IO_IGNORE_STRINGOP_OVERFLOW_POP
    }
};

template<typename T>
struct ByteReverser<T, 1> {
    static void reverse(T& /*value*/) {
    }
};

template<typename T>
struct ByteReverser<T, 2> {
    static void reverse(T& value) {
        N2IO_IGNORE_STRINGOP_OVERFLOW_PUSH
        std::uint16_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        bits = bswap(bits);
        std::memcpy(&value, &bits, sizeof(bits));
        N2IO_IGNORE_STRINGOP_OVERFLOW_POP
    }
};

template<typename T>
struct ByteReverser<T, 4> {
    static void reverse(T& value) {
        N2IO_IGNORE_STRINGOP_OVERFLOW_PUSH
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        bits = bswap(bits);
        std::memcpy(&value, &bits, sizeof(bits));
        N2IO_IGNORE_STRINGOP_OVERFLOW_POP
    }
};

template<typename T>
struct ByteReverser<T, 8> {
    static void reverse(T& value) {
        N2IO_IGNORE_STRINGOP_OVERFLOW_PUSH
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        bits = bswap(bits);
        std::memcpy(&value, &bits, sizeof(bits));
        N2IO_IGNORE_STRINGOP_OVERFLOW_POP
    }
};

}  // namespace impl

template<typename T>
inline void reverseBytes(T& value) {
    impl::ByteReverser<T>::reverse(value);
}

// How a scalar leaf reverses: sizeof bytes as one value for arithmetic types
// and enums; a consumer scalar registered through reflect::IsScalarLeaf<T>
// specializes this with its own `swap`, and one without a rule is refused
// here instead of reversed as a blob.
template<typename T>
struct ByteOrderSwap {
    static_assert(std::is_arithmetic<T>::value || std::is_enum<T>::value,
                  "no byte-order rule for a registered scalar leaf: specialize ByteOrderSwap<T> with its swap");

    static void swap(T& leaf) {
        reverseBytes(leaf);
    }
};

// Two independent 64-bit halves, not a 128-bit value: the bit-fields
// (fragmentId straddles hi[7..0] and lo[63..48]) are defined per half.
template<>
struct ByteOrderSwap<PersistentId> {
    static void swap(PersistentId& leaf) {
        reverseBytes(leaf.hi);
        reverseBytes(leaf.lo);
    }
};

template<>
struct ByteOrderSwap<ObjectType> {
    static void swap(ObjectType& leaf) {
        reverseBytes(leaf.value);
    }
};

// Decides when Array/Pointer offset fields are swapped relative to descending
// through them - descent resolves addresses via `relOffset` / `numElements`,
// which must be host order at that moment:
//   ToNative  - the struct arrives foreign: swap the offsets, then descend.
//   ToForeign - the struct arrives native: descend, then swap the offsets.
enum class SwapDirection : std::uint8_t {
    ToNative,
    ToForeign,
};

// Swaps every multi-byte field of a visitable struct. Deliberately not
// derived from reflect::Walker: every field category needs its own rule.
struct ByteOrderSwapper : reflect::Unframed {
    ByteOrderSwapper(SwapDirection direction_, const char* regionBegin_, const char* regionEnd_) :
        direction(direction_),
        regionBegin(regionBegin_),
        regionEnd(regionEnd_),
        escaped(false) {
    }

    SwapDirection direction;

    // Sandbox: every descent is bounds-checked against the owning region
    // (Unit payload or manifest); escaping sets the flag and the caller
    // rejects the whole image.
    const char* regionBegin;
    const char* regionEnd;
    bool escaped;

    // Checked in the INTEGER domain, before any pointer is formed: with an
    // out-of-image offset `&field + relOffset` is UB in itself and a compiler
    // may fold away a check written on the result. The writers place every
    // descent target aligned, so a misaligned relOffset is craft-only, and
    // FORMING the element reference on it is UB before any byte is read.
    bool targetFits(const void* field, RelOffType relOffset, std::size_t bytes, std::size_t alignment) const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const char* at = static_cast<const char*>(field);
        if ((at < regionBegin) || (at > regionEnd)) {
            return false;
        }
        const auto target =
            static_cast<std::uintmax_t>(reinterpret_cast<std::uintptr_t>(field)) + static_cast<std::uintmax_t>(relOffset);
        if ((target % static_cast<std::uintmax_t>(alignment)) != 0u) {
            return false;
        }
        if (relOffset < 0) {
            // Magnitude in the unsigned domain: signed negation is UB for
            // INT64_MIN, which a hostile pre-validation image can plant here.
            const std::uintmax_t back = std::uintmax_t{0} - static_cast<std::uintmax_t>(relOffset);
            if (back > static_cast<std::uintmax_t>(at - regionBegin)) {
                return false;
            }
            return bytes <= static_cast<std::size_t>(regionEnd - (at - back));
        }
        const auto ahead = static_cast<std::uintmax_t>(relOffset);
        const auto available = static_cast<std::uintmax_t>(regionEnd - at);
        if (ahead > available) {
            return false;
        }
        return static_cast<std::uintmax_t>(bytes) <= (available - ahead);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // numElements * sizeof(T), refusing a product that would overflow.
    template<typename T>
    bool spanFits(const void* field, RelOffType relOffset, LengthType numElements) const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto regionSize = static_cast<std::uintmax_t>(regionEnd - regionBegin);
        if (static_cast<std::uintmax_t>(numElements) > (regionSize / sizeof(T))) {
            return false;
        }
        return targetFits(field, relOffset, static_cast<std::size_t>(numElements) * sizeof(T), alignof(T));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // A composite reversed by sizeof would have its fields transposed, so
    // every composite needs a Reflect<> description - a compile error
    // instead of silent corruption.
    template<typename T,
             class Owner,
             typename std::enable_if<!reflect::IsSlotMap<T>::value && !reflect::IsArray<T>::value &&
                                         !reflect::IsPointer<T>::value && !reflect::IsReflectable<T>::value,
                                     int>::type = 0>
    void operator()(const char* /*name*/, T& field, Owner& /*owner*/) {
        static_assert(reflect::IsScalarLeaf<T>::value,
                      "ByteOrderSwapper reached a composite leaf: give the type a Reflect<> description in the schema, or "
                      "register a scalar the walks keep whole (IsScalarLeaf<T> and ByteOrderSwap<T>). Reversing it as one "
                      "blob would transpose its fields.");
        ByteOrderSwap<T>::swap(field);
    }

    // The descent helpers only recurse into Array/Pointer *elements*, so a
    // plain reflectable field recurses explicitly.
    template<typename T,
             class Owner,
             typename std::enable_if<!reflect::IsSlotMap<T>::value && !reflect::IsArray<T>::value &&
                                         !reflect::IsPointer<T>::value && reflect::IsReflectable<T>::value,
                                     int>::type = 0>
    void operator()(const char* /*name*/, T& field, Owner& /*owner*/) {
        reflect::applyFields(field, *this);
    }

    // Element-wise, never as one blob.
    template<typename T, std::size_t N, class Owner>
    void operator()(const char* /*name*/, T (&field)[N], Owner& owner) {
        for (std::size_t i = 0; i < N; ++i) {
            (*this)(nullptr, field[i], owner);
        }
    }

    template<typename TSlotMap, class Owner, typename std::enable_if<reflect::IsSlotMap<TSlotMap>::value, int>::type = 0>
    void operator()(const char* /*name*/, TSlotMap& slotMap, Owner& /*owner*/) {
        (*this)("ids", slotMap.ids, slotMap);
        (*this)("ordinalToSlot", slotMap.ordinalToSlot, slotMap);
    }

    template<typename TArray, class Owner, typename std::enable_if<reflect::IsArray<TArray>::value, int>::type = 0>
    void operator()(const char* /*name*/, TArray& array, Owner& owner) {
        // Offset fields live inside the owning struct, so swapping them is
        // always in bounds; only the descent through them needs the gate.
        if (direction == SwapDirection::ToNative) {
            reverseBytes(array.relOffset);
            reverseBytes(array.numElements);
        }
        if (spanFits<typename TArray::ValueType>(&array, array.relOffset, array.length())) {
            reflect::descendArray(*this, array, owner);
        } else {
            escaped = true;
        }
        if (direction == SwapDirection::ToForeign) {
            reverseBytes(array.relOffset);
            reverseBytes(array.numElements);
        }
    }

    // Pointer<T>& rather than a constrained generic: T feeds the bounds check.
    template<typename T, class Owner>
    void operator()(const char* /*name*/, Pointer<T>& pointer, Owner& owner) {
        if (direction == SwapDirection::ToNative) {
            reverseBytes(pointer.relOffset);
        }
        if (pointer.isNull() || targetFits(&pointer, pointer.relOffset, sizeof(T), alignof(T))) {
            reflect::descendPointer(*this, pointer, owner);
        } else {
            escaped = true;
        }
        if (direction == SwapDirection::ToForeign) {
            reverseBytes(pointer.relOffset);
        }
    }
};

// Byte order of `bytes` relative to this host, from the header's BOM alone;
// memcpy reads are safe on any alignment and on bytes no load path would
// accept. `EndianMismatch` is the input swapImageByteOrder converts.
inline HeaderStatus detectImageByteOrder(const char* bytes, std::size_t size) {
    if ((bytes == nullptr) || (size < sizeof(ImageHeader))) {
        return HeaderStatus::Invalid;
    }
    std::uint32_t marker = 0u;
    std::memcpy(&marker, bytes + offsetof(ImageHeader, endianness), sizeof(marker));
    const Endianness endianness{marker};
    return endianness.status();
}

namespace impl {

// The manifest is swapped in three steps, each gating the next: header,
// then the `indices` extent (locates the entries), then the entries
// (isValidIndexTable can only validate them in host order).
inline void swapImageHeader(char* base, std::size_t size, SwapDirection direction) {
    ByteOrderSwapper swapper{direction, base, base + size};
    reflect::applyFields(*viewAs<ImageHeader>(base), swapper);
}

inline void swapIndexTableLength(char* base) {
    auto* indexTable = indexTableOf(base);
    reverseBytes(indexTable->indices.relOffset);
    reverseBytes(indexTable->indices.numElements);
}

// Each entry's own fields only; payloads are walked through the schema.
inline bool swapIndexTableEntries(char* base, std::size_t size, SwapDirection direction) {
    ByteOrderSwapper swapper{direction, base, base + size};
    auto* indexTable = indexTableOf(base);
    const auto numElements = indexTable->indices.numElements;
    auto* indices = indexTable->indices.data();
    for (LengthType i = 0; i < numElements; ++i) {
        reflect::applyFields(indices[i], swapper);
    }
    return !swapper.escaped;
}

// Stores a hash in the OUTPUT image's byte order. FNV-1a over raw bytes is
// itself order-agnostic - only the stored field has an order.
inline void storeSwappedHash(char* at, HashType value, bool outputIsNative) {
    if (!outputIsNative) {
        reverseBytes(value);
    }
    std::memcpy(at, &value, sizeof(value));
}

}  // namespace impl

// Everything except UnknownUnit means the input bytes are damaged or
// hostile; UnknownUnit means THIS BUILD is the problem (its TSchema
// predates a Unit the image carries) - surfaceable as "update the tool".
enum class ByteOrderSwapStatus : std::uint8_t {
    Ok,
    InvalidHeader,    // no readable BOM, or signature/version/flags fail isValidHeader
    CorruptManifest,  // IndexTable failed a structural gate (truncated, OOB or
                      // manifest-overlapping extents, misordered entries)
    UnknownUnit,      // a (type, version) not in TSchema that the swap does not evict: no layout to walk
    CorruptUnit,      // a Unit-internal offset pointed outside the owning Unit
};

// `size`: the swapped image's bytes, the input's behind a refusal.
// `evictedUnits`: the flags::Derived Units the swap evicted from them; 0
// behind a refusal.
struct ByteOrderSwapResult {
    ByteOrderSwapStatus status;
    std::size_t size;
    LengthType evictedUnits;
};

namespace impl {

// Hostile-input gate the trusted-image walks don't need: the field walk
// reads the unit STRUCT's own fields, so the entry's span must cover the
// whole struct. isValidIndexTable only proves the span in-bounds and
// disjoint - a crafted entry with size < sizeof(TUnit) passes it, and the
// interior spanFits gates cannot help because the FIELD BYTES themselves are
// outside the span.
template<class TVisitor>
struct SizedUnitFieldsDispatcher {
    char* unitBytes;
    std::size_t unitSize;
    TVisitor* visitor;
    bool undersized;

    SizedUnitFieldsDispatcher(char* unitBytes_, std::size_t unitSize_, TVisitor* visitor_) :
        unitBytes(unitBytes_),
        unitSize(unitSize_),
        visitor(visitor_),
        undersized(false) {
    }

    template<class TUnit>
    void operator()() {
        if (unitSize < static_cast<std::size_t>(sizeOf<TUnit>())) {
            undersized = true;
            return;
        }
        reflect::UnitFieldsDispatcher<TVisitor>{unitBytes, visitor}.N2IO_TEMPLATE_KEYWORD operator()<TUnit>();
    }
};

}  // namespace impl

// One Unit's payload between byte orders, sandboxed to [unit, unit + size):
// Ok, UnknownUnit when TSchema does not declare (type, version), CorruptUnit
// when the entry cannot hold the Unit's own fields or an interior offset
// escaped the span.
template<class TSchema>
inline ByteOrderSwapStatus swapUnitByteOrder(UnitType type,
                                             VersionType version,
                                             char* unit,
                                             std::size_t size,
                                             SwapDirection direction) {
    ByteOrderSwapper swapper{direction, unit, unit + size};
    impl::SizedUnitFieldsDispatcher<ByteOrderSwapper> dispatch{unit, size, &swapper};
    if (!TSchema::forUnit(type, version, dispatch)) {
        return ByteOrderSwapStatus::UnknownUnit;
    }
    if (dispatch.undersized || swapper.escaped) {
        return ByteOrderSwapStatus::CorruptUnit;
    }
    return ByteOrderSwapStatus::Ok;
}

namespace impl {

struct UnitMetadataLookup {
    UnitMetadata declaration;

    template<class TUnit>
    void operator()() {
        declaration = walk::unitMetadataOf<TUnit>();
    }
};

}  // namespace impl

// Whether TSchema declares (type, version); that declaration into
// `declaration` when it does (null: whether alone).
template<class TSchema>
inline bool unitMetadataOf(UnitType type, VersionType version, UnitMetadata* declaration) {
    impl::UnitMetadataLookup lookup{};
    if (!TSchema::forUnit(type, version, lookup)) {
        return false;
    }
    if (declaration != nullptr) {
        *declaration = lookup.declaration;
    }
    return true;
}

// The Units an image walk's own schema does not declare: a composite caller
// hands the walk one of these, typically chaining `swapUnitByteOrder` and
// `unitMetadataOf` over the extension schemas it knows. `swapUnit`
// returns as `swapUnitByteOrder` does; `unitMetadataOf` returns as the
// free `unitMetadataOf` does, by (type, version) alone: true for every
// Unit `swapUnit` walks, false for every Unit it returns UnknownUnit for.
N2IO_IGNORE_WEAK_VTABLES_PUSH
class UnitByteOrderSwap {
public:
    virtual ~UnitByteOrderSwap() = default;

    virtual ByteOrderSwapStatus swapUnit(UnitType type,
                                         VersionType version,
                                         char* unit,
                                         std::size_t size,
                                         SwapDirection direction) = 0;

    virtual bool unitMetadataOf(UnitType type, VersionType version, UnitMetadata* declaration) = 0;
};
N2IO_IGNORE_WEAK_VTABLES_POP

namespace impl {

// Evicts every entry whose query, under the declarations of TSchema and
// `undeclared`, is Derived - but one of a type TSchema declares Required -
// and its payload from a host-order manifest the IndexTable gate passed:
// the kept entries close up in table order, then their payloads pack behind
// them in that order from the first aligned byte, each moving down (a gated
// payload lies behind the entries and its predecessor), and the bytes left
// behind are zeroed. Writes the image's new size into `result`, counting
// the entries evicted.
template<class TSchema>
inline void evictDerivedUnits(char* base, UnitByteOrderSwap* undeclared, ByteOrderSwapResult* result) {
    auto& indices = indexTableOf(base)->indices;
    Index* const entries = indices.data();
    const LengthType length = indices.length();
    LengthType kept = 0u;
    for (LengthType i = 0u; i < length; ++i) {
        // An exact lookup, never the type's: the swap reads the query's
        // Derived bit alone, a fact of (type, version), so its Partitioned
        // and Required bits of a type declared at another version are the
        // entry's.
        UnitMetadata declared{};
        const bool isDeclared =
            unitMetadataOf<TSchema>(entries[i].type, entries[i].version, &declared) ||
            (undeclared != nullptr && undeclared->unitMetadataOf(entries[i].type, entries[i].version, &declared));
        const UnitQuery unit{entries[i], isDeclared ? &declared : nullptr, nullptr};
        if ((unit.flags & flags::Derived) != 0u && !isRequiredUnit<TSchema>(unit.type)) {
            continue;
        }
        if (kept != i) {
            entries[kept] = entries[i];
            entries[kept].ptr.shiftBy(static_cast<RelOffType>((i - kept) * sizeof(Index)));
        }
        ++kept;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto entriesEnd = static_cast<std::size_t>(reinterpret_cast<char*>(entries + kept) - base);
    std::size_t cursor = aligned<std::size_t>(entriesEnd, N2IO_DEFAULT_ALIGNMENT);
    std::memset(base + entriesEnd, 0, cursor - entriesEnd);
    for (LengthType k = 0u; k < kept; ++k) {
        const auto unitOffset = static_cast<std::size_t>(entries[k].offset(base));
        const auto unitSize = static_cast<std::size_t>(entries[k].size);
        std::memmove(base + cursor, base + unitOffset, unitSize);
        entries[k].ptr.set(base + cursor);
        cursor += unitSize;
    }
    N2IO_IGNORE_USELESS_CAST_POP
    std::memset(base + cursor, 0, result->size - cursor);
    indices.numElements = kept;
    result->evictedUnits = length - kept;
    result->size = cursor;
}

// The walk behind the public verb, its status bare by measurement: with the
// struct returned from this body gcc-11 emits the unit swap out of line.
// `result` holds the input's size and takes the output's.
template<class TSchema>
inline ByteOrderSwapStatus swapImageByteOrder(char* base, UnitByteOrderSwap* undeclared, ByteOrderSwapResult* result) {
    const std::size_t size = result->size;
    if (reinterpret_cast<std::uintptr_t>(base) % alignof(ImageHeader) != 0u) {
        return ByteOrderSwapStatus::InvalidHeader;
    }
    const auto detected = detectImageByteOrder(base, size);
    if (detected == HeaderStatus::Invalid) {
        return ByteOrderSwapStatus::InvalidHeader;
    }
    const bool inputIsNative = (detected == HeaderStatus::Valid);
    if (size < sizeof(ImageHeader) + sizeof(IndexTable)) {
        return ByteOrderSwapStatus::CorruptManifest;
    }

    // Manifest to host order first: finding the Units, sizing the hashed
    // region and resolving each payload all read it.
    if (!inputIsNative) {
        impl::swapImageHeader(base, size, SwapDirection::ToNative);
        impl::swapIndexTableLength(base);
        // Entry contents are still foreign: only their extent can be validated.
        if (!validation::hasValidIndexLength(base, size)) {
            return ByteOrderSwapStatus::CorruptManifest;
        }
        if (!impl::swapIndexTableEntries(base, size, SwapDirection::ToNative)) {
            return ByteOrderSwapStatus::CorruptManifest;
        }
    }

    // Manifest is host order in both directions now: the load-path gates.
    if (!validation::isValidHeader<TSchema>(base, size)) {
        return ByteOrderSwapStatus::InvalidHeader;
    }
    if (!validation::isValidIndexTable(base, size, size)) {
        return ByteOrderSwapStatus::CorruptManifest;
    }

    auto* indexTable = indexTableOf(base);
    const auto length = indexTable->indices.length();
    const auto direction = inputIsNative ? SwapDirection::ToForeign : SwapDirection::ToNative;
    bool derivedUnwalked = false;
    for (LengthType i = 0; i < length; ++i) {
        auto& idx = indexTable->indices[i];
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto unitOffset = static_cast<std::size_t>(idx.offset(base));
        const auto unitSize = static_cast<std::size_t>(idx.size);
        N2IO_IGNORE_USELESS_CAST_POP
        char* unit = base + unitOffset;
        auto status = swapUnitByteOrder<TSchema>(idx.type, idx.version, unit, unitSize, direction);
        if (status == ByteOrderSwapStatus::UnknownUnit && undeclared != nullptr) {
            status = undeclared->swapUnit(idx.type, idx.version, unit, unitSize, direction);
        }
        // UnknownUnit: TSchema does not declare the unit; `undeclared` may,
        // though it cannot walk it.
        UnitMetadata declared{};
        if (status == ByteOrderSwapStatus::UnknownUnit &&
            (UnitQuery{idx,
                       undeclared != nullptr && undeclared->unitMetadataOf(idx.type, idx.version, &declared) ? &declared
                                                                                                             : nullptr,
                       nullptr}
                 .flags &
             flags::Derived) != 0u &&
            !isRequiredUnit<TSchema>(idx.type)) {
            derivedUnwalked = true;
            continue;
        }
        if (status != ByteOrderSwapStatus::Ok) {
            // UnknownUnit: emitting it unswapped would produce a mixed-order image.
            return status;
        }
        // Stored host order for now; in the ToForeign direction the manifest
        // back-swap below flips it along with the rest of the entry.
        idx.hash = fnv1a64qword(unit, unitSize);
    }
    if (derivedUnwalked) {
        evictDerivedUnits<TSchema>(base, undeclared, result);
    }

    // Read while the manifest is host order; in the ToForeign direction the
    // entries are unreadable by the time the manifest hash is stored.
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto hashedManifestSize = static_cast<std::size_t>(impl::manifestEnd(base));
    N2IO_IGNORE_USELESS_CAST_POP

    if (inputIsNative) {
        if (!impl::swapIndexTableEntries(base, result->size, SwapDirection::ToForeign)) {
            return ByteOrderSwapStatus::CorruptManifest;
        }
        impl::swapIndexTableLength(base);
        impl::swapImageHeader(base, result->size, SwapDirection::ToForeign);
    }

    // Manifest hash last, as save does: it covers the Index entries holding
    // the per-Unit hashes, in their final order.
    char* manifestHashField = base + offsetof(ImageHeader, manifestHash);
    std::memset(manifestHashField, 0, sizeof(HashType));
    impl::storeSwappedHash(manifestHashField, fnv1a64qword(base, hashedManifestSize), !inputIsNative);
    return ByteOrderSwapStatus::Ok;
}

}  // namespace impl

// Anything but Ok leaves the buffer possibly PARTIALLY swapped, so callers
// convert a copy and discard it on failure. A misaligned `base` is refused
// as InvalidHeader before any typed view is formed: the foreign-order path
// views the header before isValidHeader can gate it. `undeclared` (may be
// null) takes every Unit TSchema does not declare. Where every Unit neither
// swaps carries flags::Derived in its entry and is of no type TSchema
// declares Required, the swap evicts every Unit whose query is Derived, of no
// such type, and the image it returns is shorter; otherwise it refuses
// UnknownUnit with none evicted.
template<class TSchema>
inline ByteOrderSwapResult swapImageByteOrder(char* base, std::size_t size, UnitByteOrderSwap* undeclared) {
    ByteOrderSwapResult result{ByteOrderSwapStatus::Ok, size, 0u};
    result.status = impl::swapImageByteOrder<TSchema>(base, undeclared, &result);
    if (result.status != ByteOrderSwapStatus::Ok) {
        result.size = size;
        result.evictedUnits = 0u;
    }
    return result;
}

template<class TSchema>
inline ByteOrderSwapResult swapImageByteOrder(char* base, std::size_t size) {
    return swapImageByteOrder<TSchema>(base, size, nullptr);
}

}  // namespace n2io
