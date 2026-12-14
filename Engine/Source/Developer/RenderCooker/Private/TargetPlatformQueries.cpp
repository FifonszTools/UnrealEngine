// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TargetPlatformQueries.h"

#include "CoreTypes.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/Texture.h"
#include "Engine/TextureLODSettings.h"
#include "Interfaces/ITargetPlatform.h"

#if !WITH_ENGINE
#include "DeviceProfiles/DeviceProfile.h"
#endif

namespace UE::TargetPlatformQueries
{

const UTextureLODSettings& GetLODSettings(const ITargetPlatformSettings& Settings)
{
#if WITH_ENGINE
	// A texture can load before anything else created the manager. Creating it loads the profiles' texture groups, and
	// Engine gives each target platform its cooking profile's as they load.
	UDeviceProfileManager::Get();
	return Settings.GetTextureLODSettings();
#else
	const UDeviceProfile* Profile = UE::DeviceProfiles::FindTargetPlatformCookingProfile(Settings);
	const UTextureLODSettings* Result = Profile ? UTextureLODSettings::GetForDeviceProfile(*Profile) : nullptr;
	checkf(Result, TEXT("No texture groups for %s in the device profiles."), *Settings.IniPlatformName());
	return *Result;
#endif
}

void GetTextureFormats(const ITargetPlatformControls& Controls, const UTexture* Texture, TArray<TArray<FName>>& OutFormats)
{
#if WITH_ENGINE
	Controls.GetTextureFormats(Texture, OutFormats);
#else
	// A platform chooses its formats in code that compiles with Engine only. Without it the choice is that of a desktop platform.
	GetDefaultTextureFormatNamePerLayer(OutFormats.AddDefaulted_GetRef(), Controls.GetTargetPlatformSettings(), &Controls, Texture, true, 4, true);
#endif
}

bool SupportsLQCompressionTextureFormat(const ITargetPlatformControls& Controls)
{
#if WITH_ENGINE
	return Controls.SupportsLQCompressionTextureFormat();
#else
	return false;
#endif
}

void GetTextureSizeLimits(const ITargetPlatformControls& Controls, uint64& OutMaxSurfaceBytes, uint64& OutMaxPackageBytes)
{
#if WITH_ENGINE
	Controls.GetTextureSizeLimits(OutMaxSurfaceBytes, OutMaxPackageBytes);
#else
	OutMaxSurfaceBytes = OutMaxPackageBytes = MAX_uint64;
#endif
}

FName FinalizeVirtualTextureLayerFormat(const ITargetPlatformControls& Controls, FName Format)
{
#if WITH_ENGINE
	return Controls.FinalizeVirtualTextureLayerFormat(Format);
#else
	return Format;
#endif
}

bool AllowAudioVisualData(const ITargetPlatformControls& Controls)
{
#if WITH_ENGINE
	return Controls.AllowAudioVisualData();
#else
	return true;
#endif
}

} // UE::TargetPlatformQueries
