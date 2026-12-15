// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

namespace rl5 {

// The gate of `RigLogic::validate` behind the Configuration's and ahead of its compile: the slot ceiling of each
// address space over reserve's walk. Deliberately parallel to reserve: a hostile table is judged here and again by
// the code it guards.
Result validateRig(const DNA& dna, const Configuration& config, MemoryResource* memRes);

}  // namespace rl5
