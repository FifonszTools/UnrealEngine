// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditorCameraPreview.h"

#include "Math/UnrealMathUtility.h"
#include "Settings/LevelEditorViewportSettings.h"
#include "UObject/UnrealType.h"

namespace UE::UnrealEd::CameraPreview
{

namespace Private
{
	/** Makes default size * parent viewport height roughly the size of the original preview windows */
	constexpr float PreviewHeightScale = 0.06308f;

	/** PostEditChangeProperty saves the settings, redraws the viewports and broadcasts the change */
	void CommitSettingChange(ULevelEditorViewportSettings& ViewportSettings, const FName PropertyName)
	{
		FProperty* Property = ULevelEditorViewportSettings::StaticClass()->FindPropertyByName(PropertyName);
		if (ensure(Property != nullptr))
		{
			FPropertyChangedEvent PropertyChangedEvent(Property, EPropertyChangeType::ValueSet);

			// Protected in the settings class, public in UObject
			UObject& SettingsObject = ViewportSettings;
			SettingsObject.PostEditChangeProperty(PropertyChangedEvent);
		}
	}
}

float GetPreviewHeight(const float PreviewSize, const float ParentViewportHeight)
{
	return FMath::Clamp(PreviewSize * ParentViewportHeight * Private::PreviewHeightScale, MinPreviewHeight, MaxPreviewHeight);
}

float GetPreviewHeight(const float ParentViewportHeight)
{
	return GetPreviewHeight(GetPreviewSize(), ParentViewportHeight);
}

float GetPreviewSizeForHeight(const float PreviewHeight, const float ParentViewportHeight)
{
	const float ClampedHeight = FMath::Clamp(PreviewHeight, MinPreviewHeight, MaxPreviewHeight);
	const float HeightPerPreviewSize = FMath::Max(ParentViewportHeight * Private::PreviewHeightScale, UE_KINDA_SMALL_NUMBER);
	return FMath::Clamp(ClampedHeight / HeightPerPreviewSize, MinPreviewSize, MaxPreviewSize);
}

bool ArePreviewsEnabled()
{
	return GetDefault<ULevelEditorViewportSettings>()->bPreviewSelectedCameras;
}

void SetPreviewsEnabled(const bool bEnabled)
{
	ULevelEditorViewportSettings* ViewportSettings = GetMutableDefault<ULevelEditorViewportSettings>();
	ViewportSettings->bPreviewSelectedCameras = bEnabled;
	Private::CommitSettingChange(*ViewportSettings, GET_MEMBER_NAME_CHECKED(ULevelEditorViewportSettings, bPreviewSelectedCameras));
}

float GetPreviewSize()
{
	return GetDefault<ULevelEditorViewportSettings>()->CameraPreviewSize;
}

void SetPreviewSize(const float PreviewSize, const EPreviewSizeChange ChangeType)
{
	ULevelEditorViewportSettings* ViewportSettings = GetMutableDefault<ULevelEditorViewportSettings>();
	ViewportSettings->CameraPreviewSize = FMath::Clamp(PreviewSize, MinPreviewSize, MaxPreviewSize);

	if (ChangeType == EPreviewSizeChange::Commit)
	{
		Private::CommitSettingChange(*ViewportSettings, GET_MEMBER_NAME_CHECKED(ULevelEditorViewportSettings, CameraPreviewSize));
	}
}

} // namespace UE::UnrealEd::CameraPreview
