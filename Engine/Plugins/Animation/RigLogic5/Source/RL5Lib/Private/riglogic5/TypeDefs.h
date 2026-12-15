// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"
#include "riglogic5/utils/Macros.h"

#include <n2io/Macros.h>
#include <pma/PolyAllocator.h>
#include <pma/ScopedPtr.h>
#include <pma/TypeDefs.h>
#include <pma/resources/AlignedMemoryResource.h>
#include <pma/resources/DefaultMemoryResource.h>
#include <pma/utils/ManagedInstance.h>
#include <tdm/TDM.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace rl5 {

using namespace pma;

static constexpr std::size_t cacheLineAlignment = 64ul;

template<typename T>
using AlignedAllocator = PolyAllocator<T, cacheLineAlignment, AlignedMemoryResource>;

// A null resource resolves to the aligned resource, not pma's malloc-backed default, which ignores the alignment
// asked of it.
template<typename T>
using AlignedDefaultAllocator = PolyAllocator<T, alignof(T), AlignedMemoryResource>;

template<typename T>
using AlignedVector = Vector<T, AlignedAllocator<T>>;

template<typename T>
using AlignedMatrix = Vector<AlignedVector<T>>;

// `TAllocator`, but for the value-initialisation of an element a container adds without a value, which it leaves
// undone: the element holds what its allocation held until its owner writes it.
template<typename T, class TAllocator = AlignedAllocator<T>>
class DefaultInitAllocator : public TAllocator {
public:
    template<typename U>
    struct rebind {
        using other = DefaultInitAllocator<U, typename TAllocator::template rebind<U>::other>;
    };

    DefaultInitAllocator() = default;

    DefaultInitAllocator(MemoryResource* memRes) :
        TAllocator{memRes} {
    }

    template<typename U, class UAllocator>
    DefaultInitAllocator(const DefaultInitAllocator<U, UAllocator>& rhs) :
        TAllocator{rhs} {
    }

    DefaultInitAllocator select_on_container_copy_construction() const {
        return *this;
    }

    using TAllocator::construct;

    template<typename U>
    void construct(U* ptr) {
        ::new (static_cast<void*>(ptr)) U;
    }
};

template<typename T, class TAllocator = AlignedAllocator<T>>
using DefaultInitVector = Vector<T, DefaultInitAllocator<T, TAllocator>>;

// The order the rig sorts and searches ids in: by their high word, then their low.
inline bool precedes(PersistentId a, PersistentId b) {
    return (a.hi < b.hi) || ((a.hi == b.hi) && (a.lo < b.lo));
}

// A row index meaning "no row": a rotation component without one, read as its neutral value.
constexpr std::uint16_t kNoRow = 0xFFFFu;

// The widths a module's compile holds its counts in: `IndexType` a position in one of its unit's tables, `OffsetType`
// a position in its values, `SizeType` a length. A module specializes it beside its unit; no record of its unit keeps a
// count its width truncated. Declared here, under every module, so that each can specialize it without another's
// headers.
template<class TModule>
struct ModuleTypes;

// `numElements` elements of T rounded up to whole cache lines; T's size divides the line.
template<typename T>
constexpr std::size_t paddedToCacheLines(std::size_t numElements) {
    static_assert((cacheLineAlignment % sizeof(T)) == 0ul, "T's size must divide the cache line");
    return ((numElements + cacheLineAlignment / sizeof(T) - 1ul) / (cacheLineAlignment / sizeof(T))) *
           (cacheLineAlignment / sizeof(T));
}

// Whether `times` times `length` elements of T can be allocated: size_t holds the length and its bytes.
template<typename T>
constexpr bool allocatable(std::uint64_t length, std::uint64_t times = 1u) {
    return (times == 0u) || (length <= (std::numeric_limits<std::size_t>::max() / sizeof(T)) / times);
}

// size_t is 64 bits on one platform and 32 on another: the cast is needed on one and useless on the other.
N2IO_IGNORE_USELESS_CAST_PUSH

// `times` times `length` elements of T as a buffer's length. The lengths of an instance's and a state's buffers
// are formed in 64 bits and sized through here: one no allocation can hold ends the process, a failed allocation
// being no handled condition.
template<typename T>
std::size_t lengthOf(std::uint64_t length, std::uint64_t times = 1u) {
    if (!allocatable<T>(length, times)) {
        std::terminate();
    }
    return static_cast<std::size_t>(length * times);
}

N2IO_IGNORE_USELESS_CAST_POP

// The same for a buffer whose elements a TAddress addresses: the process ends as well where the last element's
// offset is past what a TAddress holds.
template<typename T, typename TAddress>
std::size_t lengthOf(std::uint64_t length, std::uint64_t times = 1u) {
    const std::size_t elements = lengthOf<T>(length, times);
    if ((elements != 0ul) && ((std::uint64_t{elements} - 1u) > std::numeric_limits<TAddress>::max())) {
        std::terminate();
    }
    return elements;
}

// Leaves `array` its entries, at most `length`, and room for `length` and no more: called after a fill with its
// length, or before one with the count to come. Storage already of `length` is kept; other storage is given back
// and `length` taken, the entries copied over. Not shrink_to_fit, a request libstdc++ ignores where exceptions are
// off.
template<typename T>
void fitToLength(Vector<T>* array, std::size_t length) {
    assert(array->size() <= length);
    if (array->capacity() != length) {
        Vector<T> fitted{array->get_allocator()};
        fitted.reserve(length);
        fitted.insert(fitted.end(), array->begin(), array->end());
        fitted.swap(*array);
    }
}

// Who fills an array of a block at its allocation: the allocation, with zeros, or the array's builder, which writes
// every byte of it on every path that keeps the block, a byte its element's alignment asks for being a written member.
enum class BlockFill {
    Zeroed,
    Written
};

// Where a BlockLayout placed one array: its first byte's offset in the block, its length and its element's size.
struct PlacedArray {
    std::size_t offset;
    std::size_t length;
    std::size_t elementSize;
};

// The arrays of a block of `blockLength_` bytes: a header of `header` bytes, then each array at its element's
// alignment, viewing the block's bytes as they are; over a null `base` it only sizes them. An array past the block's
// end is placed as none, and so is every array after it. Each array placed is recorded, in placement order, while
// `placements_` has room: a compiled unit's arrays are the block's in that order.
class BlockLayout {
public:
    BlockLayout(char* base_,
                std::size_t header,
                std::size_t blockLength_ = std::numeric_limits<std::size_t>::max(),
                ArrayView<PlacedArray> placements_ = ArrayView<PlacedArray>{}) :
        BlockLayout{base_, header, blockLength_, placements_, false, BlockFill::Zeroed} {
    }

    // The next array of the block, of `length` elements, filled as `fill` states.
    template<typename U>
    ArrayView<U> place(std::size_t length, BlockFill fill = BlockFill::Zeroed) {
        static_assert(std::is_trivially_copyable<U>::value, "a block's arrays are its bytes as they are");
        const std::size_t offset = ((end + alignof(U) - 1ul) / alignof(U)) * alignof(U);
        if (overran || (offset < end) || (offset > blockLength) || (length > (blockLength - offset) / sizeof(U))) {
            overran = true;
            return ArrayView<U>{};
        }
        end = offset + (length * sizeof(U));
        if (numPlaced < placements.size()) {
            placements[numPlaced] = PlacedArray{offset, length, sizeof(U)};
        }
        ++numPlaced;
        if (base == nullptr) {
            return ArrayView<U>{};
        }
        if (zeroing && ((fill == BlockFill::Written) || (arraysFill == BlockFill::Written))) {
            zeroUpTo(offset);
            zeroedFrom = end;
        }
        return ArrayView<U>{reinterpret_cast<U*>(base + offset), length};
    }

    // The header and the arrays placed, while they fit.
    std::size_t bytes() const {
        return end;
    }

    // Whether every array placed ends within the block.
    bool fits() const {
        return !overran;
    }

    // The arrays placed within the block, recorded or not.
    std::size_t placed() const {
        return numPlaced;
    }

private:
    friend class UnitBlock;

    // Over a block its allocation hands out as they come, `zeroing_`: each run of bytes from the block's start or a
    // Written array's end to the next Written array, header, gaps and Zeroed arrays alike, is zeroed in one call as that
    // array is placed; zeroUpTo(blockLength) zeroes the last run. `arraysFill_` Written fills every array as Written.
    BlockLayout(char* base_,
                std::size_t header,
                std::size_t blockLength_,
                ArrayView<PlacedArray> placements_,
                bool zeroing_,
                BlockFill arraysFill_) :
        base{base_},
        end{header},
        blockLength{blockLength_},
        zeroedFrom{0ul},
        overran{header > blockLength_},
        zeroing{zeroing_},
        arraysFill{arraysFill_},
        placements{placements_},
        numPlaced{} {
    }

    void zeroUpTo(std::size_t offset) {
        if (offset != zeroedFrom) {
            std::memset(base + zeroedFrom, 0, offset - zeroedFrom);
        }
    }

    char* base;
    std::size_t end;
    std::size_t blockLength;
    std::size_t zeroedFrom;
    bool overran;
    bool zeroing;
    BlockFill arraysFill;
    ArrayView<PlacedArray> placements;
    std::size_t numPlaced;
};

// `length` as a Lengths field of a block, written to `field`; false, nothing written, past what the field holds. A length
// a compile forms by counting or summing is formed in 64 bits and passed through here before anything is allocated.
template<typename TField>
bool asLength(std::uint64_t length, TField* field) {
    if (length > std::numeric_limits<TField>::max()) {
        return false;
    }
    *field = static_cast<TField>(length);
    return true;
}

// ONE block a compute unit holds. Laid out at its allocation, every byte no Written array covers is zeroed there, the
// header, the bytes between arrays and the tail included: two compiles lay one unit's block byte for byte alike. It
// starts on a cache line, so an array laid at a multiple of one from its first byte loads aligned. Its length is the
// allocation's, which the resource is handed back. Its holder releases it on the resource it allocated it of.
class UnitBlock {
public:
    UnitBlock() :
        base{nullptr},
        length{0ul} {
    }

    ~UnitBlock() {
        assert(base == nullptr);
    }

    UnitBlock(UnitBlock&& rhs) noexcept :
        base{rhs.base},
        length{rhs.length} {
        rhs.base = nullptr;
        rhs.length = 0ul;
    }

    UnitBlock(const UnitBlock&) = delete;
    UnitBlock& operator=(const UnitBlock&) = delete;
    UnitBlock& operator=(UnitBlock&&) = delete;

    // `bytes` bytes of `memRes` as it hands them out, each the caller's to write; nothing is held.
    char* allocate(MemoryResource* memRes, std::size_t bytes) {
        assert(base == nullptr);
        base = static_cast<char*>(memRes->allocate(bytes, kAlignment));
        length = bytes;
        return base;
    }

    // A block of `header` bytes and the arrays of `lengths` T lays out behind them, as `laid` views them, zeroed but for
    // the arrays T states Written, and every array where `arrays` is Written: its caller then writes each one T places
    // on every path that keeps the block. Nothing is held. Lengths T lays out as no block, past what a size_t or T's own
    // counts hold, are refused as ModuleRefused: nothing is allocated and `laid` is left as it is.
    template<typename T>
    Result allocate(MemoryResource* memRes,
                    std::size_t header,
                    const typename T::Lengths& lengths,
                    T* laid,
                    BlockFill arrays = BlockFill::Zeroed) {
        BlockLayout sizing{nullptr, header};
        T::layOut(lengths, &sizing);
        if (!sizing.fits()) {
            return Status::ModuleRefused;
        }
        char* bytes = allocate(memRes, sizing.bytes());
        BlockLayout layout{bytes, header, length, ArrayView<PlacedArray>{}, true, arrays};
        *laid = T::layOut(lengths, &layout);
        layout.zeroUpTo(length);
        return Status::Ok;
    }

    void release(MemoryResource* memRes) {
        if (base != nullptr) {
            memRes->deallocate(base, length, kAlignment);
            base = nullptr;
            length = 0ul;
        }
    }

    // Null where nothing is held.
    char* data() const {
        return base;
    }

    std::size_t size() const {
        return length;
    }

private:
    static constexpr std::size_t kAlignment = cacheLineAlignment;

    char* base;
    std::size_t length;
};

// What a compute unit keeps for its module's other compiles: a UnitBlock whose header is a T viewing the arrays behind
// it, which T lays out (`static T layOut(const Lengths&, BlockLayout*)`); T and its elements are trivially
// destructible. Its header holds the block's addresses: a kept block is formed once and never moved. The unit's module
// releases it on the resource it destroys the unit on.
template<typename T>
class Captured {
public:
    Captured() = default;

    Captured(Captured&& rhs) noexcept :
        block{std::move(rhs.block)} {
    }

    Captured(const Captured&) = delete;
    Captured& operator=(const Captured&) = delete;
    Captured& operator=(Captured&&) = delete;

    // The kept data, a T over the arrays of `lengths`, made of `memRes`; called while nothing is captured. Null, nothing
    // captured, for lengths the block refuses.
    T* capture(MemoryResource* memRes, const typename T::Lengths& lengths) {
        T laid{};
        if (!block.allocate<T>(memRes, sizeof(T), lengths, &laid)) {
            return nullptr;
        }
        return new (block.data()) T{laid};
    }

    void release(MemoryResource* memRes) {
        block.release(memRes);
    }

    // Null where nothing was captured.
    const T* get() const {
        return reinterpret_cast<const T*>(block.data());
    }

private:
    UnitBlock block;
};

// A compute unit's tables as ONE UnitBlock: T's Lengths, then the arrays T lays out (`static T layOut(const Lengths&,
// BlockLayout*)`), which this T views; T's members hold nothing the block does not state. T lays its arrays in falling
// alignment behind Lengths of a multiple of the first's: no byte is padding, so a length the header overstates passes
// the block's end, unless the array it sizes stays empty (a factor of a product whose other is zero). Unlike
// Captured<T>, the block holds no address: a block moved or copied is viewed again from its own bytes. Its holder releases it on
// the resource it allocated it of.
template<typename T>
class UnitTables : public T {
public:
    using Lengths = typename T::Lengths;

    static_assert(std::is_trivially_copyable<Lengths>::value, "a block's Lengths are its bytes as they are");

    UnitTables() :
        T{},
        block{} {
    }

    UnitTables(const UnitTables&) = delete;
    UnitTables& operator=(const UnitTables&) = delete;

    // A block of `lengths` made of `memRes`, viewed; called while no block is held. Refused as the block refuses, with
    // no block held and nothing viewed.
    Result allocate(MemoryResource* memRes, const Lengths& lengths, BlockFill arrays = BlockFill::Zeroed) {
        const Result allocated = block.allocate<T>(memRes, sizeof(Lengths), lengths, &views(), arrays);
        if (allocated) {
            std::memcpy(block.data(), &lengths, sizeof(Lengths));
        }
        return allocated;
    }

    // The views of the block as its Lengths state them; empty where no block is held, and where the block ends before
    // its Lengths or an array they state, which is refused as ModuleRefused and leaves the block as it is.
    Result view() {
        views() = T{};
        if (block.data() == nullptr) {
            return Status::Ok;
        }
        if (block.size() < sizeof(Lengths)) {
            return Status::ModuleRefused;
        }
        Lengths lengths{};
        std::memcpy(&lengths, block.data(), sizeof(Lengths));
        // Sized whole before any view is formed: a refused block is viewed by none.
        BlockLayout sizing{nullptr, sizeof(Lengths), block.size()};
        T::layOut(lengths, &sizing);
        if (!sizing.fits()) {
            return Status::ModuleRefused;
        }
        BlockLayout layout{block.data(), sizeof(Lengths), block.size()};
        views() = T::layOut(lengths, &layout);
        return Status::Ok;
    }

    void release(MemoryResource* memRes) {
        views() = T{};
        block.release(memRes);
    }

    UnitBlock block;

private:
    T& views() {
        return *this;
    }
};

// Empties `blocks`, each captured on the resource `blocks` allocates on.
template<typename T>
void release(Vector<Captured<T>>* blocks) {
    for (Captured<T>& block : *blocks) {
        block.release(blocks->get_allocator().getMemoryResource());
    }
    blocks->clear();
}

// `lanes` as the lanes of a row walked in vectors of `tile` lanes, `tile` not zero: the row, rounded up to whole
// vectors, ends at least one vector short of the most a Lane counts, the lane a walk forms past the row's last
// vector. A row of more lanes ends the process.
inline Lane walkedLanes(Lane lanes, Lane tile) {
    if (lanes > ((std::numeric_limits<Lane>::max() - tile) / tile) * tile) {
        std::terminate();
    }
    return lanes;
}

}  // namespace rl5
