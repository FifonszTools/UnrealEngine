// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

// Working floats, cache-line aligned, left uninitialised: their owner writes every value it reads. Built with
// RL5_POISON_STATE_BUFFERS they start as NaNs instead, the shape that proves it (a read before its write
// surfaces in the outputs).
class ScratchBuffer {
public:
    explicit ScratchBuffer(MemoryResource* memRes) :
        alloc{memRes},
        buffer{nullptr},
        length{} {
    }

    ~ScratchBuffer() {
        release();
    }

    ScratchBuffer(const ScratchBuffer&) = delete;
    ScratchBuffer& operator=(const ScratchBuffer&) = delete;

    // `times` times `length_` floats, replacing any held.
    void allocate(std::uint64_t length_, std::uint64_t times = 1u) {
        release();
        const std::size_t floats = lengthOf<float>(length_, times);
        if (floats != 0ul) {
            buffer = alloc.allocateObject(floats);
            length = floats;
#ifdef RL5_POISON_STATE_BUFFERS
            std::memset(buffer, 0xFF, floats * sizeof(float));
#endif
        }
    }

    float* data() {
        return buffer;
    }

    const float* data() const {
        return buffer;
    }

    std::size_t size() const {
        return length;
    }

private:
    void release() {
        if (buffer != nullptr) {
            alloc.deallocateObject(buffer, length);
            buffer = nullptr;
            length = 0ul;
        }
    }

    AlignedAllocator<float> alloc;
    float* buffer;
    std::size_t length;
};

}  // namespace rl5
