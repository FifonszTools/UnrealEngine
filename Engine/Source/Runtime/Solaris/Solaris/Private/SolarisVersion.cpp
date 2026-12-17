// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisVersion.h"
#include "Serialization/CustomVersion.h"

// Unique key for storing the Solaris version id in an archive (this is _not_ the version id itself)
const FGuid FSolarisVersion::GUID(0x20A42CB6, 0x81CE4A6F, 0x98C3A8E9, 0xD21AE13F);

// Register the custom version with core
FCustomVersionRegistration GRegisterSolarisVersion(FSolarisVersion::GUID, FSolarisVersion::LatestVersion, TEXT("SolarisVer"));
