// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Guid.h"
#include "Templates/Function.h"
#include "UObject/SoftObjectPath.h"

#include "MaterialInterfaceBuildData.generated.h"

#define UE_API ENGINE_API

class UAssetImportData;
class UThumbnailInfo;

#if WITH_EDITORONLY_DATA

/**
 * Editor-only build, authoring, and thumbnail/preview metadata for UMaterialInterface.
 */
UPARTIAL(UMaterialInterface)
struct FMaterialInterfaceBuildData
{
	GENERATED_BODY()

	FMaterialInterfaceBuildData()
		: bTextureStreamingDataSorted(false)
		, TextureStreamingDataVersion(0)
	{
	}

	/** Because of redirector, the texture names need to be resorted at each load in case they changed. */
	UPROPERTY(transient)
	bool bTextureStreamingDataSorted;

	UPROPERTY()
	int32 TextureStreamingDataVersion;

	/** List of all used but missing texture indices in TextureStreamingData. Used for visualization / debugging only. */
	UPROPERTY(transient)
	TArray<FMaterialTextureInfo> TextureStreamingDataMissingEntries;

	/** The mesh used by the material editor to preview the material. */
	UPROPERTY(EditAnywhere, Category=Previewing, meta=(AllowedClasses="/Script/Engine.StaticMesh,/Script/Engine.SkeletalMesh", ExactClass="true"))
	FSoftObjectPath PreviewMesh;

	/** Information for thumbnail rendering */
	UPROPERTY(VisibleAnywhere, Instanced, Category = Thumbnail)
	TObjectPtr<class UThumbnailInfo> ThumbnailInfo;

	UPROPERTY()
	TMap<FString, bool> LayerParameterExpansion;

	UPROPERTY()
	TMap<FString, bool> ParameterOverviewExpansion;

	/** Importing data and options used for this material */
	UPROPERTY(EditAnywhere, Instanced, Category = ImportSettings)
	TObjectPtr<class UAssetImportData> AssetImportData;

	/** Unique ID for this material, used for caching during distributed lighting */
	UPROPERTY()
	FGuid LightingGuid;

#if WITH_EDITOR
	/** Compiles a material property with the HLSL material translator. */
	UE_API int32 CompileProperty(FMaterialCompiler* Compiler, EMaterialProperty Property, uint32 ForceCastFlags = 0);

	/** Returns the number of texture coordinates the shader graph of a material property uses, and whether it uses vertex data. */
	UE_API void AnalyzeMaterialProperty(EMaterialProperty InProperty, int32& OutNumTextureCoordinates, bool& bOutRequiresVertexData);

	/** Returns what (texture coordinates, vertex data, ...) the shader graph of a material property uses. */
	UE_API void AnalyzeMaterialPropertyEx(EMaterialProperty InProperty, FMaterialAnalysisResult& OutResult);

	/** Returns what (texture coordinates, vertex data, ...) the shader graph of a material custom output uses. */
	UE_API void AnalyzeMaterialCustomOutput(UMaterialExpressionCustomOutput* InCustomOutput, int32 InOutputIndex, FMaterialAnalysisResult& OutResult);

	/** Returns what (texture coordinates, vertex data, ...) the shader graph compiled by a callback uses. */
	UE_API void AnalyzeMaterialCompilationInCallback(TFunctionRef<void(FMaterialCompiler*)> InCompilationCallback, FMaterialAnalysisResult& OutResult);

	/** Translates the material resource and returns whether it succeeded, with its estimated texture sample counts. Errors are left on the resource. */
	UE_API void AnalyzeMaterialTranslationOutput(FMaterialResource* MaterialResource, EShaderPlatform ShaderPlatform, bool ValidationMode, FMaterialAnalysisResult& OutResult);

	/** Returns true if the shader graph of the property references the texture. */
	UE_API bool IsTextureReferencedByProperty(EMaterialProperty InProperty, const UTexture* InTexture);

	/**
	 * Compiles the root input of a property, or of a material attribute, from the base material's graph. A material instance
	 * compiles its parent's; returns INDEX_NONE when there is none.
	 */
	UE_API int32 CompilePropertyEx(FMaterialCompiler* Compiler, const FGuid& AttributeID);

	/** Returns true if the editor previews and thumbnails this material on a plane rather than its preview mesh. */
	UE_API bool ShouldForcePlanePreview();

	/** Gets the sort priority of a parameter group of the base material. Returns false if the group has none. */
	UE_API bool GetGroupSortPriority(const FString& InGroupName, int32& OutSortPriority) const;
#endif // WITH_EDITOR
};

#endif // WITH_EDITORONLY_DATA

#undef UE_API
