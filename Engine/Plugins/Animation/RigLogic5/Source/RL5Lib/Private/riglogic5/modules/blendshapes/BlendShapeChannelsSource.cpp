// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/blendshapes/BlendShapeChannelsSource.h"

#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <dna3/DNA.h>
#include <dna3/Views.h>

#include <algorithm>
#include <cstdint>

namespace rl5 {

BlendShapeChannelsSource::BlendShapeChannelsSource(MemoryResource* memRes) :
    inputs{memRes},
    outputs{memRes} {
}

Result BlendShapeChannelsSource::read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit) {
    constexpr UnitType kTables[] = {dna3::units::blendShapeChannelIdTable};
    if (!resident.unitsReadable(kTables, unit)) {
        return Status::NotResident;
    }
    // An id with no unit of the type: no rows.
    if (!fragment.unit(dna3::units::blendShapeChannelIdTable, unit)) {
        return Status::Ok;
    }
    const auto channels = fragment.blendShapeChannels(unit);
    const auto ids = channels.ids();
    const auto controlIds = channels.controlIds();
    // Memory safety: a table stored without the column, or with a shorter one, drives no channel past it.
    const n2io::LengthType length = std::min(ids.length(), controlIds.length());
    for (n2io::LengthType slot = 0u; slot < length; ++slot) {
        if (controlIds[slot] == PersistentId{}) {
            continue;
        }
        inputs.push_back(controlIds[slot]);
        outputs.push_back(ids[slot]);
    }
    // A unit driving no channel reads no control and asks for no control id table.
    if (!inputs.empty() && !resident.unitsReadable(kBehaviorInputTables, unit)) {
        inputs.clear();
        outputs.clear();
        return Status::NotResident;
    }
    return Status::Ok;
}

}  // namespace rl5
