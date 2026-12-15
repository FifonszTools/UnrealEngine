// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "ToonProfileVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** A slice of FToonProfileAtlasResponseData. */
USTRUCT(meta = (PythonType))
struct FToonProfileAtlasSliceData
{
	GENERATED_BODY()

	/** The asset name of the slice's toon profile. */
	UPROPERTY(meta = (PythonReadOnly))
	FString ProfileName;

	/** The slice still holds a previous profile, settings or texture resolutions, as it wasn't rendered again since they changed. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bStale = false;
};

/** FResponse::Data of ToonProfile.Atlas. */
USTRUCT(meta = (PythonType))
struct FToonProfileAtlasResponseData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FToonProfileAtlasSliceData> Slices;

	/** The number of profiles whose slice was rendered this frame. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 UpdatedProfileCount = 0;
};

namespace UE::Renderer::ToonProfile
{
	/** The slice layout is defined by ToonProfileDefinitions.h and ToonProfile.usf. */
	inline const FLazyName AtlasEndpoint(TEXT("ToonProfile.Atlas"));

	/** The output of ToonProfile.Atlas that holds a slice: Slice_0, Slice_1, ... */
	inline FName GetAtlasEndpointSliceOutput(int32 Slice)
	{
		return FName(TEXT("Slice"), Slice + 1);
	}

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

namespace UE::Renderer::ToonProfile::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
