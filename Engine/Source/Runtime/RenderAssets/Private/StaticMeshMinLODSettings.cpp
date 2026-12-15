// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/StaticMeshMinLODSettings.h"

namespace UE::StaticMesh
{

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

} // namespace UE::StaticMesh
