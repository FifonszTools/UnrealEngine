// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "DebugViewModeHelpers.h"
#include "Math/IntPoint.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UTexture;

#include "DebugViewModeParameters.generated.h"

/** Parameters of DVSM_MeshUVDensityAccuracy. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMeshUVDensityAccuracyParameters
{
	GENERATED_BODY()

	/** The UV channel to analyze, or INDEX_NONE for all of them. */
	UPROPERTY(meta = (PythonReadWrite))
	int32 TexCoordIndex = INDEX_NONE;
};

/** Parameters of DVSM_MaterialTextureScaleAccuracy. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMaterialTextureScaleAccuracyParameters
{
	GENERATED_BODY()

	/** The material texture index to analyze, or INDEX_NONE for all of them. */
	UPROPERTY(meta = (PythonReadWrite))
	int32 TextureIndex = INDEX_NONE;
};

/** Parameters of DVSM_RequiredTextureResolution. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FRequiredTextureResolutionParameters
{
	GENERATED_BODY()

	/** The material texture index to analyze, when TextureName is none. INDEX_NONE analyzes none of them. */
	UPROPERTY(meta = (PythonReadWrite))
	int32 TextureIndex = INDEX_NONE;

	/** The name of the texture to analyze, or none to use TextureIndex. */
	UPROPERTY(meta = (PythonReadWrite))
	FName TextureName;
};

/** Parameters of DVSM_SampledTextures. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FSampledTexturesParameters
{
	GENERATED_BODY()

	/** The pixel whose textures the feedback reports, relative to the view rect's origin. Negative picks the view's center. */
	UPROPERTY(meta = (PythonReadWrite))
	FIntPoint PickPosition = FIntPoint(-1, -1);
};

/** A texture a material can sample, see FSampledTexturesResponseData. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FSampledTexturesTexture
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	TWeakObjectPtr<UTexture> Texture;

	/** The material's texture index: the bit of the feedback's sampled mask. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 Register = INDEX_NONE;
};

USTRUCT(MinimalAPI, meta = (PythonType))
struct FSampledTexturesMaterial
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName MaterialName;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FSampledTexturesTexture> Textures;
};

/** The response data of DVSM_SampledTextures: the materials the render drew, which the feedback's material index refers to. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FSampledTexturesResponseData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FSampledTexturesMaterial> Materials;

	/** The picked pixel, relative to the view rect's origin. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint PickPosition = FIntPoint::ZeroValue;

	/** The GPU that drew the view: with multiple GPUs, only its copy of the feedback holds the pick. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 GPUIndex = 0;
};

/**
 * The feedback buffer of DVSM_SampledTextures, the nearest draw at the picked pixel, packed by VisualizeSampledTextures in
 * DebugViewModePixelShader.usf. Word 0: reverse-Z depth (asuint). Word 1: material index + 1, 0 where nothing is drawn.
 * Words 2-9: 256-bit mask of the material texture indices sampled.
 */
namespace UE::DebugViewModes::SampledTextures
{
	inline constexpr int32 FeedbackNumWords = 10;

	/** The index in FSampledTexturesResponseData::Materials, or INDEX_NONE where nothing is drawn. */
	inline int32 UnpackMaterialIndex(TConstArrayView<uint32> Feedback)
	{
		return static_cast<int32>(Feedback[1]) - 1;
	}

	inline bool UnpackIsTextureSampled(TConstArrayView<uint32> Feedback, int32 Register)
	{
		const uint32 Word = Feedback[2 + (Register >> 5)];
		return ((Word >> (Register & 31)) & 1u) != 0;
	}
}

/** The parameters type of a debug view mode, see FSceneViewFamily::GetViewModeParameters, or null if the mode takes none. */
inline const UScriptStruct* GetDebugViewModeParametersType(EDebugViewShaderMode Mode)
{
	switch (Mode)
	{
	case DVSM_MeshUVDensityAccuracy:
		return FMeshUVDensityAccuracyParameters::StaticStruct();
	case DVSM_MaterialTextureScaleAccuracy:
		return FMaterialTextureScaleAccuracyParameters::StaticStruct();
	case DVSM_RequiredTextureResolution:
		return FRequiredTextureResolutionParameters::StaticStruct();
	case DVSM_SampledTextures:
		return FSampledTexturesParameters::StaticStruct();
	default:
		return nullptr;
	}
}
