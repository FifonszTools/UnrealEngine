// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/Platform.h"

namespace UE::Mutable::Private
{
	/**
	 * The length of the longest path that the editor makes an FName of for a new asset in the package. The asset can be made only if
	 * it is less than NAME_SIZE: a longer FName stops the editor. Safe to call with a package name of any length.
	 */
	int32 GetLongestNewAssetPathLength(const FString& PackageName);
}
