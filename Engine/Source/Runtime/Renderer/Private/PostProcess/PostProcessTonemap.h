// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PostProcess/PostProcessEyeAdaptation.h"
#include "PostProcess/PostProcessBloomSetup.h"
#include "ScreenPass.h"
#include "OverridePassSequence.h"
#include "Math/Halton.h"

class FLocalExposureParameters;

bool SupportsFilmGrain(EShaderPlatform Platform);

BEGIN_SHADER_PARAMETER_STRUCT(FTonemapperOutputDeviceParameters, )
	SHADER_PARAMETER(FVector3f, InverseGamma)
	SHADER_PARAMETER(uint32, OutputDevice)
	SHADER_PARAMETER(uint32, OutputGamut)
	SHADER_PARAMETER(float, OutputMaxLuminance)
	SHADER_PARAMETER(uint32, bOutputDeviceIsHDR)
END_SHADER_PARAMETER_STRUCT()

RENDERER_API FTonemapperOutputDeviceParameters GetTonemapperOutputDeviceParameters(const FSceneViewFamily& Family);

/** The encoding of the image after post processing, which is the tonemapper's unless IsSDRSceneInHDROutput, where the SDR scene is encoded for the HDR display. */
FTonemapperOutputDeviceParameters GetDisplayOutputDeviceParameters(const FSceneViewFamily& Family);

// Whether the showflags force the tonemap pass to only apply display gamma, instead of the full tonemap and output device encoding.
bool DoShowFlagsForceTonemapperGammaOnly(const FSceneViewFamily& Family);

/** HDR output shows the SDR image: the tonemapper outputs SDR and AddSDRSceneToHDRPass encodes it for the display. */
bool IsSDRSceneInHDROutput(const FSceneViewFamily& Family);

struct FSDRSceneToHDRInputs
{
	// [Optional] Render to the specified output. If invalid, a new texture is created and returned.
	FScreenPassRenderTarget OverrideOutput;

	// [Required] SDR code values after post-tonemap post-processing, displayed as BT.1886 (gamma 2.4) at paper white.
	FScreenPassTexture SceneColor;
};

FScreenPassTexture AddSDRSceneToHDRPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FSDRSceneToHDRInputs& Inputs);

/** HDR output where after-tonemap post-process materials see SDR-referred values; see r.HDR.SDRReferredAfterTonemapMaterials. */
bool IsSDRReferredAfterTonemapMaterials(const FSceneViewFamily& Family);

/** Luminance in nits that SDR-referred 1.0 (paper white) maps to when the after-tonemap materials' output is converted back to HDR. */
float GetAfterTonemapMaterialsPaperWhiteNits(const FViewInfo& View);

/** The luminance, in nits, AddSDRSceneToHDRPass shows SDR scene color's paper white (1.0) at. */
float GetSDRSceneToHDRPaperWhiteNits(const FViewInfo& View);

/**
 * Converts the HDR tonemapper output to extended nonlinear sRGB (sRGB primaries, 1 = paper white) in a float target. In mode 1, also writes the per-pixel cap to OutClipCeiling when given.
 * Resamples to OutputViewRect.Size() when non-empty; its origin is ignored.
 */
FScreenPassTexture AddAfterTonemapMaterialsToSDRPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& SceneColor, FScreenPassTexture* OutClipCeiling = nullptr, FIntRect OutputViewRect = FIntRect());

struct FAfterTonemapMaterialsToHDRInputs
{
	// [Optional] Render to the specified output. If invalid, a new texture is created and returned.
	FScreenPassRenderTarget OverrideOutput;

	// [Required] Output of the after-tonemap material chain, in extended nonlinear sRGB.
	FScreenPassTexture SceneColor;

	// [Optional] Mode 1 per-pixel cap from AddAfterTonemapMaterialsToSDRPass. If invalid, the output is not capped.
	FScreenPassTexture ClipCeiling;

	// [Required] Format of the display-encoded target the tonemapper wrote, used when no override output is given.
	EPixelFormat OutputFormat = PF_Unknown;
};

FScreenPassTexture AddAfterTonemapMaterialsToHDRPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FAfterTonemapMaterialsToHDRInputs& Inputs);

static void GrainRandomFromFrame(FVector3f* RESTRICT const Constant, uint32 FrameNumber)
{
	Constant->X = Halton(FrameNumber & 1023, 2);
	Constant->Y = Halton(FrameNumber & 1023, 3);
}

struct FTonemapInputs
{
	// [Optional] Render to the specified output. If invalid, a new texture is created and returned.
	FScreenPassRenderTarget OverrideOutput;

	// [Required] HDR scene color to tonemap.
	FScreenPassTextureSlice SceneColor;

	// [Required] Filtered bloom texture to composite with tonemapped scene color. This should be transparent black for no bloom.
	FScreenPassTexture Bloom;

	// [Optional] structured buffer of multiply parameters to apply to the scene color.
	FRDGBufferRef SceneColorApplyParamaters = nullptr;

	// [Optional] Luminance bilateral grid. If this is null, local exposure is disabled.
	FRDGTextureRef LocalExposureBilateralGridTexture = nullptr;

	// [Optional] Blurred luminance texture used to calculate local exposure.
	FRDGTextureRef BlurredLogLuminanceTexture = nullptr;

	// [Optional] Exposure Fusion. If this is null, local exposure is disabled.
	FScreenPassTextureSlice ExposureFusion;

	// [Optional] Local exposure parameters.
	const FLocalExposureParameters* LocalExposureParameters = nullptr;

	// [Required] Eye adaptation parameters.
	const FEyeAdaptationParameters* EyeAdaptationParameters = nullptr;

	// [Required] Color grading texture used to remap colors.
	FRDGTextureRef ColorGradingTexture = nullptr;

	// Eye adaptation buffer used to compute exposure. 
	FRDGBufferRef EyeAdaptationBuffer = nullptr;

	// [Raster Only] Controls whether the alpha channel of the scene texture should be written to the output texture.
	bool bWriteAlphaChannel = false;

	// [Mobile Renderer Only] Writes FXAA luma into the output alpha so FXAA can fetch it
	bool bWriteFXAALumaInAlpha = false;

	// Configures the tonemapper to only perform gamma correction.
	bool bGammaOnly = false;

	// Whether to leave the final output in HDR.
	bool bOutputInHDR = false;

	bool bMetalMSAAHDRDecode = false;

	// Whether to get local exposure blurred log luminance from bloom alpha instead of a separate texture.
	bool bBlurredLogLumInBloomAlpha = false;

	// Returns whether ApplyParameters is supported by the tonemapper.
	static bool SupportsSceneColorApplyParametersBuffer(EShaderPlatform Platform);
};

FScreenPassTexture AddTonemapPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FTonemapInputs& Inputs);
void RenderMobileCustomResolve(FRHICommandList& RHICmdList, const FViewInfo& View, const int32 SubpassMSAASamples, FSceneTextures& SceneTextures);
void AddMobileCustomResolvePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, FSceneTextures& SceneTextures, FRDGTextureRef ViewFamilyTexture);
