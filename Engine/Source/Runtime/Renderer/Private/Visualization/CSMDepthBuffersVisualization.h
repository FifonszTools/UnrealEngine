// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "CSMDepthBuffersVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** A cascade in FCSMDepthBuffersResponseData. */
USTRUCT(meta = (PythonType))
struct FCSMDepthBufferCascade
{
	GENERATED_BODY()

	/** The output holding the cascade's depth. */
	UPROPERTY(meta = (PythonReadOnly))
	FName Output;

	/** A display name, e.g. "Cascade 1 (dynamic)". */
	UPROPERTY(meta = (PythonReadOnly))
	FString Label;

	/** The cascade index, counted separately for the near and the far cascades. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 CascadeIndex = 0;

	UPROPERTY(meta = (PythonReadOnly))
	bool bFarCascade = false;

	/** Holds only the dynamic primitives, with r.Shadow.CSMShadowDepthReuse.SeparateDynamic 1. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bDynamicOnly = false;
};

/** FResponse::Data of Shadow.CSM.DepthBuffers. */
USTRUCT(meta = (PythonType))
struct FCSMDepthBuffersResponseData
{
	GENERATED_BODY()

	/** The near cascades in order, then the far cascades; for each, the dynamic-only one after the static one. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FCSMDepthBufferCascade> Cascades;
};

namespace UE::Renderer::CSMDepthBuffers
{
	inline const FLazyName Endpoint(TEXT("Shadow.CSM.DepthBuffers"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The CSM depth buffers view mode of FRenderTargetViewModeCompositor: translates r.Shadow.VisualizeCSMDepthBuffers to requests
 * for Shadow.CSM.DepthBuffers, and draws the cascades as a row of labeled tiles at the top of the view.
 */
namespace UE::Renderer::CSMDepthBuffers::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
