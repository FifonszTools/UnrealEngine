// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsPickerConfig.h"

#include "UObject/UObjectBase.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TedsPickerConfig)

TObjectPtr<UTedsPickerConfig> UTedsPickerConfig::Instance = nullptr;

EThumbnailSize FTedsPickerViewConfig::GetThumbnailSize() const
{
	return ThumbnailSize < static_cast<uint8>(EThumbnailSize::MAX)
		? static_cast<EThumbnailSize>(ThumbnailSize)
		: EThumbnailSize::Medium;
}

bool FTedsPickerViewConfig::GetExpandToolTips(bool bDefaultValue) const
{
	return ExpandToolTips == ETedsPickerToolTipExpansion::Unset ? bDefaultValue : ExpandToolTips == ETedsPickerToolTipExpansion::Expanded;
}

void UTedsPickerConfig::Initialize()
{
	if (!Instance)
	{
		Instance = NewObject<UTedsPickerConfig>();
		Instance->AddToRoot();
		Instance->LoadEditorConfig();
	}
}

void UTedsPickerConfig::Shutdown()
{
	// Module shutdown at engine exit runs after every UObject is purged, so Instance may already be destroyed.
	if (Instance && UObjectInitialized())
	{
		Instance->RemoveFromRoot();
	}
	Instance = nullptr;
}

UTedsPickerConfig* UTedsPickerConfig::Get()
{
	return Instance;
}

const FTedsPickerInstanceConfig& UTedsPickerConfig::GetInstanceConfig(FName PickerId)
{
	return Instances.FindOrAdd(PickerId);
}

void UTedsPickerConfig::SetThumbnailSize(FName PickerId, EThumbnailSize ThumbnailSize)
{
	Instances.FindOrAdd(PickerId).View.ThumbnailSize = static_cast<uint8>(ThumbnailSize);
	SaveEditorConfig();
}

void UTedsPickerConfig::SetExpandToolTips(FName PickerId, bool bExpandToolTips)
{
	Instances.FindOrAdd(PickerId).View.ExpandToolTips = bExpandToolTips ? ETedsPickerToolTipExpansion::Expanded : ETedsPickerToolTipExpansion::Collapsed;
	SaveEditorConfig();
}
