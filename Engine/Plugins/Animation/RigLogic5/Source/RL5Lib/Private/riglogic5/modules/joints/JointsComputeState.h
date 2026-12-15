// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/Aliases.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// The unit's working memory in one instance. `laneLists` is per LOD of the rig and written by that LOD's Prepare chunk
// alone: the lanes at the LOD. A `Group` is what a dispatch builds a group in before it composes, carved from the
// dispatch's pool buffer (groupPoolBufferOf): `outputs` the one-lane kernels' outputs and behind them the gather of an
// instance with several lanes or of a group merging pairs (inputsOf), `columnInputs` (the column pointer table) and
// `panel` the tile's, and `laneScratch`, indexed by (staged row of the group, lane) over the instance's stride, what a
// composing tile stages a group's Euler triples in and the same call reads back: a caller's block is
// its own, so two dispatches, of one LOD or of two, never share a row. A group's evaluation writes its dispatch's pool
// buffer alone and reads what the Prepare chunk wrote, so the groups of one LOD run at once and a group run again
// evaluates the same. `compatible`: the same number of lanes and a unit whose `numLODs` and tiling are the ones the
// state was sized for.
//
// One LOD 0 step of a quaternion rig over a 13-lane instance under AVX (LaneWidths {8, 8}, stride 16, LOD 0
// thresholds {7, 7}), lane 5 at LOD 1 and the others at LOD 0; the chunk's one Linear group has 34 rows x 2
// columns reading Control slots 2 and 5, row 0 joint J's translation x at Transform slot 40, rows 1-30 further
// added attributes, rows 31-33 J's Euler x y z (the unit's rotation 0; J's quaternion at slots 43-46);
// weights w[row][column]:
//
//   lane            0 1 2 3 4 5 6 7 | 8 9 10 11 12 13 14 15        (13-15: the padding lanes of the stride)
//   participates    . . . . . - . . | . . .  .  .  -  -  -
//   partitionLanes  vectorOffsets = [0] (7 of 8 >= 7)  |  laneList = [8 9 10 11 12] (5 of 8 < 7); narrowOffset = kNoLane
//                   states[5] = Foreign, mask = [~0 ~0 ~0 ~0 ~0 0 ~0 ~0], forms[0 .. 7] = Masked
//
//   Control         slot 2's row: controls[32 .. 47], lane l at address(2, l, 16) = 32 + l; slot 5's: controls[80 .. 95]
//
//   the tiled vector through linear.lanes, lanes 0-7 at once, the panel gathered first (34 rows >= kLanePanelRows):
//     panel         row 0: panel[0 .. 7] = controls[32 .. 39]    row 1: panel[16 .. 23] = controls[80 .. 87]   (panelLanes 16)
//     row 0         transforms[40 * 16 + 0 .. 7] (+)= w[0][0] * panel[0 .. 7] + w[0][1] * panel[16 .. 23]
//     rows 1-30     like row 0
//     row 31        laneScratch[0 * 16 + 0 .. 7]   = w[31][0] * panel[0 .. 7] + w[31][1] * panel[16 .. 23]  (firstStaged 31)
//     rows 32, 33   laneScratch[1 * 16 + 0 .. 7], laneScratch[2 * 16 + 0 .. 7] likewise
//                   exclusive: rows 31-33 like row 0 into J's quaternion slots 43-45 (rowSlots[31 .. 33])
//                   lane 5 is stored in no row (the Masked form)
//   then every participating lane of the vector, lane 3 say, alone:
//     outputs[31 .. 33] = laneScratch[0 * 16 + 3], laneScratch[1 * 16 + 3], laneScratch[2 * 16 + 3]
//                        exclusive: transforms[address(43, 3, 16)], [address(44, 3, 16)], [address(45, 3, 16)]
//     convertRotations outputs[34 .. 37] = the quaternion of outputs[31 .. 33]             (quad 0 at scratch 34 + 4 * 0)
//     storeLane        transforms[address(43, 3, 16) + k * 16] (*)= outputs[34 + k], k = 0 .. 3   (its x slot rowSlots[31])
//
//   every listed lane, lane 9 say, through evaluateLane:
//     inputs[0 .. 1]   = controls[address(2, 9, 16)], controls[address(5, 9, 16)]
//     oneLane          outputs[0 .. 33] = the rows over inputs[column], outputs[34 .. 37] the quaternion
//     storeLane        transforms[address(40, 9, 16)] (+)= outputs[0]; rows 1-30 likewise; the quad as above
//
// (+)= stores where the chunk is exclusive and adds otherwise; (*)= stores, or left-multiplies the slot's quaternion.
class JointsComputeState : public ComputeState {
public:
    struct Group {
        ArrayView<float> outputs;
        ArrayView<float> panel;
        ArrayView<const float*> columnInputs;
        ArrayView<float> laneScratch;
    };

    JointsComputeState(const JointsComputeUnit& unit, Lane lanes_, MemoryResource* memRes);
    ~JointsComputeState() override;

    bool compatible(const ComputeUnit* unit, Lane numLanes) const override;

    ChunkLaneLists laneLists;
    Lane panelLanes;
    Lane lanes;
    LaneTiling tiling;
};

// The widest of a unit's groups, gathering where `gathers` and tiled where `tiled`.
GroupLengths widestOf(const JointsComputeUnit& unit, bool gathers, bool tiled);

// The floats of `lengths`' parts ahead of the lane scratch, on cache lines of their own. Inline: a dispatch carves
// by it every call.
inline std::size_t floatsOf(const GroupLengths& lengths) {
    return paddedToCacheLines<float>(lengths.outputs);
}

// The floats of `lengths`' column pointer table, on cache lines of their own.
std::size_t columnInputsFloatsOf(const GroupLengths& lengths);

// The floats of the one place behind the lane scratch a tiled group reads its columns through, the panel at
// `panelLanes` lanes a column or the column pointer table, never both: the longer of the two, which may be the table
// where the panel holds few lanes a column; none where no vector fits (`panelLanes` zero).
std::size_t tileFloatsOf(const GroupLengths& lengths, Lane panelLanes);

// Where a group's gathered inputs start in its `outputs`: the cache line behind its one-lane outputs, so a group's
// region is no longer than its own outputs and gather, not the widest outputs and the widest gather of two groups.
inline std::uint32_t inputsOffsetOf(const JointGroup& group) {
    return static_cast<std::uint32_t>(
        paddedToCacheLines<float>(std::size_t{group.view.region.rows.size} + 4ul * group.view.rotations));
}

inline float* inputsOf(ArrayView<float> outputs, const JointGroup& group) {
    return outputs.data() + inputsOffsetOf(group);
}

// The words of a listing's head, the name `ComputeUnitMetadata::carriedSize` opens a place with, written and read as
// bytes: the listing unit's address, then its last Prepare chunk's LOD plus one where that chunk listed, zero where it
// did not. The one-lane listing a Linear group walks lies behind it in the unit's carried bytes
// (`ComputePoolState::carried`): the unit's `activeWords` words, one bit per walked column in whole words per group, a
// nonzero column's set, every word's lifetime started at zero by a Prepare chunk that lists. A group chunk of a later
// module call walks it only where the head names its own unit at the dispatch's LOD; a unit handed no carried bytes
// walks every column.
constexpr std::uint32_t kListingHeadWords = 2u;

// A unit's carried bytes (`ComputeUnitMetadata::carriedSize`): the head and the listing's `activeWords` words, none
// for a unit that lists nothing.
inline std::size_t carriedSizeOf(const JointsComputeUnit& unit) {
    return unit.incidences.empty()
               ? 0ul
               : paddedToCacheLines<std::uint64_t>(kListingHeadWords + unit.activeWords) * sizeof(std::uint64_t);
}

// Inline: a dispatch carves its groups' regions by it, every call: the outputs, then `laneScratchLength` floats of
// lane scratch, then the panel at `panelLanes` lanes a column and the column pointer table at one place
// (tileFloatsOf). The lane scratch is whole vectors of lanes a row and that place last, so each starts aligned for the
// vector loads and stores of the lanes it holds and a write past the place lands past the stated block.
inline JointsComputeState::Group groupPoolBufferOf(const GroupLengths& lengths,
                                                   std::size_t laneScratchLength,
                                                   Lane panelLanes,
                                                   float* poolBuffer) {
    JointsComputeState::Group group{};
    float* next = poolBuffer;
    group.outputs = ArrayView<float>{next, lengths.outputs};
    next += floatsOf(lengths);
    group.laneScratch = ArrayView<float>{next, laneScratchLength};
    next += laneScratchLength;
    const bool tiles = (panelLanes != 0u);
    // Every entry is written before it is read: the table needs no construction.
    group.columnInputs = ArrayView<const float*>{reinterpret_cast<const float**>(next), tiles ? lengths.columnInputs : 0u};
    group.panel = ArrayView<float>{next, std::size_t{lengths.panel} * panelLanes};
    return group;
}

// Sets the unit's `oneLaneLengths`, `severalLanesLengths` and `laneScratchRows` over all its groups.
void measurePoolBuffer(JointsComputeUnit* unit);

}  // namespace rl5
