// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/JointHierarchy.h"

namespace rl5 {

namespace modules {

ComputeModule* JointHierarchy::create(const Configuration& /*unused*/, const void* /*unused*/, MemoryResource* /*unused*/) {
    return nullptr;
}

void JointHierarchy::destroy(ComputeModule* /*unused*/, MemoryResource* /*unused*/) {
}

}  // namespace modules

}  // namespace rl5
