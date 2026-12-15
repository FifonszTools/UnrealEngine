// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"

#include <cstdint>

namespace rl5 {

// One slot a group's entries follow: a slot the group's chunk reads and no entry of it writes.
struct ConstraintsInput {
    AddressSpace addressSpace;  // Transform
    Slot slot;                  // 93
};

// One entry an entry adds after it ran over a block of inputs: the slope of a slot it wrote over an input of the block.
struct ConstraintsSlope {
    std::uint32_t row;    // 4: the written slot's place among the chunk's writes
    std::uint32_t input;  // 17: inputs[17] of the chunk
    Slot written;         // 16
};

// One entry solved again over a block: an entry some input of the block reaches, by its own paths or through the
// joints earlier entries of the chunk wrote, or one storing a slot an entry solved before it stored, so the slot holds
// its last entry's value for the entries reading it after, as the lane's does.
struct ConstraintsSolve {
    std::uint32_t entry;        // 2: the chunk's entry 2
    std::uint32_t slopesFirst;  // 40: slopes[40, 52)
    std::uint32_t numSlopes;    // 12
};

// A block of at most constraints::kSlopes consecutive inputs of a chunk, differentiated over in one pass of its
// solves, in the chunk's order. `joints` lists the unit joints whose locals are built again around it:
// first those holding an input of the block, then the joints its solves' entries write.
struct ConstraintsBlock {
    std::uint32_t solvesFirst;  // 6: solves[6, 8)
    std::uint32_t numSolves;    // 2
    std::uint32_t jointsFirst;  // 9: joints[9, 12)
    std::uint32_t numSeeded;    // 2: joints[9, 11) hold an input of the block
    std::uint32_t numJoints;    // 3
};

// A quaternion rotation a chunk stores, stated to the Differentiator as the slot's value.
struct ConstraintsQuad {
    std::uint32_t entry;  // 1: the chunk's entry 1
    std::uint32_t row;    // 7: the place of its x among the chunk's writes
    Slot first;           // 23: the slot of its x
};

struct ConstraintsChunkJacobian {
    std::uint32_t inputsFirst;  // 0: inputs[0, 31)
    std::uint32_t numInputs;    // 31
    std::uint32_t blocksFirst;  // 0: blocks[0, 3)
    std::uint32_t numBlocks;    // 3
    std::uint32_t quadsFirst;   // 0: quads[0, 2)
    std::uint32_t numQuads;     // 2
    bool answered;              // true: no aim of the chunk lists its own joint's translation
};

class ConstraintsLocalJacobian;
class RigInstance;

namespace constraints {

// One arm of the local Jacobian: the rows of group `group`'s chunk at the lane `lane`, from the values the instance holds.
using JacobianKernel = Result (*)(const RigInstance& instance,
                                  const ConstraintsComputeUnit& unit,
                                  std::uint32_t group,
                                  Lane lane,
                                  ConstraintsLocalJacobian* out);

JacobianKernel jacobianKernelPrecise();
JacobianKernel jacobianKernelFast();

}  // namespace constraints

// The arm the module's features resolved and what a chunk of the unit is differentiated through: the lane kernel's own
// solve run over constraints::DualLane, whose sixteen floats a slot `transforms` and `controls` hold for every slot up
// to the highest the unit names, and the structure of each group's entries, the group's chunk, the same at every
// value: the inputs an entry's translation and its rotation follow are decided from the unit
// alone. An input no entry follows is not listed.
class ConstraintsLocalJacobian : public LocalJacobian {
public:
    ConstraintsLocalJacobian(const ConstraintsComputeUnit& unit, constraints::JacobianKernel kernel_, MemoryResource* memRes);
    ~ConstraintsLocalJacobian() override;

    constraints::JacobianKernel kernel;
    AlignedVector<float> transforms;          // per Transform slot: value, slopes, mark  [0.5 | 1 0 .. 0 | 0]
    AlignedVector<float> controls;            // per Control slot, the same
    AlignedVector<float> scratch;             // the kernel's: a local per unit joint, then an entry's weights
    Vector<std::uint32_t> columns;            // per input of the chunk in flight: its place among the chunk's reads
    Vector<ConstraintsChunkJacobian> chunks;  // per group of the unit
    Vector<ConstraintsInput> inputs;
    Vector<ConstraintsBlock> blocks;
    Vector<ConstraintsSolve> solves;
    Vector<ConstraintsSlope> slopes;
    Vector<std::uint32_t> joints;
    Vector<ConstraintsQuad> quads;
};

}  // namespace rl5
