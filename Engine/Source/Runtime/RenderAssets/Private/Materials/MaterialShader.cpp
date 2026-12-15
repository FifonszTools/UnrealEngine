// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialShaderType.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShaderMapCompiling.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialCompileHost.h"
#include "Materials/IMaterialHost.h"
#include "Materials/MaterialShaderMapLayout.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialLateRecompileQueue.h"
#include "Materials/MaterialSharedInternal.h"
#include "MeshMaterialShaderType.h"
#include "Misc/ScopeRWLock.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/DiagnosticTable.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "RenderUtils.h"
#include "Serialization/PropertyMetadata.h"
#include "Serialization/ShaderKeyGenerator.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompileJobManager.h"
#include "ShaderCompilerCore.h"
#include "ShaderSerialization.h"
#include "Templates/SharedPointer.h"
#include "UObject/EditorObjectVersion.h"
#include "UObject/ReleaseObjectVersion.h"
#include "UObject/UE5ReleaseStreamObjectVersion.h"

CSV_DECLARE_CATEGORY_MODULE_EXTERN(RENDERCORE_API, Shaders);

//
// Globals
//
FCriticalSection FMaterialShaderMap::GIdToMaterialShaderMapCS;
TMap<FMaterialShaderMapId,FMaterialShaderMap*> FMaterialShaderMap::GIdToMaterialShaderMap[SP_NumPlatforms];
#if ALLOW_SHADERMAP_DEBUG_DATA
TArray<FMaterialShaderMap*> FMaterialShaderMap::AllMaterialShaderMaps;
FCriticalSection FMaterialShaderMap::AllMaterialShaderMapsGuard;
#endif
/** 
 * Tracks material resources and their shader maps that are being compiled.
 * Uses a TRefCountPtr as this will be the only reference to a shader map while it is being compiled.
 */
//TMap<TRefCountPtr<FMaterialShaderMap>, TArray<FMaterial*> > FMaterialShaderMap::ShaderMapsBeingCompiled;


/** Converts an EMaterialShadingModel to a string description. */
FString GetShadingModelString(EMaterialShadingModel ShadingModel)
{
	FString ShadingModelName;
	switch(ShadingModel)
	{
		case MSM_Unlit:				ShadingModelName = TEXT("MSM_Unlit"); break;
		case MSM_DefaultLit:		ShadingModelName = TEXT("MSM_DefaultLit"); break;
		case MSM_Subsurface:		ShadingModelName = TEXT("MSM_Subsurface"); break;
		case MSM_PreintegratedSkin:	ShadingModelName = TEXT("MSM_PreintegratedSkin"); break;
		case MSM_ClearCoat:			ShadingModelName = TEXT("MSM_ClearCoat"); break;
		case MSM_SubsurfaceProfile:	ShadingModelName = TEXT("MSM_SubsurfaceProfile"); break;
		case MSM_TwoSidedFoliage:	ShadingModelName = TEXT("MSM_TwoSidedFoliage"); break;
		case MSM_Hair:				ShadingModelName = TEXT("MSM_Hair"); break;
		case MSM_Cloth:				ShadingModelName = TEXT("MSM_Cloth"); break;
		case MSM_Eye:				ShadingModelName = TEXT("MSM_Eye"); break;
		case MSM_SingleLayerWater:	ShadingModelName = TEXT("MSM_SingleLayerWater"); break;
		case MSM_ThinTranslucent:	ShadingModelName = TEXT("MSM_ThinTranslucent"); break;
		default: ShadingModelName = TEXT("Unknown"); break;
	}
	return ShadingModelName;
}

/** Converts an FMaterialShadingModelField to a string description containing all the shading models present, delimited by "|" */
FString GetShadingModelFieldString(FMaterialShadingModelField ShadingModels, const FShadingModelToStringDelegate& Delegate, const FString& Delimiter)
{
	FString ShadingModelsName;
	uint32 TempShadingModels = (uint32)ShadingModels.GetShadingModelField();

	while (TempShadingModels)
	{
		uint32 BitIndex = FMath::CountTrailingZeros(TempShadingModels); // Find index of first set bit
		TempShadingModels &= ~(1 << BitIndex); // Flip first set bit to 0
		ShadingModelsName += Delegate.Execute((EMaterialShadingModel)BitIndex); // Add the name of the shading model corresponding to that bit

		// If there are more bits left, add a pipe limiter to the string 
		if (TempShadingModels)
		{
			ShadingModelsName.Append(Delimiter);
		}
	}

	return ShadingModelsName;
}

/** Converts an FMaterialShadingModelField to a string description containing all the shading models present, delimited by "|" */
FString GetShadingModelFieldString(FMaterialShadingModelField ShadingModels)
{
	return GetShadingModelFieldString(ShadingModels, FShadingModelToStringDelegate::CreateStatic(&GetShadingModelString), TEXT("|"));
}

/** Converts an EBlendMode to a string description. */
FString GetBlendModeString(EBlendMode BlendMode)
{
	return FString(UMaterial::GetBlendModeString(BlendMode));
}

void FMaterialShaderMapId::Serialize(FArchive& Ar, bool bLoadingCooked, uint64 InCookedShaderMapContentHash)
{
	SCOPED_LOADTIMER(FMaterialShaderMapId_Serialize);
	SERIALIZE_PROPERTY_SCOPE(Ar, "ShaderMapID");

	// Note: FMaterialShaderMapId is saved both in packages (legacy UMaterialInstance) and the DDC (FMaterialShaderMap)
	// Backwards compatibility only works with FMaterialShaderMapId's stored in packages.  
	// Only serialized in legacy packages if UEVer() < VER_UE4_PURGED_FMATERIAL_COMPILE_OUTPUTS
	// You must bump MATERIALSHADERMAP_DERIVEDDATA_VER as well if changing the serialization of FMaterialShaderMapId.
	Ar.UsingCustomVersion(FEditorObjectVersion::GUID);
	Ar.UsingCustomVersion(FReleaseObjectVersion::GUID);
	Ar.UsingCustomVersion(FUE5ReleaseStreamObjectVersion::GUID);
	Ar.UsingCustomVersion(FRenderingObjectVersion::GUID);

	const bool bIsLegacyPackage = Ar.UEVer() < VER_UE4_PURGED_FMATERIAL_COMPILE_OUTPUTS;

	// Ensure saved content is correct
	check(!Ar.IsSaving() || IsContentValid());

#if WITH_EDITOR
	const bool bIsSavingCooked = Ar.IsSaving() && Ar.IsCooking();
	// Saving must not write to the id: material instances with identical shader map ids share one FMaterialShaderMap
	// (GIdToMaterialShaderMap), so with multithreaded save the same id is saved by several packages at once while the
	// game thread reads it. Saving also must not turn an id loaded from cooked data into an uncooked one.
	if (!Ar.IsSaving())
	{
		bIsCookedId = bLoadingCooked;
	}

	if (!bIsSavingCooked && !bLoadingCooked)
	{
		uint32 UsageInt = Usage;
		Ar << UsageInt;
		Usage = (EMaterialShaderMapUsage::Type)UsageInt;

		if (Usage == EMaterialShaderMapUsage::MaterialExportCustomOutput)
		{
			Ar << UsageCustomOutput;
		}

		SERIALIZE_PROPERTY(Ar, BaseMaterialId);
	}
#endif

	if (!bIsLegacyPackage)
	{
		static_assert(sizeof(QualityLevel) == 1, "If you change the size of QualityLevel, you must adjust this serialization code and bump MATERIALSHADERMAP_DERIVEDDATA_VER");
		SERIALIZE_PROPERTY(Ar, (uint8&)QualityLevel);
		SERIALIZE_PROPERTY(Ar, (int32&)FeatureLevel);
	}
	else
	{
		uint8 LegacyQualityLevel;
		Ar << LegacyQualityLevel;
	}

#if WITH_EDITOR
	if (!bIsSavingCooked && !bLoadingCooked)
	{
		if (Ar.CustomVer(FRenderingObjectVersion::GUID) < FRenderingObjectVersion::MaterialShaderMapIdSerialization)
		{
			// Serialize using old path
			FStaticParameterSet ParameterSet;
			ParameterSet.SerializeLegacy(Ar);
			UpdateFromParameterSet(ParameterSet);
		}
		else
		{
			Ar << StaticSwitchParameters;
			Ar << StaticComponentMaskParameters;
			Ar << TerrainLayerWeightParameters;
			if (Ar.CustomVer(FUE5ReleaseStreamObjectVersion::GUID) < FUE5ReleaseStreamObjectVersion::MaterialLayerStacksAreNotParameters)
			{
				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				TArray<FStaticMaterialLayersParameter::ID> MaterialLayersParameterIDs;
				Ar << MaterialLayersParameterIDs;
				if (MaterialLayersParameterIDs.Num() > 0)
				{
					MaterialLayersId = MoveTemp(MaterialLayersParameterIDs[0].Functions);
				}
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}
			else
			{
				Ar << MaterialLayersId;
			}
		}

		Ar << ReferencedFunctions;

		if (Ar.UEVer() >= VER_UE4_COLLECTIONS_IN_SHADERMAPID)
		{
			Ar << ReferencedParameterCollections;
		}

		if (Ar.CustomVer(FEditorObjectVersion::GUID) >= FEditorObjectVersion::AddedMaterialSharedInputs &&
			Ar.CustomVer(FReleaseObjectVersion::GUID) < FReleaseObjectVersion::RemovedMaterialSharedInputCollection)
		{
			TArray<FGuid> Deprecated;
			Ar << Deprecated;
		}

		if (bIsLegacyPackage && Ar.IsLoading())
		{
			// Legacy packages stored these dependencies as shader type references with SHA1 source hashes; neither matches
			// the current FHashedName + FShaderHash layout, so reading on would desync the rest of the archive.
			UE_LOGF(LogMaterial, Error, "Material shader map id in %ls predates VER_UE4_PURGED_FMATERIAL_COMPILE_OUTPUTS and can no longer be loaded.", *Ar.GetArchiveName());
			Ar.SetError();
			return;
		}

		Ar << ShaderTypeDependencies;
		if (!bIsLegacyPackage)
		{
			Ar << ShaderPipelineTypeDependencies;
		}
		Ar << VertexFactoryTypeDependencies;

		if (!bIsLegacyPackage)
		{
			Ar << TextureReferencesHash;
		}
		else
		{
			FSHAHash LegacyHash;
			Ar << LegacyHash;
			TextureReferencesHash = 0u;
		}

		if (Ar.CustomVer(FRenderingObjectVersion::GUID) >= FRenderingObjectVersion::AddedMaterialExpressionIncludesHash)
		{
			Ar << ExpressionIncludesHash;
		}
		else
		{
			ExpressionIncludesHash = 0u;
		}

		if (Ar.UEVer() >= VER_UE4_MATERIAL_INSTANCE_BASE_PROPERTY_OVERRIDES)
		{
			Ar << BasePropertyOverridesHash;
		}
		else
		{
			BasePropertyOverridesHash = 0u;
		}

		if (!bIsLegacyPackage)
		{
			Ar << bUsingNewHLSLGenerator;
			Ar << PreferredShaderCodeFormat;
			Ar << bSimplifiedRayTracingMaterial;
			Ar << ExternalCodeReferencesHash;
			Ar << BaseMaterialPathHash;
		}
		else
		{
			bUsingNewHLSLGenerator = false;
			PreferredShaderCodeFormat = NAME_None;
			bSimplifiedRayTracingMaterial = false;
			ExternalCodeReferencesHash = 0u;
			BaseMaterialPathHash = 0u;
		}

		// SUBSTRATE_TODO We do not need to serialize FSubstrateCompilationConfig for now since this is only used when debugging in the editor.
		// However we might want to do that when compilation config will change between raster and path tracing for instance.
		// So currently, the shader map DDC key string won't be changing, but if the user toggles simplification on via the Material Editor it will cache a new map. 
		// In other words we only cache the simplified shader map version of the material in the editor (and not during cooks).
	}
	else
	{
		// When saving cooked, the hash is computed into a local instead of being stored in the shared id.
		uint64 SerializedCookedShaderMapContentHash = CookedShaderMapContentHash;
		if (bIsSavingCooked)
		{
			checkf(InCookedShaderMapContentHash != 0u, TEXT("Invalid InCookedShaderMapContentHash has been given during cook."));

			FXxHash64Builder Hasher;
			Hasher.Update(&InCookedShaderMapContentHash, sizeof(InCookedShaderMapContentHash));
			Hasher.Update((uint8*)&QualityLevel, sizeof(QualityLevel));
			Hasher.Update((uint8*)&FeatureLevel, sizeof(FeatureLevel));
			LayoutParams.UpdateHash(Hasher);

			SerializedCookedShaderMapContentHash = Hasher.Finalize().Hash;
		}

		SERIALIZE_PROPERTY_BLOCK(Ar, GET_MEMBER_NAME_ANSI_STRING_CHECKED(FMaterialShaderMapId, CookedShaderMapContentHash),
			Ar << SerializedCookedShaderMapContentHash);
		if (Ar.IsLoading())
		{
			CookedShaderMapContentHash = SerializedCookedShaderMapContentHash;
		}
	}
#else
	// Cooked so can assume this is valid
	Ar << CookedShaderMapContentHash;
	checkf(CookedShaderMapContentHash != 0u, TEXT("Loaded an invalid cooked shadermap id hash"));
#endif // WITH_EDITOR

	if (!bIsLegacyPackage)
	{
		SERIALIZE_PROPERTY(Ar, LayoutParams);
	}
	else
	{
		LayoutParams.InitializeForCurrent();
	}

	// Ensure loaded content is correct
	check(!Ar.IsLoading() || IsContentValid());
}

/** 
* Tests this set against another for equality.
* 
* @param ReferenceSet	The set to compare against
* @return				true if the sets are equal
*/
bool FMaterialShaderMapId::Equals(const FMaterialShaderMapId& ReferenceSet, bool bWithStaticParameters) const
{
	// Ensure data is in valid state for comparison
	check(IsContentValid() && ReferenceSet.IsContentValid());

#if WITH_EDITOR
	if (IsCookedId() != ReferenceSet.IsCookedId())
	{
		return false;
	}

	if (bUsingNewHLSLGenerator != ReferenceSet.bUsingNewHLSLGenerator)
	{
		return false;
	}

	if (PreferredShaderCodeFormat != ReferenceSet.PreferredShaderCodeFormat)
	{
		return false;
	}

	if (bSimplifiedRayTracingMaterial != ReferenceSet.bSimplifiedRayTracingMaterial)
	{
		return false;
	}

	if (SubstrateCompilationConfig != ReferenceSet.SubstrateCompilationConfig)
	{
		return false;
	}

	if (!IsCookedId())
	{
		if (BaseMaterialId != ReferenceSet.BaseMaterialId)
		{
			return false;
		}
	}
	else
#endif
	{
		if (RuntimeShaderMapIdHash != ReferenceSet.RuntimeShaderMapIdHash)
		{
			return false;
		}
	}

#if WITH_EDITOR
	if (Usage != ReferenceSet.Usage
		|| UsageCustomOutput != ReferenceSet.UsageCustomOutput)
	{
		return false;
	}
#endif

	if (QualityLevel != ReferenceSet.QualityLevel
		|| FeatureLevel != ReferenceSet.FeatureLevel)
	{
		return false;
	}

	if (LayoutParams != ReferenceSet.LayoutParams)
	{
		return false;
	}

#if WITH_EDITOR
	if (!IsCookedId())
	{
		if ((bWithStaticParameters && StaticSwitchParameters.Num() != ReferenceSet.StaticSwitchParameters.Num())
			|| StaticComponentMaskParameters.Num() != ReferenceSet.StaticComponentMaskParameters.Num()
			|| TerrainLayerWeightParameters.Num() != ReferenceSet.TerrainLayerWeightParameters.Num()
			|| ReferencedFunctions.Num() != ReferenceSet.ReferencedFunctions.Num()
			|| ReferencedParameterCollections.Num() != ReferenceSet.ReferencedParameterCollections.Num()
			|| ShaderTypeDependencies.Num() != ReferenceSet.ShaderTypeDependencies.Num()
			|| ShaderPipelineTypeDependencies.Num() != ReferenceSet.ShaderPipelineTypeDependencies.Num()
			|| VertexFactoryTypeDependencies.Num() != ReferenceSet.VertexFactoryTypeDependencies.Num())
		{
			return false;
		}

		if ((bWithStaticParameters && StaticSwitchParameters != ReferenceSet.StaticSwitchParameters)
			|| StaticComponentMaskParameters != ReferenceSet.StaticComponentMaskParameters
			|| TerrainLayerWeightParameters != ReferenceSet.TerrainLayerWeightParameters
			|| MaterialLayersId != ReferenceSet.MaterialLayersId)
		{
			return false;
		}

		for (int32 RefFunctionIndex = 0; RefFunctionIndex < ReferenceSet.ReferencedFunctions.Num(); RefFunctionIndex++)
		{
			const FGuid& ReferenceGuid = ReferenceSet.ReferencedFunctions[RefFunctionIndex];

			if (ReferencedFunctions[RefFunctionIndex] != ReferenceGuid)
			{
				return false;
			}
		}

		for (int32 RefCollectionIndex = 0; RefCollectionIndex < ReferenceSet.ReferencedParameterCollections.Num(); RefCollectionIndex++)
		{
			const FGuid& ReferenceGuid = ReferenceSet.ReferencedParameterCollections[RefCollectionIndex];

			if (ReferencedParameterCollections[RefCollectionIndex] != ReferenceGuid)
			{
				return false;
			}
		}

		for (int32 ShaderIndex = 0; ShaderIndex < ShaderTypeDependencies.Num(); ShaderIndex++)
		{
			const FShaderTypeDependency& ShaderTypeDependency = ShaderTypeDependencies[ShaderIndex];

			if (ShaderTypeDependency != ReferenceSet.ShaderTypeDependencies[ShaderIndex])
			{
				return false;
			}
		}

		for (int32 ShaderPipelineIndex = 0; ShaderPipelineIndex < ShaderPipelineTypeDependencies.Num(); ShaderPipelineIndex++)
		{
			const FShaderPipelineTypeDependency& ShaderPipelineTypeDependency = ShaderPipelineTypeDependencies[ShaderPipelineIndex];

			if (ShaderPipelineTypeDependency != ReferenceSet.ShaderPipelineTypeDependencies[ShaderPipelineIndex])
			{
				return false;
			}
		}

		for (int32 VFIndex = 0; VFIndex < VertexFactoryTypeDependencies.Num(); VFIndex++)
		{
			const FVertexFactoryTypeDependency& VFDependency = VertexFactoryTypeDependencies[VFIndex];

			if (VFDependency != ReferenceSet.VertexFactoryTypeDependencies[VFIndex])
			{
				return false;
			}
		}

		if (TextureReferencesHash != ReferenceSet.TextureReferencesHash)
		{
			return false;
		}

		if (ExpressionIncludesHash != ReferenceSet.ExpressionIncludesHash)
		{
			return false;
		}

		if (BasePropertyOverridesHash != ReferenceSet.BasePropertyOverridesHash)
		{
			return false;
		}

		if (ExternalCodeReferencesHash != ReferenceSet.ExternalCodeReferencesHash)
		{
			return false;
		}

		if (BaseMaterialPathHash != ReferenceSet.BaseMaterialPathHash)
		{
			return false;
		}
	}
#endif // WITH_EDITOR

	return true;
}

/** Ensure content is valid - for example overrides are set deterministically for serialization and sorting */
bool FMaterialShaderMapId::IsContentValid() const
{
#if WITH_EDITOR
	if (!LayoutParams.IsInitialized())
	{
		return false;
	}

	//We expect overrides to be set to false
	for (const FStaticSwitchParameter& StaticSwitchParameter : StaticSwitchParameters)
	{
		if (StaticSwitchParameter.bOverride != false)
		{
			return false;
		}
	}
	for (const FStaticComponentMaskParameter& StaticComponentMaskParameter : StaticComponentMaskParameters)
	{
		if (StaticComponentMaskParameter.bOverride != false)
		{
			return false;
		}
	}
#endif // WITH_EDITOR
	return true;
}

bool FMaterialShaderType::ShouldCompilePermutation(EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, int32 PermutationId, EShaderPermutationFlags Flags) const
{
	return FShaderType::ShouldCompilePermutation(FMaterialShaderPermutationParameters(Platform, MaterialParameters, PermutationId, Flags));
}

bool FMaterialShaderType::ShouldCompilePipeline(const FShaderPipelineType* ShaderPipelineType, EShaderPlatform Platform, const FMaterialShaderParameters& MaterialParameters, EShaderPermutationFlags Flags)
{
	const FMaterialShaderPermutationParameters Parameters(Platform, MaterialParameters, kUniqueShaderPermutationId, Flags);
	for (const FShaderType* ShaderType : ShaderPipelineType->GetStages())
	{
		checkSlow(ShaderType->GetMaterialShaderType());
		if (!ShaderType->ShouldCompilePermutation(Parameters))
		{
			return false;
		}
	}
	return true;
}

/**
* Finds the shader map for a material.
* @param StaticParameterSet - The static parameter set identifying the shader map
* @param Platform - The platform to lookup for
* @return NULL if no cached shader map was found.
*/
TRefCountPtr<FMaterialShaderMap> FMaterialShaderMap::FindId(const FMaterialShaderMapId& ShaderMapId, EShaderPlatform InPlatform)
{
	FScopeLock ScopeLock(&GIdToMaterialShaderMapCS);
	check(ShaderMapId.IsValid());
	TRefCountPtr<FMaterialShaderMap> Result = GIdToMaterialShaderMap[InPlatform].FindRef(ShaderMapId);
	check(Result == nullptr || (!Result->bDeletedThroughDeferredCleanup && Result->bRegistered) );
	return Result;
}

void FMaterialShaderMap::SaveForRemoteRecompile(FArchive& Ar, const TMap<FString, TArray<TRefCountPtr<FMaterialShaderMap> > >& CompiledShaderMaps)
{
	// now we serialize a map (for each material), but without inline the resources, since they are above
	int32 MapSize = CompiledShaderMaps.Num();
	Ar << MapSize;

	for (TMap<FString, TArray<TRefCountPtr<FMaterialShaderMap> > >::TConstIterator It(CompiledShaderMaps); It; ++It)
	{
		const TArray<TRefCountPtr<FMaterialShaderMap> >& ShaderMapArray = It.Value();

		FString MaterialName = It.Key();
		Ar << MaterialName;

		int32 NumShaderMaps = ShaderMapArray.Num();
		Ar << NumShaderMaps;

		for (int32 Index = 0; Index < ShaderMapArray.Num(); Index++)
		{
			FMaterialShaderMap* ShaderMap = ShaderMapArray[Index];
			if (ShaderMap)
			{
				uint8 bIsValid = 1;
				Ar << bIsValid;
				FShaderSerializeContext Ctx(Ar);
				ShaderMap->Serialize(Ctx);
			}
			else
			{
				uint8 bIsValid = 0;
				Ar << bIsValid;
			}
		}
	}
}

void FMaterialShaderMap::LoadForRemoteRecompile(FArchive& Ar, EShaderPlatform ShaderPlatform, TArray<UMaterialInterface*>& OutLoadedMaterials)
{
	TMap<FMaterialShaderMapId, TRefCountPtr<FMaterialShaderMap>> LoadedShaderMapsDictionary;

	struct FMaterialShaderMapData
	{
		FString MaterialName;
		TArray<FMaterialShaderMapId> LoadedShaderMapsIds;
	};

	TArray<FMaterialShaderMapData> MaterialShaderMapDataArray;

	int32 MapSize;
	Ar << MapSize;

	MaterialShaderMapDataArray.Reserve(MapSize);
	for (int32 MaterialIndex = 0; MaterialIndex < MapSize; MaterialIndex++)
	{
		FMaterialShaderMapData& MaterialShaderMapData = MaterialShaderMapDataArray.Emplace_GetRef();
		Ar << MaterialShaderMapData.MaterialName;

		int32 ActorSeparator = MaterialShaderMapData.MaterialName.Find(TEXT(":::"));
		if (ActorSeparator != INDEX_NONE)
		{
			MaterialShaderMapData.MaterialName.LeftInline(ActorSeparator);
		}

		int32 NumShaderMaps = 0;
		Ar << NumShaderMaps;

		MaterialShaderMapData.LoadedShaderMapsIds.Reserve(NumShaderMaps);
		for (int32 ShaderMapIndex = 0; ShaderMapIndex < NumShaderMaps; ShaderMapIndex++)
		{
			uint8 bIsValid = 0;
			Ar << bIsValid;

			if (bIsValid)
			{
				TRefCountPtr<FMaterialShaderMap> ShaderMap = new FMaterialShaderMap();

				// serialize the id and the material shader map
				FShaderSerializeContext Ctx(Ar);
				ShaderMap->Serialize(Ctx);

				LoadedShaderMapsDictionary.Add(ShaderMap->GetShaderMapId(), ShaderMap);
				MaterialShaderMapData.LoadedShaderMapsIds.Add(ShaderMap->GetShaderMapId());
			}
		}
	}

	for (auto IterLoadedShaderMaps = LoadedShaderMapsDictionary.CreateIterator(); IterLoadedShaderMaps; ++IterLoadedShaderMaps)
	{
		// Register in the global map
		IterLoadedShaderMaps.Value()->RegisterForODSC(ShaderPlatform);
	}

	check(MaterialShaderMapDataArray.Num() == MapSize);
	for (int32 MaterialIndex = 0; MaterialIndex < MapSize; MaterialIndex++)
	{
		TArray<TRefCountPtr<FMaterialShaderMap>> LoadedShaderMaps;
		const FMaterialShaderMapData& MaterialShaderMapData = MaterialShaderMapDataArray[MaterialIndex];
		const FString MaterialName = MaterialShaderMapData.MaterialName;


		LoadedShaderMaps.Reserve(MaterialShaderMapData.LoadedShaderMapsIds.Num());
		for (const FMaterialShaderMapId& MaterialShaderMapId : MaterialShaderMapData.LoadedShaderMapsIds)
		{
			LoadedShaderMaps.Add(LoadedShaderMapsDictionary.FindChecked(MaterialShaderMapId));
		}

#if WITH_ODSC
		{
			TArray<FMaterialShaderMap*, TInlineAllocator<8>> RawShaderMaps;
			RawShaderMaps.Reserve(LoadedShaderMaps.Num());
			for (const TRefCountPtr<FMaterialShaderMap>& ShaderMap : LoadedShaderMaps)
			{
				RawShaderMaps.Add(ShaderMap.GetReference());
			}
			UE::Materials::GetMaterialHost().RegisterODSCMaterialShaderMaps(MaterialName, RawShaderMaps);
		}
#endif

		UMaterialInterface* MatchingMaterial = FindObject<UMaterialInterface>(nullptr, *MaterialName);
		if (!MatchingMaterial)
		{
			continue;
		}
		OutLoadedMaterials.Add(MatchingMaterial);

		// Assign in two passes: first pass for shader maps with unspecified quality levels,
		// Second pass for shader maps with a specific quality level
		for (int32 PassIndex = 0; PassIndex < 2; PassIndex++)
		{
			for (int32 ShaderMapIndex = 0; ShaderMapIndex < LoadedShaderMaps.Num(); ShaderMapIndex++)
			{
				FMaterialShaderMap* LoadedShaderMap = LoadedShaderMaps[ShaderMapIndex];
	
				if (LoadedShaderMap->GetShaderPlatform() == ShaderPlatform 
					&& LoadedShaderMap->GetShaderMapId().FeatureLevel == GetMaxSupportedFeatureLevel(ShaderPlatform))
				{
					EMaterialQualityLevel::Type LoadedQualityLevel = LoadedShaderMap->GetShaderMapId().QualityLevel;

					for (int32 QualityLevelIndex = 0; QualityLevelIndex < EMaterialQualityLevel::Num; QualityLevelIndex++)
					{
						// First pass: assign shader maps with unspecified quality levels to all material resources
						if ((PassIndex == 0 && LoadedQualityLevel == EMaterialQualityLevel::Num)
							// Second pass: assign shader maps with a specified quality level to only the appropriate material resource
							|| (PassIndex == 1 && QualityLevelIndex == LoadedQualityLevel))
						{
							FMaterialResource* MaterialResource = MatchingMaterial->GetMaterialResource(ShaderPlatform, (EMaterialQualityLevel::Type)QualityLevelIndex);
							MaterialResource->SetGameThreadShaderMap(LoadedShaderMap);
						}
					}
				}
			}
		}
	}
}

void FMaterialShaderMapContent::Finalize(FShaderMapResourceCode* Code)
{
	FShaderHashBuilder Hasher;
	FShaderMapContent::Finalize(Code);
	UpdateHash(Hasher);

	for (FMeshMaterialShaderMap* MeshShaderMap : OrderedMeshShaderMaps)
	{
		MeshShaderMap->Finalize(Code);
		MeshShaderMap->UpdateHash(Hasher);
	}

	ShaderContentHash = Hasher.Finalize();
}

template<typename RegisteredType>
bool IsMissingLateType(const FMaterialShaderMapId& ShaderMapId, const RegisteredType* Type)
{
#if WITH_EDITOR
	// A cooked id lists no dependencies, and a cooked map cannot be recompiled.
	if (!GAllowLateShaderRegistration || !Type || ShaderMapId.IsCookedId())
	{
		return false;
	}
	// The late-type checks scan short arrays; the id checks scan all of its dependencies.
	if constexpr (std::is_same_v<RegisteredType, FVertexFactoryType>)
	{
		return IsLateRegisteredVertexFactoryType(Type) && !ShaderMapId.ContainsVertexFactoryType(Type);
	}
	else if constexpr (std::is_same_v<RegisteredType, FShaderPipelineType>)
	{
		return IsLateRegisteredShaderPipelineType(Type) && !ShaderMapId.ContainsShaderPipelineType(Type);
	}
	else
	{
		return IsLateRegisteredShaderType(Type) && !ShaderMapId.ContainsShaderType(Type, kUniqueShaderPermutationId);
	}
#else
	return false;
#endif
}

template<typename RegisteredType>
bool QueueRecompileIfMissingLateType(const FMaterialShaderMapId& ShaderMapId, const FMaterial* Material, const RegisteredType* Type)
{
	if (!IsMissingLateType(ShaderMapId, Type))
	{
		return false;
	}
#if WITH_EDITOR
	QueueLateShaderMaterialRecompile(Material);
#endif
	return true;
}
template RENDERASSETS_API bool QueueRecompileIfMissingLateType(const FMaterialShaderMapId&, const FMaterial*, const FShaderType*);
template RENDERASSETS_API bool QueueRecompileIfMissingLateType(const FMaterialShaderMapId&, const FMaterial*, const FMaterialShaderType*);
template RENDERASSETS_API bool QueueRecompileIfMissingLateType(const FMaterialShaderMapId&, const FMaterial*, const FMeshMaterialShaderType*);
template RENDERASSETS_API bool QueueRecompileIfMissingLateType(const FMaterialShaderMapId&, const FMaterial*, const FShaderPipelineType*);
template RENDERASSETS_API bool QueueRecompileIfMissingLateType(const FMaterialShaderMapId&, const FMaterial*, const FVertexFactoryType*);

template RENDERASSETS_API bool IsMissingLateType(const FMaterialShaderMapId&, const FShaderType*);
template RENDERASSETS_API bool IsMissingLateType(const FMaterialShaderMapId&, const FMaterialShaderType*);
template RENDERASSETS_API bool IsMissingLateType(const FMaterialShaderMapId&, const FMeshMaterialShaderType*);
template RENDERASSETS_API bool IsMissingLateType(const FMaterialShaderMapId&, const FShaderPipelineType*);
template RENDERASSETS_API bool IsMissingLateType(const FMaterialShaderMapId&, const FVertexFactoryType*);

bool FMaterialShaderMap::IsComplete(const FMaterial* Material, bool bSilent)
{
	SCOPED_LOADTIMER(FMaterialShaderMap_IsComplete);

#if WITH_EDITOR
	// Make sure shadermaps which contain imported shaders are never marked as complete, to allow them to compile data which might
	// be missing for imported shaders (FMaterial::RemoveImportedShaders)
	// No code means nothing was imported (importing creates it)
	if (HasResourceCode())
	{
		const FShaderMapResourceCode* LocalCode = GetResourceCode();
		for (int32 Index = 0; Index < LocalCode->ImportedShaders.Num(); ++Index)
		{
			if (LocalCode->IsImportedShader(Index))
			{
				return false;
			}
		}
	}
#endif

	const FMaterialShaderMapContent* LocalContent = GetContent();
	const EShaderPlatform Platform = LocalContent->GetShaderPlatform();
	const FMaterialCompilationOutput& CompilationOutput = GetCompilationOutput();
	const FCompilationShaderParameters MaterialParameters(Material, CompilationOutput);


	// IsODSCOnly shaders aren't in shader map so don't include when gathering for IsComplete().
	EShaderPermutationFlags Flags = ShaderMapId.GetPermutationFlags() & ~EShaderPermutationFlags::IsODSCOnly;
	const FMaterialShaderMapLayout& Layout = AcquireMaterialShaderMapLayout(Platform, Flags, MaterialParameters);
	if (Layout.ShaderMapHash == LocalContent->ShaderContentHash)
	{
		return true;
	}

	// If our hash doesn't match the cached layout hash, shader map may still be complete
	// This can happen if FMaterial::ShouldCache is set to return false for any shaders that are included in the cached layout
	// It is also complete without late types it lacks; a draw that needs one queues a recompile (TryGetShaders).

	{
		// exclude shaders that are going to be uniquely used by the pipelines
		FPipelinedShaderFilter PipelinedShaderFilter(Platform, Layout.ShaderPipelines, ShaderMapId);
		for (const FShaderLayoutEntry& Shader : Layout.Shaders)
		{
			if (!LocalContent->HasShader(Shader.ShaderType, Shader.PermutationId))
			{
				if (!PipelinedShaderFilter.IsPipelinedType(Shader.ShaderType) && Material->ShouldCache(Shader.ShaderType, nullptr)
					&& !IsMissingLateType(ShaderMapId, Shader.ShaderType))
				{
					if (!bSilent)
					{
						UE_LOGF(LogMaterial, Warning, "Incomplete material %ls, missing FMaterialShader (%ls, %d).", *Material->GetFriendlyName(), Shader.ShaderType->GetName(), Shader.PermutationId);
					}
					return false;
				}
			}
		}
	}

	for (const FShaderPipelineType* Pipeline : Layout.ShaderPipelines)
	{
		if (!LocalContent->HasShaderPipeline(Pipeline))
		{
			if (Material->ShouldCachePipeline(Pipeline, nullptr) && !IsMissingLateType(ShaderMapId, Pipeline))
			{
				if (!bSilent)
				{
					UE_LOGF(LogMaterial, Warning, "Incomplete material %ls, missing pipeline %ls.", *Material->GetFriendlyName(), Pipeline->GetName());
				}
				return false;
			}
		}
	}

	for (const FMeshMaterialShaderMapLayout& MeshLayout : Layout.MeshShaderMaps)
	{
		FPipelinedShaderFilter PipelinedShaderFilter(Platform, MeshLayout.ShaderPipelines, ShaderMapId);
		const FMeshMaterialShaderMap* MeshShaderMap = LocalContent->GetMeshShaderMap(MeshLayout.VertexFactoryType->GetHashedName());

		for (const FShaderLayoutEntry& Shader : MeshLayout.Shaders)
		{
			if (Material->ShouldCache(Shader.ShaderType, MeshLayout.VertexFactoryType))
			{
				if (!PipelinedShaderFilter.IsPipelinedType(Shader.ShaderType) && (!MeshShaderMap || !MeshShaderMap->HasShader(Shader.ShaderType, Shader.PermutationId))
					&& !IsMissingLateType(ShaderMapId, MeshLayout.VertexFactoryType) && !IsMissingLateType(ShaderMapId, Shader.ShaderType))
				{
					if (!bSilent)
					{
						if (!MeshShaderMap)
						{
							UE_LOGF(LogMaterial, Warning, "Incomplete material %ls, missing Vertex Factory %ls.", *Material->GetFriendlyName(), MeshLayout.VertexFactoryType->GetName());
						}
						else
						{
							UE_LOGF(LogMaterial, Warning, "Incomplete material %ls, missing (%ls, %d) from %ls.", *Material->GetFriendlyName(), Shader.ShaderType->GetName(), Shader.PermutationId, MeshLayout.VertexFactoryType->GetName());
						}
					}
					return false;
				}
			}
		}

		for (const FShaderPipelineType* Pipeline : MeshLayout.ShaderPipelines)
		{
			if (!MeshShaderMap || !MeshShaderMap->HasShaderPipeline(Pipeline))
			{
				if (Material->ShouldCachePipeline(Pipeline, MeshLayout.VertexFactoryType)
					&& !IsMissingLateType(ShaderMapId, MeshLayout.VertexFactoryType) && !IsMissingLateType(ShaderMapId, Pipeline))
				{
					if (!bSilent)
					{
						if (!MeshShaderMap)
						{
							UE_LOGF(LogMaterial, Warning, "Incomplete material %ls, missing Vertex Factory %ls.", *Material->GetFriendlyName(), MeshLayout.VertexFactoryType->GetName());
						}
						else
						{
							UE_LOGF(LogMaterial, Warning, "Incomplete material %ls, missing pipeline %ls from %ls.", *Material->GetFriendlyName(), Pipeline->GetName(), MeshLayout.VertexFactoryType->GetName());
						}
					}
					return false;
				}
			}
		}
	}

	// Was missing some shaders from the initial layout, but all of those shaders were explicitly exluced by our FMaterial::ShouldCache implementation
	return true;
}

#if !UE_BUILD_SHIPPING
void FMaterialShaderMap::DumpShaderList(FShaderListReport& Out) const
{
	Super::DumpShaderList(Out);
	
	for (FMeshMaterialShaderMap* MeshShaderMap : GetContent()->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			MeshShaderMap->DumpShaderList(*this, Out);
		}
	}
}
#endif // !UE_BUILD_SHIPPING

void FMaterialShaderMap::GetShaderList(TMap<FShaderId, TShaderRef<FShader>>& OutShaders) const
{
	uint64 MaterialShaderMapHash;
#if WITH_EDITOR
	MaterialShaderMapHash = ShaderMapId.IsCookedId() ? ShaderMapId.RuntimeShaderMapIdHash : ShaderMapId.GetMaterialHash();
#else
	MaterialShaderMapHash = ShaderMapId.RuntimeShaderMapIdHash;
#endif

	GetContent()->GetShaderList(*this, MaterialShaderMapHash, OutShaders);
	for (FMeshMaterialShaderMap* MeshShaderMap : GetContent()->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			MeshShaderMap->GetShaderList(*this, MaterialShaderMapHash, OutShaders);
		}
	}
}

void FMaterialShaderMap::GetShaderList(TMap<FHashedName, TShaderRef<FShader>>& OutShaders) const
{
	GetContent()->GetShaderList(*this, OutShaders);
	for (FMeshMaterialShaderMap* MeshShaderMap : GetContent()->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			MeshShaderMap->GetShaderList(*this, OutShaders);
		}
	}
}

void FMaterialShaderMap::GetShaderPipelineList(TArray<FShaderPipelineRef>& OutShaderPipelines) const
{
	GetContent()->GetShaderPipelineList(*this, OutShaderPipelines, FShaderPipeline::EAll);
	for(FMeshMaterialShaderMap* MeshShaderMap : GetContent()->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			MeshShaderMap->GetShaderPipelineList(*this, OutShaderPipelines, FShaderPipeline::EAll);
		}
	}
}

uint32 FMaterialShaderMap::GetShaderNum() const
{
	return GetContent()->GetNumShaders();
}

/**
 * Registers a material shader map in the global map so it can be used by materials.
 */
void FMaterialShaderMap::Register(EShaderPlatform InShaderPlatform)
{
	// Lazy initializer to bind OnSharedShaderMapResourceExplicitRelease to ShaderMapResourceExplicitRelease
	static struct FMaterialShaderMapInnerLazyInitializer
	{
		FMaterialShaderMapInnerLazyInitializer()
		{
			OnSharedShaderMapResourceExplicitRelease.BindStatic(&FMaterialShaderMap::ShaderMapResourceExplicitRelease);
		}
	} MaterialShaderMapInnerLazyInitializer;

	if (CreateShadersOnLoad() && GMaxRHIShaderPlatform == InShaderPlatform)
	{
		FShaderMapResource* ShaderResource = GetResource();
		if (ShaderResource)
		{
			ShaderResource->BeginCreateAllShaders();
		}
	}

	if (!bRegistered)
	{
		INC_DWORD_STAT(STAT_Shaders_NumShaderMaps);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
		TCsvPersistentCustomStat<int>* CsvStatNumShaderMaps = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShaderMaps"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatNumShaderMaps->Add(1);
#endif
	}

	{
		FScopeLock ScopeLock(&GIdToMaterialShaderMapCS);

		FMaterialShaderMap *CachedMap = GIdToMaterialShaderMap[GetShaderPlatform()].FindRef(ShaderMapId);

		// Only add new item if there's not already one in the map.
		// Items can possibly already be in the map because the GIdToMaterialShaderMapCS is not being locked between search & register lookups and new shader might be compiled
		if (CachedMap == nullptr)
		{
			GIdToMaterialShaderMap[GetShaderPlatform()].Add(ShaderMapId,this);
			bRegistered = true;
		}
		else if (CachedMap != this && CachedMap->HasOrphanedResource())
		{
			// The cached map can no longer create shaders, take its place so new materials share this map instead
			GIdToMaterialShaderMap[GetShaderPlatform()].Remove(ShaderMapId);
			CachedMap->bRegistered = false;
			DEC_DWORD_STAT(STAT_Shaders_NumShaderMaps);
#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
			TCsvPersistentCustomStat<int>* CsvStatNumShaderMapsReplaced = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShaderMaps"), CSV_CATEGORY_INDEX(Shaders));
			CsvStatNumShaderMapsReplaced->Sub(1);
#endif
			GIdToMaterialShaderMap[GetShaderPlatform()].Add(ShaderMapId, this);
			bRegistered = true;
		}
		else
		{
			// Sanity check - We did not register so either bRegistered is false or this item is already in the map
			check((bRegistered == false && CachedMap != this) || (bRegistered == true && CachedMap == this));
		}
	}
}

void FMaterialShaderMap::RegisterForODSC(EShaderPlatform InShaderPlatform)
{
	Register(InShaderPlatform);

	{
		FScopeLock ScopeLock(&GIdToMaterialShaderMapCS);

		FMaterialShaderMap* CachedMap = GIdToMaterialShaderMap[GetShaderPlatform()].FindRef(ShaderMapId);
		if (CachedMap == nullptr)
		{
			GIdToMaterialShaderMap[GetShaderPlatform()].Add(ShaderMapId, this);
			bRegistered = true;
		}
		else
		{	
			if (CachedMap != this)
			{
				// deregister the existing map.
				int RemoveIndex = GIdToMaterialShaderMap[GetShaderPlatform()].Remove(ShaderMapId);
				check(RemoveIndex != INDEX_NONE);
				CachedMap->bRegistered = false;

				// register ourselves.
				GIdToMaterialShaderMap[GetShaderPlatform()].Add(ShaderMapId, this);
				bRegistered = true;
			}
		}

#if WITH_ODSC
		bIsFromODSC = true;
#endif
	}
}

void FMaterialShaderMap::AddRef()
{
	FScopeLock ScopeLock(&GIdToMaterialShaderMapCS);
	check(!bDeletedThroughDeferredCleanup);
	++NumRefs;
}

void FMaterialShaderMap::Release()
{
	{
		FScopeLock ScopeLock(&GIdToMaterialShaderMapCS);

		check(NumRefs.load() > 0);
		if (--NumRefs == 0)
		{
			if (bRegistered)
			{
				bRegistered = false;
				DEC_DWORD_STAT(STAT_Shaders_NumShaderMaps);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
				TCsvPersistentCustomStat<int>* CsvStatNumShaderMaps = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShaderMaps"), CSV_CATEGORY_INDEX(Shaders));
				CsvStatNumShaderMaps->Sub(1);
#endif

				FMaterialShaderMap *CachedMap = GIdToMaterialShaderMap[GetShaderPlatform()].FindRef(ShaderMapId);

				// Map is marked as registered therefore we do expect it to be in the cache
				// If this does not happen there's a bug in the code causing ShaderMapID to be the same for two different objects.
				check(CachedMap == this);
				
				if (CachedMap == this)
				{
					GIdToMaterialShaderMap[GetShaderPlatform()].Remove(ShaderMapId);
				}
			}
			else
			{
				//sanity check - the map has not been registered and therefore should not appear in the cache
				check(GetShaderPlatform()>= EShaderPlatform::SP_NumPlatforms || GIdToMaterialShaderMap[GetShaderPlatform()].FindRef(ShaderMapId) != this);
			}

#if WITH_EDITOR
			FinalizedClone.SafeRelease();
#endif // WITH_EDITOR
			check(!bDeletedThroughDeferredCleanup);
			bDeletedThroughDeferredCleanup = true;
		}
	}
	if (bDeletedThroughDeferredCleanup)
	{
		BeginCleanup(this);
	}
}

FMaterialShaderMap::FMaterialShaderMap() :
	NumRefs(0),
	bDeletedThroughDeferredCleanup(false),
	bRegistered(false),
	bCompilationFinalized(true),
	bCompiledSuccessfully(true),
	bIsPersistent(false)
#if WITH_ODSC
	, bIsFromODSC(false)
#endif
#if WITH_EDITOR
	, bIsFromMaterialStats(false)
#endif
{
#if WITH_EDITOR
	// The DDC completion threads also construct shader maps to deserialize them (see FMaterialShaderMapAsyncLoadContext).
	checkSlow(IsInGameThread() || IsAsyncLoading() || UE::Materials::GetMaterialCompileHost().IsDeserializingMaterialShaderMapOnCompletion());
#else
	checkSlow(IsInGameThread() || IsAsyncLoading());
#endif
#if ALLOW_SHADERMAP_DEBUG_DATA
	CompileTime = 0.f;
	{
		FScopeLock AllMatSMAccess(&AllMaterialShaderMapsGuard);
		AllMaterialShaderMaps.Add(this);
	}
#endif
}

FMaterialShaderMap::~FMaterialShaderMap()
{ 
	checkSlow(IsInGameThread() || IsAsyncLoading());
	check(bDeletedThroughDeferredCleanup);
	check(!bRegistered);
#if ALLOW_SHADERMAP_DEBUG_DATA
	if (GetContent() && GShaderCompilerStats)
	{
		GShaderCompilerStats->RegisterCookedShaders(GetShaderNum(), CompileTime, GetShaderPlatform(), GetFriendlyName(), GetDebugDescription());
	}
	{
		FScopeLock AllMatSMAccess(&AllMaterialShaderMapsGuard);
		AllMaterialShaderMaps.RemoveSwap(this);
	}
#endif

	// This is an unsavory hack to repair STAT_Shaders_NumShadersLoaded not being calculated right in the superclass because the Content class isn't allowed to have virtual functions atm.
	// A better way is tracked in UE-127112
#if STATS || CSV_PROFILER_STATS
	if (GetContent())
	{
		// Account for the extra shaders we missed because Content's GetNumShaders() isn't virtual and add them here. Note: Niagara needs the same
		uint32 BaseClassShaders = FShaderMapBase::GetContent()->GetNumShaders();
		uint32 TotalShadersIncludingBaseClass = GetContent()->GetNumShaders();
		uint32 OwnShaders = TotalShadersIncludingBaseClass - BaseClassShaders;
		DEC_DWORD_STAT_BY(STAT_Shaders_NumShadersLoaded, OwnShaders);

#if CSV_PROFILER_STATS 
		static TCsvPersistentCustomStat<int>* CsvStatNumShadersLoaded = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShadersLoaded"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatNumShadersLoaded->Sub(OwnShaders);
#endif // CSV_PROFILER_STATS
	}
#endif // STATS || CSV_PROFILER_STATS
}

bool FMaterialShaderMap::Serialize(FShaderSerializeContext& Ctx)
{
	SCOPED_LOADTIMER(FMaterialShaderMap_Serialize);
	// Note: This is saved to the DDC, not into packages (except when cooked)
	// Backwards compatibility therefore will not work based on the version of Ar
	// Instead, just bump MATERIALSHADERMAP_DERIVEDDATA_VER
	FArchive& Ar = Ctx.GetMainArchive();
	SERIALIZE_PROPERTY_SCOPE(Ar, "MaterialShaderMap");

	uint64 CookedShaderMapContentHash = 0;
	bool bSerialized = Super::Serialize(Ctx, &CookedShaderMapContentHash);
	ShaderMapId.Serialize(Ar, Ctx.bLoadingCooked, CookedShaderMapContentHash);

	if (Ar.IsLoading() && bSerialized)
	{
		// Build runtime hash from ShaderMap Content hash + Shader Bytecode hash
		const FShaderMapResource* ShaderMapResource = GetResource();
		check(ShaderMapResource);

		const FShaderHash ResourceHash = ShaderMapResource->GetShaderMapHash();
		ShaderMapId.RuntimeShaderMapIdHash = ShaderMapId.CookedShaderMapContentHash + ResourceHash.Hash;
	}

#if STATS || CSV_PROFILER_STATS
	// This is an unsavory hack to repair STAT_Shaders_NumShadersLoaded not being calculated right in the superclass because the Content class isn't allowed to have virtual functions atm.
	// A better way is tracked in UE-127112
	if (bSerialized && Ar.IsLoading())
	{
		// Account for the extra shaders we missed because Content's GetNumShaders() isn't virtual and add them here. Note: Niagara needs the same
		uint32 BaseClassShaders = FShaderMapBase::GetContent()->GetNumShaders();
		uint32 TotalShadersIncludingBaseClass = GetContent()->GetNumShaders();
		uint32 OwnShaders = TotalShadersIncludingBaseClass - BaseClassShaders;
		INC_DWORD_STAT_BY(STAT_Shaders_NumShadersLoaded, OwnShaders);

#if CSV_PROFILER_STATS
		static TCsvPersistentCustomStat<int>* CsvStatNumShadersLoaded = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShadersLoaded"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatNumShadersLoaded->Add(OwnShaders);
#endif // CSV_PROFILER_STATS
	}
#endif // STATS || CSV_PROFILER_STATS
	return bSerialized;
}

FMaterialShaderMapContent::~FMaterialShaderMapContent()
{
}

const FMeshMaterialShaderMap* FMaterialShaderMapContent::GetMeshShaderMap(const FHashedName& VertexFactoryTypeName) const
{
	const int32 Index = Algo::BinarySearchBy(OrderedMeshShaderMaps, VertexFactoryTypeName, FProjectMeshShaderMapToKey());
	if (Index != INDEX_NONE)
	{
		FMeshMaterialShaderMap* MeshShaderMap = OrderedMeshShaderMaps[Index].Get();
		checkSlow(MeshShaderMap->GetVertexFactoryTypeName() == VertexFactoryTypeName);
		return MeshShaderMap;
	}
	return nullptr;
}

FMeshMaterialShaderMap* FMaterialShaderMapContent::AcquireMeshShaderMap(const FHashedName& VertexFactoryTypeName)
{
	FMeshMaterialShaderMap* ShaderMap = const_cast<FMeshMaterialShaderMap*>(GetMeshShaderMap(VertexFactoryTypeName));
	if (!ShaderMap)
	{
		ShaderMap = new FMeshMaterialShaderMap(GetShaderPlatform(), VertexFactoryTypeName);
		AddMeshShaderMap(VertexFactoryTypeName, ShaderMap);
	}
	return ShaderMap;
}

void FMaterialShaderMapContent::AddMeshShaderMap(const FHashedName& VertexFactoryTypeName, FMeshMaterialShaderMap* MeshShaderMap)
{
	check(VertexFactoryTypeName == MeshShaderMap->GetVertexFactoryTypeName());
	checkSlow(GetMeshShaderMap(VertexFactoryTypeName) == nullptr);
	const int32 Index = Algo::LowerBoundBy(OrderedMeshShaderMaps, VertexFactoryTypeName, FProjectMeshShaderMapToKey());
	OrderedMeshShaderMaps.Insert(MeshShaderMap, Index);
}

void FMaterialShaderMapContent::RemoveMeshShaderMap(const FHashedName& VertexFactoryTypeName)
{
	const int32 Index = Algo::BinarySearchBy(OrderedMeshShaderMaps, VertexFactoryTypeName, FProjectMeshShaderMapToKey());
	if (Index != INDEX_NONE)
	{
		FMeshMaterialShaderMap* MeshShaderMap = OrderedMeshShaderMaps[Index].Get();
		delete MeshShaderMap;
		OrderedMeshShaderMaps.RemoveAt(Index);
	}
}

void FMaterialShaderMap::DumpDebugInfo(FOutputDevice& OutputDevice) const
{
	// Turn off as it makes diffing hard
	TGuardValue DisableLogTimes(GPrintLogTimes, ELogTimes::None);

	OutputDevice.Logf(TEXT("Frequency, Target, VFType, ShaderType, SourceHash, VFSourceHash, OutputHash, IsShaderPipeline"));

	{
		TMap<FShaderId, TShaderRef<FShader>> ShadersL;
		GetShaderList(ShadersL);
		for (auto& KeyValue : ShadersL)
		{
			FShader* Shader = KeyValue.Value.GetShader();
			const FVertexFactoryType* VertexFactoryType = Shader->GetVertexFactoryType(GetPointerTable());
			OutputDevice.Logf(TEXT("%s, %s, %s, %s, %s, %s, %s, %s"),
				GetShaderFrequencyString(Shader->GetFrequency()),
				*LegacyShaderPlatformToShaderFormat(GetShaderPlatform()).ToString(),
				VertexFactoryType ? VertexFactoryType->GetName() : TEXT("null"),
				Shader->GetType(GetPointerTable())->GetName(),
				*Shader->GetHash().ToString(),
				*Shader->GetVertexFactoryHash().ToString(),
				*Shader->GetOutputHash().ToString(),
				TEXT("false")
				);
		}
	}

	{
		TArray<FShaderPipelineRef> ShaderPipelinesL;
		GetShaderPipelineList(ShaderPipelinesL);
		for (FShaderPipelineRef Value : ShaderPipelinesL)
		{
			FShaderPipeline* ShaderPipeline = Value.GetPipeline();
			TArray<TShaderRef<FShader>> ShadersL = ShaderPipeline->GetShaders(*this);
			for (TShaderRef<FShader>& Shader : ShadersL)
			{
				const FVertexFactoryType* VertexFactoryType = Shader->GetVertexFactoryType(GetPointerTable());
				OutputDevice.Logf(TEXT("%s, %s, %s, %s, %s, %s, %s, %s"),
					GetShaderFrequencyString(Shader->GetFrequency()),
					*LegacyShaderPlatformToShaderFormat(GetShaderPlatform()).ToString(),
					VertexFactoryType ? VertexFactoryType->GetName() : TEXT("null"),
					Shader->GetType(GetPointerTable())->GetName(),
					*Shader->GetHash().ToString(),
					*Shader->GetVertexFactoryHash().ToString(),
					*Shader->GetOutputHash().ToString(),
					TEXT("true")
					);
			}
		}
	}
}

void FMaterialShaderMap::PostFinalizeContent()
{
	UniformBufferLayout.SafeRelease();
	UniformBufferLayoutVS.SafeRelease();

	if (GetContent())
	{
		const FMaterialUniformView Uniforms = GetUniforms();
		UniformBufferLayout = RHICreateUniformBufferLayout(Uniforms.GetUniformBufferLayoutInitializer());
		const FCompactUniformExpressionSet* CompactUniformsVS = Uniforms.GetCompactUniformsVS();
		if (CompactUniformsVS)
		{
			UniformBufferLayoutVS = RHICreateUniformBufferLayout(CompactUniformsVS->UniformBufferLayoutInitializer);
		}
	}
}

void FMaterialShaderMap::ShaderMapResourceExplicitRelease(const FShaderMapResource* ShaderMapResource)
{
	EShaderPlatform ShaderPlatform = ShaderMapResource->GetPlatform();

	// visit cached Material shader map and remove ones that have been released (possibly due to GC leak) to avoid use after free in RT
	FScopeLock ScopeLock(&GIdToMaterialShaderMapCS);
	for (auto MaterialMapIterator = GIdToMaterialShaderMap[ShaderPlatform].CreateIterator(); MaterialMapIterator; ++MaterialMapIterator)
	{
		if (MaterialMapIterator->Value->GetResource() == ShaderMapResource)
		{
			// The FMaterialShaderMap uses bRegistered to track whether it has been added to the global map.
			// If we remove it through explicit release we must unregister or an assert will fire from FMaterialShaderMap::Release()
			MaterialMapIterator->Value->bRegistered = false;
			MaterialMapIterator.RemoveCurrent();
		}
	}
}

/**
 * Dump material stats for a given platform.
 * 
 * @param	Platform	Platform to dump stats for.
 */
void DumpMaterialStats(EShaderPlatform Platform)
{
#if ALLOW_DEBUG_FILES && ALLOW_SHADERMAP_DEBUG_DATA
	FDiagnosticTableViewer MaterialViewer(*FDiagnosticTableViewer::GetUniqueTemporaryFilePath(TEXT("MaterialStats")));

	//#todo-rco: Pipelines

	// Mapping from friendly material name to shaders associated with it.
	TMultiMap<FString, TShaderRef<FShader>> MaterialToShaderMap;
	TMultiMap<FString, FShaderPipeline*> MaterialToShaderPipelineMap;

	struct FMaterialInfo
	{
		uint32 CodeSize;
		bool bUseForRendering;
	};

	// Set of material names.
	TMap<FString, FMaterialInfo> MaterialStats;

	// Look at in-memory shader use.
#if WITH_EDITOR
	FRWLock* DeserializingLockPtr = UE::Materials::GetMaterialCompileHost().GetDeserializingMaterialShaderMapsLock();
	TOptional<FWriteScopeLock> DeserializingLock;
	if (DeserializingLockPtr)
	{
		DeserializingLock.Emplace(*DeserializingLockPtr);
	}
#endif
	FScopeLock AllMatSMAccess(&FMaterialShaderMap::AllMaterialShaderMapsGuard);
	for (int32 ShaderMapIndex = 0; ShaderMapIndex < FMaterialShaderMap::AllMaterialShaderMaps.Num(); ShaderMapIndex++)
	{
		FMaterialShaderMap* MaterialShaderMap = FMaterialShaderMap::AllMaterialShaderMaps[ShaderMapIndex];
		TMap<FShaderId, TShaderRef<FShader>> Shaders;
		TArray<FShaderPipelineRef> ShaderPipelines;
		MaterialShaderMap->GetShaderList(Shaders);
		MaterialShaderMap->GetShaderPipelineList(ShaderPipelines);
		FShaderMapResource* Resource = MaterialShaderMap->GetResource();

		FMaterialInfo MI;
		MI.CodeSize = 0;

		// Add friendly name to list of materials.
		FString FriendlyName = MaterialShaderMap->GetFriendlyName();

#if !WITH_EDITORONLY_DATA
		if (FriendlyName.IsEmpty() && Resource != nullptr)
		{
			FriendlyName = Resource->GetOwnerName().ToString();
			MI.CodeSize = MaterialShaderMap->GetFrozenContentSize() + Resource->GetSizeBytes();
			MI.bUseForRendering = Resource->ContainsAtLeastOneRHIShaderCreated();
		}
#endif

		MaterialStats.FindOrAdd(FriendlyName, MI);

		// Add shaders to mapping per friendly name as there might be multiple
		for (auto& KeyValue : Shaders)
		{
			MaterialToShaderMap.AddUnique(FriendlyName, KeyValue.Value);
		}

		for (const FShaderPipelineRef& Pipeline : ShaderPipelines)
		{
			for (const TShaderRef<FShader>& Shader : Pipeline.GetShaders())
			{
				MaterialToShaderMap.AddUnique(FriendlyName, Shader);
			}
			MaterialToShaderPipelineMap.AddUnique(FriendlyName, Pipeline.GetPipeline());
		}
	}

	// Write a row of headings for the table's columns.
	MaterialViewer.AddColumn(TEXT("Name"));
	MaterialViewer.AddColumn(TEXT("Shaders"));
	MaterialViewer.AddColumn(TEXT("Code Size"));
	MaterialViewer.AddColumn(TEXT("Used For Rendering"));
	MaterialViewer.AddColumn(TEXT("Pipelines"));
	MaterialViewer.CycleRow();

	// Iterate over all materials, gathering shader stats.
	int32 TotalCodeSize = 0;
	int32 TotalShaderCount = 0;
	int32 TotalShaderPipelineCount = 0;
	int32 TotalUsedShaderMapCount = 0;

	for (TMap<FString, FMaterialInfo>::TIterator It(MaterialStats); It; ++It)
	{
		// Retrieve list of shaders in map.
		TArray<TShaderRef<FShader>> Shaders;
		MaterialToShaderMap.MultiFind(It.Key(), Shaders);
		TArray<FShaderPipeline*> ShaderPipelines;
		MaterialToShaderPipelineMap.MultiFind(It.Key(), ShaderPipelines);

		// Iterate over shaders and gather stats.
		FMaterialInfo& MI = It.Value();

#if WITH_EDITORONLY_DATA
		if (MI.CodeSize == 0)
		{
			for (int32 ShaderIndex = 0; ShaderIndex < Shaders.Num(); ShaderIndex++)
			{
				const TShaderRef<FShader>& Shader = Shaders[ShaderIndex];
				MI.CodeSize += Shader->GetCodeSize();
			}
		}
#endif

		TotalCodeSize += MI.CodeSize;
		TotalShaderCount += Shaders.Num();
		TotalShaderPipelineCount += ShaderPipelines.Num();
		TotalUsedShaderMapCount += MI.bUseForRendering ? 1 : 0;

		// Dump stats
		MaterialViewer.AddColumn(*It.Key());
		MaterialViewer.AddColumn(TEXT("%u"), Shaders.Num());
		MaterialViewer.AddColumn(TEXT("%u"), MI.CodeSize);
		MaterialViewer.AddColumn(TEXT("%u"), MI.bUseForRendering);
		MaterialViewer.AddColumn(TEXT("%u"), ShaderPipelines.Num());
		MaterialViewer.CycleRow();
	}

	// Add a total row.
	MaterialViewer.CycleRow();
	MaterialViewer.AddColumn(TEXT("Total"));
	MaterialViewer.AddColumn(TEXT("%u"), TotalShaderCount);
	MaterialViewer.AddColumn(TEXT("%u"), TotalCodeSize);
	MaterialViewer.AddColumn(TEXT("%u"), TotalUsedShaderMapCount);
	MaterialViewer.AddColumn(TEXT("%u"), TotalShaderPipelineCount);
	MaterialViewer.CycleRow();
#endif // ALLOW_DEBUG_FILES && ALLOW_SHADERMAP_DEBUG_DATA
}

#if WITH_EDITOR
/** Hashes the material-specific part of this shader map Id. */
uint64 FMaterialShaderMapId::GetMaterialHash(bool bWithStaticParameters) const
{
	check(IsContentValid());
	FXxHash64Builder HashState;

	HashState.Update((const uint8*)&Usage, sizeof(Usage));
	if (Usage == EMaterialShaderMapUsage::MaterialExportCustomOutput)
	{
		HashState.Update(*UsageCustomOutput, UsageCustomOutput.NumBytesWithoutNull());
	}

	HashState.Update((const uint8*)&BaseMaterialId, sizeof(BaseMaterialId));

	FString QualityLevelString;
	GetMaterialQualityLevelName(QualityLevel, QualityLevelString);
	HashState.Update(*QualityLevelString, QualityLevelString.NumBytesWithoutNull());

	HashState.Update((const uint8*)&FeatureLevel, sizeof(FeatureLevel));

	// Hash the static parameters
	if (bWithStaticParameters)
	{
		for (const FStaticSwitchParameter& StaticSwitchParameter : StaticSwitchParameters)
		{
			StaticSwitchParameter.UpdateHash(HashState);
		}
	}
	for (const FStaticComponentMaskParameter& StaticComponentMaskParameter : StaticComponentMaskParameters)
	{
		StaticComponentMaskParameter.UpdateHash(HashState);
	}
	for (const FStaticTerrainLayerWeightParameter& StaticTerrainLayerWeightParameter : TerrainLayerWeightParameters)
	{
		StaticTerrainLayerWeightParameter.UpdateHash(HashState);
	}
	if (MaterialLayersId)
	{
		MaterialLayersId->UpdateHash(HashState);
	}

	for (int32 FunctionIndex = 0; FunctionIndex < ReferencedFunctions.Num(); FunctionIndex++)
	{
		HashState.Update((const uint8*)&ReferencedFunctions[FunctionIndex], sizeof(ReferencedFunctions[FunctionIndex]));
	}

	for (int32 CollectionIndex = 0; CollectionIndex < ReferencedParameterCollections.Num(); CollectionIndex++)
	{
		HashState.Update((const uint8*)&ReferencedParameterCollections[CollectionIndex], sizeof(ReferencedParameterCollections[CollectionIndex]));
	}

	for (int32 VertexFactoryIndex = 0; VertexFactoryIndex < VertexFactoryTypeDependencies.Num(); VertexFactoryIndex++)
	{
		HashState.Update((const uint8*)&VertexFactoryTypeDependencies[VertexFactoryIndex].VFSourceHash, sizeof(VertexFactoryTypeDependencies[VertexFactoryIndex].VFSourceHash));
	}

	HashState.Update((const uint8*)&TextureReferencesHash, sizeof(TextureReferencesHash));

	HashState.Update((const uint8*)&ExpressionIncludesHash, sizeof(ExpressionIncludesHash));

	HashState.Update((const uint8*)&BasePropertyOverridesHash, sizeof(BasePropertyOverridesHash));

	HashState.Update((const uint8*)&bUsingNewHLSLGenerator, sizeof(bUsingNewHLSLGenerator));

	HashState.Update((const uint8*)&bSimplifiedRayTracingMaterial, sizeof(bSimplifiedRayTracingMaterial));

	if (PreferredShaderCodeFormat != NAME_None)
	{
		const FString PreferredShaderCodeFormatString = PreferredShaderCodeFormat.ToString();
		HashState.Update((const uint8*)*PreferredShaderCodeFormatString, PreferredShaderCodeFormatString.NumBytesWithNull());
	}

	HashState.Update((const uint8*)&ExternalCodeReferencesHash, sizeof(ExternalCodeReferencesHash));

	SubstrateCompilationConfig.UpdateHash(HashState);

	return HashState.Finalize().Hash;
}

void FMaterialShaderMapId::UpdateFromParameterSet(const FStaticParameterSet& StaticParameters)
{
	struct FStaticParameterCompare
	{
		bool operator()(const FStaticParameterBase& Lhs, const FStaticParameterBase& Rhs) const
		{
			if (Lhs.ParameterInfo.Association != Rhs.ParameterInfo.Association) return Lhs.ParameterInfo.Association < Rhs.ParameterInfo.Association;
			else if (Lhs.ParameterInfo.Index != Rhs.ParameterInfo.Index) return Lhs.ParameterInfo.Index < Rhs.ParameterInfo.Index;
			else return Lhs.ParameterInfo.Name.LexicalLess(Rhs.ParameterInfo.Name);
		}
	};

	struct FStaticTerrainLayerWeightParameterCompare
	{
		bool operator()(const FStaticTerrainLayerWeightParameter& Lhs, const FStaticTerrainLayerWeightParameter& Rhs) const
		{
			return Lhs.LayerName.LexicalLess(Rhs.LayerName);
		}
	};

	StaticSwitchParameters = StaticParameters.StaticSwitchParameters;
	StaticComponentMaskParameters = StaticParameters.EditorOnly.StaticComponentMaskParameters;
	TerrainLayerWeightParameters = StaticParameters.EditorOnly.TerrainLayerWeightParameters;
	if (StaticParameters.bHasMaterialLayers)
	{
		MaterialLayersId = StaticParameters.MaterialLayers.GetID(StaticParameters.EditorOnly.MaterialLayers);
	}

	// Sort the arrays by parameter name, ensure the ID is not influenced by the order
	StaticSwitchParameters.Sort(FStaticParameterCompare());
	StaticComponentMaskParameters.Sort(FStaticParameterCompare());
	TerrainLayerWeightParameters.Sort(FStaticTerrainLayerWeightParameterCompare());

	// since bOverrides aren't used to check id matches, make sure they're consistently set to false in the static parameter set as part of the id.
	// this ensures deterministic cook results, rather than allowing bOverride to be set in the shader map's copy of the id based on the first id used.
	for (FStaticSwitchParameter& StaticSwitchParameter : StaticSwitchParameters)
	{
		StaticSwitchParameter.bOverride = false;
	}
	for (FStaticComponentMaskParameter& StaticComponentMaskParameter : StaticComponentMaskParameters)
	{
		StaticComponentMaskParameter.bOverride = false;
	}
}

void FMaterialShaderMapId::AppendStaticParameters(FShaderKeyGenerator& KeyGen) const
{
	for (const FStaticSwitchParameter& StaticSwitchParameter : StaticSwitchParameters)
	{
		StaticSwitchParameter.Append(KeyGen);
	}
	for (const FStaticComponentMaskParameter& StaticComponentMaskParameter : StaticComponentMaskParameters)
	{
		StaticComponentMaskParameter.Append(KeyGen);
	}
	for (const FStaticTerrainLayerWeightParameter& StaticTerrainLayerWeightParameter : TerrainLayerWeightParameters)
	{
		StaticTerrainLayerWeightParameter.Append(KeyGen);
	}
}

void FMaterialShaderMapId::SetShaderDependencies(const TArray<FShaderType*>& ShaderTypes, const TArray<const FShaderPipelineType*>& ShaderPipelineTypes, const TArray<FVertexFactoryType*>& VFTypes, EShaderPlatform ShaderPlatform)
{
	if (!FPlatformProperties::RequiresCookedData() && AllowShaderCompiling())
	{
		for (const FShaderType* ShaderType : ShaderTypes)
		{
			FShaderTypeDependency Dependency;
			Dependency.ShaderTypeName = ShaderType->GetHashedName();
			Dependency.SourceHash = ShaderType->GetSourceHash(ShaderPlatform);
			for (int32 Id = 0; Id < ShaderType->GetPermutationCount(); ++Id)
			{
				Dependency.PermutationId = Id;
				ShaderTypeDependencies.Add(Dependency);
			}
		}

		for (const FVertexFactoryType* VFType : VFTypes)
		{
			FVertexFactoryTypeDependency Dependency;
			Dependency.VertexFactoryTypeName = VFType->GetHashedName();
			Dependency.VFSourceHash = VFType->GetSourceHash(ShaderPlatform);
			VertexFactoryTypeDependencies.Add(Dependency);
		}

		for (const FShaderPipelineType* Pipeline : ShaderPipelineTypes)
		{
			FShaderPipelineTypeDependency Dependency;
			Dependency.ShaderPipelineTypeName = Pipeline->GetHashedName();
			Dependency.StagesSourceHash = Pipeline->GetSourceHash(ShaderPlatform);
			ShaderPipelineTypeDependencies.Add(Dependency);
		}
	}
}

void FMaterialShaderType::BeginCompileShader(
	EShaderCompileJobPriority Priority,
	uint32 ShaderMapJobId,
	int32 PermutationId,
	const FMaterial* Material,
	const FMaterialCompilationOutput& CompilationOutput,
	FSharedShaderCompilerEnvironment* MaterialEnvironment,
	EShaderPlatform Platform,
	EShaderPermutationFlags PermutationFlags,
	TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs,
	const FString& DebugGroupName,
	const TCHAR* DebugDescription,
	const TCHAR* DebugExtension) const
{
	UE::Materials::GetMaterialCompileHost().BeginCompileMaterialShader(
		*this, Priority, ShaderMapJobId, PermutationId, Material, CompilationOutput, MaterialEnvironment,
		Platform, PermutationFlags, NewJobs, DebugGroupName, DebugDescription, DebugExtension);
}

void FMaterialShaderType::BeginCompileShaderPipeline(
	EShaderCompileJobPriority Priority,
	uint32 ShaderMapJobId,
	EShaderPlatform Platform,
	EShaderPermutationFlags PermutationFlags,
	const FMaterial* Material,
	const FMaterialCompilationOutput& CompilationOutput,
	FSharedShaderCompilerEnvironment* MaterialEnvironment,
	const FShaderPipelineType* ShaderPipeline,
	TArray<TRefCountPtr<FShaderCommonCompileJob>>& NewJobs,
	const FString& DebugGroupName,
	const TCHAR* DebugDescription,
	const TCHAR* DebugExtension)
{
	UE::Materials::GetMaterialCompileHost().BeginCompileMaterialShaderPipeline(
		Priority, ShaderMapJobId, Platform, PermutationFlags, Material, CompilationOutput, MaterialEnvironment,
		ShaderPipeline, NewJobs, DebugGroupName, DebugDescription, DebugExtension);
}

void FMaterialShaderType::SetupCompileEnvironment(
	EShaderPlatform Platform,
	const FMaterialShaderParameters& MaterialParameters,
	int32 PermutationId,
	EShaderPermutationFlags PermutationFlags,
	FShaderCompilerEnvironment& Environment) const
{
	// Set precision environment first, so shader type has a chance to override it
	MaterialParameters.SetupPrecisionCompileEnvironment(Platform, Environment);

	// Allow the shader type to modify its compile environment.
	ModifyCompilationEnvironment(FMaterialShaderPermutationParameters(Platform, MaterialParameters, PermutationId, PermutationFlags), Environment);
}

FMaterialShaderMap* FMaterialShaderMap::FindCompilingShaderMap(uint32 CompilingId)
{
	return UE::Materials::GetMaterialCompileHost().FindCompilingShaderMap(CompilingId);
}

void FMaterialShaderMap::CheckReleaseCompilingId()
{
	UE::Materials::GetMaterialCompileHost().CheckReleaseShaderMapCompilingId(*this);
}

static FHashedName GetPreprocessedSourceKey(const FVertexFactoryType* VertexFactoryType, const FShaderType* ShaderType, int32 PermutationId)
{
	if (VertexFactoryType)
	{
		return FHashedName(FString::Printf(TEXT("%s/%s/%d"), VertexFactoryType->GetName(), ShaderType->GetName(), PermutationId));
	}
	else
	{
		return FHashedName(FString::Printf(TEXT("%s/%d"), ShaderType->GetName(), PermutationId));
	}
}

const FMemoryImageString* FMaterialShaderMap::GetShaderSource(const FVertexFactoryType* VertexFactoryType, const FShaderType* ShaderType, int32 PermutationId) const
{
	FHashedName Key = GetPreprocessedSourceKey(VertexFactoryType, ShaderType, PermutationId);
	for (const FMaterialProcessedSource& Source : GetContent()->ShaderProcessedSource)
	{
		if (Source.Name == Key)
		{
			return &Source.Source;
		}
	}

	return nullptr;
}

FMaterialShaderMap* FMaterialShaderMap::AcquireFinalizedClone()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterialShaderMap::AcquireFinalizedClone);

	checkSlow(IsInGameThread());

	const FMaterialShaderMapContent* LocalContent = GetContent();
	FShaderMapResourceCode* LocalCode = GetResourceCode();

	checkf(LocalContent, TEXT("Can't clone shader map %s"), GetFriendlyName());
	checkf(LocalCode, TEXT("Can't clone shader map %s"), GetFriendlyName());

	if (GetFrozenContentSize() == 0u)
	{
		// If content isn't frozen yet, make sure to finalize it before making clone
		const_cast<FMaterialShaderMapContent*>(LocalContent)->Finalize(LocalCode);
	}

	LocalContent->Validate(*this);

	if (FinalizedClone && FinalizedClone->GetShaderContentHash() == GetShaderContentHash())
	{
		// Re-used existing clone if it's still valid
		return FinalizedClone;
	}

	FMaterialShaderMap* Clone = new FMaterialShaderMap();
	Clone->ShaderMapId = ShaderMapId;
	Clone->bCompilationFinalized = bCompilationFinalized;
	Clone->bCompiledSuccessfully = bCompiledSuccessfully;
	Clone->bIsPersistent = bIsPersistent;
	Clone->AssignCopy(*this);
	Clone->AssociateWithAssets(CopyAssociatedAssets());

	FinalizedClone = Clone;
	return Clone;
}

FMaterialShaderMap* FMaterialShaderMap::GetFinalizedClone() const
{
	return FinalizedClone;
}

void FMaterialShaderMap::ImportShaders(const FMaterialShaderMap& Source)
{
	check(IsInGameThread());
	check(CompilingId != 0u);

	FMaterialShaderMapContent* LocalContent = GetMutableContent();
	FShaderMapResourceCode* LocalCode = GetResourceCode();
	LocalContent->ImportShaders(*Source.GetContent(), Source, *LocalCode);
	for (const FMeshMaterialShaderMap* SourceMeshShaderMap : Source.GetContent()->OrderedMeshShaderMaps)
	{
		if (SourceMeshShaderMap)
		{
			LocalContent->AcquireMeshShaderMap(SourceMeshShaderMap->GetVertexFactoryTypeName())->ImportShaders(*SourceMeshShaderMap, Source, *LocalCode);
		}
	}
}

bool FMaterialShaderMap::RemoveImportedShaders(const FVertexFactoryType* VertexFactoryType, TConstArrayView<const FShaderType*> ShaderTypes)
{
	check(IsInGameThread());
	check(CompilingId != 0u);

	FMaterialShaderMapContent* LocalContent = GetMutableContent();
	FShaderMapContent* ShadersContent = LocalContent;
	if (VertexFactoryType)
	{
		ShadersContent = const_cast<FMeshMaterialShaderMap*>(LocalContent->GetMeshShaderMap(VertexFactoryType->GetHashedName()));
		if (!ShadersContent)
		{
			return false;
		}
	}

	TArray<FHashedName, TInlineAllocator<4>> TypeNames;
	for (const FShaderType* ShaderType : ShaderTypes)
	{
		TypeNames.Add(ShaderType->GetHashedName());
	}
	FShaderMapResourceCode* LocalCode = GetResourceCode();
	TSet<FShaderHash> HashesToRemove;
	ShadersContent->GetImportedShaderHashes(TypeNames, *LocalCode, HashesToRemove);
	if (HashesToRemove.IsEmpty())
	{
		return false;
	}

	// Shaders with the same output share their code. All shaders with the code are removed, of any type and vertex factory, so that the code goes
	// too: a shader compiled again would otherwise share it and look imported. Removed pipelines' own stages also go, and so do the other shaders
	// with their code.
	TArray<FShaderMapContent*, TInlineAllocator<16>> Contents = { LocalContent };
	for (FMeshMaterialShaderMap* MeshShaderMap : LocalContent->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			Contents.Add(MeshShaderMap);
		}
	}
	TSet<FShaderHash> RemovedHashes;
	while (!HashesToRemove.IsEmpty())
	{
		RemovedHashes.Append(HashesToRemove);
		TSet<FShaderHash> RemovedStageHashes;
		for (FShaderMapContent* RemovingContent : Contents)
		{
			RemovingContent->RemoveShadersWithOutput(HashesToRemove, RemovedStageHashes);
		}
		HashesToRemove = RemovedStageHashes.Difference(RemovedHashes);
	}

	// No shader has the code anymore, which finalizing the map requires.
	for (const FShaderHash& RemovedHash : RemovedHashes)
	{
		LocalCode->RemoveShader(RemovedHash);
	}
	return true;
}

uint32 FMaterialShaderMap::GetMaxTextureSamplers() const
{
	uint32 MaxTextureSamplers = GetContent()->GetMaxTextureSamplersShaderMap(*this);

	for (int32 Index = 0; Index < GetContent()->OrderedMeshShaderMaps.Num(); Index++)
	{
		const FMeshMaterialShaderMap* MeshShaderMap = GetContent()->OrderedMeshShaderMaps[Index];
		if (MeshShaderMap)
		{
			MaxTextureSamplers = FMath::Max(MaxTextureSamplers, MeshShaderMap->GetMaxTextureSamplersShaderMap(*this));
		}
	}

	return MaxTextureSamplers;
}

void FMaterialShaderMap::GetEstimatedLWCFuncUsageComplexity(uint32& LWCComplexityVS, uint32& LWCComplexityPS, uint32& LWCComplexityCS) const
{
	auto GetLWCComplexity = [](const uint16 (&Usages)[(int)ELWCFunctionKind::Max]) {
		int Complexity = 0;
		for (int Idx = 0; Idx < (int)ELWCFunctionKind::Max; Idx++)
		{
			int CurUsages = Usages[Idx];
			int Cost;
			switch ((ELWCFunctionKind)Idx)
			{
				// Somewhat arbitrary, but broadly assigns cost classes compared to working in a local/translated space instead.
				case ELWCFunctionKind::Constructor:
				case ELWCFunctionKind::Promote:
					Cost = 0;
					break;
				case ELWCFunctionKind::Demote:
					Cost = 10;
					break;
				case ELWCFunctionKind::Add:
				case ELWCFunctionKind::Subtract:
					Cost = 20;
					break;
				case ELWCFunctionKind::MultiplyVectorVector:
				case ELWCFunctionKind::MultiplyVectorMatrix:
				case ELWCFunctionKind::MultiplyMatrixMatrix:
				case ELWCFunctionKind::Divide:
					Cost = 30;
					break;
				default:
					Cost = 40;
			}
			Complexity += Cost * CurUsages;
		}
		return Complexity;
	};
	LWCComplexityVS = GetLWCComplexity(GetContent()->MaterialCompilationOutput.EstimatedLWCFuncUsagesVS);
	LWCComplexityPS = GetLWCComplexity(GetContent()->MaterialCompilationOutput.EstimatedLWCFuncUsagesPS);
	LWCComplexityCS = GetLWCComplexity(GetContent()->MaterialCompilationOutput.EstimatedLWCFuncUsagesCS);
}

void FMaterialShaderMap::InitializeForODSC(EShaderPlatform TargetShaderPlatform, const FMaterialCompilationOutput& NewCompilationOutput)
{
	// Empty Content
	FMaterialShaderMapContent* NewContent = new FMaterialShaderMapContent(TargetShaderPlatform);
	NewContent->MaterialCompilationOutput = NewCompilationOutput;
	AssignContent(NewContent);

	// Empty Code
	GetResourceCode();
}

void FMaterialShaderMap::GetOutdatedTypes(TArray<const FShaderType*>& OutdatedShaderTypes, TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, TArray<const FVertexFactoryType*>& OutdatedFactoryTypes) const
{
	FShaderMapBase::GetOutdatedTypes(OutdatedShaderTypes, OutdatedShaderPipelineTypes, OutdatedFactoryTypes);

	for (FMeshMaterialShaderMap* MeshShaderMap : GetContent()->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			MeshShaderMap->GetOutdatedTypes(*this, OutdatedShaderTypes, OutdatedShaderPipelineTypes, OutdatedFactoryTypes);
		}
	}
}

void FMaterialShaderMap::SaveShaderStableKeys(EShaderPlatform TargetShaderPlatform, const FStableShaderKeyAndValue& SaveKeyVal)
{
	FShaderMapBase::SaveShaderStableKeys(TargetShaderPlatform, SaveKeyVal);
	for (FMeshMaterialShaderMap* MeshShaderMap : GetContent()->OrderedMeshShaderMaps)
	{
		if (MeshShaderMap)
		{
			MeshShaderMap->SaveShaderStableKeys(*this, TargetShaderPlatform, SaveKeyVal);
		}
	}
}
#endif // WITH_EDITOR

