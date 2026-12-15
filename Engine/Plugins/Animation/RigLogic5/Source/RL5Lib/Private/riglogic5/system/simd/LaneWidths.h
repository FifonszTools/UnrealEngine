// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

static constexpr Lane kNoLane = ~Lane{0};

// The lane counts of the lane kernels' tile vector and of the tail vector a tail of lanes shorter than a tile
// runs as, under one CPU configuration; both zero where no kernel tiles.
struct LaneWidths {
    Lane tile;
    Lane tail;

    constexpr LaneWidths() :
        tile{0u},
        tail{0u} {
    }

    constexpr LaneWidths(Lane tile_, Lane tail_) :
        tile{tile_},
        tail{tail_} {
    }

    // An instance of `lanes` holds a vector.
    bool fits(Lane lanes) const {
        return (tile != 0u) && (lanes >= tail);
    }

    // Row length of an instance's slot-major stores and of every lane-indexed row of a state: one tail vector where
    // the lanes are exactly one, the lanes rounded up to whole tile vectors where a vector fits them otherwise, the
    // lanes where none fits. The stores and the rows start on a cache line and lie end to end, and the kernels load
    // and store their vectors aligned, so the stride is a whole multiple of every vector a list names in it: a row of
    // 24 lanes would put every second row's tile vector off its alignment, while a row of one tail vector holds no
    // tile vector and aligns the tail vector in every row.
    Lane stride(Lane lanes) const {
        if (!fits(lanes)) {
            return lanes;
        }
        return (lanes == tail) ? tail : (((lanes + tile - 1u) / tile) * tile);
    }

    // The stride where an instance's and a state's rows are sized.
    Lane sizedStride(Lane lanes) const {
        return stride(fits(lanes) ? walkedLanes(lanes, tile) : lanes);
    }

    // The lanes of the whole vectors a lane-indexed row of a state or a pool buffer is sized by, none where no vector
    // fits the instance.
    Lane vectorLanes(Lane lanes) const {
        return fits(lanes) ? sizedStride(lanes) : 0u;
    }

    // The lanes a lane kernel's panel holds a column at: a pair of whole vectors, or the stride when shorter; none
    // where no vector fits.
    Lane panelLanes(Lane lanes) const {
        return fits(lanes) ? std::min(stride(lanes), 2u * tile) : 0u;
    }
};

inline bool operator==(const LaneWidths& a, const LaneWidths& b) {
    return (a.tile == b.tile) && (a.tail == b.tail);
}

// The participating-lane counts of a tile vector and of a tail vector at which a lane kernel runs the vector as one,
// below which its lanes run one by one; each module's measured constants, zero where no kernel tiles.
struct LaneThresholds {
    Lane tile;
    Lane tail;

    constexpr LaneThresholds() :
        tile{0u},
        tail{0u} {
    }

    constexpr LaneThresholds(Lane tile_, Lane tail_) :
        tile{tile_},
        tail{tail_} {
    }
};

inline bool operator==(const LaneThresholds& a, const LaneThresholds& b) {
    return (a.tile == b.tile) && (a.tail == b.tail);
}

// A lane kernel's widths with the thresholds its vectors are tiled from; all zero where the configuration has no lane
// kernel.
struct LaneTiling {
    LaneWidths widths;
    LaneThresholds thresholds;

    constexpr LaneTiling() :
        widths{},
        thresholds{} {
    }

    constexpr LaneTiling(LaneWidths widths_, LaneThresholds thresholds_) :
        widths{widths_},
        thresholds{thresholds_} {
    }

    bool fits(Lane lanes) const {
        return widths.fits(lanes);
    }

    Lane stride(Lane lanes) const {
        return widths.stride(lanes);
    }

    Lane vectorLanes(Lane lanes) const {
        return widths.vectorLanes(lanes);
    }

    Lane panelLanes(Lane lanes) const {
        return widths.panelLanes(lanes);
    }
};

inline bool operator==(const LaneTiling& a, const LaneTiling& b) {
    return (a.widths == b.widths) && (a.thresholds == b.thresholds);
}

// The tiling of a unit no lane kernel tiles the values of: every lane at a chunk's LOD is listed.
constexpr LaneTiling kListEveryLane{};

inline bool operator!=(const LaneTiling& a, const LaneTiling& b) {
    return !(a == b);
}

// A lane's part in one step, over the lanes of the vectors partitionLanes examines. Participating: the step computes
// the lane. Idle: no plan touches the lane now, an inactive lane or a padding lane of the stride, so a store may write
// a slot of it back with the value it loaded. Foreign: another LOD's plan owns the lane now and may be writing it on
// another thread when an integrator runs two LOD plans at once; in a row another step reaches the step neither loads
// it for a store nor stores it. A row of the step's own, one no other step reaches (an ML chunk's part of the work
// buffer), takes any value in an idle or a foreign lane, so it is stored whole. The kernels' loads of their inputs
// still cover every lane of a vector: a lane's inputs are set before the steps that read them run.
enum class LaneState : std::uint8_t {
    Participating,
    Idle,
    Foreign
};

// How a tiled vector stores a row another step reaches. Whole: every lane participates. Blended: idle lanes among
// them and no foreign one; a row is loaded, the participating lanes selected over it and the vector stored, which
// measured 2-7 percent faster than AVX's vmaskmovps with one lane of a tiled vector out (riglogic5-3em, the Joints step
// of two face rigs, Zen 4). Masked: a foreign lane among them; the participating lanes alone are stored through the
// masked store, so a write that landed in the foreign lane between a load and the store is never undone.
enum class StoreForm : std::uint8_t {
    Whole,
    Blended,
    Masked
};

// `numLanes` consecutive lanes from `offset`: a span of adjacent tiled whole vectors, the narrow vector, or one listed
// lane as the range {lane, 1}, so a kernel over lane ranges serves both paths.
struct LaneRange {
    Lane offset;
    Lane numLanes;
};

// The view a kernel over whole vectors runs over, a LaneLists' partition as one value: the tiled vectors' first lanes,
// ascending, the narrow vector's, the three per-lane arrays and `whole`, whether every tiled vector stores whole, by
// which a kernel with one unmasked instantiation picks it. A kernel over lane ranges takes a LaneRange and the states
// instead.
struct TiledLanes {
    ConstArrayView<Lane> vectorOffsets;
    Lane narrowOffset;
    const LaneState* states;
    const float* mask;
    const StoreForm* forms;
    bool whole;
};

// The five arrays one list's partition writes and the list then reads, never writes.
struct LaneListArrays {
    Lane* vectorOffsets;
    Lane* laneList;
    LaneState* states;
    float* mask;
    StoreForm* forms;
};

// The lanes a unit's steps evaluate as partitionLanes leaves them: the first lanes of the tiled whole vectors
// (`vectorOffsets`, `numVectors` of them, ascending), the first lane of the tiled narrow vector (`narrowOffset`,
// kNoLane without one), the lanes for the lane-by-lane path (`laneList`, `listed` of them), per lane of the
// examined vectors its `states` entry, its `mask` float (all bits set where it participates, the blend's select) and
// in `forms` the store form of the vector holding it (the narrow vector's over the narrow lanes) and `whole` whether
// every tiled vector stores whole. The arrays are read, not owned. A list a partition writes where its tiling fits a
// vector is a KeptLaneLists; one that none writes lists `listed` lanes from the first and tiles no vector.
struct LaneLists {
    explicit LaneLists(const LaneListArrays& arrays) :
        vectorOffsets{arrays.vectorOffsets},
        laneList{arrays.laneList},
        states{arrays.states},
        mask{arrays.mask},
        forms{arrays.forms},
        numVectors{0ul},
        narrowOffset{kNoLane},
        listed{0ul},
        whole{true} {
    }

    constexpr LaneLists(const Lane* laneList_, std::size_t listed_) :
        vectorOffsets{nullptr},
        laneList{laneList_},
        states{nullptr},
        mask{nullptr},
        forms{nullptr},
        numVectors{0ul},
        narrowOffset{kNoLane},
        listed{listed_},
        whole{true} {
    }

    bool tiled() const {
        return (numVectors != 0ul) || (narrowOffset != kNoLane);
    }

    ConstArrayView<Lane> vectors() const {
        return ConstArrayView<Lane>{vectorOffsets, numVectors};
    }

    // The two views of a list that tiles a vector (`tiled()`), which a KeptLaneLists alone does: they stand behind
    // it, so a step hands one to its kernel without a load.
    const TiledLanes& tiledLanes() const;

    // The view over rows of the step's own: every tiled vector stores whole whatever its form.
    const TiledLanes& ownLanes() const;

    const Lane* vectorOffsets;
    const Lane* laneList;
    const LaneState* states;
    const float* mask;
    const StoreForm* forms;
    std::size_t numVectors;
    Lane narrowOffset;
    std::size_t listed;
    bool whole;
};

// A list a partition writes, with its two views, cached at partition: a view built at every evaluate is 25
// instructions and three narrow stores loaded wide.
struct KeptLaneLists : LaneLists {
    explicit KeptLaneLists(const LaneListArrays& arrays) :
        LaneLists{arrays},
        views{} {
        captureTiledLanes();
    }

    // The two views from the list as it stands: whoever writes `numVectors`, `narrowOffset` or `whole` captures
    // them before the list is read again.
    void captureTiledLanes() {
        views[0] = TiledLanes{vectors(), narrowOffset, states, mask, forms, whole};
        views[1] = TiledLanes{vectors(), narrowOffset, states, mask, forms, true};
    }

    TiledLanes views[2];
};

inline const TiledLanes& LaneLists::tiledLanes() const {
    assert(tiled());
    return static_cast<const KeptLaneLists*>(this)->views[0];
}

inline const TiledLanes& LaneLists::ownLanes() const {
    assert(tiled());
    return static_cast<const KeptLaneLists*>(this)->views[1];
}

// The two lists a dispatch over an instance of one lane that no vector fits can have: [0] no lane at the dispatch's
// LOD, [1] the lane. Constants of the library, initialised before any code runs and written by none.
extern const LaneLists kOneLaneLists[2];

// The lane lists of one unit in one instance, one per LOD of the rig a dispatch of the unit names
// (`CompilationMetadata::numLODs`), found by `Chunk::lod`: refilled by that LOD's Prepare chunk alone, or by the
// unit's one chunk of the LOD, so the unit's chunks of two LODs, evaluated in any order or at once, never write one
// list, and its chunks of one LOD read theirs. Per LOD it keeps where the list is and the instance's lane generation
// the list holds the partition of, zero before the first. The lane list has one entry per lane; in an instance the
// tiling fits, the vector list one per tiled vector of the stride and the states, the mask and the forms one per lane
// of the stride, and none of them otherwise. In an instance it fits, each list's entries (the vector list, the lane
// list behind it), states and forms lie end to end from a cache line of their own and its mask, which the kernels load
// by aligned vectors, from the next cache line of its own; in one it does not, a list is its lane list alone, written
// when the instance's lane generation moved and read since, and the lists lie end to end in whole cache lines. All of
// it is one block: the arrays, then per LOD the generation and where the list is, then the lists, with their views
// where the tiling fits a vector (KeptLaneLists) and without where it does not (LaneLists).
// Lists of an instance of one lane that no vector fits (`constant`) hold no block: the list of a LOD is one of
// `kOneLaneLists`, which the instance's LOD of its lane selects, so `kept`, `arrays` and `refill` are not called on
// them.
class ChunkLaneLists {
public:
    ChunkLaneLists(std::size_t lods_, Lane lanes, const LaneTiling& tiling, MemoryResource* memRes);
    ~ChunkLaneLists();

    ChunkLaneLists(const ChunkLaneLists&) = delete;
    ChunkLaneLists& operator=(const ChunkLaneLists&) = delete;

    // The list of `lod` as its last partition left it, of lists that are not constant (`listsAt` reads either).
    const LaneLists& operator[](std::size_t lod) const {
        assert(!constant());
        return *partitions[lod].lists;
    }

    // The instance's lane generation the list of `lod` holds the partition of; constant lists hold none.
    Generation generation(std::size_t lod) const {
        return constant() ? Generation{} : partitions[lod].generation;
    }

    bool constant() const {
        return (partitions == nullptr) && (lods != 0ul);
    }

    // Whether the lists of an instance of `numLanes` lanes under `tiling` are constant.
    static bool constantFor(Lane numLanes, const LaneTiling& tiling) {
        return (numLanes == 1u) && (tiling.vectorLanes(1u) == 0u);
    }

    // The bytes the block holds per LOD behind the arrays of an instance of `numLanes` lanes under `tiling`: its
    // generation and where its list is, padded to the generation's alignment (on 32 bits four bytes past the two),
    // then the list, with its views where the tiling fits a vector.
    static std::size_t bytesPerLOD(Lane numLanes, const LaneTiling& tiling) {
        return sizeof(Partition) + (tiling.fits(numLanes) ? sizeof(KeptLaneLists) : sizeof(LaneLists));
    }

    std::size_t size() const {
        return lods;
    }

    // The list of `lod` a partition fills.
    LaneLists& kept(std::size_t lod);

    // What the partition of `lod`'s list writes: `lanes` and `tiling` are the ones the lists were made for.
    LaneListArrays arrays(std::size_t lod, Lane lanes, const LaneTiling& tiling);

    // The list of `lod` partitioned over `instance`'s lanes as they stand, at its stride, holding their generation.
    void refill(const RigInstance* instance, std::uint32_t lod, const LaneTiling* tiling);

private:
    // The dispatch's partition, which tests `constant` once and reads the partition with no test of its own.
    friend const LaneLists& partitionLanes(const RigInstance* instance,
                                           std::uint32_t lod,
                                           std::uint32_t oneLaneLOD,
                                           const LaneTiling* tiling,
                                           ChunkLaneLists* chunkLists);

    struct Partition {
        Generation generation;
        LaneLists* lists;
    };

    AlignedAllocator<char> alloc;
    char* block;
    std::size_t bytes;
    Partition* partitions;
    std::size_t lods;
};

// The lane ranges of a step in turn: each span of adjacent tiled whole vectors as one range, the narrow vector
// (`nextTiled` ends here), then each listed lane as {lane, 1}. The span, not the vector, is the range because every
// lane-vector form loops over its lanes whatever the count and a call per vector is the cost at 64 lanes: an ML rig's
// 94 weighted-sum terms over 16 four-lane ranges took 462 us on the Cortex-A57 against 106 us as one range. Over
// rows another step reaches (`forms` the lists' store forms) a span ends where the form changes, because a range
// kernel judges the form once per range: a masked vector in a span of whole ones put an ML face rig's whole ML step at 64
// lanes on the lane-by-lane path (one lane at another LOD, 1.4-2.3 times the time). Over rows of the step's own
// (`forms` null) no form ends a span.
class RangeWalk {
public:
    RangeWalk(const LaneLists& lists_, const LaneTiling& tiling_, const StoreForm* forms_) :
        lists{lists_},
        tiling{tiling_},
        forms{forms_},
        vector{0ul},
        listed{0ul},
        narrowDone{false},
        untiled{!lists_.tiled()} {
    }

    bool nextTiled(LaneRange* range) {
        if (vector < lists.numVectors) {
            const Lane first = lists.vectorOffsets[vector];
            Lane end = first + tiling.widths.tile;
            while ((++vector < lists.numVectors) && (lists.vectorOffsets[vector] == end) &&
                   ((forms == nullptr) || (forms[end] == forms[first]))) {
                end += tiling.widths.tile;
            }
            *range = LaneRange{first, end - first};
            return true;
        }
        if (!narrowDone) {
            narrowDone = true;
            if (lists.narrowOffset != kNoLane) {
                *range = LaneRange{lists.narrowOffset, tiling.widths.tail};
                return true;
            }
        }
        return false;
    }

    // The tiled range reaches `range` through a local: with `range` handed on to nextTiled, MSVC keeps the caller's
    // range in memory and hands it to a kernel as an eight-byte load of two four-byte stores, a load that waits for
    // both stores to retire, on every pass over the ranges (2 percent of an ML face rig's one-lane ML step). Lists
    // that tile no lane go to their listed lanes at once: a one-lane instance forms a walk per pass of each operation.
    bool next(LaneRange* range) {
        LaneRange tiled{};
        if (!untiled && nextTiled(&tiled)) {
            *range = tiled;
            return true;
        }
        if (listed < lists.listed) {
            *range = LaneRange{lists.laneList[listed++], 1u};
            return true;
        }
        return false;
    }

private:
    const LaneLists& lists;
    const LaneTiling& tiling;
    const StoreForm* forms;
    std::size_t vector;
    std::size_t listed;
    bool narrowDone;
    const bool untiled;
};

// The store form of a vector from the states of its lanes [first, end).
inline StoreForm storeFormOf(const LaneState* states, Lane first, Lane end) {
    StoreForm form = StoreForm::Whole;
    for (Lane lane = first; lane < end; ++lane) {
        if (states[lane] == LaneState::Foreign) {
            return StoreForm::Masked;
        }
        if (states[lane] == LaneState::Idle) {
            form = StoreForm::Blended;
        }
    }
    return form;
}

// Where a vector of the tiling fits the instance, the tiling's stride is walked in tile vectors, the last holding the
// padding lanes, which never participate; where that stride is one tail vector the walk is that one remainder, which
// examines its own lanes alone and tiles no tile vector. A tile vector with `thresholds.tile` participating lanes is
// tiled where it ends inside the instance's rows of `stride` lanes; the last vector not tiled runs as the narrow
// vector at its base where that holds `thresholds.tail` and ends inside the rows; the participating lanes of every
// other vector not tiled, and those past the narrow vector, are listed. A tiling wider than the rig's vectors (RBF's
// pair of NEON registers over a 4-lane stride) would otherwise load past the row. Where no vector fits, every
// participating lane is listed.
//
// An instance of 11 lanes under 8-lane vectors (stride 16) at a threshold of 7, lane 5 at another LOD
// (`.` participates, `-` does not, `p` a padding lane):
//
//   lane          0 1 2 3 4 5 6 7 | 8 9 10 11 12 13 14 15
//   participates  . . . . . - . . | . . .  p  p  p  p  p
//   vector 0: 7 of 8 >= 7  -> tiled, vectorOffsets = [0]; states[5] Foreign, the vector's form Masked
//   vector 1: 3 of 8 <  7  -> listed, laneList = [8 9 10]
//
// Under 16-lane vectors with the 8-lane narrow vector the same instance is one vector: 10 of 16 at a threshold
// of 9 tiles whole; with lanes 9 and 10 out as well, 8 of 16 falls short, and the 7 participating lanes among
// 0-7 at a narrow threshold of 7 run as the narrow vector (narrowOffset 0) while lane 8 is listed.
//
// `lists` is the list over `arrays`, a KeptLaneLists where the tiling fits a vector.
template<typename TParticipates, typename TForeign>
void partitionLanes(Lane lanes,
                    Lane stride,
                    const LaneTiling* tiling,
                    TParticipates participates,
                    TForeign foreign,
                    const LaneListArrays& arrays,
                    LaneLists* lists) {
    Lane* vectorOffsets = arrays.vectorOffsets;
    Lane* laneList = arrays.laneList;
    LaneState* states = arrays.states;
    float* mask = arrays.mask;
    StoreForm* forms = arrays.forms;
    std::size_t numVectors = 0ul;
    Lane narrowOffset = kNoLane;
    std::size_t listed = 0ul;
    bool whole = true;
    if (!tiling->fits(lanes)) {
        for (Lane lane = 0u; lane < lanes; ++lane) {
            if (participates(lane)) {
                laneList[listed++] = lane;
            }
        }
    } else {
        float allBits;
        std::memset(&allBits, 0xFF, sizeof(allBits));
        const Lane width = tiling->widths.tile;
        const Lane narrow = tiling->widths.tail;
        const Lane walked = tiling->stride(lanes);
        for (Lane base = 0u; base < walked; base += width) {
            const Lane end = std::min(base + width, walked);
            const std::size_t mark = listed;
            std::size_t inNarrow = 0ul;
            for (Lane lane = base; lane < end; ++lane) {
                const bool held = (lane < lanes);
                const bool in = held && participates(lane);
                states[lane] = in ? LaneState::Participating : ((held && foreign(lane)) ? LaneState::Foreign : LaneState::Idle);
                mask[lane] = in ? allBits : 0.0f;
                if (in) {
                    laneList[listed++] = lane;
                    inNarrow += (lane < (base + narrow)) ? 1ul : 0ul;
                }
            }
            const StoreForm form = storeFormOf(states, base, end);
            std::fill_n(forms + base, end - base, form);
            if (((listed - mark) >= tiling->thresholds.tile) && ((base + width) <= stride) && (end == (base + width))) {
                vectorOffsets[numVectors++] = base;
                whole = whole && (form == StoreForm::Whole);
                listed = mark;
                continue;
            }
            if ((narrow == width) || (end != walked) || ((base + narrow) > stride)) {
                continue;
            }
            if (inNarrow >= tiling->thresholds.tail) {
                narrowOffset = base;
                const StoreForm narrowForm = storeFormOf(states, base, base + narrow);
                std::fill_n(forms + base, narrow, narrowForm);
                whole = whole && (narrowForm == StoreForm::Whole);
                std::copy(laneList + mark + inNarrow, laneList + listed, laneList + mark);
                listed -= inNarrow;
            }
        }
    }
    lists->numVectors = numVectors;
    lists->narrowOffset = narrowOffset;
    lists->listed = listed;
    lists->whole = whole;
    if (tiling->fits(lanes)) {
        static_cast<KeptLaneLists*>(lists)->captureTiledLanes();
    }
}

// The constant list at `lod` of an instance whose one lane is at `oneLaneLOD` (`RigInstance::lod(0u)`, `inactive()`
// for an inactive lane): the lane where it is at `lod`, no lane elsewhere, so a dispatch at a LOD the lane is not at
// writes nothing, whoever hands it.
inline const LaneLists& oneLaneListsAt(std::uint32_t lod, std::uint32_t oneLaneLOD) {
    return kOneLaneLists[(oneLaneLOD == lod) ? 1 : 0];
}

// The list of a chunk at `lod` in `instance`'s state, whose lane 0 is at `oneLaneLOD`: refilled where the instance's
// lane generation moved past the one it holds; left as it is otherwise. Null `chunkLists` are constant.
inline const LaneLists& partitionLanes(const RigInstance* instance,
                                       std::uint32_t lod,
                                       std::uint32_t oneLaneLOD,
                                       const LaneTiling* tiling,
                                       ChunkLaneLists* chunkLists) {
    if ((chunkLists == nullptr) || chunkLists->constant()) {
        return oneLaneListsAt(lod, oneLaneLOD);
    }
    const ChunkLaneLists::Partition& partition = chunkLists->partitions[lod];
    if (partition.generation != instance->laneGeneration()) {
        chunkLists->refill(instance, lod, tiling);
    }
    return *partition.lists;
}

// The list of `lod` as its last partition left it, null `chunkLists` constant, at an instance whose lane 0 is at
// `oneLaneLOD`: the one read of a list behind the partition.
inline const LaneLists& listsAt(const ChunkLaneLists* chunkLists, std::uint32_t lod, std::uint32_t oneLaneLOD) {
    return ((chunkLists == nullptr) || chunkLists->constant()) ? oneLaneListsAt(lod, oneLaneLOD) : (*chunkLists)[lod];
}

}  // namespace rl5
