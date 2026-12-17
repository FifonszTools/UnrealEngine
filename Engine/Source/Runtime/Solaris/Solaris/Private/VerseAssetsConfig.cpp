// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseAssetsConfig.h"
#include "SolarisLogging.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseAssetsConfig)

void UVerseAssetsConfig::PostInitProperties()
{
	Super::PostInitProperties();

	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}
	for (const FVerseAssetConfig& Config : AssetConfigs)
	{
		if (Config.MinUploadedAtFNVersion > 0 && Config.PublicVersion != UINT32_MAX && Config.PublicVersion < Config.MinUploadedAtFNVersion)
		{
			UE_LOGF(LogSolaris, Warning,
				"Asset type %ls has a PublicVersion (%u) lower than its MinUploadedAtFNVersion (%u) - this is not allowed because "
				"user code that falls in between those versions would reflect assets of a type it cannot use.",
				*Config.AssetType, Config.PublicVersion, Config.MinUploadedAtFNVersion);
		}
	}
}

bool FVerseAssetConfig::IsParameterAvailableAtUploadedFNVersion(const FString& ParameterType, uint32 InVerseUploadedAtFNVersion) const
{
	const FVerseAssetParameterConfig* ParameterConfig = ParameterConfigs.FindByPredicate([ParameterType](const FVerseAssetParameterConfig& Config) { return Config.ParameterType == ParameterType; });
	return !ParameterConfig || ParameterConfig->PublicVersion <= InVerseUploadedAtFNVersion;
}
