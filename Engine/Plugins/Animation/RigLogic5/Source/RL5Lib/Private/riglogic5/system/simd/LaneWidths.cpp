// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/system/simd/LaneWidths.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

namespace rl5 {

namespace {

constexpr Lane kOneLane[1] = {0u};

// Where a ChunkLaneLists' arrays lie, in bytes from a LOD's first byte, and the bytes of one LOD and of all.
struct LaneArrayLengths {
    std::size_t vectors;
    std::size_t vectorEntries;
    std::size_t statesAt;
    std::size_t formsAt;
    std::size_t maskAt;
    std::size_t eachBytes;
    std::size_t allBytes;
};

// Formed in 64 bits: on 32 bits each part may fit a size_t and their sum not.
LaneArrayLengths laneArrayLengthsOf(std::size_t lods, Lane lanes, const LaneTiling& tiling) {
    LaneArrayLengths lengths{};
    lengths.vectors = tiling.vectorLanes(lanes);
    if (lengths.vectors == 0ul) {
        lengths.eachBytes = lengthOf<char>(lanes, sizeof(Lane));
        lengths.allBytes = lengthOf<Lane>(paddedToCacheLines<Lane>(lengthOf<Lane>(lods, lanes))) * sizeof(Lane);
        return lengths;
    }
    lengths.vectorEntries = lengths.vectors / tiling.widths.tile;
    lengths.statesAt = lengthOf<char>(std::uint64_t{lengths.vectorEntries} + lanes, sizeof(Lane));
    lengths.formsAt = lengthOf<char>(std::uint64_t{lengths.statesAt} + std::uint64_t{lengths.vectors} * sizeof(LaneState));
    lengths.maskAt = paddedToCacheLines<char>(
        lengthOf<char>(std::uint64_t{lengths.formsAt} + std::uint64_t{lengths.vectors} * sizeof(StoreForm)));
    lengths.eachBytes =
        lengthOf<char>(std::uint64_t{lengths.maskAt} + std::uint64_t{paddedToCacheLines<float>(lengths.vectors)} * sizeof(float));
    lengths.allBytes = lengthOf<char>(lods, lengths.eachBytes);
    return lengths;
}

// The T at `offset` bytes of `block`: every part of the block starts on a multiple of T's alignment.
template<typename T>
T* partAt(char* block, std::size_t offset) {
    return static_cast<T*>(static_cast<void*>(block + offset));
}

// What the partition of `lod`'s list writes. Where no vector fits, the states, mask and forms of every LOD, none of
// which a partition writes or a kernel reads, are the place behind the arrays.
LaneListArrays laneArraysOf(char* block, const LaneArrayLengths& lengths, std::size_t lod) {
    char* each = block + lod * lengths.eachBytes;
    Lane* entries = partAt<Lane>(each, 0ul);
    if (lengths.vectors == 0ul) {
        char* behind = block + lengths.allBytes;
        return LaneListArrays{entries,
                              entries,
                              partAt<LaneState>(behind, 0ul),
                              partAt<float>(behind, 0ul),
                              partAt<StoreForm>(behind, 0ul)};
    }
    return LaneListArrays{entries,
                          entries + lengths.vectorEntries,
                          partAt<LaneState>(each, lengths.statesAt),
                          partAt<float>(each, lengths.maskAt),
                          partAt<StoreForm>(each, lengths.formsAt)};
}

}  // namespace

// Const, not constexpr: VS2015 refuses a constexpr definition of an extern const declaration (C2370). Each element is
// a constant expression, so the array is constant-initialised all the same.
const LaneLists kOneLaneLists[2] = {LaneLists{kOneLane, 0ul}, LaneLists{kOneLane, 1ul}};

static_assert((LaneLists{kOneLane, 0ul}.listed == 0ul) && (LaneLists{kOneLane, 1ul}.listed == 1ul) &&
                  (LaneLists{kOneLane, 1ul}.narrowOffset == kNoLane),
              "The lists of one lane are constants: no initialiser of theirs runs.");

ChunkLaneLists::ChunkLaneLists(std::size_t lods_, Lane lanes, const LaneTiling& tiling, MemoryResource* memRes) :
    alloc{memRes},
    block{nullptr},
    bytes{},
    partitions{nullptr},
    lods{lods_} {
    const LaneArrayLengths lengths = laneArrayLengthsOf(lods, lanes, tiling);
    if (constantFor(lanes, tiling)) {
        return;
    }
    bytes = lengthOf<char>(std::uint64_t{lengths.allBytes} + std::uint64_t{lods} * bytesPerLOD(lanes, tiling));
    if (bytes == 0ul) {
        return;
    }
    block = alloc.allocateObject(bytes);
    std::memset(block, 0, lengths.allBytes);
    partitions = partAt<Partition>(block, lengths.allBytes);
    const std::size_t listsAt = lengths.allBytes + lods * sizeof(Partition);
    for (std::size_t lod = 0ul; lod < lods; ++lod) {
        const LaneListArrays arrays = laneArraysOf(block, lengths, lod);
        LaneLists* lists = (lengths.vectors != 0ul) ? new (partAt<KeptLaneLists>(block, listsAt) + lod) KeptLaneLists{arrays}
                                                    : new (partAt<LaneLists>(block, listsAt) + lod) LaneLists{arrays};
        new (partitions + lod) Partition{Generation{}, lists};
    }
}

ChunkLaneLists::~ChunkLaneLists() {
    if (block != nullptr) {
        alloc.deallocateObject(block, bytes);
    }
}

LaneLists& ChunkLaneLists::kept(std::size_t lod) {
    assert(!constant());
    return *partitions[lod].lists;
}

LaneListArrays ChunkLaneLists::arrays(std::size_t lod, Lane lanes, const LaneTiling& tiling) {
    assert(!constant());
    return laneArraysOf(block, laneArrayLengthsOf(lods, lanes, tiling), lod);
}

void ChunkLaneLists::refill(const RigInstance* instance, std::uint32_t lod, const LaneTiling* tiling) {
    assert(!constant());
    const Lane lanes = instance->lanes();
    partitionLanes(
        lanes,
        instance->laneStride(),
        tiling,
        [instance, lod](Lane lane) { return instance->lod(lane) == lod; },
        [instance, lod](Lane lane) {
            const std::uint32_t at = instance->lod(lane);
            return (at != lod) && (at != RigInstance::inactive());
        },
        arrays(lod, lanes, *tiling),
        &kept(lod));
    partitions[lod].generation = instance->laneGeneration();
}

}  // namespace rl5
