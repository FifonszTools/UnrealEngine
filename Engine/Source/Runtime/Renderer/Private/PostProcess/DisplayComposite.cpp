// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PostProcess/DisplayComposite.h"
#include "ShowFlags/PostProcessShowFlags.h"
#include "HDRHelper.h"
#include "PixelShaderUtils.h"
#include "PostProcess/PostProcessCombineLUTs.h"
#include "PostProcess/PostProcessing.h" // IsPostProcessingWithAlphaChannelSupported
#include "PostProcess/PostProcessTonemap.h"
#include "SceneRendering.h"
#include "SceneTextureParameters.h"
#include "SystemTextures.h"

FDisplayEncodingParameters GetDisplayEncodingParameters(const FViewInfo& View, EDisplayColorEncoding Encoding)
{
	FDisplayEncodingParameters Parameters;
	// The composites draw onto the image after post processing, so after any SDR scene was converted to HDR.
	Parameters.OutputDevice = GetDisplayOutputDeviceParameters(*View.Family);
	Parameters.TonemappingSDRInvEOTF = GetTonemappingSDRInvEOTF(View.FinalPostProcessSettings);
	Parameters.bDisplayGammaAdjusted = DoesTonemapperApplyDisplayGammaAdjustment(View.FinalPostProcessSettings);
	Parameters.DisplayColorEncoding = static_cast<uint32>(Encoding);
	// 1.0 white on HDR output devices, matching Slate UI.
	Parameters.UILuminance = HDRGetUILuminance(View.Family->RenderTargetHDRPaperWhiteInNits, Parameters.OutputDevice.OutputMaxLuminance);
	return Parameters;
}

class FDisplayCompositePS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FDisplayCompositePS);
	SHADER_USE_PARAMETER_STRUCT(FDisplayCompositePS, FGlobalShader);

	/** Flags the pass derives itself, in the bits above EDisplayCompositeFlags. */
	static constexpr uint32 FlagHasBackground = 1u << 16;
	static constexpr uint32 FlagProcessAlpha = 1u << 17;
	static_assert(sizeof(EDisplayCompositeFlags) == 2, "The derived flags must not overlap EDisplayCompositeFlags.");

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, BackgroundTexture)
		SHADER_PARAMETER(FIntPoint, BackgroundOffset)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, ForegroundTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, ForegroundSampler)
		SHADER_PARAMETER(FScreenTransform, SvPositionToForegroundTexel)
		SHADER_PARAMETER(FVector2f, ForegroundMin)
		SHADER_PARAMETER(FVector2f, ForegroundMax)
		SHADER_PARAMETER(FVector2f, ForegroundExtentInverse)
		SHADER_PARAMETER(uint32, Flags)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, EyeAdaptationBuffer)
		SHADER_PARAMETER(float, OneOverPreExposure)
		SHADER_PARAMETER(float, SceneReferredPeakLuminance)
		SHADER_PARAMETER(float, ForegroundWhiteNits)
		SHADER_PARAMETER(float, OpaqueAlpha)
		SHADER_PARAMETER_STRUCT_INCLUDE(FDisplayEncodingParameters, DisplayEncoding)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_STRAIGHT_ALPHA"), uint32(EDisplayCompositeFlags::StraightAlpha));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_OPAQUE"), uint32(EDisplayCompositeFlags::Opaque));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_SRGB"), uint32(EDisplayCompositeFlags::SRGB));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_MONOCHROME"), uint32(EDisplayCompositeFlags::Monochrome));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_DISPLAY_GAMMA"), uint32(EDisplayCompositeFlags::DisplayGamma));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_OUTPUT_DEVICE"), uint32(EDisplayCompositeFlags::OutputDevice));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_SCENE_REFERRED"), uint32(EDisplayCompositeFlags::SceneReferred));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_EXTENDED_SRGB"), uint32(EDisplayCompositeFlags::ExtendedSRGB));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_BT1886"), uint32(EDisplayCompositeFlags::BT1886));
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_HAS_BACKGROUND"), FlagHasBackground);
		OutEnvironment.SetDefine(TEXT("DISPLAY_COMPOSITE_FLAG_PROCESS_ALPHA"), FlagProcessAlpha);
	}
};

IMPLEMENT_GLOBAL_SHADER(FDisplayCompositePS, "/Engine/Private/DisplayComposite.usf", "MainPS", SF_Pixel);

void AddDisplayCompositePass(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	const FScreenPassTexture& Foreground,
	const FScreenPassRenderTarget& Output,
	EDisplayColorEncoding OutputEncoding,
	EDisplayCompositeFlags Flags,
	const FIntRect& ForegroundDestRect,
	const FScreenPassTexture& Background,
	float PreExposure)
{
	check(Foreground.IsValid() && Output.IsValid());
	check(!EnumHasAnyFlags(Flags, EDisplayCompositeFlags::SceneReferred)
		|| (!EnumHasAnyFlags(Flags, EDisplayCompositeFlags::SRGB | EDisplayCompositeFlags::ExtendedSRGB | EDisplayCompositeFlags::BT1886 | EDisplayCompositeFlags::DisplayGamma | EDisplayCompositeFlags::OutputDevice) && PreExposure > 0.0f));
	check(!Background.IsValid() || Background.ViewRect.Size() == Output.ViewRect.Size());

	const FIntPoint OutputSize = Output.ViewRect.Size();
	const bool bSceneReferred = EnumHasAnyFlags(Flags, EDisplayCompositeFlags::SceneReferred);

	// Bilinear filtering skips texels when minifying more than 2x: sample the smallest mip that isn't magnified.
	const FIntRect DestRect = ForegroundDestRect.Area() > 0 ? ForegroundDestRect : Output.ViewRect;
	const FVector2f Minification = FVector2f(Foreground.ViewRect.Size()) / FVector2f(DestRect.Size().ComponentMax(FIntPoint(1, 1)));
	const float LeastMinification = FMath::Min(Minification.X, Minification.Y);
	int32 MipIndex = LeastMinification > 1.0f ? FMath::Min(FMath::FloorToInt32(FMath::Log2(LeastMinification)), int32(Foreground.Texture->Desc.NumMips) - 1) : 0;
	// A mip texel straddling an edge of the view rect, e.g. of a crop, averages in texels outside it, which clamping can't remove: sample the
	// largest such mip the view rect is aligned to. The texture's edges are aligned to any mip, an odd sized level drops texels instead.
	const FIntPoint Extent = Foreground.Texture->Desc.Extent;
	const auto IsAlignedToMip = [&Foreground, Extent](int32 Mip)
	{
		const int32 Mask = (1 << Mip) - 1;
		const FIntRect& Rect = Foreground.ViewRect;
		return (Rect.Min.X & Mask) == 0 && (Rect.Min.Y & Mask) == 0
			&& ((Rect.Max.X & Mask) == 0 || Rect.Max.X >= Extent.X)
			&& ((Rect.Max.Y & Mask) == 0 || Rect.Max.Y >= Extent.Y);
	};
	while (MipIndex > 0 && !IsAlignedToMip(MipIndex))
	{
		--MipIndex;
	}
	const FIntPoint MipExtent = FIntPoint(Extent.X >> MipIndex, Extent.Y >> MipIndex).ComponentMax(FIntPoint(1, 1));
	// Mip texel i covers mip 0 texels [i, i + 1) << MipIndex, so the view rect maps to the mip by scaling, without rounding. The texels the
	// view rect touches bound the filter: an odd sized mip level drops the last texel of the level above.
	const float MipScale = 1.0f / float(1 << MipIndex);
	const FIntRect MipViewRect(FIntPoint::DivideAndRoundDown(Foreground.ViewRect.Min, 1 << MipIndex),
		FIntPoint::DivideAndRoundUp(Foreground.ViewRect.Max, 1 << MipIndex).ComponentMin(MipExtent));

	FDisplayCompositePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FDisplayCompositePS::FParameters>();
	PassParameters->BackgroundTexture = Background.IsValid() ? Background.Texture : GSystemTextures.GetBlackDummy(GraphBuilder);
	PassParameters->BackgroundOffset = Background.ViewRect.Min - Output.ViewRect.Min;

	PassParameters->ForegroundTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::CreateForMipLevel(Foreground.Texture, MipIndex));
	PassParameters->ForegroundSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
	PassParameters->SvPositionToForegroundTexel = FScreenTransform::SvPositionToViewportUV(DestRect)
		* FScreenTransform::ChangeTextureBasisFromTo(FScreenPassTextureViewport(Foreground), FScreenTransform::ETextureBasis::ViewportUV, FScreenTransform::ETextureBasis::TexelPosition)
		* MipScale;
	PassParameters->ForegroundMin = FVector2f(MipViewRect.Min);
	PassParameters->ForegroundMax = FVector2f(MipViewRect.Max);
	PassParameters->ForegroundExtentInverse = FVector2f(1.0f / MipExtent.X, 1.0f / MipExtent.Y);
	PassParameters->Flags = uint32(Flags)
		| (Background.IsValid() ? FDisplayCompositePS::FlagHasBackground : 0u)
		| (IsPostProcessingWithAlphaChannelSupported() ? FDisplayCompositePS::FlagProcessAlpha : 0u);
	// Scene color alpha is inverted (0 is opaque), unless post processing inverted it back, see EngineShowFlags.AlphaInvert.
	PassParameters->OpaqueAlpha = View.Family->EngineShowFlags.As<FPostProcessShowFlags>().AlphaInvert ? 1.0f : 0.0f;
	PassParameters->DisplayEncoding = GetDisplayEncodingParameters(View, OutputEncoding);

	PassParameters->EyeAdaptationBuffer = GraphBuilder.CreateSRV(bSceneReferred ? GetEyeAdaptationBuffer(GraphBuilder, View)
		: GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(FVector4f)));
	PassParameters->OneOverPreExposure = 1.0f / PreExposure;
	// The tone scale takes the peak in nits of 100 nit white, while the composite shows 1.0 at UILuminance on HDR output devices.
	const bool bOutputIsHDR = OutputEncoding == EDisplayColorEncoding::OutputDevice && PassParameters->DisplayEncoding.OutputDevice.bOutputDeviceIsHDR;
	// UILuminance is 0 with r.HDR.UI.Level 0, which the clamp maps to the highest peak.
	PassParameters->SceneReferredPeakLuminance = bOutputIsHDR
		? FMath::Clamp(100.0f * PassParameters->DisplayEncoding.OutputDevice.OutputMaxLuminance / FMath::Max(PassParameters->DisplayEncoding.UILuminance, UE_SMALL_NUMBER), 100.0f, 10000.0f)
		: 100.0f;
	// Extended sRGB and BT.1886 are SDR-referred: 1.0 is paper white, which their HDR conversion maps to its own luminance.
	PassParameters->ForegroundWhiteNits = PassParameters->DisplayEncoding.UILuminance;
	if (bOutputIsHDR && EnumHasAnyFlags(Flags, EDisplayCompositeFlags::ExtendedSRGB))
	{
		PassParameters->ForegroundWhiteNits = GetAfterTonemapMaterialsPaperWhiteNits(View);
	}
	else if (bOutputIsHDR && EnumHasAnyFlags(Flags, EDisplayCompositeFlags::BT1886))
	{
		PassParameters->ForegroundWhiteNits = GetSDRSceneToHDRPaperWhiteNits(View);
	}
	PassParameters->RenderTargets[0] = FRenderTargetBinding(Output.Texture, ERenderTargetLoadAction::ELoad);

	TShaderMapRef<FDisplayCompositePS> PixelShader(View.ShaderMap);
	FPixelShaderUtils::AddFullscreenPass(
		GraphBuilder,
		View.ShaderMap,
		RDG_EVENT_NAME("DisplayComposite %dx%d", OutputSize.X, OutputSize.Y),
		PixelShader,
		PassParameters,
		Output.ViewRect);
}
