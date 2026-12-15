// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "PixelFormat.h"
#include "RenderGraphFwd.h"
#include "ScreenPass.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "TemporalUpscalerVisualization.generated.h"

class FViewInfo;
enum class EMainTAAPassConfig : uint8;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** Which temporal upscaler answered PostProcess.TemporalUpscaler. */
UENUM(meta = (PythonType))
enum class ETemporalUpscalerVisualizationType : uint8
{
	TAA,
	TSR,
	ThirdParty,
	MobileTSR,
};

/** FResponse::Data of PostProcess.TemporalUpscaler. */
USTRUCT(meta = (PythonType))
struct FTemporalUpscalerVisualizationResponseData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	ETemporalUpscalerVisualizationType Upscaler = ETemporalUpscalerVisualizationType::TAA;

	/** The debug name of the third party upscaler, empty for the others. */
	UPROPERTY(meta = (PythonReadOnly))
	FString ThirdPartyName;

	/** The resolution of the upscaler's scene color input, of which requests can get a crop at another scale. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint InputSize = FIntPoint::ZeroValue;

	UPROPERTY(meta = (PythonReadOnly))
	TEnumAsByte<enum EPixelFormat> InputFormat = PF_Unknown;

	/** The resolution of the upscaler's output, of which requests can get a crop at another scale. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint OutputSize = FIntPoint::ZeroValue;

	UPROPERTY(meta = (PythonReadOnly))
	TEnumAsByte<enum EPixelFormat> OutputFormat = PF_Unknown;

	/** The GPU memory of the upscaler's history, including the ping-pong copy when it has one. */
	UPROPERTY(meta = (PythonReadOnly))
	int64 HistorySizeBytes = 0;

	/** Whether the upscaler processes alpha (r.PostProcessing.PropagateAlpha). Unknown for third party upscalers. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bSupportsAlpha = false;

	/** The scale applied to the scene colors: divide by it for luminance. */
	UPROPERTY(meta = (PythonReadOnly))
	float PreExposure = 1.0f;
};

/** FResponse::Data of the PostProcess.TSR.* endpoints. */
USTRUCT(meta = (PythonType))
struct FTSRVisualizationResponseData
{
	GENERATED_BODY()

	/** The scale applied to the color: divide by it for luminance. */
	UPROPERTY(meta = (PythonReadOnly))
	float PreExposure = 1.0f;
};

namespace UE::Renderer::TemporalUpscaler
{
	inline const FLazyName VisualizationEndpoint(TEXT("PostProcess.TemporalUpscaler"));

	/** The outputs of PostProcess.TemporalUpscaler. */
	inline const FLazyName SceneDepthEndpointOutput(TEXT("SceneDepth"));
	inline const FLazyName SceneColorEndpointOutput(TEXT("SceneColor"));
	inline const FLazyName TranslucencyEndpointOutput(TEXT("Translucency"));
	inline const FLazyName FlickeringLumaEndpointOutput(TEXT("FlickeringLuma"));
	inline const FLazyName OutputEndpointOutput(TEXT("Output"));

	/** The inputs and outputs of the main temporal upscaler pass the endpoint answers with. */
	struct FEndpointInputs
	{
		EMainTAAPassConfig TAAConfig{};
		FScreenPassTexture SceneColor;
		FScreenPassTexture SceneDepth;
		FScreenPassTexture Translucency;
		FScreenPassTexture FlickeringLuma;
		FScreenPassTextureSlice Output;
	};

	/**
	 * Answers PostProcess.TemporalUpscaler. Called by post processing right after the main temporal upscaler, with null Inputs when the view
	 * has none.
	 */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FEndpointInputs* Inputs);
}

namespace UE::Renderer::TSR
{
	/** TSR's internal visualizations, one endpoint each, in the order of their values: TSRVisualize.usf's VisualizeId and r.TSR.Visualize. */
#define UE_TSR_VISUALIZATIONS(Op) \
	Op(HistorySampleCount) \
	Op(ParallaxDisocclusionMask) \
	Op(HistoryRejection) \
	Op(HistoryClamp) \
	Op(ResurrectionMask) \
	Op(ResurrectedColor) \
	Op(SpatialAntiAliasingMask) \
	Op(AntiFlickering) \
	Op(ReprojectionFieldSummary) \
	Op(ReprojectionFieldOffset) \
	Op(ReprojectionFieldOffsetCoverage) \
	Op(ReprojectionFieldAA) \
	Op(ReprojectionFieldNullJacobian) \
	Op(ReprojectionFieldClampedJacobian) \
	Op(ReprojectionFieldDilatedJacobian) \
	Op(ThinGeometry) \
	Op(Outline) \
	Op(OutlineHistory) \
	Op(OutlineDeltaV) \
	Op(OutlineValidityFlip)

	enum class EVisualization : int32
	{
#define UE_TSR_VISUALIZATION_ENUMERATOR(Name) Name,
		UE_TSR_VISUALIZATIONS(UE_TSR_VISUALIZATION_ENUMERATOR)
#undef UE_TSR_VISUALIZATION_ENUMERATOR
		MAX,
	};

	/** PostProcess.TSR.<Visualization>. */
	FName GetVisualizationEndpoint(EVisualization Visualization);

	/** The output of the PostProcess.TSR.* endpoints. */
	inline const FLazyName VisualizationEndpointOutput(TEXT("Color"));
}

/**
 * The temporal upscaler view modes of FRenderTargetViewModeCompositor: translates the VisualizeTemporalUpscaler show flag to requests for
 * PostProcess.TemporalUpscaler and the motion vector endpoints, and VisualizeTSR / r.TSR.Visualize to requests for the PostProcess.TSR.*
 * endpoints, and draws them as tile overviews or a single visualization over the view.
 */
namespace UE::Renderer::TemporalUpscaler::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
