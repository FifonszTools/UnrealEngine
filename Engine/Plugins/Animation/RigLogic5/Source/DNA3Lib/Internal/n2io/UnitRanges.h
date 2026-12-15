// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Macros.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

// The unit ids first..last, both ends inclusive.
struct UnitIdRange {
    UnitId first;
    UnitId last;
};

namespace impl {

inline bool holdsKey(const UnitKeyRange& range, const UnitKey& key) {
    return !(key < range.first) && !(range.last < key);
}

// The ids of a range of one axis: a UnitIdRange, or a UnitKeyRange whose
// two ends share one (type, version). `withIds` keeps the (type, version).
inline UnitIdRange idsOf(const UnitIdRange& range) {
    return range;
}

inline UnitIdRange idsOf(const UnitKeyRange& range) {
    assert(range.first.type == range.last.type && range.first.version == range.last.version &&
           "idsOf: a range of keys across (type, version)");
    return UnitIdRange{range.first.id, range.last.id};
}

inline UnitIdRange withIds(const UnitIdRange& /*range*/, UnitIdRange ids) {
    return ids;
}

inline UnitKeyRange withIds(const UnitKeyRange& range, UnitIdRange ids) {
    return UnitKeyRange{UnitKey{range.first.type, range.first.version, ids.first},
                        UnitKey{range.first.type, range.first.version, ids.last}};
}

// A visitor of ranges that reads none.
struct UnitIdRangeVisit {
    void operator()(UnitId /*first*/, UnitId /*last*/) {
    }
};

// The position in [low, high) of the first of `ranges` - ascending and
// disjoint there - ending at or past `id`; `high` when none does.
template<class TRanges>
std::size_t rangeEndingAtOrPast(const TRanges& ranges, std::size_t low, std::size_t high, UnitId id) {
    while (low < high) {
        const std::size_t middle = midpoint(low, high);
        if (idsOf(ranges[middle]).last < id) {
            low = middle + 1u;
        } else {
            high = middle;
        }
    }
    return low;
}

// Joins `range` into the ranges at [low, high) of `ranges` - ascending,
// disjoint and never touching, which they stay - and calls `visit(a, b)`
// once per range of its ids they did not hold. Returns the position
// `high` moved to.
template<class TRanges, class TRange, class F>
std::size_t keepRange(TRanges* ranges, std::size_t low, std::size_t high, const TRange& range, F& visit) {
    using Difference = typename TRanges::difference_type;
    UnitIdRange ids = idsOf(range);
    assert(ids.first <= ids.last && "keepRange: a range whose ends are reversed");
    const UnitId last = ids.last;
    // A range ending at first - 1 touches this one.
    const std::size_t from = rangeEndingAtOrPast(*ranges, low, high, ids.first == 0u ? ids.first : ids.first - 1u);
    // The lowest id of `range` not known to be held; every id from it on
    // is, once `held`.
    UnitId next = ids.first;
    bool held = false;
    std::size_t to = from;
    for (; to != high; ++to) {
        const UnitIdRange other = idsOf((*ranges)[to]);
        if (other.first > last && other.first - last > 1u) {
            break;
        }
        if (!held && other.first > next) {
            visit(next, other.first - 1u);
        }
        if (other.last >= last) {
            held = true;
        } else {
            next = other.last + 1u;
        }
        ids.first = other.first < ids.first ? other.first : ids.first;
        ids.last = other.last > ids.last ? other.last : ids.last;
    }
    if (!held) {
        visit(next, last);
    }
    if (to == from) {
        ranges->insert(ranges->begin() + static_cast<Difference>(from), withIds(range, ids));
        return high + 1u;
    }
    (*ranges)[from] = withIds(range, ids);
    ranges->erase(ranges->begin() + static_cast<Difference>(from + 1u), ranges->begin() + static_cast<Difference>(to));
    return high - (to - from - 1u);
}

}  // namespace impl

}  // namespace n2io
