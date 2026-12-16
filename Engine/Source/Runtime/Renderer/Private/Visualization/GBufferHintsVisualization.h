// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/IntPoint.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "GBufferHintsVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FRequest::Parameters of GBuffer.Pick. */
USTRUCT(meta = (PythonType))
struct FGBufferPickParameters
{
	GENERATED_BODY()

	/** The picked pixel, in UV of the view rect; any negative coordinate picks the view's center. */
	UPROPERTY(meta = (PythonReadWrite))
	FVector2D PickUV = FVector2D(-1.0, -1.0);
};

/** FResponse::Data of GBuffer.Pick. */
USTRUCT(meta = (PythonType))
struct FGBufferPickResponseData
{
	GENERATED_BODY()

	/** The picked pixel, relative to the view rect. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint PickPosition = FIntPoint::ZeroValue;

	/** Translation from world space to the translated world space of the picked position. */
	UPROPERTY(meta = (PythonReadOnly))
	FVector PreViewTranslation = FVector::ZeroVector;
};

namespace UE::Renderer::GBufferHints
{
	/** Computed by ComputeAdvice in PostProcessGBufferHints.usf. */
	inline const FLazyName AdviceEndpoint(TEXT("GBufferHints.Advice"));

	/** The output of GBufferHints.Advice. */
	inline const FLazyName AdviceEndpointOutput(TEXT("Advice"));

	/** The buffer layout is PackGBufferPick in PostProcessGBufferHints.usf. */
	inline const FLazyName PickEndpoint(TEXT("GBuffer.Pick"));

	/** The output of GBuffer.Pick. */
	inline const FLazyName PickEndpointOutput(TEXT("Pick"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The GBuffer hints view mode of FRenderTargetViewModeCompositor: translates the GBufferHints show flag to requests for
 * GBufferHints.Advice, and outlines the pixels with advice.
 */
namespace UE::Renderer::GBufferHints::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();

	/**
	 * The GBuffer picking view mode: translates r.PostProcessing.GBufferPicking to requests for GBuffer.Pick at the cursor,
	 * and prints the picked GBuffer values.
	 */
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreatePickingRenderTargetCompositor();
}
