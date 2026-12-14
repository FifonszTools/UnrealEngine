// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"

class FMaterialParameterCollectionBufferStore;
class FRHIUniformBuffer;
class FVertexFactory;

/** The part of a scene that render code below Engine reads. Engine's FSceneInterface derives from it. */
class FRenderSceneInterface
{
public:
	ERHIFeatureLevel::Type GetFeatureLevel() const { return FeatureLevel; }

	EShaderPlatform GetShaderPlatform() const { return ShaderPlatform; }

	/** Store of shared uniform buffers for material parameter collections instanced in this scene. */
	virtual FMaterialParameterCollectionBufferStore* GetParameterCollectionBufferStore() const { return nullptr; }

	/**
	 * The SpeedTree wind uniform buffer of a vertex factory registered for SpeedTree wind in this scene.
	 * Null when the vertex factory isn't registered, or the scene has no wind.
	 */
	virtual FRHIUniformBuffer* GetSpeedTreeUniformBuffer(const FVertexFactory* VertexFactory) const { return nullptr; }

protected:
	FRenderSceneInterface(ERHIFeatureLevel::Type InFeatureLevel, EShaderPlatform InShaderPlatform)
		: FeatureLevel(InFeatureLevel)
		, ShaderPlatform(InShaderPlatform)
	{
	}

	~FRenderSceneInterface() = default;

	/** This scene's feature level */
	ERHIFeatureLevel::Type FeatureLevel;

	/** The shader platform this scene was created with. A feature level can map to more than one shader platform. */
	EShaderPlatform ShaderPlatform;
};
