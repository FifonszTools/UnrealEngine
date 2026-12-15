// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "RectLightAtlasVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FRequest::Parameters of RectLightAtlas.Atlas. */
USTRUCT(meta = (PythonType))
struct FRectLightAtlasRequestParameters
{
	GENERATED_BODY()

	/** The mip of the atlas to return, clamped to the atlas's mips. */
	UPROPERTY(meta = (PythonReadWrite))
	int32 MipIndex = 0;
};

/** A region of the rect light atlas, in mip 0 texels. */
USTRUCT(meta = (PythonType))
struct FRectLightAtlasRegion
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint Min = FIntPoint::ZeroValue;

	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint Max = FIntPoint::ZeroValue;
};

/** A slot of the rect light atlas. */
USTRUCT(meta = (PythonType))
struct FRectLightAtlasSlot
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FRectLightAtlasRegion Region;

	/** The last mip the slot is filtered into. Its texels in the mips above are undefined. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 MaxMipIndex = 0;
};

/** FResponse::Data of RectLightAtlas.Atlas. */
USTRUCT(meta = (PythonType))
struct FRectLightAtlasResponseData
{
	GENERATED_BODY()

	/** The resolution of mip 0 and the number of mips, or zero when no rect light uses a source texture. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint Resolution = FIntPoint::ZeroValue;

	UPROPERTY(meta = (PythonReadOnly))
	int32 MipCount = 0;

	/** The mip in the Atlas output. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 MipIndex = 0;

	/** The pixel format of the atlas, e.g. PF_FloatR11G11B10. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Format;

	/** The mip bias applied to the source textures to fit them in the atlas. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 SourceTextureMipBias = 0;

	/** The slots holding a source texture. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FRectLightAtlasSlot> Slots;

	/** The packer's skyline: new slots are allocated on top of these. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FRectLightAtlasRegion> Horizons;

	/** The holes left by removed slots, which new slots are allocated from first. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FRectLightAtlasRegion> FreeRects;

	/** The settings of r.RectLightAtlas.ForceUpdate, ResetOnChange and ClearAtlas. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bForceUpdate = false;

	UPROPERTY(meta = (PythonReadOnly))
	bool bResetOnChange = false;

	UPROPERTY(meta = (PythonReadOnly))
	bool bClearAtlas = false;
};

namespace UE::Renderer::RectLightAtlas
{
	inline const FLazyName AtlasEndpoint(TEXT("RectLightAtlas.Atlas"));

	/** The output of RectLightAtlas.Atlas. */
	inline const FLazyName AtlasEndpointOutput(TEXT("Atlas"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The rect light atlas view mode of FRenderTargetViewModeCompositor: translates r.RectLightAtlas.Debug to requests for
 * RectLightAtlas.Atlas, and draws the atlas with its slots, horizons and free rects outlined, and its statistics.
 */
namespace UE::Renderer::RectLightAtlas::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
