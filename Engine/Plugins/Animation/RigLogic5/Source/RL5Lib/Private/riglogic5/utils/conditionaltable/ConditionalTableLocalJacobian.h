// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"

#include <cstddef>

namespace rl5 {

// What a conditional table's derivative works in.
class ConditionalTableLocalJacobian : public LocalJacobian {
public:
    ConditionalTableLocalJacobian(std::size_t numOutputs, MemoryResource* memRes);
    ~ConditionalTableLocalJacobian() override;

    // Per table output under ClampSlope::Zero: the entries the reading takes, as the kernel sums them  [0.5 1.25]
    Vector<float> sums;
};

// The table's local Jacobian at one lane's values, the rows walked as the one-lane kernel walks them over the bands as
// `out`'s BandEnd reads them: a row taken adds its slope from its input onto its output, a row not taken a zero, and so
// does a row of an output whose sum the clamp holds under ClampSlope::Zero. The read list is the table's inputs and
// the write list its outputs, every one stored, both in table order.
Result differentiateLane(const ConditionalTable& table,
                         const float* inputs,
                         const Slot* inputSlots,
                         Lane laneStride,
                         Lane lane,
                         ConditionalTableLocalJacobian* out);

}  // namespace rl5
