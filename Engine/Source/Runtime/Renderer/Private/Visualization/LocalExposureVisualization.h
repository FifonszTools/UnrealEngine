// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PostProcess/PostProcessEndpoints.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "LocalExposureVisualization.generated.h"

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of the PostProcess.LocalExposure.* endpoints. */
USTRUCT(meta = (PythonType))
struct FLocalExposureVisualizationResponseData
{
	GENERATED_BODY()

	/** The encoding of the Color output: the post processing chain's scene color's for modes drawn over it, else the mode's own. */
	UPROPERTY(meta = (PythonReadOnly))
	EDisplayColorEncoding Encoding = EDisplayColorEncoding::OutputDevice;
};

/** FResponse::Data of PostProcess.LocalExposure.Exposure. */
USTRUCT(meta = (PythonType))
struct FLocalExposureExposureResponseData : public FLocalExposureVisualizationResponseData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	float HighlightContrastScale = 1.0f;

	UPROPERTY(meta = (PythonReadOnly))
	float ShadowContrastScale = 1.0f;
};

/** FResponse::Data of PostProcess.LocalExposure.Thresholds. */
USTRUCT(meta = (PythonType))
struct FLocalExposureThresholdsResponseData : public FLocalExposureVisualizationResponseData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	float HighlightThreshold = 0.0f;

	UPROPERTY(meta = (PythonReadOnly))
	float ShadowThreshold = 0.0f;
};

namespace UE::Renderer::LocalExposure
{
	/** Offered with either local exposure method. */
	inline const FLazyName ExposureEndpoint(TEXT("PostProcess.LocalExposure.Exposure"));
	inline const FLazyName ThresholdsEndpoint(TEXT("PostProcess.LocalExposure.Thresholds"));

	/** Offered with the bilateral grid method. */
	inline const FLazyName BaseLuminanceEndpoint(TEXT("PostProcess.LocalExposure.BaseLuminance"));
	inline const FLazyName DetailLuminanceEndpoint(TEXT("PostProcess.LocalExposure.DetailLuminance"));
	inline const FLazyName GridValidityEndpoint(TEXT("PostProcess.LocalExposure.GridValidity"));

	/** Offered with the exposure fusion method. */
	inline const FLazyName FusionBaseEndpoint(TEXT("PostProcess.LocalExposure.FusionBase"));
	inline const FLazyName FusionShadowsEndpoint(TEXT("PostProcess.LocalExposure.FusionShadows"));
	inline const FLazyName FusionHighlightsEndpoint(TEXT("PostProcess.LocalExposure.FusionHighlights"));
	inline const FLazyName FusionWeightsEndpoint(TEXT("PostProcess.LocalExposure.FusionWeights"));

	/** The output of the PostProcess.LocalExposure.* endpoints. */
	inline const FLazyName VisualizationEndpointOutput(TEXT("Color"));
}

/**
 * The local exposure view mode of FRenderTargetViewModeCompositor: translates the VisualizeLocalExposure show flag and
 * r.LocalExposure.VisualizationMode to requests for the PostProcess.LocalExposure.* endpoints, and draws the result over the view,
 * or the overview tiles with their labels.
 */
namespace UE::Renderer::LocalExposure::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
