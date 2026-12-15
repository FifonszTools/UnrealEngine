// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/IntPoint.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "SkyAtmosphereVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of the SkyAtmosphere.* visualization endpoints. */
USTRUCT(meta = (PythonType))
struct FSkyAtmosphereVisualizationResponseData
{
	GENERATED_BODY()

	/** The height of the atmosphere above the ground, in km. */
	UPROPERTY(meta = (PythonReadOnly))
	float AtmosphereHeightKm = 0.0f;

	/** The altitude of the view above the ground, in km: negative when the view is under the ground. */
	UPROPERTY(meta = (PythonReadOnly))
	float ViewAltitudeKm = 0.0f;

	/** The view's pre-exposure, which scales the luminance of the Hemisphere and SunElevation charts. */
	UPROPERTY(meta = (PythonReadOnly))
	float PreExposure = 1.0f;
};

/** FRequest::Parameters of the SkyAtmosphere.SunElevation endpoint. */
USTRUCT(meta = (PythonType))
struct FSkyAtmosphereSunElevationParameters
{
	GENERATED_BODY()

	/** The number of previews, from 1 to UE::Renderer::SkyAtmosphere::MaxSunElevationPreviewCount. */
	UPROPERTY(meta = (PythonReadWrite))
	int32 PreviewCount = 8;
};

namespace UE::Renderer::SkyAtmosphere
{
	inline const FLazyName HemisphereEndpoint(TEXT("SkyAtmosphere.Hemisphere"));
	inline const FLazyName SunElevationEndpoint(TEXT("SkyAtmosphere.SunElevation"));
	inline const FLazyName ExtinctionEndpoint(TEXT("SkyAtmosphere.Extinction"));

	/** The output of the SkyAtmosphere.* visualization endpoints. */
	inline const FLazyName VisualizationEndpointOutput(TEXT("Color"));

	/** The sizes of the charts at scale 1. The sun elevation chart is a row of previews of this size. */
	inline constexpr FIntPoint HemisphereChartSize(512, 512);
	inline constexpr FIntPoint SunElevationPreviewSize(128, 64);
	inline constexpr FIntPoint ExtinctionChartSize(256, 768);

	/** Keeps the sun elevation chart within the maximum texture size at scale 1. */
	inline constexpr int32 MaxSunElevationPreviewCount = 16;

	inline constexpr FIntPoint GetSunElevationChartSize(int32 PreviewCount)
	{
		return FIntPoint(SunElevationPreviewSize.X * PreviewCount, SunElevationPreviewSize.Y);
	}

	/** The height of the ground band at the bottom of the extinction chart at scale 1, included in ExtinctionChartSize. */
	inline constexpr int32 ExtinctionChartGroundHeight = 16;

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The sky atmosphere view mode of FRenderTargetViewModeCompositor: translates the VisualizeSkyAtmosphere show flag to requests for
 * the SkyAtmosphere.* visualization endpoints, and lays out the charts over the view with their labels.
 */
namespace UE::Renderer::SkyAtmosphere::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
