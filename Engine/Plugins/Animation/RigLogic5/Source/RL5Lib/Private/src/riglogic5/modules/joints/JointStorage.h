// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/FloatArray.h"
#include "riglogic5/types/PaddedBlockView.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

class JointsComputeModule;

// A Joints group's record: its lengths and its first word of a one-lane listing's activeBits as uint16, which the
// kernels' uint16 tables bound already; the offsets of its values its compile forms the pointers from as uint32.
template<>
struct ModuleTypes<JointsComputeModule> {
    using IndexType = std::uint16_t;
    using OffsetType = std::uint32_t;
    using SizeType = std::uint16_t;
};

using JointTypes = ModuleTypes<JointsComputeModule>;

// Linear rows add (translation, Euler rotation, scale); Quaternion rows are four per joint
// (QuaternionX..W) and blend multiplicatively.
enum class JointGroupKind : std::uint8_t {
    Linear,
    Quaternion
};

// The kernels' tables index as uint16: the most rows, columns or scratch entries one group may have.
constexpr std::size_t kTableCeiling = 0xFFFFul;

// Whether a block height (or pad) is one blockLayoutOf's word holds: a power of two below `ceiling`, 256 for a Linear
// candidate's bit, 65,536 for a Quaternion log2's nibble.
constexpr bool encodableHeight(std::size_t height, std::size_t ceiling) {
    return (height != 0ul) && ((height & (height - 1ul)) == 0ul) && (height < ceiling);
}

namespace impl {

// The exponent of a power of two.
constexpr std::uint32_t log2Of(std::uint32_t value) {
    return (value <= 1u) ? 0u : 1u + log2Of(value >> 1u);
}

}  // namespace impl

// The block layout of `instructionSet`'s Joints tables, of a set the build lacks too (the one a build that has it lays):
// what places a unit's groups in its values and lays each, the word format::CompiledModule::blockLayout stores. The
// Linear walk's candidate heights, twice the lanes of each of the set's vectors that is no synthesized width (bit log2 h
// of bits 0-7 each); the Quaternion walk's height, four times the lanes of its 256-bit vector (the log2 in bits 8-11),
// and its pad, four times those of its 128-bit vector (the log2 in bits 12-15). Every rotation sequence's table of the
// set that lays a group type lays it at these heights. Every set's writer lays a group at a height as every other set's
// does, so two sets of one block layout lay one rig's values, in one storage type, and its group offsets byte for byte.
inline std::uint16_t blockLayoutOf(InstructionSet instructionSet) {
    const VectorWidths& widths = kVectorWidths[instructionSet];
    const std::uint32_t heights = (widths.synthesized512 ? 0u : (1u << impl::log2Of(2u * widths.lanes512))) |
                                  (widths.synthesized256 ? 0u : (1u << impl::log2Of(2u * widths.lanes256))) |
                                  (1u << impl::log2Of(2u * widths.lanes128));
    return static_cast<std::uint16_t>(heights | (impl::log2Of(4u * widths.lanes256) << 8u) |
                                      (impl::log2Of(4u * widths.lanes128) << 12u));
}

// Of each instruction set, the Linear heights its Joints walks take and it does not lay, one bit a height (bit log2 h),
// what its kernels walk (linear::WalkedBlockPairs reads it): SSE walks AVX's 16-row block as two passes of its 128-bit
// vectors.
constexpr InstructionSets<std::uint8_t> kWalkedBeyondLaidHeights{0x00u, 0x10u, 0x00u, 0x00u, 0x00u};

// The block layouts `instructionSet`'s Joints walks read, in blockLayoutOf's form: its own word, its Linear fields also
// holding the heights of kWalkedBeyondLaidHeights. A unit dumped under another word restores where that word's height
// bits are among these and its other bits are these.
inline std::uint16_t walkedBlockLayoutOf(InstructionSet instructionSet) {
    return static_cast<std::uint16_t>(blockLayoutOf(instructionSet) | kWalkedBeyondLaidHeights[instructionSet]);
}

// The column loops' boundaries: four columns per iteration to `sizeAlignedTo4`, eight to `sizeAlignedTo8`.
struct AlignedColumns {
    JointTypes::SizeType size;
    JointTypes::SizeType sizeAlignedTo4;
    JointTypes::SizeType sizeAlignedTo8;
};

// The block walk's boundaries: full blocks up to `rows.sizePaddedToSecondLastFullBlock`, one full block
// whose rows past `rows.size` are masked off up to `rows.sizePaddedToLastFullBlock`, half blocks to `rows.size`.
struct Region {
    AlignedColumns columns;
    PaddedBlockView<JointTypes::SizeType> rows;
};

// A value a lane composes from the kernels' scratch into its Transform slot.
struct ScratchSlot {
    std::uint16_t scratch;
    Slot slot;
};

// What a kernel reads of one group beside the index pair it is handed (`columnIndices[c]` the input of column c,
// `rowIndices[r]` the output of row r: a Control slot and a Transform slot on the direct path, a gathered position
// and a scratch row otherwise): `values` at the group's offset, the block walk's `region` (its columns and rows) at
// `blockHeight`. A Linear group converting rotations lays their Euler rows behind its added rows, by rotation, then
// element, and its write list states each such row's own element of its joint's quad, then every quad's w, then the
// elements no row has: over the slots a rotation's angles stand in its own quad. `rotationElements` holds per rotation
// the elements it has rows of (bit e for x, y, z) where any rotation of the group lacks one, null where each has all
// three; an absent element reads zero. Quad q lands at scratch `region.rows.size + 4 q` over a dense pair and at its x
// slot over the slots (quadSlotOf). A Linear group's last `numMergedPairs` walked columns each stand for two columns of
// its read list whose weights are equal: walked column c of them reads the sum of the inputs at read-list positions c
// and secondReadOf's, the sum formed where the inputs are gathered (gatherInputs, the tile's panel). `blockHeight` is a
// height a set lays or walks, under 256: a Linear one is a bit of blockLayoutOf's low byte, a Quaternion one as below.
struct GroupView {
    const void* values;
    const std::uint8_t* rotationElements;
    std::uint8_t blockHeight;
    std::uint8_t numMergedPairs;
    Region region;
    JointTypes::SizeType rotations;
};

static_assert((4u * kVectorWidths.scalar.lanes256 < 256u) && (4u * kVectorWidths.sse.lanes256 < 256u) &&
                  (4u * kVectorWidths.avx.lanes256 < 256u) && (4u * kVectorWidths.avx512.lanes256 < 256u) &&
                  (4u * kVectorWidths.neon.lanes256 < 256u),
              "GroupView::blockHeight holds every set's Quaternion height");

// The rig's conversion constants, once a unit: `rotationSigns` the per-axis rotation direction every conversion
// applies, `toRadians` (pi / 180 on a degree rig, 1 on a radian one) takes a Linear group's Euler rows into their
// conversion, `toUnit` (180 / pi or 1) takes the Quaternion family's angles out of theirs.
struct JointConversion {
    tdm::rot_sign rotationSigns;
    float toRadians;
    float toUnit;
};

// One group of one unit, the one record it has: the `view` its kernels read, its slot lists (`columnSlots` its chunk's
// read list, `rowSlots` its write list or its rows in JointStorage::rowSlots (rowsOwned), a list its ports keep as a
// span read there too: the pointers a kernel call passes, so a call loads no table base), the values it composes
// (`numAdds` rows added, quadsOf's quads multiplied, each read off its rows: addedRowOf, quadOf) and a Linear group's
// first word of a one-lane listing's activeBits (`bitsOffset`, one bit per walked column). `numQuads` is a Quaternion
// group's alone (quadsOf reads a Linear group's off its view). A Quaternion group's rows are four per joint; `view.rotations` are
// a Linear group's on a quaternion rig, the joints whose Euler rows convert to a quad after the kernel. Its lengths are
// JointTypes' widths, which its compile refuses a group outgrowing; `bitsOffset` is under 1,024 where kept. `numPairs` is
// its record's mergedPairs, `view.numMergedPairs` those of them merged: all or none.
struct JointGroup {
    GroupView view;
    const Slot* columnSlots;
    const Slot* rowSlots;
    JointTypes::SizeType numAdds;
    JointTypes::SizeType numQuads;
    JointTypes::IndexType bitsOffset;
    JointGroupKind kind;
    std::uint8_t numPairs;
};

// The most pairs a group has: JointGroup's byte and GroupView's.
constexpr std::uint32_t kMaxMergedPairs = 0xFFu;

constexpr std::uint32_t kNoRead = 0xFFFFFFFFu;

// The read-list position of a pair's second read for walked column `c` of a group of `walked` walked columns, its last
// `numMergedPairs` merged; kNoRead for an unpaired column.
inline std::uint32_t secondReadOf(std::uint32_t walked, std::uint32_t numMergedPairs, std::uint32_t c) {
    return (c + numMergedPairs >= walked) ? c + numMergedPairs : kNoRead;
}

namespace format {

// A group as its compile lays it, what formGroups forms its JointGroup from: `valuesOffset` its first value in the one
// value array of the storage's two the storage type populates, `columns` its read list's, `mergedPairs` a Linear
// group's pairs, merged or not, at most half its columns and kMaxMergedPairs, none in a Quaternion group, its values
// holding one column a pair where they merge at `blockHeight`, `rotations` a Linear group's on a quaternion rig,
// `listsElements` 1 where the unit lists their elements, 0 otherwise.
struct CompiledJointGroup {
    JointTypes::OffsetType valuesOffset;
    JointTypes::SizeType rows;
    JointTypes::SizeType columns;
    JointTypes::SizeType rotations;
    JointTypes::SizeType blockHeight;
    JointGroupKind type;
    std::uint8_t listsElements;
    JointTypes::SizeType mergedPairs;
};

static_assert(sizeof(CompiledJointGroup) == 16ul, "every byte of a laid group is a member");

}  // namespace format

// The row, scratch and output alike, a group's added value `i` composes from: a Linear group's added rows lead its
// rows; a Quaternion group's (an Euler rig's) are each joint's x, y and z.
template<JointGroupKind Kind>
inline std::uint32_t addedRowOf(std::uint32_t i) {
    return (Kind == JointGroupKind::Linear) ? i : i + (i / 3u);
}

// A rotation's elements where it has rows of x, y and z.
constexpr std::uint8_t kEveryElement = 7u;

// The rows a rotation of `elements` has: one an element.
constexpr std::uint32_t rowsOf(std::uint32_t elements) {
    return (elements & 1u) + ((elements >> 1u) & 1u) + ((elements >> 2u) & 1u);
}

// The elements rotation `q` of a converting Linear group has rows of.
inline std::uint32_t elementsOf(const GroupView& view, std::uint32_t q) {
    return (view.rotationElements != nullptr) ? view.rotationElements[q] : kEveryElement;
}

// The Euler rows of a converting Linear group, behind its added ones.
inline std::uint32_t convertedRowsOf(const GroupView& view) {
    if (view.rotationElements == nullptr) {
        return 3u * view.rotations;
    }
    std::uint32_t converted = 0u;
    for (std::uint32_t q = 0u; q < view.rotations; ++q) {
        converted += rowsOf(view.rotationElements[q]);
    }
    return converted;
}

// A converted rotation's x slot: its w slot, which the group's write list states at the rows' end + q, less three, a
// quad's components being consecutive slots of its joint.
inline Slot quadSlotOf(const Slot* rowSlots, const GroupView& view, std::uint32_t q) {
    return static_cast<Slot>(rowSlots[view.region.rows.size + q] - 3u);
}

// The places of a converting Linear group's rotations in its rows and its write list, walked from rotation 0: a present
// element at its own row, from the group's first converted row on, a w at the rows' end + q, an absent element behind
// every w, in rotation, then element order.
class RotationPlaces {
public:
    explicit RotationPlaces(const GroupView& view) :
        rows{view.region.rows.size},
        present{rows - convertedRowsOf(view)},
        absent{rows + view.rotations} {
    }

    // Rotation `q`'s x, y, z and w into `places`, `elements` its present ones; each call the rotation after the last.
    void next(std::uint32_t q, std::uint32_t elements, std::uint32_t* places) {
        for (std::uint32_t e = 0u; e < 3u; ++e) {
            places[e] = (((elements >> e) & 1u) != 0u) ? present++ : absent++;
        }
        places[3] = rows + q;
    }

private:
    std::uint32_t rows;
    std::uint32_t present;
    std::uint32_t absent;
};

// The quads a group multiplies: a Linear group's rotations; a quaternion rig's Quaternion group's joints, none where an
// Euler rig's adds their three angles.
template<JointGroupKind Type>
inline std::uint32_t quadsOf(const JointGroup& group) {
    return (Type == JointGroupKind::Linear) ? std::uint32_t{group.view.rotations} : std::uint32_t{group.numQuads};
}

// A group's quad `q`: its scratch and its x slot. A Linear group's quads lie past its rows; a Quaternion group's
// (a quaternion rig's) are its joints, four rows each.
template<JointGroupKind Kind>
inline ScratchSlot quadOf(const Slot* rowSlots, const GroupView& view, std::uint32_t q) {
    return (Kind == JointGroupKind::Linear)
               ? ScratchSlot{static_cast<std::uint16_t>(view.region.rows.size + 4u * q), quadSlotOf(rowSlots, view, q)}
               : ScratchSlot{static_cast<std::uint16_t>(4u * q), rowSlots[4u * q]};
}

// Whether a group's rows are not its write list in order, so the unit holds their slots: an Euler rig's Quaternion
// group writes three angles a joint, its fourth row its x's. Every other group's rows read its write list.
inline bool rowsOwned(JointGroupKind type, bool quaternionRig) {
    return (type == JointGroupKind::Quaternion) && !quaternionRig;
}

// One deltaBlocks unit's kernel storage: built by the unit's compile, immutable afterwards, freed
// with the unit. Slots are per object, so one slot table serves every LOD the unit's chunks serve.
struct JointStorage {
    FloatArray values;          // the groups' weights in block form, end to end  [w00 w01 / w10 w11 / ...]
    Vector<JointGroup> groups;  // per group: its view, its lists and its slice of the tables below  [{view, columnSlots, ...}]
    // Per row of a group whose rows do not read its write list (rowsOwned), and per slot of a column, row or input list
    // its ports keep as a span: its slot  [203 46]
    Vector<Slot> rowSlots;
    Vector<std::uint8_t> rotationElements;  // per rotation of a group listing them: its elements, bit e for x, y, z  [7 4 7]

    explicit JointStorage(MemoryResource* memRes);
    // Its groups point into its own tables and its unit's lists: a copy's would point into the original's.
    JointStorage(const JointStorage&) = delete;
    JointStorage& operator=(const JointStorage&) = delete;

    std::size_t bytes() const;
};

// The rows a Linear group's last block pads to: none, its columns its rows apart. A walk's vector over a last block
// reads on past the block's column into the next column, the next group or the slack JointStorage::values ends with,
// its lanes dropped.
constexpr std::uint32_t kLinearPadTo = 1u;

inline std::uint32_t paddedRowsOf(std::uint32_t rows, std::uint32_t padTo) {
    return ((rows + padTo - 1u) / padTo) * padTo;
}

// A group's last block's column stride: the rows past its full blocks padded to `padTo` (the family's), 0 where none
// are. Every block height is a power of two.
inline std::uint32_t lastBlockStrideOf(std::uint32_t rows, std::uint32_t blockHeight, std::uint32_t padTo) {
    return paddedRowsOf(rows & (blockHeight - 1u), padTo);
}

// The rows a group's values hold a column: its full blocks', then its last block's stride.
inline std::uint32_t storedRowsOf(std::uint32_t rows, std::uint32_t blockHeight, std::uint32_t padTo) {
    return (rows & ~(blockHeight - 1u)) + lastBlockStrideOf(rows, blockHeight, padTo);
}

// `halfHeight` is the walk's half block, which a last block of no more rows walks as. The caller has checked that
// SizeType holds `columns`, `rows` and the end of the walk's last full block.
inline Region regionOf(std::uint32_t rows, std::uint32_t columns, std::uint32_t blockHeight, std::uint32_t halfHeight) {
    using SizeType = JointTypes::SizeType;
    Region region;
    region.columns = AlignedColumns{static_cast<SizeType>(columns),
                                    static_cast<SizeType>(columns - (columns % 4u)),
                                    static_cast<SizeType>(columns - (columns % 8u))};
    region.rows = PaddedBlockView<SizeType>{rows, paddedRowsOf(rows, halfHeight), blockHeight, halfHeight};
    return region;
}

// Row-major values reordered in place, a cycle of the order at a time: `placed` as long as the largest number of rows
// reordered, `displaced` as the widest row.
struct RowPermutation {
    Vector<std::uint8_t> placed;
    Vector<float> displaced;

    // Row r of `values` takes the row `order[r]` held; `order` is a permutation of its rows.
    void apply(ConstArrayView<std::uint16_t> order, ArrayView<float> values);
};

// A column ColumnPairs pairs with none.
constexpr std::uint16_t kNoPartner = 0xFFFFu;

// A Linear group's columns paired where two hold equal weights in every row, bit for bit: `order[k]` the column its
// compile lays at k, its unpaired columns first in their order, then each pair's first column, then
// each pair's second, the pairs ordered by their first column; `numMergedPairs` the pairs, at most kMaxMergedPairs. `form`
// pairs columns of one key (JointGroupSource::keyColumns), a column of three or more pairing with the next unpaired
// one and a column keyed 0 with none, and the group's confirmPairs unpairs those its values tell apart. `table` is
// twice the widest group's columns rounded up to a power of two, every other member as long as the widest group: the
// compile's, from its resource.
struct ColumnPairs {
    Vector<std::uint32_t> keys;
    Vector<std::uint16_t> partners;
    Vector<std::uint16_t> order;
    Vector<std::uint16_t> table;
    Vector<std::uint32_t> blockColumns;
    Vector<float> row;
    std::uint32_t numMergedPairs;

    // The pairs of `columns` columns by their `keys`, and their order where they pair any.
    void form(std::uint32_t columns);
    // The order of `columns` columns as their pairs stand.
    void layOrder(std::uint32_t columns);
    // `rowMajor`, as the group's read lays it, reduced in place to the laid order's first columns - numMergedPairs.
    void reduce(ArrayView<float> rowMajor, std::uint32_t rows, std::uint32_t columns);
};

// Whether a Linear group of `rows` x `columns` at `blockHeight` walks faster holding `numMergedPairs` pairs once: its
// columns gathered once a frame (kGatherCost a walked column, kSumCost a pair) against a walked column per half block
// (kColumnHalfBlockCost) of each pair; never below linear::kLanePanelRows rows, where the tile reads a merging group alone
// through a panel and a several-lane pool buffer could grow. The rig's bytes always fall: a pair's second column of
// values goes, its read stays.
bool mergePays(std::uint32_t rows, std::uint32_t columns, std::uint32_t numMergedPairs, std::uint32_t blockHeight);

// The Linear block height every instruction set lays, its narrowest: twice its 128-bit vector's lanes.
constexpr std::uint32_t kNarrowestLinearHeight = 8u;

static_assert((2u * kVectorWidths.scalar.lanes128 == kNarrowestLinearHeight) &&
                  (2u * kVectorWidths.sse.lanes128 == kNarrowestLinearHeight) &&
                  (2u * kVectorWidths.avx.lanes128 == kNarrowestLinearHeight) &&
                  (2u * kVectorWidths.avx512.lanes128 == kNarrowestLinearHeight) &&
                  (2u * kVectorWidths.neon.lanes128 == kNarrowestLinearHeight),
              "every set lays the narrowest Linear height");

// The pairs of the group `record` lays merged at its height: all where they pay there, else none; a record
// whose height the caller has bounded.
inline std::uint32_t mergedPairsOf(const format::CompiledJointGroup& record) {
    return ((record.mergedPairs != 0u) && mergePays(record.rows, record.columns, record.mergedPairs, record.blockHeight))
               ? std::uint32_t{record.mergedPairs}
               : 0u;
}

// The columns of values the group `record` lays holds: its read list's less its merged pairs.
inline std::uint32_t numWalkedColumnsOf(const format::CompiledJointGroup& record) {
    return std::uint32_t{record.columns} - mergedPairsOf(record);
}

}  // namespace rl5
