// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/BlendShapeChannels.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* BlendShapeChannels::create(const Configuration& /*unused*/, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<BlendShapeChannelsModule>{memRes}.newObject();
}

void BlendShapeChannels::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    PolyAllocator<BlendShapeChannelsModule>{memRes}.deleteObject(static_cast<BlendShapeChannelsModule*>(computeModule));
}

}  // namespace modules

}  // namespace rl5
