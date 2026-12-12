// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/Texture2D.h"

#include "MaterialBuildTestRuntimeSRGBTexture.generated.h"

/**
 * A texture whose sRGB flag is set at runtime, for the MaterialBuild tests. Outside these tests only UMediaTexture is such a
 * texture, and it lives in MediaAssets, which the tests don't load. MaterialBuild.Build.cs keeps Tests/ out of MaterialBuild
 * itself, so this class exists only in the tests.
 */
UCLASS()
class UMaterialBuildTestRuntimeSRGBTexture : public UTexture2D
{
	GENERATED_BODY()

public:
	virtual bool HasRuntimeVariableSRGB() const override { return true; }
};
