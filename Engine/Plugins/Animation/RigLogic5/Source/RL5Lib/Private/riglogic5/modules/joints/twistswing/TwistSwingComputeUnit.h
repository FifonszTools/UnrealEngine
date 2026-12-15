// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingKernels.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/EulerConvention.h"

#include <n2io/TypeDefs.h>

#include <algorithm>
#include <cstdint>

namespace rl5 {

// One twist or swing entry as the kernel reads it: the driver joint's rotation slots and each output
// joint's, `rotationSpan` apiece, in the unit's `slots`, the weights parallel to the outputs in the
// unit's `weights`. Slots are per object, so one record serves every LOD chunk the entry is active at.
// Written member by member into its zeroed block, `padding` left zero.
struct TwistSwingEntry {
    dna3::TwistAxis axis;        // X
    dna3::BlendType form;        // CounterRotation
    std::uint8_t padding[2];     // 0
    std::uint32_t driverSlots;   // 0: slots[0, 3) the driver's Euler triple (four under quaternions)
    std::uint32_t outputSlots;   // 3: slots[3, 3 + 3 x numOutputs) the outputs' triples back to back
    std::uint32_t outputsFirst;  // 0: weights[0, numOutputs) the outputs' weights
    std::uint32_t numOutputs;    // 1
};

static_assert((sizeof(TwistSwingEntry) == 20ul) && (alignof(TwistSwingEntry) == 4ul) &&
                  (sizeof(dna3::TwistAxis) + sizeof(dna3::BlendType) + sizeof(TwistSwingEntry::padding) +
                       4ul * sizeof(std::uint32_t) ==
                   sizeof(TwistSwingEntry)),
              "a TwistSwingEntry is laid in a unit's block as it is, every byte a member's");

// The entries [entriesFirst, +numEntries) of the unit, run in ordinal order: one chunk's, or those
// of chunks one dispatch evaluates.
struct TwistSwingChunk {
    std::uint32_t entriesFirst;  // 0: entries[0, 8) are these eight entries
    std::uint32_t numEntries;    // 8
};

// A twistIdTable or swingIdTable unit's tables, in the order of its block; the two differ in their weight alone.
template<typename TWeight>
struct TwistSwingCompiledTables {
    struct Lengths {
        std::uint32_t entries;  // [8]
        std::uint32_t weights;  // of the entries' outputs     [8]
        std::uint32_t slots;    // [48]
    };

    static TwistSwingCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    // The chunks the unit declares: its Prepare chunk and one per entry behind it; none where it holds no entry.
    std::uint32_t numChunks() const {
        const auto numEntries = static_cast<std::uint32_t>(entries.size());
        return (numEntries == 0u) ? 0u : numEntries + 1u;
    }

    // Whether every index a kernel forms lies in the tables as a compile lays them, `span` slots a rotation: at least
    // one entry; each entry's axis one its compile admits, its padding zero, at least one output, its driver span and
    // then its outputs' spans contiguous from slot 0 to the slots' length, its weights the running sum of the outputs to
    // the weights' length. The form is not read: a kernel compares it and indexes nothing by it, as a compile copies any
    // value.
    bool bounded(std::uint32_t span) const;

    // The entries of the chunks [begin, end), `end` at least 1 and at most numChunks(): chunk k > 0 is entry k - 1.
    TwistSwingChunk entriesOf(std::uint32_t begin, std::uint32_t end) const {
        const std::uint32_t first = std::max(begin, 1u) - 1u;
        return TwistSwingChunk{first, end - 1u - first};
    }

    ArrayView<TwistSwingEntry> entries;  // in ordinal order
    ArrayView<TWeight> weights;          // per output                                            (identity)
    ArrayView<Slot> slots;               // per entry the driver's span, then its outputs' spans  (address)
};

static_assert((sizeof(TwistSwingCompiledTables<float>::Lengths) == 12ul) &&
                  (alignof(TwistSwingCompiledTables<float>::Lengths) == 4ul) && (alignof(dna3::TwistWeight) == 4ul) &&
                  (alignof(Slot) == 2ul),
              "Lengths are laid in a unit's block as they are, the arrays behind them at four, the slots last at two");

// A twist's weight per sign of the twist angle.
using TwistCompiledTables = TwistSwingCompiledTables<dna3::TwistWeight>;
// A swing's one weight: the swing angle has no sign.
using SwingCompiledTables = TwistSwingCompiledTables<float>;

extern template struct TwistSwingCompiledTables<dna3::TwistWeight>;
extern template struct TwistSwingCompiledTables<float>;

// One DNA3 twistIdTable or swingIdTable unit: its entries, built by compile and immutable afterwards. The unit
// declares, once for every LOD its chunk's set holds, a Prepare chunk, which lists the lanes at the LOD, and a chunk per
// entry behind it. Its tables are the subclass's block.
class TwistSwingComputeUnit : public ComputeUnit {
public:
    explicit TwistSwingComputeUnit(MemoryResource* memRes_);
    ~TwistSwingComputeUnit() override;

    MemoryResource* memRes;      // the unit's, for its tables and its compile's scratch
    n2io::UnitId unit;           // 2: the DNA3 unit, the LOD it is compiled at, serving LODs 0..2
    RotationType rotationType;   // EulerAngles: what the Transform space holds
    std::uint16_t numLODs;       // 3
    std::uint32_t rotationSpan;  // 3: rotation slots per joint, 4 under quaternions
    EulerConvention convention;  // the rig's sequence, signs and unit
    float angleScale;            // 0.017453: a stored angle to radians, 1 under radians
    float unitScale;             // 57.296: radians to the stored unit
    TwistSwingKernels kernels;   // kernelsAVXPrecise(EulerAngles, xyz): the module's over the rig's rotation family and sequence
};

class TwistComputeUnit : public TwistSwingComputeUnit, public UnitTables<TwistCompiledTables> {
public:
    using Weight = dna3::TwistWeight;

    explicit TwistComputeUnit(MemoryResource* memRes_);
    ~TwistComputeUnit() override;
};

class SwingComputeUnit : public TwistSwingComputeUnit, public UnitTables<SwingCompiledTables> {
public:
    using Weight = float;

    explicit SwingComputeUnit(MemoryResource* memRes_);
    ~SwingComputeUnit() override;
};

}  // namespace rl5
