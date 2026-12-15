// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"
#include "Math/Quat.h"
#include "Math/Vector.h"

#define UE_API RENDERSCENE_API

class FSceneInterface;
class FSceneView;
class IStereoRendering;
struct FGameTime;

/**
 * What the scene view and its family need from the layers above RenderScene.
 * A null scene has no world. Call the functions that take a scene or a view from the game thread only.
 */
class ISceneViewHost
{
public:
	UE_API static ISceneViewHost& Get();
	UE_API static void Set(ISceneViewHost* Host);

	virtual IStereoRendering* GetStereoRenderingDevice() = 0;
	virtual bool GetRelativeEyePose(int32 StereoViewIndex, FQuat& OutOrientation, FVector& OutPosition) = 0;

	virtual FVector GetTranslucentSortAxis() = 0;
	virtual FLinearColor GetLightingOnlyBrightness() = 0;

	virtual bool IsGameWorld(const FSceneInterface* Scene) = 0;
	virtual bool GetWorldTime(const FSceneInterface* Scene, FGameTime& OutTime) = 0;
	virtual void AddPostProcessVolumeSettings(FSceneView& View, const FVector& ViewLocation) = 0;

#if WITH_EDITOR
	virtual void SetupHighResScreenshotMaterials(FSceneView& View) = 0;
	virtual FLinearColor GetSelectionOutlineColor() = 0;
	virtual FLinearColor GetSubduedSelectionOutlineColor() = 0;
	virtual bool IsWorldPaused(const FSceneInterface* Scene) = 0;
#endif // WITH_EDITOR

protected:
	~ISceneViewHost() = default;
};

#undef UE_API
