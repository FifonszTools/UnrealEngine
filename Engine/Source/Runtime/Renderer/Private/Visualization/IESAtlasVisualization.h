// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/IntPoint.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "IESAtlasVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of IESAtlas.Atlas. */
USTRUCT(meta = (PythonType))
struct FIESAtlasResponseData
{
	GENERATED_BODY()

	/** The resolution of a slice, and the number of slices, or zero when the atlas isn't allocated. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint Resolution = FIntPoint::ZeroValue;

	UPROPERTY(meta = (PythonReadOnly))
	int32 SliceCount = 0;

	/** The slices holding a profile, which are the Slice_N outputs. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<int32> UsedSlices;

	/** The profiles registered with the atlas, including the ones without a slice when the atlas is over budget. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 ProfileCount = 0;

	/** The setting of r.IESAtlas.ForceUpdate. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bForceUpdate = false;
};

namespace UE::Renderer::IESAtlas
{
	inline const FLazyName AtlasEndpoint(TEXT("IESAtlas.Atlas"));

	/** The output of IESAtlas.Atlas that holds a slice: Slice_0, Slice_1, ... */
	inline FName GetAtlasEndpointSliceOutput(int32 Slice)
	{
		return FName(TEXT("Slice"), Slice + 1);
	}

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The IES atlas view mode of FRenderTargetViewModeCompositor: translates r.IESAtlas.Debug to requests for IESAtlas.Atlas, and
 * draws the slices in a grid with their statistics.
 */
namespace UE::Renderer::IESAtlas::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
