// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/linear/InterleavedBlock.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/system/simd/StoredWeights.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace linear {

// Where a row of the group lands: its Transform slot, or on a composing tile, a row at or past `firstStaged` (an Euler
// angle the adapter converts per lane), row `row - firstStaged` of the lane scratch (a storing tile leaves it in its
// slot, its own quad's, for the conversion to overwrite), both for the participating lanes alone;
// `firstStaged` is the group's rows for a group converting no rotation. Formed at the call from the group's record,
// never stored; the rows the tile runs are the view's.
struct LaneRows {
    const Slot* slots;
    std::uint32_t firstStaged;
};

// Participating lanes of one vector from which the tile beats the one-lane kernel run per lane; a
// vector below it is evaluated lane by lane. Measured pinned on the head rigs of the suite per LOD
// (riglogic5-init-baseline, "Joints lane tile"): the crossover falls as the LOD's groups shrink, 7 /
// 6 / 5 of 8 lanes at LOD 0 / 1 / 3 and 9 / 8 / 7 of 16; LOD 2 takes LOD 1's value, LODs past
// 3 take LOD 3's (their groups are smaller still), both unmeasured. The 4-lane NEON vector tiles from 3 of
// 4 at every LOD (Cortex-A57, riglogic5-s7i, the 8-row tile against listing the vector's lanes, two face
// rigs at LOD 0 / 1 / 3): a vector with a lane out reads 0.74-0.94 beside a whole vector and 0.96-1.06
// alone, one with two out 0.96-1.06 beside a whole vector and 1.30-1.46 alone.
inline Lane laneCrowdThreshold(Lane vectorWidth, std::uint32_t lod) {
    static const Lane eight[] = {7u, 6u, 6u, 5u};
    static const Lane sixteen[] = {9u, 8u, 8u, 7u};
    const std::size_t at = (lod < 3u) ? lod : 3u;
    return (vectorWidth >= 16u) ? sixteen[at] : (vectorWidth >= 8u) ? eight[at] : 3u;
}

/*
 * The tile reads a group's columns in one of three forms, by the work the group's rows and tiled vectors
 * amount to; the 4x2 AVX column loop (quad x vector pair x column) is dispatch-bound on Zen 4, so its
 * macro-ops per column decide (riglogic5-lc8b, rdtsc per group on the Joints step of two face rigs at
 * LOD 0 and 3, MSVC):
 *  - the panel: the columns gathered once per vector pair from the Control store into [column][lane]
 *    memory and read by a pointer bump, 25 macro-ops and 3.45 cycles per column iteration at 64 lanes,
 *    the gather (two loads and two stores per column per pair) repaid from kLanePanelRows rows: measured
 *    pinned on the Joints step of three face rigs and an ML rig at 8 and 64 lanes against the slot
 *    form (riglogic5-wx4), a panel for every group is 0.91-0.97 at LOD 0 and 1.00-1.05 at LOD 3, whose
 *    groups are small; thresholds from 8 to 64 rows measure alike within noise, 0.91-0.97 at LOD 0 and
 *    0.96-1.01 at LOD 3; 96 gives 2-3 percent of LOD 0 back;
 *  - the column pointer table: each column's row of the Control store formed once per call (about one
 *    cycle per column) and read by one load per column, 26 macro-ops, for groups below the panel's rows
 *    whose rows times vectors reach kColumnTableRowVectors: two vectors or more of a group of 8-31 rows
 *    (with the table on every group the 8-lane step of two face rigs measured 3-5 percent slower, with
 *    it in place of the panel the 8-lane step 2 percent slower);
 *  - the slot: the column's slot loaded, multiplied by the stride and added per column, 28 macro-ops
 *    and 4.25 cycles per column iteration, for the rest.
 */
constexpr std::uint32_t kLanePanelRows = 32u;
constexpr std::uint32_t kColumnTableRowVectors = 32u;

// Whether the tile reads a group of `tileRows` through the panel: from kLanePanelRows rows, and wherever the group merges pairs.
inline bool panelled(std::uint32_t tileRows, std::uint32_t numMergedPairs) {
    return (tileRows >= kLanePanelRows) || ((tileRows != 0u) && (numMergedPairs != 0u));
}

// How a tile reads a column's lanes: at `panel + col * panelStride` once the vector pair is gathered,
// at `pointers[col]` once the table is formed, else at `controls + indices[col] * stride`; the vector's
// lane offset is added to the latter two, the pair's gather already starts at it. `numMergedPairs` the group's.
struct ColumnReads {
    const float* controls;
    const std::uint16_t* indices;
    const float* const* pointers;
    float* panel;
    std::size_t stride;
    std::size_t panelStride;
    std::uint32_t numMergedPairs;
};

// Where a tile's rows land: `transforms`, or `scratch` for a staged row, under `mask` where the lanes are masked, at
// `laneOffset` within `laneStride` lanes a slot.
struct LaneTarget {
    float* transforms;
    float* scratch;
    const float* mask;
    std::size_t laneStride;
    std::size_t laneOffset;
};

template<bool Table, bool Panel>
static FORCE_INLINE const float* columnLanes(const ColumnReads& reads, std::size_t col, std::size_t laneOffset) {
    if (Panel) {
        return reads.panel + col * reads.panelStride;
    }
    if (Table) {
        return reads.pointers[col] + laneOffset;
    }
    return reads.controls + static_cast<std::size_t>(reads.indices[col]) * reads.stride + laneOffset;
}

// Rows of the tile over a full block: 8 under NEON's 4-lane vector, whose 32 vector registers hold the 16
// accumulators of 8 rows x 2 vectors, so a column is read once per 8 rows (Cortex-A57, riglogic5-s7i, the
// Joints step of two face rigs against the 4-row tile at 8 / 16 / 64 lanes: 0.82-0.85 at LOD 0 and 0.75-0.86 at
// LOD 3 idle, 0.72-0.85 under memory contention); under the x86 vectors 4 over a pair (16 registers), and over
// one vector 4 under the Precise arm and 8 under the Fast arm, whose fused multiply-add chains of 4 cycles on
// two pipes need 8 independent accumulators where the Precise arm's 3-cycle adds need 4 (riglogic5-02r, Zen 4,
// MSVC /arch:AVX2, the 8-lane Joints step of two face rigs at LOD 0 / 1 / 3 against the Precise tile: 0.73-0.75
// with 8 rows, 1.05-1.09 with 4; unfused under /arch:AVX, 8 rows read 0.81-0.87).
template<typename TFVec, bool TwoVectors>
struct LaneTileRows
    : std::integral_constant<std::uint32_t,
                             (IsNEONVec<TFVec>::value || (!TwoVectors && (TFVec::model() == trimd::FPModel::Fast))) ? 8u : 4u> {};

template<typename TVec>
static FORCE_INLINE void blendedStore(float* dest, const TVec& mask, const TVec& value) {
    select(mask, value, TVec::fromAlignedSource(dest)).alignedStore(dest);
}

// `acc += w * in` per floating point model, the tile's and the one-lane kernel's. Under Fast where the TU has FMA
// the fused instruction itself (trimd's fma): left to contraction, the compilers fuse the expression form unevenly
// (MSVC 19.44 and gcc 11 hoist the product the one-lane listed walk writes in every arm of its residue switch
// above the switch, where the adds never contract, 0 fused multiply-adds in activeBlocks8x4 against 8 and 0 in
// gcc's evaluateOneLaneActive against 48; MSVC's unroller contracts two columns of four in processBlocks4x1 and
// its contraction pass sees no product through a compound assignment's reference inside the tile's inlined
// bodies, 0 of 720 in processJointGroupLanes). Under Precise, and under Fast without FMA, the product multiplied
// in place and added, the two operations. The one-lane main loops contract in full in the expression form and
// stay as written. ModelTag rather than std::integral_constant, whose namespace would bring std::accumulate into
// the overload set.
template<trimd::FPModel TM>
struct ModelTag {};

template<typename TFVec>
static FORCE_INLINE void accumulate(TFVec& acc, const TFVec& w, const TFVec& in, ModelTag<trimd::FPModel::Precise> /*unused*/) {
    TFVec product = in;
    product *= w;
    acc += product;
}

template<typename TFVec>
static FORCE_INLINE void accumulate(TFVec& acc, const TFVec& w, const TFVec& in, ModelTag<trimd::FPModel::Fast> /*unused*/) {
#if defined(TRIMD_ENABLE_FMA)
    acc = fma(w, in, acc);
#else
    TFVec product = in;
    product *= w;
    acc += product;
#endif  // TRIMD_ENABLE_FMA
}

template<typename TFVec>
static FORCE_INLINE void accumulate(TFVec& acc, const TFVec& w, const TFVec& in) {
    accumulate(acc, w, in, ModelTag<TFVec::model()>{});
}

// One block of a group as the tile reads its columns: `walkColumns` hands each column in order, with the address
// of its row `rowOffset`. A block laid whole (`Chunked` false, `block.halfStride` 0) is walked as a pointer stepping
// the block's rows; the interleaved block a chunk of four columns at a time, its full rows or, where `halfRows`, its
// half rows.
template<typename T, bool Chunked>
struct TileColumns;

template<typename T>
struct TileColumns<T, false> {
    InterleavedBlock<T, std::size_t> block;

    FORCE_INLINE std::size_t stride() const {
        return block.fullHeight;
    }

    template<bool Table, typename TColumn>
    FORCE_INLINE void walkColumns(std::uint32_t rowOffset, TColumn&& column) const {
        const T* w = block.values + rowOffset;
        for (std::uint32_t col = 0u; col < block.numColumns; ++col, w += block.fullHeight) {
            column(col, w);
        }
    }
};

template<typename T>
struct TileColumns<T, true> {
    InterleavedBlock<T, std::size_t> block;
    bool halfRows;

    FORCE_INLINE std::size_t stride() const {
        return halfRows ? block.halfStride : block.fullHeight;
    }

    // A chunk a turn, its columns `stride()` apart, the chunks `chunkStride()`, the last chunk's half rows past its
    // full rows of fewer than four columns. The chunk's columns are an inner loop of one column a turn, its trip count
    // not a constant: a chunk's four columns unrolled hold their broadcasts and lanes at once, and the sums beside
    // them spill to the stack (the sixteen-lane AVX tile, gcc 11: 2,822 vector stores to the stack over its
    // instantiations against 180, none of them a sum, with one column a turn).
    template<bool Table, typename TColumn>
    FORCE_INLINE void walkColumns(std::uint32_t rowOffset, TColumn&& column) const {
        const std::size_t columnStride = stride();
        const std::size_t chunk = block.chunkStride();
        const std::size_t columns = 4ul * columnStride;
        const T* w = (halfRows ? block.halfRowsOf(block.values, 4ul) : block.values) + rowOffset;
        const std::size_t numColumns = block.numColumns;
        const std::size_t wholeChunks = numColumns & ~3ul;
        std::size_t col = 0ul;
        for (; col != wholeChunks; w += chunk) {
            const T* c = w;
            const T* const end = w + columns;
            do {
                column(col, c);
                ++col;
                c += columnStride;
            } while (c != end);
        }
        const auto first = static_cast<std::uint32_t>(col);
        const T* tail = (halfRows ? block.half(first) : block.full(first)) + rowOffset;
        for (; col < numColumns; ++col, tail += columnStride) {
            column(col, tail);
        }
    }
};

/*
 * Register tile of 4 rows x 2 lane vectors over the slot-major stores: the row's weight is the
 * broadcast, the lanes fill the vector, so every weight load serves 2 * TFVec::size() lanes. The
 * columns are summed in storage order, one pass; the one-lane kernel sums them in the residue
 * classes of its unrolling, so the two agree within the summation-order bound the parity harness
 * declares for Transform, not to the bit. The three column reads load the same values in the same order, so their
 * sums are bit-identical.
 */
template<class TWeights, typename TFVec, bool TwoVectors, bool Table, bool Panel, typename TColumns>
static FORCE_INLINE void accumulate4x2(const TColumns& columns,
                                       std::uint32_t rowOffset,
                                       const ColumnReads& reads,
                                       std::size_t laneOffset,
                                       TFVec& a0,
                                       TFVec& a1,
                                       TFVec& a2,
                                       TFVec& a3,
                                       TFVec& b0,
                                       TFVec& b1,
                                       TFVec& b2,
                                       TFVec& b3) {
    columns.template walkColumns<Table>(rowOffset, [&](std::size_t col, const typename TWeights::value_type* w) {
        const float* in = columnLanes<Table, Panel>(reads, col, laneOffset);
        const TFVec inA = TFVec::fromAlignedSource(in);
        const typename TWeights::Rows weights{w};
        const TFVec w0{weights[0]};
        const TFVec w1{weights[1]};
        const TFVec w2{weights[2]};
        const TFVec w3{weights[3]};
        accumulate(a0, w0, inA);
        accumulate(a1, w1, inA);
        accumulate(a2, w2, inA);
        accumulate(a3, w3, inA);
        if (TwoVectors) {
            const TFVec inB = TFVec::fromAlignedSource(in + TFVec::size());
            accumulate(b0, w0, inB);
            accumulate(b1, w1, inB);
            accumulate(b2, w2, inB);
            accumulate(b3, w3, inB);
        }
    });
}

// The 8-row tile's accumulation: each row sums its columns in the 4-row tile's order, so the two agree to the bit.
template<class TWeights, typename TFVec, bool TwoVectors, bool Table, bool Panel, typename TColumns>
static FORCE_INLINE void accumulate8x2(const TColumns& columns,
                                       std::uint32_t rowOffset,
                                       const ColumnReads& reads,
                                       std::size_t laneOffset,
                                       TFVec& a0,
                                       TFVec& a1,
                                       TFVec& a2,
                                       TFVec& a3,
                                       TFVec& a4,
                                       TFVec& a5,
                                       TFVec& a6,
                                       TFVec& a7,
                                       TFVec& b0,
                                       TFVec& b1,
                                       TFVec& b2,
                                       TFVec& b3,
                                       TFVec& b4,
                                       TFVec& b5,
                                       TFVec& b6,
                                       TFVec& b7) {
    columns.template walkColumns<Table>(rowOffset, [&](std::size_t col, const typename TWeights::value_type* w) {
        const float* in = columnLanes<Table, Panel>(reads, col, laneOffset);
        const TFVec inA = TFVec::fromAlignedSource(in);
        const typename TWeights::Rows lower{w};
        const typename TWeights::Rows upper{w + 4};
        const TFVec w0{lower[0]};
        const TFVec w1{lower[1]};
        const TFVec w2{lower[2]};
        const TFVec w3{lower[3]};
        const TFVec w4{upper[0]};
        const TFVec w5{upper[1]};
        const TFVec w6{upper[2]};
        const TFVec w7{upper[3]};
        accumulate(a0, w0, inA);
        accumulate(a1, w1, inA);
        accumulate(a2, w2, inA);
        accumulate(a3, w3, inA);
        accumulate(a4, w4, inA);
        accumulate(a5, w5, inA);
        accumulate(a6, w6, inA);
        accumulate(a7, w7, inA);
        if (TwoVectors) {
            const TFVec inB = TFVec::fromAlignedSource(in + TFVec::size());
            accumulate(b0, w0, inB);
            accumulate(b1, w1, inB);
            accumulate(b2, w2, inB);
            accumulate(b3, w3, inB);
            accumulate(b4, w4, inB);
            accumulate(b5, w5, inB);
            accumulate(b6, w6, inB);
            accumulate(b7, w7, inB);
        }
    });
}

// `Participating` is the Masked store form, a vector holding a foreign lane; `Masked` without it the Blended form.
template<typename TFVec, bool Exclusive, bool Masked, bool Participating>
static FORCE_INLINE void composeVector(float* dest, const TFVec& value, const TFVec& mask) {
    const TFVec stored = Exclusive ? value : (TFVec::fromAlignedSource(dest) + value);
    if (Participating) {
        stored.alignedStore(dest, trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(mask));
    } else if (Masked) {
        blendedStore(dest, mask, stored);
    } else {
        stored.alignedStore(dest);
    }
}

template<typename TFVec, bool TwoVectors, bool Exclusive, bool Stages, bool Masked, bool Participating>
static FORCE_INLINE void storeRow(const LaneRows& rows,
                                  std::uint32_t row,
                                  float* transforms,
                                  float* scratch,
                                  std::size_t laneStride,
                                  std::size_t laneOffset,
                                  const TFVec& a,
                                  const TFVec& b,
                                  const TFVec& maskA,
                                  const TFVec& maskB) {
    if (Stages) {
        if (row >= rows.firstStaged) {
            // A lane at another LOD shares the vector but not the step: its column of the scratch is left as it was.
            float* held = scratch + static_cast<std::size_t>(row - rows.firstStaged) * laneStride + laneOffset;
            if (Participating) {
                a.alignedStore(held, trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(maskA));
            } else if (Masked) {
                blendedStore(held, maskA, a);
            } else {
                a.alignedStore(held);
            }
            if (TwoVectors) {
                if (Participating) {
                    b.alignedStore(held + TFVec::size(), trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(maskB));
                } else if (Masked) {
                    blendedStore(held + TFVec::size(), maskB, b);
                } else {
                    b.alignedStore(held + TFVec::size());
                }
            }
            return;
        }
    }
    float* dest = transforms + static_cast<std::size_t>(rows.slots[row]) * laneStride + laneOffset;
    composeVector<TFVec, Exclusive, Masked, Participating>(dest, a, maskA);
    if (TwoVectors) {
        composeVector<TFVec, Exclusive, Masked, Participating>(dest + TFVec::size(), b, maskB);
    }
}

// Rows [row, row + 4) land in their destinations, `row` below the count; rows at or past the count are padding
template<typename TFVec, bool TwoVectors, bool Exclusive, bool Stages, bool Masked, bool Participating>
static FORCE_INLINE void store4x2(const LaneRows& rows,
                                  std::uint32_t row,
                                  std::uint32_t numRows,
                                  float* transforms,
                                  float* scratch,
                                  std::size_t laneStride,
                                  std::size_t laneOffset,
                                  const TFVec& a0,
                                  const TFVec& a1,
                                  const TFVec& a2,
                                  const TFVec& a3,
                                  const TFVec& b0,
                                  const TFVec& b1,
                                  const TFVec& b2,
                                  const TFVec& b3,
                                  const TFVec& maskA,
                                  const TFVec& maskB) {
    const std::uint32_t remaining = numRows - row;
    storeRow<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                          row,
                                                                          transforms,
                                                                          scratch,
                                                                          laneStride,
                                                                          laneOffset,
                                                                          a0,
                                                                          b0,
                                                                          maskA,
                                                                          maskB);
    if (remaining > 1u) {
        storeRow<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                              row + 1u,
                                                                              transforms,
                                                                              scratch,
                                                                              laneStride,
                                                                              laneOffset,
                                                                              a1,
                                                                              b1,
                                                                              maskA,
                                                                              maskB);
    }
    if (remaining > 2u) {
        storeRow<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                              row + 2u,
                                                                              transforms,
                                                                              scratch,
                                                                              laneStride,
                                                                              laneOffset,
                                                                              a2,
                                                                              b2,
                                                                              maskA,
                                                                              maskB);
    }
    if (remaining > 3u) {
        storeRow<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                              row + 3u,
                                                                              transforms,
                                                                              scratch,
                                                                              laneStride,
                                                                              laneOffset,
                                                                              a3,
                                                                              b3,
                                                                              maskA,
                                                                              maskB);
    }
}

template<class TWeights,
         typename TFVec,
         bool TwoVectors,
         bool Exclusive,
         bool Stages,
         bool Table,
         bool Panel,
         bool Masked,
         bool Participating,
         typename TColumns>
static FORCE_INLINE void processQuad(const TColumns& columns,
                                     std::uint32_t rowOffset,
                                     const ColumnReads& reads,
                                     const LaneRows& rows,
                                     std::uint32_t row,
                                     std::uint32_t numRows,
                                     const LaneTarget& target) {
    TFVec a0{}, a1{}, a2{}, a3{}, b0{}, b1{}, b2{}, b3{};
    accumulate4x2<TWeights, TFVec, TwoVectors, Table, Panel>(columns,
                                                             rowOffset,
                                                             reads,
                                                             target.laneOffset,
                                                             a0,
                                                             a1,
                                                             a2,
                                                             a3,
                                                             b0,
                                                             b1,
                                                             b2,
                                                             b3);
    TFVec maskA{};
    TFVec maskB{};
    if (Masked) {
        maskA = TFVec::fromAlignedSource(target.mask + target.laneOffset);
        if (TwoVectors) {
            maskB = TFVec::fromAlignedSource(target.mask + target.laneOffset + TFVec::size());
        }
    }
    store4x2<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                          row,
                                                                          numRows,
                                                                          target.transforms,
                                                                          target.scratch,
                                                                          target.laneStride,
                                                                          target.laneOffset,
                                                                          a0,
                                                                          a1,
                                                                          a2,
                                                                          a3,
                                                                          b0,
                                                                          b1,
                                                                          b2,
                                                                          b3,
                                                                          maskA,
                                                                          maskB);
}

// Rows [row, row + 8) of a block holding them, over one vector or two adjacent ones.
template<class TWeights,
         typename TFVec,
         bool TwoVectors,
         bool Exclusive,
         bool Stages,
         bool Table,
         bool Panel,
         bool Masked,
         bool Participating,
         typename TColumns>
static FORCE_INLINE void processOctet(const TColumns& columns,
                                      std::uint32_t rowOffset,
                                      const ColumnReads& reads,
                                      const LaneRows& rows,
                                      std::uint32_t row,
                                      std::uint32_t numRows,
                                      const LaneTarget& target) {
    TFVec a0{}, a1{}, a2{}, a3{}, a4{}, a5{}, a6{}, a7{};
    TFVec b0{}, b1{}, b2{}, b3{}, b4{}, b5{}, b6{}, b7{};
    accumulate8x2<TWeights, TFVec, TwoVectors, Table, Panel>(columns,
                                                             rowOffset,
                                                             reads,
                                                             target.laneOffset,
                                                             a0,
                                                             a1,
                                                             a2,
                                                             a3,
                                                             a4,
                                                             a5,
                                                             a6,
                                                             a7,
                                                             b0,
                                                             b1,
                                                             b2,
                                                             b3,
                                                             b4,
                                                             b5,
                                                             b6,
                                                             b7);
    TFVec maskA{};
    TFVec maskB{};
    if (Masked) {
        maskA = TFVec::fromAlignedSource(target.mask + target.laneOffset);
        if (TwoVectors) {
            maskB = TFVec::fromAlignedSource(target.mask + target.laneOffset + TFVec::size());
        }
    }
    store4x2<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                          row,
                                                                          numRows,
                                                                          target.transforms,
                                                                          target.scratch,
                                                                          target.laneStride,
                                                                          target.laneOffset,
                                                                          a0,
                                                                          a1,
                                                                          a2,
                                                                          a3,
                                                                          b0,
                                                                          b1,
                                                                          b2,
                                                                          b3,
                                                                          maskA,
                                                                          maskB);
    if ((numRows - row) > 4u) {
        store4x2<TFVec, TwoVectors, Exclusive, Stages, Masked, Participating>(rows,
                                                                              row + 4u,
                                                                              numRows,
                                                                              target.transforms,
                                                                              target.scratch,
                                                                              target.laneStride,
                                                                              target.laneOffset,
                                                                              a4,
                                                                              a5,
                                                                              a6,
                                                                              a7,
                                                                              b4,
                                                                              b5,
                                                                              b6,
                                                                              b7,
                                                                              maskA,
                                                                              maskB);
    }
}

// The row past a group's blocks laid whole: its rows, or the start of its interleaved block.
static FORCE_INLINE std::uint32_t interleavedStartOf(const GroupView& jointGroup) {
    const Region& region = jointGroup.region;
    return static_cast<std::uint32_t>(
        laysInterleavedBlock(region) ? (region.rows.sizePaddedToLastFullBlock - jointGroup.blockHeight) : region.rows.size);
}

// The interleaved block of a group whose last block is a half block behind a full block (laysInterleavedBlock).
template<typename T>
static FORCE_INLINE InterleavedBlock<T, std::size_t> interleavedBlockOf(const GroupView& jointGroup) {
    const Region& region = jointGroup.region;
    return InterleavedBlock<T, std::size_t>{static_cast<const T*>(jointGroup.values) +
                                                static_cast<std::size_t>(interleavedStartOf(jointGroup)) * region.columns.size,
                                            jointGroup.blockHeight,
                                            lastBlockStrideOf(region.rows.size, jointGroup.blockHeight, kLinearPadTo),
                                            region.columns.size};
}

// The rows of one block from row `blockStart` of the group, `columns.stride()` rows a column: octets where the tile has
// eight rows and the block holds them, quads otherwise, a last quad reading on past its block's column, its rows past
// the group's never stored. `EightRows` is a bool because MSVC's C4127 exempts a bare template parameter in an `if`,
// not `Rows == 8u`.
// Out of line, one body per column walk: inlined at the three block walks of processRows it took cl 19.44 (/O2) 2,744
// CPU seconds over the 24 Linear tile units, the slowest unit's code generation 284 seconds, against 768 and 37.
template<class TWeights,
         typename TFVec,
         bool EightRows,
         bool TwoVectors,
         bool Exclusive,
         bool Stages,
         bool Table,
         bool Panel,
         bool Masked,
         bool Participating,
         typename TColumns>
static RL5_NOINLINE void processBlock(const TColumns& columns,
                                      std::uint32_t blockStart,
                                      const ColumnReads& reads,
                                      const LaneRows& rows,
                                      std::uint32_t numRows,
                                      const LaneTarget& target) {
    const std::uint32_t blockRows = static_cast<std::uint32_t>(columns.stride());
    const std::uint32_t end = std::min(blockStart + blockRows, numRows);
    for (std::uint32_t row = blockStart; row < end;) {
        const std::uint32_t rowOffset = row - blockStart;
        const bool octet = EightRows && ((blockRows - rowOffset) >= 8u);
        if (octet) {
            processOctet<TWeights, TFVec, TwoVectors, Exclusive, Stages, Table, Panel, Masked, Participating>(columns,
                                                                                                              rowOffset,
                                                                                                              reads,
                                                                                                              rows,
                                                                                                              row,
                                                                                                              numRows,
                                                                                                              target);
            row += 8u;
        } else {
            processQuad<TWeights, TFVec, TwoVectors, Exclusive, Stages, Table, Panel, Masked, Participating>(columns,
                                                                                                             rowOffset,
                                                                                                             reads,
                                                                                                             rows,
                                                                                                             row,
                                                                                                             numRows,
                                                                                                             target);
            row += 4u;
        }
    }
}

/*
 * The group's blocks over one vector or two adjacent ones: full blocks of blockHeight rows, then the
 * last block's rows a column; a block laid whole holds numCols x its rows a column, so block b starts
 * at firstRow(b) * numCols; a half block laid behind the last full block is read with that block as
 * one interleaved block, the two blocks alone reading a chunk of columns at a time.
 *
 * A group of 26 rows x 5 columns at block height 16 (block 0 rows 0-15, block 1 rows 16-25, padded to 12),
 * its columns at Control slots 2 3 5 7 8 and row 0 at Transform slot 40, over the tiled 8-lane vector
 * at lane 0 of a 16-lane stride with lane 5 masked out, read through the slot:
 *
 *   quad rows 0-3 of block 0 (rowOffset 0; w steps blockRows = 16 weights per column), per column c:
 *     in     = controls[slot_c * 16 + 0 .. 7]                     the slot's row, lanes 0-7: slot 2 is controls[32 .. 39]
 *     a_r   += w[r] * in, r = 0 .. 3                               w[0 .. 3] = rows 0-3 of column c
 *   store    transforms[40 * 16 + 0 .. 7] (+)= a_0                 row 0's slot, lanes 0-7; lane 5 keeps its value
 *            rows 1-3 likewise from a_1 .. a_3
 *   quads rows 4-7, 8-11, 12-15 of block 0 likewise (rowOffset 4, 8, 12)
 *   quads rows 16-19, 20-23, 24-27 of block 1 (rowOffset 0, 4, 8; w steps 12): rows 26-27 never stored
 *
 * With lanes 8-15 tiled too, the pair runs as one tile: in_B is the next 8 lanes of the same slot row,
 * b_r accumulates beside a_r, and one column's four weights serve 16 lanes.
 */
// Out of line, one body per vector form: two or four inlined into one processJointGroupLanes took cl 19.44 (/Ox) up to
// 622 seconds of code generation for that one function, 10 for the largest body out of line.
template<class TWeights,
         typename TFVec,
         bool EightRows,
         bool TwoVectors,
         bool Exclusive,
         bool Stages,
         bool Table,
         bool Panel,
         bool Masked,
         bool Participating>
static RL5_NOINLINE void processRows(const GroupView& jointGroup,
                                     const LaneRows& rows,
                                     const ColumnReads& reads,
                                     float* transforms,
                                     float* scratch,
                                     const float* mask,
                                     std::size_t laneStride,
                                     std::size_t laneOffset) {
    using T = typename TWeights::value_type;
    const Region& region = jointGroup.region;
    const auto* values = static_cast<const T*>(jointGroup.values);
    const std::uint32_t numCols = region.columns.size;
    const std::uint32_t blockHeight = jointGroup.blockHeight;
    const std::uint32_t numRows = region.rows.size;
    const std::uint32_t lastRows = lastBlockStrideOf(numRows, blockHeight, kLinearPadTo);
    const bool interleaved = laysInterleavedBlock(region);
    const LaneTarget target{transforms, scratch, mask, laneStride, laneOffset};
    const std::uint32_t wholeEnd = interleavedStartOf(jointGroup);
    // A block height is twice a vector's lanes, a power of two.
    const std::uint32_t lastStart = numRows & ~(blockHeight - 1u);
    for (std::uint32_t blockStart = 0u; blockStart < wholeEnd; blockStart += blockHeight) {
        const std::uint32_t blockRows = (blockStart < lastStart) ? blockHeight : lastRows;
        const InterleavedBlock<T, std::size_t> laidWhole{values + static_cast<std::size_t>(blockStart) * numCols,
                                                         blockRows,
                                                         0ul,
                                                         numCols};
        processBlock<TWeights, TFVec, EightRows, TwoVectors, Exclusive, Stages, Table, Panel, Masked, Participating>(
            TileColumns<T, false>{laidWhole},
            blockStart,
            reads,
            rows,
            numRows,
            target);
    }
    if (interleaved) {
        const InterleavedBlock<T, std::size_t> block = interleavedBlockOf<T>(jointGroup);
        processBlock<TWeights, TFVec, EightRows, TwoVectors, Exclusive, Stages, Table, Panel, Masked, Participating>(
            TileColumns<T, true>{block, false},
            wholeEnd,
            reads,
            rows,
            numRows,
            target);
        processBlock<TWeights, TFVec, EightRows, TwoVectors, Exclusive, Stages, Table, Panel, Masked, Participating>(
            TileColumns<T, true>{block, true},
            wholeEnd + blockHeight,
            reads,
            rows,
            numRows,
            target);
    }
}

// The group's columns copied from the Control store into the panel, column c to row c, for
// `vectors` vectors of TVec lanes from lane `base`; a merged pair's row the sum of its two reads.
template<typename TVec>
static void gatherPanel(const GroupView& jointGroup, const ColumnReads& reads, Lane base, std::size_t vectors) {
    const std::uint32_t numCols = jointGroup.region.columns.size;
    float* dest = reads.panel;
    for (std::uint32_t col = 0u; col < numCols; ++col, dest += reads.panelStride) {
        const float* source = reads.controls + static_cast<std::size_t>(reads.indices[col]) * reads.stride + base;
        for (std::size_t v = 0ul; v < vectors; ++v) {
            TVec::fromAlignedSource(source + v * TVec::size()).alignedStore(dest + v * TVec::size());
        }
    }
    float* sums = reads.panel + static_cast<std::size_t>(numCols - reads.numMergedPairs) * reads.panelStride;
    for (std::uint32_t col = numCols - reads.numMergedPairs; col < numCols; ++col, sums += reads.panelStride) {
        const std::uint32_t second = secondReadOf(numCols, reads.numMergedPairs, col);
        const float* source = reads.controls + static_cast<std::size_t>(reads.indices[second]) * reads.stride + base;
        for (std::size_t v = 0ul; v < vectors; ++v) {
            TVec sum = TVec::fromAlignedSource(sums + v * TVec::size());
            sum += TVec::fromAlignedSource(source + v * TVec::size());
            sum.alignedStore(sums + v * TVec::size());
        }
    }
}

// The rows of one vector or pair: every lane where the vector's lanes all participate, the participating lanes
// blended over the others' rows where `masked`, those lanes alone where `participating` (the Masked store form of
// a vector of the tile). The unmasked form is the one instantiation it was without the choice.
template<class TWeights, typename TFVec, bool EightRows, bool TwoVectors, bool Exclusive, bool Stages, bool Table, bool Panel>
static FORCE_INLINE void processVectorRows(std::false_type /*masked*/,
                                           bool /*participating*/,
                                           const GroupView& jointGroup,
                                           const LaneRows& rows,
                                           const ColumnReads& reads,
                                           float* transforms,
                                           float* scratch,
                                           const float* mask,
                                           std::size_t laneStride,
                                           std::size_t laneOffset) {
    processRows<TWeights, TFVec, EightRows, TwoVectors, Exclusive, Stages, Table, Panel, false, false>(jointGroup,
                                                                                                       rows,
                                                                                                       reads,
                                                                                                       transforms,
                                                                                                       scratch,
                                                                                                       mask,
                                                                                                       laneStride,
                                                                                                       laneOffset);
}

template<class TWeights, typename TFVec, bool EightRows, bool TwoVectors, bool Exclusive, bool Stages, bool Table, bool Panel>
static FORCE_INLINE void processVectorRows(std::true_type /*masked*/,
                                           bool participating,
                                           const GroupView& jointGroup,
                                           const LaneRows& rows,
                                           const ColumnReads& reads,
                                           float* transforms,
                                           float* scratch,
                                           const float* mask,
                                           std::size_t laneStride,
                                           std::size_t laneOffset) {
    if (participating) {
        processRows<TWeights, TFVec, EightRows, TwoVectors, Exclusive, Stages, Table, Panel, true, true>(jointGroup,
                                                                                                         rows,
                                                                                                         reads,
                                                                                                         transforms,
                                                                                                         scratch,
                                                                                                         mask,
                                                                                                         laneStride,
                                                                                                         laneOffset);
    } else {
        processRows<TWeights, TFVec, EightRows, TwoVectors, Exclusive, Stages, Table, Panel, true, false>(jointGroup,
                                                                                                          rows,
                                                                                                          reads,
                                                                                                          transforms,
                                                                                                          scratch,
                                                                                                          mask,
                                                                                                          laneStride,
                                                                                                          laneOffset);
    }
}

// Lane vectors outer, the group's rows inner: the panel is gathered per vector pair, and the slot and
// table reads touch one pair's column lanes per group (unmeasured against rows outer); two adjacent
// vectors run as one tile, a lone one as its first half, a tile with a vector of the Masked store form storing
// its participating lanes alone. Out of line, one body per vector type, composition and read: the two
// widths of one kernel inlined into one function cost the 16-lane tile 40 percent (MSVC, measured on
// a face rig at 16 lanes).
template<class TWeights, typename TFVec, bool Exclusive, bool Stages, bool Table, bool Panel, bool Masked>
static RL5_NOINLINE void processJointGroupLanes(const GroupView& jointGroup,
                                                const LaneRows& rows,
                                                const ColumnReads& reads,
                                                float* transforms,
                                                float* scratch,
                                                const float* mask,
                                                const StoreForm* forms,
                                                std::size_t laneStride,
                                                ConstArrayView<Lane> vectorOffsets) {
    constexpr bool kEightRowsPair = (LaneTileRows<TFVec, true>::value == 8u);
    constexpr bool kEightRowsSingle = (LaneTileRows<TFVec, false>::value == 8u);
    // MSVC 14.0 counts `forms` unreferenced in the unmasked instantiation, where the test folds away.
    RL5_UNUSED(forms);
    for (std::size_t v = 0ul; v < vectorOffsets.size();) {
        const Lane laneOffset = vectorOffsets[v];
        const bool pair =
            ((v + 1ul) < vectorOffsets.size()) && (vectorOffsets[v + 1ul] == (laneOffset + static_cast<Lane>(TFVec::size())));
        const bool participating =
            Masked && ((forms[laneOffset] == StoreForm::Masked) ||
                       (pair && (forms[laneOffset + static_cast<Lane>(TFVec::size())] == StoreForm::Masked)));
        if (Panel) {
            gatherPanel<TFVec>(jointGroup, reads, laneOffset, pair ? 2ul : 1ul);
        }
        if (pair) {
            processVectorRows<TWeights, TFVec, kEightRowsPair, true, Exclusive, Stages, Table, Panel>(
                std::integral_constant<bool, Masked>{},
                participating,
                jointGroup,
                rows,
                reads,
                transforms,
                scratch,
                mask,
                laneStride,
                laneOffset);
            v += 2ul;
        } else {
            processVectorRows<TWeights, TFVec, kEightRowsSingle, false, Exclusive, Stages, Table, Panel>(
                std::integral_constant<bool, Masked>{},
                participating,
                jointGroup,
                rows,
                reads,
                transforms,
                scratch,
                mask,
                laneStride,
                laneOffset);
            v += 1ul;
        }
    }
}

template<class TWeights, typename TFVec, typename TNarrow, bool Exclusive, bool Stages, bool Table, bool Panel, bool Masked>
static void processLanes(const GroupView& jointGroup,
                         const LaneRows& rows,
                         const ColumnReads& reads,
                         float* transforms,
                         float* scratch,
                         Lane laneStride,
                         const TiledLanes& lanes) {
    processJointGroupLanes<TWeights, TFVec, Exclusive, Stages, Table, Panel, Masked>(jointGroup,
                                                                                     rows,
                                                                                     reads,
                                                                                     transforms,
                                                                                     scratch,
                                                                                     lanes.mask,
                                                                                     lanes.forms,
                                                                                     laneStride,
                                                                                     lanes.vectorOffsets);
    if (lanes.narrowOffset != kNoLane) {
        processJointGroupLanes<TWeights, TNarrow, Exclusive, Stages, Table, Panel, Masked>(
            jointGroup,
            rows,
            reads,
            transforms,
            scratch,
            lanes.mask,
            lanes.forms,
            laneStride,
            ConstArrayView<Lane>{&lanes.narrowOffset, 1ul});
    }
}

// External linkage: under cl the AVX and AVX-512 TUs declare each read form extern and instantiate it in a TU of its own.
template<class TWeights, typename TFVec, typename TNarrow, bool Table, bool Panel>
void processLanes(const GroupView& jointGroup,
                  const LaneRows& rows,
                  const ColumnReads& reads,
                  float* transforms,
                  float* scratch,
                  Lane laneStride,
                  const TiledLanes& lanes,
                  bool exclusive) {
    // Whether a composing tile stages any row is read once per tile, not per row.
    const bool stages = !exclusive && (rows.firstStaged < jointGroup.region.rows.size);
    if (!lanes.whole) {
        if (exclusive) {
            processLanes<TWeights, TFVec, TNarrow, true, false, Table, Panel, true>(jointGroup,
                                                                                    rows,
                                                                                    reads,
                                                                                    transforms,
                                                                                    scratch,
                                                                                    laneStride,
                                                                                    lanes);
        } else if (stages) {
            processLanes<TWeights, TFVec, TNarrow, false, true, Table, Panel, true>(jointGroup,
                                                                                    rows,
                                                                                    reads,
                                                                                    transforms,
                                                                                    scratch,
                                                                                    laneStride,
                                                                                    lanes);
        } else {
            processLanes<TWeights, TFVec, TNarrow, false, false, Table, Panel, true>(jointGroup,
                                                                                     rows,
                                                                                     reads,
                                                                                     transforms,
                                                                                     scratch,
                                                                                     laneStride,
                                                                                     lanes);
        }
    } else if (exclusive) {
        processLanes<TWeights, TFVec, TNarrow, true, false, Table, Panel, false>(jointGroup,
                                                                                 rows,
                                                                                 reads,
                                                                                 transforms,
                                                                                 scratch,
                                                                                 laneStride,
                                                                                 lanes);
    } else if (stages) {
        processLanes<TWeights, TFVec, TNarrow, false, true, Table, Panel, false>(jointGroup,
                                                                                 rows,
                                                                                 reads,
                                                                                 transforms,
                                                                                 scratch,
                                                                                 laneStride,
                                                                                 lanes);
    } else {
        processLanes<TWeights, TFVec, TNarrow, false, false, Table, Panel, false>(jointGroup,
                                                                                  rows,
                                                                                  reads,
                                                                                  transforms,
                                                                                  scratch,
                                                                                  laneStride,
                                                                                  lanes);
    }
}

// The lane tile of one Linear group over the tiled vectors (`lanes`): weights times the Control store, composed onto
// Transform (stored outright when `exclusive`) or, composing, into the lane scratch per LaneRows, the participating lanes
// alone, each vector by its store form. `panel` is the group's columns x `panelStride` floats the tile reads the
// Control store through, one pair of adjacent vectors (a lone vector, the narrow vector) gathered into it at a time,
// or null, never null where the group merges pairs; `columnInputs` is scratch of the group's
// columns for the column pointer table, formed without a panel where the group's rows times its vectors reach
// kColumnTableRowVectors.
template<class TWeights, typename TFVec, typename TNarrow>
void evaluateLanes(const GroupView& jointGroup,
                   const std::uint16_t* columnIndices,
                   const LaneRows& rows,
                   const float* controls,
                   float* transforms,
                   float* scratch,
                   const float** columnInputs,
                   float* panel,
                   Lane panelStride,
                   Lane laneStride,
                   const TiledLanes& lanes,
                   bool exclusive,
                   std::uint32_t numMergedPairs) {
    const std::uint32_t numCols = jointGroup.region.columns.size;
    const ColumnReads reads{controls, columnIndices, columnInputs, panel, laneStride, panelStride, numMergedPairs};
    const std::size_t vectors = lanes.vectorOffsets.size() + ((lanes.narrowOffset != kNoLane) ? 1ul : 0ul);
    if (panel != nullptr) {
        processLanes<TWeights, TFVec, TNarrow, false, true>(jointGroup,
                                                            rows,
                                                            reads,
                                                            transforms,
                                                            scratch,
                                                            laneStride,
                                                            lanes,
                                                            exclusive);
    } else if ((jointGroup.region.rows.size * vectors) >= kColumnTableRowVectors) {
        // Stays scalar: MSVC's auto-vectorizer (19.44) vectorizes the 64-bit multiply as vpmullq (AVX-512DQ)
        // behind the CRT's __isa_available probe under every /arch, an AVX-512 path inside the AVX set's object.
#if defined(_MSC_VER) && !defined(__clang__)
    #pragma loop(no_vector)
#endif
        for (std::uint32_t col = 0u; col < numCols; ++col) {
            columnInputs[col] = controls + static_cast<std::size_t>(columnIndices[col]) * laneStride;
        }
        processLanes<TWeights, TFVec, TNarrow, true, false>(jointGroup,
                                                            rows,
                                                            reads,
                                                            transforms,
                                                            scratch,
                                                            laneStride,
                                                            lanes,
                                                            exclusive);
    } else {
        processLanes<TWeights, TFVec, TNarrow, false, false>(jointGroup,
                                                             rows,
                                                             reads,
                                                             transforms,
                                                             scratch,
                                                             laneStride,
                                                             lanes,
                                                             exclusive);
    }
}

}  // namespace linear

}  // namespace rl5
