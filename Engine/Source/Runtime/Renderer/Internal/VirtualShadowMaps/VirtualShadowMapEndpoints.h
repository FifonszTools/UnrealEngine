// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "VirtualShadowMapEndpoints.generated.h"

/** FResponse::Data of the virtual shadow map visualization endpoints. */
USTRUCT(meta = (PythonType))
struct FVirtualShadowMapVisualizationResponseData
{
	GENERATED_BODY()

	/** The light the visualization is limited to (r.Shadow.Virtual.Visualize.LightName), empty if it shows all lights. */
	UPROPERTY(meta = (PythonReadOnly))
	FString LightName;
};

/** FResponse::Data of Shadow.Virtual.Stats. */
USTRUCT(meta = (PythonType))
struct FVirtualShadowMapStatsResponseData
{
	GENERATED_BODY()

	/** The Nanite clusters per light, a line of text each, received since the previous response. Empty in shipping builds. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FString> NPFDiagnosticMessages;
};

/**
 * Virtual shadow map visualizations. Each is a false color texture of the view, sRGB encoded, with straight alpha, at the
 * view's resolution. Output: Color. Data: FVirtualShadowMapVisualizationResponseData.
 *
 * The endpoints that make up the overview visualization are produced together from one projection, and can be requested in
 * any combination. Each of the others needs a projection of its own: requesting one along with any other visualization
 * endpoint fails the other requests with Conflict.
 */
namespace UE::Renderer::VirtualShadowMap::Endpoints
{
	/** The names of all virtual shadow map endpoints start with it. */
	inline constexpr FStringView Prefix = TEXTVIEW("Shadow.Virtual.");

	// Overview endpoints.
	inline const FLazyName Mask(TEXT("Shadow.Virtual.Mask"));
	inline const FLazyName Mip(TEXT("Shadow.Virtual.Mip"));
	inline const FLazyName VirtualPage(TEXT("Shadow.Virtual.VirtualPage"));
	inline const FLazyName CachedPage(TEXT("Shadow.Virtual.CachedPage"));
	inline const FLazyName RayCount(TEXT("Shadow.Virtual.RayCount"));
	inline const FLazyName NaniteOverdraw(TEXT("Shadow.Virtual.NaniteOverdraw"));

	// Endpoints with a projection of their own.
	inline const FLazyName DirtyPage(TEXT("Shadow.Virtual.DirtyPage"));
	inline const FLazyName InvalidatedPage(TEXT("Shadow.Virtual.InvalidatedPage"));
	inline const FLazyName MergedPage(TEXT("Shadow.Virtual.MergedPage"));
	inline const FLazyName ReceiverMask(TEXT("Shadow.Virtual.ReceiverMask"));
	inline const FLazyName StaticMask(TEXT("Shadow.Virtual.StaticMask"));
	inline const FLazyName ClipmapVirtualSpace(TEXT("Shadow.Virtual.ClipmapVirtualSpace"));
	inline const FLazyName Debug(TEXT("Shadow.Virtual.Debug"));

	/**
	 * Statistics of the render, shared by all views. Output buffer Stats: the stats buffer, uint per entry, VSM_STAT_* and
	 * VSM_STATS_* layout, see VirtualShadowMapDefinitions.h. Data: FVirtualShadowMapStatsResponseData.
	 */
	inline const FLazyName Stats(TEXT("Shadow.Virtual.Stats"));
}
