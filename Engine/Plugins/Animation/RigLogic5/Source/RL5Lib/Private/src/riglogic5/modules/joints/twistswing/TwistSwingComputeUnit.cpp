// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"

#include "riglogic5/modules/joints/twistswing/TwistSwingSource.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

template<typename TWeight>
TwistSwingCompiledTables<TWeight> TwistSwingCompiledTables<TWeight>::layOut(const Lengths& lengths, BlockLayout* layout) {
    TwistSwingCompiledTables tables{};
    tables.entries = layout->place<TwistSwingEntry>(lengths.entries);
    tables.weights = layout->place<TWeight>(lengths.weights);
    tables.slots = layout->place<Slot>(lengths.slots);
    return tables;
}

template<typename TWeight>
bool TwistSwingCompiledTables<TWeight>::bounded(std::uint32_t span) const {
    if (entries.size() == 0ul) {
        return false;
    }
    // Each sum holds 32 bits before its term and its term at most 64 bits less 2^32: none wraps.
    std::uint64_t slot = 0u;
    std::uint64_t weight = 0u;
    for (const TwistSwingEntry& entry : entries) {
        const std::uint64_t outputs = entry.numOutputs;
        if (!TwistSwingTable<TWeight>::admits(entry.axis) || (entry.padding[0] != 0u) || (entry.padding[1] != 0u) ||
            (outputs == 0u) || (entry.driverSlots != slot) || (entry.outputSlots != slot + span) ||
            (entry.outputsFirst != weight)) {
            return false;
        }
        slot += std::uint64_t{span} * (outputs + 1u);
        weight += outputs;
        if ((slot > slots.size()) || (weight > weights.size())) {
            return false;
        }
    }
    return (slot == slots.size()) && (weight == weights.size());
}

template struct TwistSwingCompiledTables<dna3::TwistWeight>;
template struct TwistSwingCompiledTables<float>;

TwistSwingComputeUnit::TwistSwingComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    rotationType{},
    numLODs{},
    rotationSpan{},
    convention{},
    angleScale{1.0f},
    unitScale{1.0f},
    kernels{} {
}

TwistSwingComputeUnit::~TwistSwingComputeUnit() = default;

TwistComputeUnit::TwistComputeUnit(MemoryResource* memRes_) :
    TwistSwingComputeUnit{memRes_} {
}

TwistComputeUnit::~TwistComputeUnit() {
    release(memRes);
}

SwingComputeUnit::SwingComputeUnit(MemoryResource* memRes_) :
    TwistSwingComputeUnit{memRes_} {
}

SwingComputeUnit::~SwingComputeUnit() {
    release(memRes);
}

}  // namespace rl5
