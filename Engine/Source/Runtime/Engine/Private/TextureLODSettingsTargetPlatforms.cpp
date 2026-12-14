// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TextureLODSettingsTargetPlatforms.h"

#if WITH_EDITOR

#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/TextureLODSettings.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/DelayedAutoRegister.h"

void FTextureLODSettingsTargetPlatforms::Register()
{
	if (FPlatformProperties::RequiresCookedData())
	{
		return;
	}
	UDeviceProfileManager& Manager = UDeviceProfileManager::Get();
	for (ITargetPlatform* Platform : GetTargetPlatformManagerRef().GetTargetPlatforms())
	{
		// While the profiles are being created, a platform's cooking profile may not exist yet. LoadProfiles creates them
		// all and then notifies once more.
		const UDeviceProfile* CookingProfile = Manager.FindProfile(Platform->CookingDeviceProfileName(), false);
		if (const UTextureLODSettings* Settings = CookingProfile ? UTextureLODSettings::GetForDeviceProfile(*CookingProfile) : nullptr)
		{
			Platform->RegisterTextureLODSettings(Settings);
		}
	}
}

void FTextureLODSettingsTargetPlatforms::RegisterProfile(const UDeviceProfile& Profile)
{
	const UTextureLODSettings* Settings = UTextureLODSettings::GetForDeviceProfile(Profile);
	if (!Settings)
	{
		return;
	}
	const FString ProfileName = Profile.GetName();
	for (ITargetPlatform* Platform : GetTargetPlatformManagerRef().GetTargetPlatforms())
	{
		if (Platform->CookingDeviceProfileName() == ProfileName)
		{
			Platform->RegisterTextureLODSettings(Settings);
		}
	}
}

static FDelayedAutoRegisterHelper GTextureLODSettingsTargetPlatformsHelper(EDelayedRegisterRunPhase::ObjectSystemReady, []
{
	if (FPlatformProperties::RequiresCookedData())
	{
		return;
	}
	// RenderAssets loads a profile's settings when the manager creates the profile, or, for profiles created before it
	// followed them, when it catches up; either may come before or after this
	UTextureLODSettings::OnDeviceProfileSettingsLoaded().AddStatic(&FTextureLODSettingsTargetPlatforms::RegisterProfile);
	if (UDeviceProfileManager::DeviceProfileManagerSingleton)
	{
		FTextureLODSettingsTargetPlatforms::Register();
	}
});

#endif
