// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "SubsurfaceVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;
class FViewInfo;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of Subsurface.Profile. */
USTRUCT(meta = (PythonType))
struct FSubsurfaceProfileResponseData
{
	GENERATED_BODY()

	/** A description of each allocated subsurface profile, indexed by profile ID. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FString> Profiles;
};

namespace UE::Renderer::Subsurface
{
	/** Packed by PackSubsurfaceProfileID in PostProcessSubsurface.usf. */
	inline const FLazyName ProfileEndpoint(TEXT("Subsurface.Profile"));

	/** The output of Subsurface.Profile. */
	inline const FLazyName ProfileEndpointOutput(TEXT("Profile"));

	/** Answers Subsurface.Profile right after the subsurface pass, with the scene depth it recombined with. Called by the deferred shading renderer. */
	void RespondToProfileEndpointRequests(FRDGBuilder& GraphBuilder, TArrayView<FViewInfo> Views);

	/**
	 * Answers the endpoints after all rendering, for the views RespondToProfileEndpointRequests didn't answer them for. Called by
	 * FVisualizationEndpointsExtension.
	 */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The subsurface view mode of FRenderTargetViewModeCompositor: translates the VisualizeSSS show flag to requests for Subsurface.Profile,
 * and draws a map of the profiles over the bottom right quarter of the view, with the profiles listed.
 */
namespace UE::Renderer::Subsurface::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
