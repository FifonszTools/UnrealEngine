// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <dna3/views/AnimatedMapMappings.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

static_assert(sizeof(dna3::AnimatedMapMapping) == 2ul * sizeof(PersistentId) + 4ul * sizeof(float),
              "AnimatedMapsSource reads every field of the mapping record, the unit's one column");

// One animatedMapMappings unit's mapping rows in authored order with a band authored in reverse
// swapped, as RigLogic 4 reads it, over the unit's distinct controls and maps.
struct AnimatedMapsSource {
    PortObjects inputs;         // the distinct controls read, `positions[row]` the row's table input
    PortObjects outputs;        // the distinct maps written, `positions[row]` the row's table output
    Vector<float> fromValues;   // per row, the band's lower bound after the swap: {0.0, 0.2}
    Vector<float> toValues;     // per row, the band's upper bound: {1.0, 0.8}
    Vector<float> slopeValues;  // per row: {1.0, 0.5}
    Vector<float> cutValues;    // per row: {0.0, 0.1}

    explicit AnimatedMapsSource(MemoryResource* memRes);

    // NotResident while a unit of the type or an id table at `unit` is listed and not loaded.
    Result read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit);
};

}  // namespace rl5
