// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/version/VersionInfo.h"

#include "riglogic5/version/Version.h"

#include <cstring>

namespace rl5 {

int VersionInfo::majorVersion() {
    return RL5_MAJOR_VERSION;
}

int VersionInfo::minorVersion() {
    return RL5_MINOR_VERSION;
}

int VersionInfo::patchVersion() {
    return RL5_PATCH_VERSION;
}

StringView VersionInfo::versionString() {
    return {RL5_VERSION_STRING, std::strlen(RL5_VERSION_STRING)};
}

}  // namespace rl5
