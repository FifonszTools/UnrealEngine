// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ScreenPass.h"
#include "OverridePassSequence.h"
#include "Substrate/Substrate.h"
#include "NeuralPostProcess.h"
#include "PostProcess/PostProcessRenderInputs.h"

class FMaterial;
class FMaterialRenderProxy;
struct FPostProcessMaterialInputs;
class FViewInfo;

DECLARE_UNIFORM_BUFFER_STRUCT(FSceneUniformParameters, RENDERER_API)

using FPostProcessMaterialChain = TArray<const FPostProcessMaterialRenderInput*, TInlineAllocator<10>>;

FPostProcessMaterialChain GetPostProcessMaterialChain(const FViewInfo& View, EBlendableLocation Location);

struct FSceneTextures;
class FSceneRendererBase;

BEGIN_SHADER_PARAMETER_STRUCT(FPostProcessMaterialParameters, )
	SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
	SHADER_PARAMETER_STRUCT_INCLUDE(FSceneTextureShaderParameters, SceneTextures)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSubstrateGlobalUniformParameters, Substrate)
	SHADER_PARAMETER_STRUCT_INCLUDE(FNeuralPostProcessShaderParameters, NeuralPostProcessParameters)
	SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, PostProcessOutput)
	SHADER_PARAMETER_STRUCT_ARRAY(FScreenPassTextureSliceInput, PostProcessInput, [kPostProcessMaterialInputCountMax])
	SHADER_PARAMETER_STRUCT_ARRAY(FScreenPassTextureInput, PathTracingPostProcessInput, [kPathTracingPostProcessMaterialInputCountMax])
	SHADER_PARAMETER_SAMPLER(SamplerState, PostProcessInput_BilinearSampler)
	SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, EyeAdaptationBuffer)
	SHADER_PARAMETER(uint32, bMetalMSAAHDRDecode)
	SHADER_PARAMETER(uint32, bSceneDepthWithoutWaterTextureAvailable)
	SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepthWithoutSingleLayerWaterTexture)
	SHADER_PARAMETER_SAMPLER(SamplerState, SceneDepthWithoutSingleLayerWaterSampler)
	SHADER_PARAMETER(FVector4f, SceneWithoutSingleLayerWaterMinMaxUV)
	SHADER_PARAMETER(FVector2f, SceneWithoutSingleLayerWaterTextureSize)
	SHADER_PARAMETER(FVector2f, SceneWithoutSingleLayerWaterInvTextureSize)
	SHADER_PARAMETER(uint32, ManualStencilReferenceValue)
	SHADER_PARAMETER(uint32, ManualStencilTestMask)
	SHADER_PARAMETER(uint32, UserSceneTextureSceneColorInput)
	SHADER_PARAMETER(uint32, bOutlineLerpSideOutput)
	SHADER_PARAMETER(uint32, bOutlineLerpStencilTest)
	SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<uint>, OutlineLerpOutput)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()



FScreenPassTexture AddPostProcessMaterialPass(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	const FPostProcessMaterialInputs& Inputs,
	const FMaterialRenderProxy* MaterialProxy);

/**
 * Renders a material apart from its location's chain, e.g. for an endpoint: binds its User Scene Texture inputs like the chain, but writes a
 * texture of its own, never the scene color input, and not its User Scene Texture output, so it doesn't affect the chain.
 */
FScreenPassTexture AddStandalonePostProcessMaterialPass(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	int32 ViewIndex,
	const FPostProcessMaterialInputs& Inputs,
	const FPostProcessMaterialRenderInput& Material);

FScreenPassTexture AddPostProcessMaterialChain(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	int32 ViewIndex,
	const FPostProcessMaterialInputs& Inputs,
	const FPostProcessMaterialChain& MaterialChain,
	EPostProcessMaterialInput MaterialInput = EPostProcessMaterialInput::SceneColor);

struct FHighResolutionScreenshotMaskInputs
{
	// [Optional] Render to the specified output. If invalid, a new texture is created and returned.
	FScreenPassRenderTarget OverrideOutput;

	FScreenPassTexture SceneColor;

	FSceneTextureShaderParameters SceneTextures;

	FPostProcessMaterialRenderInput Material;
	FPostProcessMaterialRenderInput MaskMaterial;
	FPostProcessMaterialRenderInput CaptureRegionMaterial;
};

/** The material the post process material pass draws for this interface, or nullptr. */
const FMaterial* GetPostProcessMaterialToRender(const FViewInfo& View, bool bManualStencilTest, const FMaterialRenderProxy* MaterialProxy);

bool IsHighResolutionScreenshotMaskEnabled(const FViewInfo& View);
bool IsPathTracingVarianceTextureRequiredInPostProcessMaterial(const FViewInfo& View);

FScreenPassTexture AddHighResolutionScreenshotMaskPass(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	const FHighResolutionScreenshotMaskInputs& Inputs);

/**
 * Runs the BL_SceneColorBeforeFog post process material chain for one view, and copies the result back into the scene color view rect,
 * and answers the endpoint requests for materials at that location.
 * Must be called outside of any render pass, after opaque lighting and before fog / sky atmosphere / clouds / translucency.
 * Skip if the chain is empty and no endpoint requests it, post processing is disabled, Forward Shading is used or the view is a scene / reflection capture.
 * Returns true if passes were added.
 */
bool AddBeforeFogPostProcessMaterialPasses(FRDGBuilder& GraphBuilder, const FSceneRendererBase& SceneRenderer, const FViewInfo& View, int32 ViewIndex, const FSceneTextures& SceneTextures);

/**
 * Whether the material reads PostProcessInput1 (AfterDOF translucency), which isn't available at BL_SceneColorBeforeFog. 
 */
bool ReadsInputUnavailableBeforeFog(const FViewInfo& View, const FPostProcessMaterialRenderInput& Material);

/** Whether the material's shader map, if compiled, reads the scene texture. */
bool UsesSceneTexture(const FViewInfo& View, const FPostProcessMaterialRenderInput& Material, ESceneTextureId SceneTexture);

/** Calls AddBeforeFogPostProcessMaterialPasses for every view of the scene renderer. */
void AddBeforeFogPostProcessMaterialPasses(FRDGBuilder& GraphBuilder, const FSceneRendererBase& SceneRenderer, const FSceneTextures& SceneTextures);
