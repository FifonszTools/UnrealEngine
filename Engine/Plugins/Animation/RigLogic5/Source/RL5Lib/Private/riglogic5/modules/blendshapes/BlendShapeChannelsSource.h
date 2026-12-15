// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

// One blendShapeChannelIdTable unit's driven channels in slot order, a row per channel whose controlIds
// cell names a control: the control read and the channel written as ids, the compile resolving them to
// ports; AnimatedMapsSource resolves in read because its clamp ownership needs the positions. A null
// cell is an undriven channel and gives no row.
struct BlendShapeChannelsSource {
    Vector<PersistentId> inputs;
    Vector<PersistentId> outputs;

    explicit BlendShapeChannelsSource(MemoryResource* memRes);

    // NotResident while the unit of the type at `unit` is listed and not loaded, or, where the unit drives a
    // channel, a control id table at `unit`.
    Result read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit);
};

}  // namespace rl5
