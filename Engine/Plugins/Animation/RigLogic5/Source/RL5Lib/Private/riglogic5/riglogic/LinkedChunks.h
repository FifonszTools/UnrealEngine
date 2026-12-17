// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Plan.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Status.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace rl5 {

// A chunk awaiting its position in one LOD's plan, `linked` its number in LinkedChunks.
struct Candidate {
    std::uint32_t unitIndex;
    std::uint32_t chunk;
    std::uint32_t linked;
};

// What a link finds of each chunk of `units` once for every LOD it orders, a chunk numbered `chunkBase[unit] + chunk`.
// `spaces` holds a bit per space the chunk declared a port in, none for a chunk that is a candidate at no LOD the link
// orders, and the same bit 16 places up where its write set of the space is a sorted copy: a declared list that does not
// ascend distinct, copied ascending and distinct into `writes`, ending at `writesEnd` of the entry where the entry ahead
// ends its own; any other write set is the declared list itself. `entries` holds one entry per declared bit, from
// `spacesFirst[chunk]` in the order of the spaces, with the writers of what the chunk reads: its reads of the space stand
// in spans, one ahead of each range a read states with `after` and one past the last, none where it reads nothing
// there or no chunk writes the space, from `spansFirst`, and per span `writers` lists once each other chunk writing a slot the
// span reads, its own unit's included. What a LOD's plan holds of a span's writers is what its reads of the span follow.
struct LinkedChunks {
    struct Entry {
        std::uint32_t writesEnd;
        std::uint32_t spansFirst;
    };

    static constexpr std::uint32_t kCopiedShift = 16u;
    static constexpr std::uint32_t kDeclaredMask = (1u << kCopiedShift) - 1u;

    const Vector<PublishedUnit>* units;
    // Per unit its first chunk, then the number of chunks.
    Vector<std::uint32_t> chunkBase;
    Vector<std::uint32_t> spaces;
    Vector<std::uint32_t> spacesFirst;
    Vector<Entry> entries;
    Vector<Slot> writes;
    Vector<std::uint32_t> writersFirst;
    Vector<std::uint32_t> writers;
    // Ok, or the refusal of the plan the link found, which leaves the link unfinished.
    Result status;

    LinkedChunks(const Vector<PublishedUnit>* units_, MemoryResource* memRes) :
        units{units_},
        chunkBase{memRes},
        spaces{memRes},
        spacesFirst{memRes},
        entries{memRes},
        writes{memRes},
        writersFirst{memRes},
        writers{memRes},
        status{Status::Ok} {
    }

    // The chunk `chunk` as a Candidate: the unit whose chunks hold it, and its chunk there.
    Candidate candidateOf(std::uint32_t chunk) const {
        const auto unitEnd = std::upper_bound(chunkBase.begin(), chunkBase.end(), chunk);
        const auto u = static_cast<std::uint32_t>(unitEnd - chunkBase.begin()) - 1u;
        return Candidate{u, chunk - chunkBase[u], chunk};
    }

    // `chunk`'s entry of space `s`, which it declared a port in.
    std::size_t entryOf(std::uint32_t chunk, std::size_t s) const {
        const std::uint32_t bit = 1u << s;
        assert((spaces[chunk] & bit) != 0u);
        std::size_t entry = spacesFirst[chunk];
        for (std::uint32_t ahead = spaces[chunk] & (bit - 1u); ahead != 0u; ahead &= ahead - 1u) {
            ++entry;
        }
        return entry;
    }

    // `candidate`'s write set of space `s`, ascending and distinct.
    SlotList writesOf(const Candidate& candidate, std::size_t s) const {
        const std::uint32_t declared = spaces[candidate.linked];
        if ((declared & (1u << s)) == 0u) {
            return {};
        }
        if ((declared & (1u << (s + kCopiedShift))) == 0u) {
            return (*units)[candidate.unitIndex].ports->writes(candidate.chunk, s);
        }
        const std::size_t entry = entryOf(candidate.linked, s);
        const std::uint32_t first = (entry == 0ul) ? 0u : entries[entry - 1ul].writesEnd;
        return SlotList{writes.data() + first, static_cast<std::size_t>(entries[entry].writesEnd - first)};
    }

    // The writers of the span `span` of `chunk`'s reads of space `s`, which it reads and some chunk writes.
    ConstArrayView<std::uint32_t> writersOf(std::uint32_t chunk, std::size_t s, std::size_t span) const {
        const std::size_t first = entries[entryOf(chunk, s)].spansFirst + span;
        // The link and orderSteps count a chunk's spans of `s` off the one stated list its ports hold, under the one
        // `composes` rule: a span past the link's lists is a defect of the library, whatever the input.
        assert(first + 1ul < writersFirst.size());
        return ConstArrayView<std::uint32_t>{writers.data() + writersFirst[first],
                                             static_cast<std::size_t>(writersFirst[first + 1ul] - writersFirst[first])};
    }
};

}  // namespace rl5
