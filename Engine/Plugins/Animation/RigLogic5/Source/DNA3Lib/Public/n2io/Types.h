// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Image.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/TypeDefs.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

#ifndef N2IO_DEFAULT_ALIGNMENT
    #define N2IO_DEFAULT_ALIGNMENT 64
#endif

namespace n2io {

// Array<T>, Pointer<T>: self-relative wire primitives. Both store a
// `relOffset` relative to their own address and resolve as
// `this + relOffset`, so an image maps at any address without fixup. Plain
// structs: the engine's resize / shift visitors mutate `relOffset` and
// `numElements` directly. A copy is meaningful only when a shiftBy
// re-encode follows: never hold one by value.

template<typename T>
struct Pointer {
    RelOffType relOffset;

    Pointer() :
        relOffset{} {
    }

    // Takes `const T*` like set(): a const pointee is an intended input.
    explicit Pointer(const T* ptr) :
        relOffset{} {
        set(ptr);
    }

    RelOffType offset() const {
        N2IO_IGNORE_NULL_DEREFERENCE_PUSH
        return relOffset;
        N2IO_IGNORE_NULL_DEREFERENCE_POP
    }

    Pointer<T>& operator=(T* ptr) {
        set(ptr);
        return *this;
    }

    Pointer<T>& operator=(const T* ptr) {
        set(ptr);
        return *this;
    }

    bool operator!() const {
        return isNull();
    }

    // Explicit: an implicit bool would let `p1 == p2` compare booleans and
    // the handle promote in arithmetic.
    explicit operator bool() const {
        return !isNull();
    }

    T& operator*() {
        T* target = get();
        N2IO_ASSUME_TRUE(target != nullptr);
        return *target;
    }

    const T& operator*() const {
        const T* target = get();
        N2IO_ASSUME_TRUE(target != nullptr);
        return *target;
    }

    T* operator->() {
        return get();
    }

    const T* operator->() const {
        return get();
    }

    T* get() {
        return isNull() ? nullptr : reinterpret_cast<T*>(reinterpret_cast<char*>(this) + relOffset);
    }

    const T* get() const {
        return const_cast<Pointer*>(this)->get();
    }

    void set(const T* ptr) {
        if (ptr == nullptr) {
            relOffset = 0;
        } else {
            const auto delta = reinterpret_cast<const char*>(ptr) - reinterpret_cast<char*>(this);
            assert(delta >= std::numeric_limits<RelOffType>::min() && delta <= std::numeric_limits<RelOffType>::max() &&
                   "Pointer::set delta exceeds RelOffType range");
            // A self-pointer would collapse to the null sentinel; debug-assert
            // at the assignment rather than surface as a silent null later.
            assert(delta != 0 && "Pointer::set(this) collapses to the null sentinel - see isNull() doc; "
                                 "use a parent-struct flag for self-reference semantics");
            relOffset = static_cast<RelOffType>(delta);
        }
    }

    // relOffset == 0 is the null sentinel; zero-init = null is load-bearing.
    // The format reserves no self-pointer encoding: schemas needing "points
    // at self" carry that state on the parent struct.
    // gcc 13 reports the read on a null path a caller's N2IO_ASSUME_TRUE rules out.
    bool isNull() const {
        N2IO_IGNORE_NULL_DEREFERENCE_PUSH
        return relOffset == 0;
        N2IO_IGNORE_NULL_DEREFERENCE_POP
    }

    // Shift when the pointee moved relative to the pointer. Signed `+=`
    // overflow is UB, so a cascade bug accumulating drift would misbehave
    // silently: assert in debug and do the arithmetic in the unsigned type
    // so the out-of-range case is a defined wrap. memcpy back because the
    // unsigned->signed static_cast of an out-of-range value is
    // implementation-defined before C++20.
    void shiftBy(RelOffType delta) {
        // Every shifter skips null pointers (a null has no pointee to move);
        // a shift that lands on the sentinel would silently null a live
        // pointer. Both are defects.
        assert(relOffset != 0 && "Pointer::shiftBy on the null sentinel");
        assert(((delta >= 0 && relOffset <= std::numeric_limits<RelOffType>::max() - delta) ||
                (delta < 0 && relOffset >= std::numeric_limits<RelOffType>::min() - delta)) &&
               "Pointer::shiftBy overflows RelOffType");
        using U = typename std::make_unsigned<RelOffType>::type;
        const U sum = static_cast<U>(relOffset) + static_cast<U>(delta);
        assert(sum != 0u && "Pointer::shiftBy collapsed a live pointer to the null sentinel");
        N2IO_IGNORE_STRINGOP_OVERFLOW_PUSH
        std::memcpy(&relOffset, &sum, sizeof(relOffset));
        N2IO_IGNORE_STRINGOP_OVERFLOW_POP
    }
};

template<typename T>
struct Array {
    using ValueType = T;
    static_assert(std::is_trivially_copyable<T>::value, "Only trivially copyable types are allowed.");

    RelOffType relOffset;
    LengthType numElements;

    Array() :
        relOffset{},
        numElements{} {
    }

    // gcc 13 reports the read on a null path a caller's N2IO_ASSUME_TRUE rules out.
    RelOffType offset() const {
        N2IO_IGNORE_NULL_DEREFERENCE_PUSH
        return relOffset;
        N2IO_IGNORE_NULL_DEREFERENCE_POP
    }

    LengthType length() const {
        return numElements;
    }

    T* data() {
        N2IO_IGNORE_USELESS_CAST_PUSH
        N2IO_IGNORE_NULL_DEREFERENCE_PUSH
        return reinterpret_cast<T*>(reinterpret_cast<char*>(this) + static_cast<std::ptrdiff_t>(relOffset));
        N2IO_IGNORE_NULL_DEREFERENCE_POP
        N2IO_IGNORE_USELESS_CAST_POP
    }

    const T* data() const {
        return const_cast<Array*>(this)->data();
    }

    // Mirrors Pointer<T>::shiftBy.
    void shiftBy(RelOffType delta) {
        assert(((delta >= 0 && relOffset <= std::numeric_limits<RelOffType>::max() - delta) ||
                (delta < 0 && relOffset >= std::numeric_limits<RelOffType>::min() - delta)) &&
               "Array::shiftBy overflows RelOffType");
        using U = typename std::make_unsigned<RelOffType>::type;
        const U sum = static_cast<U>(relOffset) + static_cast<U>(delta);
        N2IO_IGNORE_STRINGOP_OVERFLOW_PUSH
        std::memcpy(&relOffset, &sum, sizeof(relOffset));
        N2IO_IGNORE_STRINGOP_OVERFLOW_POP
    }

    T& operator[](LengthType i) {
        assert(i < length());
        N2IO_IGNORE_USELESS_CAST_PUSH
        return data()[static_cast<std::size_t>(i)];
        N2IO_IGNORE_USELESS_CAST_POP
    }

    const T& operator[](LengthType i) const {
        assert(i < length());
        N2IO_IGNORE_USELESS_CAST_PUSH
        return data()[static_cast<std::size_t>(i)];
        N2IO_IGNORE_USELESS_CAST_POP
    }

    T* begin() {
        return data();
    }

    T* end() {
        return data() + length();
    }

    const T* cbegin() const {
        return data();
    }

    const T* cend() const {
        return data() + length();
    }

    const T* begin() const {
        return cbegin();
    }

    const T* end() const {
        return cend();
    }
};

// Length-prefixed, NOT NUL-terminated: passing `data()` to strlen/printf
// reads past the boundary, and appending a NUL would corrupt the
// byte-adjacent layout that follows.
using String = Array<char>;

// Wire primitive for stable-id tables. `OTV` is the bound ObjectType value,
// so the engine recovers the ObjectType from the owning struct itself.
//   ids[slot]     - the PersistentId occupying the slot.
//   ordinalToSlot - paged reverse index (kSlotMapPage* geometry):
//                   [ord >> pageBits][ord & pageMask] is the slot, or
//                   unmapped when at or past the page's stored length.
// Maintained in lock step by the assign cascade; compact canonicalizes page
// tails. Not a described composite (like Array / Pointer): the mutation
// visitors carry an explicit SlotMap overload. Read / maintained through
// Buffer<PersistentId>.
template<std::uint16_t OTV>
struct SlotMap {
    Array<PersistentId> ids;
    Array<Array<LengthType>> ordinalToSlot;

    static constexpr ObjectType objectType() {
        return ObjectType{OTV};
    }
};

// OTV has no layout effect, so one instantiation checks every specialization.
static_assert(offsetof(SlotMap<std::uint16_t{0u}>, ids) < offsetof(SlotMap<std::uint16_t{0u}>, ordinalToSlot),
              "ids must be declared before ordinalToSlot");

}  // namespace n2io
