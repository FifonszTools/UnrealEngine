// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ColorManagement/ColorSpace.h"

// Standard luminance anchors (cd/m^2). The scRGB, HDR Reference White, and PQ values must match their
// counterparts in GammaCorrectionCommon.ush.
inline constexpr float UE_SCRGB_WHITE_NITS = 80.f;					// scRGB D65 white
inline constexpr float UE_BT1886_WHITE_NITS = 100.f;				// BT.1886 HDTV reference white; the shader working-unit scale (LinearToNitsScale in TonemapCommon.ush)
inline constexpr float UE_HDR_REFERENCE_WHITE_NITS = 203.f;			// BT.2408 HDR Reference White: the display-referred luminance of SDR diffuse white in HDR
inline constexpr float UE_HDR_DEFAULT_MAX_LUMINANCE_NITS = 1000.f;	// default HDR display peak: the nominal display of BT.2408's guidance, and HGIG Category 2 MaxToneMapLuminance
inline constexpr float UE_PQ_WHITE_NITS = 10000.f;					// PQ (ST 2084) signal maximum

RENDERCORE_API bool IsHDREnabled();
RENDERCORE_API bool IsHDRAllowed();

RENDERCORE_API bool IsDefaultBackBufferLinearSDR();

RENDERCORE_API void HDRGetMetaData(EDisplayOutputFormat& OutDisplayOutputFormat, EDisplayColorGamut& OutDisplayColorGamut, bool& OutbHDRSupported,
								   const FVector2D& WindowTopLeft, const FVector2D& WindowBottomRight, void* OSWindow);

struct FHDRMetaData
{
	EDisplayOutputFormat DisplayOutputFormat;
	EDisplayColorGamut DisplayColorGamut;
	float MinimumLuminanceInNits;
	float MaximumLuminanceInNits;
	float MaximumFullFrameLuminanceInNits;
	float HDRPaperWhiteInNits;
	UE::Color::FColorSpace LimitingColorSpace;
	bool bHDRSupported;
};
RENDERCORE_API void HDRGetMetaDataForWindow(FHDRMetaData& OutHDRMetaData, const FVector2D& WindowTopLeft, const FVector2D& WindowBottomRight, void* OSWindow);

RENDERCORE_API void HDRConfigureCVars(bool bIsHDREnabled, uint32 DisplayNits, bool bFromGameSettings);

/**
 * Re-targets a display-referred luminance level from one display peak to another through the ACES 2.0 tone
 * scale: the level is inverted against the source peak's curve and the recovered scene level is evaluated at
 * the target peak's curve. Identity when the peaks match. The evaluation level is capped below the source
 * peak, where the inverse saturates; levels above the cap re-target by the cap's factor.
 */
RENDERCORE_API float HDRRetargetLuminance(float LuminanceInNits, float FromPeakInNits, float ToPeakInNits);

/**
 * Returns UI white in nits using the HDR UI settings.
 * MaxLuminanceInNits is the tonemapping peak; 0 means unknown.
 */
RENDERCORE_API float HDRGetUILuminance(float HDRPaperWhiteInNits, float MaxLuminanceInNits);

/** Custom render targets can supply legacy values without going through the display CVar. */
inline constexpr EDisplayOutputFormat HDRResolveDisplayOutputFormat(EDisplayOutputFormat OutputFormat)
{
	switch (OutputFormat)
	{
	case EDisplayOutputFormat::SDR_Rec709_DEPRECATED:
		return EDisplayOutputFormat::SDR_sRGB;
	case EDisplayOutputFormat::HDR_ACES_2000nit_ST2084_DEPRECATED:
		return EDisplayOutputFormat::HDR_ST2084;
	case EDisplayOutputFormat::HDR_ACES_2000nit_ScRGB_DEPRECATED:
		return EDisplayOutputFormat::HDR_scRGB;
	default:
		return OutputFormat;
	}
}

RENDERCORE_API EDisplayOutputFormat HDRGetDefaultDisplayOutputFormat();
RENDERCORE_API EDisplayColorGamut HDRGetDefaultDisplayColorGamut();
RENDERCORE_API float HDRGetDisplayMaximumLuminance();
RENDERCORE_API void HDRAddCustomMetaData(void* OSWindow, EDisplayOutputFormat DisplayOutputFormat, EDisplayColorGamut DisplayColorGamut, bool bHDREnabled);
RENDERCORE_API void HDRRemoveCustomMetaData(void* OSWindow);
RENDERCORE_API FMatrix44f GamutToXYZMatrix(EDisplayColorGamut ColorGamut);
RENDERCORE_API FMatrix44f XYZToGamutMatrix(EDisplayColorGamut ColorGamut);
RENDERCORE_API void ConvertPixelDataToSCRGB(TArray<FLinearColor>& InOutRawPixels, EDisplayOutputFormat Pixelformat);

struct FDisplayInformation
{
	FIntRect DesktopCoordinates = FIntRect(0, 0, 0, 0);
	bool bHDRSupported = false;
	/** Internal panel: the luminance values below track the OS brightness setting rather than fixed panel capability. */
	bool bInternalPanel = false;
	float MinimumLuminanceInNits = 0.f;
	float MaximumLuminanceInNits = UE_BT1886_WHITE_NITS;
	float MaximumFullFrameLuminanceInNits = UE_BT1886_WHITE_NITS;
	float HDRPaperWhiteInNits = UE_HDR_REFERENCE_WHITE_NITS;
	UE::Color::FColorSpace LimitingColorSpace = UE::Color::FColorSpace::GetSRGB();
};

using FDisplayInformationArray = TArray<FDisplayInformation>;

struct FACESTonemapParams
{
	// Default Values such as MinLuminanceLog10=-4, MidLuminance=15, MaxLuminance=1000, SceneColorMultiplier=1.5
	FACESTonemapParams()
	: ACESMinMaxData(2.50898620e-06f, 1e-4f, 692.651123f, 1000.0f)
	, ACESMidData(0.0822144598f, 4.80000019f, 1.55f, 1.0f)
	, ACESCoefsLow_0(-4.00000000f, -4.00000000f, -3.15737653f, -0.485249996f)
	, ACESCoefsHigh_0(-0.332863420f, 1.69534576f, 2.75812411f, 3.00000000f)
	, ACESCoefsLow_4(1.84773231f)
	, ACESCoefsHigh_4(3.0f)
	, ACESSceneColorMultiplier(1.5f)
	, ACESGamutCompression(0.0f)
	{

	}
	FVector4f ACESMinMaxData;
	FVector4f ACESMidData;
	FVector4f ACESCoefsLow_0;
	FVector4f ACESCoefsHigh_0;
	float ACESCoefsLow_4;
	float ACESCoefsHigh_4;
	float ACESSceneColorMultiplier;
	float ACESGamutCompression;
};

UE_DEPRECATED(all, "For internal use only.")
RENDERCORE_API FACESTonemapParams HDRGetACESTonemapParams();

template<class FACESTonemapParametersType>
inline void GetACESTonemapParameters(FACESTonemapParametersType& ACESTonemapParameters)
{
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FACESTonemapParams TonemapperParams = HDRGetACESTonemapParams();
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
	
	ACESTonemapParameters.ACESMinMaxData = TonemapperParams.ACESMinMaxData;
	ACESTonemapParameters.ACESMidData = TonemapperParams.ACESMidData;
	ACESTonemapParameters.ACESCoefsLow_0 = TonemapperParams.ACESCoefsLow_0;
	ACESTonemapParameters.ACESCoefsHigh_0 = TonemapperParams.ACESCoefsHigh_0;
	ACESTonemapParameters.ACESCoefsLow_4 = TonemapperParams.ACESCoefsLow_4;
	ACESTonemapParameters.ACESCoefsHigh_4 = TonemapperParams.ACESCoefsHigh_4;
	ACESTonemapParameters.ACESSceneColorMultiplier = TonemapperParams.ACESSceneColorMultiplier;
	ACESTonemapParameters.ACESGamutCompression = FMath::Clamp(TonemapperParams.ACESGamutCompression, 0.0f, 1.0f);
}
