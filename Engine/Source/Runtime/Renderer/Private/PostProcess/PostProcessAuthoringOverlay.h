// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PostProcess/LensDistortion.h"
#include "PostProcess/PostProcessCompositePrimitivesCommon.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RenderSceneUtils.h"

class FInstanceCullingManager;
class FSceneRendererBase;
class FSceneUniformBuffer;
class FViewInfo;
class FVirtualShadowMapArray;
namespace Nanite
{
	struct FRasterResults;
}

// Layers drawn into the authoring overlay.
struct FAuthoringOverlayLayers
{
	bool bSelectionOutline = false;
	bool bEditorPrimitives = false;
	bool bDebugPrimitives = false;

	bool IsAnyEnabled() const
	{
		return bSelectionOutline || bEditorPrimitives || bDebugPrimitives;
	}
};

// All layers are disabled in builds without debug drawing, so the authoring overlay has no cost there.
FAuthoringOverlayLayers GetAuthoringOverlayLayers(const FViewInfo& View, EShadingPath ShadingPath);

#if UE_ENABLE_DEBUG_DRAWING
struct FAuthoringOverlayPassInputs
{
	// [Required] Layers to draw, see GetAuthoringOverlayLayers. Selection outlines are only drawn WITH_EDITOR; editor and debug
	// primitives in any build with debug drawing.
	FAuthoringOverlayLayers Layers;

	// [Optional] Render to the specified output.
	FScreenPassRenderTarget OverrideOutput;

	// [Optional] View family depth output, written with editor primitives depth. Only valid along with OverrideOutput.
	FScreenPassRenderTarget OverrideDepthOutput;

	// [Required] The scene color the overlay is composited onto.
	FScreenPassTexture SceneColor;

	// [Required] The scene depth primitives are depth tested against.
	FScreenPassTexture SceneDepth;

	// [Required for selection outlines] Used when scene textures are required by the material.
	FSceneTextureShaderParameters SceneTextures;

	// [Optional] Selection outline depth stencil, shared between instanced stereo views. Created by the first view when null.
	FRDGTextureRef* InstancedEditorDepthTexture = nullptr;

	// [Optional] Nanite raster results, to draw selection outlines of Nanite meshes.
	const Nanite::FRasterResults* NaniteRasterResults = nullptr;

	// [Required] Shading path of the renderer, selecting the base pass editor primitives are rendered with.
	EShadingPath ShadingPath = EShadingPath::Num;

	// [Required for editor primitives]
	FInstanceCullingManager* InstanceCullingManager = nullptr;

	// [Optional] Lens distortion applied on the scene color.
	FLensDistortionLUT LensDistortionLUT;

	// [Optional] Used for virtual shadow map visualization of debug primitives.
	FVirtualShadowMapArray* VirtualShadowMapArray = nullptr;

	// [Optional] Decode Metal MSAA HDR encoded scene color for debug primitives.
	bool bUseMetalMSAAHDRDecode = false;

	// [Required] How SceneColor is encoded, so the overlay can be transformed to match it.
	EDisplayColorEncoding SceneColorEncoding = EDisplayColorEncoding::DisplayGamma;
};

// Draws selection outlines, editor and debug primitives into the authoring overlay, and composites it onto scene color.
// Answers requests for PostProcess.AuthoringOverlay.
FScreenPassTexture AddAuthoringOverlayPasses(
	FRDGBuilder& GraphBuilder,
	const FSceneRendererBase& SceneRenderer,
	const FViewInfo& View,
	int32 ViewIndex,
	FSceneUniformBuffer& SceneUniformBuffer,
	const FAuthoringOverlayPassInputs& Inputs);
#endif
