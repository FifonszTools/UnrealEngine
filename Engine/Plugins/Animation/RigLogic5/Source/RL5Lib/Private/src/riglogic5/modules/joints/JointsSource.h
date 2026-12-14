// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/riglogic/Compilation.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <n2io/TypeDefs.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

// `length` columns of a part consecutive in the block and in the group, from these two on.
struct ColumnSpan {
    std::uint32_t blockColumn;
    std::uint32_t groupColumn;
    std::uint32_t length;
};

constexpr std::uint32_t kBlockColumnMask = 0xFFFFu;
constexpr std::uint32_t kGroupColumnShift = 16u;

// The rows of one kind of one delta group, pruned, or of the Linear groups fused into one kernel group:
// `controls` the kept columns in authored order (a fused group's in first-appearance order over its
// members). A Linear group's rows are (`joints[r]`, `attributes[r]`); a Quaternion group's are four per joint
// of `joints` (x, y, z, w, in first-appearance order), `attributes` empty. `group` is the delta group table
// slot of the group the first rows came from. The values stay in the unit's blocks: `places` names, per block
// the rows came from and in row order, the block, its count of rows and of columns here, each of those columns
// as its column of the block (low half) and of the group (high half), then each row's row of the block
// (kNoBlockRow for a quaternion component the block has no row of).
struct JointGroupSource {
    JointGroupKind kind;
    std::uint32_t group;
    Vector<PersistentId> controls;
    Vector<PersistentId> joints;
    Vector<JointAttribute> attributes;
    Vector<std::uint32_t> places;

    explicit JointGroupSource(MemoryResource* memRes);

    std::uint32_t rows() const;
    // A column's place: its column of the block and of the group.
    static std::uint32_t columnPlace(std::size_t blockColumn, std::size_t groupColumn) {
        return static_cast<std::uint32_t>((groupColumn << kGroupColumnShift) | blockColumn);
    }
    // `places` made one block's `partRows` rows and `partColumns` columns, every row kNoBlockRow: returns the
    // column places, to be written, the row places standing behind them.
    std::uint32_t* placePart(std::size_t block, std::size_t partRows, std::size_t partColumns);
    // `member`'s places behind this group's, the member's column c now this group's `columns[c]`.
    void appendPlaces(const JointGroupSource& member, ConstArrayView<std::size_t> columns);
    // The group's values out of `fragment`, the one read and its `unit` still loaded, row-major over `controls`
    // into `rowMajor`, rows() by controls.size() long; a Quaternion record zero in all four is the identity (w = 1).
    // `spans` (not null) is the read's scratch, a part's columns as spans, for the caller to keep across groups.
    void readValues(const Fragment& fragment, n2io::UnitId unit, ArrayView<float> rowMajor, Vector<ColumnSpan>* spans) const;
    // Per column into `keys` (controls.size() long) a key of the parts it is in and its value at each part's first row
    // with a block row: equal columns key alike where they share their parts, a column in no part keys 0.
    void keyColumns(const Fragment& fragment, n2io::UnitId unit, ArrayView<std::uint32_t> keys) const;
    // A Linear group's `pairs` (not null), as ColumnPairs::form left them, unpaired where the values readValues reads
    // differ in a row, bit for bit, and laid in order again: each part's rows read for its paired columns alone.
    void confirmPairs(const Fragment& fragment, n2io::UnitId unit, ColumnPairs* pairs) const;
    // A Linear group's pairs, `pairs` (not null) holding their laid order: those its columns key and confirm where pairs
    // pay at kNarrowestLinearHeight, 0 where none do; a function of the group alone, so a group laid at any height holds
    // the pairs and the read list every set's compile gives it, its values merging them where they pay at that height.
    std::uint32_t pairColumns(const Fragment& fragment, n2io::UnitId unit, ColumnPairs* pairs) const;
    // `controls` and the column places in `order`, its column order[k] now column k: `readList` (not null) the call's
    // scratch, `positions` (controls.size() long) its scratch of each column's place in `order`.
    void layColumns(ConstArrayView<std::uint16_t> order, Vector<PersistentId>* readList, ArrayView<std::uint16_t> positions);
};

constexpr std::uint32_t kNoBlockRow = 0xFFFFFFFFu;
constexpr std::uint32_t kNoBlockColumn = 0xFFFFFFFFu;

class ComputeUnit;

// The fragment's deltaGroupIdTable unit as a deltaBlocks compile reads it: its ids ascending and, parallel, the slot
// the table holds each at (the lowest, where an id repeats).
struct DeltaGroupUnit {
    struct Lengths {
        std::size_t groups;
    };

    ArrayView<PersistentId> ids;
    ArrayView<std::uint32_t> slots;

    static DeltaGroupUnit layOut(const Lengths& lengths, BlockLayout* layout);

    // n2io::kInvalidSlot where the table holds no group `id`.
    n2io::LengthType slotOf(PersistentId id) const;
    std::size_t bytes() const;
};

// Captures into `groups`, which holds nothing yet, the fragment's deltaGroupIdTable unit.
void readDeltaGroups(const Fragment& fragment, Captured<DeltaGroupUnit>* groups, MemoryResource* memRes);

// The share of a fused Linear group's values that none of its members authored, at most, in percent. Linear
// groups of one unit with no joint in common fuse into one kernel group (rows concatenated, columns the
// union, a row's weight zero in a column its own group lacks) while the fused group's zero share stays within
// the cap; the pair with the smallest share fuses first, ties to the earliest pair, until no pair qualifies.
// For finite controls a zero weight adds an exact +0 to its row's sum (every accumulator starts at +0, and
// +0 + -0 is +0 under round-to-nearest), so a fused row's value is its own products summed in another
// order: the summation-order class every Transform comparison declares, never a new value. A non-finite
// control (0 x Inf is NaN) poisons every row of the fused group where unfused it poisoned the rows of the
// groups listing it alone, authored zeros included. Quaternion groups
// blend per joint and never fuse. A Source reads one deltaBlocks unit, so fusion never crosses a unit or
// a fragment: a coarser unit's groups and a finer unit's stream apart whatever their columns. Worked
// example, two six-row groups A and B:
//   A over {c0 .. c8}, B over {c0 .. c7, c9}: fused 12 rows x 10 columns, A's rows zero in c9 and B's in c8,
//   12 of 120 values = 10%: fused.
//   A over {c0 c1 c2}, B over {c0 c1 c3}: 12 rows x 4 columns, 12 of 48 values = 25%: apart.
constexpr std::uint64_t kFusedZeroSharePercent = 10u;

// All ones stand for none: no position, no row, no next member.
constexpr std::size_t kNoSourceIndex = ~std::size_t{};

// Whether a x b <= limit, decided without forming a product that can wrap.
constexpr bool productFits(std::size_t a, std::size_t b, std::size_t limit) {
    return (b == 0ul) || (a <= limit / b);
}

// The most Linear groups fuseLinearGroups takes, capping its time (between the square and the cube of their number)
// and its id bits at a compile from source; the largest rig measured hands it 82.
constexpr std::size_t kMaxNumLinearGroups = 4096u;

// The Linear groups fused under kFusedZeroSharePercent, in the order of their first members; every other group as
// it was. The fused groups are allocated on `memRes`, which must outlive them. The scratch on `memRes` holds per group
// its counts, per Linear group the bits of its ids over the unit's distinct ones (at most kMaxNumLinearGroups x d / 8
// bytes over d distinct controls, and as many over d distinct joints), and nothing per pair of groups: the pairs number
// the groups squared. A Linear group is what JointsSource::read makes of one delta block of the unit: the block's rows
// that are not quaternion rows, where any is kept.
// Refused, `groups` untouched (ModuleRefused): more Linear groups than kMaxNumLinearGroups, ahead of any allocation;
// Linear groups whose bits, Linear groups x 64-bit words of their distinct controls or joints, are more than a Vector
// holds.
Result fuseLinearGroups(Vector<JointGroupSource>* groups, bool quaternionRig, MemoryResource* memRes);

// A compile's Singleton unit (`CompileContext::singleton`), null where it holds none, and the representation the
// compilation that made it stated.
struct PublishedSingleton {
    const ComputeUnit* unit;
    UnitRepresentation representation;
};

// One deltaBlocks unit's delta blocks, each split by kind and pruned by the Configuration's thresholds:
// a row whose deltas all stay within its attribute's threshold goes (a quaternion joint's four rows
// together, judged by its x, y and z), then every column no kept row exceeds its threshold in; the Linear
// groups then fused under kFusedZeroSharePercent. The pruned group remains DNA3Algo's to produce (dna3-xbm).
// Refused: more columns or rows than the kernels' uint16 tables index, more blocks or rows of a block than a
// place names (ModuleRefused). No other unit is read: what the fragment's units may hold of one joint's rotation
// between them is dna3algo's to judge (DeltaGroupComponentRowsSplit), and whatever another unit writes on a joint
// composes as a co-writer's. `unit` is the unit read, the one whose blocks the groups' places name. A block without
// columns or rows carries nothing, whatever group it names, and refuses nothing. A block's group
// slot is what the fragment's Joints Singleton unit `singleton` holds of the delta group table: with none, NotResident
// where the fragment lists a deltaGroupIdTable unit (the Singleton unit is published first) and no group where it lists
// none. A resident Singleton unit that holds no table where the fragment lists one, and a restored one that lacks the group
// of a block of rows (a cook that does not match the source), are refused (ModuleRefused, deltaGroupIdTable): it brings no
// group while it stands. A group a Singleton unit compiled from source lacks is told by the fragment's own deltaGroupIdTable
// unit, the one verdict whatever its residency: listed and not Ready, the read waits on it (NotResident, deltaGroupIdTable);
// Ready and holding the group (added since that unit's compile), refused as above; Ready without it, or not listed, the group is
// another fragment's, or none's, and its block carries nothing.
struct JointsSource {
    Vector<JointGroupSource> groups;
    n2io::UnitId unit;
    tdm::rot_seq rotationSequence;
    tdm::rot_sign rotationSigns;
    dna3::RotationMeasure rotationMeasure;

    explicit JointsSource(MemoryResource* memRes);

    Result read(const Fragment& fragment, PublishedSingleton singleton, n2io::UnitId unitId, const Configuration& config);
};

}  // namespace rl5
