// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"

#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

// A PSD control's net: the weight times its clamped inputs, capped at one.
struct PSDNet {
    std::uint32_t offset;  // first of its inputs in the unit's inputIndices          [3]
    std::uint32_t size;    // how many inputs; none weighs zero, as RigLogic 4's rowless PSD  [2]
    float weight;          // the multipliers' product                                  [0.5]
};

static_assert((sizeof(PSDNet) == 12ul) && (alignof(PSDNet) == 4ul), "a PSDNet is laid in a unit's block as it is");

// One chunk: a range of the unit's nets over the first `numInputs` positions.
struct PSDChunk {
    std::uint32_t netsOffset;  // first net of the range in the unit's table      [0]
    std::uint32_t numNets;     // nets in the range                               [545]
    std::uint32_t numInputs;   // positions the range reads, from the first      [122]
};

static_assert((sizeof(PSDChunk) == 12ul) && (alignof(PSDChunk) == 4ul), "a PSDChunk is laid in a unit's block as it is");

// A PSD unit's tables, in the order of its block.
struct PSDCompiledTables {
    struct Lengths {
        std::uint32_t nets;          // of nets and outputSlots   [2]
        std::uint32_t chunks;        //                           [1]
        std::uint32_t inputs;        // of inputSlots             [2]
        std::uint32_t inputIndices;  //                           [3]
    };

    static PSDCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    ArrayView<PSDNet> nets;                 // the Source's nets                                      [{0,2,1} {2,0,0}]
    ArrayView<PSDChunk> chunks;             // per run of served LODs holding the same nets             [{0, 2, 2}]
    ArrayView<Slot> inputSlots;             // per position: the input control's slot      (address)   [17 42]
    ArrayView<Slot> outputSlots;            // per net: its PSD control's slot             (address)   [120 121]
    ArrayView<std::uint16_t> inputIndices;  // per net input: the position it names        (identity)  [0 1 ...]
};

static_assert((sizeof(PSDCompiledTables::Lengths) == 16ul) && (alignof(PSDCompiledTables::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are");

// One DNA3 psdControlIdTable unit, its tables built by compile and immutable afterwards: a chunk per span of LODs of
// its chunk's set holding the same nets.
class PSDComputeUnit : public ComputeUnit, public UnitTables<PSDCompiledTables> {
public:
    explicit PSDComputeUnit(MemoryResource* memRes_);
    ~PSDComputeUnit() override;

    // A dispatch's pool buffer: one lane's clamped inputs by position, then on a line of its own where a vector fits the
    // lanes a vector's lanes of them.
    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;  // the unit's, for its tables and its compile's scratch
    n2io::UnitId unit;       // the DNA3 unit, the compilation's LOD                  [3]
    LaneTiling tiling;       // the module's lane kernel's, what sizes the pool buffer
    std::uint32_t numLODs;   //                                                         [4]
};

}  // namespace rl5
