// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Vector2D.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "DepthOfFieldVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of DepthOfField.Focus. */
USTRUCT(meta = (PythonType))
struct FDepthOfFieldFocusResponseData
{
	GENERATED_BODY()

	/** In world units. */
	UPROPERTY(meta = (PythonReadOnly))
	float FocalDistance = 0.0f;

	/** Past the focal distance, in world units. */
	UPROPERTY(meta = (PythonReadOnly))
	float FocalRegion = 0.0f;

	/** In world units. */
	UPROPERTY(meta = (PythonReadOnly))
	float NearTransitionRegion = 0.0f;

	/** In world units. */
	UPROPERTY(meta = (PythonReadOnly))
	float FarTransitionRegion = 0.0f;

	UPROPERTY(meta = (PythonReadOnly))
	float Fstop = 0.0f;

	/** Kilometers for 50% depth blur. */
	UPROPERTY(meta = (PythonReadOnly))
	float DepthBlurAmount = 0.0f;

	/** In pixels at 1920 wide. */
	UPROPERTY(meta = (PythonReadOnly))
	float DepthBlurRadius = 0.0f;

	/** In degrees. */
	UPROPERTY(meta = (PythonReadOnly))
	FVector2f FieldOfView = FVector2f::ZeroVector;

	/** In millimeters. */
	UPROPERTY(meta = (PythonReadOnly))
	float FocalLength = 0.0f;

	UPROPERTY(meta = (PythonReadOnly))
	float Squeeze = 1.0f;

	/** In millimeters. */
	UPROPERTY(meta = (PythonReadOnly))
	FVector2f SensorSize = FVector2f::ZeroVector;
};

namespace UE::Renderer::DepthOfField
{
	inline const FLazyName FocusEndpoint(TEXT("DepthOfField.Focus"));

	/** The output of DepthOfField.Focus. */
	inline const FLazyName FocusEndpointOutput(TEXT("Focus"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The depth of field view mode of FRenderTargetViewModeCompositor: translates the VisualizeDOF show flag to requests for
 * DepthOfField.Focus, and draws the near out-of-focus areas in green and the far ones in blue, over the scene's luminance.
 */
namespace UE::Renderer::DepthOfField::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
