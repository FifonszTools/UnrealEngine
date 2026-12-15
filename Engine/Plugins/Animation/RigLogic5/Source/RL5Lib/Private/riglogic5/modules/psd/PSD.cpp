// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/PSD.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/psd/PSDComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* PSD::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<PSDComputeModule>{memRes}.newObject(config);
}

void PSD::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    PolyAllocator<PSDComputeModule>{memRes}.deleteObject(static_cast<PSDComputeModule*>(computeModule));
}

}  // namespace modules

}  // namespace rl5
