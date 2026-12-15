// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/RBF.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* RBF::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<RBFComputeModule>{memRes}.newObject(config);
}

void RBF::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    if (computeModule != nullptr) {
        PolyAllocator<RBFComputeModule>{memRes}.deleteObject(static_cast<RBFComputeModule*>(computeModule));
    }
}

}  // namespace modules

}  // namespace rl5
