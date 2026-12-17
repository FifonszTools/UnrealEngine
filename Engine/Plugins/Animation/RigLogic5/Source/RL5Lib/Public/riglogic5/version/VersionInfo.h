// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/types/Aliases.h"

namespace rl5 {

struct RL5API_TYPE VersionInfo {
    RL5API_MEMBER static int majorVersion();
    RL5API_MEMBER static int minorVersion();
    RL5API_MEMBER static int patchVersion();
    RL5API_MEMBER static StringView versionString();
};

}  // namespace rl5
