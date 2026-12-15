// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Buffer.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Insert.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/QualifiedUnitKey.h"
#include "n2io/Reflection.h"
#include "n2io/Region.h"
#include "n2io/Schema.h"
#include "n2io/Types.h"
#include "n2io/UnitSplice.h"
#include "n2io/Utils.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace impl {

// `applied` true means the operation located its target AND completed;
// refusals after a successful locate report false with nothing mutated.
// `shiftDelta` is the net byte shift commitUnitDelta reconciles.
struct EditResult {
    bool applied;
    RelOffType shiftDelta;
    // The pipeline already ran commitUnitDelta. Pipelines whose slot-map
    // maintenance can GROW the paged ordinalToSlot (assign/adopt) must
    // commit BEFORE the maintenance runs: the growth re-enters
    // image->resize, which resolves its target through the IndexTable, and
    // freshly grown payload does not resolve until the enclosing edit's
    // delta is on the books. Outer commit sites skip a committed result.
    bool committed;

    EditResult() :
        applied(false),
        shiftDelta(0),
        committed(false) {
    }

    EditResult(bool applied_, RelOffType shiftDelta_, bool committed_ = false) :
        applied(applied_),
        shiftDelta(shiftDelta_),
        committed(committed_) {
    }
};

// The target is a SlotMap's `ids` (the one Array<PersistentId> a SlotMap
// owns): the sibling directory and the table's space. A cell is written or
// repointed for an id in that space alone - the same test the keyed lookup
// applies - so an id outside it (the un-assigned zero id included) never
// gains a cell. The cell of its ordinal may still name its slot under the
// table's ObjectType - bytes of another author, which the layout gate
// admits by ordinal - and is tombstoned when that slot leaves, or when the
// repointing walk reaches the id and the cell does not lead to the own id
// of the ordinal: an applied verb never leaves a cell naming a slot of
// another ordinal. Unmatched for every other column, where every slot-map
// step is dead.
struct SlotMapContext {
    bool matched;
    AbsOffType ordinalToSlotAbsOffset;
    IdSpace space;

    SlotMapContext() :
        matched(false),
        ordinalToSlotAbsOffset(0),
        space() {
    }
};

// Pure locator: snapshots the CURRENT layout of the Array at `targetOffset`.
// Applied/refused tracking and new-size arithmetic live with the pipelines.
struct ColumnLocator : reflect::Walker<ColumnLocator> {
    Image* image;
    // Resolved once: this walk only reads offsets, so offsetOf() subtracts
    // against it instead of paying a virtual get(0) per visited field.
    const char* base;
    AbsOffType targetOffset;

    bool found;
    AbsOffType arrayAbsOffset;
    AbsOffType dataAbsOffset;
    SizeType alignedSize;             // aligned(length * elementSize)
    AbsOffType numElementsAbsOffset;  // re-resolved at commit: the store may relocate in between
    LengthType length;
    // The unaligned element boundary (dataAbsOffset + length * elementSize)
    // is LayoutInitializer's correct rangeStart when sizeof(U) is not a
    // multiple of N2IO_DEFAULT_ALIGNMENT: a new element straddling the old
    // aligned-region padding has fields BEFORE the aligned boundary that
    // still need declared-order init. The aligned boundary governs the
    // byte-shift mechanics.
    SizeType elementSize;
    LengthType maxLength;  // maxArrayLength<U>() - the byte-sizing gate's ceiling
    // reflect::HasOwnedOffsets<U>: false means a grow's new bytes hold no
    // Array/Pointer structs and the LayoutInitializer walk is skipped.
    bool elementNeedsLayoutInit;
    SlotMapContext slotMap;

    ColumnLocator(Image* image_, AbsOffType targetOffset_) :
        image(image_),
        base(image_ != nullptr ? image_->get(0) : nullptr),
        targetOffset(targetOffset_),
        found(false),
        arrayAbsOffset(0),
        dataAbsOffset(0),
        alignedSize(0),
        numElementsAbsOffset(0),
        length(0),
        elementSize(0),
        maxLength(0),
        elementNeedsLayoutInit(false),
        slotMap() {
    }

    using reflect::Walker<ColumnLocator>::operator();

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        locate(array, owner);
    }

    // Walker's SlotMap drill passes the SlotMap as Owner; partial ordering
    // picks this overload for its `ids` by constraining both element type
    // and Owner.
    template<std::uint16_t OTV>
    void operator()(const char* /*name*/, Array<PersistentId>& array, SlotMap<OTV>& owner) {
        if (!found && offsetOf(base, array) == targetOffset) {
            slotMap.matched = true;
            slotMap.ordinalToSlotAbsOffset = offsetOf(base, owner.ordinalToSlot);
            slotMap.space = impl::captureSpace(image, ObjectType{OTV});
        }
        locate(array, owner);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (found || pointer.isNull()) {
            return;
        }
        if (offsetOf(base, pointer) + static_cast<AbsOffType>(pointer.relOffset) <= targetOffset) {
            reflect::descendPointer(*this, pointer, owner);
        }
    }

private:
    // Ancestor-only descent (the OffsetShifter rule): a nested target sits
    // inside its ancestors' data, so a field whose data begins past the
    // target cannot hold it, and nothing past the target is visited once
    // it is found.
    template<typename U, class Owner>
    void locate(Array<U>& array, Owner& owner) {
        if (found) {
            return;
        }
        const auto abs = offsetOf(base, array);
        if (abs == targetOffset) {
            found = true;
            arrayAbsOffset = abs;
            dataAbsOffset = abs + static_cast<AbsOffType>(array.relOffset);
            elementSize = sizeOf<U>();
            maxLength = maxArrayLength<U>();
            alignedSize = aligned<SizeType>(array.length() * elementSize, N2IO_DEFAULT_ALIGNMENT);
            numElementsAbsOffset = offsetOf(base, array.numElements);
            length = array.length();
            elementNeedsLayoutInit = reflect::HasOwnedOffsets<U>::value;
            // numElements is NOT updated here: the tombstone step reads the
            // old slots first.
            return;
        }
        if (abs + static_cast<AbsOffType>(array.relOffset) <= targetOffset) {
            reflect::descendArray(*this, array, owner);
        }
    }
};

// Where a header sits in its unit's TYPE: the introspection path's
// components (Member, Index, Indirection) from the unit down to the header,
// held by value, a Member identified by its offset within its owner
// (structural, unique by construction - no reliance on descriptor names),
// an Index by its subscript where the subscript is declared (a native-array
// row) and by 0 where it is a runtime position (an Array element: the same
// column at any row). Two headers of one (type, version) family with equal
// declared paths are the same column at any row, which is what the
// cross-unit forms need to know (a nested header's unit-relative offset
// lands on unrelated bytes in a differently shaped sibling). Sized by the
// unit's declared depth (one slot at least, for a unit without headers), so
// no path overflows.
template<std::size_t Capacity>
struct DeclaredPath {
    static const std::size_t kCapacity = Capacity + (Capacity == 0 ? 1u : 0u);

    PathComponentType types[kCapacity];
    std::size_t offsets[kCapacity];  // Member components; 0 otherwise
    std::size_t depth;

    DeclaredPath() :
        types(),
        offsets(),
        depth(0u) {
    }

    bool operator==(const DeclaredPath& other) const {
        if (depth != other.depth) {
            return false;
        }
        for (std::size_t i = 0; i < depth; ++i) {
            if (types[i] != other.types[i] || offsets[i] != other.offsets[i]) {
                return false;
            }
        }
        return true;
    }
};

template<class TUnit>
struct ColumnPathLocator : reflect::Walker<ColumnPathLocator<TUnit>> {
    typedef DeclaredPath<reflect::DeclaredDepthOf<TUnit>::value> Path;

    const char* base;
    AbsOffType targetOffset;
    bool found;
    Path path;    // the target's path once found
    Path cursor;  // the path of the field being visited

    ColumnPathLocator(const Image* image_, AbsOffType targetOffset_) :
        base(image_ != nullptr ? image_->get(0) : nullptr),
        targetOffset(targetOffset_),
        found(false),
        path(),
        cursor() {
    }

    using reflect::Walker<ColumnPathLocator<TUnit>>::operator();

    // The target header is an Array: its path is the cursor at its own frame.
    template<typename TField, class Owner>
    void enter(const char* /*name*/, TField& field, Owner& owner, reflect::Descent descent, std::size_t subscript) {
        assert(cursor.depth < Path::kCapacity && "a field walk entered more headers than the unit declares");
        cursor.types[cursor.depth] = descent == reflect::Descent::Member   ? PathComponentType::Member
                                     : descent == reflect::Descent::Target ? PathComponentType::Indirection
                                                                           : PathComponentType::Index;
        cursor.offsets[cursor.depth] =
            descent == reflect::Descent::Member
                ? static_cast<std::size_t>(reinterpret_cast<const char*>(&field) - reinterpret_cast<const char*>(&owner))
            : descent == reflect::Descent::Row ? subscript
                                               : 0u;
        ++cursor.depth;
        locate(field, std::integral_constant<bool, reflect::IsArray<TField>::value>{});
    }

    void leave() {
        --cursor.depth;
    }

private:
    template<typename TField>
    void locate(TField& array, std::true_type /*an Array header*/) {
        if (!found && offsetOf(base, array) == targetOffset) {
            found = true;
            path = cursor;
        }
    }

    template<typename TField>
    void locate(TField& /*field*/, std::false_type) {
    }
};

// Does any element a shrink drops ([newLength, oldLength)) own payload - a
// non-empty nested Array or non-null nested Pointer at any depth? Without
// dropped payload a shrink is a pure slot-slack delete; with it the region
// rebuild reclaims the payloads by not copying them. Pointers are ignored
// when `countPointers` is false (IndexTable: Index::ptr is cross-unit).
struct DroppedPayloadDetector : reflect::Walker<DroppedPayloadDetector> {
    const char* base;
    AbsOffType targetOffset;
    LengthType newLength;
    bool countPointers;
    bool found;
    bool recording;  // inside a dropped element's subtree

    DroppedPayloadDetector(const char* base_, AbsOffType targetOffset_, LengthType newLength_, bool countPointers_) :
        base(base_),
        targetOffset(targetOffset_),
        newLength(newLength_),
        countPointers(countPointers_),
        found(false),
        recording(false) {
    }

    using reflect::Walker<DroppedPayloadDetector>::operator();

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        if (found) {
            return;
        }
        if (recording) {
            if (array.length() > 0u) {
                found = true;
            }
            return;
        }
        if (offsetOf(base, array) == targetOffset) {
            recording = true;
            N2IO_IGNORE_USELESS_CAST_PUSH
            for (auto k = newLength; k < array.length() && !found; ++k) {
                reflect::visitElement(*this, array[k], owner, static_cast<std::size_t>(k));
            }
            N2IO_IGNORE_USELESS_CAST_POP
            recording = false;
            return;
        }
        reflect::descendArray(*this, array, owner);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (found) {
            return;
        }
        if (recording) {
            if (countPointers && !pointer.isNull()) {
                found = true;
            }
            return;
        }
        reflect::descendPointer(*this, pointer, owner);
    }
};

// WHAT differs between the canonical before and after: one sibling offset
// patch, one splice of the minimal affected range, and local canonicality
// repair where the spliced content is trivial. The executor is the only
// code that mutates.
struct ResizePlan {
    // Sibling patch (OffsetShifter): fields outside the affected range
    // whose data crosses `shiftRangeStart` re-offset by `shiftDelta`.
    AbsOffType shiftRangeStart;
    RelOffType shiftDelta;
    bool shiftDescendTarget;

    // Splice: [rangeStart, rangeStart + oldSize) becomes newSize bytes.
    // Trivial content is one applyShift; built content lays the canonical
    // region into a workspace first (RegionPass).
    AbsOffType rangeStart;
    SizeType oldSize;
    SizeType newSize;
    bool buildContent;

    // Repair for trivial splices (a built region is canonical by
    // construction): zero stale bytes, then sentinel-init new interiors.
    // A range is empty when start >= end.
    AbsOffType zeroStart;
    AbsOffType zeroEnd;
    AbsOffType initStart;
    AbsOffType initEnd;
};

// Cross-struct pointers (Index::ptr) must never be chased by intra-struct
// machinery: dropped entries do not own their targets, offset patching
// must not descend through them, and the region rebuild (which lays
// pointer targets as intra-region blocks) must never run. Containers opt
// out by trait instead of the engine special-casing their type identity.
template<typename T>
struct ResizeTraits {
    static const bool hasCrossStructPointers = false;
};

template<>
struct ResizeTraits<IndexTable> {
    static const bool hasCrossStructPointers = true;
};

// Tail edit: before and after share everything except the slot's aligned
// tail. The aligned boundaries drive the byte-shift mechanics; the
// unaligned element ends drive the repair ranges, since with an
// element size not a multiple of N2IO_DEFAULT_ALIGNMENT new/dropped
// elements straddle the aligned padding.
inline ResizePlan planTailEdit(const ColumnLocator& column, LengthType newLength, bool descendTarget) {
    // Byte arithmetic is safe by the caller's maxArrayLength gate.
    const auto newAlignedSize = aligned<SizeType>(newLength * column.elementSize, N2IO_DEFAULT_ALIGNMENT);
    const auto alignedDelta = static_cast<RelOffType>(newAlignedSize) - static_cast<RelOffType>(column.alignedSize);
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto oldElemEnd = column.dataAbsOffset + column.length * column.elementSize;
    const auto newElemEnd = column.dataAbsOffset + newLength * column.elementSize;
    const auto oldAlignedEnd = column.dataAbsOffset + static_cast<AbsOffType>(column.alignedSize);
    const auto newAlignedEnd = column.dataAbsOffset + static_cast<AbsOffType>(newAlignedSize);
    N2IO_IGNORE_USELESS_CAST_POP
    ResizePlan plan{};
    plan.shiftRangeStart = oldAlignedEnd;
    plan.shiftDelta = alignedDelta;
    plan.shiftDescendTarget = descendTarget;
    if (alignedDelta > 0) {
        plan.rangeStart = oldAlignedEnd;
        plan.newSize = static_cast<SizeType>(alignedDelta);
        // The splice zeroes [oldAligned, newAligned); the bytes between the
        // unaligned old-element end and the old aligned boundary survive
        // and can carry stale headers from a previously-larger length.
        plan.zeroStart = oldElemEnd;
        plan.zeroEnd = oldAlignedEnd;
        if (column.elementNeedsLayoutInit) {
            plan.initStart = oldElemEnd;
            plan.initEnd = newAlignedEnd;
        }
    } else if (alignedDelta < 0) {
        // Canonical-bytes contract: the dropped elements' bytes stranded
        // inside the retained slot's padding are zeroed, so identical
        // content saves identical bytes.
        plan.rangeStart = newAlignedEnd;
        plan.oldSize = static_cast<SizeType>(-alignedDelta);
        plan.zeroStart = newElemEnd;
        plan.zeroEnd = newAlignedEnd;
    } else if (newLength > column.length) {
        // Same-bucket grow: the new elements occupy former padding that may
        // carry stale headers; LayoutInitializer resets relOffsets but NOT
        // numElements, hence the zero pass first.
        plan.zeroStart = oldElemEnd;
        plan.zeroEnd = newElemEnd;
        if (column.elementNeedsLayoutInit) {
            plan.initStart = oldElemEnd;
            plan.initEnd = newElemEnd;
        }
    } else if (newLength < column.length) {
        // Same-bucket shrink: canonical-bytes contract.
        plan.zeroStart = newElemEnd;
        plan.zeroEnd = newAlignedEnd;
    }
    return plan;
}

// The affected range is the target's whole subtree region [dataAbsOffset,
// boundary); a built region is canonical by construction, so no repair
// ranges.
inline ResizePlan planRegionRebuild(AbsOffType dataAbsOffset, AbsOffType boundary, SizeType newRegionSize) {
    ResizePlan plan{};
    plan.buildContent = true;
    plan.rangeStart = dataAbsOffset;
    plan.oldSize = boundary - dataAbsOffset;
    plan.newSize = newRegionSize;
    plan.shiftRangeStart = dataAbsOffset + plan.oldSize;
    plan.shiftDelta = static_cast<RelOffType>(plan.newSize) - static_cast<RelOffType>(plan.oldSize);
    plan.shiftDescendTarget = false;
    return plan;
}

// Post-edit Index bookkeeping: re-point later units' Index::ptr and adjust
// the edited unit's Index::size; every per-unit generation was validated by
// the byte movers and nextOwningUnitGeneration - the authoring contract on
// the hot resize path. The IndexTable's own resize is the exception: its
// mover could not search the mid-growth table, so every unit (all sit
// behind the table) is validated here, with the slot delta already spliced
// and before the ptr patch - in pre-edit offsets, through the pre-edit
// store end.
inline void commitUnitDelta(ResidentImage* image, AbsOffType targetOffset, RelOffType alignedDelta) {
    auto* indexTable = indexTableOf(image);
    if (targetOffset < impl::manifestEnd(image->get(0))) {
        image->nextUnitGenerations(targetOffset, static_cast<AbsOffType>(static_cast<RelOffType>(image->size()) - alignedDelta));
    }
    indexTable->shiftIndicesAfter(targetOffset, alignedDelta, image->get(0));
    auto* index = indexTable->get(targetOffset, image->get(0));
    if (index != nullptr) {
        assert((alignedDelta >= 0 || static_cast<SizeType>(-alignedDelta) <= index->size) &&
               "Unit size underflow: propagation alignedDelta exceeds current Unit size on shrink");
        assert((alignedDelta <= 0 || static_cast<SizeType>(alignedDelta) <= std::numeric_limits<SizeType>::max() - index->size) &&
               "Unit size overflow: propagation alignedDelta would push size past SizeType::max on grow");
        index->size = static_cast<SizeType>(static_cast<RelOffType>(index->size) + alignedDelta);
    }
}

// [from, to): the bytes an edit relocates or drops AHEAD of the shift the
// byte movers (applyShift, executeRegionRebuild) validate themselves - the
// first relocated entry, the dropped tail, the re-laid region - in the
// unit's pre-edit offsets; both advances merge under the operation. An
// empty range advances nothing. Existing cells only: never an allocation
// past the edit's reservation.
inline void nextOwningUnitGeneration(Image* image, AbsOffType from, AbsOffType to) {
    if (from < to) {
        image->nextUnitGenerations(from, to);
    }
}

// Paged ordinal->slot write-side resolution. `slotMapEntryIfMapped` never
// grows; `slotMapEnsureEntry` grows the page table and/or the ordinal's
// page (fresh pages fill with kInvalidSlot) through the re-entrant
// image->resize the maintenance contract sanctions (Propagation::Off,
// own-array only). Growth refusal returns null - unreachable under the
// preflight contract, surfaced by the callers' defensive breaks.
inline LengthType* slotMapEntryIfMapped(Image* image, AbsOffType mapAbsOffset, std::uint32_t ord) {
    auto* outer = reinterpret_cast<Array<Array<LengthType>>*>(image->get(mapAbsOffset));
    const auto pageIndex = static_cast<LengthType>(ord >> kSlotMapPageBits);
    if (pageIndex >= outer->length()) {
        return nullptr;
    }
    auto& page = outer->data()[pageIndex];
    const auto entryIndex = static_cast<LengthType>(ord & kSlotMapPageMask);
    if (entryIndex >= page.length()) {
        return nullptr;
    }
    return page.data() + entryIndex;
}

inline LengthType* slotMapEnsureEntry(Image* image, AbsOffType mapAbsOffset, std::uint32_t ord) {
    const auto pageIndex = static_cast<LengthType>(ord >> kSlotMapPageBits);
    const auto entryIndex = static_cast<LengthType>(ord & kSlotMapPageMask);
    {
        auto* outer = reinterpret_cast<Array<Array<LengthType>>*>(image->get(mapAbsOffset));
        if (outer->length() <= pageIndex) {
            const LengthType grownPages = pageIndex + 1u;
            N2IO_UNUSED(image->resize(mapAbsOffset, &grownPages, LengthType{1u}, Propagation::Off));
        }
    }
    auto* outer = reinterpret_cast<Array<Array<LengthType>>*>(image->get(mapAbsOffset));
    if (outer->length() <= pageIndex) {
        return nullptr;
    }
    // The page struct's position is only stable until the next resize.
    const auto pageAbs = offsetOf(image, outer->data()[pageIndex]);
    if (reinterpret_cast<Array<LengthType>*>(image->get(pageAbs))->length() <= entryIndex) {
        // Geometric growth from the quantum, clamped to the span; compact
        // trims the tail slack back to the last live entry.
        const auto oldLength = reinterpret_cast<Array<LengthType>*>(image->get(pageAbs))->length();
        LengthType grown = oldLength < kSlotMapPageQuantum ? kSlotMapPageQuantum : oldLength * 2u;
        if (grown < entryIndex + 1u) {
            grown = entryIndex + 1u;
        }
        if (grown > kSlotMapPageSpan) {
            grown = kSlotMapPageSpan;
        }
        N2IO_UNUSED(image->resize(pageAbs, &grown, LengthType{1u}, Propagation::Off));
        auto* page = reinterpret_cast<Array<LengthType>*>(image->get(pageAbs));
        if (page->length() <= entryIndex) {
            return nullptr;
        }
        for (LengthType i = oldLength; i < page->length(); ++i) {
            page->data()[i] = kInvalidSlot;
        }
    }
    return reinterpret_cast<Array<LengthType>*>(image->get(pageAbs))->data() + entryIndex;
}

template<class TStruct, class TVisitor>
inline void walkContaining(Image* image, AbsOffType containingOffset, TVisitor& visitor);

// The once-per-unit directory read: every slot map of the unit, each
// against its own ids column.
struct UnownedDirectorySweeper : reflect::Walker<UnownedDirectorySweeper> {
    Image* image;

    explicit UnownedDirectorySweeper(Image* image_) :
        image(image_) {
    }

    using reflect::Walker<UnownedDirectorySweeper>::operator();

    template<std::uint16_t OTV, class Owner>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, Owner& /*owner*/) {
        const auto length = slotMap.ids.length();
        const PersistentId* ids = length > 0u ? slotMap.ids.data() : nullptr;
        const IdSpace space = impl::captureSpace(image, ObjectType{OTV});
        auto& outer = slotMap.ordinalToSlot;
        for (LengthType p = 0; p < outer.length(); ++p) {
            auto& page = outer.data()[p];
            for (LengthType i = 0; i < page.length(); ++i) {
                const LengthType slot = page.data()[i];
                if (slot == kInvalidSlot) {
                    continue;
                }
                const auto ordinal = static_cast<std::uint32_t>((static_cast<std::uint32_t>(p) << kSlotMapPageBits) + i);
                if (slot >= length || ids[slot].space() != space || ids[slot].ordinal() != ordinal) {
                    page.data()[i] = kInvalidSlot;
                }
            }
        }
    }
};

// Slot-map id lifecycle around an edit. Both captured offsets (`ids`
// header, `ordinalToSlot` header) are struct positions inside the unit's
// fixed header region: stable across the splice AND across assign's
// re-entrant page-table/page resizes.
struct SlotMapMaintenance {
    Image* image;
    const SlotMapContext& ctx;
    AbsOffType idsAbsOffset;
    LengthType oldLength;
    LengthType newLength;

    // Resize forms: a grow is an insert of the tail span, a shrink a remove.

    // A partial assignment would leave tail slots un-assigned
    // (PersistentId{0} duplicates).
    bool preflight() const {
        return newLength <= oldLength || preflightInsert(newLength - oldLength);
    }

    void tombstone() const {
        if (newLength < oldLength) {
            tombstoneAt(newLength, oldLength - newLength);
        }
    }

    // Span forms: the caller names the slot span explicitly.

    bool preflightInsert(LengthType numOrdinals) const {
        if (!ctx.matched) {
            return true;
        }
        // Counts past the ordinal-query domain can never be satisfied; the
        // narrowing cast would wrap them into a lying preflight.
        if (numOrdinals > static_cast<LengthType>(std::numeric_limits<std::uint32_t>::max())) {
            return false;
        }
        return impl::hasNextOrdinals(image, ctx.space.objectType(), static_cast<std::uint32_t>(numOrdinals));
    }

    // Pre-mutation: the victims' ids must still be readable.
    void tombstoneAt(LengthType slot, LengthType numSlots) const {
        if (!ctx.matched) {
            return;
        }
        auto* ids = reinterpret_cast<Array<PersistentId>*>(image->get(idsAbsOffset));
        for (auto victim = slot; victim < slot + numSlots; ++victim) {
            const auto id = ids->data()[victim];
            if (id.objectType() != ctx.space.objectType()) {
                continue;
            }
            auto* entry = slotMapEntryIfMapped(image, ctx.ordinalToSlotAbsOffset, id.ordinal());
            if (entry != nullptr && (id.space() == ctx.space || *entry == victim)) {
                *entry = kInvalidSlot;
            }
        }
    }

    // Post-mutation: one fresh ordinal per slot in [slot, slot + numSlots).
    // Registering may grow the page table and/or its page (re-entrant
    // image->resize). Breaks defensively on exhaustion, which the preflight
    // makes unreachable with contract-honouring hooks.
    void assignAt(LengthType slot, LengthType numSlots) const {
        if (!ctx.matched) {
            return;
        }
        for (auto target = slot; target < slot + numSlots; ++target) {
            const auto ord = nextOrdinal(image, ctx.space.objectType());
            // The ceiling check does not trust the consumer's hook: it
            // bounds the page table (and, jointly with the page-span
            // geometry, every map's worst case).
            if (ord == kInvalidOrdinal || ord > kMaxOrdinal) {
                break;
            }
            auto* entry = slotMapEnsureEntry(image, ctx.ordinalToSlotAbsOffset, ord);
            if (entry == nullptr) {
                break;
            }
            // Nor the hook's freshness: an ordinal still mapped to a live
            // slot would duplicate that identity and steal its resolution.
            if (*entry != kInvalidSlot) {
                break;
            }
            *entry = target;
            auto* ids = reinterpret_cast<Array<PersistentId>*>(image->get(idsAbsOffset));
            ids->data()[target] = ctx.space.id(ord);
        }
    }

    // Post-mutation: register ALREADY-WRITTEN ids (a cross-unit move's
    // foreign-copied span) - assignAt minus the assigning; the ordinals were
    // assigned when the entries were born in their source unit.
    void adoptAt(LengthType slot, LengthType numSlots) const {
        if (!ctx.matched) {
            return;
        }
        for (auto target = slot; target < slot + numSlots; ++target) {
            std::uint32_t ord = 0;
            {
                auto* ids = reinterpret_cast<Array<PersistentId>*>(image->get(idsAbsOffset));
                const auto id = ids->data()[target];
                if (id.space() != ctx.space) {
                    continue;
                }
                ord = id.ordinal();
            }
            // Adopted ordinals come from stored id BYTES: past the ceiling
            // (ungated image; the layout validator rejects such ids) skip
            // rather than grow the page table unboundedly - the entry stays
            // unresolvable by key.
            if (ord > kMaxOrdinal) {
                continue;
            }
            auto* entry = slotMapEnsureEntry(image, ctx.ordinalToSlotAbsOffset, ord);
            if (entry == nullptr) {
                continue;
            }
            *entry = target;
        }
    }

    // Post-mutation: repoint every survivor in [fromSlot, ids.length()).
    void remapSlotsFrom(LengthType fromSlot) const {
        if (!ctx.matched) {
            return;
        }
        auto* ids = reinterpret_cast<Array<PersistentId>*>(image->get(idsAbsOffset));
        for (auto slot = fromSlot; slot < ids->length(); ++slot) {
            const auto id = ids->data()[slot];
            if (id.objectType() != ctx.space.objectType()) {
                continue;
            }
            auto* entry = slotMapEntryIfMapped(image, ctx.ordinalToSlotAbsOffset, id.ordinal());
            if (entry == nullptr) {
                continue;
            }
            if (id.space() == ctx.space) {
                *entry = slot;
                continue;
            }
            const LengthType named = *entry;
            const bool ownsIt =
                named < ids->length() && ids->data()[named].space() == ctx.space && ids->data()[named].ordinal() == id.ordinal();
            if (named != kInvalidSlot && !ownsIt) {
                *entry = kInvalidSlot;
            }
        }
    }

    void assign() const {
        if (newLength > oldLength) {
            assignAt(oldLength, newLength - oldLength);
        }
    }

    // After remapSlotsFrom: a shrink must not let a cell no id owns outlive
    // the slot it names - keyed access consumes cells as raw column
    // indices, and the owned-id maintenance never touches such a cell. One
    // flag per unit, so the read covers every slot map of the unit.
    template<class TStruct>
    void tombstoneUnowned(AbsOffType containingOffset) const {
        if (!ctx.matched || newLength >= oldLength) {
            return;
        }
        auto* entry = indexTableOf(image)->get(idsAbsOffset, image->get(0));
        assert(entry != nullptr && "slot-map maintenance: the shrunk column lies in no unit");
        N2IO_ASSUME_TRUE(entry != nullptr);
        if ((entry->flags & flags::SlotMapsOwned) != 0u) {
            return;
        }
        UnownedDirectorySweeper sweeper{image};
        walkContaining<TStruct>(image, containingOffset, sweeper);
        entry->flags |= flags::SlotMapsOwned;
    }
};

// The allocation boundary: every byte an edit can add is reserved
// (Image::reserve) BEFORE the edit's first header write, so a failing
// allocation propagates with the image intact; the edit never allocates
// elsewhere. Slot-map maintenance follows the content edit through
// re-entrant resizes, so its worst case for `numOrdinals` newly registered
// ordinals is bounded up front: the pages those ordinals can touch, each at
// full span, plus a page table grown to the ordinal ceiling. A capacity
// bound, never bytes written.
inline SizeType slotMapPageBytes() {
    return aligned<SizeType>(kSlotMapPageSpan * sizeOf<LengthType>(), N2IO_DEFAULT_ALIGNMENT);
}

inline SizeType slotMapTableBytes() {
    return aligned<SizeType>(((SizeType{kMaxOrdinal} >> kSlotMapPageBits) + 1u) * sizeOf<Array<LengthType>>(),
                             N2IO_DEFAULT_ALIGNMENT);
}

// Assigned ordinals: the ordinal source hands out consecutive ordinals, so
// `numOrdinals` of them span numOrdinals/page pages plus the two boundary pages.
inline SizeType slotMapGrowthBound(LengthType numOrdinals) {
    const SizeType pages = numOrdinals / kSlotMapPageSpan + 2u;
    return pages * slotMapPageBytes() + slotMapTableBytes();
}

// Adopted ordinals come from stored id BYTES (a cross-unit copy or move's
// source span), so they need not be consecutive: sparse ordinals touch one
// page each. The pages a span can materialise are bounded by its ordinal
// RANGE and by its adopted count, whichever is smaller. `srcIdsDataAbs`
// is the first source id; only ids in the map's space register.
inline SizeType slotMapAdoptGrowthBound(Image* image, AbsOffType srcIdsDataAbs, LengthType numSlots, IdSpace space) {
    if (srcIdsDataAbs == 0 || numSlots == 0u) {
        return 0u;
    }
    const auto* ids = reinterpret_cast<const PersistentId*>(image->get(srcIdsDataAbs));
    std::uint32_t lowest = kMaxOrdinal;
    std::uint32_t highest = 0u;
    LengthType adopted = 0u;
    for (LengthType i = 0; i < numSlots; ++i) {
        const auto ord = ids[i].ordinal();
        if (ids[i].space() != space || ord > kMaxOrdinal) {
            continue;  // adoptAt skips these
        }
        lowest = ord < lowest ? ord : lowest;
        highest = ord > highest ? ord : highest;
        ++adopted;
    }
    if (adopted == 0u) {
        return 0u;
    }
    const SizeType rangePages = SizeType{(highest >> kSlotMapPageBits) - (lowest >> kSlotMapPageBits)} + 1u;
    const SizeType pages = adopted < rangePages ? adopted : rangePages;
    return pages * slotMapPageBytes() + slotMapTableBytes();
}

// Cascade footprints are summed member by member; a sum past the byte
// domain would wrap to a small reservation and silently void the
// whole-operation guarantee, so the accumulation itself is gated.
inline bool accumulateGrowth(SizeType& total, SizeType growth) {
    if (growth > kMaxSlotBytes - total) {
        return false;
    }
    total += growth;
    return true;
}

// Bytes a column's slot grows by - the caller has already gated
// `newLength` against the column's ceiling, so the products cannot wrap.
inline SizeType arraySlotGrowth(LengthType oldLength, LengthType newLength, SizeType elementSize) {
    if (newLength <= oldLength) {
        return 0u;
    }
    return aligned<SizeType>(newLength * elementSize, N2IO_DEFAULT_ALIGNMENT) -
           aligned<SizeType>(oldLength * elementSize, N2IO_DEFAULT_ALIGNMENT);
}

inline bool reserveGrowth(Image* image, SizeType growth) {
    return growth == 0u || image->reserve(image->size() + growth);
}

// Resolved through the image at write time: the reservation and the splice
// may both relocate the byte store after the locator captured the column.
inline void commitLength(Image* image, const ColumnLocator& column, LengthType newLength) {
    *reinterpret_cast<LengthType*>(image->get(column.numElementsAbsOffset)) = newLength;
}

// The bytes ONE member edit opens before it collapses - the leaf slot
// delta, or the rebuilt region's workspace - measured by the very planning
// the edit itself runs (the region measure pass), so a cascade reserves
// its whole footprint before its first member moves a byte. The measured
// region size travels INTO the member edit, which then skips its own
// measure: the cascade measures each region exactly once. Sizes do not
// depend on sibling members' edits, so measuring every member up front is
// sound. `growth` is zero for an edit the verb would refuse; the cascade
// then refuses there.
struct MemberMeasure {
    bool ok;  // false = the member edit would refuse; the cascade refuses before touching any member
    SizeType growth;
    SizeType regionSize;  // rebuild members only; 0 = leaf
};

// A member edit's "no cascade measured this region" value - distinct from
// an empty region, which a cascade measures as 0 when every entry goes.
constexpr SizeType kRegionUnmeasured = std::numeric_limits<SizeType>::max();

// The measure pass of ONE rebuild. The root slot (`rootSlotBytes`) is
// reserved first: the walk is O(newLength), so a count that fits the byte
// domain but not the addressable store must fail at the allocator rather
// than spin - the length gates alone only bound the bytes. Out of line on
// purpose: the verbs' leaf fast paths are layout-sensitive, and this pass
// belongs to their cold rebuild branch.
template<class TStruct>
N2IO_NO_INLINE MemberMeasure measureRegionEdit(Image* image,
                                               AbsOffType containingOffset,
                                               AbsOffType containingEnd,
                                               AbsOffType targetOffset,
                                               LengthType oldLength,
                                               LengthType newLength,
                                               SizeType rootSlotBytes,
                                               const EditSpec& edit) {
    if (!reserveGrowth(image, rootSlotBytes)) {
        return MemberMeasure{false, 0u, 0u};
    }
    RegionPass measurePass{image, targetOffset, newLength, oldLength, nullptr, 0u, 0, /*measure=*/true, edit};
    walkContaining<TStruct>(image, containingOffset, measurePass);
    if (!measurePass.found || !measurePass.ok) {
        return MemberMeasure{false, 0u, 0u};
    }
    // The growth is the rebuild's workspace: the new region plus the gap
    // the tail grows into, the old region sized by its boundary.
    AfterTargetBoundaryFinder boundary{image->get(0), targetOffset, measurePass.dataAbs, containingEnd};
    walkContaining<TStruct>(image, containingOffset, boundary);
    const SizeType size = measurePass.regionSize;
    const SizeType oldSize = boundary.boundary - measurePass.dataAbs;
    return MemberMeasure{true, size + (size > oldSize ? size - oldSize : 0u), size};
}

// The end of the unit at `unitOffset` from the IndexTable; 0 when the
// manifest holds no such unit.
inline AbsOffType unitEndOf(Image* image, AbsOffType unitOffset) {
    const auto* entry = indexTableOf(image)->get(unitOffset, image->get(0));
    return entry == nullptr ? 0u : unitOffset + entry->size;
}

// Where a foreign-sourced insert reads its entries from: the source
// member's data at `srcIndex`.
template<class TStruct>
inline AbsOffType foreignSourceOf(Image* image, AbsOffType srcContainingOffset, AbsOffType srcMemberAbs, LengthType srcIndex) {
    ColumnLocator column{image, srcMemberAbs};
    walkContaining<TStruct>(image, srcContainingOffset, column);
    return column.found ? column.dataAbsOffset + srcIndex * column.elementSize : 0u;
}

// The prepared-region rebuild protocol, shared by resize / insert / remove
// / move whenever content must be rebuilt: measure before ANY mutation,
// patch sibling offsets, open a pre-zeroed workspace past the pre-edit
// end, build the canonical region there while the old range is still
// intact to read from, carry the tail by the net delta, land the region
// over the old range, trim the end. The verbs keep what genuinely differs:
// identity preflight and slot-map choreography, the outer length update,
// tail-edit repair, and their leaf fast paths.

// The physical old region runs to the next live data position outside the
// target's subtree; orphaned pointer-target bytes inside evaporate with the
// rebuild.
template<class TStruct>
inline ResizePlan prepareRegionRebuild(Image* image,
                                       AbsOffType containingOffset,
                                       AbsOffType containingEnd,
                                       AbsOffType targetOffset,
                                       const ColumnLocator& column,
                                       SizeType newRegionSize) {
    AfterTargetBoundaryFinder boundary{image->get(0), targetOffset, column.dataAbsOffset, containingEnd};
    walkContaining<TStruct>(image, containingOffset, boundary);
    assert(boundary.boundary >= column.dataAbsOffset && "region boundary precedes region start");
    return planRegionRebuild(column.dataAbsOffset, boundary.boundary, newRegionSize);
}

// Sibling patch for one prepared plan. A rebuild patches even at zero
// delta: the region may have swallowed trailing slack around an empty
// sentinel (OffsetShifter case 3 re-anchors positionally, delta or not).
// Tail edits at zero delta stay skipped - their affected range is the
// slot itself, which no gate-valid sibling points into.
template<class TStruct>
inline void patchSiblings(Image* image, AbsOffType containingOffset, AbsOffType arrayAbsOffset, const ResizePlan& plan) {
    if (plan.shiftDelta == 0 && !plan.buildContent) {
        return;
    }
    OffsetShifter shifter{image, arrayAbsOffset, plan.shiftRangeStart, plan.shiftDelta, plan.shiftDescendTarget};
    walkContaining<TStruct>(image, containingOffset, shifter);
}

// The bytes a rebuild opens past the pre-edit end: the workspace the
// region is built in, behind the gap the tail grows into.
inline SizeType regionWorkspaceBytes(const ResizePlan& plan) {
    return plan.newSize + (plan.newSize > plan.oldSize ? plan.newSize - plan.oldSize : 0u);
}

// `buildRegion(workspaceAbs)` returns the built size, asserted against the
// measure. Zero side allocations by construction: the workspace opens PAST
// the pre-edit end, behind the gap the tail grows into, so the build reads
// the old region in place, the tail moves once by the net delta (not at
// all when the region keeps its size), the built region lands over the old
// one and the end is trimmed - the store's tail is never carried twice.
template<class TBuildRegion>
inline void executeRegionRebuild(Image* image, const ResizePlan& plan, TBuildRegion buildRegion) {
    using Signed = typename std::make_signed<SizeType>::type;
    const SizeType oldEnd = image->size();
    const AbsOffType tailStart = plan.rangeStart + plan.oldSize;
    const RelOffType delta = static_cast<RelOffType>(plan.newSize) - static_cast<RelOffType>(plan.oldSize);
    const SizeType gap = delta > 0 ? static_cast<SizeType>(delta) : 0u;
    // The tail ends up shifted by the net delta alone, validated before it
    // moves, in pre-edit offsets through the pre-edit image end (a shrink's
    // post-edit end would leave the unit's last bytes unvalidated).
    if (delta != 0) {
        nextOwningUnitGeneration(image, tailStart, oldEnd);
    }
    const AbsOffType workspaceAbs = oldEnd + gap;
    N2IO_IGNORE_USELESS_CAST_PUSH
    image->resize(oldEnd + gap + plan.newSize);
    const SizeType builtSize = buildRegion(workspaceAbs);
    assert(builtSize == plan.newSize && "region build diverged from its measure pass");
    N2IO_UNUSED(builtSize);
    if (delta != 0 && oldEnd > tailStart) {
        std::memmove(image->get(static_cast<AbsOffType>(static_cast<Signed>(tailStart) + delta)),
                     image->get(tailStart),
                     static_cast<std::size_t>(oldEnd - tailStart));
    }
    if (plan.newSize > 0u) {
        std::memmove(image->get(plan.rangeStart), image->get(workspaceAbs), static_cast<std::size_t>(plan.newSize));
    }
    image->resize(static_cast<SizeType>(static_cast<Signed>(oldEnd) + delta));
    N2IO_IGNORE_USELESS_CAST_POP
}

// resizeArrayWithin<TStruct>: every structural edit splices its minimal
// affected byte range into canonical form. Tail edits (single-length grows,
// payload-free shrinks) have small affected ranges with TRIVIAL content;
// batched streams (numLengths > 1) and payload-dropping shrinks affect the
// target's whole subtree region and their content is BUILT (the measure
// pass validates the stream before any mutation). Either way the result is
// the same canonical layout. `containingEnd` is the containing struct's
// payload end - the built-content plan's boundary fallback when the target
// subtree is the last data in the unit.

template<class TStruct>
inline EditResult resizeArrayWithin(Image*, AbsOffType, AbsOffType, AbsOffType, const LengthType*, LengthType);

// Parallel-group cascades, dispatch-facing vocabulary; the engine sits
// after editArrayWithin. One engine serves BOTH group types - the keyed
// table and the keyless anchor group - resolved keyed-first, so a unit
// declaring both dispatches by the target's own membership.

// Outcome of a Propagation::On edit against a unit's parallel group.
enum class PropagationOutcome : std::uint8_t {
    NotTable,  // target is in no parallel group; use the plain edit
    Refused,   // in-group, but the edit cannot run - nothing was mutated
    Applied,   // whole-entry edit ran across every group member
};

// Verdict of a Propagation::On edit against a unit's parallel group, and
// the target's header where the cascade left it - unmoved when NotTable
// or Refused.
struct PropagationResult {
    PropagationOutcome outcome;
    AbsOffType targetOffset;
};

template<class TUnit>
inline PropagationResult propagateEditWithin(ResidentImage*, AbsOffType, AbsOffType, LengthType, LengthType, bool);
template<class TUnit>
inline PropagationResult propagateResizeWithin(ResidentImage*, AbsOffType, AbsOffType, LengthType);
template<class TUnit>
inline PropagationResult propagateMoveWithin(ResidentImage*, AbsOffType, AbsOffType, LengthType, LengthType, LengthType);
template<class TUnit>
inline bool isParallelGroupMember(ResidentImage*, AbsOffType, AbsOffType);
template<class TUnit>
inline bool isSlotMapOrdinalDirectory(ResidentImage*, AbsOffType, AbsOffType);

struct UnitResizeDispatcher;

// The per-unit body of resize<TSchema>. Out of line (not inline) so a schema
// whose unit set overflows one object file can instantiate it explicitly per
// unit and declare those instantiations extern where the dispatcher lives.
template<class TUnit>
void resizeWithin(UnitResizeDispatcher& dispatch);

// resize<TSchema>'s forUnit visitor: a Propagation::On single-length resize
// on a group member becomes the equivalent whole-entry tail edit first.
struct UnitResizeDispatcher {
    ResidentImage* image;
    AbsOffType unitOffset;
    AbsOffType unitEnd;
    AbsOffType targetOffset;
    const LengthType* lengths;
    LengthType numLengths;
    Propagation propagation;
    PropagationResult propagated;
    EditResult result;

    template<class TUnit>
    void operator()() {
        resizeWithin<TUnit>(*this);
    }
};

template<class TUnit>
void resizeWithin(UnitResizeDispatcher& dispatch) {
    if (dispatch.propagation == Propagation::On && dispatch.numLengths == 1u && dispatch.lengths != nullptr) {
        dispatch.propagated =
            propagateResizeWithin<TUnit>(dispatch.image, dispatch.unitOffset, dispatch.targetOffset, dispatch.lengths[0]);
        if (dispatch.propagated.outcome != PropagationOutcome::NotTable) {
            return;
        }
    }
    // A length STREAM never cascades, so an On stream rooted at a
    // parallel-group member would apply while desyncing the parallel
    // lengths. Off streams stay legal: the caller owns consistency.
    if (dispatch.propagation == Propagation::On && dispatch.numLengths > 1u &&
        isParallelGroupMember<TUnit>(dispatch.image, dispatch.unitOffset, dispatch.targetOffset)) {
        dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.targetOffset};
        return;
    }
    if (dispatch.propagation == Propagation::On &&
        isSlotMapOrdinalDirectory<TUnit>(dispatch.image, dispatch.unitOffset, dispatch.targetOffset)) {
        dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.targetOffset};
        return;
    }
    dispatch.result = resizeArrayWithin<TUnit>(dispatch.image,
                                               dispatch.unitOffset,
                                               dispatch.unitEnd,
                                               dispatch.targetOffset,
                                               dispatch.lengths,
                                               dispatch.numLengths);
}

// Re-fetch the containing struct fresh on every walk: any prior structural
// step can reallocate the image bytes, staling raw pointers.
template<class TStruct, class TVisitor>
inline void walkContaining(Image* image, AbsOffType containingOffset, TVisitor& visitor) {
    reflect::applyFields(*reinterpret_cast<TStruct*>(image->get(containingOffset)), visitor);
}

template<class TStruct>
inline EditResult resizeArrayWithin(Image* image,
                                    AbsOffType containingOffset,
                                    AbsOffType containingEnd,
                                    AbsOffType targetOffset,
                                    const LengthType* lengths,
                                    LengthType numLengths) {
    if (lengths == nullptr || numLengths == 0u) {
        return EditResult{};
    }
    constexpr bool kCrossPtrs = ResizeTraits<TStruct>::hasCrossStructPointers;

    const LengthType newLength = lengths[0];
    ColumnLocator column{image, targetOffset};
    walkContaining<TStruct>(image, containingOffset, column);
    if (!column.found) {
        return EditResult{};
    }
    // The stream form's rebuild lays pointer targets as intra-region blocks,
    // which cross-struct targets are not. (Named local keeps the
    // compile-time-constant operand out of a control expression: MSVC C4127.)
    const bool crossPtrMultiResize = kCrossPtrs && numLengths > 1u;
    if (crossPtrMultiResize) {
        return EditResult{};
    }

    if (newLength > column.maxLength) {
        return EditResult{};  // byte-domain overflow; nothing mutated
    }

    const auto oldLength = column.length;
    SlotMapMaintenance slotMap{image, column.slotMap, column.arrayAbsOffset, oldLength, newLength};
    if (!slotMap.preflight()) {
        return EditResult{};
    }

    // A shrink whose dropped entries own payload cannot be expressed as a
    // tail splice.
    bool buildContent = numLengths > 1u;
    if (!buildContent && newLength < oldLength && column.elementNeedsLayoutInit) {
        DroppedPayloadDetector detector{image->get(0), targetOffset, newLength, !kCrossPtrs};
        walkContaining<TStruct>(image, containingOffset, detector);
        buildContent = detector.found;
    }

    ResizePlan plan{};
    if (buildContent) {
        // Measure/validate before ANY mutation (tombstone included) so a
        // malformed stream refuses cleanly.
        RegionPass measurePass{image,
                               targetOffset,
                               newLength,
                               oldLength,
                               numLengths > 1u ? lengths + 1 : nullptr,
                               numLengths - 1u,
                               0,
                               /*measure=*/true};
        walkContaining<TStruct>(image, containingOffset, measurePass);
        if (!measurePass.found || !measurePass.ok) {
            return EditResult{};
        }
        if (measurePass.unchanged) {
            return EditResult{true, 0};  // fully-restating stream: nothing structural to do
        }

        plan =
            prepareRegionRebuild<TStruct>(image, containingOffset, containingEnd, targetOffset, column, measurePass.regionSize);
    } else {
        plan = planTailEdit(column, newLength, /*descendTarget=*/!kCrossPtrs);
    }
    {
        // A rebuild opens its workspace and the tail's gap; a tail edit grows
        // by the slot delta. Assigned ids follow through the slot map.
        const SizeType splice =
            plan.buildContent ? regionWorkspaceBytes(plan) : (plan.newSize > plan.oldSize ? plan.newSize - plan.oldSize : 0u);
        const SizeType assign = newLength > oldLength && slotMap.ctx.matched ? slotMapGrowthBound(newLength - oldLength) : 0u;
        if (!reserveGrowth(image, splice + assign)) {
            return EditResult{};  // unaddressable growth; nothing mutated
        }
    }
    slotMap.tombstone();

    // Execute: patch -> commit -> splice -> zero -> init. Each mechanism
    // appears exactly once; only the plan varies between edits.
    patchSiblings<TStruct>(image, containingOffset, column.arrayAbsOffset, plan);
    if (plan.buildContent || newLength < oldLength) {
        // A shrink drops entries from the new length on. A rebuild re-lays
        // its whole region from the data start, but the kept entries land
        // at their old positions with their headers rewritten in place and
        // every payload sits past the new entry end, so the validated range
        // begins at the first entry whose position changes - the first
        // appended or dropped one. A tail grow writes past the old slot
        // end: the mover's own range.
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType end = plan.buildContent ? plan.rangeStart + plan.oldSize
                                                 : column.dataAbsOffset + static_cast<AbsOffType>(column.alignedSize);
        N2IO_IGNORE_USELESS_CAST_POP
        nextOwningUnitGeneration(image, column.dataAbsOffset + std::min(newLength, oldLength) * column.elementSize, end);
    }
    commitLength(image, column, newLength);

    if (plan.buildContent) {
        executeRegionRebuild(image, plan, [&](AbsOffType workspaceAbs) -> SizeType {
            RegionPass buildPass{image,
                                 targetOffset,
                                 newLength,
                                 oldLength,
                                 numLengths > 1u ? lengths + 1 : nullptr,
                                 numLengths - 1u,
                                 workspaceAbs,
                                 /*measure=*/false};
            walkContaining<TStruct>(image, containingOffset, buildPass);
            assert(buildPass.found && buildPass.ok && "region build lost its target mid-rebuild");
            return buildPass.regionSize;
        });
    } else if (plan.newSize != plan.oldSize) {
        applyShift(image, plan.rangeStart, static_cast<RelOffType>(plan.newSize) - static_cast<RelOffType>(plan.oldSize));
    }

    if (plan.zeroStart < plan.zeroEnd) {
        const SizeType zeroBytes = plan.zeroEnd - plan.zeroStart;
        std::memset(image->get(plan.zeroStart), 0, static_cast<std::size_t>(zeroBytes));
    }
    if (plan.initStart < plan.initEnd) {
        const auto unitDataStart =
            containingOffset + static_cast<AbsOffType>(aligned<SizeType>(sizeOf<TStruct>(), N2IO_DEFAULT_ALIGNMENT));
        LayoutInitializer init{image, unitDataStart, plan.initStart, plan.initEnd};
        walkContaining<TStruct>(image, containingOffset, init);
    }

    // Growing maintenance follows: the delta goes on the books first
    // (EditResult::committed). Mutation pipelines only ever run on resident
    // mutable backings.
    if (plan.shiftDelta != 0) {
        commitUnitDelta(static_cast<ResidentImage*>(image), targetOffset, plan.shiftDelta);
    }
    slotMap.assign();
    slotMap.template tombstoneUnowned<TStruct>(containingOffset);

    return EditResult{true, plan.shiftDelta, true};
}

// editArrayWithin<TStruct>: order-preserving positional span insert/remove,
// with the same two-plan split as resize. LEAF elements take the patch
// path (one interior memmove, plus one tail splice when the aligned slot
// size changes); structured elements take the region rebuild with the
// source-element remap - survivors carry their whole subtree, removed
// payloads are reclaimed by not being copied, inserted elements start
// default-shaped. Slot-map id columns tombstone victims pre-mutation,
// assign fresh ids into the opened span post-mutation, and repoint
// ordinalToSlot for every shifted survivor. Refused (nothing mutated) on
// out-of-range spans, numElements == 0, cross-struct-pointer containers, or
// unavailable fresh ordinals.
//
// `foreignSrcAbs` (insert only; 0 = none) points the opened span at `numElements`
// live source elements OUTSIDE this unit - the cross-unit move's copy half.
// The span restates the foreign elements and a slot-map id column ADOPTS
// the copied PersistentIds (no assign, no preflight).
template<class TStruct>
inline EditResult editArrayWithin(Image* image,
                                  AbsOffType containingOffset,
                                  AbsOffType containingEnd,
                                  AbsOffType targetOffset,
                                  LengthType index,
                                  LengthType numElements,
                                  bool isInsert,
                                  AbsOffType foreignSrcAbs = 0,
                                  SizeType measuredRegionSize = kRegionUnmeasured) {
    constexpr bool kCrossPtrs = ResizeTraits<TStruct>::hasCrossStructPointers;

    ColumnLocator column{image, targetOffset};
    walkContaining<TStruct>(image, containingOffset, column);
    if (!column.found) {
        return EditResult{};
    }
    const auto oldLength = column.length;
    const bool inRange = numElements > 0u && (isInsert ? (index <= oldLength && numElements <= ~LengthType{0} - oldLength)
                                                       : (index < oldLength && numElements <= oldLength - index));
    const bool refuse = kCrossPtrs || !inRange;  // named local: C4127
    if (refuse) {
        return EditResult{};
    }
    const LengthType newLength = isInsert ? oldLength + numElements : oldLength - numElements;
    if (newLength > column.maxLength) {
        return EditResult{};  // byte-domain overflow; nothing mutated
    }
    const auto newAlignedSize = aligned<SizeType>(newLength * column.elementSize, N2IO_DEFAULT_ALIGNMENT);
    const auto slotDelta = static_cast<RelOffType>(newAlignedSize) - static_cast<RelOffType>(column.alignedSize);

    SlotMapMaintenance slotMap{image, column.slotMap, column.arrayAbsOffset, oldLength, newLength};
    // A foreign-sourced insert adopts copied ids - no assign, no preflight.
    if (isInsert && foreignSrcAbs == 0 && !slotMap.preflightInsert(numElements)) {
        return EditResult{};
    }

    // Leaf fast path: same mechanism order as the rebuild (tombstone ->
    // patch -> commit -> splice -> repair -> assign), but the "content" step
    // is one interior memmove and the splice touches only the aligned
    // tail. Byte-identical to the rebuild's canonical result: opened span
    // zeroed, slot padding past the new element end re-zeroed.
    // Registered ordinals: assigned ones are consecutive, adopted ones are
    // whatever the foreign source carries.
    const SizeType registerGrowth =
        !(isInsert && slotMap.ctx.matched)
            ? 0u
            : (foreignSrcAbs != 0 ? slotMapAdoptGrowthBound(image, foreignSrcAbs, numElements, slotMap.ctx.space)
                                  : slotMapGrowthBound(numElements));
    if (!column.elementNeedsLayoutInit) {
        const SizeType growth = (slotDelta > 0 ? static_cast<SizeType>(slotDelta) : 0u) + registerGrowth;
        if (!reserveGrowth(image, growth)) {
            return EditResult{};  // unaddressable growth; nothing mutated
        }
        if (!isInsert) {
            slotMap.tombstoneAt(index, numElements);
        }
        if (slotDelta != 0) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            OffsetShifter shifter{image,
                                  column.arrayAbsOffset,
                                  column.dataAbsOffset + static_cast<AbsOffType>(column.alignedSize),
                                  slotDelta,
                                  /*descendTarget=*/!kCrossPtrs};
            N2IO_IGNORE_USELESS_CAST_POP
            walkContaining<TStruct>(image, containingOffset, shifter);
        }
        if (!isInsert || index < oldLength) {
            // Entries from the edited index on relocate or drop within the
            // slot; a tail insert writes past the slot end, the mover's range.
            N2IO_IGNORE_USELESS_CAST_PUSH
            nextOwningUnitGeneration(image,
                                     column.dataAbsOffset + index * column.elementSize,
                                     column.dataAbsOffset + static_cast<AbsOffType>(column.alignedSize));
            N2IO_IGNORE_USELESS_CAST_POP
        }
        commitLength(image, column, newLength);

        N2IO_IGNORE_USELESS_CAST_PUSH
        if (slotDelta > 0) {
            applyShift(image, column.dataAbsOffset + static_cast<AbsOffType>(column.alignedSize), slotDelta);
        }
        {
            const auto e = column.elementSize;
            const AbsOffType data = column.dataAbsOffset;
            if (isInsert) {
                if (oldLength > index) {
                    std::memmove(image->get(data + (index + numElements) * e),
                                 image->get(data + index * e),
                                 static_cast<std::size_t>((oldLength - index) * e));
                }
                std::memset(image->get(data + index * e), 0, static_cast<std::size_t>(numElements * e));
                if (foreignSrcAbs != 0) {
                    const bool selfSource = foreignSrcAbs >= data && foreignSrcAbs < data + oldLength * e;
                    if (selfSource) {
                        // Within-unit copy: the memmove above shifted the
                        // source elements at/after `index` by `numElements` slots.
                        const LengthType sourceIndex = static_cast<LengthType>((foreignSrcAbs - data) / e);
                        for (LengthType k = 0; k < numElements; ++k) {
                            const LengthType original = sourceIndex + k;
                            const LengthType shifted = original >= index ? original + numElements : original;
                            std::memcpy(image->get(data + (index + k) * e),
                                        image->get(data + shifted * e),
                                        static_cast<std::size_t>(e));
                        }
                    } else {
                        // A foreign source past the old aligned end moved
                        // with the grow's applyShift.
                        AbsOffType foreign = foreignSrcAbs;
                        if (slotDelta > 0 && foreign >= column.dataAbsOffset + static_cast<AbsOffType>(column.alignedSize)) {
                            foreign += static_cast<AbsOffType>(slotDelta);
                        }
                        std::memcpy(image->get(data + index * e), image->get(foreign), static_cast<std::size_t>(numElements * e));
                    }
                }
            } else if (oldLength > index + numElements) {
                std::memmove(image->get(data + index * e),
                             image->get(data + (index + numElements) * e),
                             static_cast<std::size_t>((oldLength - index - numElements) * e));
            }
            // Canonical-bytes contract: the slot padding past the new
            // element end is zero.
            const auto newElemEnd = newLength * e;
            if (newAlignedSize > newElemEnd) {
                std::memset(image->get(data + newElemEnd), 0, static_cast<std::size_t>(newAlignedSize - newElemEnd));
            }
        }
        if (slotDelta < 0) {
            applyShift(image, column.dataAbsOffset + static_cast<AbsOffType>(newAlignedSize), slotDelta);
        }
        N2IO_IGNORE_USELESS_CAST_POP

        if (slotDelta != 0) {
            commitUnitDelta(static_cast<ResidentImage*>(image), targetOffset, slotDelta);
        }
        if (isInsert) {
            if (foreignSrcAbs != 0) {
                slotMap.adoptAt(index, numElements);
            } else {
                slotMap.assignAt(index, numElements);
            }
            slotMap.remapSlotsFrom(index + numElements);
        } else {
            slotMap.remapSlotsFrom(index);
            slotMap.template tombstoneUnowned<TStruct>(containingOffset);
        }
        return EditResult{true, slotDelta, true};
    }

    EditSpec edit{isInsert ? EditSpec::Operation::Insert : EditSpec::Operation::Remove, index, numElements};
    edit.foreignSrcAbs = isInsert ? foreignSrcAbs : 0;

    // Measure the canonical new region before ANY mutation (foreign source
    // read at its raw, unshifted base) - unless a cascade measured this
    // member up front and handed the size in.
    SizeType regionSize = measuredRegionSize;
    if (regionSize == kRegionUnmeasured) {
        const MemberMeasure measure = measureRegionEdit<TStruct>(image,
                                                                 containingOffset,
                                                                 containingEnd,
                                                                 targetOffset,
                                                                 oldLength,
                                                                 newLength,
                                                                 newAlignedSize,
                                                                 edit);
        if (!measure.ok) {
            return EditResult{};
        }
        regionSize = measure.regionSize;
    }

    const ResizePlan plan =
        prepareRegionRebuild<TStruct>(image, containingOffset, containingEnd, targetOffset, column, regionSize);
    if (!reserveGrowth(image, regionWorkspaceBytes(plan) + registerGrowth)) {
        return EditResult{};  // unaddressable growth; nothing mutated
    }
    if (!isInsert) {
        slotMap.tombstoneAt(index, numElements);
    }

    patchSiblings<TStruct>(image, containingOffset, column.arrayAbsOffset, plan);
    // The region re-lays from its data start, the entries before the edited
    // index at their old positions with their headers rewritten in place and
    // every payload past the new entry end: validated from the edited index
    // on, a tail insert from the first appended entry on.
    nextOwningUnitGeneration(image,
                             column.dataAbsOffset + std::min(index, oldLength) * column.elementSize,
                             plan.rangeStart + plan.oldSize);
    commitLength(image, column, newLength);

    executeRegionRebuild(image, plan, [&](AbsOffType workspaceAbs) -> SizeType {
        RegionPass buildPass{image,
                             targetOffset,
                             newLength,
                             oldLength,
                             nullptr,
                             0u,
                             workspaceAbs,
                             /*measure=*/false,
                             edit};
        walkContaining<TStruct>(image, containingOffset, buildPass);
        assert(buildPass.found && buildPass.ok && "edit region build lost its target mid-rebuild");
        return buildPass.regionSize;
    });

    if (plan.shiftDelta != 0) {
        commitUnitDelta(static_cast<ResidentImage*>(image), targetOffset, plan.shiftDelta);
    }
    if (isInsert) {
        if (foreignSrcAbs != 0) {
            slotMap.adoptAt(index, numElements);
        } else {
            slotMap.assignAt(index, numElements);
        }
        slotMap.remapSlotsFrom(index + numElements);
    } else {
        slotMap.remapSlotsFrom(index);
        slotMap.template tombstoneUnowned<TStruct>(containingOffset);
    }

    return EditResult{true, plan.shiftDelta, true};
}

// moveArrayWithin<TStruct>: identity-preserving span move - the span's
// first element lands at slot `to`, the displaced elements shift by `numElements`
// the other way. No assign, no tombstone: PersistentIds travel with their
// entries and `ordinalToSlot` is repointed for every displaced survivor.
// LEAF elements are a pure in-place rotation (a permutation of canonical
// bytes is canonical); structured elements take the region rebuild, which
// may shrink the region (orphaned pointer-target bytes are reclaimed by
// any rebuild), so the standard shift/commit mechanics still apply.
// Refused on out-of-range spans, numElements == 0, or cross-struct-pointer
// containers (IndexTable entries are sort-keyed; their order is not the
// caller's to permute). `from == to` is an applied no-op.
template<class TStruct>
inline EditResult moveArrayWithin(Image* image,
                                  AbsOffType containingOffset,
                                  AbsOffType containingEnd,
                                  AbsOffType targetOffset,
                                  LengthType from,
                                  LengthType to,
                                  LengthType numElements,
                                  SizeType measuredRegionSize = kRegionUnmeasured) {
    constexpr bool kCrossPtrs = ResizeTraits<TStruct>::hasCrossStructPointers;

    ColumnLocator column{image, targetOffset};
    walkContaining<TStruct>(image, containingOffset, column);
    if (!column.found) {
        return EditResult{};
    }
    const auto oldLength = column.length;
    const bool inRange =
        numElements > 0u && numElements <= oldLength && from <= oldLength - numElements && to <= oldLength - numElements;
    const bool refuse = kCrossPtrs || !inRange;  // named local: C4127
    if (refuse) {
        return EditResult{};
    }
    if (from == to) {
        return EditResult{true, 0};  // applied no-op
    }

    SlotMapMaintenance slotMap{image, column.slotMap, column.arrayAbsOffset, oldLength, oldLength};
    const auto firstDisplaced = from < to ? from : to;

    if (!column.elementNeedsLayoutInit) {
        char* data = image->get(column.dataAbsOffset);
        const auto e = column.elementSize;
        N2IO_IGNORE_USELESS_CAST_PUSH
        if (to < from) {
            std::rotate(data + static_cast<std::size_t>(to * e),
                        data + static_cast<std::size_t>(from * e),
                        data + static_cast<std::size_t>((from + numElements) * e));
        } else {
            std::rotate(data + static_cast<std::size_t>(from * e),
                        data + static_cast<std::size_t>((from + numElements) * e),
                        data + static_cast<std::size_t>((to + numElements) * e));
        }
        N2IO_IGNORE_USELESS_CAST_POP
        slotMap.remapSlotsFrom(firstDisplaced);
        nextOwningUnitGeneration(image,
                                 column.dataAbsOffset + firstDisplaced * e,
                                 column.dataAbsOffset + ((from < to ? to : from) + numElements) * e);
        return EditResult{true, 0};
    }

    const EditSpec edit{EditSpec::Operation::Move, from, numElements, to};

    SizeType regionSize = measuredRegionSize;  // a cascade may have measured this member up front
    if (regionSize == kRegionUnmeasured) {
        const MemberMeasure measure =
            measureRegionEdit<TStruct>(image, containingOffset, containingEnd, targetOffset, oldLength, oldLength, 0u, edit);
        if (!measure.ok) {
            return EditResult{};
        }
        regionSize = measure.regionSize;
    }

    const ResizePlan plan =
        prepareRegionRebuild<TStruct>(image, containingOffset, containingEnd, targetOffset, column, regionSize);
    if (!reserveGrowth(image, regionWorkspaceBytes(plan))) {
        return EditResult{};  // unaddressable growth; nothing mutated
    }
    // No outer length update; the commit is the caller's.
    patchSiblings<TStruct>(image, containingOffset, column.arrayAbsOffset, plan);
    // The region re-lays from the first displaced entry on.
    nextOwningUnitGeneration(image, column.dataAbsOffset + firstDisplaced * column.elementSize, plan.rangeStart + plan.oldSize);

    executeRegionRebuild(image, plan, [&](AbsOffType workspaceAbs) -> SizeType {
        RegionPass buildPass{image,
                             targetOffset,
                             oldLength,
                             oldLength,
                             nullptr,
                             0u,
                             workspaceAbs,
                             /*measure=*/false,
                             edit};
        walkContaining<TStruct>(image, containingOffset, buildPass);
        assert(buildPass.found && buildPass.ok && "move region build lost its target mid-rebuild");
        return buildPass.regionSize;
    });

    slotMap.remapSlotsFrom(firstDisplaced);

    return EditResult{true, plan.shiftDelta};
}

// How one group member follows the group's anchor: an entry per anchor
// index, or a Matrix whose rows (MatrixRows) or columns (MatrixColumns)
// follow it - `memberRows` x `memberColumns` cells, the two anchors' lengths.
enum class MemberShape : std::uint8_t {
    Entry,
    MatrixRows,
    MatrixColumns,
};

// The widest anchor table at or below a type: its own ColumnsOf table and
// every described record's reached through a wrapper chain (Array /
// Pointer / native-array elements). Undescribed types hold no table - the
// walks never enter them. Wrappers strip through StripWrapper: a hand-rolled
// recursion here once missed Pointer elements and pruned real nested groups
// into silent divergence. && / || do not short-circuit template
// INSTANTIATION, so the unstripped arm must never name a wrapper strip again.
template<class T, bool Described = reflect::HasFields<T>::value>
struct AnchorWidthOf;

template<class E, bool IsRecord = reflect::IsReflectable<E>::value>
struct AnchorWidthOfElement;

template<class E>
struct AnchorWidthOfElement<E, true> {
    static const std::size_t value = AnchorWidthOf<E>::value;
};

template<class E>
struct AnchorWidthOfElement<E, false> {
    static const std::size_t value = 0;  // scalar leaf - nothing below
};

template<class V, bool Wrapped = walk::impl::StripWrapper<V>::kStripped>
struct AnchorWidthOfValue {
    static const std::size_t value = AnchorWidthOfElement<V>::value;  // unwrapped leaf: record or scalar / SlotMap member
};

template<class V>
struct AnchorWidthOfValue<V, true> {
    static const std::size_t value = AnchorWidthOfValue<typename walk::impl::StripWrapper<V>::type>::value;
};

template<class TList>
struct AnchorWidthOfFields;

template<>
struct AnchorWidthOfFields<TypeList<>> {
    static const std::size_t value = 0;
};

template<class THead, class... TTail>
struct AnchorWidthOfFields<TypeList<THead, TTail...>> {
    static const std::size_t kHead = AnchorWidthOfValue<typename THead::Value>::value;
    static const std::size_t kTail = AnchorWidthOfFields<TypeList<TTail...>>::value;
    static const std::size_t value = kHead > kTail ? kHead : kTail;
};

// The anchor tables BELOW a described type's direct members.
template<class T>
struct NestedAnchorWidthOf {
    static const std::size_t value = AnchorWidthOfFields<typename Reflect<T>::Fields::List>::value;
};

template<class T>
struct AnchorWidthOf<T, true> {
    static const std::size_t kOwn = ColumnsOf<T>::kAnchorColumnsLength;
    static const std::size_t kNested = NestedAnchorWidthOf<T>::value;
    static const std::size_t value = kOwn > kNested ? kOwn : kNested;
};

template<class T>
struct AnchorWidthOf<T, false> {
    static const std::size_t value = 0;
};

// Any anchor group BELOW a type's direct members - the compile-time prune
// for the nested-target resolver walk. Undescribed types fall back to true
// (cost, never correctness).
template<class T, bool Described = reflect::HasFields<T>::value>
struct AnyNestedAnchorGroups {
    static const bool value = NestedAnchorWidthOf<T>::value != 0;
};

template<class T>
struct AnyNestedAnchorGroups<T, false> {
    static const bool value = true;
};

// The length of a keyed table's members: the ids column plus every declared
// column.
// ParallelColumnsOf<TUnit> is an empty base for a keyless unit, so its
// members are named in the keyed branch alone.
template<class TUnit, bool Keyed = IsKeyedTable<TUnit>::value>
struct KeyedMembersLengthOf {
    static const std::size_t value = 0;
};

template<class TUnit>
struct KeyedMembersLengthOf<TUnit, true> {
    static const std::size_t value = ParallelColumnsOf<TUnit>::kLength + 1;
};

// The member capacity the cascade captures for one unit type: its keyed
// table or its widest anchor table (an anchor group is a subset of one),
// whichever is wider - derived from the declarations, so no declared width
// is ever refused. One slot at least: the capture arrays exist for a unit
// without tables.
template<class TUnit>
struct ParallelCapacityOf {
    static const std::size_t kKeyed = KeyedMembersLengthOf<TUnit>::value;
    static const std::size_t kAnchor = AnchorWidthOf<TUnit>::value;
    static const std::size_t kWider = kKeyed > kAnchor ? kKeyed : kAnchor;
    static const std::size_t value = kWider == 0 ? 1 : kWider;
};

// One resolved parallel group: header positions and outer lengths, the
// key/anchor first, dependents in DECLARATION order (execute order). Header
// positions keep their UNIT-relative place across an edit sequence - struct
// blocks precede every payload byte an edit can shift, and a unit another
// unit's edit displaces moves whole - except for a keyed ENTRY group, whose
// members are inner lists of sibling columns laid out in declaration order:
// an earlier member's payload shift moves a later member's header, so the
// cascade re-resolves each header from its outer column
// (`memberColumnOffsets`, `entry`) before editing it.
template<std::size_t Capacity>
struct ResolvedParallelGroup {
    // Loops over numMembers are bounded by kCapacity as well: on a one-slot
    // group that keeps gcc's -Warray-bounds out of the dead i >= 1 arms.
    static const std::size_t kCapacity = Capacity;

    std::size_t numMembers;
    AbsOffType unitOffset;  // the unit the headers were resolved in
    AbsOffType memberAbs[kCapacity];
    LengthType memberLengths[kCapacity];
    LengthType memberMaxLengths[kCapacity];  // byte-sizing ceilings (maxArrayLength)
    // Element sizes and owns-offsets traits for the cascade's growth
    // measurement; the keyed capture has the element type in hand, the
    // descriptor-driven anchor resolve does not (`elementsKnown` false).
    SizeType memberElementSizes[kCapacity];
    bool memberRebuilds[kCapacity];  // element owns offsets: edits rebuild the region
    MemberShape memberShapes[kCapacity];
    LengthType memberRows[kCapacity];            // matrix members: the rows anchor's length
    LengthType memberColumns[kCapacity];         // matrix members: the width
    std::size_t memberColumnOffsets[kCapacity];  // entry groups: the member's outer column
    bool elementsKnown;
    bool keyed;
    bool entryGroup;
    bool diverged;  // a member the resolve could not read (an outer column shorter than the entry)
    LengthType entry;
    IdSpace space;  // keyed only: the table's space

    ResolvedParallelGroup() :
        numMembers(0),
        unitOffset(0),
        memberAbs(),
        memberLengths(),
        memberMaxLengths(),
        memberElementSizes(),
        memberRebuilds(),
        memberShapes(),
        memberRows(),
        memberColumns(),
        memberColumnOffsets(),
        elementsKnown(false),
        keyed(false),
        entryGroup(false),
        diverged(false),
        entry(0),
        space() {
    }
};

template<class TUnit>
using ParallelGroupOf = ResolvedParallelGroup<ParallelCapacityOf<TUnit>::value>;

// Element size and owns-offsets trait from the capture when the group has
// them, otherwise from a locator walk.
template<class TStruct, std::size_t Capacity>
inline MemberMeasure measureMemberEdit(Image* image,
                                       AbsOffType containingOffset,
                                       const ResolvedParallelGroup<Capacity>& group,
                                       std::size_t member,
                                       LengthType index,
                                       LengthType numElements,
                                       bool isInsert,
                                       AbsOffType foreignSrcAbs) {
    const AbsOffType targetOffset = group.memberAbs[member];
    LengthType oldLength = group.memberLengths[member];
    SizeType elementSize = group.memberElementSizes[member];
    bool rebuilds = group.memberRebuilds[member];
    if (!group.elementsKnown) {
        ColumnLocator column{image, targetOffset};
        walkContaining<TStruct>(image, containingOffset, column);
        if (!column.found) {
            return MemberMeasure{false, 0u, 0u};
        }
        oldLength = column.length;
        elementSize = column.elementSize;
        rebuilds = column.elementNeedsLayoutInit;
    }
    const bool inRange = numElements > 0u && (isInsert ? (index <= oldLength && numElements <= ~LengthType{0} - oldLength)
                                                       : (index < oldLength && numElements <= oldLength - index));
    if (!inRange) {
        return MemberMeasure{false, 0u, 0u};
    }
    const LengthType newLength = isInsert ? oldLength + numElements : oldLength - numElements;
    if (!rebuilds) {
        return MemberMeasure{true, arraySlotGrowth(oldLength, newLength, elementSize), 0u};
    }
    EditSpec edit{isInsert ? EditSpec::Operation::Insert : EditSpec::Operation::Remove, index, numElements};
    edit.foreignSrcAbs = isInsert ? foreignSrcAbs : 0;
    const AbsOffType containingEnd = unitEndOf(image, containingOffset);
    if (containingEnd == 0u) {
        return MemberMeasure{false, 0u, 0u};
    }
    return measureRegionEdit<TStruct>(image,
                                      containingOffset,
                                      containingEnd,
                                      targetOffset,
                                      oldLength,
                                      newLength,
                                      aligned<SizeType>(newLength * elementSize, N2IO_DEFAULT_ALIGNMENT),
                                      edit);
}

template<class TStruct, std::size_t Capacity>
inline MemberMeasure measureMemberMove(Image* image,
                                       AbsOffType containingOffset,
                                       const ResolvedParallelGroup<Capacity>& group,
                                       std::size_t member,
                                       LengthType from,
                                       LengthType to,
                                       LengthType numElements) {
    const AbsOffType targetOffset = group.memberAbs[member];
    LengthType length = group.memberLengths[member];
    bool rebuilds = group.memberRebuilds[member];
    if (!group.elementsKnown) {
        ColumnLocator column{image, targetOffset};
        walkContaining<TStruct>(image, containingOffset, column);
        if (!column.found) {
            return MemberMeasure{false, 0u, 0u};
        }
        length = column.length;
        rebuilds = column.elementNeedsLayoutInit;
    }
    if (!rebuilds) {
        return MemberMeasure{true, 0u, 0u};  // a leaf move is an in-place rotate
    }
    const EditSpec edit{EditSpec::Operation::Move, from, numElements, to};
    const AbsOffType containingEnd = unitEndOf(image, containingOffset);
    if (containingEnd == 0u) {
        return MemberMeasure{false, 0u, 0u};
    }
    return measureRegionEdit<TStruct>(image, containingOffset, containingEnd, targetOffset, length, length, 0u, edit);
}

template<class TUnit>
struct ParallelTableCapture : reflect::Walker<ParallelTableCapture<TUnit>> {
    const Image* image;
    const char* unitBase;
    AbsOffType unitOffset;

    // Member 0 is the ids column, declared columns land in declaration-order
    // slots; validity is decided from keyFound / columnsFound.
    ParallelGroupOf<TUnit>* group;
    bool keyFound;
    std::size_t columnsFound;

    ParallelTableCapture(const Image* image_, AbsOffType unitOffset_, ParallelGroupOf<TUnit>* group_) :
        image(image_),
        unitBase(image_->get(unitOffset_)),
        unitOffset(unitOffset_),
        group(group_),
        keyFound(false),
        columnsFound(0) {
    }

    using reflect::Walker<ParallelTableCapture<TUnit>>::operator();

    template<std::uint16_t OTV>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, TUnit& /*owner*/) {
        if (offsetOf(unitBase, slotMap) == ParallelColumnsOf<TUnit>::kKeyOffset) {
            keyFound = true;
            group->unitOffset = unitOffset;
            group->memberAbs[0] = unitOffset + offsetOf(unitBase, slotMap.ids);
            group->memberLengths[0] = slotMap.ids.length();
            group->memberMaxLengths[0] = maxArrayLength<PersistentId>();
            group->memberElementSizes[0] = sizeOf<PersistentId>();
            group->memberRebuilds[0] = false;
            group->elementsKnown = true;
            group->space = impl::captureSpace(image, ObjectType{OTV});
        }
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& /*owner*/) {
        const auto memberOffset = offsetOf(unitBase, array);
        const std::size_t* declared = ParallelColumnsOf<TUnit>::columnOffsets();
        for (std::size_t i = 0; i < ParallelColumnsOf<TUnit>::kLength; ++i) {
            if (declared[i] == memberOffset) {
                group->memberAbs[i + 1] = unitOffset + memberOffset;
                group->memberLengths[i + 1] = array.length();
                group->memberMaxLengths[i + 1] = maxArrayLength<U>();
                group->memberElementSizes[i + 1] = sizeOf<U>();
                group->memberRebuilds[i + 1] = reflect::HasOwnedOffsets<U>::value;
                ++columnsFound;
                return;
            }
        }
        // No descent: only direct members can be declared columns.
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& /*pointer*/, Owner& /*owner*/) {
    }

    template<class TRecord, class Owner>
    void descendRecord(const char* /*name*/, TRecord& /*record*/, Owner& /*owner*/) {
    }
};

// Detects an edit target rooted in a SlotMap's ordinalToSlot subtree (the
// page-directory header or a page header). The directory is
// engine-maintained bookkeeping: a Propagation::On user edit there would
// apply while desyncing the map from its ids, so every edit dispatcher
// refuses it. Off stays legal by the caller-owns-consistency contract; the
// maintenance itself grows pages with Off.
struct OrdinalDirectoryDetector : reflect::Walker<OrdinalDirectoryDetector> {
    ResidentImage* image;
    AbsOffType target;
    bool found;

    OrdinalDirectoryDetector(ResidentImage* image_, AbsOffType target_) :
        image(image_),
        target(target_),
        found(false) {
    }

    using reflect::Walker<OrdinalDirectoryDetector>::operator();

    template<std::uint16_t OTV, class TOwner>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, TOwner& /*owner*/) {
        if (found) {
            return;
        }
        if (offsetOf(image, slotMap.ordinalToSlot) == target) {
            found = true;
            return;
        }
        auto& outer = slotMap.ordinalToSlot;
        for (LengthType i = 0; i < outer.length(); ++i) {
            if (offsetOf(image, outer.data()[i]) == target) {
                found = true;
                return;
            }
        }
    }

    template<typename U, class TOwner>
    void operator()(const char* /*name*/, Array<U>& /*array*/, TOwner& /*owner*/) {
        // No descent: directories live only inside direct SlotMap members.
    }

    template<typename U, class TOwner>
    void operator()(const char* /*name*/, Pointer<U>& /*pointer*/, TOwner& /*owner*/) {
    }

    template<class TRecord, class TOwner>
    void descendRecord(const char* /*name*/, TRecord& /*record*/, TOwner& /*owner*/) {
    }
};

template<class TUnit>
inline bool isSlotMapOrdinalDirectory(ResidentImage* image, AbsOffType unitOffset, AbsOffType targetOffset) {
    OrdinalDirectoryDetector detector{image, targetOffset};
    walkContaining<TUnit>(image, unitOffset, detector);
    return detector.found;
}

// Parallel-group propagation - ONE cascade engine for both group types:
//
//   KEYED TABLE - a slot-map ids column plus its declared columns
//   (ParallelColumnsOf). The ids column is the first member and carries the
//   IDENTITY POLICY: inserts assign fresh PersistentIds (ordinal preflight),
//   removes tombstone, cross-unit moves adopt. Presence is STRICT: a
//   diverged table is repaired with Propagation::Off, never edited through.
//
//   ANCHOR GROUP - an Anchor-tagged column plus its same-owner positional
//   dependents (ColumnsOf), on keyless units and on nested records. Anchor
//   content is ordinary payload: nothing assigns, tombstones or touches an
//   ordinal source - growth value-initializes and copies carry stored
//   values verbatim (an owner PID is a REFERENCE, not an identity to
//   assign anew). ABSENT-COLUMN POLICY: a member of length 0 while the
//   group has entries is valid optional data and group edits skip it,
//   whichever member they target: an insert, remove, resize, move or copy
//   targeting the absent member edits the present ones and leaves it
//   absent. Any other divergence refuses. One authoring affordance: a RESIZE
//   targeting an absent member at exactly the group's length, where the
//   group itself has nothing to edit, materializes that one column.
//
// A Propagation::On edit on any member edits the whole group or refuses
// byte-neutrally, refusals decided before any byte moves.

// Shape-only read, uniform across element types.
inline LengthType anchorMemberLength(const char* base, AbsOffType abs) {
    return reinterpret_cast<const Array<char>*>(base + abs)->length();
}

// The header of inner list `entry` of the Array<Array<U>> column at
// `outerAbs`; 0 when the outer array is shorter (a diverged keyed table).
inline AbsOffType innerListAbs(const char* base, AbsOffType outerAbs, LengthType entry) {
    const auto* outer = reinterpret_cast<const Array<Array<char>>*>(base + outerAbs);
    if (entry >= outer->length()) {
        return 0;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    return outerAbs + static_cast<AbsOffType>(outer->offset()) + static_cast<AbsOffType>(entry) * sizeof(Array<char>);
    N2IO_IGNORE_USELESS_CAST_POP
}

// rows x width without wrapping: false when the product leaves the length
// domain (no stored list can be that long, so the shape is no shape).
inline bool numMatrixCells(LengthType rows, LengthType width, LengthType& cells) {
    if (rows != 0u && width > ~LengthType{0} / rows) {
        return false;
    }
    cells = rows * width;
    return true;
}

// The members of the anchor group `anchor` of one owner instance, each
// list located by `listAbsOf(columnOffset)` (0 = unreadable: the group is
// marked diverged). The anchor leads; a matrix joins its rows anchor's
// group as MatrixRows and its columns anchor's as MatrixColumns.
template<class TOwner, class TListAbsOf, std::size_t Capacity>
inline void gatherGroupMembers(const char* base,
                               std::size_t anchor,
                               TListAbsOf listAbsOf,
                               ResolvedParallelGroup<Capacity>& group) {
    static_assert(ColumnsOf<TOwner>::kAnchorColumnsLength <= Capacity, "an anchor group is captured into its unit's capacity");
    group.elementsKnown = false;  // declarations carry offsets and ceilings, not element types
    group.numMembers = 0;
    const DeclaredAnchorColumn* axes = ColumnsOf<TOwner>::anchorColumns();
    group.memberAbs[0] = listAbsOf(anchor);
    group.memberColumnOffsets[0] = anchor;
    group.memberShapes[0] = MemberShape::Entry;
    if (group.memberAbs[0] == 0u) {
        group.diverged = true;
        return;
    }
    group.memberLengths[0] = anchorMemberLength(base, group.memberAbs[0]);
    group.numMembers = 1;
    for (std::size_t i = 0; i < ColumnsOf<TOwner>::kAnchorColumnsLength; ++i) {
        if (axes[i].offset == anchor) {
            group.memberMaxLengths[0] = axes[i].maxLength;
            continue;
        }
        const bool rows = axes[i].anchorOffset == anchor;
        const bool columns = axes[i].matrix && axes[i].columnAnchorOffset == anchor;
        if (!rows && !columns) {
            continue;
        }
        const std::size_t m = group.numMembers;
        group.memberAbs[m] = listAbsOf(axes[i].offset);
        group.memberColumnOffsets[m] = axes[i].offset;
        group.memberMaxLengths[m] = axes[i].maxLength;
        if (group.memberAbs[m] == 0u) {
            group.diverged = true;
            return;
        }
        group.memberLengths[m] = anchorMemberLength(base, group.memberAbs[m]);
        if (!axes[i].matrix) {
            group.memberShapes[m] = MemberShape::Entry;
        } else {
            const AbsOffType otherAbs = listAbsOf(rows ? axes[i].columnAnchorOffset : axes[i].anchorOffset);
            if (otherAbs == 0u) {
                group.diverged = true;
                return;
            }
            const LengthType other = anchorMemberLength(base, otherAbs);
            group.memberShapes[m] = rows ? MemberShape::MatrixRows : MemberShape::MatrixColumns;
            group.memberRows[m] = rows ? group.memberLengths[0] : other;
            group.memberColumns[m] = rows ? other : group.memberLengths[0];
        }
        ++group.numMembers;
    }
}

struct DirectMemberListAbs {
    AbsOffType ownerAbs;

    AbsOffType operator()(std::size_t columnOffset) const {
        N2IO_IGNORE_USELESS_CAST_PUSH  // std::size_t is narrower than AbsOffType on 32-bit targets
            return ownerAbs +
            static_cast<AbsOffType>(columnOffset);
        N2IO_IGNORE_USELESS_CAST_POP
    }
};

struct EntryListAbs {
    const char* base;
    AbsOffType unitOffset;
    LengthType entry;

    AbsOffType operator()(std::size_t columnOffset) const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        return innerListAbs(base, unitOffset + static_cast<AbsOffType>(columnOffset), entry);
        N2IO_IGNORE_USELESS_CAST_POP
    }
};

// False when the member is in no group.
template<class TOwner, std::size_t Capacity>
inline bool gatherAnchorGroup(const char* base,
                              AbsOffType ownerAbs,
                              std::size_t memberOffset,
                              ResolvedParallelGroup<Capacity>& group) {
    const DeclaredAnchorColumn* anchor = ColumnsOf<TOwner>::findAnchor(memberOffset);
    if (anchor == nullptr) {
        return false;
    }
    gatherGroupMembers<TOwner>(base, anchor->anchorOffset, DirectMemberListAbs{ownerAbs}, group);
    return true;
}

// A keyed table's ENTRY groups: the target is an inner list of one of the
// table's anchor-table columns at some entry. One outer-array scan per
// declared column; false when the target is no such list.
template<class TUnit>
inline bool resolveEntryGroup(std::true_type /*keyed, anchor table declared*/,
                              ResidentImage* image,
                              AbsOffType unitOffset,
                              AbsOffType targetOffset,
                              ParallelGroupOf<TUnit>& group) {
    const char* base = image->get(0);
    const DeclaredAnchorColumn* axes = ColumnsOf<TUnit>::anchorColumns();
    for (std::size_t i = 0; i < ColumnsOf<TUnit>::kAnchorColumnsLength; ++i) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType outerAbs = unitOffset + static_cast<AbsOffType>(axes[i].offset);
        N2IO_IGNORE_USELESS_CAST_POP
        const auto* outer = reinterpret_cast<const Array<Array<char>>*>(base + outerAbs);
        const AbsOffType first = innerListAbs(base, outerAbs, 0u);
        if (first == 0u || targetOffset < first) {
            continue;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH  // LengthType and AbsOffType coincide on 64-bit targets
            const AbsOffType span = static_cast<AbsOffType>(outer->length()) * sizeof(Array<char>);
        if (targetOffset >= first + span || (targetOffset - first) % sizeof(Array<char>) != 0u) {
            continue;
        }
        const auto entry = static_cast<LengthType>((targetOffset - first) / sizeof(Array<char>));
        N2IO_IGNORE_USELESS_CAST_POP
        group.unitOffset = unitOffset;
        group.entryGroup = true;
        group.entry = entry;
        gatherGroupMembers<TUnit>(base, axes[i].anchorOffset, EntryListAbs{base, unitOffset, entry}, group);
        return true;
    }
    return false;
}

template<class TUnit>
inline bool resolveEntryGroup(std::false_type, ResidentImage*, AbsOffType, AbsOffType, ParallelGroupOf<TUnit>&) {
    return false;
}

// The member's header NOW, its unit at `unitNow`: an entry group re-reads
// it from its outer column, every other group's headers keep their
// unit-relative place.
template<std::size_t Capacity>
inline AbsOffType memberAbsNow(ResidentImage* image,
                               AbsOffType unitNow,
                               const ResolvedParallelGroup<Capacity>& group,
                               std::size_t i) {
    if (!group.entryGroup) {
        return unitNow + (group.memberAbs[i] - group.unitOffset);
    }
    return EntryListAbs{image->get(0), unitNow, group.entry}(group.memberColumnOffsets[i]);
}

// The target's header NOW: the group member at `targetOffset` as the
// cascade left it.
template<class TUnit>
inline AbsOffType targetAbsNow(ResidentImage* image,
                               AbsOffType unitNow,
                               const ParallelGroupOf<TUnit>& group,
                               AbsOffType targetOffset) {
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if (group.memberAbs[i] == targetOffset) {
            return memberAbsNow(image, unitNow, group, i);
        }
    }
    return targetOffset;
}

// Locate the Array at `targetOffset` at ANY depth and resolve its owner's
// anchor group through ColumnsOf<Owner>; slot-map internals resolve through
// the SlotMap's empty descriptor and stay ungrouped. A keyed unit's own
// direct members are the keyed cascade's or nothing: its anchor table
// speaks of entry lists, never of the outer columns.
template<class TUnit>
struct AnchorGroupResolver : reflect::Walker<AnchorGroupResolver<TUnit>> {
    const char* base;
    AbsOffType targetOffset;
    bool foundTarget;
    bool grouped;
    ParallelGroupOf<TUnit> group;

    AnchorGroupResolver(const char* base_, AbsOffType targetOffset_) :
        base(base_),
        targetOffset(targetOffset_),
        foundTarget(false),
        grouped(false),
        group() {
    }

    using reflect::Walker<AnchorGroupResolver<TUnit>>::operator();

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        if (foundTarget) {
            return;
        }
        if (offsetOf(base, array) == targetOffset) {
            foundTarget = true;
            typedef typename std::remove_cv<Owner>::type Bare;
            typedef std::integral_constant<bool, std::is_same<Bare, TUnit>::value && IsKeyedTable<TUnit>::value> KeyedSelf;
            grouped = ownerGroup<Bare>(owner, KeyedSelf{});
            return;
        }
        descend(array, owner, std::integral_constant<bool, reflect::HasOwnedOffsets<U>::value>{});
    }

    template<class TOwner, class Owner>
    bool ownerGroup(Owner& owner, std::false_type) {
        const AbsOffType ownerAbs = offsetOf(base, owner);
        N2IO_IGNORE_USELESS_CAST_PUSH
        return gatherAnchorGroup<TOwner>(base, ownerAbs, static_cast<std::size_t>(targetOffset - ownerAbs), group);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    template<class TOwner, class Owner>
    bool ownerGroup(Owner& /*owner*/, std::true_type /*the keyed unit itself*/) {
        return false;
    }

    template<typename U, class Owner>
    void descend(Array<U>& array, Owner& owner, std::true_type) {
        reflect::descendArray(*this, array, owner);
    }

    template<typename U, class Owner>
    void descend(Array<U>& /*array*/, Owner& /*owner*/, std::false_type) {
        // Leaf elements own no headers - nothing below can be a column.
    }
    // Pointer<U> descent (targets can own grouped records) comes from Walker.
};

// Direct unit members resolve by declaration lookup (no walk); nested
// targets take one field walk, pruned at compile time for units that cannot
// reach a grouped record. A unit with direct offset-owning members holds
// headers inside its own byte range that are not its fields; where a
// record below it can carry a group, the walk decides every target in that
// range (the walk names the owner), otherwise the unit's own declaration
// is the only group such a header could belong to and the lookup stands.
template<class TUnit>
inline bool resolveAnchorGroup(ResidentImage* image,
                               AbsOffType unitOffset,
                               AbsOffType targetOffset,
                               ParallelGroupOf<TUnit>& group) {
    group.unitOffset = unitOffset;
    // Named locals keep the compile-time-constant operands out of the
    // control expressions (C4127).
    N2IO_IGNORE_USELESS_CAST_PUSH
    const bool inUnitRange = targetOffset - unitOffset < static_cast<AbsOffType>(sizeof(TUnit));
    const bool directOwners = reflect::HasDirectOffsetOwningMembers<TUnit>::value;
    const bool nestedPossible = AnyNestedAnchorGroups<TUnit>::value;
    if (inUnitRange && (!directOwners || !nestedPossible)) {
        const bool keyed = IsKeyedTable<TUnit>::value;
        return !keyed &&
               gatherAnchorGroup<TUnit>(image->get(0), unitOffset, static_cast<std::size_t>(targetOffset - unitOffset), group);
    }
    N2IO_IGNORE_USELESS_CAST_POP
    if (!inUnitRange && !nestedPossible) {
        return false;
    }
    AnchorGroupResolver<TUnit> resolver{image->get(0), targetOffset};
    walkContaining<TUnit>(image, unitOffset, resolver);
    if (!resolver.grouped) {
        return false;
    }
    group = resolver.group;
    group.unitOffset = unitOffset;
    return true;
}

// Tag-dispatched: ParallelColumnsOf<TUnit> may be undeclared, so its
// members can only be named in the true branch. False when the unit does
// not match its declaration or the target is no member.
template<class TUnit>
inline bool resolveKeyedGroup(std::true_type,
                              ResidentImage* image,
                              AbsOffType unitOffset,
                              AbsOffType targetOffset,
                              ParallelGroupOf<TUnit>& group) {
    ParallelTableCapture<TUnit> table{image, unitOffset, &group};
    walkContaining<TUnit>(image, unitOffset, table);
    if (!table.keyFound || table.columnsFound != ParallelColumnsOf<TUnit>::kLength) {
        return false;  // declaration doesn't match the unit; fall back
    }
    const std::size_t numMembers = table.columnsFound + 1;
    bool targetInTable = false;
    for (std::size_t i = 0; i < numMembers && !targetInTable; ++i) {
        targetInTable = group.memberAbs[i] == targetOffset;
    }
    if (!targetInTable) {
        return false;  // `group.keyed` stays false for the anchor fallback
    }
    group.numMembers = numMembers;
    group.keyed = true;
    return true;
}

template<class TUnit>
inline bool resolveKeyedGroup(std::false_type, ResidentImage*, AbsOffType, AbsOffType, ParallelGroupOf<TUnit>&) {
    return false;
}

// Keyed first: on a unit declaring both types the target's own membership
// decides; a keyed table's entry groups come before the record walk.
template<class TUnit>
inline bool resolveParallelGroup(ResidentImage* image,
                                 AbsOffType unitOffset,
                                 AbsOffType targetOffset,
                                 ParallelGroupOf<TUnit>& group) {
    if (resolveKeyedGroup<TUnit>(std::integral_constant<bool, IsKeyedTable<TUnit>::value>{},
                                 image,
                                 unitOffset,
                                 targetOffset,
                                 group)) {
        return true;
    }
    group = ParallelGroupOf<TUnit>{};  // a failed keyed resolve leaves the capture's partial writes behind
    typedef std::integral_constant<bool, IsKeyedTable<TUnit>::value && ColumnsOf<TUnit>::kAnchorColumnsLength != 0> EntryGroups;
    if (resolveEntryGroup<TUnit>(EntryGroups{}, image, unitOffset, targetOffset, group)) {
        return true;
    }
    return resolveAnchorGroup<TUnit>(image, unitOffset, targetOffset, group);
}

// `present[i]` marks the members the edit touches; absent columns stay
// absent; any other divergence refuses. A matrix is present at exactly
// rows x width cells.
template<std::size_t Capacity>
inline bool anchorGroupPresence(const ResolvedParallelGroup<Capacity>& group, bool* present) {
    if (group.diverged) {
        return false;
    }
    const LengthType groupLength = group.memberLengths[0];
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        LengthType expected = groupLength;
        if (group.memberShapes[i] != MemberShape::Entry &&
            !numMatrixCells(group.memberRows[i], group.memberColumns[i], expected)) {
            return false;  // a shape no list can hold
        }
        if (group.memberLengths[i] == expected) {
            present[i] = true;
        } else if (group.memberLengths[i] == 0u) {
            present[i] = false;
        } else {
            return false;  // diverged; repair via Propagation::Off
        }
    }
    return true;
}

// The one member edit a cascade step runs on member `i`: the anchor's
// [index, numElements) span scaled to the member's shape. A column edit of a
// matrix is a tail edit of rows x numElements cells around an in-place
// permutation (compaction before a remove, spreading after an insert).
// False when the scaled span leaves the length domain.
struct MemberEdit {
    LengthType index;
    LengthType numElements;
    bool any;  // a zero-cell edit (an empty axis) is skipped, never issued
};

template<std::size_t Capacity>
inline bool memberEditOf(const ResolvedParallelGroup<Capacity>& group,
                         std::size_t i,
                         LengthType index,
                         LengthType numElements,
                         bool isInsert,
                         MemberEdit& edit) {
    const LengthType kMax = ~LengthType{0};
    switch (group.memberShapes[i]) {
    case MemberShape::Entry:
        edit = MemberEdit{index, numElements, true};
        return true;
    case MemberShape::MatrixRows: {
        const LengthType width = group.memberColumns[i];
        if (width == 0u) {
            edit = MemberEdit{0u, 0u, false};
            return true;
        }
        if (numElements > kMax / width || index > kMax / width) {
            return false;
        }
        edit = MemberEdit{index * width, numElements * width, true};
        return true;
    }
    case MemberShape::MatrixColumns: {
        const LengthType rows = group.memberRows[i];
        if (rows == 0u) {
            edit = MemberEdit{0u, 0u, false};
            return true;
        }
        if (numElements > kMax / rows) {
            return false;
        }
        const LengthType cells = rows * numElements;
        const LengthType length = group.memberLengths[i];
        if (isInsert) {
            if (cells > kMax - length) {
                return false;
            }
            edit = MemberEdit{length, cells, true};
        } else {
            edit = MemberEdit{length - cells, cells, true};
        }
        return true;
    }
    }
    return false;
}

// Anchor index `index` as member `i`'s cell index: an entry's own, a matrix
// row's first cell. False when the product leaves the length domain. A
// matrix column has no flat index: its edits are tail edits around an
// in-place permutation.
template<std::size_t Capacity>
inline bool memberCellIndex(const ResolvedParallelGroup<Capacity>& group, std::size_t i, LengthType index, LengthType& cell) {
    if (group.memberShapes[i] != MemberShape::MatrixRows) {
        cell = index;
        return true;
    }
    const LengthType width = group.memberColumns[i];
    if (width != 0u && index > ~LengthType{0} / width) {
        return false;
    }
    cell = index * width;
    return true;
}

// The matrix cells themselves (data position, element size, length) for
// the in-place column permutation.
struct MatrixCells {
    AbsOffType data;
    SizeType elementSize;
    LengthType length;
};

template<class TUnit>
inline bool matrixCellsOf(ResidentImage* image, AbsOffType unitOffset, AbsOffType abs, MatrixCells& cells) {
    ColumnLocator column{image, abs};
    walkContaining<TUnit>(image, unitOffset, column);
    if (!column.found) {
        return false;
    }
    cells = MatrixCells{column.dataAbsOffset, column.elementSize, column.length};
    return true;
}

inline void moveCells(ResidentImage* image, const MatrixCells& cells, LengthType to, LengthType from, LengthType numCells) {
    if (numCells != 0u && to != from) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        std::memmove(image->get(cells.data + to * cells.elementSize),
                     image->get(cells.data + from * cells.elementSize),
                     static_cast<std::size_t>(numCells * cells.elementSize));
        N2IO_IGNORE_USELESS_CAST_POP
    }
}

// Drops columns [column, column + numColumns) of every row of a rows x width
// matrix, survivors packed to the front; the vacated tail is the cascade's
// tail remove.
inline void compactMatrixColumns(ResidentImage* image,
                                 const MatrixCells& cells,
                                 LengthType rows,
                                 LengthType width,
                                 LengthType column,
                                 LengthType numColumns) {
    const LengthType newWidth = width - numColumns;
    for (LengthType r = 0; r < rows; ++r) {
        moveCells(image, cells, r * newWidth, r * width, column);
        moveCells(image, cells, r * newWidth + column, r * width + column + numColumns, width - column - numColumns);
    }
    nextOwningUnitGeneration(image, cells.data, cells.data + rows * width * cells.elementSize);
}

// Opens `numColumns` zero columns at `column` of every row of a rows x width
// matrix, the cells having grown by rows x numColumns at the tail (the cascade's
// tail insert): rows spread back to front.
inline void spreadMatrixColumns(ResidentImage* image,
                                const MatrixCells& cells,
                                LengthType rows,
                                LengthType width,
                                LengthType column,
                                LengthType numColumns) {
    const LengthType newWidth = width + numColumns;
    for (LengthType r = rows; r > 0; --r) {
        const LengthType row = r - 1;
        moveCells(image, cells, row * newWidth + column + numColumns, row * width + column, width - column);
        moveCells(image, cells, row * newWidth, row * width, column);
        N2IO_IGNORE_USELESS_CAST_PUSH
        std::memset(image->get(cells.data + (row * newWidth + column) * cells.elementSize),
                    0,
                    static_cast<std::size_t>(numColumns * cells.elementSize));
        N2IO_IGNORE_USELESS_CAST_POP
    }
    nextOwningUnitGeneration(image, cells.data, cells.data + rows * newWidth * cells.elementSize);
}

// Moves columns [from, from + numColumns) of every row of a rows x width matrix
// so they start at `to`, the displaced columns shifting the other way: one
// in-place rotation per row.
inline void rotateMatrixColumns(ResidentImage* image,
                                const MatrixCells& cells,
                                LengthType rows,
                                LengthType width,
                                LengthType from,
                                LengthType to,
                                LengthType numColumns) {
    const SizeType e = cells.elementSize;
    N2IO_IGNORE_USELESS_CAST_PUSH
    for (LengthType r = 0; r < rows; ++r) {
        char* row = image->get(cells.data + r * width * e);
        if (to < from) {
            std::rotate(row + static_cast<std::size_t>(to * e),
                        row + static_cast<std::size_t>(from * e),
                        row + static_cast<std::size_t>((from + numColumns) * e));
        } else {
            std::rotate(row + static_cast<std::size_t>(from * e),
                        row + static_cast<std::size_t>((from + numColumns) * e),
                        row + static_cast<std::size_t>((to + numColumns) * e));
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
    nextOwningUnitGeneration(image, cells.data, cells.data + rows * width * e);
}

// Fills the `numColumns` columns a spread opened at `dstColumn` of every row of
// the rows x dstWidth destination from columns [srcColumn, srcColumn +
// numColumns) of the rows x srcWidth source. Within ONE matrix (`src` is `dst`)
// the source columns that followed dstColumn sit `numColumns` further right
// since the spread.
inline void fillMatrixColumns(ResidentImage* image,
                              const MatrixCells& dst,
                              LengthType rows,
                              LengthType dstWidth,
                              LengthType dstColumn,
                              LengthType numColumns,
                              const MatrixCells& src,
                              LengthType srcWidth,
                              LengthType srcColumn) {
    const bool same = src.data == dst.data;
    for (LengthType r = 0; r < rows; ++r) {
        for (LengthType k = 0; k < numColumns; ++k) {
            const LengthType column = srcColumn + k;
            const LengthType from = same && column >= dstColumn ? column + numColumns : column;
            N2IO_IGNORE_USELESS_CAST_PUSH
            std::memcpy(image->get(dst.data + (r * dstWidth + dstColumn + k) * dst.elementSize),
                        image->get(src.data + (r * srcWidth + from) * src.elementSize),
                        static_cast<std::size_t>(dst.elementSize));
            N2IO_IGNORE_USELESS_CAST_POP
        }
    }
    nextOwningUnitGeneration(image, dst.data, dst.data + rows * dstWidth * dst.elementSize);
}

// A matrix member carried between two groups must agree on the OTHER axis:
// a row carries width cells, a column rows cells - content cannot be
// invented for a wider destination nor dropped into a narrower one.
template<std::size_t Capacity>
inline bool matrixShapesAgree(const ResolvedParallelGroup<Capacity>& src,
                              const ResolvedParallelGroup<Capacity>& dst,
                              std::size_t i) {
    switch (src.memberShapes[i]) {
    case MemberShape::Entry:
        return dst.memberShapes[i] == MemberShape::Entry;
    case MemberShape::MatrixRows:
        return dst.memberShapes[i] == MemberShape::MatrixRows && src.memberColumns[i] == dst.memberColumns[i];
    case MemberShape::MatrixColumns:
        return dst.memberShapes[i] == MemberShape::MatrixColumns && src.memberRows[i] == dst.memberRows[i];
    }
    return false;
}

// True when `targetOffset` names a matrix member of the group: the matrix
// is edited through its anchors, the axis is ambiguous at the matrix itself.
template<std::size_t Capacity>
inline bool targetsMatrix(const ResolvedParallelGroup<Capacity>& group, AbsOffType targetOffset) {
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if (group.memberAbs[i] == targetOffset && group.memberShapes[i] != MemberShape::Entry) {
            return true;
        }
    }
    return false;
}

// Presence under the group's own policy: keyed strict, anchor
// absent-tolerant. `present` is filled for anchor groups only - a keyed
// group's members are all present by contract.
template<std::size_t Capacity>
inline bool parallelGroupPresence(const ResolvedParallelGroup<Capacity>& group, bool* present) {
    if (group.keyed) {
        for (std::size_t i = 1; i < group.kCapacity && i < group.numMembers; ++i) {
            if (group.memberLengths[i] != group.memberLengths[0]) {
                return false;  // diverged table; repair via Propagation::Off
            }
        }
        return true;
    }
    return anchorGroupPresence(group, present);
}

template<class TUnit>
inline bool isParallelGroupMember(ResidentImage* image, AbsOffType unitOffset, AbsOffType targetOffset) {
    ParallelGroupOf<TUnit> group;
    return resolveParallelGroup<TUnit>(image, unitOffset, targetOffset, group);
}

// One cascade step: member `i` of the group, its unit now at `unitNow`,
// takes the scaled `edit` of anchor span [index, index + numElements). A matrix
// column member compacts its cells before the tail remove and spreads
// them (zero columns) after the tail insert; `foreign` sources an insert's
// entries (0 = fresh). After the cascade's preflight the step cannot
// refuse; the unit end is re-fetched as Index::size changes. False only on
// the asserted refusal.
template<class TUnit>
inline bool cascadeMemberEdit(ResidentImage* image,
                              AbsOffType unitNow,
                              const ParallelGroupOf<TUnit>& group,
                              std::size_t i,
                              const MemberEdit& edit,
                              LengthType index,
                              LengthType numElements,
                              bool isInsert,
                              AbsOffType foreign,
                              SizeType regionSize) {
    const AbsOffType memberAbs = memberAbsNow(image, unitNow, group, i);
    const bool columnEdit = group.memberShapes[i] == MemberShape::MatrixColumns;
    MatrixCells cells{};
    if (columnEdit) {
        const bool located = matrixCellsOf<TUnit>(image, unitNow, memberAbs, cells);
        assert(located && "group cascade: matrix member lost after preflight");
        N2IO_ASSUME_TRUE(located);
        if (!isInsert) {
            compactMatrixColumns(image, cells, group.memberRows[i], group.memberColumns[i], index, numElements);
        }
    }
    auto* index_ = indexTableOf(image)->get(unitNow, image->get(0));
    assert(index_ != nullptr && "group cascade: unit lost from IndexTable mid-sequence");
    N2IO_ASSUME_TRUE(index_ != nullptr);
    const AbsOffType unitEnd = unitNow + index_->size;
    const auto result =
        editArrayWithin<TUnit>(image, unitNow, unitEnd, memberAbs, edit.index, edit.numElements, isInsert, foreign, regionSize);
    if (!result.applied) {
        return false;
    }
    if (result.shiftDelta != 0 && !result.committed) {
        commitUnitDelta(image, memberAbs, result.shiftDelta);
    }
    if (columnEdit && isInsert) {
        const bool located = matrixCellsOf<TUnit>(image, unitNow, memberAbsNow(image, unitNow, group, i), cells);
        assert(located && "group cascade: matrix member lost after its tail insert");
        N2IO_ASSUME_TRUE(located);
        spreadMatrixColumns(image, cells, group.memberRows[i], group.memberColumns[i], index, numElements);
    }
    return true;
}

// Whole-entry edit across one parallel group, all-or-nothing. On a keyed
// group the ids column runs first (assign / tombstone) behind its ordinal
// preflight.
template<class TUnit>
inline PropagationResult propagateEditWithin(ResidentImage* image,
                                             AbsOffType unitOffset,
                                             AbsOffType targetOffset,
                                             LengthType index,
                                             LengthType numElements,
                                             bool isInsert) {
    ParallelGroupOf<TUnit> group;
    if (!resolveParallelGroup<TUnit>(image, unitOffset, targetOffset, group)) {
        return PropagationResult{PropagationOutcome::NotTable, targetOffset};
    }
    bool present[ParallelGroupOf<TUnit>::kCapacity] = {};
    if (!parallelGroupPresence(group, present)) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    if (targetsMatrix(group, targetOffset)) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    const auto oldLength = group.memberLengths[0];
    const bool inRange = numElements > 0u && (isInsert ? (index <= oldLength && numElements <= ~LengthType{0} - oldLength)
                                                       : (index < oldLength && numElements <= oldLength - index));
    if (!inRange) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    if (group.keyed && isInsert &&
        (numElements > static_cast<LengthType>(std::numeric_limits<std::uint32_t>::max()) ||
         !hasNextOrdinals(image, group.space.objectType(), static_cast<std::uint32_t>(numElements)))) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};  // see preflightInsert: the cast must not wrap
    }
    SizeType growth = group.keyed && isInsert ? slotMapGrowthBound(numElements) : 0u;
    SizeType regionSizes[ParallelGroupOf<TUnit>::kCapacity] = {};
    MemberEdit edits[ParallelGroupOf<TUnit>::kCapacity] = {};
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if (!(group.keyed || present[i])) {
            continue;
        }
        if (!memberEditOf(group, i, index, numElements, isInsert, edits[i])) {
            return PropagationResult{PropagationOutcome::Refused, targetOffset};
        }
        if (!edits[i].any) {
            continue;
        }
        const LengthType newLength =
            isInsert ? group.memberLengths[i] + edits[i].numElements : group.memberLengths[i] - edits[i].numElements;
        if (newLength > group.memberMaxLengths[i]) {
            return PropagationResult{PropagationOutcome::Refused,
                                     targetOffset};  // byte-domain overflow on a later member must refuse the WHOLE cascade
        }
        const MemberMeasure measure =
            measureMemberEdit<TUnit>(image, unitOffset, group, i, edits[i].index, edits[i].numElements, isInsert, 0);
        if (!measure.ok || !accumulateGrowth(growth, measure.growth)) {
            return PropagationResult{PropagationOutcome::Refused, targetOffset};
        }
        regionSizes[i] = measure.regionSize;
    }
    // The whole cascade's footprint up front - every member's workspace,
    // not just its final slot: a later member's allocation failure must not
    // leave the earlier members already edited.
    if (!reserveGrowth(image, growth)) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if ((!group.keyed && !present[i]) || !edits[i].any) {
            continue;
        }
        if (!cascadeMemberEdit<TUnit>(image, unitOffset, group, i, edits[i], index, numElements, isInsert, 0, regionSizes[i])) {
            assert(false && "group cascade: member edit refused after preflight");
            return PropagationResult{PropagationOutcome::Refused, targetOffset};
        }
    }
    return PropagationResult{PropagationOutcome::Applied, targetAbsNow<TUnit>(image, unitOffset, group, targetOffset)};
}

// A single-length resize on a group member IS a whole-group tail edit.
// Keyed groups gate the applied no-op on consistency; anchor groups add
// the targeted-absent materialization affordance.
template<class TUnit>
inline PropagationResult propagateResizeWithin(ResidentImage* image,
                                               AbsOffType unitOffset,
                                               AbsOffType targetOffset,
                                               LengthType newLength) {
    ParallelGroupOf<TUnit> group;
    if (!resolveParallelGroup<TUnit>(image, unitOffset, targetOffset, group)) {
        return PropagationResult{PropagationOutcome::NotTable, targetOffset};
    }
    const LengthType groupLength = group.memberLengths[0];
    if (!group.keyed) {
        bool present[ParallelGroupOf<TUnit>::kCapacity] = {};
        if (!parallelGroupPresence(group, present)) {
            return PropagationResult{PropagationOutcome::Refused, targetOffset};
        }
        LengthType targetLength = 0;
        bool matrixTarget = false;
        LengthType matrixShape = 0;  // the cell count the anchors imply
        for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
            if (group.memberAbs[i] == targetOffset) {
                targetLength = group.memberLengths[i];
                matrixTarget = group.memberShapes[i] != MemberShape::Entry;
                if (matrixTarget && !numMatrixCells(group.memberRows[i], group.memberColumns[i], matrixShape)) {
                    return PropagationResult{PropagationOutcome::Refused, targetOffset};  // a shape no list can hold
                }
            }
        }
        // A matrix target: the consistent no-op, or materializing an absent
        // matrix at the shape its anchors imply (rows x columns); every other
        // edit through it refuses.
        if (matrixTarget) {
            if (newLength == targetLength) {
                return PropagationResult{PropagationOutcome::Applied, targetOffset};
            }
            if (targetLength != 0u || newLength == 0u || newLength != matrixShape) {
                return PropagationResult{PropagationOutcome::Refused, targetOffset};
            }
            targetLength = 0u;  // falls to the materializing resize below
        }
        // Materializes at the group's length alone; any other length is the
        // tail edit below.
        if (targetLength == 0u && groupLength != 0u && (matrixTarget || newLength == groupLength)) {
            auto* index_ = indexTableOf(image)->get(unitOffset, image->get(0));
            assert(index_ != nullptr && "group cascade: unit lost from IndexTable");
            N2IO_ASSUME_TRUE(index_ != nullptr);
            const AbsOffType unitEnd = unitOffset + index_->size;
            // One member edit, judged whole by resizeArrayWithin before any
            // byte moves: the length ceiling and the reservation. A store
            // that cannot grow is an input condition, so its refusal is this
            // path's verdict.
            const auto result = resizeArrayWithin<TUnit>(image, unitOffset, unitEnd, targetOffset, &newLength, 1u);
            if (!result.applied) {
                return PropagationResult{PropagationOutcome::Refused, targetOffset};
            }
            if (result.shiftDelta != 0 && !result.committed) {
                commitUnitDelta(image, targetOffset, result.shiftDelta);
            }
            return PropagationResult{PropagationOutcome::Applied, targetOffset};
        }
    } else if (newLength == groupLength) {
        // Consistency still gates the applied no-op: a diverged table must
        // route through Propagation::Off repair.
        bool present[ParallelGroupOf<TUnit>::kCapacity] = {};
        if (!parallelGroupPresence(group, present)) {
            return PropagationResult{PropagationOutcome::Refused, targetOffset};
        }
        return PropagationResult{PropagationOutcome::Applied, targetOffset};
    }
    if (newLength == groupLength) {
        return PropagationResult{PropagationOutcome::Applied, targetOffset};  // applied no-op on a consistent group
    }
    if (newLength > groupLength) {
        return propagateEditWithin<TUnit>(image, unitOffset, targetOffset, groupLength, newLength - groupLength, true);
    }
    return propagateEditWithin<TUnit>(image, unitOffset, targetOffset, newLength, groupLength - newLength, false);
}

// Whole-entry move across one parallel group: no assign / tombstone on any
// type; the keyed ids column's ordinal map follows the moved slots. A
// matrix row member moves its row blocks (one leaf rotation), a matrix
// column member rotates every row's cells in place.
template<class TUnit>
inline PropagationResult propagateMoveWithin(ResidentImage* image,
                                             AbsOffType unitOffset,
                                             AbsOffType targetOffset,
                                             LengthType from,
                                             LengthType to,
                                             LengthType numElements) {
    ParallelGroupOf<TUnit> group;
    if (!resolveParallelGroup<TUnit>(image, unitOffset, targetOffset, group)) {
        return PropagationResult{PropagationOutcome::NotTable, targetOffset};
    }
    bool present[ParallelGroupOf<TUnit>::kCapacity] = {};
    if (!parallelGroupPresence(group, present) || targetsMatrix(group, targetOffset)) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    const auto length = group.memberLengths[0];
    const bool inRange = numElements > 0u && numElements <= length && from <= length - numElements && to <= length - numElements;
    if (!inRange) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    if (from == to) {
        return PropagationResult{PropagationOutcome::Applied, targetOffset};  // applied no-op on a consistent group
    }
    SizeType growth = 0u;
    SizeType regionSizes[ParallelGroupOf<TUnit>::kCapacity] = {};
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if ((group.keyed || present[i]) && group.memberShapes[i] == MemberShape::Entry) {
            const MemberMeasure measure = measureMemberMove<TUnit>(image, unitOffset, group, i, from, to, numElements);
            if (!measure.ok || !accumulateGrowth(growth, measure.growth)) {
                return PropagationResult{PropagationOutcome::Refused, targetOffset};
            }
            regionSizes[i] = measure.regionSize;
        }
    }
    if (!reserveGrowth(image, growth)) {
        return PropagationResult{PropagationOutcome::Refused, targetOffset};
    }
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if (!group.keyed && !present[i]) {
            continue;
        }
        const AbsOffType memberAbs = memberAbsNow(image, unitOffset, group, i);
        if (group.memberShapes[i] == MemberShape::MatrixColumns) {
            if (group.memberRows[i] == 0u) {
                continue;  // no cells
            }
            MatrixCells cells{};
            const bool located = matrixCellsOf<TUnit>(image, unitOffset, memberAbs, cells);
            assert(located && "group cascade: matrix member lost after preflight");
            N2IO_ASSUME_TRUE(located);
            rotateMatrixColumns(image, cells, group.memberRows[i], group.memberColumns[i], from, to, numElements);
            continue;
        }
        // A present matrix stays in the length domain by its shape, so the
        // row scaling cannot fail; its cells are scalar by declaration
        // (DispositionRules::MatrixCells), so the move is the leaf rotation and no region
        // measure is handed down.
        LengthType fromCell = 0u;
        LengthType toCell = 0u;
        LengthType numCells = 0u;
        N2IO_UNUSED(memberCellIndex(group, i, from, fromCell));
        N2IO_UNUSED(memberCellIndex(group, i, to, toCell));
        N2IO_UNUSED(memberCellIndex(group, i, numElements, numCells));
        if (numCells == 0u) {
            continue;  // a matrix row of width 0
        }
        auto* index_ = indexTableOf(image)->get(unitOffset, image->get(0));
        assert(index_ != nullptr && "group cascade: unit lost from IndexTable mid-sequence");
        N2IO_ASSUME_TRUE(index_ != nullptr);
        const AbsOffType unitEnd = unitOffset + index_->size;
        const auto result =
            moveArrayWithin<TUnit>(image,
                                   unitOffset,
                                   unitEnd,
                                   memberAbs,
                                   fromCell,
                                   toCell,
                                   numCells,
                                   group.memberShapes[i] == MemberShape::Entry ? regionSizes[i] : kRegionUnmeasured);
        if (!result.applied) {
            assert(false && "group cascade: member move refused after preflight");
            return PropagationResult{PropagationOutcome::Refused, targetOffset};
        }
        if (result.shiftDelta != 0 && !result.committed) {
            commitUnitDelta(image, memberAbs, result.shiftDelta);
        }
    }
    return PropagationResult{PropagationOutcome::Applied, targetAbsNow<TUnit>(image, unitOffset, group, targetOffset)};
}

// Cross-unit cascades over one parallel group (same unit, or the same
// group in another unit of the family), keyed-first like the within forms.
//
// COPY duplicates the entries at dstIndex, sources intact. Identities are
// never duplicated: a keyed ids column ASSIGNS fresh PersistentIds for the
// copies while every other member's content is carried; anchor members are
// carried VERBATIM, the anchor's values included.
//
// MOVE is phase 1 foreign-sourced inserts at the destination, phase 2
// source-span removes - the sources stay intact as phase 1's copy source.
// A keyed ids column adopts the travelled ordinals on insert and tombstones
// them on remove; between the phases each travelled ordinal is
// INTENTIONALLY registered in BOTH units' maps - safe because the
// preflights make every edit from here on infallible (asserted), so nothing
// can abort and no reader runs mid-sequence. Do not "fix" phase 1 to
// tombstone eagerly: the source entries must stay intact as its copy source.
//
// A nested anchor group (a grouped record row) resolves on each side from
// its own header, so its members carry their own unit-relative offsets per
// side.
//
// Per-member presence must AGREE across an anchor pair: present->present
// edits, absent->absent skips, a mixed pair refuses - content cannot be
// invented for an absent source nor dropped into an absent destination; a
// present matrix pair agrees on its other axis too.
//
// A matrix member travels by the span its anchor scales to: a row member's
// span is its row blocks (foreign-sourced like any entry), a column
// member's a tail insert of rows x numElements fresh cells spread open at the
// destination column and filled from the source's columns - the source
// matrix located again after the insert, which may have moved it.

// Fills `present` from the SOURCE side after verifying both sides are
// consistent under the group's policy and agree.
template<std::size_t Capacity>
inline bool parallelGroupsAcrossPresence(const ResolvedParallelGroup<Capacity>& src,
                                         const ResolvedParallelGroup<Capacity>& dst,
                                         bool* present) {
    bool dstPresent[Capacity] = {};
    if (!parallelGroupPresence(src, present) || !parallelGroupPresence(dst, dstPresent)) {
        return false;
    }
    for (std::size_t i = 0; i < src.kCapacity && i < src.numMembers; ++i) {
        if (present[i] != dstPresent[i] || ((src.keyed || present[i]) && !matrixShapesAgree(src, dst, i))) {
            return false;
        }
    }
    return true;
}

// The scaled source span, destination span and foreign source of member
// `i` for a copy of anchor span [srcIndex, srcIndex + numElements) to dstIndex;
// false when a span leaves the length domain. A matrix column member's
// insert is fresh (`foreign` 0): its content arrives by the fill.
struct MemberCarry {
    MemberEdit dstEdit;
    LengthType srcCell;
    bool fill;  // a matrix column member: spread, then fill from the source
};

template<std::size_t Capacity>
inline bool memberCarryOf(const ResolvedParallelGroup<Capacity>& src,
                          const ResolvedParallelGroup<Capacity>& dst,
                          std::size_t i,
                          LengthType srcIndex,
                          LengthType dstIndex,
                          LengthType numElements,
                          MemberCarry& carry) {
    carry.fill = dst.memberShapes[i] == MemberShape::MatrixColumns;
    return memberEditOf(dst, i, dstIndex, numElements, /*isInsert=*/true, carry.dstEdit) &&
           memberCellIndex(src, i, srcIndex, carry.srcCell);
}

// NotTable when the member is in no group on either side; Refused for a
// one-sided group; Applied means both sides resolved, each from its own
// header (a nested group's members sit at unit-relative offsets of their
// own on each side). Same-unit duplication is the copy verb's across form.
template<class TUnit>
inline PropagationOutcome resolveParallelGroupsAcross(ResidentImage* image,
                                                      AbsOffType srcUnitOffset,
                                                      AbsOffType dstUnitOffset,
                                                      AbsOffType srcMemberOffset,
                                                      AbsOffType dstMemberOffset,
                                                      ParallelGroupOf<TUnit>& src,
                                                      ParallelGroupOf<TUnit>& dst) {
    const bool sameUnit = srcUnitOffset == dstUnitOffset;
    if (resolveKeyedGroup<TUnit>(std::integral_constant<bool, IsKeyedTable<TUnit>::value>{},
                                 image,
                                 srcUnitOffset,
                                 srcUnitOffset + srcMemberOffset,
                                 src)) {
        if (sameUnit) {
            dst = src;
            return PropagationOutcome::Applied;
        }
        if (resolveKeyedGroup<TUnit>(std::integral_constant<bool, IsKeyedTable<TUnit>::value>{},
                                     image,
                                     dstUnitOffset,
                                     dstUnitOffset + dstMemberOffset,
                                     dst)) {
            return PropagationOutcome::Applied;
        }
    }
    // A failed keyed resolve leaves the capture's partial writes behind on
    // either side.
    src = ParallelGroupOf<TUnit>{};
    dst = ParallelGroupOf<TUnit>{};
    typedef std::integral_constant<bool, IsKeyedTable<TUnit>::value && ColumnsOf<TUnit>::kAnchorColumnsLength != 0> EntryGroups;
    const bool srcGrouped = resolveEntryGroup<TUnit>(EntryGroups{}, image, srcUnitOffset, srcUnitOffset + srcMemberOffset, src) ||
                            resolveAnchorGroup<TUnit>(image, srcUnitOffset, srcUnitOffset + srcMemberOffset, src);
    const bool dstGrouped =
        sameUnit ? srcGrouped
                 : (resolveEntryGroup<TUnit>(EntryGroups{}, image, dstUnitOffset, dstUnitOffset + dstMemberOffset, dst) ||
                    resolveAnchorGroup<TUnit>(image, dstUnitOffset, dstUnitOffset + dstMemberOffset, dst));
    if (!srcGrouped && !dstGrouped) {
        return PropagationOutcome::NotTable;
    }
    if (!srcGrouped || !dstGrouped) {
        return PropagationOutcome::Refused;  // one-sided group: unsupported propagated form
    }
    if (sameUnit) {
        dst = src;
    }
    return PropagationOutcome::Applied;
}

// `freshIdsMember0` marks the keyed copy's ids column, which assigns
// instead of carrying - its assign preflight is the only legitimate refusal
// and fires on the FIRST member, before any mutation. Both unit positions
// and both members' headers are re-resolved per member.
template<class TUnit>
inline PropagationOutcome runGroupAcrossInserts(ResidentImage* image,
                                                const QualifiedUnitKey& srcKey,
                                                const QualifiedUnitKey& dstKey,
                                                const ParallelGroupOf<TUnit>& src,
                                                const ParallelGroupOf<TUnit>& dst,
                                                const bool* present,
                                                const MemberCarry* carries,
                                                LengthType srcIndex,
                                                LengthType dstIndex,
                                                LengthType numElements,
                                                bool freshIdsMember0,
                                                const SizeType* regionSizes) {
    for (std::size_t i = 0; i < dst.kCapacity && i < dst.numMembers; ++i) {
        if ((!dst.keyed && !present[i]) || !carries[i].dstEdit.any) {
            continue;
        }
        AbsOffType srcUnit = offsetOfUnit(image, srcKey);
        AbsOffType dstUnit = offsetOfUnit(image, dstKey);
        AbsOffType foreign = 0;
        if (!(freshIdsMember0 && i == 0) && !carries[i].fill) {
            ColumnLocator srcColumn{image, memberAbsNow(image, srcUnit, src, i)};
            walkContaining<TUnit>(image, srcUnit, srcColumn);
            assert(srcColumn.found && "group cascade: source column lost mid-sequence");
            foreign = srcColumn.dataAbsOffset + carries[i].srcCell * srcColumn.elementSize;
        }
        if (!cascadeMemberEdit<TUnit>(image,
                                      dstUnit,
                                      dst,
                                      i,
                                      carries[i].dstEdit,
                                      dstIndex,
                                      numElements,
                                      /*isInsert=*/true,
                                      foreign,
                                      regionSizes[i])) {
            assert(freshIdsMember0 && i == 0 && "group cascade: content insert refused after preflight");
            return PropagationOutcome::Refused;
        }
        if (carries[i].fill) {
            srcUnit = offsetOfUnit(image, srcKey);
            dstUnit = offsetOfUnit(image, dstKey);
            MatrixCells srcCells{};
            MatrixCells dstCells{};
            const bool located = matrixCellsOf<TUnit>(image, srcUnit, memberAbsNow(image, srcUnit, src, i), srcCells) &&
                                 matrixCellsOf<TUnit>(image, dstUnit, memberAbsNow(image, dstUnit, dst, i), dstCells);
            assert(located && "group cascade: matrix member lost after its tail insert");
            N2IO_ASSUME_TRUE(located);
            const LengthType dstWidth = dst.memberColumns[i] + numElements;
            const LengthType srcWidth = srcCells.data == dstCells.data ? dstWidth : src.memberColumns[i];
            fillMatrixColumns(image, dstCells, dst.memberRows[i], dstWidth, dstIndex, numElements, srcCells, srcWidth, srcIndex);
        }
    }
    return PropagationOutcome::Applied;
}

// Phase 2 of the move; a keyed ids column tombstones the travelled ordinals here.
template<class TUnit>
inline PropagationOutcome runGroupAcrossRemoves(ResidentImage* image,
                                                const QualifiedUnitKey& srcKey,
                                                const ParallelGroupOf<TUnit>& group,
                                                const bool* present,
                                                const MemberEdit* edits,
                                                LengthType srcIndex,
                                                LengthType numElements,
                                                const SizeType* regionSizes) {
    for (std::size_t i = 0; i < group.kCapacity && i < group.numMembers; ++i) {
        if ((!group.keyed && !present[i]) || !edits[i].any) {
            continue;
        }
        const AbsOffType srcUnit = offsetOfUnit(image, srcKey);
        if (!cascadeMemberEdit<
                TUnit>(image, srcUnit, group, i, edits[i], srcIndex, numElements, /*isInsert=*/false, 0, regionSizes[i])) {
            assert(false && "group cascade: source remove refused after preflight");
            return PropagationOutcome::Refused;
        }
    }
    return PropagationOutcome::Applied;
}

// The destination preflight of a copy, or of a move's phase 1: every
// carried member's spans, byte ceiling and workspace, the latter summed
// into `growth`. The destination insert carries the source entries' nested
// payload, so its workspace is measured against that source. False = the
// cascade refuses, nothing mutated.
template<class TUnit>
inline bool measureGroupAcrossInserts(ResidentImage* image,
                                      AbsOffType srcUnitOffset,
                                      AbsOffType dstUnitOffset,
                                      const ParallelGroupOf<TUnit>& src,
                                      const ParallelGroupOf<TUnit>& dst,
                                      const bool* present,
                                      LengthType srcIndex,
                                      LengthType dstIndex,
                                      LengthType numElements,
                                      MemberCarry* carries,
                                      SizeType* regions,
                                      SizeType& growth) {
    for (std::size_t i = 0; i < dst.kCapacity && i < dst.numMembers; ++i) {
        if (!(dst.keyed || present[i])) {
            continue;
        }
        if (!memberCarryOf(src, dst, i, srcIndex, dstIndex, numElements, carries[i])) {
            return false;
        }
        const MemberEdit& edit = carries[i].dstEdit;
        if (!edit.any) {
            continue;
        }
        if (dst.memberLengths[i] > dst.memberMaxLengths[i] || edit.numElements > dst.memberMaxLengths[i] - dst.memberLengths[i]) {
            return false;  // byte-domain overflow on a destination member
        }
        const AbsOffType foreign =
            carries[i].fill ? 0u : foreignSourceOf<TUnit>(image, srcUnitOffset, src.memberAbs[i], carries[i].srcCell);
        const MemberMeasure measure =
            measureMemberEdit<TUnit>(image, dstUnitOffset, dst, i, edit.index, edit.numElements, true, foreign);
        if (!measure.ok || !accumulateGrowth(growth, measure.growth)) {
            return false;
        }
        regions[i] = measure.regionSize;
    }
    return true;
}

template<class TUnit>
inline PropagationResult propagateCopyAcross(ResidentImage* image,
                                             AbsOffType srcUnitOffset,
                                             AbsOffType dstUnitOffset,
                                             AbsOffType srcMemberOffset,
                                             AbsOffType dstMemberOffset,
                                             LengthType srcIndex,
                                             LengthType dstIndex,
                                             LengthType numElements) {
    ParallelGroupOf<TUnit> src;
    ParallelGroupOf<TUnit> dst;
    const auto resolved =
        resolveParallelGroupsAcross<TUnit>(image, srcUnitOffset, dstUnitOffset, srcMemberOffset, dstMemberOffset, src, dst);
    if (resolved != PropagationOutcome::Applied) {
        return PropagationResult{resolved, dstUnitOffset + dstMemberOffset};
    }
    bool present[ParallelGroupOf<TUnit>::kCapacity] = {};
    if (!parallelGroupsAcrossPresence(src, dst, present) || targetsMatrix(src, srcUnitOffset + srcMemberOffset)) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    const bool inRange = numElements > 0u && numElements <= src.memberLengths[0] &&
                         srcIndex <= src.memberLengths[0] - numElements && dstIndex <= dst.memberLengths[0];
    if (!inRange) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    const auto* srcEntry = indexTableOf(image)->get(srcUnitOffset, image->get(0));
    const auto* dstEntry = indexTableOf(image)->get(dstUnitOffset, image->get(0));
    assert(srcEntry != nullptr && dstEntry != nullptr && "group cascade: dispatched units missing from IndexTable");
    if (srcEntry == nullptr || dstEntry == nullptr) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    const QualifiedUnitKey srcKey = qualifiedUnitKeyOf(*srcEntry);
    const QualifiedUnitKey dstKey = qualifiedUnitKeyOf(*dstEntry);
    // Every refusal precedes the footprint reservation: a refused verb
    // mutates nothing and relocates the store only through a rebuild
    // member's measure pass, which reserves its root slot first as the
    // walk's allocator guard.
    // The copied entries are ASSIGNED fresh ids at the destination (the
    // source keeps its own): the ordinal source must hold `numElements` of them
    // (the assign preflight inside the first member's edit fires after the
    // reservation), and the slot-map reserve is the assign bound.
    if (dst.keyed && (numElements > static_cast<LengthType>(std::numeric_limits<std::uint32_t>::max()) ||
                      !hasNextOrdinals(image, dst.space.objectType(), static_cast<std::uint32_t>(numElements)))) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    SizeType growth = dst.keyed ? slotMapGrowthBound(numElements) : 0u;
    MemberCarry carries[ParallelGroupOf<TUnit>::kCapacity] = {};
    SizeType dstRegions[ParallelGroupOf<TUnit>::kCapacity] = {};
    if (!measureGroupAcrossInserts<TUnit>(image,
                                          srcUnitOffset,
                                          dstUnitOffset,
                                          src,
                                          dst,
                                          present,
                                          srcIndex,
                                          dstIndex,
                                          numElements,
                                          carries,
                                          dstRegions,
                                          growth)) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    if (!reserveGrowth(image, growth)) {
        return PropagationResult{PropagationOutcome::Refused,
                                 dstUnitOffset +
                                     dstMemberOffset};  // the destination's whole footprint, before any member is touched
    }
    const PropagationOutcome outcome = runGroupAcrossInserts<TUnit>(image,
                                                                    srcKey,
                                                                    dstKey,
                                                                    src,
                                                                    dst,
                                                                    present,
                                                                    carries,
                                                                    srcIndex,
                                                                    dstIndex,
                                                                    numElements,
                                                                    /*freshIdsMember0=*/src.keyed,
                                                                    dstRegions);
    if (outcome != PropagationOutcome::Applied) {
        return PropagationResult{outcome, dstUnitOffset + dstMemberOffset};
    }
    return PropagationResult{PropagationOutcome::Applied,
                             targetAbsNow<TUnit>(image, offsetOfUnit(image, dstKey), dst, dstUnitOffset + dstMemberOffset)};
}

template<class TUnit>
inline PropagationResult propagateMoveAcross(ResidentImage* image,
                                             AbsOffType srcUnitOffset,
                                             AbsOffType dstUnitOffset,
                                             AbsOffType srcMemberOffset,
                                             AbsOffType dstMemberOffset,
                                             LengthType srcIndex,
                                             LengthType dstIndex,
                                             LengthType numElements) {
    ParallelGroupOf<TUnit> src;
    ParallelGroupOf<TUnit> dst;
    const auto resolved =
        resolveParallelGroupsAcross<TUnit>(image, srcUnitOffset, dstUnitOffset, srcMemberOffset, dstMemberOffset, src, dst);
    if (resolved != PropagationOutcome::Applied) {
        return PropagationResult{resolved, dstUnitOffset + dstMemberOffset};
    }
    bool present[ParallelGroupOf<TUnit>::kCapacity] = {};
    if (!parallelGroupsAcrossPresence(src, dst, present) || targetsMatrix(src, srcUnitOffset + srcMemberOffset)) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    const bool inRange = numElements > 0u && numElements <= src.memberLengths[0] &&
                         srcIndex <= src.memberLengths[0] - numElements && dstIndex <= dst.memberLengths[0];
    if (!inRange) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    const auto* srcEntry = indexTableOf(image)->get(srcUnitOffset, image->get(0));
    const auto* dstEntry = indexTableOf(image)->get(dstUnitOffset, image->get(0));
    assert(srcEntry != nullptr && dstEntry != nullptr && "group cascade: dispatched units missing from IndexTable");
    if (srcEntry == nullptr || dstEntry == nullptr) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    const QualifiedUnitKey srcKey = qualifiedUnitKeyOf(*srcEntry);
    const QualifiedUnitKey dstKey = qualifiedUnitKeyOf(*dstEntry);
    // Every refusal precedes the footprint reservation: a refused verb
    // mutates nothing and relocates the store only through a rebuild
    // member's measure pass, which reserves its root slot first as the
    // walk's allocator guard.
    // One reservation for BOTH phases: the destination inserts collapse to
    // their net growth before the source removes open their workspace, so
    // the peak is the sum, not the larger of the two.
    SizeType growth = 0u;
    if (dst.keyed) {
        const AbsOffType srcIdsAbs = foreignSourceOf<TUnit>(image, srcUnitOffset, src.memberAbs[0], srcIndex);
        growth = slotMapAdoptGrowthBound(image, srcIdsAbs, numElements, dst.space);
    }
    MemberCarry carries[ParallelGroupOf<TUnit>::kCapacity] = {};
    SizeType dstRegions[ParallelGroupOf<TUnit>::kCapacity] = {};
    if (!measureGroupAcrossInserts<TUnit>(image,
                                          srcUnitOffset,
                                          dstUnitOffset,
                                          src,
                                          dst,
                                          present,
                                          srcIndex,
                                          dstIndex,
                                          numElements,
                                          carries,
                                          dstRegions,
                                          growth)) {
        return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
    }
    MemberEdit srcEdits[ParallelGroupOf<TUnit>::kCapacity] = {};
    SizeType srcRegions[ParallelGroupOf<TUnit>::kCapacity] = {};
    for (std::size_t i = 0; i < src.kCapacity && i < src.numMembers; ++i) {
        if (!(src.keyed || present[i])) {
            continue;
        }
        if (!memberEditOf(src, i, srcIndex, numElements, /*isInsert=*/false, srcEdits[i])) {
            return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
        }
        if (!srcEdits[i].any) {
            continue;
        }
        const MemberMeasure measure =
            measureMemberEdit<TUnit>(image, srcUnitOffset, src, i, srcEdits[i].index, srcEdits[i].numElements, false, 0);
        if (!measure.ok || !accumulateGrowth(growth, measure.growth)) {
            return PropagationResult{PropagationOutcome::Refused, dstUnitOffset + dstMemberOffset};
        }
        srcRegions[i] = measure.regionSize;
    }
    if (!reserveGrowth(image, growth)) {
        return PropagationResult{PropagationOutcome::Refused,
                                 dstUnitOffset +
                                     dstMemberOffset};  // the whole operation's footprint, before any member is touched
    }
    auto outcome = runGroupAcrossInserts<TUnit>(image,
                                                srcKey,
                                                dstKey,
                                                src,
                                                dst,
                                                present,
                                                carries,
                                                srcIndex,
                                                dstIndex,
                                                numElements,
                                                /*freshIdsMember0=*/false,
                                                dstRegions);
    if (outcome != PropagationOutcome::Applied) {
        return PropagationResult{outcome, dstUnitOffset + dstMemberOffset};
    }
    outcome = runGroupAcrossRemoves<TUnit>(image, srcKey, src, present, srcEdits, srcIndex, numElements, srcRegions);
    if (outcome != PropagationOutcome::Applied) {
        return PropagationResult{outcome, dstUnitOffset + dstMemberOffset};
    }
    return PropagationResult{PropagationOutcome::Applied,
                             targetAbsNow<TUnit>(image, offsetOfUnit(image, dstKey), dst, dstUnitOffset + dstMemberOffset)};
}

// Single-array cross-unit move (Propagation::Off, or a member of no group):
// foreign-sourced insert, then source-span remove; slot-map ids columns
// still adopt + tombstone.
template<class TUnit>
inline bool moveArrayAcross(ResidentImage* image,
                            AbsOffType srcUnitOffset,
                            AbsOffType dstUnitOffset,
                            AbsOffType srcMemberOffset,
                            AbsOffType dstMemberOffset,
                            LengthType srcIndex,
                            LengthType dstIndex,
                            LengthType numElements) {
    ColumnLocator srcColumn{image, srcUnitOffset + srcMemberOffset};
    walkContaining<TUnit>(image, srcUnitOffset, srcColumn);
    if (!srcColumn.found) {
        return false;
    }
    if (numElements == 0u || numElements > srcColumn.length || srcIndex > srcColumn.length - numElements) {
        return false;
    }
    const AbsOffType foreign = srcColumn.dataAbsOffset + srcIndex * srcColumn.elementSize;

    // Both phases are measured and the whole footprint reserved before the
    // destination moves a byte: the source remove rebuilds the retained
    // payloads, so its workspace can exceed what the insert needed, and a
    // capacity refusal there would leave the span in both units. No
    // registration term, unlike propagateMoveAcross: the destination edit
    // reserves its own adopt bound before its first write, and the one
    // column that registers - a slot map's ids, a leaf - is the same
    // declared column on both sides, so its source remove grows nothing
    // and the registration never competes with the source phase.
    SizeType growth = 0u;
    SizeType dstRegion = 0u;
    SizeType srcRegion = 0u;
    {
        ParallelGroupOf<TUnit> single;
        single.numMembers = 1u;
        single.memberAbs[0] = dstUnitOffset + dstMemberOffset;
        const MemberMeasure dst =
            measureMemberEdit<TUnit>(image, dstUnitOffset, single, 0u, dstIndex, numElements, true, foreign);
        single.memberAbs[0] = srcUnitOffset + srcMemberOffset;
        const MemberMeasure src = measureMemberEdit<TUnit>(image, srcUnitOffset, single, 0u, srcIndex, numElements, false, 0);
        if (!dst.ok || !src.ok || !accumulateGrowth(growth, dst.growth) || !accumulateGrowth(growth, src.growth)) {
            return false;
        }
        dstRegion = dst.regionSize;
        srcRegion = src.regionSize;
    }
    if (!reserveGrowth(image, growth)) {
        return false;
    }

    // The destination insert can shift the source by more than the edited
    // column's delta: the remove re-resolves through the source's qualified key.
    const auto* srcEntryBefore = indexTableOf(image)->get(srcUnitOffset, image->get(0));
    assert(srcEntryBefore != nullptr && "cross move: source unit lost from IndexTable");
    if (srcEntryBefore == nullptr) {
        return false;
    }
    const QualifiedUnitKey srcKey = qualifiedUnitKeyOf(*srcEntryBefore);
    {
        auto* dstIndexEntry = indexTableOf(image)->get(dstUnitOffset, image->get(0));
        assert(dstIndexEntry != nullptr && "cross move: destination unit lost from IndexTable");
        N2IO_ASSUME_TRUE(dstIndexEntry != nullptr);
        const AbsOffType dstUnitEnd = dstUnitOffset + dstIndexEntry->size;
        const auto result = editArrayWithin<TUnit>(image,
                                                   dstUnitOffset,
                                                   dstUnitEnd,
                                                   dstUnitOffset + dstMemberOffset,
                                                   dstIndex,
                                                   numElements,
                                                   /*isInsert=*/true,
                                                   foreign,
                                                   dstRegion);
        if (!result.applied) {
            return false;
        }
        if (result.shiftDelta != 0 && !result.committed) {
            commitUnitDelta(image, dstUnitOffset + dstMemberOffset, result.shiftDelta);
        }
    }
    {
        // On an ids column the moved ordinal is transiently mapped in BOTH
        // units (adopted above, tombstoned here) - intentional.
        const AbsOffType srcUnit = offsetOfUnit(image, srcKey);
        auto* srcIndexEntry = indexTableOf(image)->get(srcUnit, image->get(0));
        assert(srcIndexEntry != nullptr && "cross move: source unit lost from IndexTable");
        N2IO_ASSUME_TRUE(srcIndexEntry != nullptr);
        const AbsOffType srcUnitEnd = srcUnit + srcIndexEntry->size;
        const auto result = editArrayWithin<TUnit>(image,
                                                   srcUnit,
                                                   srcUnitEnd,
                                                   srcUnit + srcMemberOffset,
                                                   srcIndex,
                                                   numElements,
                                                   /*isInsert=*/false,
                                                   0,
                                                   srcRegion);
        if (!result.applied) {
            assert(false && "cross move: source remove refused after a successful destination insert");
            return false;
        }
        if (result.shiftDelta != 0 && !result.committed) {
            commitUnitDelta(image, srcUnit + srcMemberOffset, result.shiftDelta);
        }
    }
    return true;
}

// Single-array copy (Propagation::Off, or a member of no group): a slot-map
// ids column assigns fresh ids instead of copying.
template<class TUnit>
inline bool copyArray(ResidentImage* image,
                      AbsOffType srcUnitOffset,
                      AbsOffType dstUnitOffset,
                      AbsOffType srcMemberOffset,
                      AbsOffType dstMemberOffset,
                      LengthType srcIndex,
                      LengthType dstIndex,
                      LengthType numElements) {
    ColumnLocator srcColumn{image, srcUnitOffset + srcMemberOffset};
    walkContaining<TUnit>(image, srcUnitOffset, srcColumn);
    if (!srcColumn.found) {
        return false;
    }
    if (numElements == 0u || numElements > srcColumn.length || srcIndex > srcColumn.length - numElements) {
        return false;
    }
    AbsOffType foreign = srcColumn.dataAbsOffset + srcIndex * srcColumn.elementSize;
    if (srcColumn.slotMap.matched) {
        foreign = 0;  // the ids column assigns; plain PID columns copy content
    }

    auto* dstIndexEntry = indexTableOf(image)->get(dstUnitOffset, image->get(0));
    assert(dstIndexEntry != nullptr && "copy: destination unit lost from IndexTable");
    N2IO_ASSUME_TRUE(dstIndexEntry != nullptr);
    const AbsOffType dstUnitEnd = dstUnitOffset + dstIndexEntry->size;
    const auto result = editArrayWithin<TUnit>(image,
                                               dstUnitOffset,
                                               dstUnitEnd,
                                               dstUnitOffset + dstMemberOffset,
                                               dstIndex,
                                               numElements,
                                               /*isInsert=*/true,
                                               foreign);
    if (!result.applied) {
        return false;
    }
    if (result.shiftDelta != 0 && !result.committed) {
        commitUnitDelta(image, dstUnitOffset + dstMemberOffset, result.shiftDelta);
    }
    return true;
}

struct UnitCopyDispatcher;

template<class TUnit>
void copyWithin(UnitCopyDispatcher& dispatch);

struct UnitCopyDispatcher {
    ResidentImage* image;
    AbsOffType unitOffset;
    AbsOffType memberOffset;
    LengthType srcIndex;
    LengthType dstIndex;
    LengthType numElements;
    Propagation propagation;
    PropagationResult propagated;
    bool applied;

    template<class TUnit>
    void operator()() {
        copyWithin<TUnit>(*this);
    }
};

template<class TUnit>
void copyWithin(UnitCopyDispatcher& dispatch) {
    if (dispatch.propagation == Propagation::On) {
        dispatch.propagated = propagateCopyAcross<TUnit>(dispatch.image,
                                                         dispatch.unitOffset,
                                                         dispatch.unitOffset,
                                                         dispatch.memberOffset,
                                                         dispatch.memberOffset,
                                                         dispatch.srcIndex,
                                                         dispatch.dstIndex,
                                                         dispatch.numElements);
        if (dispatch.propagated.outcome != PropagationOutcome::NotTable) {
            return;
        }
        if (isSlotMapOrdinalDirectory<TUnit>(dispatch.image, dispatch.unitOffset, dispatch.unitOffset + dispatch.memberOffset)) {
            dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.unitOffset + dispatch.memberOffset};
            return;
        }
    }
    dispatch.applied = copyArray<TUnit>(dispatch.image,
                                        dispatch.unitOffset,
                                        dispatch.unitOffset,
                                        dispatch.memberOffset,
                                        dispatch.memberOffset,
                                        dispatch.srcIndex,
                                        dispatch.dstIndex,
                                        dispatch.numElements);
}

// The across forms' column gate: both headers must name the same declared
// column. The unit-relative offset of a header inside the unit's own bytes
// (a direct member, or a header of a record the unit holds directly) already
// does (and a nested header, at or past sizeof(TUnit), never shares one
// with it), so only two nested headers take the path walk - a nested
// header's offset lands on unrelated bytes in a differently shaped sibling.
template<class TUnit>
inline bool sameDeclaredColumn(ResidentImage* image,
                               AbsOffType srcUnitOffset,
                               AbsOffType dstUnitOffset,
                               AbsOffType srcMemberOffset,
                               AbsOffType dstMemberOffset) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const bool eitherDirect =
        srcMemberOffset < static_cast<AbsOffType>(sizeof(TUnit)) || dstMemberOffset < static_cast<AbsOffType>(sizeof(TUnit));
    N2IO_IGNORE_USELESS_CAST_POP
    if (eitherDirect) {
        return srcMemberOffset == dstMemberOffset;
    }
    ColumnPathLocator<TUnit> src{image, srcUnitOffset + srcMemberOffset};
    walkContaining<TUnit>(image, srcUnitOffset, src);
    if (!src.found) {
        return false;
    }
    ColumnPathLocator<TUnit> dst{image, dstUnitOffset + dstMemberOffset};
    walkContaining<TUnit>(image, dstUnitOffset, dst);
    return dst.found && src.path == dst.path;
}

struct UnitCopyAcrossDispatcher;

template<class TUnit>
void copyAcross(UnitCopyAcrossDispatcher& dispatch);

struct UnitCopyAcrossDispatcher {
    ResidentImage* image;
    AbsOffType srcUnitOffset;
    AbsOffType dstUnitOffset;
    AbsOffType srcMemberOffset;
    AbsOffType dstMemberOffset;
    LengthType srcIndex;
    LengthType dstIndex;
    LengthType numElements;
    Propagation propagation;
    PropagationResult propagated;
    bool applied;

    template<class TUnit>
    void operator()() {
        copyAcross<TUnit>(*this);
    }
};

template<class TUnit>
void copyAcross(UnitCopyAcrossDispatcher& dispatch) {
    if (!sameDeclaredColumn<TUnit>(dispatch.image,
                                   dispatch.srcUnitOffset,
                                   dispatch.dstUnitOffset,
                                   dispatch.srcMemberOffset,
                                   dispatch.dstMemberOffset)) {
        dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.dstUnitOffset + dispatch.dstMemberOffset};
        return;
    }
    if (dispatch.propagation == Propagation::On) {
        dispatch.propagated = propagateCopyAcross<TUnit>(dispatch.image,
                                                         dispatch.srcUnitOffset,
                                                         dispatch.dstUnitOffset,
                                                         dispatch.srcMemberOffset,
                                                         dispatch.dstMemberOffset,
                                                         dispatch.srcIndex,
                                                         dispatch.dstIndex,
                                                         dispatch.numElements);
        if (dispatch.propagated.outcome != PropagationOutcome::NotTable) {
            return;
        }
        if (isSlotMapOrdinalDirectory<TUnit>(dispatch.image,
                                             dispatch.srcUnitOffset,
                                             dispatch.srcUnitOffset + dispatch.srcMemberOffset) ||
            isSlotMapOrdinalDirectory<TUnit>(dispatch.image,
                                             dispatch.dstUnitOffset,
                                             dispatch.dstUnitOffset + dispatch.dstMemberOffset)) {
            dispatch.propagated =
                PropagationResult{PropagationOutcome::Refused, dispatch.dstUnitOffset + dispatch.dstMemberOffset};
            return;
        }
    }
    dispatch.applied = copyArray<TUnit>(dispatch.image,
                                        dispatch.srcUnitOffset,
                                        dispatch.dstUnitOffset,
                                        dispatch.srcMemberOffset,
                                        dispatch.dstMemberOffset,
                                        dispatch.srcIndex,
                                        dispatch.dstIndex,
                                        dispatch.numElements);
}

template<class TSchema>
inline OperationResult copyElement(ResidentImage* image,
                                   AbsOffType targetOffset,
                                   LengthType srcIndex,
                                   LengthType dstIndex,
                                   LengthType numElements,
                                   Propagation propagation) {
    auto* it = indexTableOf(image);
    auto* index_ = it->get(targetOffset, image->get(0));
    if (index_ == nullptr) {
        return OperationResult{false, targetOffset};
    }
    const auto unitOffset = index_->offset(image->get(0));
    UnitCopyDispatcher dispatcher{image,
                                  unitOffset,
                                  targetOffset - unitOffset,
                                  srcIndex,
                                  dstIndex,
                                  numElements,
                                  propagation,
                                  PropagationResult{PropagationOutcome::NotTable, targetOffset},
                                  false};
    TSchema::forUnit(index_->type, index_->version, dispatcher);
    if (dispatcher.propagated.outcome == PropagationOutcome::Applied) {
        return OperationResult{true, dispatcher.propagated.targetOffset};
    }
    if (dispatcher.propagated.outcome == PropagationOutcome::Refused) {
        return OperationResult{false, targetOffset};
    }
    return OperationResult{dispatcher.applied, targetOffset};
}

// The cross-unit forms serve one partition: an id moved into another
// partition's table would keep its own (asset, fragment) tags and never
// resolve there, and a multi-partition Mutable image is reachable through an
// unfiltered load.
inline bool samePartition(const Index& a, const Index& b) {
    return a.assetId == b.assetId && a.fragmentId == b.fragmentId;
}

// Same gates as moveElementAcross: one (type, version) family, one
// partition, the same declared column on both sides, two DISTINCT units
// (same-offset calls are routed to the within form by the entry).
template<class TSchema>
inline OperationResult copyElementAcross(ResidentImage* image,
                                         AbsOffType srcTargetOffset,
                                         LengthType srcIndex,
                                         AbsOffType dstTargetOffset,
                                         LengthType dstIndex,
                                         LengthType numElements,
                                         Propagation propagation) {
    const OperationResult refused{false, dstTargetOffset};
    auto* it = indexTableOf(image);
    auto* srcEntry = it->get(srcTargetOffset, image->get(0));
    auto* dstEntry = it->get(dstTargetOffset, image->get(0));
    if (srcEntry == nullptr || dstEntry == nullptr) {
        return refused;
    }
    if (srcEntry->type != dstEntry->type || srcEntry->version != dstEntry->version) {
        return refused;
    }
    if (!samePartition(*srcEntry, *dstEntry)) {
        return refused;
    }
    const auto srcUnitOffset = srcEntry->offset(image->get(0));
    const auto dstUnitOffset = dstEntry->offset(image->get(0));
    if (srcUnitOffset == dstUnitOffset) {
        return refused;  // two different members of one unit - not one column
    }

    UnitCopyAcrossDispatcher dispatcher{image,
                                        srcUnitOffset,
                                        dstUnitOffset,
                                        srcTargetOffset - srcUnitOffset,
                                        dstTargetOffset - dstUnitOffset,
                                        srcIndex,
                                        dstIndex,
                                        numElements,
                                        propagation,
                                        PropagationResult{PropagationOutcome::NotTable, dstTargetOffset},
                                        false};
    TSchema::forUnit(srcEntry->type, srcEntry->version, dispatcher);
    if (dispatcher.propagated.outcome == PropagationOutcome::Applied) {
        return OperationResult{true, dispatcher.propagated.targetOffset};
    }
    if (dispatcher.propagated.outcome == PropagationOutcome::Refused) {
        return refused;
    }
    return OperationResult{dispatcher.applied, dstTargetOffset};
}

struct UnitMoveAcrossDispatcher;

template<class TUnit>
void moveAcross(UnitMoveAcrossDispatcher& dispatch);

struct UnitMoveAcrossDispatcher {
    ResidentImage* image;
    AbsOffType srcUnitOffset;
    AbsOffType dstUnitOffset;
    AbsOffType srcMemberOffset;
    AbsOffType dstMemberOffset;
    LengthType srcIndex;
    LengthType dstIndex;
    LengthType numElements;
    Propagation propagation;
    PropagationResult propagated;
    bool applied;

    template<class TUnit>
    void operator()() {
        moveAcross<TUnit>(*this);
    }
};

template<class TUnit>
void moveAcross(UnitMoveAcrossDispatcher& dispatch) {
    if (!sameDeclaredColumn<TUnit>(dispatch.image,
                                   dispatch.srcUnitOffset,
                                   dispatch.dstUnitOffset,
                                   dispatch.srcMemberOffset,
                                   dispatch.dstMemberOffset)) {
        dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.dstUnitOffset + dispatch.dstMemberOffset};
        return;
    }
    if (dispatch.propagation == Propagation::On) {
        dispatch.propagated = propagateMoveAcross<TUnit>(dispatch.image,
                                                         dispatch.srcUnitOffset,
                                                         dispatch.dstUnitOffset,
                                                         dispatch.srcMemberOffset,
                                                         dispatch.dstMemberOffset,
                                                         dispatch.srcIndex,
                                                         dispatch.dstIndex,
                                                         dispatch.numElements);
        if (dispatch.propagated.outcome != PropagationOutcome::NotTable) {
            return;
        }
        if (isSlotMapOrdinalDirectory<TUnit>(dispatch.image,
                                             dispatch.srcUnitOffset,
                                             dispatch.srcUnitOffset + dispatch.srcMemberOffset) ||
            isSlotMapOrdinalDirectory<TUnit>(dispatch.image,
                                             dispatch.dstUnitOffset,
                                             dispatch.dstUnitOffset + dispatch.dstMemberOffset)) {
            dispatch.propagated =
                PropagationResult{PropagationOutcome::Refused, dispatch.dstUnitOffset + dispatch.dstMemberOffset};
            return;
        }
    }
    dispatch.applied = moveArrayAcross<TUnit>(dispatch.image,
                                              dispatch.srcUnitOffset,
                                              dispatch.dstUnitOffset,
                                              dispatch.srcMemberOffset,
                                              dispatch.dstMemberOffset,
                                              dispatch.srcIndex,
                                              dispatch.dstIndex,
                                              dispatch.numElements);
}

// Requires one (type, version) family, one partition, the same declared
// column on both sides (any row of it), and two DISTINCT units (the entry
// routes same-offset calls to moveElement).
template<class TSchema>
inline OperationResult moveElementAcross(ResidentImage* image,
                                         AbsOffType srcTargetOffset,
                                         LengthType srcIndex,
                                         AbsOffType dstTargetOffset,
                                         LengthType dstIndex,
                                         LengthType numElements,
                                         Propagation propagation) {
    const OperationResult refused{false, dstTargetOffset};
    auto* it = indexTableOf(image);
    auto* srcEntry = it->get(srcTargetOffset, image->get(0));
    auto* dstEntry = it->get(dstTargetOffset, image->get(0));
    if (srcEntry == nullptr || dstEntry == nullptr) {
        return refused;
    }
    if (srcEntry->type != dstEntry->type || srcEntry->version != dstEntry->version) {
        return refused;
    }
    if (!samePartition(*srcEntry, *dstEntry)) {
        return refused;
    }
    const auto srcUnitOffset = srcEntry->offset(image->get(0));
    const auto dstUnitOffset = dstEntry->offset(image->get(0));
    if (srcUnitOffset == dstUnitOffset) {
        return refused;  // two different members of one unit - not one column
    }
    // The source's shrinkage after the destination's growth shifts a
    // destination unit behind it: the destination header re-resolves
    // through its qualified key.
    const QualifiedUnitKey dstKey = qualifiedUnitKeyOf(*dstEntry);
    const AbsOffType dstMemberOffset = dstTargetOffset - dstUnitOffset;

    UnitMoveAcrossDispatcher dispatcher{image,
                                        srcUnitOffset,
                                        dstUnitOffset,
                                        srcTargetOffset - srcUnitOffset,
                                        dstMemberOffset,
                                        srcIndex,
                                        dstIndex,
                                        numElements,
                                        propagation,
                                        PropagationResult{PropagationOutcome::NotTable, dstTargetOffset},
                                        false};
    TSchema::forUnit(srcEntry->type, srcEntry->version, dispatcher);

    if (dispatcher.propagated.outcome == PropagationOutcome::Applied) {
        return OperationResult{true, dispatcher.propagated.targetOffset};
    }
    if (dispatcher.propagated.outcome == PropagationOutcome::Refused || !dispatcher.applied) {
        return refused;
    }
    return OperationResult{true, offsetOfUnit(image, dstKey) + dstMemberOffset};
}

struct UnitEditDispatcher;

template<class TUnit>
void editWithin(UnitEditDispatcher& dispatch);

struct UnitEditDispatcher {
    ResidentImage* image;
    AbsOffType unitOffset;
    AbsOffType unitEnd;
    AbsOffType targetOffset;
    LengthType index;
    LengthType numElements;
    bool isInsert;
    Propagation propagation;
    PropagationResult propagated;
    EditResult result;

    template<class TUnit>
    void operator()() {
        editWithin<TUnit>(*this);
    }
};

template<class TUnit>
void editWithin(UnitEditDispatcher& dispatch) {
    if (dispatch.propagation == Propagation::On) {
        dispatch.propagated = propagateEditWithin<TUnit>(dispatch.image,
                                                         dispatch.unitOffset,
                                                         dispatch.targetOffset,
                                                         dispatch.index,
                                                         dispatch.numElements,
                                                         dispatch.isInsert);
        if (dispatch.propagated.outcome != PropagationOutcome::NotTable) {
            return;
        }
        if (isSlotMapOrdinalDirectory<TUnit>(dispatch.image, dispatch.unitOffset, dispatch.targetOffset)) {
            dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.targetOffset};
            return;
        }
    }
    dispatch.result = editArrayWithin<TUnit>(dispatch.image,
                                             dispatch.unitOffset,
                                             dispatch.unitEnd,
                                             dispatch.targetOffset,
                                             dispatch.index,
                                             dispatch.numElements,
                                             dispatch.isInsert);
}

template<class TSchema>
inline OperationResult editElement(ResidentImage* image,
                                   AbsOffType targetOffset,
                                   LengthType index,
                                   LengthType numElements,
                                   bool isInsert,
                                   Propagation propagation) {
    const OperationResult refused{false, targetOffset};
    auto* it = indexTableOf(image);
    auto* index_ = it->get(targetOffset, image->get(0));
    if (index_ == nullptr) {
        return refused;  // outside every unit; no IndexTable bootstrap for edits
    }

    const auto unitOffset = index_->offset(image->get(0));
    UnitEditDispatcher dispatcher{image,
                                  unitOffset,
                                  unitOffset + index_->size,
                                  targetOffset,
                                  index,
                                  numElements,
                                  isInsert,
                                  propagation,
                                  PropagationResult{PropagationOutcome::NotTable, targetOffset},
                                  EditResult{}};
    TSchema::forUnit(index_->type, index_->version, dispatcher);

    // A cascaded edit commits per column; both its outcomes bypass the
    // single-target epilogue.
    if (dispatcher.propagated.outcome == PropagationOutcome::Applied) {
        return OperationResult{true, dispatcher.propagated.targetOffset};
    }
    if (dispatcher.propagated.outcome == PropagationOutcome::Refused) {
        return refused;
    }

    const auto result = dispatcher.result;
    if (!result.applied) {
        return refused;  // unrecognised (type, version) or refused; chain onward
    }

    if (result.shiftDelta != 0 && !result.committed) {
        commitUnitDelta(image, targetOffset, result.shiftDelta);
    }
    return OperationResult{true, targetOffset};
}

struct UnitMoveDispatcher;

template<class TUnit>
void moveWithin(UnitMoveDispatcher& dispatch);

struct UnitMoveDispatcher {
    ResidentImage* image;
    AbsOffType unitOffset;
    AbsOffType unitEnd;
    AbsOffType targetOffset;
    LengthType from;
    LengthType to;
    LengthType numElements;
    Propagation propagation;
    PropagationResult propagated;
    EditResult result;

    template<class TUnit>
    void operator()() {
        moveWithin<TUnit>(*this);
    }
};

template<class TUnit>
void moveWithin(UnitMoveDispatcher& dispatch) {
    if (dispatch.propagation == Propagation::On) {
        dispatch.propagated = propagateMoveWithin<TUnit>(dispatch.image,
                                                         dispatch.unitOffset,
                                                         dispatch.targetOffset,
                                                         dispatch.from,
                                                         dispatch.to,
                                                         dispatch.numElements);
        if (dispatch.propagated.outcome != PropagationOutcome::NotTable) {
            return;
        }
        if (isSlotMapOrdinalDirectory<TUnit>(dispatch.image, dispatch.unitOffset, dispatch.targetOffset)) {
            dispatch.propagated = PropagationResult{PropagationOutcome::Refused, dispatch.targetOffset};
            return;
        }
    }
    dispatch.result = moveArrayWithin<TUnit>(dispatch.image,
                                             dispatch.unitOffset,
                                             dispatch.unitEnd,
                                             dispatch.targetOffset,
                                             dispatch.from,
                                             dispatch.to,
                                             dispatch.numElements);
}

template<class TSchema>
inline OperationResult moveElement(ResidentImage* image,
                                   AbsOffType targetOffset,
                                   LengthType from,
                                   LengthType to,
                                   LengthType numElements,
                                   Propagation propagation) {
    const OperationResult refused{false, targetOffset};
    auto* it = indexTableOf(image);
    auto* index_ = it->get(targetOffset, image->get(0));
    if (index_ == nullptr) {
        return refused;  // outside every unit; no IndexTable bootstrap for edits
    }

    const auto unitOffset = index_->offset(image->get(0));
    UnitMoveDispatcher dispatcher{image,
                                  unitOffset,
                                  unitOffset + index_->size,
                                  targetOffset,
                                  from,
                                  to,
                                  numElements,
                                  propagation,
                                  PropagationResult{PropagationOutcome::NotTable, targetOffset},
                                  EditResult{}};
    TSchema::forUnit(index_->type, index_->version, dispatcher);

    if (dispatcher.propagated.outcome == PropagationOutcome::Applied) {
        return OperationResult{true, dispatcher.propagated.targetOffset};
    }
    if (dispatcher.propagated.outcome == PropagationOutcome::Refused) {
        return refused;
    }

    const auto result = dispatcher.result;
    if (!result.applied) {
        return refused;
    }

    if (result.shiftDelta != 0 && !result.committed) {
        commitUnitDelta(image, targetOffset, result.shiftDelta);
    }
    return OperationResult{true, targetOffset};
}

}  // namespace impl

// Length-stream resize: {n} resizes one array (kept entries preserve their
// shapes); {outerLength, inner lengths...} re-lays the target's whole
// subtree in one region transaction, one stream entry per Array in
// DFS-preorder over the new shape. Applied when TSchema recognised (type,
// version) and the pipeline located and completed the target.
template<class TSchema>
OperationResult resize(ResidentImage* image,
                       AbsOffType targetOffset,
                       const LengthType* lengths,
                       LengthType numLengths,
                       Propagation propagation = Propagation::On) {
    const OperationResult refused{false, targetOffset};
    auto* it = indexTableOf(image);
    auto* index = it->get(targetOffset, image->get(0));
    if (index == nullptr) {
        return refused;  // IndexTable indices bootstrap: ReadWriteImage::resize handles it
    }

    const auto unitOffset = index->offset(image->get(0));
    impl::UnitResizeDispatcher dispatcher{image,
                                          unitOffset,
                                          unitOffset + index->size,
                                          targetOffset,
                                          lengths,
                                          numLengths,
                                          propagation,
                                          impl::PropagationResult{impl::PropagationOutcome::NotTable, targetOffset},
                                          impl::EditResult{}};
    TSchema::forUnit(index->type, index->version, dispatcher);

    // A cascaded resize committed per column already; both its outcomes
    // bypass the epilogue.
    if (dispatcher.propagated.outcome == impl::PropagationOutcome::Applied) {
        return OperationResult{true, dispatcher.propagated.targetOffset};
    }
    if (dispatcher.propagated.outcome == impl::PropagationOutcome::Refused) {
        return refused;
    }

    const auto result = dispatcher.result;
    if (!result.applied) {
        return refused;  // unrecognised (type, version); chain onward
    }

    if (result.shiftDelta != 0 && !result.committed) {
        impl::commitUnitDelta(image, targetOffset, result.shiftDelta);
    }
    return OperationResult{true, targetOffset};
}

// Order-preserving positional span edits. `insert` opens `numElements` slots at
// `index` (a slot-map `ids` column assigns fresh PersistentIds into the
// span; plain columns get zero elements); `remove` deletes [index, index +
// numElements) (victims' payloads reclaimed canonically, slot-map victims'
// ordinals tombstoned, never reused). `insert(len, n)` == grow-by-n
// resize; `remove(len - n, n)` == shrink-by-n resize. Refused (nothing
// mutated) on unknown units, out-of-range spans, numElements == 0, or ordinal
// exhaustion.
//
// `insert` overloads the UNIT-level `n2io::insert<TSchema>(image, type, id,
// fileVersion)`. The parameter types are fully disjoint - 32-bit identity
// tuple vs 64-bit offset/index/count - so typed callers match exactly and
// an all-literal call fails as ambiguous rather than silently picking a
// form.
template<class TSchema>
OperationResult insert(ResidentImage* image,
                       AbsOffType targetOffset,
                       LengthType index,
                       LengthType numElements,
                       Propagation propagation = Propagation::On) {
    return impl::editElement<TSchema>(image, targetOffset, index, numElements, /*isInsert=*/true, propagation);
}

template<class TSchema>
OperationResult remove(ResidentImage* image,
                       AbsOffType targetOffset,
                       LengthType index,
                       LengthType numElements,
                       Propagation propagation = Propagation::On) {
    return impl::editElement<TSchema>(image, targetOffset, index, numElements, /*isInsert=*/false, propagation);
}

// Identity-preserving span move, one entry for both modes: `srcOffset ==
// dstOffset` is the in-array reorder, distinct offsets the cross-unit path
// (ids adopted at the destination, tombstoned at the source).
template<class TSchema>
OperationResult move(ResidentImage* image,
                     AbsOffType srcOffset,
                     LengthType srcIndex,
                     AbsOffType dstOffset,
                     LengthType dstIndex,
                     LengthType numElements,
                     Propagation propagation = Propagation::On) {
    if (srcOffset == dstOffset) {
        return impl::moveElement<TSchema>(image, srcOffset, srcIndex, dstIndex, numElements, propagation);
    }
    return impl::moveElementAcross<TSchema>(image, srcOffset, srcIndex, dstOffset, dstIndex, numElements, propagation);
}

// Entry duplication, same two modes as move; sources intact. Identities
// never duplicate: the slot-map ids column assigns fresh PersistentIds for
// the copies while every other column's content is carried. Refused
// (nothing mutated) on unknown units, mismatched (type, version), partition
// or member, out-of-range spans, diverged tables under Propagation::On,
// ordinal exhaustion, or numElements == 0.
template<class TSchema>
OperationResult copy(ResidentImage* image,
                     AbsOffType srcOffset,
                     LengthType srcIndex,
                     AbsOffType dstOffset,
                     LengthType dstIndex,
                     LengthType numElements,
                     Propagation propagation = Propagation::On) {
    if (srcOffset == dstOffset) {
        return impl::copyElement<TSchema>(image, srcOffset, srcIndex, dstIndex, numElements, propagation);
    }
    return impl::copyElementAcross<TSchema>(image, srcOffset, srcIndex, dstOffset, dstIndex, numElements, propagation);
}

// allocate's inverse as a region splice: null the Pointer and reclaim its
// target's whole subtree IMMEDIATELY and canonically - the unit
// byte-matches one that never allocated the target, mid-subtree targets
// included. Interior offset patch (strictly-greater boundary: a sentinel
// exactly at the target start belongs to a before-pointer empty and must
// stay) -> null the Pointer -> deleteUnitBytes -> Index::size fixup. A null
// Pointer is an applied no-op iff the schema knows the unit.
template<class TSchema>
OperationResult deallocate(ResidentImage* image, AbsOffType pointerOffset) {
    auto* indexTable = indexTableOf(image);
    auto* index = indexTable->get(pointerOffset, image->get(0));
    if (index == nullptr) {
        return OperationResult{false, pointerOffset};
    }
    const AbsOffType unitOffset = index->offset(image->get(0));
    const AbsOffType unitEnd = unitOffset + index->size;
    const UnitType unitType = index->type;
    const VersionType unitVersion = index->version;

    const auto rel = *reinterpret_cast<const RelOffType*>(image->get(pointerOffset));
    if (rel == 0) {
        UnitDispatchDetector detector;
        return OperationResult{TSchema::forUnit(unitType, unitVersion, detector), pointerOffset};
    }
    const AbsOffType targetAbs = pointerOffset + static_cast<AbsOffType>(rel);

    // Orphaned bytes inside the subtree are reclaimed along.
    impl::AfterTargetBoundaryFinder boundary{image->get(0), pointerOffset, targetAbs, unitEnd};
    {
        reflect::UnitFieldsDispatcher<impl::AfterTargetBoundaryFinder> dispatch{image->get(unitOffset), &boundary};
        if (!TSchema::forUnit(unitType, unitVersion, dispatch)) {
            return OperationResult{false, pointerOffset};
        }
    }
    assert(boundary.boundary >= targetAbs && "deallocate: target boundary precedes target");
    const SizeType extent = boundary.boundary - targetAbs;
    assert(extent > 0u && "deallocate: live pointer with zero-extent target");

    // The cleared Pointer itself is the shifter's skip anchor. The shift
    // range starts at the region END, as for a rebuild: an after-pointer
    // empty sentinel inside the removed range (orphan bytes trail the
    // target) is then re-anchored to the region's new end instead of
    // shifted by the full extent to before the unit's data.
    if (extent > 0u) {
        impl::OffsetShifter interior{image, pointerOffset, boundary.boundary, -static_cast<RelOffType>(extent), true};
        reflect::UnitFieldsDispatcher<impl::OffsetShifter> dispatch{image->get(unitOffset), &interior};
        TSchema::forUnit(unitType, unitVersion, dispatch);
    }

    *reinterpret_cast<RelOffType*>(image->get(pointerOffset)) = 0;

    if (extent > 0u) {
        impl::deleteUnitBytes(image, targetAbs, extent);
        indexTable = indexTableOf(image);
        auto* indexAfter = indexTable->get(unitOffset, image->get(0));
        if (indexAfter != nullptr) {
            assert(extent <= indexAfter->size && "deallocate: target extent exceeds unit size");
            indexAfter->size -= extent;
            indexAfter->flags |= flags::Dirty;
        }
    }
    return OperationResult{true, pointerOffset};
}

// Pointer<T> is a single RelOffType regardless of T: the same byte layout
// as `Pointer<T>::set(target)`.
inline void linkPointer(ResidentImage* image, AbsOffType pointerOffset, AbsOffType target) {
    *reinterpret_cast<RelOffType*>(image->get(pointerOffset)) =
        static_cast<RelOffType>(target) - static_cast<RelOffType>(pointerOffset);
}

// `Image::allocate` through the layer declaring the unit: the target goes at
// the Pointer's declared-order position (the unit grows there, siblings
// declared after the Pointer follow), the Pointer is linked, and
// LayoutInitializer narrowed to the new region gives its nested Array /
// Pointer relOffsets their declared-order initialisation (the walk descends
// through the freshly linked Pointer).
template<class TSchema>
OperationResult allocate(ResidentImage* image, AbsOffType pointerOffset, SizeType nBytes) {
    const OperationResult refused{false, pointerOffset};
    auto* indexTable = indexTableOf(image);
    auto* index = indexTable->get(pointerOffset, image->get(0));
    if (index == nullptr) {
        return refused;
    }
    const AbsOffType unitOffset = index->offset(image->get(0));
    // `index` dangles once the byte vector grows.
    const UnitType unitType = index->type;
    const VersionType unitVersion = index->version;

    impl::UnitDataStartFinder finder{unitOffset};
    if (!TSchema::forUnit(unitType, unitVersion, finder)) {
        return refused;
    }
    const AbsOffType unitDataStart = finder.result;
    impl::DeclaredOrderCursorWalker walker{image, unitDataStart, pointerOffset};
    reflect::UnitFieldsDispatcher<impl::DeclaredOrderCursorWalker> walkerDispatch{image->get(unitOffset), &walker};
    TSchema::forUnit(unitType, unitVersion, walkerDispatch);
    AbsOffType at = 0;
    if (!walker.isFound) {
        // Guard: a Pointer the declared-order walk cannot reach has no
        // canonical position; the unit end is the fallback.
        assert(false && "allocate: Pointer not found by the declared-order walk - non-canonical placement");
        at = extendUnit(image, pointerOffset, nBytes);
        if (at == 0) {
            return refused;  // unaddressable growth; nothing mutated
        }
    } else {
        const SizeType alignedBytes = aligned<SizeType>(nBytes, N2IO_DEFAULT_ALIGNMENT);
        at = walker.foundCursor;
        if (!impl::insertUnitBytes(image, at, alignedBytes)) {
            return refused;  // unaddressable growth; nothing mutated
        }
        indexTable = indexTableOf(image);  // the splice may reallocate
        auto* indexAfter = indexTable->get(unitOffset, image->get(0));
        assert(indexAfter != nullptr && "allocate: unit lost from IndexTable after shift");
        N2IO_ASSUME_TRUE(indexAfter != nullptr);
        indexAfter->size += alignedBytes;

        // Target = the Pointer, rangeStart = where the new target bytes sit;
        // the afterTarget rule bumps siblings declared after the Pointer.
        impl::OffsetShifter shifter{image, pointerOffset, at, static_cast<RelOffType>(alignedBytes), true};
        reflect::UnitFieldsDispatcher<impl::OffsetShifter> shifterDispatch{image->get(unitOffset), &shifter};
        TSchema::forUnit(unitType, unitVersion, shifterDispatch);
    }

    linkPointer(image, pointerOffset, at);
    N2IO_IGNORE_USELESS_CAST_PUSH
    impl::LayoutInitializer init{image, unitDataStart, at, at + static_cast<AbsOffType>(nBytes)};
    N2IO_IGNORE_USELESS_CAST_POP
    reflect::UnitFieldsDispatcher<impl::LayoutInitializer> initDispatch{image->get(unitOffset), &init};
    TSchema::forUnit(unitType, unitVersion, initDispatch);
    return OperationResult{true, pointerOffset};
}

template<class TSchema, class TBase>
struct SchemaDispatchFor;

template<class T>
struct IsSchemaDispatchFor : std::false_type {};

template<class TSchema, class TBase>
struct IsSchemaDispatchFor<SchemaDispatchFor<TSchema, TBase>> : std::true_type {};

// ReadWriteImage holds one on its storage schema; extension impls install
// one per extension schema. TBase is SchemaDispatch or a class derived from
// it that carries what the installer wants to find on the chain and
// dispatches nothing of its own: the overrides here are the whole dispatch,
// so a dispatcher never nests another (schemas compose by installing one
// dispatcher each). TBase's constructors are inherited.
template<class TSchema, class TBase = SchemaDispatch>
struct SchemaDispatchFor : TBase {
    static_assert(std::is_base_of<SchemaDispatch, TBase>::value, "TBase must derive n2io::SchemaDispatch");
    static_assert(!IsSchemaDispatchFor<TBase>::value,
                  "a SchemaDispatchFor never nests another: install one dispatcher per schema");

    using TBase::TBase;

    UnitInsertStatus onUnitsMissing(ResidentImage* image, const n2io::UnitKey* units, LengthType numUnits) override {
        return n2io::insert<TSchema>(image, units, numUnits);
    }

    OperationResult onResize(ResidentImage* image,
                             AbsOffType offset,
                             const LengthType* lengths,
                             LengthType numLengths,
                             Propagation propagation) override {
        return n2io::resize<TSchema>(image, offset, lengths, numLengths, propagation);
    }

    OperationResult onInsert(ResidentImage* image,
                             AbsOffType offset,
                             LengthType index,
                             LengthType numElements,
                             Propagation propagation) override {
        return n2io::insert<TSchema>(image, offset, index, numElements, propagation);
    }

    OperationResult onRemove(ResidentImage* image,
                             AbsOffType offset,
                             LengthType index,
                             LengthType numElements,
                             Propagation propagation) override {
        return n2io::remove<TSchema>(image, offset, index, numElements, propagation);
    }

    OperationResult onMove(ResidentImage* image,
                           AbsOffType srcOffset,
                           LengthType srcIndex,
                           AbsOffType dstOffset,
                           LengthType dstIndex,
                           LengthType numElements,
                           Propagation propagation) override {
        return n2io::move<TSchema>(image, srcOffset, srcIndex, dstOffset, dstIndex, numElements, propagation);
    }

    OperationResult onCopy(ResidentImage* image,
                           AbsOffType srcOffset,
                           LengthType srcIndex,
                           AbsOffType dstOffset,
                           LengthType dstIndex,
                           LengthType numElements,
                           Propagation propagation) override {
        return n2io::copy<TSchema>(image, srcOffset, srcIndex, dstOffset, dstIndex, numElements, propagation);
    }

    OperationResult onAllocate(ResidentImage* image, AbsOffType pointerOffset, SizeType numBytes) override {
        return n2io::allocate<TSchema>(image, pointerOffset, numBytes);
    }

    OperationResult onDeallocate(ResidentImage* image, AbsOffType pointerOffset) override {
        return n2io::deallocate<TSchema>(image, pointerOffset);
    }
};

}  // namespace n2io
