// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/version/VersionInfo.h"

#include "riglogic5/version/Version.h"

#include <cstring>

namespace rl5 {

namespace {

constexpr int majorVersion = RL5_MAJOR_VERSION;
constexpr int minorVersion = RL5_MINOR_VERSION;
constexpr int patchVersion = RL5_PATCH_VERSION;
constexpr const char* versionString = RL5_VERSION_STRING;

}  // namespace

int VersionInfo::getMajorVersion() {
    return majorVersion;
}

int VersionInfo::getMinorVersion() {
    return minorVersion;
}

int VersionInfo::getPatchVersion() {
    return patchVersion;
}

StringView VersionInfo::getVersionString() {
    return {versionString, std::strlen(versionString)};
}

}  // namespace rl5
