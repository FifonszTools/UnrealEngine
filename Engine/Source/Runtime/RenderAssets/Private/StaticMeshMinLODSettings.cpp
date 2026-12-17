// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/StaticMeshMinLODSettings.h"

#include "HAL/IConsoleManager.h"

namespace UE::StaticMesh
{

static int32 GMinLodQualityLevel = -1;
static FAutoConsoleVariableRef CVarStaticMeshMinLodQualityLevel(
	FStaticMeshMinLODSettings::MinLodQualityLevelCVarName,
	GMinLodQualityLevel,
	TEXT("The quality level for the Min stripping LOD. \n"),
	ECVF_Scalability);

const bool* FStaticMeshMinLODSettings::PerQualityLevelSetting = nullptr;

bool FStaticMeshMinLODSettings::UsePerQualityLevel()
{
	return PerQualityLevelSetting && *PerQualityLevelSetting;
}

void FStaticMeshMinLODSettings::SetPerQualityLevelSetting(const bool* InSetting)
{
	PerQualityLevelSetting = InSetting;
}

void FStaticMeshMinLODSettings::ClearPerQualityLevelSetting(const bool* InSetting)
{
	if (PerQualityLevelSetting == InSetting)
	{
		PerQualityLevelSetting = nullptr;
	}
}

int32 FStaticMeshMinLODSettings::GetMinLodQualityLevel()
{
	return GMinLodQualityLevel;
}

} // namespace UE::StaticMesh

#if PLATFORM_DESKTOP
RENDERASSETS_API int32 GUseMobileLODBiasOnDesktopES31 = 1;
static FAutoConsoleVariableRef CVarUseMobileLODBiasOnDesktopES31(
	TEXT("r.Streaming.UseMobileLODBiasOnDesktopES31"),
	GUseMobileLODBiasOnDesktopES31,
	TEXT("If set apply mobile Min LOD bias on desktop platforms when running in ES31 mode"));
#endif
