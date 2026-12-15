// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PostProcess/TSROutline.h"
#include "ShowFlags/EditorShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"
#include "PostProcess/TemporalAA.h"
#include "PostProcess/PostProcessMaterial.h"
#include "PostProcess/PostProcessing.h"
#include "SceneRendering.h"
#include "MaterialShared.h"
#include "MaterialCachedData.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/OutlineLerpParameterNames.h"
#include "PostProcess/PostProcessRenderInputs.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"

TAutoConsoleVariable<int32> CVarTSROutline(
	TEXT("r.TSR.Outline"), 0,
	TEXT("Accumulates the outline of post process materials using the Outline Lerp node in its own geometry validated TSR history\n")
	TEXT("and recombines it with the color after the upscale (RGB mode only).\n")
	TEXT(" 0: off (default), the node behaves as Lerp + Max;\n")
	TEXT(" 1: on."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarTSROutlineQuality(
	TEXT("r.TSR.Outline.Quality"), 1,
	TEXT("Quality of the TSR outline.\n")
	TEXT(" 0: the outline history is kept at rendering resolution; lines are about one input pixel wide, cheaper at high upscale ratios;\n")
	TEXT(" 1: the outline history is kept at the resolution of the TSR color history; sharpest lines (default)."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<int32> CVarTSROutlineSlopeSource(
	TEXT("r.TSR.Outline.SlopeSource"), 1,
	TEXT("Where the depth slope of the outline geometric validation comes from.\n")
	TEXT(" 0: four scene depth taps in DecimateHistory;\n")
	TEXT(" 1: 8-bit slope written by DilateVelocity from the 3x3 it already loads (default)."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineHistorySampleCount(
	TEXT("r.TSR.Outline.HistorySampleCount"), 16.0f,
	TEXT("Samples the outline history accumulates per output pixel on static content (color: r.TSR.History.SampleCount).\n")
	TEXT("Clamped to 1x..16x of the color's. Higher: steadier static lines, slower response of lines not tied to geometry."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineRotationErrorMultiplier(
	TEXT("r.TSR.Outline.RotationErrorMultiplier"), 6.0f,
	TEXT("Geometric validation tolerance in units of the per pixel DeviceZ error, on top of the parallax disocclusion's local depth variation."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineSlopeTolerance(
	TEXT("r.TSR.Outline.SlopeTolerance"), 1.0f,
	TEXT("Pixels of local depth slope added to the geometric validation tolerance (grazing planes sample a different depth every frame)."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineVelocityWeightClampingSampleCount(
	TEXT("r.TSR.Outline.Velocity.WeightClampingSampleCount"), 4.0f,
	TEXT("Outline samples kept at >= r.TSR.Velocity.WeightClampingPixelSpeed of motion (default 4, like r.TSR.Velocity.WeightClampingSampleCount for the color).\n")
	TEXT(" <= 0: no velocity clamp; the shader receives a negative amplitude and keeps the full history under motion."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineRingFollowPixels(
	TEXT("r.TSR.Outline.RingFollowPixels"), 0.5f,
	TEXT("Moving silhouette ring texels reprojected within this many input pixels of the silhouette's motion keep a motion weighted history.\n")
	TEXT("Negative: off."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineResponsiveSampleCount(
	TEXT("r.TSR.Outline.ResponsiveSampleCount"), 2.0f,
	TEXT("Most samples the outline history keeps on responsive pixels (objects moving in world space, pixel-animated materials), in\n")
	TEXT("units of r.TSR.History.SampleCount: a contour slides over an animating surface, so its line history must follow the frame\n")
	TEXT("within a couple of frames in both directions (default 2, like r.TSR.Velocity.WeightClampingSampleCount). The node's Responsive\n")
	TEXT("input clamps the history to the current taps without this cap.\n")
	TEXT(" <= 0: no cap, the responsive clamp to the current taps' range alone."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineMovingObjectPixels(
	TEXT("r.TSR.Outline.MovingObjectPixels"), 0.5f,
	TEXT("A pixel whose object moves relative to the world by more than this many input pixels per frame (its reprojection against the\n")
	TEXT("camera-only reprojection of its depth), and the pixels next to it, are responsive: their line history follows the frame.\n")
	TEXT("Camera motion does not count. Motion is stored up to 4 pixels; larger values mark pixels at 4 or more. Negative: off."),
	ECVF_RenderThreadSafe);

TAutoConsoleVariable<float> CVarTSROutlineMovingSilhouetteThreshold(
	TEXT("r.TSR.Outline.MovingSilhouetteThreshold"), 0.05f,
	TEXT("Moving silhouette ring test: which depth dilation marks are treated as a silhouette moving relative to what is behind it.\n")
	TEXT(" >= 0: marks whose dilated velocity differs from a neighbor's by more than this many input pixels per frame (default 0.05:\n")
	TEXT("   above the velocity noise floor, below the slow parallax of distant silhouettes that trails with the reprojection edge test);\n")
	TEXT(" < 0: marks on a reprojection edge instead (no velocity loads, effective threshold about 0.1)."),
	ECVF_RenderThreadSafe);

bool IsOutlineSupported(EShaderPlatform Platform)
{
	return SupportsTSR(Platform) && IsFeatureLevelSupported(Platform, ERHIFeatureLevel::SM6);
}

bool IsTSROutlineEnabled(const FViewInfo& View)
{
	const int32 AlphaChannel = GetTSRMainPassConfig(View).AlphaChannel;
	const bool bSupportsAlpha = AlphaChannel >= 0 ? (AlphaChannel > 0) : IsPostProcessingWithAlphaChannelSupported();
	// RejectShading reads the RG8 outline history back through its UAV at quality 0; the typed load is optional on some RHIs.
	return IsOutlineSupported(View.GetShaderPlatform())
		&& UE::PixelFormat::HasCapabilities(PF_R8G8, EPixelFormatCapabilities::TypedUAVLoad)
		&& GetMainTAAPassConfig(View) == EMainTAAPassConfig::TSR
		&& !bSupportsAlpha
		&& CVarTSROutline.GetValueOnRenderThread() != 0
		&& View.Family->EngineShowFlags.As<FPostProcessShowFlags>().PostProcessing;
}

bool HasOutlineMaterialNode(const FMaterial& Material)
{
	return Material.GetCachedExpressionData().FindParameterIndex(EMaterialParameterType::Scalar, FMemoryImageMaterialParameterInfo(UE::Materials::OutlineLerp::GetLineScaleMaxParameterName())) != INDEX_NONE;
}

static FOutlineMaterialConstants GetTSROutlineMaterialConstants(const FViewInfo& View, const FMaterialRenderProxy* MaterialRenderProxy, const FMaterial& Material)
{
	// The render proxy answers for instance overrides; the material's cached data holds the node's own values.
	const bool bShowSelection = GIsEditor && View.Family && View.Family->EngineShowFlags.As<FEditorShowFlags>().Selection;
	const FMaterialRenderContext Context(MaterialRenderProxy, Material, bShowSelection);
	const FMaterialCachedExpressionData& CachedData = Material.GetCachedExpressionData();
	auto GetScalar = [&](FName Name, float& OutValue)
	{
		if (MaterialRenderProxy->GetScalarValue(FHashedMaterialParameterInfo(Name), &OutValue, Context))
		{
			return;
		}
		const int32 Index = CachedData.FindParameterIndex(EMaterialParameterType::Scalar, FMemoryImageMaterialParameterInfo(Name));
		if (Index != INDEX_NONE)
		{
			OutValue = CachedData.ScalarValues[Index];
		}
	};
	auto GetVector = [&](FName Name, FLinearColor& OutValue)
	{
		if (MaterialRenderProxy->GetVectorValue(FHashedMaterialParameterInfo(Name), &OutValue, Context))
		{
			return;
		}
		const int32 Index = CachedData.FindParameterIndex(EMaterialParameterType::Vector, FMemoryImageMaterialParameterInfo(Name));
		if (Index != INDEX_NONE)
		{
			OutValue = CachedData.VectorValues[Index];
		}
	};

	FOutlineMaterialConstants Constants;
	FLinearColor LuminanceFactors(Constants.LuminanceFactors.X, Constants.LuminanceFactors.Y, Constants.LuminanceFactors.Z);
	GetVector(UE::Materials::OutlineLerp::GetLuminanceFactorsParameterName(), LuminanceFactors);
	Constants.LuminanceFactors = FVector3f(LuminanceFactors.R, LuminanceFactors.G, LuminanceFactors.B);
	GetScalar(UE::Materials::OutlineLerp::GetDesaturationFractionParameterName(), Constants.DesaturationFraction);
	GetScalar(UE::Materials::OutlineLerp::GetLineScaleMaxParameterName(), Constants.LineScaleMax);
	Constants.LineScaleMax = FMath::Max(Constants.LineScaleMax, 0.001f);
	GetScalar(UE::Materials::OutlineLerp::GetFocusFadeRadiusParameterName(), Constants.FocusFadeRadius);
	Constants.FocusFadeRadius = Constants.FocusFadeRadius > 0.0f ? FMath::Max(Constants.FocusFadeRadius, 0.001f) : 0.0f;
	return Constants;
}

const FPostProcessMaterialRenderInput* FindOutlineMaterial(const FViewInfo& View, bool bManualStencilTest, TArrayView<const FPostProcessMaterialRenderInput* const> BeforeDOF, TArrayView<const FPostProcessMaterialRenderInput* const> AfterDOF, FOutlineMaterialConstants& OutConstants, bool& bOutStencilTest)
{
	bOutStencilTest = false;
	for (TArrayView<const FPostProcessMaterialRenderInput* const> Chain : { BeforeDOF, AfterDOF })
	{
		for (const FPostProcessMaterialRenderInput* MaterialInput : Chain)
		{
			if (!MaterialInput || !MaterialInput->bIsPostProcessMaterial)
			{
				continue;
			}
			// The material the post process pass will draw.
			const FMaterial* Material = GetPostProcessMaterialToRender(View, bManualStencilTest, MaterialInput->MaterialProxy);
			if (Material && HasOutlineMaterialNode(*Material) && !Material->GetBlendableOutputAlpha())
			{
				// Only materials that write the scene color; a UserSceneTexture writer's lines never reach it.
				const FMaterialRenderProxy* MaterialRenderProxy = MaterialInput->MaterialProxy;
				const FName UserSceneTextureOutput = MaterialRenderProxy->GetUserSceneTextureOutput(Material);
				if (!(UserSceneTextureOutput.IsNone() || UserSceneTextureOutput == FName(TEXT("SceneColor"))))
				{
					continue;
				}
				OutConstants = GetTSROutlineMaterialConstants(View, MaterialRenderProxy, *Material);
				bOutStencilTest = Material->IsStencilTestEnabled();
				return MaterialInput;
			}
		}
	}
	return nullptr;
}

FRDGTextureRef CreateOutlineSideOutput(FRDGBuilder& GraphBuilder, FIntPoint Extent, bool bClear)
{
	FRDGTextureRef Texture = GraphBuilder.CreateTexture(
		FRDGTextureDesc::Create2D(Extent, PF_R16_UINT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV),
		TEXT("TSR.Outline.SideOutput"));
	// Cleared to "no line" when a stencil test can leave texels unwritten.
	if (bClear)
	{
		const uint32 ClearValues[4] = { 0x00FFu, 0, 0, 0 };   // OUTLINE_SIDE_OUTPUT_CLEAR
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Texture), ClearValues);
	}
	return Texture;
}

float GetTSROutlineMovingSilhouetteThreshold()
{
	return CVarTSROutlineMovingSilhouetteThreshold.GetValueOnRenderThread();
}

int32 GetTSROutlineQuality()
{
	return CVarTSROutlineQuality.GetValueOnRenderThread() != 0 ? 1 : 0;
}

int32 GetTSROutlineSlopeSource()
{
	return CVarTSROutlineSlopeSource.GetValueOnRenderThread() != 0 ? 1 : 0;
}

float GetTSROutlineHistorySampleCount()
{
	return CVarTSROutlineHistorySampleCount.GetValueOnRenderThread();
}

float GetTSROutlineVelocityWeightClampingSampleCount()
{
	return CVarTSROutlineVelocityWeightClampingSampleCount.GetValueOnRenderThread();
}

void SetupTSROutlineParameters(
	FTSROutlineParameters& OutParameters,
	const FOutlineMaterialConstants& Constants,
	float ColorHistorySampleCount,
	float ColorHistoryHisteresis,
	float InvWeightClampingPixelSpeed,
	bool bValidPrevDepth,
	FRDGTextureRef SceneDepthTexture,
	FRDGTextureRef PrevDepthHistoryTexture,
	FIntRect PrevInputViewportRect)
{
	OutParameters.LuminanceFactors = Constants.LuminanceFactors;
	OutParameters.DesaturationFraction = Constants.DesaturationFraction;
	OutParameters.LineScaleMax = Constants.LineScaleMax;
	OutParameters.FocusFadeRadius = Constants.FocusFadeRadius;
	OutParameters.SampleCountMultiplier = FMath::Clamp(GetTSROutlineHistorySampleCount() / FMath::Max(ColorHistorySampleCount, 1.0f), 1.0f, 16.0f);

	const float VelocitySampleCount = GetTSROutlineVelocityWeightClampingSampleCount();
	OutParameters.WeightClampingPixelSpeedAmplitude = VelocitySampleCount > 0.0f ? FMath::Clamp(1.0f - VelocitySampleCount * ColorHistoryHisteresis, 0.0f, 1.0f) : -1.0f;
	OutParameters.RingFollowPixels = CVarTSROutlineRingFollowPixels.GetValueOnRenderThread();
	OutParameters.ResponsiveSampleCount = CVarTSROutlineResponsiveSampleCount.GetValueOnRenderThread();
	OutParameters.MovingObjectPixels = CVarTSROutlineMovingObjectPixels.GetValueOnRenderThread();
	OutParameters.MovingSilhouetteThreshold = CVarTSROutlineMovingSilhouetteThreshold.GetValueOnRenderThread();
	OutParameters.RotationErrorMultiplier = FMath::Max(CVarTSROutlineRotationErrorMultiplier.GetValueOnRenderThread(), 0.0f);
	OutParameters.SlopeMultiplier = FMath::Max(CVarTSROutlineSlopeTolerance.GetValueOnRenderThread(), 0.0f);
	OutParameters.Quality = GetTSROutlineQuality();
	OutParameters.SlopeSource = GetTSROutlineSlopeSource();
	OutParameters.InvWeightClampingPixelSpeed = InvWeightClampingPixelSpeed;
	OutParameters.HistoryHisteresis = ColorHistoryHisteresis;
	OutParameters.bValidPrevDepth = bValidPrevDepth ? 1 : 0;
	OutParameters.SceneDepthTexture = SceneDepthTexture;
	OutParameters.PrevDepthHistoryTexture = PrevDepthHistoryTexture;
	OutParameters.PrevDepthInfo = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(PrevDepthHistoryTexture->Desc.Extent, PrevInputViewportRect));
}
