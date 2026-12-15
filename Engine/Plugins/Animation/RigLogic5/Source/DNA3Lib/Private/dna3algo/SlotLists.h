// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Common.h"

#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>

#include <algorithm>
#include <cstddef>

namespace dna3algo {
namespace impl {

N2IO_IGNORE_USELESS_CAST_PUSH

// A list of slots of one table per slot of another, each list ascending
// and each value in it once, however often it was added.
class SlotLists {
public:
    explicit SlotLists(const pma::PolyAllocator<char>& alloc) :
        pairs_{impl::makeVec<Pair>(alloc)},
        starts_{impl::makeVec<std::size_t>(alloc)},
        values_{impl::makeVec<n2io::LengthType>(alloc)} {
    }

    void add(n2io::LengthType slot, n2io::LengthType value) {
        pairs_.push_back(Pair{slot, value});
    }

    // Lays the added entries out by slot, over `numSlots` slots.
    void settle(n2io::LengthType numSlots) {
        starts_.assign(static_cast<std::size_t>(numSlots) + 1u, 0u);
        for (const Pair& pair : pairs_) {
            ++starts_[static_cast<std::size_t>(pair.slot) + 1u];
        }
        for (std::size_t s = 1; s < starts_.size(); ++s) {
            starts_[s] += starts_[s - 1u];
        }
        values_.resize(pairs_.size());
        auto next = starts_;
        for (const Pair& pair : pairs_) {
            values_[next[static_cast<std::size_t>(pair.slot)]++] = pair.value;
        }
        std::size_t kept = 0u;
        for (std::size_t s = 0; s + 1u < starts_.size(); ++s) {
            const auto first = values_.begin() + static_cast<std::ptrdiff_t>(starts_[s]);
            const auto last = values_.begin() + static_cast<std::ptrdiff_t>(starts_[s + 1u]);
            std::sort(first, last);
            starts_[s] = kept;
            const auto end = std::copy(first, std::unique(first, last), values_.begin() + static_cast<std::ptrdiff_t>(kept));
            kept = static_cast<std::size_t>(end - values_.begin());
        }
        starts_.back() = kept;
        values_.resize(kept);
    }

    av::ConstArrayView<n2io::LengthType> of(n2io::LengthType slot) const {
        const std::size_t first = starts_[static_cast<std::size_t>(slot)];
        return {values_.data() + first, starts_[static_cast<std::size_t>(slot) + 1u] - first};
    }

private:
    struct Pair {
        n2io::LengthType slot;
        n2io::LengthType value;
    };

    pma::Vector<Pair> pairs_;
    pma::Vector<std::size_t> starts_;
    pma::Vector<n2io::LengthType> values_;
};

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace impl
}  // namespace dna3algo
