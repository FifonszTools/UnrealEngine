// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Misc/Guid.h"

#define UE_API SOLARIS_API

// Custom serialization version for Solaris syntax
struct FSolarisVersion
{
	enum Type
	{
		// Syntax as of MVP1
		MVP1 = 0,
		TVP1,

		VersionPlusOne,
		LatestVersion = VersionPlusOne - 1
	};

	// The GUID for this custom version number
	UE_API const static FGuid GUID;

	FSolarisVersion() = delete;
};

#undef UE_API
