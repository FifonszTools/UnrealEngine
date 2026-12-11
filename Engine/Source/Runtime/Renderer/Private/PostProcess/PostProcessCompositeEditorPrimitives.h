// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "PostProcess/PostProcessCompositePrimitivesCommon.h"
#include "RenderSceneUtils.h"

class FSceneRendererBase;

#if UE_ENABLE_DEBUG_DRAWING
struct FEditorPrimitiveInputs
{
	// [Required] The scene color the overlay is composited onto.
	FScreenPassTexture SceneColor;

	// [Required] The scene depth editor primitives are depth tested against.
	FScreenPassTexture SceneDepth;

	// [Required] Scene depth temporally upsampled for stable depth testing, or SceneDepth, and its jitter. See TemporalUpscaleDepthPass.
	FScreenPassTexture StableSceneDepth;
	FVector2f StableSceneDepthJitter = FVector2f::ZeroVector;

	// [Required] Selects the base pass editor primitives are rendered with.
	EShadingPath ShadingPath = EShadingPath::Num;

	// [Optional] Lens distortion applied on the scene color.
	FLensDistortionLUT LensDistortionLUT;

	// [Optional] Size (in pixels) of the dithering pattern applied to occluded primitives.
	float OccludedDitheringPatternSize = 2.0f;

	// [Optional] The strength of the dithering applied to occluded primitives.
	float OccludedDithering = 0.8f;

	// [Optional] The brightness of occluded primitives.
	float OccludedBrightness = 0.7f;
};

void AddEditorPrimitivePass(FRDGBuilder& GraphBuilder, const FSceneRendererBase& SceneRenderer, const FViewInfo& View, const FEditorPrimitiveInputs& Inputs, FInstanceCullingManager& InstanceCullingManager, FAuthoringOverlay& Overlay);
#endif
