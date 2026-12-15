// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "CSMOverlayVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;
class FViewInfo;
struct FMinimalSceneTextures;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of Shadow.CSM.Cascades. */
USTRUCT(meta = (PythonType))
struct FCSMCascadesResponseData
{
	GENERATED_BODY()

	/** The view depth at which each near cascade ends, in cm. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> CascadeEndDepths;

	/** The view depth at which each far cascade ends, in cm. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> FarCascadeEndDepths;

	/**
	 * Per near cascade: 1 when its depth was rendered this frame. With r.Shadow.CSMShadowDepthReuse, it goes down to 0 over the
	 * reuse interval, or is 0.5 while the depth is reused in validity mode.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> CascadeFreshness;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> FarCascadeFreshness;
};

namespace UE::Renderer::CSMOverlay
{
	inline const FLazyName Endpoint(TEXT("Shadow.CSM.Cascades"));
	inline const FLazyName CascadesOutput(TEXT("Cascades"));

	/** The value of the Cascades output for pixels outside all cascades. */
	inline constexpr uint32 NoCascade = 8;

	/** Whether a request for the endpoint needs the forward directional light shadow data and the scene depth. */
	bool HasEndpointRequest(const FViewInfo& View);

	/** Answers the endpoint requests, at the stage of the frame where the scene depth and shadow cascades are final. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer, const FMinimalSceneTextures& SceneTextures);
}

/**
 * The CSM overlay view mode of FRenderTargetViewModeCompositor: translates r.Shadow.VisualizeCSMOverlay to requests for
 * Shadow.CSM.Cascades, and colors each pixel by its cascade, with a legend.
 */
namespace UE::Renderer::CSMOverlay::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
