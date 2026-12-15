// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/GUIToRaw.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeModule.h"

namespace rl5 {

namespace modules {

ComputeModule* GUIToRaw::create(const Configuration& config, const void* /*unused*/, MemoryResource* memRes) {
    if (config.guiMapping == PersistentId{}) {
        return nullptr;
    }
    return PolyAllocator<GUIToRawComputeModule>{memRes}.newObject(config, memRes);
}

void GUIToRaw::destroy(ComputeModule* computeModule, MemoryResource* memRes) {
    if (computeModule != nullptr) {
        PolyAllocator<GUIToRawComputeModule>{memRes}.deleteObject(static_cast<GUIToRawComputeModule*>(computeModule));
    }
}

}  // namespace modules

}  // namespace rl5
