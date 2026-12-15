// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ISceneViewHost.h"

static struct FDefaultSceneViewHost final : ISceneViewHost
{
	virtual IStereoRendering* GetStereoRenderingDevice() override { return nullptr; }
	virtual bool GetRelativeEyePose(int32, FQuat&, FVector&) override { return false; }
	virtual FVector GetTranslucentSortAxis() override { return FVector(0.0, -1.0, 0.0); }
	virtual FLinearColor GetLightingOnlyBrightness() override { return FLinearColor(0.3f, 0.3f, 0.3f, 1.0f); }
	virtual bool IsGameWorld(const FSceneInterface*) override { return false; }
	virtual bool GetWorldTime(const FSceneInterface*, FGameTime&) override { return false; }
	virtual void AddPostProcessVolumeSettings(FSceneView&, const FVector&) override {}

#if WITH_EDITOR
	virtual void SetupHighResScreenshotMaterials(FSceneView&) override {}
	virtual FLinearColor GetSelectionOutlineColor() override { return FLinearColor::White; }
	virtual FLinearColor GetSubduedSelectionOutlineColor() override { return FLinearColor::White; }
	virtual bool IsWorldPaused(const FSceneInterface*) override { return false; }
#endif // WITH_EDITOR
} GDefaultSceneViewHost;

static ISceneViewHost* GSceneViewHost = &GDefaultSceneViewHost;

ISceneViewHost& ISceneViewHost::Get()
{
	return *GSceneViewHost;
}

void ISceneViewHost::Set(ISceneViewHost* Host)
{
	GSceneViewHost = Host ? Host : &GDefaultSceneViewHost;
}
