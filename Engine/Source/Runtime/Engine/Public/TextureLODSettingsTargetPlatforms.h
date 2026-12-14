// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR

class UDeviceProfile;

/**
 * Gives each target platform the texture LOD settings of its cooking device profile, which ITargetPlatformSettings
 * caches for GetTextureLODSettings. Done whenever RenderAssets loads a profile's settings; the editor calls Register
 * again after a preview platform change, because the running platform's cooking profile then uses the previewed
 * profile's settings.
 */
class FTextureLODSettingsTargetPlatforms
{
public:
	/** Registers the settings of every target platform whose cooking device profile exists */
	static ENGINE_API void Register();

	/** Registers the profile's settings with the target platforms it is the cooking device profile of */
	static ENGINE_API void RegisterProfile(const UDeviceProfile& Profile);
};

#endif
