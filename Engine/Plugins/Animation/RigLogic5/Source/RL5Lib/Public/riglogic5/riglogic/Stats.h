// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"

#include <cstdint>

namespace rl5 {

struct Stats {
    InstructionSet instructionSet;
    FloatingPointType floatingPointType;
    FloatingPointModel floatingPointModel;
    std::uint32_t numLODs;
    std::uint32_t numUnits;
    std::uint32_t numSteps;
    // The LODs whose plans the link that made the rig's plans ordered: one that comes to have a plan, whose steps
    // change or whose stages move (`schedule`); a LOD that keeps its steps keeps its order.
    std::uint32_t numOrderedLODs;
    std::uint32_t numControlSlots;
    std::uint32_t numTransformSlots;
    std::uint32_t numBlendShapeWeightSlots;
    std::uint32_t numAnimatedMapSlots;
    std::uint32_t numMaskSlots;
    std::uint32_t numIntermediateSlots;
    std::uint32_t numLanes;
    // Of the units the rig holds now (`numUnits`), by what the compile that made each states
    // (`Compilation::representation`, `Compilation::status`): those restored from their compiled unit, and of them
    // those restored from a listing their module states Adapted (laid again or widened); those compiled from source
    // behind a refused compiled form or restore (Source, any status but Ok and BlockLayout), and of them those behind
    // bytes no cook of this build writes, or a restore the rig refused (Damaged), the others behind a form that states a
    // build, configuration or source not the rig's; those compiled from source whose compiled unit is laid at a block
    // layout their module's restore does not lay again (Source, BlockLayout). The rest, `numUnits` less numRestoredUnits,
    // numRefusedUnits and numBlockLayoutUnits, compiled from source with no compiled unit refused.
    std::uint32_t numRestoredUnits;
    std::uint32_t numRefusedUnits;
    std::uint32_t numDamagedUnits;
    std::uint32_t numAdaptedUnits;
    std::uint32_t numBlockLayoutUnits;
};

}  // namespace rl5
