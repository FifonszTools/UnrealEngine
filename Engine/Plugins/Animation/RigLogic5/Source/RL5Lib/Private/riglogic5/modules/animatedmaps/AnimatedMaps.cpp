// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/AnimatedMaps.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* AnimatedMaps::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<AnimatedMapsModule>{memRes}.newObject(config, memRes);
}

void AnimatedMaps::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    PolyAllocator<AnimatedMapsModule>{memRes}.deleteObject(static_cast<AnimatedMapsModule*>(computeModule));
}

}  // namespace modules

}  // namespace rl5
