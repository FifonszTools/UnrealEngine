// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Macros.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace impl {

// Image-sized bytes: one block of the allocator's, touched by memcpy alone,
// never through allocator_traits construct / destroy - the visit of every
// byte a std::vector over a non-std allocator makes on each assign, resize,
// relocation and destruction. A growth or a relocation memcpys the live
// bytes into a fresh block and grown bytes stay uninitialized. Never copied
// as an object: move-constructed for a holder a container relocates,
// swapped between two holders of one allocator - no holder assigns one.
// reserve allocates exactly, a resize past the capacity takes
// max(newSize, 2 * size) capped at max_size(), which keeps std::vector's PTRDIFF_MAX
// ceiling: the image's addressable() gates reserve and the load extent
// against it, and a resize past max_size() is a caller defect, not an input.
template<class TAllocator>
class ByteStore {
public:
    using Traits = std::allocator_traits<TAllocator>;

    explicit ByteStore(const TAllocator& alloc) :
        allocator{alloc} {
    }

    ByteStore(ByteStore&& other) noexcept :
        allocator{other.allocator} {
        swap(other);
    }

    ~ByteStore() {
        release();
    }

    ByteStore(const ByteStore&) = delete;
    ByteStore& operator=(const ByteStore&) = delete;
    ByteStore& operator=(ByteStore&&) = delete;

    const TAllocator& get_allocator() const {
        return allocator;
    }

    char* data() {
        return ptr;
    }

    const char* data() const {
        return ptr;
    }

    std::size_t size() const {
        return len;
    }

    std::size_t capacity() const {
        return cap;
    }

    bool empty() const {
        return len == 0u;
    }

    std::size_t max_size() const {
        return std::min(static_cast<std::size_t>(Traits::max_size(allocator)),
                        static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()));
    }

    void reserve(std::size_t newCapacity) {
        if (newCapacity > cap) {
            relocate(newCapacity);
        }
    }

    void resize(std::size_t newSize) {
        assert(newSize <= max_size() && "resize past the store's ceiling");
        if (newSize > cap) {
            relocate(std::min(std::max(newSize, 2u * len), max_size()));
        }
        len = newSize;
    }

    // Moves the live bytes into a fresh allocation of exactly `newCapacity`
    // bytes (a smaller one truncates), whatever the current capacity.
    void relocate(std::size_t newCapacity) {
        char* fresh = newCapacity != 0u ? static_cast<char*>(Traits::allocate(allocator, newCapacity)) : nullptr;
        const std::size_t kept = std::min(len, newCapacity);
        // Both pointers are set whenever kept is non-zero; the checks keep
        // gcc's fortified memcpy from reporting the empty store's null.
        if (kept != 0u && fresh != nullptr && ptr != nullptr) {
            std::memcpy(fresh, ptr, kept);
        }
        release();
        ptr = fresh;
        cap = newCapacity;
        len = kept;
    }

    // The blocks change places: no byte is copied. Both stores are of one
    // allocator, since a block returns to the allocator it came from.
    void swap(ByteStore& other) noexcept {
        assert(allocator == other.allocator && "stores of different allocators cannot change blocks");
        std::swap(ptr, other.ptr);
        std::swap(len, other.len);
        std::swap(cap, other.cap);
    }

private:
    void release() {
        if (ptr != nullptr) {
            Traits::deallocate(allocator, ptr, cap);
        }
    }

    TAllocator allocator;
    char* ptr = nullptr;
    std::size_t len = 0u;
    std::size_t cap = 0u;
};

}  // namespace impl
}  // namespace n2io
