// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "EngineShowFlags.h"
#include "ScreenPass.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "ShadowFrustumsVisualization.generated.h"

class FElementDrawer;
class FRDGBuilder;
class FSceneRenderer;
class FSceneRendererBase;
class FViewInfo;

#define SHADOW_FRUSTUMS_SHOW_FLAGS(Flag, FixedFlag) \
	FixedFlag(0, Enabled, NSLOCTEXT("UnrealEd", "ShadowFrustumsSF", "Shadow Frustums"), .DefaultOn = EShowFlagInitModes::None)

UE_DECLARE_MODULAR_SHOW_FLAGS(FShadowFrustumsShowFlags, SHADOW_FRUSTUMS_SHOW_FLAGS)
#undef SHADOW_FRUSTUMS_SHOW_FLAGS

/** FRequest::Parameters of Shadow.Frustums. */
USTRUCT(meta = (PythonType))
struct FShadowFrustumsParameters
{
	GENERATED_BODY()

	/** Draws the frustums of the preshadows instead of the other shadows. */
	UPROPERTY(meta = (PythonReadWrite))
	bool bPreshadows = false;
};

/** FResponse::Data of Shadow.Frustums. */
USTRUCT(meta = (PythonType))
struct FShadowFrustumsResponseData
{
	GENERATED_BODY()

	/** The visible shadows drawn. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 ShadowCount = 0;

	/** The CSM receiver culling volumes of the mobile renderer drawn. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 MobileCSMReceiverVolumeCount = 0;
};

namespace UE::Renderer::ShadowFrustums
{
	inline const FLazyName Endpoint(TEXT("Shadow.Frustums"));

	/** The output of Shadow.Frustums. */
	inline const FLazyName EndpointOutput(TEXT("Wireframes"));

	/** The frustums of a view drawn with some parameters. */
	struct FFrustums
	{
		FElementDrawer* ElementDrawer = nullptr;
		FShadowFrustumsResponseData Data;

		/** Rendered for the first request, and shared with the others. */
		FScreenPassTexture Wireframes;

		bool HasAny() const
		{
			return Data.ShadowCount > 0 || Data.MobileCSMReceiverVolumeCount > 0;
		}
	};

	/** The frustums gathered in a frame on first use, which must follow shadow setup. Held by FShadowSceneExtension::FRenderer. */
	struct FFrameCache
	{
		/** Indexed like FSceneRenderer::Views. */
		TArray<FFrustums, TInlineAllocator<1>> Frustums;
		TArray<FFrustums, TInlineAllocator<1>> FrustumsPreShadows;
	};

	/** Whether the frustums may be drawn for the view, by the show flag or for Shadow.Frustums, so the mobile renderer keeps its CSM receiver culling volumes. */
	bool IsEndpointRequested(const FViewInfo& View);

	/** Answers the Shadow.Frustums requests, after all rendering. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, FSceneRenderer& SceneRenderer, FFrameCache& Cache);

	/**
	 * The frustums the ShadowFrustums show flag draws into the authoring overlay, following r.Shadow.DrawPreshadowFrustums, or null when there are
	 * none. Gathered once per view after shadow setup, and shared with the Shadow.Frustums requests of the same parameters.
	 */
	const FElementDrawer* GetOverlayElementDrawer(const FSceneRendererBase& SceneRenderer, int32 ViewIndex);
}
