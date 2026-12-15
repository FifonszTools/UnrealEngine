// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "ShadingModelVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of ShadingModels.ID. */
USTRUCT(meta = (PythonType))
struct FShadingModelIDResponseData
{
	GENERATED_BODY()

	/** Bit N is set when shading model N (EMaterialShadingModel) is rendered in the view, as tracked on the CPU. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 ShadingModelMask = 0;
};

namespace UE::Renderer::ShadingModels
{
	inline const FLazyName IDEndpoint(TEXT("ShadingModels.ID"));

	/** The output of ShadingModels.ID. */
	inline const FLazyName IDEndpointOutput(TEXT("ID"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The shading model view mode of FRenderTargetViewModeCompositor: translates the VisualizeShadingModels show flag to requests for
 * ShadingModels.ID, and draws each pixel in the color of its shading model, with a legend.
 */
namespace UE::Renderer::ShadingModels::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
