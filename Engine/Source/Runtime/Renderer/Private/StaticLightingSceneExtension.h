// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneExtensions.h"

class FRHICommandListBase;

/**
 * Uploads the stationary lights' static shadow depth maps from the light state stream: the scene lights' and, in the editor, the hidden
 * stationary lights' (Light::FInvisibleEntity). Created even when static lighting is not allowed: translucency, volumetric fog and the
 * light grid still read a map uploaded from build data.
 */
class FStaticLightingSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FStaticLightingSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	//~ Begin ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	//~ End ISceneExtension interface

	/** Uploads the depth maps whose component changed this update. Called by the light update. */
	void UploadDepthMaps(FRHICommandListBase& RHICmdList);
};
