// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/animatedmaps/AnimatedMapsSource.h"

#include <dna3/DNA.h>
#include <dna3/Views.h>

#include <cstdint>

namespace rl5 {

AnimatedMapsSource::AnimatedMapsSource(MemoryResource* memRes) :
    inputs{memRes},
    outputs{memRes},
    fromValues{memRes},
    toValues{memRes},
    slopeValues{memRes},
    cutValues{memRes} {
}

Result AnimatedMapsSource::read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit) {
    constexpr UnitType kTables[] = {dna3::units::animatedMapMapping, dna3::units::animatedMapIdTable};
    if (!resident.unitsReadable(kTables, unit) || !resident.unitsReadable(kBehaviorInputTables, unit)) {
        return Status::NotResident;
    }
    inputs.trackBehaviorInputs(fragment, resident, unit);
    outputs.track(fragment, resident, dna3::objects::AnimatedMap, unit);
    const auto rows = fragment.animatedMapMappings(unit).mappings();
    for (n2io::LengthType i = 0u; i < rows.length(); ++i) {
        const dna3::AnimatedMapMapping& mapping = rows[i];
        inputs.add(mapping.controlId);
        outputs.add(mapping.animatedMapId);
        const bool reversed = mapping.fromValue > mapping.toValue;
        fromValues.push_back(reversed ? mapping.toValue : mapping.fromValue);
        toValues.push_back(reversed ? mapping.fromValue : mapping.toValue);
        slopeValues.push_back(mapping.slope);
        cutValues.push_back(mapping.cut);
    }
    return Status::Ok;
}

}  // namespace rl5
