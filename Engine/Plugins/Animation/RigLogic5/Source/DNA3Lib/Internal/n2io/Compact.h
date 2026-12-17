// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// compact<TSchema>: lay every unit TSchema declares out in declared order,
// zero every byte of it no field occupies and reclaim image-internal waste
// accumulated by edit history - SlotMap page-table tails, the IndexTable
// dead-slot gap evict leaves behind, and Pointer targets orphaned by
// OptionalProxy<T>::clear.

#include "n2io/Hash.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/Types.h"
#include "n2io/UnitSplice.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

// Every refusal mutated nothing.
enum class CompactStatus : std::uint8_t {
    Compacted,
    NotMutable,
    Uninitialized,  // the image holds no manifest
};

// compact, clean, convert, remap and the whole-image byte-order swap each
// answer a struct of their own, XResult: its XStatus, where the operation
// has refusals of its own, and what it counted, if anything. Whole-image
// I/O (load, save, writeMergedImage) answers bool; a verdict over the units
// a call names (`insert`, `onUnitsMissing`, `swapUnitByteOrder`) and a query
// (`detectImageByteOrder`) answer their enum bare.
struct CompactResult {
    CompactStatus status;
    SizeType reclaimed;
    // Units whose slots no declared-order layout explains - one leaves the
    // unit or overlaps another, which PaddingScan's precondition excludes: the
    // layout step refuses such a unit, and it is neither zeroed, reclaimed
    // nor trimmed behind that.
    LengthType corruptUnits;
    // Units whose (type, version) TSchema does not declare, a declared type
    // at a version it does not declare included: carried as they are, a
    // slot off its position included. Neither count changes the status; a
    // refusal counts none.
    LengthType undeclaredUnits;
};

struct CleanResult {
    // The units, flags::Derived not among the flags the clean stamps on
    // their entries, whose stored hash this clean replaced with another
    // value: an edit, and equally a unit the clean made canonical or whose
    // stored hash was stale; a unit evicted before the clean is not among
    // them; 0 where compact refuses.
    LengthType numChangedUnits;
};

namespace impl {

// One recorded `ordinalToSlot` page-table tail truncation.
struct SlotMapTrim {
    AbsOffType mapAbsOff;
    LengthType newLength;
};

// RECORDS SlotMap tail trims; the caller applies the resize cascade AFTER
// the field walk (a mid-walk resize can move the byte buffer, invalidating
// every field reference the rest of the walk holds).
// `TPendingTrims` = vector<SlotMapTrim, A>, so the caller's allocator flows through.
template<class TPendingTrims>
struct SlotMapTailTrimmer : reflect::Walker<SlotMapTailTrimmer<TPendingTrims>> {
    Image* image;
    TPendingTrims* pending;

    SlotMapTailTrimmer(Image* image_, TPendingTrims* pending_) :
        image(image_),
        pending(pending_) {
    }

    using reflect::Walker<SlotMapTailTrimmer>::operator();

    // More specialized than Walker's constrained-generic SlotMap drill.
    template<std::uint16_t OTV, class Owner>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, Owner& /*owner*/) {
        const auto mapAbsOff = offsetOf(image, slotMap.ordinalToSlot);
        const auto* outer = reinterpret_cast<const Array<Array<LengthType>>*>(image->get(mapAbsOff));
        // Canonical stored form: every page trimmed to its last live entry
        // (a fully dead page becomes absent - INTERIOR ones too, so equal
        // logical states store equal bytes regardless of edit history), the
        // page table trimmed past its last present page. In a unit laid out
        // in declared order records ascend by data offset (table first, then
        // pages) and are applied in reverse, so no applied trim shifts a
        // still-pending target. Pages past the table trim are dropped whole
        // by it and record no individual trim.
        const auto liveExtent = [&](const Array<LengthType>& page) {
            LengthType live = page.length();
            while (live > 0 && page.data()[live - 1] == kInvalidSlot) {
                --live;
            }
            return live;
        };
        LengthType presentPages = 0;
        for (LengthType p = 0; p < outer->length(); ++p) {
            if (liveExtent(outer->data()[p]) > 0) {
                presentPages = p + 1;
            }
        }
        if (presentPages < outer->length()) {
            pending->push_back(SlotMapTrim{mapAbsOff, presentPages});
        }
        for (LengthType p = 0; p < presentPages; ++p) {
            const auto& page = outer->data()[p];
            const auto live = liveExtent(page);
            if (live < page.length()) {
                pending->push_back(SlotMapTrim{offsetOf(image, page), live});
            }
        }
    }
};

// One instance's padding ranges: `nonZero` once a byte of one was not zero,
// a range `zeroing` then makes zero. A range is read as words - a canonical
// save reads the padding of every instance and the tail of every slot of
// every unit.
struct PaddingRangeScan {
    char* instance;
    bool zeroing;
    bool nonZero;

    // Inlined by force: the walk reads an instance's ranges without a call
    // (measured on the canonical save).
    N2IO_FORCE_INLINE void operator()(PaddingRange padding) {
        char* range = instance + padding.offset;
        std::uint64_t held = 0u;
        std::size_t at = 0u;
        for (; padding.size - at >= sizeof(std::uint64_t); at += sizeof(std::uint64_t)) {
            held |= word<std::uint64_t>(range + at);
        }
        if (padding.size - at >= sizeof(std::uint32_t)) {
            held |= word<std::uint32_t>(range + at);
            at += sizeof(std::uint32_t);
        }
        if (padding.size - at >= sizeof(std::uint16_t)) {
            held |= word<std::uint16_t>(range + at);
            at += sizeof(std::uint16_t);
        }
        if (padding.size - at >= sizeof(std::uint8_t)) {
            held |= word<std::uint8_t>(range + at);
        }
        if (held != 0u) {
            nonZero = true;
            if (zeroing) {
                std::memset(range, 0, padding.size);
            }
        }
    }

private:
    template<typename TWord>
    static std::uint64_t word(const char* bytes) {
        TWord value;
        std::memcpy(&value, bytes, sizeof(value));
        return value;
    }
};

// Reaches every byte below a unit that no field occupies: the padding of
// each described instance - the unit itself, direct records, native-array
// rows, array elements and pointer targets at any depth - and the alignment
// tail behind the root and behind every slot. A by-value write copies the
// caller's indeterminate padding over the zeros the engine fills storage
// with, and the unit hash covers those bytes; zeroed, equal content stores
// equal bytes. A member holding neither padding nor offsets at any depth is
// not descended.
// PRECONDITION: the unit's interior as the n2io API's operations leave it or
// as isValidUnitLayout<TSchema> passed it. The walk is handed no unit size:
// it bounds neither the root against the entry's size nor any stored offset
// or length, and `zeroing` writes zeros over every range it reads non-zero;
// over bytes only the load gates passed, those reads and writes can land
// outside the unit - undefined behaviour.
struct PaddingScan : reflect::Unframed {
    bool zeroing;
    bool nonZero{false};
    // A slot off its declared-order position - behind a stranded target,
    // appended behind slots declared after it, or an empty Array's sentinel
    // an appended target left where it lay: compact lays such a unit out
    // again.
    bool deviant{false};
    // The declared-order cursor: where the slots visited so far end, and
    // the unit's live end once the walk is over.
    char* end{nullptr};

    explicit PaddingScan(bool zeroing_) :
        zeroing(zeroing_) {
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        // An empty Array owns no byte and does not move the cursor: its
        // sentinel lies at it. Judged in the visit: it pays no call.
        if (array.length() == 0u) {
            deviant = deviant || reinterpret_cast<char*>(array.data()) != end;
            return;
        }
        slot(reinterpret_cast<char*>(array.data()), array.length() * sizeOf<U>(), arraySlotSize<U>(array.length()));
        descend(array, owner, std::integral_constant<bool, HoldsUnfielded<U>::value>{});
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (pointer.isNull()) {
            return;
        }
        slot(reinterpret_cast<char*>(pointer.get()), sizeOf<U>(), pointerSlotSize<U>());
        descend(pointer, owner, std::integral_constant<bool, HoldsUnfielded<U>::value>{});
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
        scan(field);
    }

    template<class T>
    void instance(T& described) {
        scan(described);
        reflect::applyFields(described, *this);
    }

    // The root is the unit's first slot.
    template<class TUnit>
    void unit(TUnit& root) {
        end = reinterpret_cast<char*>(&root);
        slot(end, sizeOf<TUnit>(), aligned<SizeType>(sizeOf<TUnit>(), N2IO_DEFAULT_ALIGNMENT));
        instance(root);
    }

    // The manifest's first slot holds the header and the IndexTable; its
    // entries begin at the slot's end. PRECONDITION: hasValidIndexLength
    // passed. Entries inside the slot are deviant before a byte is read: its
    // tail would be theirs, and the image may end at them.
    void manifest(char* base) {
        const auto entriesStart = static_cast<AbsOffType>(reinterpret_cast<char*>(indexTableOf(base)->indices.data()) - base);
        end = base;
        if (entriesStart < kManifestPrefixSize) {
            deviant = true;
            return;
        }
        slot(base, sizeof(ImageHeader) + sizeof(IndexTable), kManifestPrefixSize);
        deviant = deviant || entriesStart != kManifestPrefixSize;
    }

private:
    template<typename T>
    struct HoldsUnfielded : std::integral_constant<bool, reflect::HasPadding<T>::value || reflect::HasOwnedOffsets<T>::value> {};

    // Inlined by force: a slot with no tail pays no call (measured on the
    // canonical save).
    N2IO_FORCE_INLINE void slot(char* data, SizeType held, SizeType size) {
        deviant = deviant || data != end;
        if (held != size) {
            tail(data, held, size);
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        end = data + static_cast<std::size_t>(size);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    void tail(char* data, SizeType held, SizeType size) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        PaddingRangeScan range{data, zeroing, false};
        range(PaddingRange{static_cast<std::size_t>(held), static_cast<std::size_t>(size - held)});
        N2IO_IGNORE_USELESS_CAST_POP
        nonZero = nonZero || range.nonZero;
    }

    template<typename T>
    void scan(T& described) {
        PaddingRangeScan ranges{reinterpret_cast<char*>(&described), zeroing, false};
        reflect::PaddingOf<T>::each(ranges);
        nonZero = nonZero || ranges.nonZero;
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
        scan(record);
        reflect::applyFields(record, *this);
    }

    template<typename T, std::size_t N, class Owner>
    void direct(T (&rows)[N], Owner& owner, std::true_type) {
        for (auto& row : rows) {
            (*this)(nullptr, row, owner);
        }
    }
};

// A (type, version) the schema does not declare leaves `end` null: no walk
// ran.
struct PaddingScanDispatch {
    char* unitBytes;
    bool zeroing;
    bool nonZero;
    bool deviant;
    char* end;

    template<class TUnit>
    void operator()() {
        PaddingScan padding{zeroing};
        padding.unit(*reinterpret_cast<TUnit*>(unitBytes));
        nonZero = padding.nonZero;
        deviant = padding.deviant;
        end = padding.end;
    }
};

enum class RepackStatus : std::uint8_t {
    Repacked,
    Corrupt,  // nothing written
};

// Lays out in declared order a unit holding a slot off its position: every
// slot's bytes at its cursor, every header pointing there, an empty Array's
// sentinel at its cursor. The bytes this frees lie behind the last slot.
// Every byte outside the declared slots is dead once each slot lies inside
// the unit and no two overlap; a unit failing that is no layout the engine
// writes.
template<class TSchema, class TAllocator>
RepackStatus repackUnit(ResidentImage* image,
                        AbsOffType unitOffset,
                        SizeType unitSize,
                        UnitType type,
                        VersionType version,
                        const TAllocator& alloc) {
    using TSlotAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<UnitSlot>;
    using TSlots = std::vector<UnitSlot, TSlotAlloc>;
    using TOrderAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<std::size_t>;
    using TByteAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<char>;

    UnitDataStartFinder startFinder{unitOffset};
    TSchema::forUnit(type, version, startFinder);
    const AbsOffType dataStart = startFinder.result;
    const AbsOffType unitEnd = unitOffset + unitSize;

    TSlots slots(TSlotAlloc{alloc});
    UnitSlotCollector<TSlots> collector{image->get(0), dataStart, unitEnd, &slots};
    reflect::UnitFieldsDispatcher<UnitSlotCollector<TSlots>> dispatch{image->get(unitOffset), &collector};
    TSchema::forUnit(type, version, dispatch);
    if (collector.corrupt) {
        return RepackStatus::Corrupt;
    }

    // The slots holding bytes, by where they lie.
    std::vector<std::size_t, TOrderAlloc> held(TOrderAlloc{alloc});
    for (std::size_t i = 0u; i < slots.size(); ++i) {
        if (slots[i].size != 0u) {
            held.push_back(i);
        }
    }
    std::sort(held.begin(), held.end(), [&slots](std::size_t a, std::size_t b) { return slots[a].data < slots[b].data; });
    for (std::size_t k = 1u; k < held.size(); ++k) {
        const UnitSlot& lower = slots[held[k - 1u]];
        if (lower.size > slots[held[k]].data - lower.data) {
            return RepackStatus::Corrupt;
        }
    }

    image->nextUnitGenerations(unitOffset, unitEnd);
    nextGeneration(image);
    // No bytes move where sentinels alone lie off their cursors.
    if (std::any_of(held.begin(), held.end(), [&slots](std::size_t i) { return slots[i].data != slots[i].cursor; })) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        // Read from a copy: a slot's position may be bytes another still holds.
        const std::vector<char, TByteAlloc> before(image->get(dataStart),
                                                   image->get(dataStart) + static_cast<std::size_t>(unitEnd - dataStart),
                                                   TByteAlloc{alloc});
        for (const UnitSlot& slot : slots) {
            if (slot.size != 0u && slot.data != slot.cursor) {
                std::memcpy(image->get(slot.cursor),
                            before.data() + static_cast<std::size_t>(slot.data - dataStart),
                            static_cast<std::size_t>(slot.size));
            }
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }
    for (const UnitSlot& slot : slots) {
        AbsOffType header = slot.header;
        if (header >= dataStart) {
            // A header inside a slot's bytes moved with them.
            const auto above = std::upper_bound(held.begin(), held.end(), header, [&slots](AbsOffType at, std::size_t i) {
                return at < slots[i].data;
            });
            assert(above != held.begin() && "repackUnit: a header outside every slot");
            const UnitSlot& holder = slots[*(above - 1)];
            header = header - holder.data + holder.cursor;
        }
        const auto relOffset = static_cast<RelOffType>(slot.cursor - header);
        std::memcpy(image->get(header), &relOffset, sizeof(relOffset));
    }
    return RepackStatus::Repacked;
}

// Close the gap `evict` leaves between the indices reservation and the
// first unit payload (it decrements numElements but leaves the freed
// sizeof(Index) bytes in place). Schema-independent; part of what makes a
// verbatim save byte-equivalent to writeMergedImage's output.
inline SizeType reclaimIndicesGap(ResidentImage* image) {
    auto* indexTable = indexTableOf(image);
    const auto numEls = indexTable->indices.length();
    const AbsOffType indicesStart =
        sizeof(ImageHeader) + offsetof(IndexTable, indices) + static_cast<AbsOffType>(indexTable->indices.relOffset);
    const AbsOffType indicesAlignedEnd =
        indicesStart + aligned<AbsOffType>(static_cast<AbsOffType>(numEls) * sizeof(Index), N2IO_DEFAULT_ALIGNMENT);

    AbsOffType firstUnitOff = image->size();
    for (const auto& idx : *indexTable) {
        const auto off = idx.offset(image->get(0));
        if (off < firstUnitOff) {
            firstUnitOff = off;
        }
    }

    if (firstUnitOff <= indicesAlignedEnd) {
        return 0u;
    }

    const AbsOffType deadBytes = firstUnitOff - indicesAlignedEnd;
    impl::deleteUnitBytes(image, indicesAlignedEnd, static_cast<SizeType>(deadBytes));
    // Every entry was re-pointed and none is marked: a compact behind an
    // evict, with no clean, must leave a manifest the Hash gate passes.
    refreshManifestHash(image);
    return static_cast<SizeType>(deadBytes);
}

}  // namespace impl

template<class TSchema, class TAllocator>
CompactResult compact(ResidentImage* image, const TAllocator& alloc);

// The manifest head holds a byte that is not zero or its entries lie off the
// aligned head, or a Ready unit TSchema declares holds a byte no field
// occupies that is not zero, a slot off its declared-order position, or bytes
// behind its last slot: what compact's manifest and per-unit scans act
// on, read without writing, so an immutable backing answers too; false
// on an image holding no manifest. SlotMap tail trims and the gap behind the
// entries are not read.
template<class TSchema>
bool hasNonZeroPadding(const ResidentImage* image) {
    if (!validation::hasValidIndexLength(image)) {
        return false;
    }
    const char* const base = image->get(0);
    // The const_casts are sound because a scan that is not zeroing only reads.
    impl::PaddingScan head{false};
    head.manifest(const_cast<char*>(base));
    if (head.nonZero || head.deviant) {
        return true;
    }
    const auto* indexTable = indexTableOf(base);
    const auto* const backing = static_cast<const ImageImpl*>(image);
    for (LengthType i = 0; i < indexTable->indices.length(); ++i) {
        const auto& idx = indexTable->indices[i];
        const CapturedUnit captured = backing->captureUnit(i);
        const char* const unitBytes = captured.bytes;
        if (captured.status != UnitStatus::Ready || unitBytes == nullptr) {
            continue;
        }
        impl::PaddingScanDispatch padding{const_cast<char*>(unitBytes), false, false, false, nullptr};
        TSchema::forUnit(idx.type, idx.version, padding);
        N2IO_IGNORE_USELESS_CAST_PUSH
        const char* unitEnd = unitBytes + static_cast<std::size_t>(idx.size);
        N2IO_IGNORE_USELESS_CAST_POP
        // A canonical unit ends at `unitEnd`: asked first, it costs one compare.
        if (padding.nonZero || padding.deviant || (padding.end != unitEnd && padding.end != nullptr)) {
            return true;
        }
    }
    return false;
}

namespace impl {

// Clean the in-memory image so a subsequent `validate(Hash)` passes without
// a reload AND a verbatim write produces clean bytes: compact, recompute
// each Dirty entry's hash, stamp each entry's declared bits from TSchema's
// query of it, strip runtime-only flags, zero every entry's reserved bytes,
// recompute manifestHash.
// Every handle over a unit it re-hashes is retired - the unit's cell
// advances whole and the image's generation with it, so neither a gate nor
// a cached base answers: a handle marks its unit Dirty where it is made,
// never at a write, so one made before the hash would write the unit beside
// it unmarked. A unit compact itself marked is re-hashed as one a handle
// marked is, its handles retired though nobody wrote. Whatever compact
// refuses is left as it is.
template<class TSchema, class TAllocator>
CleanResult clean(ResidentImage* image, const TAllocator& alloc) {
    CleanResult result{0u};
    if (compact<TSchema>(image, alloc).status != CompactStatus::Compacted) {
        return result;
    }

    auto* indexTable = indexTableOf(image);
    const auto imageExtent = image->size();
    (void)imageExtent;  // referenced only inside the assert
    // The bytes of the Dirty entries walked last in a row, none while
    // empty: one ranged advance retires the units of a span, each whole.
    AbsOffType spanStart = 0u;
    AbsOffType spanEnd = 0u;
    bool rehashed = false;
    IndexQuery query{indexTable};
    for (auto& idx : *indexTable) {
        const auto unitOff = idx.offset(image->get(0));
        assert(idx.size <= imageExtent && unitOff + idx.size <= imageExtent &&
               "clean: Index entry references bytes outside the image extent");
        // The load gate rejects size-0 entries and no edit shrinks a unit
        // past its struct prefix.
        assert(idx.size != 0u && "clean: zero-size Index entry - upstream invariant broken");
        const FlagsType declared = query.of<TSchema>(idx).flags & kDeclaredFlagsMask;
        if ((idx.flags & flags::Dirty) != 0u) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            const HashType hash = fnv1a64qword(image->get(unitOff), static_cast<std::size_t>(idx.size));
            N2IO_IGNORE_USELESS_CAST_POP
            if (hash != idx.hash && (declared & flags::Derived) == 0u) {
                ++result.numChangedUnits;
            }
            idx.hash = hash;
            if (spanStart == spanEnd) {
                spanStart = unitOff;
            }
            spanEnd = unitOff + idx.size;
            rehashed = true;
        } else {
            if (spanStart != spanEnd) {
                image->nextUnitGenerations(spanStart, spanEnd);
                spanStart = spanEnd;
            }
        }
        idx.flags = (idx.flags & ~(kRuntimeFlagsMask | kDeclaredFlagsMask)) | declared;
        std::memset(idx.reserved, 0, sizeof(idx.reserved));
    }
    if (spanStart != spanEnd) {
        image->nextUnitGenerations(spanStart, spanEnd);
    }
    if (rehashed) {
        nextGeneration(image);
    }
    refreshManifestHash(image);
    return result;
}

// The walk behind compact's gates, over a Mutable image holding a manifest.
// A body of its own by measurement: with the gates in it gcc-11 emits the
// per-unit scan and the indices-gap step out of line. Its tallies are
// locals by measurement too: counted through the result, clang-14 spends
// an instruction more per index entry.
template<class TSchema, class TAllocator>
CompactResult compactUnits(ResidentImage* image, const TAllocator& alloc) {
    const impl::OperationScope scope{image};
    SizeType reclaimed = 0u;
    LengthType corruptUnits = 0u;
    LengthType undeclaredUnits = 0u;

    reclaimed += impl::reclaimIndicesGap(image);
    // A load carries the stream's manifest head; entries off the aligned head
    // - only a write into the store lays them so - leave it as it is.
    {
        impl::PaddingScan head{true};
        head.manifest(image->get(0));
        if (head.nonZero) {
            refreshManifestHash(image);
        }
    }

    // Per unit: the scan judges without writing, so the layout step refuses
    // a unit before a step behind it writes; then the declared-order
    // layout, the zero pass, what lies behind the last slot - after
    // `OptionalProxy<T>::clear` idx.size still includes the bytes the
    // cleared Pointer addressed - and, the unit canonical but for them, the
    // SlotMap tail trims.
    {
        using TTrimAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<impl::SlotMapTrim>;
        using TPendingTrims = std::vector<impl::SlotMapTrim, TTrimAlloc>;
        TPendingTrims pending(TTrimAlloc{alloc});
        auto* indexTable = indexTableOf(image);
        for (LengthType i = 0; i < indexTable->indices.length(); ++i) {
            auto& idx = indexTable->indices[i];
            const auto unitOffset = idx.offset(image->get(0));
            char* unitBytes = image->get(unitOffset);

            impl::PaddingScanDispatch padding{unitBytes, false, false, false, nullptr};
            TSchema::forUnit(idx.type, idx.version, padding);
            if (padding.end == nullptr) {
                ++undeclaredUnits;
                continue;
            }
            if (padding.deviant) {
                if (impl::repackUnit<TSchema>(image, unitOffset, idx.size, idx.type, idx.version, alloc) ==
                    impl::RepackStatus::Corrupt) {
                    ++corruptUnits;
                    continue;
                }
                idx.flags |= flags::Dirty;
            }
            if (padding.deviant || padding.nonZero) {
                padding = impl::PaddingScanDispatch{unitBytes, true, false, false, nullptr};
                TSchema::forUnit(idx.type, idx.version, padding);
                assert(!padding.deviant && "compact: a slot off its cursor behind the declared-order layout");
                if (padding.nonZero) {
                    idx.flags |= flags::Dirty;
                }
            }

            N2IO_IGNORE_USELESS_CAST_PUSH
            const auto liveEnd = unitOffset + static_cast<AbsOffType>(padding.end - unitBytes);
            const auto currentUnitEnd = unitOffset + static_cast<AbsOffType>(idx.size);
            N2IO_IGNORE_USELESS_CAST_POP
            // `idx` dangles once the splice reallocates the byte store.
            const UnitType type = idx.type;
            const VersionType version = idx.version;
            if (liveEnd < currentUnitEnd) {
                const auto slack = currentUnitEnd - liveEnd;
                assert(slack <= static_cast<AbsOffType>(std::numeric_limits<RelOffType>::max()) &&
                       "compact: slack overflows RelOffType");
                const SizeType preSpliceSize = idx.size;
                // Orphan reclaim affects the unit whole.
                image->nextUnitGenerations(unitOffset, currentUnitEnd);
                impl::deleteUnitBytes(image, liveEnd, static_cast<SizeType>(slack));
                indexTable = indexTableOf(image);
                indexTable->indices[i].size = preSpliceSize - static_cast<SizeType>(slack);
                // Stored hash is stale. (SlotMap trims are marked via
                // Image::resize; the indices gap lives under manifestHash.)
                indexTable->indices[i].flags |= flags::Dirty;
                reclaimed += static_cast<SizeType>(slack);
            }

            pending.clear();
            impl::SlotMapTailTrimmer<TPendingTrims> trimmer{image, &pending};
            reflect::UnitFieldsDispatcher<impl::SlotMapTailTrimmer<TPendingTrims>> dispatch{image->get(unitOffset), &trimmer};
            TSchema::forUnit(type, version, dispatch);
            if (pending.empty()) {
                continue;
            }
            const auto sizeBefore = image->size();
            for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
                const LengthType trimmedLength = it->newLength;
                // Off: directory trims are engine maintenance - the On
                // dispatchers refuse user edits rooted in ordinalToSlot. A
                // shrink of a resident directory cannot refuse; a refusal is
                // a defect (guard), not handled data flow.
                const bool trimmed = image->resize(it->mapAbsOff, &trimmedLength, LengthType{1u}, Propagation::Off).applied;
                assert(trimmed && "compact: slot-map directory trim refused");
                N2IO_UNUSED(trimmed);
            }
            indexTable = indexTableOf(image);  // the cascade may have resized the image
            reclaimed += sizeBefore - image->size();
#ifndef NDEBUG
            // Guard: a trim leaves its unit canonical, so no step in front
            // of it runs again.
            unitBytes = image->get(unitOffset);
            padding = impl::PaddingScanDispatch{unitBytes, false, false, false, nullptr};
            TSchema::forUnit(type, version, padding);
            N2IO_IGNORE_USELESS_CAST_PUSH
            assert(!padding.deviant && !padding.nonZero &&
                   padding.end == unitBytes + static_cast<std::size_t>(indexTable->indices[i].size) &&
                   "compact: a slot-map directory trim left its unit other than canonical");
            N2IO_IGNORE_USELESS_CAST_POP
#endif
        }
    }

    return CompactResult{CompactStatus::Compacted, reclaimed, corruptUnits, undeclaredUnits};
}

}  // namespace impl

template<class TSchema, class TAllocator>
CompactResult compact(ResidentImage* image, const TAllocator& alloc) {
    // The memmove into non-const get() null-derefs on ReadOnly and would
    // corrupt Streaming's manifest.
    if ((image->traits() & traits::Mutable) == 0u) {
        return CompactResult{CompactStatus::NotMutable, 0u, 0u, 0u};
    }
    if (!validation::hasValidIndexLength(image)) {
        return CompactResult{CompactStatus::Uninitialized, 0u, 0u, 0u};
    }
    return impl::compactUnits<TSchema>(image, alloc);
}

}  // namespace n2io
