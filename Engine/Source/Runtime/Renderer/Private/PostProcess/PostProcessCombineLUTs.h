// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HDRHelper.h"
#include "ScreenPass.h"

struct FPostProcessSettings;

BEGIN_SHADER_PARAMETER_STRUCT(FColorRemapParameters, )
	SHADER_PARAMETER(FVector3f, MappingPolynomial)
END_SHADER_PARAMETER_STRUCT()

FColorRemapParameters GetColorRemapParameters();

/** Splits HDR paper white scaling between scene exposure and display luminance while retaining the output peak. */
struct FHDRPaperWhiteScale
{
	/** Scene multiplier for non-HDR output or scaling beyond the tone scale limits. */
	float SceneScale = 1.f;
	/** Multiplier on the tone scale's output; brings ToneScaleMaxLuminance back to the output peak. */
	float DisplayScale = 1.f;
	/** Peak luminance in nits that the tone scale targets. */
	float ToneScaleMaxLuminance = UE_HDR_DEFAULT_MAX_LUMINANCE_NITS;
};

/** PaperWhiteRatio is paper white relative to HDR reference white. */
FHDRPaperWhiteScale GetHDRPaperWhiteScale(float PaperWhiteRatio, float OutputMaxLuminance, bool bOutputDeviceIsHDR);

FRDGTextureRef AddCombineLUTPass(FRDGBuilder& GraphBuilder, const FViewInfo& View);

// Inverse EOTF used by the tonemapper for SDR output devices (TONEMAPPING_SDR_INVEOTF_* in TonemapCommon.ush).
uint32 GetTonemappingSDRInvEOTF(const FPostProcessSettings& Settings);

// Whether the tonemapper applies the display gamma adjustment (InverseGamma.y) on SDR output devices.
bool DoesTonemapperApplyDisplayGammaAdjustment(const FPostProcessSettings& Settings);
