// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/version/VersionInfo.h"

#include "dna3/version/Version.h"

#include <cstring>

namespace dna3 {

StringView versionString() {
    return {DNA3_VERSION_STRING, std::strlen(DNA3_VERSION_STRING)};
}

}  // namespace dna3
