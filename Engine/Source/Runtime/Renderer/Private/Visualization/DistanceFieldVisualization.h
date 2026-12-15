// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "DistanceFieldVisualization.generated.h"

class FRDGBuilder;
class FRDGTexture;
class FSceneRenderer;
class FSceneViewFamily;
class FViewInfo;
struct FSceneTextures;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** Optional FRequest::Parameters of DistanceField.MeshSDF. */
USTRUCT(meta = (PythonType))
struct FMeshDistanceFieldVisualizationParameters
{
	GENERATED_BODY()

	/** Shade the surfaces in grey, rather than with their object's color. */
	UPROPERTY(meta = (PythonReadWrite))
	bool bMonochrome = false;
};

/** FResponse::Data of DistanceField.MeshSDF and DistanceField.GlobalSDF. */
USTRUCT(meta = (PythonType))
struct FDistanceFieldVisualizationResponseData
{
	GENERATED_BODY()

	/** The view's pre-exposure, which the color is multiplied by. */
	UPROPERTY(meta = (PythonReadOnly))
	float PreExposure = 1.0f;
};

namespace UE::Renderer::DistanceField
{
	inline const FLazyName MeshSDFEndpoint(TEXT("DistanceField.MeshSDF"));
	inline const FLazyName GlobalSDFEndpoint(TEXT("DistanceField.GlobalSDF"));

	/** The output of DistanceField.MeshSDF and DistanceField.GlobalSDF. */
	inline const FLazyName ColorEndpointOutput(TEXT("Color"));

	inline const FLazyName AOEndpoint(TEXT("DistanceField.AO"));

	/** The output of DistanceField.AO. */
	inline const FLazyName AOEndpointOutput(TEXT("AmbientOcclusion"));

	/**
	 * Whether a view of the family requests the endpoint. The scene update of the first render prepares the distance fields for all renders,
	 * so this alone misses the requests of the view mode compositors of the other renders; their show flags stand in for those.
	 */
	bool IsEndpointRequested(const FSceneViewFamily& ViewFamily, FName Endpoint);

	/**
	 * Answers DistanceField.AO for a view, from the bent normal of the distance field lighting that's just been rendered for it.
	 * Called by FDistanceFieldSceneRenderer::RenderDistanceFieldLighting, so the endpoint shows the occlusion the render uses, and the AO history
	 * isn't updated a second time.
	 */
	void RespondToAOEndpointRequests(FRDGBuilder& GraphBuilder, FViewInfo& View, const FSceneTextures& SceneTextures, FRDGTexture* BentNormal);

	/**
	 * Answers DistanceField.AO for the views the render's distance field lighting didn't answer it for, rendering that lighting just for the
	 * endpoint if requested. Called by the deferred shading renderer once its lighting is done, before translucency may change the scene depth.
	 */
	void RespondToAOEndpointRequests(FRDGBuilder& GraphBuilder, FSceneRenderer& SceneRenderer, const FSceneTextures& SceneTextures);

	/** Answers DistanceField.MeshSDF and DistanceField.GlobalSDF after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The distance field view modes of FRenderTargetViewModeCompositor: translates the VisualizeGlobalDistanceField, VisualizeMeshDistanceFields
 * and VisualizeDistanceFieldAO show flags to requests, and draws the response over the view.
 */
namespace UE::Renderer::DistanceField::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
