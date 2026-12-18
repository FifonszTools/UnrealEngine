// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

namespace UE::MediaProfile
{
	/**
	 * Saves the Media Profile project settings to the project's default config file. When the file could not be
	 * written, it is checked out, or marked for add, and the save is tried once more. Returns false when the file
	 * could not be written.
	 */
	MEDIAPROFILE_API bool TrySaveMediaProfileSettings();
}

#endif // WITH_EDITOR
