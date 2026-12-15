// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Vector.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "IlluminanceMeterVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of IlluminanceMeter.SkyLight. */
USTRUCT(meta = (PythonType))
struct FIlluminanceMeterResponseData
{
	GENERATED_BODY()

	/** Resolution of the sky light cubemap the illuminance is integrated from. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 CubemapResolution = 0;

	/** The largest cubemap the hardware supports. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 HardwareCubemapMaxResolution = 0;

	/** r.SkyLight.CubemapMaxResolution. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 SkyLightCubemapMaxResolution = 0;

	/** Where the illuminance is measured. */
	UPROPERTY(meta = (PythonReadOnly))
	FVector CapturePosition = FVector::ZeroVector;
};

namespace UE::Renderer::IlluminanceMeter
{
	inline const FLazyName SkyLightEndpoint(TEXT("IlluminanceMeter.SkyLight"));

	inline const FLazyName IlluminanceOutput(TEXT("Illuminance"));
	inline const FLazyName IlluminanceMapOutput(TEXT("IlluminanceMap"));
	inline const FLazyName IlluminanceSphereOutput(TEXT("IlluminanceSphere"));
	inline const FLazyName SkyLightMapOutput(TEXT("SkyLightMap"));
	inline const FLazyName SkyLightSphereOutput(TEXT("SkyLightSphere"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The sky light illuminance view mode of FRenderTargetViewModeCompositor: translates the VisualizeSkyLightIlluminance show flag to
 * requests for IlluminanceMeter.SkyLight, and draws the maps and spheres with the illuminance printed above them.
 */
namespace UE::Renderer::IlluminanceMeter::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
