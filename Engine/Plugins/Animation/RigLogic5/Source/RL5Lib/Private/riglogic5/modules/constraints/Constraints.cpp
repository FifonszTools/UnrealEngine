// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/Constraints.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/constraints/ConstraintsComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* Constraints::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<ConstraintsComputeModule>{memRes}.newObject(config);
}

void Constraints::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    if (computeModule != nullptr) {
        PolyAllocator<ConstraintsComputeModule>{memRes}.deleteObject(static_cast<ConstraintsComputeModule*>(computeModule));
    }
}

}  // namespace modules

}  // namespace rl5
