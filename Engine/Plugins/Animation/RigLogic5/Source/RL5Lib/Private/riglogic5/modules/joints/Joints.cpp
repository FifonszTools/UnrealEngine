// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/Joints.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointsComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* Joints::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<JointsComputeModule>{memRes}.newObject(config);
}

void Joints::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    PolyAllocator<JointsComputeModule>{memRes}.deleteObject(static_cast<JointsComputeModule*>(computeModule));
}

}  // namespace modules

}  // namespace rl5
