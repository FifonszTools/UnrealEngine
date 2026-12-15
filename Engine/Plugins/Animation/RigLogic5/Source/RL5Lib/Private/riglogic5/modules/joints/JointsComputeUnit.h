// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/JointsSource.h"
#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"

#include <n2io/TypeDefs.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

// The most columns a one-lane frame lists, whatever the module's percent gives: what a listing's notes and a
// group's decoded list hold on the stack. A speed bound, never a verdict: a unit whose percent gives more lists up
// to this many and streams every block on the frames between.
constexpr std::uint32_t kActiveListLength = 512u;

// The parts of a group's pool buffer, each as long as the widest of the unit's groups needs: `outputs` a group's
// one-lane outputs and, from the cache line behind them, its inputs where the lanes or a merging group's pairs are
// gathered (inputsOf), `columnInputs` where they are tiled, `panel` the columns of the widest panelled group, each
// held at the lanes the instance's panel holds a column at (LaneWidths::panelLanes). 32 bits hold every part the
// uint16 tables bound (a group's columns, its rows and four per rotation).
struct GroupLengths {
    std::uint32_t outputs;
    std::uint32_t panel;
    std::uint32_t columnInputs;
};

// One DNA3 deltaBlocks unit: its storage and its chunks, the Prepare chunk and a chunk per group behind it, each
// active at every LOD its chunk states, built by compile and immutable afterwards. `tilings` holds per LOD the tile's
// thresholds at it. A group's kernels are its kind's entries of `linear` or `quaternion`, over its view and one of
// three index pairs: the slots (its columnSlots and rowSlots: a one-lane exclusive chunk stores into Transform
// outright, a converted rotation's angles in its group's quads' slots, which its conversion then overwrites, as an exclusive
// tile's do), the column slots and `dense` (scratch rows out) or `dense` twice (the gathered inputs in). `dense` is
// 0, 1, 2, ... as long as the widest gather and the longest scratch. A lane composes the group's added rows by addition
// and its quads by multiplication onto the slot (the family's `compose`, the kernel's own arithmetic inside its model
// region), or stores both when exclusive. Where the unit `tiles`, a Linear group runs the tile and a Quaternion group
// the lane kernel over the tiled vectors. `conversion` is the rig's, read by every converting kernel.
// `laneScratchRows` is the converted rows of the unit's widest tiled Linear group, the lane-indexed rows of the
// dispatch's pool buffer a composing tile stages one group's Euler angles in and reads back in the same call: a tiled
// group's converted row r lands in its lane scratch row per laneRowsOf (an exclusive tile lands every row in its slot,
// a converted one in its own quad's). Formed from the groups by `measurePoolBuffer`, at compile and at restore.
// `inputSlots`, the Prepare chunk's read list, are the distinct Control slots the Linear groups read, the slot feeding the
// most columns first; `inputFirsts` holds per slot its first incidence, then one entry closing them: slot i's columns
// are `incidences[inputFirsts[i]..inputFirsts[i + 1])` by group then column, each the column's bit of a one-lane
// listing's activeBits (64 x its group's bitsOffset + the walked column): what a one-lane Prepare step counts the unit's
// nonzero columns by and sets their bits from. Both index as uint16: a unit past 65,535 Linear columns or 65,536 bits
// holds neither table and lists nothing, as one without a Linear column. `activeCeiling` is the count above which it lists
// none (the module's kActiveColumnsCeilingPercent of the unit's Linear columns, kActiveListLength at most) and `activeDenseSlots`
// the first input slots whose columns together pass it, none in a unit without a Linear column: what a frame of nonzero controls
// reads before the step lists none. `activeWords` is the words of a one-lane listing that hold a column's bit.
// `rotationSequence` is the rig's, the one the kernels' conversions were chosen for: what the local Jacobian runs TDM's
// conversions over.
class JointsComputeUnit : public ComputeUnit {
public:
    explicit JointsComputeUnit(MemoryResource* memRes_);
    ~JointsComputeUnit() override;

    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;
    n2io::UnitId unit;
    JointStorage storage;
    Vector<std::uint16_t> dense;
    Vector<LaneTiling> tilings;
    ConstArrayView<Slot> inputSlots;
    Vector<std::uint16_t> inputFirsts;
    Vector<std::uint16_t> incidences;
    linear::Kernels linear;
    quaternion::Kernels quaternion;
    JointConversion conversion;
    std::uint32_t numLODs;
    std::uint32_t laneScratchRows;
    std::uint32_t activeWords;
    std::uint16_t activeCeiling;
    std::uint16_t activeDenseSlots;
    bool tiles;
    // The widest of the unit's groups at one lane and at several, set by `measurePoolBuffer` at the end of the compile:
    // what `metadata` states and a dispatch carves its pool buffer by. Held, not derived at each dispatch: 24 bytes a
    // unit for 70,397 and 105,597 fewer instructions a whole evaluate at one and 8 lanes (measured at 32 bytes:
    // examples/Synthetic.dna3's rig Joints +96, 3,069,505 -> 2,999,108 and 7,485,204 -> 7,379,607, gcc-11 AVX, callgrind).
    GroupLengths oneLaneLengths;
    GroupLengths severalLanesLengths;
    tdm::rot_seq rotationSequence;
    // In the unit at kSingletonUnitId: the fragment's delta group table, what the compiles of its chunks read.
    Captured<DeltaGroupUnit> deltaGroups;
};

// The rows the tile runs over a group: a Linear group's where the unit has the tile (its Linear family's lanes), none
// otherwise (the group then lane by lane).
inline std::uint32_t tiledRowsOf(bool linearLanes, const JointGroup& group) {
    return ((group.kind == JointGroupKind::Linear) && linearLanes) ? group.view.region.rows.size : 0u;
}

// Where a composing tile stages a group's converted rows: `firstStaged` its first converted row, its lane scratch
// rows the group's converted rows from row 0, in row order.
inline linear::LaneRows laneRowsOf(const JointGroup& group) {
    return linear::LaneRows{group.rowSlots, (group.view.rotations != 0u) ? group.numAdds : group.view.region.rows.size};
}

// One lane's inputs of a group's walked columns into `inputs`, column c at c: a merged pair's the sum of its two reads,
// formed by `unit`'s Linear kernel.
inline void gatherInputs(const JointsComputeUnit& unit,
                         const JointGroup& group,
                         const float* controls,
                         float* inputs,
                         Lane lane,
                         Lane stride) {
    const Slot* columnSlots = group.columnSlots;
    const std::uint32_t walked = group.view.region.columns.size;
    for (std::uint32_t c = 0u; c < walked; ++c) {
        inputs[c] = controls[address(columnSlots[c], lane, stride)];
    }
    if (group.view.numMergedPairs != 0u) {
        unit.linear.sumPairs(group, controls, nullptr, 0u, inputs, lane, stride);
    }
}

// The rows a group's last block pads to.
inline std::uint32_t padToOf(JointGroupKind kind, const quaternion::Kernels& quaternion) {
    return (kind == JointGroupKind::Linear) ? kLinearPadTo : quaternion.padTo;
}

// The values `record` lays from its valuesOffset at its block height: its stored rows of each walked column.
inline std::size_t laidLengthOf(const format::CompiledJointGroup& record, const quaternion::Kernels& quaternion) {
    return std::size_t{storedRowsOf(record.rows, record.blockHeight, padToOf(record.type, quaternion))} *
           std::size_t{numWalkedColumnsOf(record)};
}

// The walk's half block over a group: a Linear group's half its block height; a Quaternion group's its last block.
inline std::uint32_t halfHeightOf(JointGroupKind kind, std::uint32_t blockHeight, const quaternion::Kernels& quaternion) {
    return (kind == JointGroupKind::Linear) ? blockHeight / 2u : quaternion.padTo;
}

}  // namespace rl5
