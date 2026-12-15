// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/Swing.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* Swing::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    return PolyAllocator<SwingComputeModule>{memRes}.newObject(config);
}

void Swing::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    if (computeModule != nullptr) {
        PolyAllocator<SwingComputeModule>{memRes}.deleteObject(static_cast<SwingComputeModule*>(computeModule));
    }
}

}  // namespace modules

}  // namespace rl5
