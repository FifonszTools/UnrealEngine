// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "LocalFogVolumeVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;
class FViewInfo;
struct FMinimalSceneTextures;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of LocalFogVolume.Tiles. */
USTRUCT(meta = (PythonType))
struct FLocalFogVolumeTilesResponseData
{
	GENERATED_BODY()

	/** Volumes on the GPU for the view. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 InstanceCount = 0;

	/** r.LocalFogVolume.GlobalStartDistance. */
	UPROPERTY(meta = (PythonReadOnly))
	float GlobalStartDistance = 0.0f;

	/** The nearest start distance of the view's volumes. */
	UPROPERTY(meta = (PythonReadOnly))
	float InstancesStartDistance = 0.0f;

	/** The distance from the camera the fog starts at, accounting for the global and the volumes' start distances. */
	UPROPERTY(meta = (PythonReadOnly))
	float StartDistance = 0.0f;
};

namespace UE::Renderer::LocalFogVolume
{
	/** The tile bits are LFV_TILES_* in LocalFogVolumeSplat.usf. */
	inline const FLazyName TilesEndpoint(TEXT("LocalFogVolume.Tiles"));

	/** The output of LocalFogVolume.Tiles. */
	inline const FLazyName TilesEndpointOutput(TEXT("Tiles"));

	/** Answers LocalFogVolume.Tiles right after the local fog volumes are drawn. Called by the deferred shading renderer. */
	void RespondToTilesEndpointRequests(FRDGBuilder& GraphBuilder, TArrayView<FViewInfo> Views, const FMinimalSceneTextures& SceneTextures);

	/**
	 * Answers the endpoints after all rendering, for the views RespondToTilesEndpointRequests didn't answer them for. Called by
	 * FVisualizationEndpointsExtension.
	 */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The local fog volume view mode of FRenderTargetViewModeCompositor: translates the VisualizeLocalFogVolumes show flag and
 * r.LocalFogVolume.TileDebug to requests for LocalFogVolume.Tiles, and draws the tiles colored by volume count.
 */
namespace UE::Renderer::LocalFogVolume::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
