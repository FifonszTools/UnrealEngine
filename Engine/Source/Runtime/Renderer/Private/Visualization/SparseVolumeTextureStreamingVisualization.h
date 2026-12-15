// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "SparseVolumeTextureStreamingVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** A streaming instance of a sparse volume texture in FSparseVolumeTextureStreamingResponseData. */
USTRUCT(meta = (PythonType))
struct FSparseVolumeTextureStreamingInstance
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	uint32 Key = 0;

	/** The frame being played, fractional between frames. */
	UPROPERTY(meta = (PythonReadOnly))
	float Frame = 0.0f;

	/** The estimated playback rate, in frames per second. */
	UPROPERTY(meta = (PythonReadOnly))
	float FrameRate = 0.0f;

	/** The bandwidth the instance needs at its requested mip, in MiB/s. */
	UPROPERTY(meta = (PythonReadOnly))
	float RequestedBandwidth = 0.0f;

	/** The bandwidth it was allocated within the limit, in MiB/s. */
	UPROPERTY(meta = (PythonReadOnly))
	float AllocatedBandwidth = 0.0f;

	UPROPERTY(meta = (PythonReadOnly))
	float RequestedMip = 0.0f;

	/** The finest mip that fits in the allocated bandwidth. */
	UPROPERTY(meta = (PythonReadOnly))
	float InBudgetMip = 0.0f;
};

/** A streamed sparse volume texture in FSparseVolumeTextureStreamingResponseData. */
USTRUCT(meta = (PythonType))
struct FSparseVolumeTextureStreamingAsset
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName AssetName;

	/** Per frame, the fraction of its physical tiles that is resident in GPU memory, in [0, 1]. Tiles are deduplicated, so this is not a fraction of pages. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> FrameResidency;

	/** Per frame, the fraction of its physical tiles that is resident or being streamed in, in [0, 1]. At least FrameResidency. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> FrameRequested;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FSparseVolumeTextureStreamingInstance> Instances;
};

/** FResponse::Data of SparseVolumeTexture.Streaming. */
USTRUCT(meta = (PythonType))
struct FSparseVolumeTextureStreamingResponseData
{
	GENERATED_BODY()

	/** The peak bandwidth requested by all instances, in MiB/s. */
	UPROPERTY(meta = (PythonReadOnly))
	float RequestedBandwidth = 0.0f;

	/** In MiB/s, 0 when the bandwidth isn't limited. */
	UPROPERTY(meta = (PythonReadOnly))
	float BandwidthLimit = 0.0f;

	/** The scale applied to the requested bandwidths to fit in the limit, in [0, 1]. */
	UPROPERTY(meta = (PythonReadOnly))
	float BandwidthScale = 0.0f;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FSparseVolumeTextureStreamingAsset> Assets;
};

namespace UE::Renderer::SparseVolumeTextureStreaming
{
	inline const FLazyName Endpoint(TEXT("SparseVolumeTexture.Streaming"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The sparse volume texture streaming view mode of FRenderTargetViewModeCompositor: translates
 * r.SparseVolumeTexture.Streaming.ShowDebugInfo to requests for SparseVolumeTexture.Streaming, and prints the streaming state with
 * a residency bar per frame.
 */
namespace UE::Renderer::SparseVolumeTextureStreaming::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
