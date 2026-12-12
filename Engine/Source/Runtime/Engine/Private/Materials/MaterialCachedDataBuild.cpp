// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialCachedDataBuild.cpp: External code hashing for FMaterialCachedExpressionData,
	and Engine's side of the analysis that MaterialBuild runs on a material's graph.
=============================================================================*/

#include "MaterialCachedData.h"

#include "Hash/xxhash.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"

#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialCachedDataAnalysis.h"
#include "Materials/MaterialExternalCodeRegistry.h"
#endif

namespace UE::Materials::Private
{

uint64 ComputeExternalCodeReferencesHash(const FMaterialCachedExpressionData& CachedData)
{
#if WITH_EDITORONLY_DATA
	// Cooked editors without the optional editor-only data can't compile the material, so hash no classes there
	const FMaterialCachedExpressionEditorOnlyData& EditorOnlyData = CachedData.EditorOnlyData ? *CachedData.EditorOnlyData : FMaterialCachedExpressionEditorOnlyData::EmptyData;
	FXxHash64Builder Hasher;
	for (const TObjectPtr<UClass>& ExternalCodeExpressionClass : EditorOnlyData.ReferencedExternalCodeExpressionClasses)
	{
		// Builds with editor-only data but no editor load the classes as null: they're declared inside WITH_EDITOR
		if (!ExternalCodeExpressionClass)
		{
			continue;
		}
#if WITH_EDITOR
		if (const UObject* DefaultExternalCodeExpression = ExternalCodeExpressionClass->GetDefaultObject())
		{
			const UMaterialExpressionExternalCodeBase* ExternalCodeExpressionBase = CastChecked<UMaterialExpressionExternalCodeBase>(DefaultExternalCodeExpression);
			for (const FName& ExternalCodeIdentifier : ExternalCodeExpressionBase->ExternalCodeIdentifiers)
			{
				if (const FMaterialExternalCodeDeclaration* ExternalCodeDeclaration = MaterialExternalCodeRegistry::Get().FindExternalCode(ExternalCodeIdentifier))
				{
					ExternalCodeDeclaration->UpdateHash(Hasher);
				}
			}
		}
#endif // WITH_EDITOR
	}
	return Hasher.Finalize().Hash;
#else
	// Only editor shader map ids use the hash, and only editor-only data names the classes, so there is nothing to hash.
	(void)CachedData;
	return 0;
#endif // WITH_EDITORONLY_DATA
}

#if WITH_EDITOR

void AnalyzeMaterialCachedExpressionDataImpl(FMaterialCachedExpressionData& CachedData, UMaterial& Material, const FMaterialLayersFunctions* LayersOverrides)
{
	FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();
	if (!Material.bUseMaterialAttributes)
	{
		for (int32 PropertyIndex = 0; PropertyIndex < MP_MAX; ++PropertyIndex)
		{
			const EMaterialProperty Property = (EMaterialProperty)PropertyIndex;
			const FExpressionInput* Input = BuildData.GetExpressionInputForProperty(Property);
			if (Input && Input->IsConnected())
			{
				CachedData.SetPropertyConnected(Property);
			}
		}
	}

	UE::MaterialBuild::AnalyzeMaterialCachedExpressionData(CachedData, BuildData.GetExpressions(), LayersOverrides);
}

void ValidateMaterialCachedExpressionDataImpl(FMaterialCachedExpressionData& CachedData, const UMaterialInterface& Material)
{
	UE::MaterialBuild::ValidateMaterialCachedExpressionData(CachedData, Material);
}

#endif // WITH_EDITOR

} // namespace UE::Materials::Private
