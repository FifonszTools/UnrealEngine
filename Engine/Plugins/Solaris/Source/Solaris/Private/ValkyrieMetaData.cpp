// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ValkyrieMetaData.h"

#include "UObject/Class.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ValkyrieMetaData)

#if WITH_EDITOR
bool UValkyrieMetaData::IsStructExperimentalForValkyrie(const UStruct& Struct)
{
	if (const UValkyrieMetaData* DefaultValkyrieMetaData = GetDefault<UValkyrieMetaData>())
	{
		if (const UStruct* MostDerivedStruct = Struct.HasMetaDataHierarchical(DefaultValkyrieMetaData->DevelopmentStatusKey))
		{
			const FString DevelopmentStatus = MostDerivedStruct->GetMetaData(DefaultValkyrieMetaData->DevelopmentStatusKey);
			if (DevelopmentStatus == DefaultValkyrieMetaData->DevelopmentStatusValue_Experimental)
			{
				return true;
			}
		}
	}
	return false;
}

bool UValkyrieMetaData::IsStructDeprecatedDeviceForValkyrie(const UStruct& Struct)
{
	if (const UValkyrieMetaData* DefaultValkyrieMetaData = GetDefault<UValkyrieMetaData>())
	{
		if (const UStruct* MostDerivedStruct = Struct.HasMetaDataHierarchical(DefaultValkyrieMetaData->DeviceDeprecationStatusKey))
		{
			return MostDerivedStruct->GetMetaData(DefaultValkyrieMetaData->DeviceDeprecationStatusKey) == DefaultValkyrieMetaData->DeviceDeprecationStatusValue_Deprecated;
		}
	}
	return false;
}
#endif // WITH_EDITOR

void UValkyrieMetaData::OverrideConfigSection(FString& SectionName)
{
	SectionName = TEXT("/Script/Engine.ValkyrieMetaData");
}
