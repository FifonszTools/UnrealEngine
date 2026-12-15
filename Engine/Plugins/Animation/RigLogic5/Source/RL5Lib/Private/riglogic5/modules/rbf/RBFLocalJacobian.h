// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/modules/rbf/RBFSolveJacobian.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/Aliases.h"

#include <cstdint>

namespace rl5 {

// An entry a solver of the chunk in flight added for the unit output `output`, kept so a later solver of the chunk
// whose pose multiplier is that pose control chains it; `sequence` is its place among its solver's entries in the
// order added, assigned when they are merged.
struct RBFChainedEntry {
    std::uint32_t output;
    std::uint32_t column;
    std::uint32_t sequence;
    float value;
};

// The working memory of an RBF unit's derivative, sized at create for the unit's widest solver: a solver's input vector
// as the kernel gathers it, the Transform slots it was read from (`slots`, at most `slotLength` per solver) and the
// rows of the vector and of the output weights over those slots.
class RBFLocalJacobian : public LocalJacobian {
public:
    RBFLocalJacobian(const RBFComputeUnit& unit, MemoryResource* memRes);
    ~RBFLocalJacobian() override;

    rbf::SolveJacobian solve;
    Vector<float> inputs;       // [numInputs]
    Vector<Slot> slots;         // the solver in flight's Transform slots       [slotLength]
    Vector<double> inputRows;   // d(inputs[r])/d(slots[s])                      [numInputs x slotLength]
    Vector<double> weightRows;  // d(output weight of pose t)/d(slots[s])        [numPoses x slotLength]
    std::size_t slotLength;
    bool chains;                         // some pose multiplier of the unit is a pose control the unit writes
    Vector<std::uint32_t> chainedFirst;  // per unit output: where the entries of the solver that wrote it in the chunk
                                         // in flight start in `chained`
    Vector<RBFChainedEntry> chained;
};

}  // namespace rl5
