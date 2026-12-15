// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// dna3 compare, templated impl of the public `dna3/Compare.h`: authors wrap
// `dna3::ext::compare<TSchema>` from their .cpp.

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/CompareImpl.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/Backing.h"
#include "dna3/Compare.h"
#include "dna3/DNA.h"
#include "dna3/EnumReflect.h"
#include "dna3/Fragment.h"

#include <n2io/Buffer.h>
#include <n2io/FieldWalk.h>
#include <n2io/Flags.h>
#include <n2io/Hash.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/TableWalk.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>
#include <n2io/Unit.h>
#include <n2io/Utils.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

namespace dna3 {
namespace impl {

// Float comparison. Bit-exact reinterprets to uint32 (operator== treats NaN
// as unequal and -0 == +0; both wrong for "did the bits change"). Epsilon
// variants apply the configured tolerance to bit-different FINITE values:
// equal bits are Equal in every mode, and a non-finite value is never
// epsilon-close to anything else (inf - inf is NaN, inf <= inf * eps holds).
// The tolerance arithmetic runs in double, where no float difference or
// scaled magnitude overflows: in float FLT_MAX against -FLT_MAX turns both
// sides of the relative test into infinity and reads as Equal.
inline bool floatsEqualUnderCfg(float a, float b, const DiffConfig& cfg) {
    std::uint32_t ai = 0;
    std::uint32_t bi = 0;
    std::memcpy(&ai, &a, sizeof(float));
    std::memcpy(&bi, &b, sizeof(float));
    if (ai == bi || cfg.floatCompare == DiffConfig::BitExact) {
        return ai == bi;
    }
    if (!std::isfinite(a) || !std::isfinite(b)) {
        return false;
    }
    const double da = static_cast<double>(a);
    const double db = static_cast<double>(b);
    const double d = std::fabs(da - db);
    const double epsilon = static_cast<double>(cfg.epsilon);
    if (cfg.floatCompare == DiffConfig::AbsEpsilon) {
        return d <= epsilon;
    }
    const double aa = std::fabs(da);
    const double ab = std::fabs(db);
    return d <= epsilon * (aa > ab ? aa : ab);
}

// Hash short-circuit is correct only under bit-exact float comparison
// AND positional slot-map matching - loosening either lets byte-
// different units stay config-equivalent, and the short-circuit
// would skip needed field walks.
inline bool canShortCircuit(const DiffConfig& cfg) {
    return cfg.floatCompare == DiffConfig::BitExact && cfg.slotMapMatch == DiffConfig::Positional;
}

// Binds the shared kernel field walk (n2io/FieldWalk.h) to a DiffVisitor with
// every event tagged OnlyIn{A|B}, emitting the full nested field tree (the
// missing side reported as a default-constructed value for typed leaves, as
// a null byte pointer in `onScalarBytes`). The same traversal
// backs `introspect()`, so one-sided subtrees cannot drift from it.
struct OneSidedDiffEmitter {
    DiffVisitor* sink;
    DiffVisitor::Presence presence;  // OnlyInA or OnlyInB

    bool isA() const {
        return presence == DiffVisitor::Presence::OnlyInA;
    }

    void fieldEnum(const n2io::EnumMetadata& metadata) {
        sink->onFieldEnum(metadata);
    }

    n2io::Control fieldBegin(const char* name, n2io::TypeTag leafType, n2io::FieldSemantic semantic, n2io::RefFlags flags) {
        sink->onFieldBegin(presence, name, leafType, semantic, flags);
        return n2io::Control::Continue;  // diff visitors carry no walk control
    }

    void fieldEnd() {
        sink->onFieldEnd(DiffVisitor::Verdict::Different);
    }

    n2io::Control arrayBegin(n2io::LengthType len) {
        sink->onArrayBegin(isA() ? len : 0u, isA() ? 0u : len);
        return n2io::Control::Continue;  // diff visitors carry no walk control
    }

    void arrayEnd() {
        sink->onArrayEnd(DiffVisitor::Verdict::Different);
    }

    void arrayIndex(n2io::LengthType i) {
        sink->onArrayIndex(presence, i);
    }

    void leaf(n2io::PersistentId v) {
        if (isA()) {
            sink->onPersistentId(DiffVisitor::Verdict::Different, v, n2io::PersistentId{}, n2io::diff(v, n2io::PersistentId{}));
        } else {
            sink->onPersistentId(DiffVisitor::Verdict::Different, n2io::PersistentId{}, v, n2io::diff(n2io::PersistentId{}, v));
        }
    }

    void leaf(float v) {
        if (isA()) {
            sink->onFloat(DiffVisitor::Verdict::Different, v, 0.0f);
        } else {
            sink->onFloat(DiffVisitor::Verdict::Different, 0.0f, v);
        }
    }

    void leaf(std::uint64_t v) {
        if (isA()) {
            sink->onU64(DiffVisitor::Verdict::Different, v, 0u);
        } else {
            sink->onU64(DiffVisitor::Verdict::Different, 0u, v);
        }
    }

    void leaf(std::uint32_t v) {
        if (isA()) {
            sink->onU32(DiffVisitor::Verdict::Different, v, 0u);
        } else {
            sink->onU32(DiffVisitor::Verdict::Different, 0u, v);
        }
    }

    void leaf(std::uint16_t v) {
        if (isA()) {
            sink->onU16(DiffVisitor::Verdict::Different, v, 0u);
        } else {
            sink->onU16(DiffVisitor::Verdict::Different, 0u, v);
        }
    }

    void leaf(std::uint8_t v) {
        if (isA()) {
            sink->onU8(DiffVisitor::Verdict::Different, v, 0u);
        } else {
            sink->onU8(DiffVisitor::Verdict::Different, 0u, v);
        }
    }

    void leaf(n2io::ObjectType v) {
        if (isA()) {
            sink->onObjectType(DiffVisitor::Verdict::Different, v, n2io::ObjectType{});
        } else {
            sink->onObjectType(DiffVisitor::Verdict::Different, n2io::ObjectType{}, v);
        }
    }

    void leaf(char v) {
        leaf(static_cast<std::uint8_t>(v));
    }

    // Catch-all for scalars not covered above (schema enums, opaque byte
    // structs) - report as raw bytes.
    template<class T>
    typename std::enable_if<!n2io::reflect::IsReflectable<T>::value, void>::type leaf(const T& v) {
        if (isA()) {
            sink->onScalarBytes(DiffVisitor::Verdict::Different, &v, nullptr, sizeof(T));
        } else {
            sink->onScalarBytes(DiffVisitor::Verdict::Different, nullptr, &v, sizeof(T));
        }
    }
};

using OneSidedPolicy = n2io::walk::FieldEventPolicy<OneSidedDiffEmitter>;

// Drives A's field walk; B's matching field lives at the same offset within
// B's parallel owner (`bOwnerBytes`, pushed/popped on nested-struct descents).
// `TAllocator` supplies the scratch made under cfg.slotMapMatch == ByPidValue.
template<class TAllocator>
struct PairedFieldVisitor {
    DiffVisitor* sink;
    const DiffConfig& cfg;
    const char* bOwnerBytes;  // raw byte pointer to B's parallel owner
    TAllocator alloc;
    // Every inequality (leaf, one-sided element, length mismatch) bumps
    // this; a frame's end verdict is "did it move while the subtree
    // walked" - the one-counter aggregation that keeps exact verdicts on
    // every end event in a single streaming pass.
    std::uint64_t changes;

    DiffVisitor::Verdict note(bool eq) {
        changes += eq ? 0u : 1u;
        return eq ? DiffVisitor::Verdict::Equal : DiffVisitor::Verdict::Different;
    }

    DiffVisitor::Verdict verdictSince(std::uint64_t snapshot) const {
        return changes == snapshot ? DiffVisitor::Verdict::Equal : DiffVisitor::Verdict::Different;
    }

    template<class TField, class TOwner>
    static std::ptrdiff_t offsetOf(const TField& field, const TOwner& owner) {
        return reinterpret_cast<const char*>(&field) - reinterpret_cast<const char*>(&owner);
    }

    // ONE field-header emission per container form, mirroring
    // FieldEventPolicy::enterField: begin (schema classification) + enum
    // metadata (facts of the FIELD, never value-dependent). Sequenced
    // explicitly because classifyMember writes `flags`.
    template<class T, class TOwner>
    void emitFieldHeader(const char* name, std::ptrdiff_t off) {
        n2io::RefFlags flags = n2io::RefFlags::None;
        const n2io::FieldSemantic semantic = n2io::walk::classifyMember<TOwner>(static_cast<std::size_t>(off), flags);
        sink->onFieldBegin(DiffVisitor::Presence::Both, name, n2io::walk::TypeTagOf<T>::value, semantic, flags);
        n2io::walk::fieldEnumOf<T>(*this);
    }

    void fieldEnum(const n2io::EnumMetadata& metadata) {
        sink->onFieldEnum(metadata);
    }

    template<class TField>
    TField& bFieldAt(std::ptrdiff_t offset) const {
        return *reinterpret_cast<TField*>(const_cast<char*>(bOwnerBytes) + offset);
    }

    // Element-level dispatch (paired).

    void diff(n2io::PersistentId a, n2io::PersistentId b) {
        const auto fd = n2io::diff(a, b);
        sink->onPersistentId(note(!fd.any()), a, b, fd);
    }

    void diff(float a, float b) {
        sink->onFloat(note(floatsEqualUnderCfg(a, b, cfg)), a, b);
    }

    void diff(std::uint32_t a, std::uint32_t b) {
        sink->onU32(note(a == b), a, b);
    }

    void diff(std::uint64_t a, std::uint64_t b) {
        sink->onU64(note(a == b), a, b);
    }

    void diff(std::uint16_t a, std::uint16_t b) {
        sink->onU16(note(a == b), a, b);
    }

    void diff(std::uint8_t a, std::uint8_t b) {
        sink->onU8(note(a == b), a, b);
    }

    void diff(n2io::ObjectType a, n2io::ObjectType b) {
        sink->onObjectType(note(a == b), a, b);
    }

    void diff(char a, char b) {
        sink->onU8(note(a == b), static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b));
    }

    // Catch-all for scalars: memcmp the bytes, report via onScalarBytes.
    template<class T>
    typename std::enable_if<!n2io::reflect::IsReflectable<T>::value, void>::type diff(const T& a, const T& b) {
        sink->onScalarBytes(note(std::memcmp(&a, &b, sizeof(T)) == 0), &a, &b, sizeof(T));
    }

    // Native U[N]: a sequence whose extent pairs by construction, so every
    // element is Both and the walk is positional under every slotMapMatch;
    // elements take the same element dispatch as Array<U> elements.
    template<class U, std::size_t N>
    void diff(U (&a)[N], U (&b)[N]) {
        const n2io::LengthType length = N;
        const auto snapshot = changes;
        sink->onArrayBegin(length, length);
        for (n2io::LengthType i = 0; i < length; ++i) {
            sink->onArrayIndex(DiffVisitor::Presence::Both, i);
            diff(a[i], b[i]);
        }
        sink->onArrayEnd(verdictSince(snapshot));
    }

    template<class T>
    typename std::enable_if<n2io::reflect::IsReflectable<T>::value, void>::type diff(T& a, T& b) {
        const char* saved = bOwnerBytes;
        bOwnerBytes = reinterpret_cast<const char*>(&b);
        n2io::reflect::applyFields(a, *this);
        bOwnerBytes = saved;
    }
    // Generic Array<U> diff: positional walk. The PID-specialised overload
    // below routes Array<PersistentId> through cfg.slotMapMatch.
    template<class U>
    void diff(n2io::Array<U>& a, n2io::Array<U>& b) {
        diffArrayPositional(a, b);
    }

    // Pointer<U> (e.g. inside Array<Pointer<T>>): without this, it would
    // memcmp the relOffset bytes instead of the pointed-to content. Handle
    // null parity per side; descend when both hold.
    template<class U>
    void diff(n2io::Pointer<U>& a, n2io::Pointer<U>& b) {
        if (a && b) {
            diff(*a, *b);
        } else if (a) {
            diffOnlyA(*a);
        } else if (b) {
            diffOnlyB(*b);
        }
    }

    // Single-side element dispatch: hand the element to the shared
    // one-sided walker. `visitElement` recurses described types via
    // applyFields and routes leaves/containers to the walker's overloads
    // (no field framing - element context, name == nullptr).

    template<class T>
    void diffOnlyA(T& a) {
        N2IO_UNUSED(note(false));  // a one-sided element is a difference
        n2io::walk::walkDetachedValue(a, OneSidedDiffEmitter{sink, DiffVisitor::Presence::OnlyInA});
    }

    template<class T>
    void diffOnlyB(T& b) {
        N2IO_UNUSED(note(false));
        n2io::walk::walkDetachedValue(b, OneSidedDiffEmitter{sink, DiffVisitor::Presence::OnlyInB});
    }

    // Container walks (paired).

    // PID-specialised `diff(Array<U>&,...)`: Positional -> generic helper,
    // ByPidValue -> the set-based walk below.
    void diff(n2io::Array<n2io::PersistentId>& a, n2io::Array<n2io::PersistentId>& b) {
        if (cfg.slotMapMatch == DiffConfig::ByPidValue) {
            diffArrayByPidValue(a, b);
        } else {
            diffArrayPositional(a, b);
        }
    }

    // Positional walk. Named distinctly from `diff` so the PID
    // specialisation can call it without recursing through overload resolution.
    template<class U>
    void diffArrayPositional(n2io::Array<U>& a, n2io::Array<U>& b) {
        const auto lenA = a.length();
        const auto lenB = b.length();
        const auto snapshot = changes;
        sink->onArrayBegin(lenA, lenB);
        const auto common = lenA < lenB ? lenA : lenB;
        for (n2io::LengthType i = 0; i < common; ++i) {
            sink->onArrayIndex(DiffVisitor::Presence::Both, i);
            diff(a[i], b[i]);
        }
        for (n2io::LengthType i = common; i < lenA; ++i) {
            sink->onArrayIndex(DiffVisitor::Presence::OnlyInA, i);
            diffOnlyA(a[i]);
        }
        for (n2io::LengthType i = common; i < lenB; ++i) {
            sink->onArrayIndex(DiffVisitor::Presence::OnlyInB, i);
            diffOnlyB(b[i]);
        }
        sink->onArrayEnd(verdictSince(snapshot));
    }

    // Set-based diff for Array<PersistentId> under ByPidValue: same PID at
    // different slots reads as "same identity, slot reshuffled".
    void diffArrayByPidValue(n2io::Array<n2io::PersistentId>& a, n2io::Array<n2io::PersistentId>& b) {
        const auto lenA = a.length();
        const auto lenB = b.length();
        using TPidAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<n2io::PersistentId>;
        std::vector<n2io::PersistentId, TPidAlloc> aSorted(TPidAlloc{alloc});
        std::vector<n2io::PersistentId, TPidAlloc> bSorted(TPidAlloc{alloc});
        N2IO_IGNORE_USELESS_CAST_PUSH
        aSorted.reserve(static_cast<std::size_t>(lenA));
        bSorted.reserve(static_cast<std::size_t>(lenB));
        N2IO_IGNORE_USELESS_CAST_POP
        for (n2io::LengthType i = 0; i < lenA; ++i) {
            aSorted.push_back(a[i]);
        }
        for (n2io::LengthType i = 0; i < lenB; ++i) {
            bSorted.push_back(b[i]);
        }
        auto lt = [](n2io::PersistentId x, n2io::PersistentId y) {
            if (x.hi != y.hi)
                return x.hi < y.hi;
            return x.lo < y.lo;
        };
        std::sort(aSorted.begin(), aSorted.end(), lt);
        std::sort(bSorted.begin(), bSorted.end(), lt);
        const auto snapshot = changes;
        sink->onArrayBegin(lenA, lenB);
        std::size_t i = 0;
        std::size_t j = 0;
        n2io::LengthType outIdx = 0;
        while (i < aSorted.size() && j < bSorted.size()) {
            if (aSorted[i] == bSorted[j]) {
                sink->onArrayIndex(DiffVisitor::Presence::Both, outIdx++);
                sink->onPersistentId(note(true), aSorted[i], bSorted[j], n2io::diff(aSorted[i], bSorted[j]));
                ++i;
                ++j;
            } else if (lt(aSorted[i], bSorted[j])) {
                sink->onArrayIndex(DiffVisitor::Presence::OnlyInA, outIdx++);
                diffOnlyA(aSorted[i]);
                ++i;
            } else {
                sink->onArrayIndex(DiffVisitor::Presence::OnlyInB, outIdx++);
                diffOnlyB(bSorted[j]);
                ++j;
            }
        }
        for (; i < aSorted.size(); ++i) {
            sink->onArrayIndex(DiffVisitor::Presence::OnlyInA, outIdx++);
            diffOnlyA(aSorted[i]);
        }
        for (; j < bSorted.size(); ++j) {
            sink->onArrayIndex(DiffVisitor::Presence::OnlyInB, outIdx++);
            diffOnlyB(bSorted[j]);
        }
        sink->onArrayEnd(verdictSince(snapshot));
    }

    // Field-visit overloads.

    template<class T, class TOwner>
    typename std::enable_if<!n2io::reflect::IsReflectable<T>::value, void>::type operator()(const char* name,
                                                                                            T& aField,
                                                                                            TOwner& aOwner) {
        const auto off = offsetOf(aField, aOwner);
        T& bField = bFieldAt<T>(off);
        const auto snapshot = changes;
        if (name) {
            emitFieldHeader<T, TOwner>(name, off);
        }
        diff(aField, bField);
        if (name) {
            sink->onFieldEnd(verdictSince(snapshot));
        }
    }

    template<class T, class TOwner>
    typename std::enable_if<n2io::reflect::IsReflectable<T>::value, void>::type operator()(const char* name,
                                                                                           T& aField,
                                                                                           TOwner& aOwner) {
        const auto off = offsetOf(aField, aOwner);
        T& bField = bFieldAt<T>(off);
        const auto snapshot = changes;
        if (name) {
            emitFieldHeader<T, TOwner>(name, off);
        }
        const char* saved = bOwnerBytes;
        bOwnerBytes = reinterpret_cast<const char*>(&bField);
        n2io::reflect::applyFields(aField, *this);
        bOwnerBytes = saved;
        if (name) {
            sink->onFieldEnd(verdictSince(snapshot));
        }
    }

    // Generic Array<U> handler; `diff(aArr, bArr)` routes to the positional
    // template or the PID-specialised dispatcher for U == PersistentId.
    template<class U, class TOwner>
    void operator()(const char* name, n2io::Array<U>& aArr, TOwner& aOwner) {
        const auto off = offsetOf(aArr, aOwner);
        n2io::Array<U>& bArr = bFieldAt<n2io::Array<U>>(off);
        const auto snapshot = changes;
        if (name) {
            emitFieldHeader<n2io::Array<U>, TOwner>(name, off);
        }
        diff(aArr, bArr);
        if (name) {
            sink->onFieldEnd(verdictSince(snapshot));
        }
    }

    template<std::uint16_t OTV, class TOwner>
    void operator()(const char* name, n2io::SlotMap<OTV>& aSlotMap, TOwner& aOwner) {
        const auto off = offsetOf(aSlotMap, aOwner);
        auto& bSlotMap = bFieldAt<n2io::SlotMap<OTV>>(off);
        const auto snapshot = changes;
        if (name) {
            emitFieldHeader<n2io::SlotMap<OTV>, TOwner>(name, off);
        }
        const char* saved = bOwnerBytes;
        bOwnerBytes = reinterpret_cast<const char*>(&bSlotMap);
        (*this)("ids", aSlotMap.ids, aSlotMap);
        (*this)("ordinalToSlot", aSlotMap.ordinalToSlot, aSlotMap);
        bOwnerBytes = saved;
        if (name) {
            sink->onFieldEnd(verdictSince(snapshot));
        }
    }

    template<class U, class TOwner>
    void operator()(const char* name, n2io::Pointer<U>& aPtr, TOwner& aOwner) {
        const auto off = offsetOf(aPtr, aOwner);
        auto& bPtr = bFieldAt<n2io::Pointer<U>>(off);
        const auto snapshot = changes;
        if (name) {
            emitFieldHeader<n2io::Pointer<U>, TOwner>(name, off);
        }
        if (aPtr && bPtr) {
            diff(*aPtr, *bPtr);
        } else if (aPtr) {
            diffOnlyA(*aPtr);
        } else if (bPtr) {
            diffOnlyB(*bPtr);
        }
        if (name) {
            sink->onFieldEnd(verdictSince(snapshot));
        }
    }
};

// PairedUnitDispatcher - bind a (TUnit, byte) pair to the paired walker.
template<class TAllocator>
struct PairedUnitDispatcher {
    const n2io::Image* aImage;
    n2io::AbsOffType aUnitOffset;
    const n2io::Image* bImage;
    n2io::AbsOffType bUnitOffset;
    PairedFieldVisitor<TAllocator>* fieldVisitor;

    template<class TUnit>
    void operator()() {
        // const_cast for the walk's non-const signature; visitor is
        // strictly read-only.
        auto* aUnit = reinterpret_cast<TUnit*>(const_cast<char*>(aImage->get(aUnitOffset)));
        auto* bUnit = reinterpret_cast<TUnit*>(const_cast<char*>(bImage->get(bUnitOffset)));
        fieldVisitor->bOwnerBytes = reinterpret_cast<const char*>(bUnit);
        n2io::reflect::applyFields(*aUnit, *fieldVisitor);
    }
};

// Per-unit compare (templated on TSchema for the field walk).
// Returns whether the pair differed (feeds the enclosing fragment
// verdict).
template<class TSchema, class TAllocator>
inline bool compareUnitPair(const n2io::Index& aIdx,
                            const n2io::Image* aImage,
                            const n2io::Index& bIdx,
                            const n2io::Image* bImage,
                            DiffVisitor& sink,
                            const DiffConfig& cfg,
                            const TAllocator& alloc) {
    const bool versionsMatch = aIdx.version == bIdx.version;
    if (cfg.unitBodyPolicy == DiffConfig::SkipHashEqual && versionsMatch && canShortCircuit(cfg) &&
        unitsEqual(aIdx,
                   aImage->get(aIdx.offset(aImage->get(0))),
                   bIdx,
                   bImage->get(bIdx.offset(bImage->get(0))),
                   UnitCompare::HashOrBytes)) {
        sink.onUnitBegin(DiffVisitor::Presence::Both, aIdx.type, aIdx.id, aIdx.version, bIdx.version);
        sink.onUnitBodySkipped(aIdx.type, aIdx.id);
        sink.onUnitEnd(DiffVisitor::Verdict::Equal);
        return false;
    }

    sink.onUnitBegin(DiffVisitor::Presence::Both, aIdx.type, aIdx.id, aIdx.version, bIdx.version);
    bool changed = !versionsMatch;
    if (versionsMatch) {
        n2io::walk::TableFrameBeginDispatcher<DiffVisitor> frameBegin{&sink};
        TSchema::forUnit(aIdx.type, aIdx.version, frameBegin);
        PairedFieldVisitor<TAllocator> field{&sink, cfg, nullptr, alloc, 0u};
        PairedUnitDispatcher<TAllocator> dispatch{
            aImage,
            aIdx.offset(aImage->get(0)),
            bImage,
            bIdx.offset(bImage->get(0)),
            &field,
        };
        const bool known = TSchema::forUnit(aIdx.type, aIdx.version, dispatch);
        n2io::walk::TableFrameEndDispatcher<DiffVisitor> frameEnd{&sink};
        TSchema::forUnit(aIdx.type, aIdx.version, frameEnd);
        // A unit type outside TSchema walks no fields; the end verdict must
        // still be exact, so it falls back to the byte compare.
        changed = known ? field.changes != 0u
                        : !unitsEqual(aIdx,
                                      aImage->get(aIdx.offset(aImage->get(0))),
                                      bIdx,
                                      bImage->get(bIdx.offset(bImage->get(0))),
                                      UnitCompare::Bytes);
    }
    sink.onUnitEnd(changed ? DiffVisitor::Verdict::Different : DiffVisitor::Verdict::Equal);
    return changed;
}

// Emit a OnlyIn{A|B} unit with its full nested field walk.
template<class TSchema>
inline void emitOneSidedUnit(const n2io::Index& idx,
                             const n2io::Image* image,
                             DiffVisitor::Presence presence,
                             DiffVisitor& sink) {
    sink.onUnitBegin(presence,
                     idx.type,
                     idx.id,
                     presence == DiffVisitor::Presence::OnlyInA ? idx.version : 0u,
                     presence == DiffVisitor::Presence::OnlyInB ? idx.version : 0u);
    n2io::walk::TableFrameBeginDispatcher<DiffVisitor> frameBegin{&sink};
    TSchema::forUnit(idx.type, idx.version, frameBegin);
    OneSidedPolicy one{OneSidedDiffEmitter{&sink, presence}};
    // const_cast for the walk: the one-sided walk is strictly read-only.
    n2io::walk::UnitWalkDispatcher<OneSidedPolicy> dispatch{const_cast<char*>(image->get(idx.offset(image->get(0)))), &one};
    TSchema::forUnit(idx.type, idx.version, dispatch);
    n2io::walk::TableFrameEndDispatcher<DiffVisitor> frameEnd{&sink};
    TSchema::forUnit(idx.type, idx.version, frameEnd);
    sink.onUnitEnd(DiffVisitor::Verdict::Different);
}

// Fragment-pair compare. Unit identity is (type, id) - version is
// representation - but the IndexTable's global sort is (type, version,
// assetId, fragmentId, id), so a partition holding two stored versions of one
// type is NOT (type, id)-ordered: gather each side's partition, sort by
// (type, id) (unique under one-version-per-(type, id)), then merge-walk.

// Merge-walk comparator: ignores version and the already-filtered (aid, fid).
// Byte-orders UnitType (no operator<).
inline bool indexLessByTypeId(const n2io::Index& a, const n2io::Index& b) {
    if (a.type != b.type) {
        return std::memcmp(&a.type, &b.type, sizeof(a.type)) < 0;
    }
    return a.id < b.id;
}

// Advance `cursor` to the next IndexTable entry matching (aid, fid),
// or past the end if none remain.
inline n2io::LengthType advanceToPartition(const n2io::IndexTable& table,
                                           n2io::LengthType cursor,
                                           n2io::AssetId aid,
                                           n2io::FragmentId fid) {
    while (cursor < table.indices.length()) {
        const auto& idx = table.indices[cursor];
        if (idx.assetId == aid && idx.fragmentId == fid) {
            break;
        }
        ++cursor;
    }
    return cursor;
}

// Enumerate every Unit in a one-sided fragment, emitting OnlyIn{A|B} events
// through the nested field walk at the same detail level as a paired walk.
// Returns the count of units skipped for non-residency.
template<class TSchema>
inline n2io::SizeType emitOneSidedFragment(const Fragment& frag, DiffVisitor::Presence presence, DiffVisitor& sink) {
    const n2io::ResidentImage* image = ext::image(&frag);
    const auto* table = n2io::viewAs<const n2io::IndexTable>(image->get(n2io::sizeOf<n2io::ImageHeader>()));
    const auto aid = frag.assetId();
    const auto fid = frag.fragmentId();
    n2io::SizeType skipped = 0;
    for (n2io::LengthType i = 0; i < table->indices.length(); ++i) {
        const auto& idx = table->indices[i];
        if (idx.assetId != aid || idx.fragmentId != fid) {
            continue;
        }
        if (residencyOf(image, table, idx) != n2io::UnitStatus::Ready) {
            ++skipped;
            continue;
        }
        emitOneSidedUnit<TSchema>(idx, image, presence, sink);
    }
    return skipped;
}

// Fragment-pair outcome: units skipped for non-residency (either side of
// a matched pair non-Ready skips the pair and counts once per side), plus
// whether anything differed (feeds the DNA-level fragment verdict).
struct FragmentPairOutcome {
    n2io::SizeType skipped;
    bool changed;
};

template<class TSchema, class TAllocator>
inline FragmentPairOutcome compareFragmentPair(const Fragment& a,
                                               const Fragment& b,
                                               DiffVisitor& sink,
                                               const DiffConfig& cfg,
                                               const TAllocator& alloc) {
    const n2io::ResidentImage* aImage = ext::image(&a);
    const n2io::ResidentImage* bImage = ext::image(&b);

    const auto* aTable = n2io::viewAs<const n2io::IndexTable>(aImage->get(n2io::sizeOf<n2io::ImageHeader>()));
    const auto* bTable = n2io::viewAs<const n2io::IndexTable>(bImage->get(n2io::sizeOf<n2io::ImageHeader>()));

    const auto aAid = a.assetId();
    const auto aFid = a.fragmentId();
    const auto bAid = b.assetId();
    const auto bFid = b.fragmentId();

    using TIdxAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<const n2io::Index*>;
    std::vector<const n2io::Index*, TIdxAlloc> aEntries{TIdxAlloc{alloc}};
    std::vector<const n2io::Index*, TIdxAlloc> bEntries{TIdxAlloc{alloc}};
    for (n2io::LengthType c = advanceToPartition(*aTable, 0, aAid, aFid); c < aTable->indices.length();
         c = advanceToPartition(*aTable, c + 1, aAid, aFid)) {
        aEntries.push_back(&aTable->indices[c]);
    }
    for (n2io::LengthType c = advanceToPartition(*bTable, 0, bAid, bFid); c < bTable->indices.length();
         c = advanceToPartition(*bTable, c + 1, bAid, bFid)) {
        bEntries.push_back(&bTable->indices[c]);
    }
    const auto byTypeId = [](const n2io::Index* x, const n2io::Index* y) { return indexLessByTypeId(*x, *y); };
    std::sort(aEntries.begin(), aEntries.end(), byTypeId);
    std::sort(bEntries.begin(), bEntries.end(), byTypeId);

    std::size_t i = 0;
    std::size_t j = 0;
    n2io::SizeType skipped = 0;
    bool changed = false;
    const auto ready = [](const n2io::ResidentImage* image, const n2io::IndexTable* table, const n2io::Index& idx) {
        return residencyOf(image, table, idx) == n2io::UnitStatus::Ready;
    };

    while (i < aEntries.size() && j < bEntries.size()) {
        const auto& aIdx = *aEntries[i];
        const auto& bIdx = *bEntries[j];
        if (aIdx.type == bIdx.type && aIdx.id == bIdx.id) {
            // Each side asked once: a read landing between two asks would
            // leave the pair neither compared nor counted.
            const bool aReady = ready(aImage, aTable, aIdx);
            const bool bReady = ready(bImage, bTable, bIdx);
            if (aReady && bReady) {
                changed = compareUnitPair<TSchema>(aIdx, aImage, bIdx, bImage, sink, cfg, alloc) || changed;
            } else {
                skipped += (aReady ? 0u : 1u) + (bReady ? 0u : 1u);
            }
            ++i;
            ++j;
        } else if (indexLessByTypeId(aIdx, bIdx)) {
            if (ready(aImage, aTable, aIdx)) {
                emitOneSidedUnit<TSchema>(aIdx, aImage, DiffVisitor::Presence::OnlyInA, sink);
                changed = true;
            } else {
                ++skipped;
            }
            ++i;
        } else {
            if (ready(bImage, bTable, bIdx)) {
                emitOneSidedUnit<TSchema>(bIdx, bImage, DiffVisitor::Presence::OnlyInB, sink);
                changed = true;
            } else {
                ++skipped;
            }
            ++j;
        }
    }
    for (; i < aEntries.size(); ++i) {
        const auto& aIdx = *aEntries[i];
        if (ready(aImage, aTable, aIdx)) {
            emitOneSidedUnit<TSchema>(aIdx, aImage, DiffVisitor::Presence::OnlyInA, sink);
            changed = true;
        } else {
            ++skipped;
        }
    }
    for (; j < bEntries.size(); ++j) {
        const auto& bIdx = *bEntries[j];
        if (ready(bImage, bTable, bIdx)) {
            emitOneSidedUnit<TSchema>(bIdx, bImage, DiffVisitor::Presence::OnlyInB, sink);
            changed = true;
        } else {
            ++skipped;
        }
    }
    return FragmentPairOutcome{skipped, changed};
}

// Diff one (type, id) unit across two fragments. Presence classes mirror the
// fragment-pair walk; residency is gated, never auto-fetched.
template<class TSchema, class TAllocator>
inline Result compareUnit(const Fragment& a,
                          const Fragment& b,
                          n2io::UnitType type,
                          n2io::UnitId id,
                          DiffVisitor& sink,
                          const DiffConfig& cfg,
                          const TAllocator& alloc) {
    const n2io::ResidentImage* aImage = ext::image(&a);
    const n2io::ResidentImage* bImage = ext::image(&b);
    const auto* aTable = n2io::viewAs<const n2io::IndexTable>(aImage->get(n2io::sizeOf<n2io::ImageHeader>()));
    const auto* bTable = n2io::viewAs<const n2io::IndexTable>(bImage->get(n2io::sizeOf<n2io::ImageHeader>()));
    const auto* aIdx = aTable->get(type, id, a.assetId(), a.fragmentId());
    const auto* bIdx = bTable->get(type, id, b.assetId(), b.fragmentId());
    if (aIdx == nullptr && bIdx == nullptr) {
        return Result{Status::UnitNotFound, 0};
    }
    if ((aIdx != nullptr && residencyOf(aImage, aTable, *aIdx) != n2io::UnitStatus::Ready) ||
        (bIdx != nullptr && residencyOf(bImage, bTable, *bIdx) != n2io::UnitStatus::Ready)) {
        return Result{Status::UnitNotResident, 0};
    }
    if (aIdx != nullptr && bIdx != nullptr) {
        N2IO_UNUSED(compareUnitPair<TSchema>(*aIdx, aImage, *bIdx, bImage, sink, cfg, alloc));
    } else if (aIdx != nullptr) {
        emitOneSidedUnit<TSchema>(*aIdx, aImage, DiffVisitor::Presence::OnlyInA, sink);
    } else {
        emitOneSidedUnit<TSchema>(*bIdx, bImage, DiffVisitor::Presence::OnlyInB, sink);
    }
    return Result{};
}

// Fragment-set matching (cross-DNA, schema-agnostic except for
// threading TSchema through to the per-fragment compare).
struct FragmentKey {
    n2io::AssetId aid;
    n2io::FragmentId fid;
    const Fragment* frag;

    bool operator<(const FragmentKey& rhs) const {
        if (aid != rhs.aid) {
            return aid < rhs.aid;
        }
        return fid < rhs.fid;
    }

    bool sameKey(const FragmentKey& rhs) const {
        return aid == rhs.aid && fid == rhs.fid;
    }
};

template<class TKeys>
inline void collectFragmentKeys(const DNA& dna, TKeys& out) {
    auto view = const_cast<DNA&>(dna).fragments();
    out.clear();
    out.reserve(view.size());
    for (auto* f : view) {
        out.push_back(FragmentKey{f->assetId(), f->fragmentId(), f});
    }
    std::sort(out.begin(), out.end());
}

inline n2io::DatabaseId headerDatabaseIdOf(const DNA& dna) {
    auto view = const_cast<DNA&>(dna).fragments();
    if (view.size() == 0u) {
        return n2io::DatabaseId{0u};
    }
    return view[0]->databaseId();
}

template<class TSchema, class TAllocator>
inline Result compare(const DNA& a, const DNA& b, DiffVisitor& sink, const DiffConfig& cfg, const TAllocator& alloc) {
    n2io::SizeType skipped = 0;
    sink.onHeader(headerDatabaseIdOf(a), headerDatabaseIdOf(b));

    using TKeyAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<FragmentKey>;
    std::vector<FragmentKey, TKeyAlloc> aKeys(TKeyAlloc{alloc});
    std::vector<FragmentKey, TKeyAlloc> bKeys(TKeyAlloc{alloc});
    collectFragmentKeys(a, aKeys);
    collectFragmentKeys(b, bKeys);

    std::size_t i = 0;
    std::size_t j = 0;
    while (i < aKeys.size() && j < bKeys.size()) {
        if (aKeys[i].sameKey(bKeys[j])) {
            sink.onFragmentBegin(DiffVisitor::Presence::Both, aKeys[i].aid, aKeys[i].fid);
            const auto outcome = compareFragmentPair<TSchema>(*aKeys[i].frag, *bKeys[j].frag, sink, cfg, alloc);
            skipped += outcome.skipped;
            sink.onFragmentEnd(outcome.changed ? DiffVisitor::Verdict::Different : DiffVisitor::Verdict::Equal);
            ++i;
            ++j;
        } else if (aKeys[i] < bKeys[j]) {
            sink.onFragmentBegin(DiffVisitor::Presence::OnlyInA, aKeys[i].aid, aKeys[i].fid);
            skipped += emitOneSidedFragment<TSchema>(*aKeys[i].frag, DiffVisitor::Presence::OnlyInA, sink);
            sink.onFragmentEnd(DiffVisitor::Verdict::Different);
            ++i;
        } else {
            sink.onFragmentBegin(DiffVisitor::Presence::OnlyInB, bKeys[j].aid, bKeys[j].fid);
            skipped += emitOneSidedFragment<TSchema>(*bKeys[j].frag, DiffVisitor::Presence::OnlyInB, sink);
            sink.onFragmentEnd(DiffVisitor::Verdict::Different);
            ++j;
        }
    }
    for (; i < aKeys.size(); ++i) {
        sink.onFragmentBegin(DiffVisitor::Presence::OnlyInA, aKeys[i].aid, aKeys[i].fid);
        skipped += emitOneSidedFragment<TSchema>(*aKeys[i].frag, DiffVisitor::Presence::OnlyInA, sink);
        sink.onFragmentEnd(DiffVisitor::Verdict::Different);
    }
    for (; j < bKeys.size(); ++j) {
        sink.onFragmentBegin(DiffVisitor::Presence::OnlyInB, bKeys[j].aid, bKeys[j].fid);
        skipped += emitOneSidedFragment<TSchema>(*bKeys[j].frag, DiffVisitor::Presence::OnlyInB, sink);
        sink.onFragmentEnd(DiffVisitor::Verdict::Different);
    }
    return skipped != 0u ? Result{Status::UnitNotResident, skipped} : Result{};
}

}  // namespace impl

namespace ext {

// Schema-parameterised diff: authors wrap it from their .cpp and expose a
// concrete function to consumers, e.g.
//
//     dna3::Result my_extension::compare(const dna3::DNA& a, const dna3::DNA& b,
//                                        dna3::DiffVisitor* sink,
//                                        const dna3::DiffConfig* cfg) {
//         return dna3::ext::compare<MySchema>(a, b, sink, cfg);
//     }
//
// The per-Unit walk routes through TSchema's `forUnit`, so extension Units
// participate alongside base Units. The set mirrors the public `dna3::compare`
// forms, their null verdict included: a null sink is NullArgument, no
// events fired; a null `cfg` is the default DiffConfig.
// Scratch rides `cfg.scratchMemRes`.

// The configuration a null `cfg` stands for.
inline const DiffConfig& diffConfigOf(const DiffConfig* cfg) {
    static constexpr DiffConfig kDefaults{};
    return cfg == nullptr ? kDefaults : *cfg;
}

template<class TSchema>
inline Result compare(const DNA& a, const DNA& b, DiffVisitor* sink, const DiffConfig* cfg = nullptr) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const DiffConfig& config = diffConfigOf(cfg);
    return dna3::impl::compare<TSchema>(a, b, *sink, config, PolyAllocator<char>{config.scratchMemRes});
}

// Whole-fragment variant (contract as the public `dna3::compare` pair form).
template<class TSchema>
inline Result compare(const Fragment& a, const Fragment& b, DiffVisitor* sink, const DiffConfig* cfg = nullptr) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const DiffConfig& config = diffConfigOf(cfg);
    const auto outcome = dna3::impl::compareFragmentPair<TSchema>(a, b, *sink, config, PolyAllocator<char>{config.scratchMemRes});
    return outcome.skipped != 0u ? Result{Status::UnitNotResident, outcome.skipped} : Result{};
}

// Per-unit variant (contract as the public per-unit `dna3::compare`).
template<class TSchema>
inline Result compare(const Fragment& a,
                      const Fragment& b,
                      n2io::UnitType type,
                      n2io::UnitId id,
                      DiffVisitor* sink,
                      const DiffConfig* cfg = nullptr) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const DiffConfig& config = diffConfigOf(cfg);
    return dna3::impl::compareUnit<TSchema>(a, b, type, id, *sink, config, PolyAllocator<char>{config.scratchMemRes});
}

}  // namespace ext

}  // namespace dna3
