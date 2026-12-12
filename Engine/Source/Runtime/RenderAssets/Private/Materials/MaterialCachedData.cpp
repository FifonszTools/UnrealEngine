// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialCachedData.h"

#include "Engine/Texture.h"
#include "Engine/TextureCollection.h"
#include "Engine/ToonProfile.h"
#include "MaterialCache/MaterialCacheField.h"
#include "MaterialQualityLevel.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/IMaterialHost.h"
#include "Materials/MaterialGrassDataProvider.h"
#include "Materials/MaterialParameterCollection.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "UObject/UE5MainStreamObjectVersion.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialCachedData)

#define LOCTEXT_NAMESPACE "Material"

const FMaterialCachedParameterEntry FMaterialCachedParameterEntry::EmptyData{};
const FMaterialCachedExpressionData FMaterialCachedExpressionData::EmptyData{};
const FMaterialCachedExpressionEditorOnlyData FMaterialCachedExpressionEditorOnlyData::EmptyData{};

static_assert((uint64)(EMaterialProperty::MP_MaterialAttributes)-1 < (8 * sizeof(FMaterialCachedExpressionData::PropertyConnectedMask)), "PropertyConnectedMask cannot contain entire EMaterialProperty enumeration.");

FString FParameterAssetPathsEntry::ToString() const
{
	FString Result;
	for (const auto& Element : AssetPaths)
	{
		const FString& AssetPath = Element.Key;
		const int32 PathCounter = Element.Value;

		if (PathCounter > 1)
		{
			Result += FString::Printf(TEXT("\n %dx %s"), PathCounter, *AssetPath);
		}
		else
		{
			Result += FString::Printf(TEXT("\n %s"), *AssetPath);
		}
	}

	return Result;
}

FMaterialCachedExpressionData::FMaterialCachedExpressionData()
	: FunctionInfosStateCRC(0xffffffff)
	, bHasMaterialLayers(false)
	, bHasRuntimeVirtualTextureOutput(false)
	, bHasFirstPersonOutput(false)
	, bUsesTemporalResponsiveness(false)
	, bUsesMotionVectorWorldOffset(false)
	, bSamplesMaterialCache(false)
	, bAutoBindsMaterialCacheField(false)
	, bHasMaterialCacheOutput(false)
	, bMaterialCacheHasNonUVDerivedExpression(false)
	, bHasSceneColor(false)
	, bHasPerInstanceCustomData(false)
	, bHasPerInstanceRandom(false)
	, bHasVertexInterpolator(false)
	, bHasCustomizedUVs(false)
	, bHasMeshPaintTexture(false)
	, bHasWorldPosition(false)
{
	QualityLevelsUsed.AddDefaulted(EMaterialQualityLevel::Num);
#if WITH_EDITORONLY_DATA
	EditorOnlyData = MakeShared<FMaterialCachedExpressionEditorOnlyData>();
#endif // WITH_EDITORONLY_DATA
}

void FMaterialCachedExpressionData::AddReferencedObjects(FReferenceCollector& Collector)
{
#if WITH_EDITORONLY_DATA
 	Collector.AddStableReferenceArray(&EditorOnlyData->EditorReferencedDefaultTextures);
#endif
	Collector.AddStableReferenceArray(&ReferencedTextureCollections);
	for (TPair<FName, TObjectPtr<UObject>>& ItPair : NamedGrassTypes)
	{
		Collector.AddStableReference(&ItPair.Value);
	}
	Collector.AddStableReferenceArray(&MaterialCacheTags);
	Collector.AddStableReferenceArray(&MaterialLayers.Layers);
	Collector.AddStableReferenceArray(&MaterialLayers.Blends);
	for (FMaterialFunctionInfo& FunctionInfo : FunctionInfos)
	{
		Collector.AddStableReference(&FunctionInfo.Function);
	}
	for (FMaterialParameterCollectionInfo& ParameterCollectionInfo : ParameterCollectionInfos)
	{
		Collector.AddStableReference(&ParameterCollectionInfo.ParameterCollection);
	}
}

void FMaterialCachedExpressionData::AppendReferencedFunctionIdsTo(TArray<FGuid>& Ids) const
{
	Ids.Reserve(Ids.Num() + FunctionInfos.Num());
	for (const FMaterialFunctionInfo& FunctionInfo : FunctionInfos)
	{
		Ids.AddUnique(FunctionInfo.StateId);
	}
}

void FMaterialCachedExpressionData::AppendReferencedParameterCollectionIdsTo(TArray<FGuid>& Ids) const
{
	Ids.Reserve(Ids.Num() + ParameterCollectionInfos.Num());
	for (const FMaterialParameterCollectionInfo& CollectionInfo : ParameterCollectionInfos)
	{
		Ids.AddUnique(CollectionInfo.StateId);
	}
}

uint64 FMaterialCachedExpressionData::GetExternalCodeReferencesHash() const
{
	return UE::Materials::GetMaterialBuildHost().GetExternalCodeReferencesHash(*this);
}

#if WITH_EDITOR
void FMaterialCachedExpressionData::AnalyzeMaterial(UMaterial& Material, const FMaterialLayersFunctions* LayersOverrides)
{
	UE::Materials::GetMaterialBuildHost().AnalyzeMaterialCachedExpressionData(*this, Material, LayersOverrides);
}

void FMaterialCachedExpressionData::Validate(const UMaterialInterface& Material)
{
	UE::Materials::GetMaterialBuildHost().ValidateMaterialCachedExpressionData(*this, Material);
}
#endif // WITH_EDITOR

int32 FMaterialCachedExpressionData::FindParameterIndex(EMaterialParameterType Type, const FMemoryImageMaterialParameterInfo& ParameterInfo) const
{
	const FMaterialCachedParameterEntry& Entry = GetParameterTypeEntry(Type);
	const FSetElementId ElementId = Entry.ParameterInfoSet.FindId(FMaterialParameterInfo(ParameterInfo));
	return ElementId.AsInteger();
}

void FMaterialCachedExpressionData::FillParameterMetadataByIndex(EMaterialParameterType Type, int32 ParameterIndex, FMaterialParameterMetadata& OutResult, const UMaterialInterface& Owner) const
{
	FillParameterPropertiesByIndex(Type, ParameterIndex, OutResult);
	FillParameterValueByIndex(Type, ParameterIndex, OutResult, Owner);
}

void FMaterialCachedExpressionData::FillParameterPropertiesByIndex(EMaterialParameterType Type, int32 ParameterIndex, FMaterialParameterMetadata& OutResult) const
{
#if WITH_EDITORONLY_DATA
	bool bIsEditorOnlyDataStripped = true;
	if (EditorOnlyData)
	{
		const FMaterialCachedParameterEditorEntry& EditorEntry = EditorOnlyData->EditorEntries[(int32)Type];
		bIsEditorOnlyDataStripped = EditorEntry.EditorInfo.Num() == 0;
		if (!bIsEditorOnlyDataStripped)
		{
			const FMaterialCachedParameterEditorInfo& EditorInfo = EditorEntry.EditorInfo[ParameterIndex];
			OutResult.ExpressionGuid = EditorInfo.ExpressionGuid;
			OutResult.Description = EditorInfo.Description;
			OutResult.Group = EditorInfo.Group;
			OutResult.SortPriority = EditorInfo.SortPriority;
		}
	}
#endif // WITH_EDITORONLY_DATA

	switch (Type)
	{
	case EMaterialParameterType::Scalar:
		OutResult.PrimitiveDataIndex = ScalarPrimitiveDataIndexValues[ParameterIndex];
#if WITH_EDITORONLY_DATA
		if (EditorOnlyData && !bIsEditorOnlyDataStripped)
		{
			OutResult.ScalarMin = EditorOnlyData->ScalarMinMaxValues[ParameterIndex].X;
			OutResult.ScalarMax = EditorOnlyData->ScalarMinMaxValues[ParameterIndex].Y;
			OutResult.ScalarEnumeration = EditorOnlyData->ScalarEnumerationValues[ParameterIndex];
			OutResult.ScalarEnumerationIndex = EditorOnlyData->ScalarEnumerationIndexValues[ParameterIndex];
			{
				const TSoftObjectPtr<UObject>& Curve = EditorOnlyData->ScalarCurveValues[ParameterIndex];
				const TSoftObjectPtr<UObject>& Atlas = EditorOnlyData->ScalarCurveAtlasValues[ParameterIndex];
				if (!Curve.IsNull() && !Atlas.IsNull())
				{
					OutResult.ScalarCurve = UE::Materials::GetMaterialHost().ToCurveLinearColorSoftPtr(Curve);
					OutResult.ScalarAtlas = UE::Materials::GetMaterialHost().ToCurveLinearColorAtlasSoftPtr(Atlas);
					OutResult.bUsedAsAtlasPosition = true;
				}
			}
		}
#endif // WITH_EDITORONLY_DATA
		break;
	case EMaterialParameterType::Vector:
		OutResult.PrimitiveDataIndex = VectorPrimitiveDataIndexValues[ParameterIndex];
#if  WITH_EDITORONLY_DATA
		if (EditorOnlyData && !bIsEditorOnlyDataStripped)
		{
			OutResult.ChannelNames = EditorOnlyData->VectorChannelNameValues[ParameterIndex];
			OutResult.bUsedAsChannelMask = EditorOnlyData->VectorUsedAsChannelMaskValues[ParameterIndex];
		}
#endif // WITH_EDITORONLY_DATA
		break;
	case EMaterialParameterType::Texture:
#if WITH_EDITORONLY_DATA
		if (EditorOnlyData && !bIsEditorOnlyDataStripped)
		{
			OutResult.ChannelNames = EditorOnlyData->TextureChannelNameValues[ParameterIndex];
		}
#endif // WITH_EDITORONLY_DATA
		break;
	case EMaterialParameterType::StaticSwitch:
		OutResult.bDynamicSwitchParameter = DynamicSwitchValues[ParameterIndex];
		break;
	default:
		break;
	}
}

void FMaterialCachedExpressionData::FillParameterValueByIndex(EMaterialParameterType Type, int32 ParameterIndex, FMaterialParameterMetadata& OutResult, const UMaterialInterface& Owner) const
{
	switch (Type)
	{
	case EMaterialParameterType::Scalar:
		OutResult.Value = ScalarValues[ParameterIndex];
		break;
	case EMaterialParameterType::Vector:
		OutResult.Value = VectorValues[ParameterIndex];
		break;
	case EMaterialParameterType::DoubleVector:
		OutResult.Value = DoubleVectorValues[ParameterIndex];
		break;
	case EMaterialParameterType::Texture:
		OutResult.Value = TextureValues[ParameterIndex].LoadSynchronous();
		break;
	case EMaterialParameterType::TextureCollection:
		OutResult.Value = TextureCollectionValues[ParameterIndex].LoadSynchronous();
		break;
	case EMaterialParameterType::ParameterCollection:
		OutResult.Value = ParameterCollectionValues[ParameterIndex].LoadSynchronous();
		break;
	case EMaterialParameterType::RuntimeVirtualTexture:
		OutResult.Value = UE::Materials::GetMaterialHost().CastToRuntimeVirtualTexture(RuntimeVirtualTextureValues[ParameterIndex].LoadSynchronous());
		break;
	case EMaterialParameterType::SparseVolumeTexture:
		OutResult.Value = SparseVolumeTextureValues[ParameterIndex].LoadSynchronous();
		break;
	case EMaterialParameterType::ToonProfile:
		OutResult.Value = ToonProfileValues[ParameterIndex].LoadSynchronous();
		break;
	case EMaterialParameterType::MaterialCacheField:
		OutResult.Value = MaterialCacheFieldValues[ParameterIndex].LoadSynchronous();
		break;
	case EMaterialParameterType::Font:
		OutResult.Value = FMaterialParameterValue(UE::Materials::GetMaterialHost().CastToFont(FontValues[ParameterIndex].LoadSynchronous()), FontPageValues[ParameterIndex]);
		break;
	case EMaterialParameterType::StaticSwitch:
		OutResult.Value = StaticSwitchValues[ParameterIndex];
		break;
#if WITH_EDITORONLY_DATA
	case EMaterialParameterType::StaticComponentMask:
	{
		if (EditorOnlyData)
		{
			const FMaterialCachedParameterEditorEntry& EditorEntry = EditorOnlyData->EditorEntries[(int32)Type];
			const bool bIsEditorOnlyDataStripped = EditorEntry.EditorInfo.Num() == 0;
			if (!bIsEditorOnlyDataStripped)
			{
				OutResult.Value = EditorOnlyData->StaticComponentMaskValues[ParameterIndex];
			}
		}
		break;
	}
#endif // WITH_EDITORONLY_DATA
	default:
		checkNoEntry();
		break;
	}
}

bool FMaterialCachedExpressionData::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FUE5MainStreamObjectVersion::GUID);
	return false;
}

void FMaterialCachedExpressionData::PostSerialize(const FArchive& Ar)
{
	if (Ar.IsLoading())
	{
		if (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::IncreaseMaterialAttributesInputMask)
		{
			PropertyConnectedMask = uint64(PropertyConnectedBitmask_DEPRECATED);
		}

#if WITH_EDITORONLY_DATA
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		// Handle loading cached expression data where grass types were still serialized as an array (older
		// cooked-for-editor assets). The migration resolves Landscape-owned fallback names, so it is performed
		// by the Landscape-registered provider to keep the Engine module free of ULandscapeGrassType.
		if (!GrassTypes_DEPRECATED.IsEmpty())
		{
			if (IMaterialGrassDataProvider* GrassProvider = GetMaterialGrassDataProvider())
			{
				GrassProvider->MigrateDeprecatedGrassTypes(*this);
			}
			// Always release the deprecated references here (even when no provider was available to
			// migrate them) to preserve the original unconditional-clear behavior and avoid retaining
			// stale UObject references on the cached data.
			GrassTypes_DEPRECATED.Empty();
		}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_EDITORONLY_DATA
	}

#if WITH_EDITORONLY_DATA
	if(Ar.IsLoading())
	{
		bool bIsEditorOnlyDataStripped = true;
		if (EditorOnlyData)
		{
			const FMaterialCachedParameterEditorEntry& EditorEntry = EditorOnlyData->EditorEntries[(int32)EMaterialParameterType::StaticSwitch];
			bIsEditorOnlyDataStripped = EditorEntry.EditorInfo.Num() == 0;
		}

		if (EditorOnlyData && !bIsEditorOnlyDataStripped)
		{
			StaticSwitchValues = EditorOnlyData->StaticSwitchValues_DEPRECATED;
			check(DynamicSwitchValues.Num() == 0);
			DynamicSwitchValues.AddDefaulted(StaticSwitchValues.Num());
		}
	}
#endif
}

bool FMaterialCachedExpressionData::GetParameterValue(EMaterialParameterType Type, const FMemoryImageMaterialParameterInfo& ParameterInfo, FMaterialParameterMetadata& OutResult, const UMaterialInterface& Owner) const
{
	const int32 Index = FindParameterIndex(Type, ParameterInfo);
	if (Index != INDEX_NONE)
	{
		FillParameterMetadataByIndex(Type, Index, OutResult, Owner);
		return true;
	}

	return false;
}

FName FMaterialCachedExpressionData::GetTextureValueName(int32 ParameterIndex) const
{
	return TextureValues[ParameterIndex].ToSoftObjectPath().GetAssetPath().GetAssetName();
}

const FGuid& FMaterialCachedExpressionData::GetExpressionGuid(EMaterialParameterType Type, int32 Index) const
{
#if WITH_EDITORONLY_DATA
	if (EditorOnlyData)
	{
		// cooked materials can strip out expression guids
		if (EditorOnlyData->EditorEntries[(int32)Type].EditorInfo.Num() != 0)
		{
			return EditorOnlyData->EditorEntries[(int32)Type].EditorInfo[Index].ExpressionGuid;
		}
	}
#endif // WITH_EDITORONLY_DATA
	static const FGuid EmptyGuid;
	return EmptyGuid;
}

void FMaterialCachedExpressionData::GetAllParametersOfType(EMaterialParameterType Type, TMap<FMaterialParameterInfo, FMaterialParameterMetadata>& OutParameters, const UMaterialInterface& Owner) const
{
	const FMaterialCachedParameterEntry& Entry = GetParameterTypeEntry(Type);
	const int32 NumParameters = Entry.ParameterInfoSet.Num();
	OutParameters.Reserve(OutParameters.Num() + NumParameters);

	for (int32 ParameterIndex = 0; ParameterIndex < NumParameters; ++ParameterIndex)
	{
		const FMaterialParameterInfo& ParameterInfo = Entry.ParameterInfoSet[FSetElementId::FromInteger(ParameterIndex)];
		FMaterialParameterMetadata& Result = OutParameters.Emplace(ParameterInfo);
		FillParameterMetadataByIndex(Type, ParameterIndex, Result, Owner);
	}
}

void FMaterialCachedExpressionData::GetAllParameterInfoOfType(EMaterialParameterType Type, TArray<FMaterialParameterInfo>& OutParameterInfo, TArray<FGuid>& OutParameterIds) const
{
	const FMaterialCachedParameterEntry& Entry = GetParameterTypeEntry(Type);
	const int32 NumParameters = Entry.ParameterInfoSet.Num();
	OutParameterInfo.Reserve(OutParameterInfo.Num() + NumParameters);
	OutParameterIds.Reserve(OutParameterIds.Num() + NumParameters);

	for (TSet<FMaterialParameterInfo>::TConstIterator It(Entry.ParameterInfoSet); It; ++It)
	{
		const int32 ParameterIndex = It.GetId().AsInteger();
		OutParameterInfo.Add(*It);
		OutParameterIds.Add(GetExpressionGuid(Type, ParameterIndex));
	}
}

void FMaterialCachedExpressionData::GetAllGlobalParameterInfoOfType(EMaterialParameterType Type, TArray<FMaterialParameterInfo>& OutParameterInfo, TArray<FGuid>& OutParameterIds) const
{
	const FMaterialCachedParameterEntry& Entry = GetParameterTypeEntry(Type);
	const int32 NumParameters = Entry.ParameterInfoSet.Num();
	OutParameterInfo.Reserve(OutParameterInfo.Num() + NumParameters);
	OutParameterIds.Reserve(OutParameterIds.Num() + NumParameters);

	for (TSet<FMaterialParameterInfo>::TConstIterator It(Entry.ParameterInfoSet); It; ++It)
	{
		const FMaterialParameterInfo& ParameterInfo = *It;
		if (ParameterInfo.Association == GlobalParameter)
		{
			const int32 ParameterIndex = It.GetId().AsInteger();
			OutParameterInfo.Add(*It);
			OutParameterIds.Add(GetExpressionGuid(Type, ParameterIndex));
		}
	}
}

#if WITH_EDITORONLY_DATA
int32 FMaterialCachedExpressionData::GetDefaultTextureIdx(UObject* InTexture) const
{
	return EditorOnlyData->EditorReferencedDefaultTextures.Find(TObjectPtr<UObject>(InTexture));
}
#endif

#undef LOCTEXT_NAMESPACE
