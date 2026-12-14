// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

/**
 * Sizing and settings shared by the editor camera previews (picture in picture). Every preview follows
 * ULevelEditorViewportSettings::bPreviewSelectedCameras and CameraPreviewSize.
 */
namespace UE::UnrealEd::CameraPreview
{
	/** Height range of a preview, in slate units */
	inline constexpr float MinPreviewHeight = 32.0f;
	inline constexpr float MaxPreviewHeight = 428.0f;

	/** Range of CameraPreviewSize used by the menus and the resize grip */
	inline constexpr float MinPreviewSize = 1.0f;
	inline constexpr float MaxPreviewSize = 10.0f;

	/** How a preview size edit is applied */
	enum class EPreviewSizeChange : uint8
	{
		/** Ongoing drag or spin: only the value changes */
		Interactive,
		/** Edit ended: also saves the setting and notifies listeners */
		Commit,
	};

	/**
	 * @param PreviewSize			A CameraPreviewSize value
	 * @param ParentViewportHeight	Height of the viewport the preview is shown over, in pixels (FViewport::GetSizeXY)
	 * @return Height of a preview, in slate units
	 */
	UNREALED_API float GetPreviewHeight(float PreviewSize, float ParentViewportHeight);

	/** GetPreviewHeight for the current CameraPreviewSize setting */
	UNREALED_API float GetPreviewHeight(float ParentViewportHeight);

	/** Inverse of GetPreviewHeight, clamped to the menu range */
	UNREALED_API float GetPreviewSizeForHeight(float PreviewHeight, float ParentViewportHeight);

	/** @return Whether selected cameras show a preview (bPreviewSelectedCameras) */
	UNREALED_API bool ArePreviewsEnabled();

	/** Sets bPreviewSelectedCameras, saves it and notifies listeners */
	UNREALED_API void SetPreviewsEnabled(bool bEnabled);

	/** @return The CameraPreviewSize setting */
	UNREALED_API float GetPreviewSize();

	/** Sets CameraPreviewSize, clamped to the menu range */
	UNREALED_API void SetPreviewSize(float PreviewSize, EPreviewSizeChange ChangeType);
}
