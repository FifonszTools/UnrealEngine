// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialInstanceConstant.cpp: MaterialInstanceConstant implementation.
=============================================================================*/

#include "Materials/MaterialInstanceConstant.h"
#include "MaterialCachedData.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/IMaterialEditorOnlyDataHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceSupport.h"
#include "Materials/MaterialInterfaceExtension.h"
#include "UObject/AssetRegistryTagsContext.h"

#if WITH_EDITOR
#include "Materials/MaterialInterfaceEditorEvents.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceConstant)

UMaterialInstanceConstant::UMaterialInstanceConstant(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void UMaterialInstanceConstant::FinishDestroy()
{
	Super::FinishDestroy();
}

void UMaterialInstanceConstant::PostInitProperties()
{
	Super::PostInitProperties();
	InitializeRenderProxy();
}

void UMaterialInstanceConstant::PostLoad()
{
	LLM_SCOPE(ELLMTag::Materials);
	Super::PostLoad();
}

FLinearColor UMaterialInstanceConstant::K2_GetVectorParameterValue(FName ParameterName)
{
	FLinearColor Result(0,0,0);
	Super::GetVectorParameterValue(ParameterName, Result);
	return Result;
}

float UMaterialInstanceConstant::K2_GetScalarParameterValue(FName ParameterName)
{
	float Result = 0.f;
	Super::GetScalarParameterValue(ParameterName, Result);
	return Result;
}

UTexture* UMaterialInstanceConstant::K2_GetTextureParameterValue(FName ParameterName)
{
	UTexture* Result = NULL;
	Super::GetTextureParameterValue(ParameterName, Result);
	return Result;
}

#if WITH_EDITOR
void UMaterialInstanceConstant::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	UE::Materials::GetMaterialBuildHost().RegenerateMICParameterStateId(*this);
}

void UMaterialInstanceConstant::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

	Context.AddTag(FAssetRegistryTag("HasStaticPermutationResource", bHasStaticPermutationResource ? TEXT("True") : TEXT("False"), FAssetRegistryTag::TT_Alphabetical));
}

void UMaterialInstanceConstant::GetAssetRegistryTagMetadata(TMap<FName, FAssetRegistryTagMetadata>& OutMetadata) const
{
	Super::GetAssetRegistryTagMetadata(OutMetadata);

	OutMetadata.Add("HasStaticPermutationResource").SetDisplayName(NSLOCTEXT("MaterialInstanceConstant", "HasStaticPermutationResourceTagDisplayName", "Has Static Permutation Resource"));
}

#if WITH_EDITOR
void FMaterialInstanceCachedData::InitializeForConstant(const FMaterialLayersFunctions* Layers, const FMaterialLayersFunctions* ParentLayers)
{
	const int32 NumLayers = Layers ? Layers->Layers.Num() : 0;
	ParentLayerIndexRemap.Empty(NumLayers);
	for (int32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		int32 ParentLayerIndex = INDEX_NONE;
		if (ParentLayers && Layers->EditorOnly.LayerLinkStates[LayerIndex] == EMaterialLayerLinkState::LinkedToParent)
		{
			const FGuid& LayerGuid = Layers->EditorOnly.LayerGuids[LayerIndex];
			ParentLayerIndex = ParentLayers->EditorOnly.LayerGuids.Find(LayerGuid);
		}
		ParentLayerIndexRemap.Add(ParentLayerIndex);
	}
}
#endif // WITH_EDITOR

void UMaterialInstanceConstant::UpdateCachedData()
{
	// Always use base material textures in Editor, unless we have Layers
	ReferencedDefaultTextures.Empty();

	// Don't need to rebuild cached data if it was serialized
	if (!bLoadedCachedData)
	{
		if (!CachedData)
		{
			CachedData.Reset(new FMaterialInstanceCachedData());
		}

		FMaterialLayersFunctions Layers;
		const bool bHasLayers = GetMaterialLayers(Layers);

		FMaterialLayersFunctions ParentLayers;
		const bool bParentHasLayers = Parent && Parent->GetMaterialLayers(ParentLayers);
		CachedData->InitializeForConstant(bHasLayers ? &Layers : nullptr, bParentHasLayers ? &ParentLayers : nullptr);
		if (FMaterialInstanceRenderProxy* LocalRenderProxy = GetInstanceRenderProxy())
		{
			LocalRenderProxy->GameThread_UpdateCachedData(*CachedData);
		}
	}

	if (!bLoadedCachedExpressionData)
	{
		const bool bUsingNewHLSLGenerator = IsUsingNewHLSLGenerator();
		TUniquePtr<FMaterialCachedExpressionData> LocalCachedExpressionData;

		// If we have overridden material layers, need to create a local cached expression data
		// Otherwise we can leave it as null, and use cached data from our parent
		const FStaticParameterSet& LocalStaticParameters = GetStaticParameters();
		if (LocalStaticParameters.bHasMaterialLayers)
		{
			UMaterial* BaseMaterial = GetMaterial();

			FMaterialLayersFunctions MaterialLayers;
			LocalStaticParameters.GetMaterialLayers(MaterialLayers);

			LocalCachedExpressionData.Reset(new FMaterialCachedExpressionData());
			BaseMaterial->GetPartial<FMaterialInterfaceEditorEvents>().AnalyzeCachedExpressionData(*LocalCachedExpressionData, &MaterialLayers);

			ReferencedDefaultTextures = LocalCachedExpressionData->EditorOnlyData->EditorReferencedDefaultTextures;
		}

		CachedExpressionData = MoveTemp(LocalCachedExpressionData);
		if (CachedExpressionData)
		{
			UE::Materials::GetMaterialEditorOnlyDataHost().SetCachedExpressionData(*this, CachedExpressionData->EditorOnlyData);
		}

#if WITH_EDITOR
		GetPartial<FMaterialInterfaceExtension>().OnEditorReferencedTexturesChanged();
#endif
	}

	CacheTexturesSamplingInfo();
}

void UMaterialInstanceConstant::SetNaniteOverrideMaterial(bool bInEnableOverride, UMaterialInterface* InOverrideMaterial)
{
	NaniteOverrideMaterial.bEnableOverride = bInEnableOverride;
	NaniteOverrideMaterial.OverrideMaterialEditor = InOverrideMaterial;
}

// Walk up the parent chain as long as they are all UMaterialInstanceConstant.  Gather the CRC32 of all parent ParameterStateId values.
static uint32 GetMICParameterStateIdCRCRecursive(const UMaterialInstanceConstant* MIC)
{
	uint32 CRC = 0;
	if (MIC && !MIC->GetReentrantFlag())
	{
		FMICReentranceGuard Guard(MIC);
		UMaterialInstanceConstant* Next = Cast<UMaterialInstanceConstant>(MIC->Parent);
		CRC = GetMICParameterStateIdCRCRecursive(Next);

		CRC = MIC->GetPartial<FMaterialInterfaceExtension>().AppendParameterStateIdCRC(CRC);
	}

	return CRC;
}

uint32 UMaterialInstanceConstant::ComputeAllStateCRC() const
{
	uint32 CRC = Super::ComputeAllStateCRC();

	const UMaterial* BaseMaterial = GetMaterial();
	if (BaseMaterial)
	{
		CRC = FCrc::TypeCrc32(BaseMaterial->StateId, CRC);
	}

	CRC = FCrc::TypeCrc32(GetMICParameterStateIdCRCRecursive(this), CRC);

	return CRC;
}

#endif // #if WITH_EDITOR
