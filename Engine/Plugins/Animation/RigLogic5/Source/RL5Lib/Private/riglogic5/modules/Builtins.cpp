// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/Modules.h"

#include "riglogic5/modules/AnimatedMaps.h"
#include "riglogic5/modules/BlendShapeChannels.h"
#include "riglogic5/modules/Constraints.h"
#include "riglogic5/modules/GUIToRaw.h"
#include "riglogic5/modules/Joints.h"
#include "riglogic5/modules/ML.h"
#include "riglogic5/modules/PSD.h"
#include "riglogic5/modules/RBF.h"
#include "riglogic5/modules/Swing.h"
#include "riglogic5/modules/Twist.h"

namespace rl5 {

namespace {

struct Triple {
    UnitType unitType;
    ComputeModuleCreator create;
    ComputeModuleDestroyer destroy;
};

// Table order is the plan's tie-break order among independent steps.
const Triple kBuiltIns[] = {
    {modules::GUIToRaw::unitType(), modules::GUIToRaw::create, modules::GUIToRaw::destroy},
    {modules::PSD::unitType(), modules::PSD::create, modules::PSD::destroy},
    {modules::ML::unitType(), modules::ML::create, modules::ML::destroy},
    {modules::RBF::unitType(), modules::RBF::create, modules::RBF::destroy},
    {modules::Joints::unitType(), modules::Joints::create, modules::Joints::destroy},
    {modules::Twist::unitType(), modules::Twist::create, modules::Twist::destroy},
    {modules::Swing::unitType(), modules::Swing::create, modules::Swing::destroy},
    {modules::Constraints::unitType(), modules::Constraints::create, modules::Constraints::destroy},
    {modules::BlendShapeChannels::unitType(), modules::BlendShapeChannels::create, modules::BlendShapeChannels::destroy},
    {modules::AnimatedMaps::unitType(), modules::AnimatedMaps::create, modules::AnimatedMaps::destroy},
};

}  // namespace

Modules* Modules::builtins(MemoryResource* memRes) {
    Modules* instance = create(memRes);
    if (instance == nullptr) {
        return nullptr;
    }
    for (const Triple& triple : kBuiltIns) {
        instance->add(triple.unitType, kCPUBackend, triple.create, triple.destroy);
    }
    return instance;
}

}  // namespace rl5
