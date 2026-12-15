// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/twistswing/TwistSwingSource.h"

#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <n2io/Unit.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

template<typename TWeight>
TwistSwingSource<TWeight>::TwistSwingSource(MemoryResource* memRes) :
    entries{memRes},
    weights{memRes} {
}

// n2io lengths are 64-bit where size_t may not be: the casts are needed on one platform and useless on another.
N2IO_IGNORE_USELESS_CAST_PUSH

template<typename TWeight>
Result TwistSwingSource<TWeight>::read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit) {
    constexpr UnitType kTables[] = {TwistSwingTable<TWeight>::unitType, dna3::units::jointIdTable};
    dna3::LODSet set{};
    if (!resident.sets().setOf(unit, &set) || !holdsALOD(set)) {
        return Status::Ok;
    }
    if (!resident.unitsReadable(kTables, unit)) {
        return Status::NotResident;
    }
    const n2io::Unit table = fragment.unit(TwistSwingTable<TWeight>::unitType, unit);
    if (!table || (table.status() != n2io::UnitStatus::Ready)) {
        return Status::Ok;
    }
    const auto view = TwistSwingTable<TWeight>::view(fragment, unit);
    const auto ids = view.ids();
    const auto axes = view.axes();
    const auto forms = view.forms();
    const auto inputs = view.inputJointIds();
    const auto outputs = view.outputJointIds();
    const auto rows = view.blendWeights();
    const n2io::LengthType numIds = ids.length();
    if ((axes.length() < numIds) || (forms.length() < numIds) || (inputs.length() < numIds) || (outputs.length() < numIds) ||
        (rows.length() < numIds)) {
        return Status::ModuleRefused;
    }
    for (n2io::LengthType s = 0u; s < numIds; ++s) {
        if (rows[s].length() < outputs[s].length()) {
            return Status::ModuleRefused;
        }
    }
    entries.reserve(static_cast<std::size_t>(numIds));
    weights.reserve(static_cast<std::size_t>(numIds));
    for (n2io::LengthType s = 0u; s < numIds; ++s) {
        TwistSwingEntrySource entry{};
        entry.driver = (inputs[s].length() != 0u) ? inputs[s][0] : PersistentId{};
        entry.outputs = outputs[s];
        entry.axis = axes[s];
        entry.form = forms[s];
        entries.push_back(entry);
        weights.push_back(rows[s]);
    }
    return Status::Ok;
}

N2IO_IGNORE_USELESS_CAST_POP

template struct TwistSwingSource<dna3::TwistWeight>;
template struct TwistSwingSource<float>;

}  // namespace rl5
