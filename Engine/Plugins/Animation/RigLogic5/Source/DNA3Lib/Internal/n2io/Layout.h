// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Image.h"
#include "n2io/Macros.h"
#include "n2io/Manifest.h"
#include "n2io/Reflection.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// The declared-order layout family: LayoutInitializer writes the positions,
// OffsetShifter patches them across a byte shift, the finders read them,
// UnitSlotCollector lists the slots where they lie, applyShift performs the
// shift itself.

namespace n2io {
namespace impl {

// THE declared-order advance rule, defined exactly once: a unit's data
// region is laid out in DFS-preorder of the field walk, each Array slot
// occupying aligned(len * sizeof(U)) bytes and each non-null Pointer target
// aligned(sizeof(U)). The cursor walkers and the region engine both derive
// slot footprints from these two functions.
template<typename U>
inline SizeType arraySlotSize(LengthType length) {
    return aligned<SizeType>(length * sizeOf<U>(), N2IO_DEFAULT_ALIGNMENT);
}

template<typename U>
inline SizeType pointerSlotSize() {
    return aligned<SizeType>(sizeOf<U>(), N2IO_DEFAULT_ALIGNMENT);
}

// CRTP layer over Walker owning the declared-order cursor arithmetic. A
// derived visitor observes each slot through two hooks:
//   bool onArraySlot(Array<U>&)     - return false to stop this branch
//   bool onPointerSlot(Pointer<U>&) - return false to stop this branch
// Hooks run BEFORE the cursor advances, so `cursor` is the slot's
// declared-order data position at hook time. Null pointers own no slot: the
// hook still runs (initialisers reset the sentinel), but no advance or
// descent follows. A derived `stopped()` short-circuits the remaining walk.
template<class TDerived>
struct CursorWalker : reflect::Walker<TDerived> {
    AbsOffType cursor;

    explicit CursorWalker(AbsOffType cursor_) :
        cursor(cursor_) {
    }

    using reflect::Walker<TDerived>::operator();

    bool stopped() const {
        return false;
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        auto& self = static_cast<TDerived&>(*this);
        if (self.stopped()) {
            return;
        }
        if (!self.onArraySlot(array)) {
            return;
        }
        cursor += arraySlotSize<U>(array.length());
        reflect::descendArray(self, array, owner);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        auto& self = static_cast<TDerived&>(*this);
        if (self.stopped()) {
            return;
        }
        if (!self.onPointerSlot(pointer)) {
            return;
        }
        if (pointer.isNull()) {
            return;
        }
        cursor += pointerSlotSize<U>();
        reflect::descendPointer(self, pointer, owner);
    }
};

// The unit's data-region start (the declared-order cursor base) for a TUnit
// resolved at dispatch time; result stays 0 when the schema does not
// recognise the unit.
struct UnitDataStartFinder {
    AbsOffType unitOffset;
    AbsOffType result;

    UnitDataStartFinder(AbsOffType unitOffset_) :
        unitOffset(unitOffset_),
        result(0) {
    }

    template<class TUnit>
    void operator()() {
        result = unitOffset + static_cast<AbsOffType>(aligned<SizeType>(sizeOf<TUnit>(), N2IO_DEFAULT_ALIGNMENT));
    }
};

// Captures the declared-order data position of the Array/Pointer struct at
// `targetOffset` (allocate uses it to place a Pointer's target).
struct DeclaredOrderCursorWalker : CursorWalker<DeclaredOrderCursorWalker> {
    Image* image;
    AbsOffType targetOffset;
    AbsOffType foundCursor;
    bool isFound;

    DeclaredOrderCursorWalker(Image* image_, AbsOffType cursor_, AbsOffType targetOffset_) :
        CursorWalker<DeclaredOrderCursorWalker>(cursor_),
        image(image_),
        targetOffset(targetOffset_),
        foundCursor(0),
        isFound(false) {
    }

    using CursorWalker<DeclaredOrderCursorWalker>::operator();

    bool stopped() const {
        return isFound;
    }

    template<typename U>
    bool onArraySlot(Array<U>& array) {
        if (offsetOf(image, array) == targetOffset) {
            foundCursor = cursor;
            isFound = true;
            return false;
        }
        return true;
    }

    template<typename U>
    bool onPointerSlot(Pointer<U>& pointer) {
        if (offsetOf(image, pointer) == targetOffset) {
            foundCursor = cursor;
            isFound = true;
            return false;
        }
        return true;
    }
};

// One Array or Pointer of a unit, in declared order.
struct UnitSlot {
    // Where the Array / Pointer itself lies; its relOffset is its first word.
    AbsOffType header;
    // Where its bytes lie and their aligned footprint: 0 and 0 for an empty
    // Array.
    AbsOffType data;
    SizeType size;
    // Its declared-order position.
    AbsOffType cursor;
};

static_assert(offsetof(Array<char>, relOffset) == 0u, "UnitSlot::header addresses an Array's relOffset");

// Lists every slot of a unit, trusting no offset: a slot is listed, and
// descended, only once it lies inside [dataStart, unitEnd), and the
// footprints listed never sum past that range - disjoint slots cannot - so
// the walk reads inside the unit and ends on any bytes.
template<class TSlots>
struct UnitSlotCollector : CursorWalker<UnitSlotCollector<TSlots>> {
    const char* base;
    AbsOffType dataStart;
    AbsOffType unitEnd;
    TSlots* slots;
    bool corrupt;

    UnitSlotCollector(const char* base_, AbsOffType dataStart_, AbsOffType unitEnd_, TSlots* slots_) :
        CursorWalker<UnitSlotCollector<TSlots>>(dataStart_),
        base(base_),
        dataStart(dataStart_),
        unitEnd(unitEnd_),
        slots(slots_),
        corrupt(false) {
    }

    using CursorWalker<UnitSlotCollector<TSlots>>::operator();

    bool stopped() const {
        return corrupt;
    }

    template<typename U>
    bool onArraySlot(Array<U>& array) {
        const auto header = offsetOf(base, array);
        if (array.length() == 0u) {
            slots->push_back(UnitSlot{header, 0u, 0u, this->cursor});
            return true;
        }
        if (array.length() > (unitEnd - dataStart) / sizeOf<U>()) {
            corrupt = true;
            return false;
        }
        return held(header, array.relOffset, arraySlotSize<U>(array.length()));
    }

    template<typename U>
    bool onPointerSlot(Pointer<U>& pointer) {
        if (pointer.isNull()) {
            return true;
        }
        return held(offsetOf(base, pointer), pointer.relOffset, pointerSlotSize<U>());
    }

private:
    bool held(AbsOffType header, RelOffType relOffset, SizeType size) {
        // Modular: a target in front of the image lands past unitEnd.
        const AbsOffType data = header + static_cast<AbsOffType>(relOffset);
        if (data < dataStart || data > unitEnd || size > unitEnd - data || size > unitEnd - this->cursor) {
            corrupt = true;
            return false;
        }
        slots->push_back(UnitSlot{header, data, size, this->cursor});
        return true;
    }
};

// Sets every Array/Pointer whose STRUCT lies within [rangeStart, rangeEnd)
// to its declared-order position: arrays point their data() at the cursor,
// pointers reset to the null sentinel. rangeStart = rangeEnd = 0 is
// full-init mode (every field).
struct LayoutInitializer : CursorWalker<LayoutInitializer> {
    Image* image;
    AbsOffType rangeStart;
    AbsOffType rangeEnd;

    LayoutInitializer(Image* image_, AbsOffType cursor_, AbsOffType rangeStart_, AbsOffType rangeEnd_) :
        CursorWalker<LayoutInitializer>(cursor_),
        image(image_),
        rangeStart(rangeStart_),
        rangeEnd(rangeEnd_) {
    }

    using CursorWalker<LayoutInitializer>::operator();

    bool inRange(AbsOffType abs) const {
        return (rangeStart == 0 && rangeEnd == 0) || (abs >= rangeStart && abs < rangeEnd);
    }

    template<typename U>
    bool onArraySlot(Array<U>& array) {
        const auto abs = offsetOf(image, array);
        if (inRange(abs)) {
            array.relOffset = static_cast<RelOffType>(cursor - abs);
        }
        return true;
    }

    template<typename U>
    bool onPointerSlot(Pointer<U>& pointer) {
        if (inRange(offsetOf(image, pointer))) {
            pointer.relOffset = 0;  // null sentinel: fresh pointers are absent until allocate()
        }
        return true;
    }
};

// Fixes up every reachable Array/Pointer relOffset so it still resolves
// after `applyShift` moves [rangeStart, oldImageEnd) by `delta`. Sound
// because the no-cross-Unit-pointer invariant keeps every target inside the
// Unit.
//
// Four-quadrant rule, struct at S, data/target at D = S + relOffset,
// "moves" = (address >= rangeStart):
//   data moves, struct stays: relOffset += delta
//   data stays, struct moves: relOffset -= delta
//   both / neither:           unchanged, except an after-target EMPTY
//                             sentinel swallowed into the region, which
//                             re-anchors to the region's new end
//
// Descend BEFORE adjusting: descent reads element addresses through the
// pre-shift relOffset; bumping first would steer it into garbage.
struct OffsetShifter : reflect::Walker<OffsetShifter> {
    Image* image;
    // Resolved once: the walk performs no reallocating mutation, so
    // offsetOf() subtracts against it instead of paying a virtual get(0)
    // per field.
    const char* base;
    AbsOffType resizedArrayOffset;
    AbsOffType rangeStart;
    RelOffType delta;
    // False for the IndexTable bootstrap: Index::ptr is a CROSS-Unit Pointer
    // maintained by `shiftIndicesAfter`, so descending would compound with
    // that shift.
    bool descendTarget;
    // Gates the case-1 bump on empty fields so a before-target Array at the
    // empty sentinel position (== target's data position) stays put,
    // preserving declared-order layout under adversarial grow orders.
    bool afterTarget = false;

    OffsetShifter(Image* image_, AbsOffType resizedArrayOffset_, AbsOffType rangeStart_, RelOffType delta_, bool descendTarget_) :
        image(image_),
        base(image_->get(0)),
        resizedArrayOffset(resizedArrayOffset_),
        rangeStart(rangeStart_),
        delta(delta_),
        descendTarget(descendTarget_) {
    }

    using reflect::Walker<OffsetShifter>::operator();

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        const auto structAbs = offsetOf(base, array);
        if (structAbs == resizedArrayOffset) {
            // Flip BEFORE descend: nested fields inside the target's pre-grow
            // data region sit at >= rangeStart and physically move, so their
            // bump must fire.
            afterTarget = true;
            if (descendTarget) {
                reflect::descendArray(*this, array, owner);
            }
            return;
        }
        const auto dataAbs = structAbs + static_cast<AbsOffType>(array.relOffset);
        // Descend ONLY into possible ANCESTORS of the resized array (data
        // beginning at or before the target struct). rangeStart lies on the
        // boundary of the target's own block, so only ancestors straddle it;
        // every other container shifts as a unit with its descendants'
        // relOffsets invariant. This makes a resize O(field count) instead
        // of O(unit payload).
        if (dataAbs <= resizedArrayOffset) {
            reflect::descendArray(*this, array, owner);
        }
        const bool structMoves = structAbs >= rangeStart;
        const bool dataMoves = dataAbs >= rangeStart;
        if (dataMoves && !structMoves) {
            // Grow gates by declaration order: an after-target sibling or a
            // non-empty array (its bytes physically move) shifts; an empty
            // before-target sibling at the sentinel position stays. Shrink
            // always shifts so the sentinel tracks the unit's new end.
            const bool shouldShift = (delta > 0) ? (afterTarget || array.length() > 0u) : true;
            if (shouldShift) {
                array.shiftBy(delta);
            }
        } else if (!dataMoves && structMoves) {
            array.shiftBy(-delta);
        } else if (!dataMoves && afterTarget && dataAbs > resizedArrayOffset) {
            // Data INSIDE the affected range and not an ancestor: a rebuilt
            // interior cannot be delta-tracked. Gate-valid layouts reach here
            // only as an after-target EMPTY sentinel swallowed by a region
            // extending into trailing unit slack (the region boundary skips
            // empty columns). Left in place it goes non-canonical and dangles
            // past the unit end once the region shrinks below it, weaponizing
            // the next edit through it - re-anchor to the region's new end,
            // the sentinel's declared-order cursor.
            array.relOffset = static_cast<RelOffType>(rangeStart - structAbs) + delta;
        }
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        const auto structAbs = offsetOf(base, pointer);
        if (structAbs == resizedArrayOffset) {
            afterTarget = true;
            return;
        }
        if (pointer.isNull()) {
            return;
        }
        const auto targetAbs = structAbs + static_cast<AbsOffType>(pointer.relOffset);
        // Ancestor-only descent, as for arrays.
        if (targetAbs <= resizedArrayOffset) {
            reflect::descendPointer(*this, pointer, owner);
        }
        const bool structMoves = structAbs >= rangeStart;
        const bool targetMoves = targetAbs >= rangeStart;
        if (targetMoves && !structMoves) {
            // No declaration-order gate: non-null means real bytes that move.
            pointer.shiftBy(delta);
        } else if (!targetMoves && structMoves) {
            pointer.shiftBy(-delta);
        }
        // No re-anchor case: a live target is a region-boundary stop, so a
        // non-null pointer's target is never swallowed; a null one has no
        // sentinel.
    }
};

// Grow or shrink the image and memmove the displaced bytes; raw pointers
// into image bytes are invalid afterwards. The RAW mover: it advances no
// per-unit generation, so its caller has advanced the moved range's cells
// already - applyShift, its one caller, for every ordinary shift; a region
// rebuild carries its tail with a move of its own after advancing the range
// itself.
inline void shiftBytes(Image* image, AbsOffType shiftFrom, RelOffType delta) {
    if (delta == 0) {
        return;
    }
    using ssize_t = typename std::make_signed<std::size_t>::type;
    const auto oldSize = image->size();
    assert(((delta >= 0 && static_cast<SizeType>(delta) <= std::numeric_limits<SizeType>::max() - oldSize) ||
            (delta < 0 && static_cast<SizeType>(-delta) <= oldSize)) &&
           "shiftBytes: newSize = oldSize + delta out of SizeType range");
    const auto newSize = static_cast<SizeType>(static_cast<ssize_t>(oldSize) + delta);

    if (delta > 0) {
        assert(shiftFrom <= oldSize && "shiftBytes grow: shiftFrom past oldSize would underflow moveSize");
        image->resize(newSize);
        const auto moveSize = oldSize - shiftFrom;
        if (moveSize > 0) {
            std::memmove(image->get(shiftFrom + static_cast<AbsOffType>(delta)),
                         image->get(shiftFrom),
                         static_cast<std::size_t>(moveSize));
        }
        std::memset(image->get(shiftFrom), 0, static_cast<std::size_t>(delta));
    } else {
        const auto absDelta = static_cast<SizeType>(-delta);
        assert(shiftFrom <= oldSize && absDelta <= oldSize - shiftFrom &&
               "shiftBytes shrink: shiftFrom + |delta| overruns image");
        const auto moveSize = oldSize - (shiftFrom + absDelta);
        if (moveSize > 0) {
            std::memmove(image->get(shiftFrom), image->get(shiftFrom + absDelta), static_cast<std::size_t>(moveSize));
        }
        image->resize(newSize);
    }
}

// The byte mover every shift routes through: every store byte from
// `shiftFrom` to the pre-shift end moves, so that range's cells advance before
// the move - the owner's tail and every unit behind it - on pre-patch Index
// offsets (callers patch Index::ptr afterwards). A shift inside the
// manifest is the IndexTable's own growth: its `indices` length is already
// committed while the new slot's bytes are not yet open, so the table is
// not searched here; the caller advances the units once the slot is open.
inline void applyShift(Image* image, AbsOffType shiftFrom, RelOffType delta) {
    if (delta == 0) {
        return;
    }
    if (indexTableOf(static_cast<const Image*>(image)) != nullptr && shiftFrom >= impl::manifestEnd(image->get(0))) {
        image->nextUnitGenerations(shiftFrom, image->size());
    }
    shiftBytes(image, shiftFrom, delta);
}

}  // namespace impl
}  // namespace n2io
