// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RenderGraphDefinitions.h"
#include "SceneRendering.h"

enum class EMobileSSRQuality;
class FSceneTextureUniformParameters;
class FRDGBuilder;
class FRHICommandListImmediate;
class FScene;
class FViewInfo;
struct FRenderTargetBindingSlots;
struct FSortedLightSetSceneInfo;
class FMobileAmbientLightingVolumeBakedTintsParameters;

extern int32 GMobileUseClusteredDeferredShading;

void MobileDeferredShadingPass(
	FRHICommandList& RHICmdList,
	int32 ViewIndex,
	int32 NumViews,
	const FViewInfo& View,
	const FScene& Scene,
	const FSortedLightSetSceneInfo& SortedLightSet,
	const FVisibleLightInfoArray& VisibleLightInfos,
	EMobileSSRQuality MobileSSRQuality,
	bool bUsesShadowMask,
	TRDGUniformBufferRef<LightFunctionAtlas::FLightFunctionAtlasGlobalParameters> LightFunctionAtlasUniformBuffer,
	const FMobileAmbientLightingVolumeBakedTintsParameters& AmbientLightingVolumeBakedTints,
	FRDGTextureRef DynamicBentNormalAOTexture = nullptr);
