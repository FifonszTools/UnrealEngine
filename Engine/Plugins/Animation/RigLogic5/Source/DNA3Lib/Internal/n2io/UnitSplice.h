// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/ImageImpl.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/QualifiedUnitKey.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstring>
#include <limits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// The cross-unit block movers of unit growth and reclaim:
//   - deleteUnitBytes / insertUnitBytes: move payload, re-point every
//     later unit's Index::ptr.
//   - spliceUnits: open the payload extents of a unit insertion in one
//     move; the inserter re-points the entries as it merges them.
// Eviction compacts entries and payloads together in its own single pass
// (ReadWriteImage::evict), and intra-unit shifts (Resize.h) also patch
// unit-INTERIOR offsets (OffsetShifter), which is not a block move, so
// they keep their own applyShift + shiftIndicesAfter + Index::size pairing.

namespace n2io {
namespace impl {

// Delete the payload range [at, at + bytes): close the gap, re-point every
// Index::ptr whose payload sits past `at`, advance the shifted units'
// per-unit generations (applyShift's own advance over [at, store end))
// plus the global generation. Index entries live in the front manifest
// region and never move here; only their targets do.
inline void deleteUnitBytes(Image* image, AbsOffType at, SizeType bytes) {
    assert(bytes <= static_cast<SizeType>(std::numeric_limits<RelOffType>::max()) &&
           "deleteUnitBytes: byte count overflows RelOffType");
    if (bytes == 0u) {
        return;  // nothing moves: no generation advances
    }
    // Ordering: the byte move (which advances the generations first), then
    // the ptr patch, both on the same PRE-patch offsets (a successor
    // starting exactly at `at + bytes` lands AT `at` post-patch, where
    // strict-greater would miss); the table is re-fetched because the move
    // may reallocate the byte store.
    applyShift(image, at, -static_cast<RelOffType>(bytes));
    indexTableOf(image)->shiftIndicesAfter(at, -static_cast<RelOffType>(bytes), image->get(0));
    nextGeneration(image);
}

// deleteUnitBytes' mirror: insert `bytes` zeroed bytes at `at`, strictly
// past the absorbing unit's first byte (an interior cursor or its end). The
// caller grows the absorbing unit's Index::size (this helper cannot know
// which unit is being extended).
//
// Deliberate threshold asymmetry vs deleteUnitBytes: a unit whose payload
// starts EXACTLY at `at` yields ground to the insertion and must re-point
// (the absorbing unit's appended range abuts its successor). On delete the
// range owner is being removed, so strictly-after suffices.
inline bool insertUnitBytes(Image* image, AbsOffType at, SizeType bytes) {
    assert(bytes <= static_cast<SizeType>(std::numeric_limits<RelOffType>::max()) &&
           "insertUnitBytes: byte count overflows RelOffType");
    assert(at > 0 && "insertUnitBytes: insertion inside the header region");
    if (bytes == 0u) {
        return true;  // nothing moves: no generation advances
    }
    // Capacity before the first header write: a failing allocation must not
    // leave re-pointed Index entries over the old store.
    if (!image->reserve(image->size() + bytes)) {
        return false;
    }
    applyShift(image, at, static_cast<RelOffType>(bytes));
    indexTableOf(image)->shiftIndicesAfter(at - 1u, static_cast<RelOffType>(bytes), image->get(0));
    nextGeneration(image);
    return true;
}

// An extent a unit insertion opens: `size` zeroed bytes at `at`, a
// pre-splice offset.
struct UnitExtent {
    AbsOffType at;
    SizeType size;
};

// insertUnitBytes' form for a unit insertion: open `numUnits` extents in ONE
// byte move, extent m being extent(m), its offset at or past the manifest
// end and non-decreasing in m (equal offsets stack in m order); `total` is
// their sizes' sum. Every unit at or past the first extent moves, so that
// range's cells advance whole, on pre-patch offsets, before the move. The
// caller has reserved the growth and re-points the moved units' Index::ptr
// afterwards: it alone knows which extents each sits behind. Pre-splice
// offsets stay valid under the grow (it appends), so the extents may be
// read lazily through the image; each is read once, the first twice.
template<class TExtent>
inline void spliceUnits(Image* image, LengthType numUnits, SizeType total, TExtent extent) {
    assert(total <= static_cast<SizeType>(std::numeric_limits<RelOffType>::max()) &&
           "spliceUnits: byte count overflows RelOffType");
    if (numUnits == 0u || total == 0u) {
        return;  // nothing moves: no generation advances
    }
    const AbsOffType oldSize = image->size();
    const UnitExtent first = extent(0u);
    assert(first.at >= impl::manifestEnd(image->get(0)) && "spliceUnits: an extent inside the manifest");
    image->nextUnitGenerations(first.at, oldSize);
    N2IO_IGNORE_USELESS_CAST_PUSH
    image->resize(static_cast<SizeType>(oldSize + total));
    // From the back: the block between extent m and extent m + 1 (the image
    // end for the last) moves right by the extents through m; extent m then
    // ends where that block starts.
    SizeType through = total;
    AbsOffType blockEnd = oldSize;
    for (LengthType m = numUnits; m-- > 0u;) {
        const UnitExtent e = extent(m);
        assert(e.at <= blockEnd && "spliceUnits: extents out of order");
        if (blockEnd > e.at) {
            std::memmove(image->get(e.at + static_cast<AbsOffType>(through)),
                         image->get(e.at),
                         static_cast<std::size_t>(blockEnd - e.at));
        }
        if (e.size != 0u) {
            std::memset(image->get(e.at + static_cast<AbsOffType>(through - e.size)), 0, static_cast<std::size_t>(e.size));
        }
        through -= e.size;
        blockEnd = e.at;
    }
    N2IO_IGNORE_USELESS_CAST_POP
}

// Unit re-resolution between structural edits: each edit of a cross-unit
// sequence can shift EITHER unit - including re-entrant slot-map
// maintenance whose delta never surfaces in the caller's EditResult - so
// accumulating observed deltas is NOT sound. Every edit path maintains the
// IndexTable, so the unit's qualified key re-resolves its authoritative
// position.
inline AbsOffType offsetOfUnit(Image* image, const QualifiedUnitKey& unit) {
    auto* entry = indexTableOf(image)->get(unit.key, unit.assetId, unit.fragmentId);
    assert(entry != nullptr && "cross-unit edit: unit lost from IndexTable mid-sequence");
    N2IO_ASSUME_TRUE(entry != nullptr);
    return entry->offset(image->get(0));
}

}  // namespace impl

// Grow a unit's footprint at its end - block insertion at the old unit end
// through impl::insertUnitBytes. No OffsetShifter needed: self-relative
// offsets stay within their owning unit and shifted units move as one
// block. Returns the absolute offset of the zero-filled new region (the
// old unit end); `withinOffset` may be any byte inside the unit.
inline AbsOffType extendUnit(Image* image, AbsOffType withinOffset, SizeType bytes) {
    auto* index = indexTableOf(image)->get(withinOffset, image->get(0));
    assert(index != nullptr && "extendUnit: offset not in any unit");
    if (index == nullptr) {
        return 0;  // 0 is never a unit position
    }
    const AbsOffType unitOffset = index->offset(image->get(0));
    const AbsOffType unitEnd = unitOffset + index->size;

    if (bytes == 0) {
        return unitEnd;  // no-op; return insertion point so callers chain
    }

    // Post-grow `idx.size` must stay a multiple of N2IO_DEFAULT_ALIGNMENT
    // (isValidIndexTable's invariant).
    bytes = aligned<SizeType>(bytes, N2IO_DEFAULT_ALIGNMENT);

    if (!impl::insertUnitBytes(image, unitEnd, bytes)) {
        return 0;  // unaddressable growth; nothing mutated (0 is never a unit position)
    }

    auto* indexAfter = indexTableOf(image)->get(unitOffset, image->get(0));
    assert(indexAfter != nullptr && "extendUnit: unit lost from IndexTable after shift");
    N2IO_ASSUME_TRUE(indexAfter != nullptr);
    indexAfter->size = indexAfter->size + bytes;

    return unitEnd;
}

}  // namespace n2io
