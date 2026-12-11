// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PostProcess/PostProcessEndpoints.h"
#include "PostProcess/PostProcessTonemap.h"
#include "ScreenPass.h"

class FViewInfo;

/**
 * Parameters to decode and encode display-referred color, and to bring linear Rec.709 color into the same space, see
 * DisplayEncoding.ush.
 */
BEGIN_SHADER_PARAMETER_STRUCT(FDisplayEncodingParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FTonemapperOutputDeviceParameters, OutputDevice)
	SHADER_PARAMETER(uint32, TonemappingSDRInvEOTF)
	SHADER_PARAMETER(uint32, bDisplayGammaAdjusted)
	SHADER_PARAMETER(uint32, DisplayColorEncoding)
	SHADER_PARAMETER(float, UILuminance)
END_SHADER_PARAMETER_STRUCT()

FDisplayEncodingParameters GetDisplayEncodingParameters(const FViewInfo& View, EDisplayColorEncoding Encoding);

/** How AddDisplayCompositePass reads the foreground. */
enum class EDisplayCompositeFlags : uint16
{
	/** Linear premultiplied color (Rec.709 primaries, 1.0 = SDR reference white), coverage in alpha, like the authoring overlay. */
	None = 0,

	/** Color isn't premultiplied by alpha. */
	StraightAlpha = 1 << 0,

	/** Alpha is ignored: the foreground covers what it's composited over. */
	Opaque = 1 << 1,

	/** Color holds sRGB encoded values, e.g. false colors meant to be shown as is on an SDR display. */
	SRGB = 1 << 2,

	/** The foreground's red channel is shown as grey, e.g. for single channel textures or depth. */
	Monochrome = 1 << 3,

	/**
	 * Color holds values encoded with the view's display gamma (View.InverseGamma), see EDisplayColorEncoding::DisplayGamma.
	 * Values are decoded after mip selection, so a foreground with mips must have been filtered as linear values.
	 */
	DisplayGamma = 1 << 4,

	/**
	 * Color holds values encoded for the view's output device, as the tonemapper writes them, see EDisplayColorEncoding::OutputDevice.
	 * They're decoded to the output device's linear color, not Rec.709, so the output should be in the same encoding, e.g. scene color
	 * redrawn scaled. Decoded after mip selection, like DisplayGamma.
	 */
	OutputDevice = 1 << 5,

	/**
	 * Color is scene-referred linear (Rec.709 primaries) multiplied by the PreExposure passed with it, e.g. lighting, as the scene-referred
	 * endpoints report it. It's shown with the exposure the view's tonemapper applied this frame and a fixed neutral tone scale: the ACES 2.0
	 * tone scale for the output's peak luminance, applied to a hue preserving norm of the color. The view's color grading, tone curve and
	 * other artistic settings don't apply, so the visualization doesn't depend on them. Applied after filtering.
	 */
	SceneReferred = 1 << 6,

	/**
	 * Color holds extended sRGB values: sRGB encoded with paper white at 1.0, keeping values above it and below 0 (mirrored around 0), e.g.
	 * SDR-referred color that's converted to HDR later. Unlike SRGB, which clamps to [0, 1]. On HDR output devices, 1.0 shows at the paper
	 * white of that conversion (GetAfterTonemapMaterialsPaperWhiteNits), not UILuminance.
	 */
	ExtendedSRGB = 1 << 7,

	/**
	 * Color holds BT.1886 values: gamma 2.4 with paper white at 1.0, clipped to [0, 1], e.g. SDR scene color that's converted to HDR later
	 * (r.HDR.Display.SDRScene). On HDR output devices, 1.0 shows at the paper white of that conversion (GetSDRSceneToHDRPaperWhiteNits).
	 */
	BT1886 = 1 << 8,
};
ENUM_CLASS_FLAGS(EDisplayCompositeFlags);

/**
 * Composites Foreground over the display-referred color in Background, blending in linear space and applying the view's display transform
 * to the foreground, so it shows the same on any output device, and writes the result into Output's view rect. Background's view rect is
 * the same size as Output's and maps to it texel for texel; without a background, the foreground is composited over opaque black. Output
 * isn't read, so it can be a back buffer that can be neither sampled nor copied from. Foreground.ViewRect is stretched over
 * ForegroundDestRect, in texels of Output's texture, or over Output.ViewRect when it's empty, filtered from the foreground's mips when it's
 * minified, from those its view rect is aligned to. Only Output.ViewRect is drawn. PreExposure is that of a SceneReferred foreground.
 */
void AddDisplayCompositePass(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	const FScreenPassTexture& Foreground,
	const FScreenPassRenderTarget& Output,
	EDisplayColorEncoding OutputEncoding,
	EDisplayCompositeFlags Flags = EDisplayCompositeFlags::None,
	const FIntRect& ForegroundDestRect = FIntRect(),
	const FScreenPassTexture& Background = FScreenPassTexture(),
	float PreExposure = 1.0f);
