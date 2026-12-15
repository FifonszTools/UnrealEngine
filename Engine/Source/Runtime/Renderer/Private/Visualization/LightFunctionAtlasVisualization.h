// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "LightFunctionAtlasVisualization.generated.h"

class FRDGBuilder;
class FSceneRenderer;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** A light function material, as FLightFunctionAtlasResponseData describes it. */
USTRUCT(meta = (PythonType))
struct FLightFunctionAtlasMaterialData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FString Name;

	/** UMaterialInterface::GetUniqueID, or MAX_uint32 when the material has no interface. */
	UPROPERTY(meta = (PythonReadOnly))
	uint32 UniqueID = MAX_uint32;
};

/** A slot of the light function atlas. */
USTRUCT(meta = (PythonType))
struct FLightFunctionAtlasSlotData
{
	GENERATED_BODY()

	/** The region of the slot in the atlas, in texels. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint Min = FIntPoint::ZeroValue;

	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint Max = FIntPoint::ZeroValue;

	/** The light function material rendered into the slot. */
	UPROPERTY(meta = (PythonReadOnly))
	FLightFunctionAtlasMaterialData Material;

	/** Lights assigned to the slot, directional and local. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 LightCount = 0;

	/** The material is the default material, as no light function material is specified. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bDefaultMaterial = false;

	/** The material failed to compile, so the default material is rendered instead. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bCompilationFailed = false;
};

/** FResponse::Data of LightFunctionAtlas.Atlas. */
USTRUCT(meta = (PythonType))
struct FLightFunctionAtlasResponseData
{
	GENERATED_BODY()

	/** The resolution of a slot, and the number of slots along an edge of the atlas. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 SlotResolution = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 EdgeSize = 0;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FLightFunctionAtlasSlotData> Slots;

	/** Lights assigned to a slot, directional and local. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 LightCount = 0;

	/** Light function materials that can't be stored in the atlas, and the lights using them. Only filled in the editor. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FLightFunctionAtlasMaterialData> IncompatibleMaterials;

	UPROPERTY(meta = (PythonReadOnly))
	int32 IncompatibleLightCount = 0;
};

namespace UE::Renderer::LightFunctionAtlas
{
	inline const FLazyName AtlasEndpoint(TEXT("LightFunctionAtlas.Atlas"));

	/** The output of LightFunctionAtlas.Atlas. */
	inline const FLazyName AtlasEndpointOutput(TEXT("Atlas"));

	/** Answers the endpoints after all rendering. Called by FVisualizationEndpointsExtension. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer);
}

/**
 * The light function atlas view mode of FRenderTargetViewModeCompositor: translates the VisualizeLightFunctionAtlas show flag to requests
 * for LightFunctionAtlas.Atlas, and draws the atlas with its slots and materials listed.
 */
namespace UE::Renderer::LightFunctionAtlas::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
