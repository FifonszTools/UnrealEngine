// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Image.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/Reflection.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstdint>
#include <cstring>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace impl {

// Region engine - whole-subtree relayout in one transaction. A resized
// array's subtree (data slot plus every descendant payload and pointer
// target) occupies one CONTIGUOUS declared-order region, so the engine
// re-lays it in a single two-shift transaction: headers at canonical cursor
// positions, kept content copied through live links out of the intact old
// region, dropped entries (nested payloads AND pointer targets) reclaimed by
// not being copied, new entries at their empty sentinels. Orphaned
// pointer-target bytes inside the region are unreachable through live links
// and evaporate too, so the region's physical size comes from the next LIVE
// data position outside the subtree (AfterTargetBoundaryFinder), never from
// a shape walk.
//
// Length streams: numLengths == 1 is restate mode - every inner length is
// re-read from the live layout. numLengths > 1 supplies {outerLength, inner
// lengths...} consumed in DFS-preorder over the NEW shape, one per Array.
// The stream's reach ends at Pointers and SlotMaps: pointer targets keep
// their interior shape verbatim, slot-map columns are never reshaped by a
// stream (assign/tombstone discipline belongs to direct `ids` resizes).

// Measure and build consume identically, so a stream validated by measure
// cannot fail mid-build. A fully-restating stream (`sawChange` false) is a
// structural no-op the engine skips outright.
struct RegionInputStream {
    const LengthType* cur;  // nullptr = restate mode
    LengthType remaining;
    bool ok;
    bool sawChange;

    RegionInputStream(const LengthType* cur_, LengthType remaining_) :
        cur(cur_),
        remaining(remaining_),
        ok(true),
        sawChange(false) {
    }

    LengthType next(LengthType liveLength) {
        if (cur == nullptr) {
            return liveLength;
        }
        if (remaining == 0u) {
            ok = false;
            return 0u;
        }
        --remaining;
        if (*cur != liveLength) {
            sawChange = true;
        }
        return *cur++;
    }
};

// Which source-element mapping fillShifted applies at the target array's
// own elements; Operation::None runs the plain stream-consuming fill. Move:
// `index` is the source span start, `destIndex` the span's slot in the
// RESULT (identity-preserving - no fresh, no dropped elements).
//
// `foreignSrcAbs`, when non-zero on an Insert, points the opened span at
// `numElements` live elements OUTSIDE the edited unit (the cross-unit move's copy
// source): each fresh element restates the foreign one instead of building
// default-shaped. The source lies in ANOTHER unit: the edited unit's
// sibling patch touches none of its headers and the tail moves only after
// the build, so the build reads it at its pre-edit position, header and
// data together; interior reads stay correct regardless because subtree
// offsets are relative.
struct EditSpec {
    enum class Operation : std::uint8_t {
        None,
        Insert,
        Remove,
        Move,
    };

    Operation operation;
    LengthType index;
    LengthType numElements;
    LengthType destIndex;
    AbsOffType foreignSrcAbs;

    EditSpec() :
        operation(Operation::None),
        index(0),
        numElements(0),
        destIndex(0),
        foreignSrcAbs(0) {
    }

    EditSpec(Operation operation_, LengthType index_, LengthType numElements_) :
        operation(operation_),
        index(index_),
        numElements(numElements_),
        destIndex(0),
        foreignSrcAbs(0) {
    }

    EditSpec(Operation operation_, LengthType index_, LengthType numElements_, LengthType destIndex_) :
        operation(operation_),
        index(index_),
        numElements(numElements_),
        destIndex(destIndex_),
        foreignSrcAbs(0) {
    }
};

// Minimum LIVE data position at or after `regionStart` owned by any field
// OUTSIDE the target's subtree: the region's physical end. Empty arrays
// hold no bytes (their sentinel may legitimately sit at `regionStart` on
// either side of the target) and are skipped.
struct AfterTargetBoundaryFinder : reflect::Walker<AfterTargetBoundaryFinder> {
    const char* base;
    AbsOffType targetOffset;
    AbsOffType regionStart;
    AbsOffType boundary;  // initialised to the containing struct's end

    AfterTargetBoundaryFinder(const char* base_, AbsOffType targetOffset_, AbsOffType regionStart_, AbsOffType containingEnd_) :
        base(base_),
        targetOffset(targetOffset_),
        regionStart(regionStart_),
        boundary(containingEnd_) {
    }

    using reflect::Walker<AfterTargetBoundaryFinder>::operator();

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        if (offsetOf(base, array) == targetOffset) {
            return;  // the target and its whole subtree ARE the region
        }
        if (array.length() > 0u) {
            const auto dataAbs = offsetOf(base, array) + static_cast<AbsOffType>(array.relOffset);
            if (dataAbs >= regionStart && dataAbs < boundary) {
                boundary = dataAbs;
            }
        }
        reflect::descendArray(*this, array, owner);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& owner) {
        if (offsetOf(base, pointer) == targetOffset) {
            return;  // a POINTER target: its subtree IS the region (deallocate)
        }
        if (pointer.isNull()) {
            return;
        }
        const auto targetAbs = offsetOf(base, pointer) + static_cast<AbsOffType>(pointer.relOffset);
        if (targetAbs >= regionStart && targetAbs < boundary) {
            boundary = targetAbs;
        }
        reflect::descendPointer(*this, pointer, owner);
    }
};

// Positions are region-relative; `at` resolves them into the workspace.
// Measure mode advances the cursor through the identical code path and
// writes nothing, so measured size == built size by construction.
struct RegionOutputCursor {
    Image* image;
    // Resolved once per pass: a pass moves no byte of the store (a build
    // pass runs after the workspace opened, a measure pass only reads), so
    // every element resolves against it instead of paying a virtual get()
    // per header read and write.
    char* base;
    AbsOffType wsAbs;  // workspace absolute base (0 in measure mode)
    SizeType cursor;   // next free data position, region-relative
    bool measure;
    // Byte-domain verdict of the whole region, sticky: restated interiors
    // run on throwaway per-element streams, so a stream flag alone would
    // be dropped at the element boundary and the pass would claim a
    // region with a skipped header.
    bool ok;

    char* at(SizeType pos) {
        assert(base == image->get(0) && "region pass: the store moved under the pass's resolved base");
        return base + wsAbs + pos;
    }

    char* old(AbsOffType abs) {
        assert(base == image->get(0) && "region pass: the store moved under the pass's resolved base");
        return base + abs;
    }
};

// Region layout of one struct of type X by partial specialization. A Walker
// does not fit: the walk follows the NEW shape, which exists nowhere as a
// live structure, and every step carries three coordinates (workspace
// position written, old-region offset read, stream cursor).
//
// Every specialization provides build(rc, structPos, oldStructAbs, stream),
// laying the X at region-relative `structPos` and reading kept content from
// the old region at `oldStructAbs` (0 = fresh). An array FIELD is an
// Array-typed X at its member position, so RegionMemberBuilder and element
// recursion share these.
template<typename X, typename = void>
struct RegionElement;

// The instance walked only supplies member STRUCT OFFSETS (never written
// through): build mode runs it on the workspace copy, measure mode on the
// live old entry or a zeroed stack prototype.
struct RegionMemberBuilder : reflect::Walker<RegionMemberBuilder> {
    RegionOutputCursor* rc;
    const char* instanceBase;
    SizeType elemPos;       // region-relative position of the element struct
    AbsOffType oldElemAbs;  // 0 for new entries
    RegionInputStream* stream;

    RegionMemberBuilder(RegionOutputCursor* rc_,
                        const char* instanceBase_,
                        SizeType elemPos_,
                        AbsOffType oldElemAbs_,
                        RegionInputStream* stream_) :
        rc(rc_),
        instanceBase(instanceBase_),
        elemPos(elemPos_),
        oldElemAbs(oldElemAbs_),
        stream(stream_) {
    }

    using reflect::Walker<RegionMemberBuilder>::operator();

    template<typename Y, class Owner>
    void operator()(const char* /*name*/, Array<Y>& member, Owner& /*owner*/) {
        const auto structOff = static_cast<SizeType>(reinterpret_cast<const char*>(&member) - instanceBase);
        RegionElement<Array<Y>>::build(*rc, elemPos + structOff, oldElemAbs != 0 ? oldElemAbs + structOff : 0, *stream);
    }

    template<typename Y, class Owner>
    void operator()(const char* /*name*/, Pointer<Y>& member, Owner& /*owner*/) {
        const auto structOff = static_cast<SizeType>(reinterpret_cast<const char*>(&member) - instanceBase);
        RegionElement<Pointer<Y>>::build(*rc, elemPos + structOff, oldElemAbs != 0 ? oldElemAbs + structOff : 0, *stream);
    }

    // Explicit so partial ordering beats Walker's generic SlotMap drill
    // (which would stream-consume the two columns via the Array overload).
    template<std::uint16_t OTV, class Owner>
    void operator()(const char* /*name*/, SlotMap<OTV>& member, Owner& /*owner*/) {
        const auto structOff = static_cast<SizeType>(reinterpret_cast<const char*>(&member) - instanceBase);
        RegionElement<SlotMap<OTV>>::build(*rc, elemPos + structOff, oldElemAbs != 0 ? oldElemAbs + structOff : 0, *stream);
    }
};

// Leaf: content is bulk-copied by the owning array's build; no interior.
template<typename X>
struct RegionElement<X, typename std::enable_if<!reflect::HasOwnedOffsets<X>::value>::type> {
    static void build(RegionOutputCursor& /*rc*/,
                      SizeType /*structPos*/,
                      AbsOffType /*oldStructAbs*/,
                      RegionInputStream& /*stream*/) {
    }
};

// Headers point at the cursor even when empty - the canonical sentinel.
template<typename Y>
struct RegionElement<Array<Y>> {
    static void build(RegionOutputCursor& rc, SizeType structPos, AbsOffType oldStructAbs, RegionInputStream& stream) {
        LengthType oldLen = 0;
        AbsOffType oldDataAbs = 0;
        if (oldStructAbs != 0) {
            const auto* oldArr = reinterpret_cast<const Array<Y>*>(rc.old(oldStructAbs));
            oldLen = oldArr->numElements;
            oldDataAbs = oldStructAbs + static_cast<AbsOffType>(oldArr->relOffset);
        }
        const LengthType newLen = stream.next(oldLen);
        if (!stream.ok) {
            return;
        }
        // Byte-domain gate (see maxArrayLength): an unrepresentable assigned
        // (or restated, on an ungated image) length - or a running region
        // past the ceiling - fails the MEASURE pass through the cursor's
        // sticky verdict, so the caller refuses before any mutation.
        if (newLen > maxArrayLength<Y>()) {
            stream.ok = false;
            rc.ok = false;
            return;
        }
        const SizeType slot = arraySlotSize<Y>(newLen);
        if (slot > kMaxSlotBytes - rc.cursor) {
            stream.ok = false;
            rc.ok = false;
            return;
        }
        const SizeType dataPos = rc.cursor;
        rc.cursor += slot;
        if (!rc.measure) {
            Array<Y> hdr{};
            hdr.numElements = newLen;
            hdr.relOffset = static_cast<RelOffType>(dataPos) - static_cast<RelOffType>(structPos);
            std::memcpy(rc.at(structPos), &hdr, sizeof(hdr));
        }
        fill(rc, dataPos, oldDataAbs, oldLen, newLen, stream);
    }

    // Data-slot fill without the header - also RegionPass's root entry,
    // whose target array keeps its header outside the region (numElements
    // is committed by the executor). Leaf elements: one bulk prefix copy.
    template<typename Z = Y>
    static typename std::enable_if<!reflect::HasOwnedOffsets<Z>::value, void>::type fill(RegionOutputCursor& rc,
                                                                                         SizeType dataPos,
                                                                                         AbsOffType oldDataAbs,
                                                                                         LengthType oldLen,
                                                                                         LengthType newLen,
                                                                                         RegionInputStream& /*stream*/) {
        if (rc.measure) {
            return;
        }
        const LengthType keep = oldLen < newLen ? oldLen : newLen;
        if (keep > 0u && oldDataAbs != 0) {
            std::memcpy(rc.at(dataPos), rc.old(oldDataAbs), static_cast<std::size_t>(keep) * sizeof(Z));
        }
    }

    template<typename Z = Y>
    static typename std::enable_if<reflect::HasOwnedOffsets<Z>::value, void>::type fill(RegionOutputCursor& rc,
                                                                                        SizeType dataPos,
                                                                                        AbsOffType oldDataAbs,
                                                                                        LengthType oldLen,
                                                                                        LengthType newLen,
                                                                                        RegionInputStream& stream) {
        // Exit on either verdict: an exhausted stream clears `stream.ok`; a
        // Pointer / SlotMap slot overflow reports only through the sticky
        // `rc.ok`.
        for (LengthType i = 0; i < newLen; ++i) {
            if (!stream.ok || !rc.ok) {
                return;
            }
            const AbsOffType oldElemAbs = (i < oldLen && oldDataAbs != 0) ? oldDataAbs + i * sizeOf<Z>() : 0;
            RegionElement<Z>::build(rc, dataPos + i * sizeOf<Z>(), oldElemAbs, stream);
        }
    }

    // Positional-edit fill: new element i sources old element srcOf(i)
    // instead of i. Restate-only (interior shapes come from each SOURCE
    // element's live layout), which is what makes shifted entries carry
    // their whole subtree while skipped entries' payloads / pointer targets
    // are reclaimed by never being copied. Applies at the edited array's
    // own elements only; descent stays positional within each source.
    template<typename Z = Y>
    static typename std::enable_if<!reflect::HasOwnedOffsets<Z>::value, void>::type fillShifted(RegionOutputCursor& rc,
                                                                                                SizeType dataPos,
                                                                                                AbsOffType oldDataAbs,
                                                                                                LengthType oldLen,
                                                                                                LengthType newLen,
                                                                                                const EditSpec& edit) {
        N2IO_UNUSED(newLen);
        if (rc.measure || oldDataAbs == 0) {
            return;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        if (edit.operation == EditSpec::Operation::Insert) {
            // [0, index) keeps position; old [index, oldLen) lands
            // edit.numElements slots up; the fresh span restates the foreign
            // source or stays pre-zeroed workspace.
            if (edit.index > 0u) {
                std::memcpy(rc.at(dataPos), rc.old(oldDataAbs), static_cast<std::size_t>(edit.index) * sizeof(Z));
            }
            if (oldLen > edit.index) {
                std::memcpy(rc.at(dataPos + (edit.index + edit.numElements) * sizeOf<Z>()),
                            rc.old(oldDataAbs + edit.index * sizeOf<Z>()),
                            static_cast<std::size_t>(oldLen - edit.index) * sizeof(Z));
            }
            if (edit.foreignSrcAbs != 0) {
                std::memcpy(rc.at(dataPos + edit.index * sizeOf<Z>()),
                            rc.old(edit.foreignSrcAbs),
                            static_cast<std::size_t>(edit.numElements) * sizeof(Z));
            }
        } else if (edit.operation == EditSpec::Operation::Remove) {
            if (edit.index > 0u) {
                std::memcpy(rc.at(dataPos), rc.old(oldDataAbs), static_cast<std::size_t>(edit.index) * sizeof(Z));
            }
            if (oldLen > edit.index + edit.numElements) {
                std::memcpy(rc.at(dataPos + edit.index * sizeOf<Z>()),
                            rc.old(oldDataAbs + (edit.index + edit.numElements) * sizeOf<Z>()),
                            static_cast<std::size_t>(oldLen - edit.index - edit.numElements) * sizeof(Z));
            }
        } else {
            // Move: identity outside [lo, hi), the block at destIndex, the
            // displaced span shifted by numElements.
            const auto f = edit.index;
            const auto t = edit.destIndex;
            const auto c = edit.numElements;
            const auto lo = f < t ? f : t;
            const auto hi = (f < t ? t : f) + c;
            if (lo > 0u) {
                std::memcpy(rc.at(dataPos), rc.old(oldDataAbs), static_cast<std::size_t>(lo) * sizeof(Z));
            }
            std::memcpy(rc.at(dataPos + t * sizeOf<Z>()),
                        rc.old(oldDataAbs + f * sizeOf<Z>()),
                        static_cast<std::size_t>(c) * sizeof(Z));
            if (t < f) {
                std::memcpy(rc.at(dataPos + (t + c) * sizeOf<Z>()),
                            rc.old(oldDataAbs + t * sizeOf<Z>()),
                            static_cast<std::size_t>(f - t) * sizeof(Z));
            } else if (t > f) {
                std::memcpy(rc.at(dataPos + f * sizeOf<Z>()),
                            rc.old(oldDataAbs + (f + c) * sizeOf<Z>()),
                            static_cast<std::size_t>(t - f) * sizeof(Z));
            }
            if (oldLen > hi) {
                std::memcpy(rc.at(dataPos + hi * sizeOf<Z>()),
                            rc.old(oldDataAbs + hi * sizeOf<Z>()),
                            static_cast<std::size_t>(oldLen - hi) * sizeof(Z));
            }
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    template<typename Z = Y>
    static typename std::enable_if<reflect::HasOwnedOffsets<Z>::value, void>::type fillShifted(RegionOutputCursor& rc,
                                                                                               SizeType dataPos,
                                                                                               AbsOffType oldDataAbs,
                                                                                               LengthType oldLen,
                                                                                               LengthType newLen,
                                                                                               const EditSpec& edit) {
        for (LengthType i = 0; i < newLen && rc.ok; ++i) {
            LengthType src = 0;
            bool fresh = false;
            if (edit.operation == EditSpec::Operation::Insert) {
                if (i < edit.index) {
                    src = i;
                } else if (i < edit.index + edit.numElements) {
                    fresh = true;
                } else {
                    src = i - edit.numElements;
                }
            } else if (edit.operation == EditSpec::Operation::Remove) {
                src = (i < edit.index) ? i : i + edit.numElements;
            } else {
                // Move: the leaf variant's mapping.
                const auto f = edit.index;
                const auto t = edit.destIndex;
                const auto c = edit.numElements;
                const auto lo = f < t ? f : t;
                const auto hi = (f < t ? t : f) + c;
                if (i < lo || i >= hi) {
                    src = i;
                } else if (i >= t && i < t + c) {
                    src = f + (i - t);
                } else {
                    src = t < f ? i - c : i + c;
                }
            }
            AbsOffType oldElemAbs = (!fresh && src < oldLen && oldDataAbs != 0) ? oldDataAbs + src * sizeOf<Z>() : 0;
            if (fresh && edit.foreignSrcAbs != 0) {
                oldElemAbs = edit.foreignSrcAbs + (i - edit.index) * sizeOf<Z>();  // cross-unit copy source
            }
            // Fresh elements (oldElemAbs == 0) build default-shaped.
            RegionInputStream restate{nullptr, 0u};
            RegionElement<Z>::build(rc, dataPos + i * sizeOf<Z>(), oldElemAbs, restate);
        }
    }
};

// Pointer<Y>: null stays null (workspace is pre-zeroed); a kept non-null
// target reserves its aligned slot at the cursor and keeps its interior
// shape verbatim - the stream's reach ends at Pointers.
template<typename Y>
struct RegionElement<Pointer<Y>> {
    static void build(RegionOutputCursor& rc, SizeType structPos, AbsOffType oldStructAbs, RegionInputStream& /*stream*/) {
        RelOffType oldRel = 0;
        if (oldStructAbs != 0) {
            oldRel = *reinterpret_cast<const RelOffType*>(rc.old(oldStructAbs));
        }
        if (oldRel == 0) {
            return;
        }
        const AbsOffType oldTargetAbs = oldStructAbs + static_cast<AbsOffType>(oldRel);
        const SizeType slot = pointerSlotSize<Y>();
        if (slot > kMaxSlotBytes - rc.cursor) {
            rc.ok = false;
            return;
        }
        const SizeType targetPos = rc.cursor;
        rc.cursor += slot;
        if (!rc.measure) {
            const RelOffType rel = static_cast<RelOffType>(targetPos) - static_cast<RelOffType>(structPos);
            std::memcpy(rc.at(structPos), &rel, sizeof(rel));
            std::memcpy(rc.at(targetPos), rc.old(oldTargetAbs), static_cast<std::size_t>(sizeOf<Y>()));
        }
        RegionInputStream restate{nullptr, 0u};
        RegionElement<Y>::build(rc, targetPos, oldTargetAbs, restate);
    }
};

// SlotMap<OTV>: never reshaped by a length stream (assign/tombstone
// discipline belongs to direct `ids` resizes) - restate both columns.
template<std::uint16_t OTV>
struct RegionElement<SlotMap<OTV>> {
    static void build(RegionOutputCursor& rc, SizeType structPos, AbsOffType oldStructAbs, RegionInputStream& /*stream*/) {
        RegionInputStream restate{nullptr, 0u};
        const SizeType idsOff = offsetof(SlotMap<OTV>, ids);
        const SizeType mapOff = offsetof(SlotMap<OTV>, ordinalToSlot);
        RegionElement<Array<PersistentId>>::build(rc, structPos + idsOff, oldStructAbs != 0 ? oldStructAbs + idsOff : 0, restate);
        RegionElement<Array<Array<LengthType>>>::build(rc,
                                                       structPos + mapOff,
                                                       oldStructAbs != 0 ? oldStructAbs + mapOff : 0,
                                                       restate);
    }
};

// Reflectable entry struct: byte-copy preserves scalars and padding; the
// member walk overwrites the stale Array/Pointer headers.
template<typename X>
struct RegionElement<X, typename std::enable_if<reflect::HasFields<X>::value && reflect::HasOwnedOffsets<X>::value>::type> {
    static void build(RegionOutputCursor& rc, SizeType structPos, AbsOffType oldStructAbs, RegionInputStream& stream) {
        if (!rc.measure && oldStructAbs != 0) {
            std::memcpy(rc.at(structPos), rc.old(oldStructAbs), static_cast<std::size_t>(sizeOf<X>()));
        }
        if (!rc.measure) {
            auto* ws = reinterpret_cast<X*>(rc.at(structPos));
            RegionMemberBuilder mb{&rc, reinterpret_cast<const char*>(ws), structPos, oldStructAbs, &stream};
            reflect::applyFields(*ws, mb);
        } else if (oldStructAbs != 0) {
            auto* live = reinterpret_cast<X*>(rc.old(oldStructAbs));
            RegionMemberBuilder mb{&rc, reinterpret_cast<const char*>(live), structPos, oldStructAbs, &stream};
            reflect::applyFields(*live, mb);
        } else {
            X proto{};
            RegionMemberBuilder mb{&rc, reinterpret_cast<const char*>(&proto), structPos, oldStructAbs, &stream};
            reflect::applyFields(proto, mb);
        }
    }
};

// Locates the target Array<U> and runs one region pass in the typed context
// (the visitor overload IS the type dispatch). Measure: validate the stream
// and size the new region, no mutation. Build: lay the new region into the
// pre-zeroed workspace. `oldLength` comes from the caller because the outer
// numElements is committed before the build pass runs.
struct RegionPass : reflect::Walker<RegionPass> {
    Image* image;
    char* base;
    AbsOffType targetOffset;
    LengthType newLength;
    LengthType oldLength;
    const LengthType* streamCur;  // nullptr = restate mode
    LengthType streamRemaining;
    AbsOffType wsAbs;  // build workspace; 0 for measure
    bool measure;
    EditSpec edit;  // Operation != None runs fillShifted instead of the stream fill
    bool found;
    bool ok;
    bool unchanged;  // every consumed length matched the live one: structural no-op
    SizeType regionSize;
    AbsOffType dataAbs;  // the target's old data start (found only)

    RegionPass(Image* image_,
               AbsOffType targetOffset_,
               LengthType newLength_,
               LengthType oldLength_,
               const LengthType* streamCur_,
               LengthType streamRemaining_,
               AbsOffType wsAbs_,
               bool measure_,
               EditSpec edit_ = EditSpec{}) :
        image(image_),
        base(image_->get(0)),
        targetOffset(targetOffset_),
        newLength(newLength_),
        oldLength(oldLength_),
        streamCur(streamCur_),
        streamRemaining(streamRemaining_),
        wsAbs(wsAbs_),
        measure(measure_),
        edit(edit_),
        found(false),
        ok(false),
        unchanged(false),
        regionSize(0),
        dataAbs(0) {
    }

    using reflect::Walker<RegionPass>::operator();

    // Ancestor-only descent (the OffsetShifter rule), load-bearing here:
    // the build pass runs AFTER the sibling patch re-offset the edited
    // unit's sibling headers and BEFORE the tail moves, so descending a
    // sibling would chase not-yet-moved offsets; the target's own
    // ancestors and the old region are read in place.
    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& owner) {
        if (found) {
            return;
        }
        const auto abs = offsetOf(base, array);
        if (abs != targetOffset) {
            if (abs + static_cast<AbsOffType>(array.relOffset) <= targetOffset) {
                reflect::descendArray(*this, array, owner);
            }
            return;
        }
        found = true;
        RegionOutputCursor rc{image, base, wsAbs, arraySlotSize<U>(newLength), measure, true};
        const auto oldDataAbs = abs + static_cast<AbsOffType>(array.relOffset);
        dataAbs = oldDataAbs;
        if (edit.operation != EditSpec::Operation::None) {
            RegionElement<Array<U>>::fillShifted(rc, 0u, oldDataAbs, oldLength, newLength, edit);
            ok = rc.ok;  // edit mode restates interiors; only the byte domain can fail
            unchanged = false;
        } else {
            RegionInputStream stream{streamCur, streamRemaining};
            RegionElement<Array<U>>::fill(rc, 0u, oldDataAbs, oldLength, newLength, stream);
            ok = rc.ok && stream.ok && stream.remaining == 0u;
            unchanged = ok && newLength == oldLength && !stream.sawChange;
        }
        regionSize = rc.cursor;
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
};

}  // namespace impl
}  // namespace n2io
