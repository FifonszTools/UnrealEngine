// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "FogRendering.h"
#include "RenderGraphFwd.h"
#include "SceneRenderTargetParameters.h"
#include "ShaderParameterMacros.h"

class FViewInfo;

BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FMobileFogUniformParameters, )
	SHADER_PARAMETER_STRUCT(FFogUniformParameters, Fog)
	SHADER_PARAMETER_STRUCT(FSceneTextureUniformParameters, SceneTextures)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

// Only SceneDepth and SceneDepthAux are used from SetupMode.
[[nodiscard]] TRDGUniformBufferRef<FMobileFogUniformParameters> CreateMobileFogUniformBuffer(FRDGBuilder& GraphBuilder, const FViewInfo& View, ESceneTextureSetupMode SetupMode);
