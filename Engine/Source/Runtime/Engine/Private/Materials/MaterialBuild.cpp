// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialBuild.cpp: Editor, graph, and cook implementation for UMaterial.
=============================================================================*/

#include "Materials/MaterialBuildData.h"

#include "Algo/Count.h"
#include "Algo/Sort.h"
#include "Algo/Transform.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/Texture.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "MaterialAsyncCacheTracker.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/IMaterialHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildEngineFixups.h"
#include "Materials/MaterialEngineData.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionQualitySwitch.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureOutput.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialExpressionShaderStageSwitch.h"
#include "Materials/MaterialExpressionShadingPathSwitch.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionSubstrate.h"
#include "Materials/MaterialExpressionTextureBase.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterfaceEngineData.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialSharedBuild.h"
#include "Materials/MaterialSharedPrivate.h"
#include "Materials/MaterialUniformExpressions.h"
#include "MaterialShaderType.h"
#include "MaterialShared.h"
#include "Misc/FeedbackContext.h"
#include "Misc/ScopedSlowTask.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompilerCore.h"
#include "String/ParseTokens.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "UObject/FortniteReleaseBranchCustomObjectVersion.h"
#include "UObject/LinkerLoad.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "UObject/UE5ReleaseStreamObjectVersion.h"
#include "UObject/UObjectAnnotation.h"
#include "UObject/UObjectIterator.h"

#if WITH_EDITORONLY_DATA
#include "Materials/MaterialFunctionInterface.h"
#endif

#if WITH_EDITOR
#include "EdGraph/EdGraphNode.h"
#include "Logging/MessageLog.h"
#include "MaterialCompiler.h"
#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialExpressionFeatureLevelSwitch.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialStaticSwitchBranchOverrideRegistry.h"
#include "Materials/MaterialUpdateScope.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "Misc/UObjectToken.h"
#include "ScopedTransaction.h"
#include "UObject/SavePackage.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialBuildData)

#define LOCTEXT_NAMESPACE "Material"

#if WITH_EDITOR
static bool GTextureStateInShaderMapHash = true;
static FAutoConsoleVariableRef CVarTextureStateInShaderMapHash(
	TEXT("r.Material.TextureStateInShaderMapHash"),
	GTextureStateInShaderMapHash,
	TEXT("When enabled, compile-relevant texture state contributes to material shadermap DDC keys.\n")
	TEXT("Modifying this invalidates all material shadermaps."),
	ECVF_ReadOnly);

static FUObjectAnnotationSparseBool GMaterialsThatNeedSamplerFixup;
static FUObjectAnnotationSparseBool GMaterialsThatNeedExpressionsFlipped;
static FUObjectAnnotationSparseBool GMaterialsThatNeedCoordinateCheck;
static FUObjectAnnotationSparseBool GMaterialsThatNeedCommentFix;
static FUObjectAnnotationSparseBool GMaterialsThatNeedDecalFix;
static FUObjectAnnotationSparseBool GMaterialsThatNeedFeatureLevelSM6Fix;
#endif // WITH_EDITOR

namespace MaterialBuildImpl
{
	// Filtered list of properties that we follow on mobile platforms.
	struct FMobileProperty
	{
		EMaterialProperty Property;
		EShaderFrequency Frequency;
	};
	static constexpr FMobileProperty GMobileRelevantMaterialProperties[] =
	{
		{ MP_WorldPositionOffset, SF_Vertex },
		{ MP_EmissiveColor, SF_Pixel },
		{ MP_BaseColor, SF_Pixel },
		{ MP_Normal, SF_Pixel },
		{ MP_OpacityMask, SF_Pixel },
	};
}

#if WITH_EDITORONLY_DATA
TConstArrayView<TObjectPtr<UMaterialExpression>> FMaterialBuildData::GetExpressions() const
{
	return GetOwner().GetEditorOnlyData()->ExpressionCollection.Expressions;
}

TArray<TObjectPtr<UMaterialExpression>> FMaterialBuildData::GetAllExpressions() const
{
	const UMaterial& Owner = GetOwner();
	TArray<TObjectPtr<UMaterialExpression>> Expressions;
	Expressions.Append(Owner.GetEditorOnlyData()->ExpressionCollection.Expressions);

	for (const FMaterialFunctionInfo& FunctionInfo : Owner.GetCachedExpressionData().FunctionInfos)
	{
		if (!FunctionInfo.Function)
		{
			continue;
		}

		Expressions.Append(FunctionInfo.Function->GetExpressions());
	}

	return Expressions;
}

FMaterialBuildData& FMaterialBuildEngineData::GetBuildData()
{
	return GetOwner().GetPartial<FMaterialBuildData>();
}

const FMaterialBuildData& FMaterialBuildEngineData::GetBuildData() const
{
	return GetOwner().GetPartial<FMaterialBuildData>();
}
#endif

#if WITH_EDITOR
TConstArrayView<TObjectPtr<UMaterialExpressionComment>> FMaterialBuildData::GetEditorComments() const
{
	return GetOwner().GetEditorOnlyData()->ExpressionCollection.EditorComments;
}

const FMaterialExpressionCollection& FMaterialBuildData::GetExpressionCollection() const
{
	return GetOwner().GetEditorOnlyData()->ExpressionCollection;
}

FMaterialExpressionCollection& FMaterialBuildData::GetExpressionCollection()
{
	return GetOwner().GetEditorOnlyData()->ExpressionCollection;
}

void FMaterialBuildData::AssignExpressionCollection(const FMaterialExpressionCollection& InCollection)
{
	GetOwner().GetEditorOnlyData()->ExpressionCollection = InCollection;
}

bool FMaterialBuildEngineData::SetParameterValueEditorOnly(const FName& ParameterName, const FMaterialParameterMetadata& Meta)
{
	bool bResult = false;
	for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
	{
		if (Expression && Expression->SetParameterValue(ParameterName, Meta, EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty))
		{
			bResult = true;
		}
		else if (UMaterialExpressionMaterialFunctionCall* FunctionCall = Cast<UMaterialExpressionMaterialFunctionCall>(Expression))
		{
			if (FunctionCall->MaterialFunction)
			{
				TArray<UMaterialFunctionInterface*> Functions;
				Functions.Add(FunctionCall->MaterialFunction);
				FunctionCall->MaterialFunction->GetDependentFunctions(Functions);

				for (UMaterialFunctionInterface* Function : Functions)
				{
					for (const TObjectPtr<UMaterialExpression>& FunctionExpression : Function->GetExpressions())
					{
						if (FunctionExpression && FunctionExpression->SetParameterValue(ParameterName, Meta, EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty))
						{
							bResult = true;
						}
					}
				}
			}
		}
	}

	return bResult;
}

bool FMaterialBuildEngineData::SetVectorParameterValueEditorOnly(FName ParameterName, FLinearColor InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetScalarParameterValueEditorOnly(FName ParameterName, float InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetTextureParameterValueEditorOnly(FName ParameterName, UTexture* InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetTextureCollectionParameterValueEditorOnly(FName ParameterName, UTextureCollection* InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetRuntimeVirtualTextureParameterValueEditorOnly(FName ParameterName, URuntimeVirtualTexture* InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetSparseVolumeTextureParameterValueEditorOnly(FName ParameterName, USparseVolumeTexture* InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetToonProfileParameterValueEditorOnly(FName ParameterName, UToonProfile* InValue)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetFontParameterValueEditorOnly(FName ParameterName, UFont* InFontValue, int32 InFontPage)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = FMaterialParameterValue(InFontValue, InFontPage);
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

bool FMaterialBuildEngineData::SetStaticSwitchParameterValueEditorOnly(FName ParameterName, bool InValue, FGuid InExpressionGuid)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = InValue;
	Meta.ExpressionGuid = InExpressionGuid;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}

static bool ContainsForceDynamicOverride(TConstArrayView<FMaterialStaticSwitchBranchOverride> Overrides, FName ParameterName, FName ShaderPlatformName)
{
	return Overrides.ContainsByPredicate(
		[ParameterName, ShaderPlatformName](const FMaterialStaticSwitchBranchOverride& Entry)
		{
			return Entry.Override == EMaterialStaticSwitchBranchOverride::ForceDynamic && Entry.AppliesTo(ParameterName, ShaderPlatformName);
		});
}

EMaterialStaticSwitchBranchOverride FMaterialBuildEngineData::GetStaticSwitchBranchOverride(const UMaterialExpressionStaticBoolParameter* Expression, FName ShaderPlatform) const
{
	return Expression
		? UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(GetOwner(), Expression->GetParameterName(), ShaderPlatform)
		: EMaterialStaticSwitchBranchOverride::Inherit;
}

bool FMaterialBuildData::IsStaticSwitchForcedDynamic(FName ParameterName, EShaderPlatform ShaderPlatform) const
{
	const FName ShaderPlatformName = FDataDrivenShaderPlatformInfo::GetName(ShaderPlatform);
	bool bForcedDynamic = false;
	UMaterialStaticSwitchBranchOverrideRegistry::ReadOverrides(GetOwner(),
		[ParameterName, ShaderPlatformName, &bForcedDynamic](TConstArrayView<FMaterialStaticSwitchBranchOverride> Overrides)
		{
			bForcedDynamic = ContainsForceDynamicOverride(Overrides, ParameterName, ShaderPlatformName);
		});
	return bForcedDynamic;
}

void FMaterialBuildData::RemoveForcedDynamicStaticSwitches(FStaticParameterSet& InOutParameters, EShaderPlatform ShaderPlatform) const
{
	const FName ShaderPlatformName = FDataDrivenShaderPlatformInfo::GetName(ShaderPlatform);
	UMaterialStaticSwitchBranchOverrideRegistry::ReadOverrides(GetOwner(),
		[&InOutParameters, ShaderPlatformName](TConstArrayView<FMaterialStaticSwitchBranchOverride> Overrides)
		{
			if (Overrides.IsEmpty())
			{
				return;
			}
			InOutParameters.StaticSwitchParameters.RemoveAll(
				[Overrides, ShaderPlatformName](const FStaticSwitchParameter& Parameter)
				{
					return ContainsForceDynamicOverride(Overrides, Parameter.ParameterInfo.Name, ShaderPlatformName);
				});
		});
}

void UE::MaterialBuild::RestoreForcedDynamicStaticSwitches(FMaterialShaderMapId& InOutId, const FStaticParameterSet& UnfilteredParameters)
{
	// The id's switches are the unfiltered switches minus the forced-dynamic ones, so equal counts mean none was removed.
	if (InOutId.GetStaticSwitchParameters().Num() != UnfilteredParameters.StaticSwitchParameters.Num())
	{
		InOutId.UpdateFromParameterSet(UnfilteredParameters);
	}
}

bool FMaterialBuildEngineData::SetStaticSwitchBranchOverride(UMaterialExpressionStaticBoolParameter* Expression, FName ShaderPlatform, EMaterialStaticSwitchBranchOverride Override)
{
	if (!Expression)
	{
		return false;
	}

	UMaterialStaticSwitchBranchOverrideRegistry* Registry = Override == EMaterialStaticSwitchBranchOverride::Inherit
		? UMaterialStaticSwitchBranchOverrideRegistry::Get()
		: UMaterialStaticSwitchBranchOverrideRegistry::GetOrCreate();
	return Registry && Registry->SetOverride(GetOwner(), Expression->GetParameterName(), ShaderPlatform, Override);
}

bool FMaterialBuildEngineData::SetStaticComponentMaskParameterValueEditorOnly(FName ParameterName, bool R, bool G, bool B, bool A, FGuid InExpressionGuid)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = FMaterialParameterValue(R, G, B, A);
	Meta.ExpressionGuid = InExpressionGuid;
	return SetParameterValueEditorOnly(ParameterName, Meta);
}
#endif

#if WITH_EDITOR
void BuildExpressionParametersGuidsMapRecursive(TConstArrayView<TObjectPtr<UMaterialExpression>> InMaterialExpression, TMap<FGuid, TObjectPtr<UMaterialExpression>>& OutExpressionMap)
{
	const int32 NumExpressions = InMaterialExpression.Num();
	for (int32 ExpressionIndex = 0; ExpressionIndex < NumExpressions; ++ExpressionIndex)
	{
		UMaterialExpression* ExpressionPtr = InMaterialExpression[ExpressionIndex];

		// The parameters an expression holds inside, e.g. those of a UMSL expression, map to the expression.
		TArray<TPair<FName, FMaterialParameterMetadata>> InnerParameters;
		if (ExpressionPtr)
		{
			ExpressionPtr->GetInnerParameters(InnerParameters);
		}
		for (const TPair<FName, FMaterialParameterMetadata>& InnerParameter : InnerParameters)
		{
			if (!OutExpressionMap.Contains(InnerParameter.Value.ExpressionGuid))
			{
				OutExpressionMap.Add(InnerParameter.Value.ExpressionGuid, TObjectPtr<UMaterialExpression>(ExpressionPtr));
			}
		}

		if (ExpressionPtr && ExpressionPtr->bIsParameterExpression)
		{
			const FGuid ExpressionGuid = ExpressionPtr->GetParameterExpressionId();
			if (!OutExpressionMap.Contains(ExpressionGuid))
			{
				OutExpressionMap.Add(ExpressionGuid, TObjectPtr<UMaterialExpression>(ExpressionPtr));
			}
		}
		else if (UMaterialFunctionInterface* MaterialFunction = UE::MaterialBuild::GetExpressionFunctionPointer(ExpressionPtr))
		{
			BuildExpressionParametersGuidsMapRecursive(MaterialFunction->GetExpressions(), OutExpressionMap);
		}
		else if (TOptional<UE::MaterialBuild::FLayersInterfaces> LayersInterfaces = UE::MaterialBuild::GetExpressionLayers(ExpressionPtr))
		{
			for (const UMaterialFunctionInterface* Layer : LayersInterfaces->Layers)
			{
				if (Layer)
				{
					BuildExpressionParametersGuidsMapRecursive(Layer->GetExpressions(), OutExpressionMap);
				}
			}

			for (const UMaterialFunctionInterface* Blend : LayersInterfaces->Blends)
			{
				if (Blend)
				{
					BuildExpressionParametersGuidsMapRecursive(Blend->GetExpressions(), OutExpressionMap);
				}
			}
		}
	}
}

void FMaterialBuildEngineData::BuildExpressionParametersGuidsMap(TMap<FGuid, TObjectPtr<UMaterialExpression>>& OutExpressionMap)
{
	BuildExpressionParametersGuidsMapRecursive(GetBuildData().GetExpressions(), OutExpressionMap);
}

UMaterialFunctionInterface* UE::MaterialBuild::GetExpressionFunctionPointer(const UMaterialExpression* Expression)
{
	const UMaterialExpressionMaterialFunctionCall* ExpressionFunctionCall = Cast<UMaterialExpressionMaterialFunctionCall>(Expression);
	if (ExpressionFunctionCall && ExpressionFunctionCall->MaterialFunction)
	{
		return ExpressionFunctionCall->MaterialFunction;
	}
	return nullptr;
}

TOptional<UE::MaterialBuild::FLayersInterfaces> UE::MaterialBuild::GetExpressionLayers(const UMaterialExpression* Expression)
{
	const UMaterialExpressionMaterialAttributeLayers* LayersExpression = Cast<UMaterialExpressionMaterialAttributeLayers>(Expression);
	if (LayersExpression)
	{
		FLayersInterfaces Interfaces;
		Interfaces.Layers = LayersExpression->GetLayers();
		Interfaces.Blends = LayersExpression->GetBlends();
		return Interfaces;
	}
	return {};
}

static bool ForEachExpressionInFunction(UMaterialFunctionInterface* MaterialFunction, TFunctionRef<bool(UMaterialExpression*)> Predicate)
{
	if (UMaterialFunctionInterface* ParameterFunction = MaterialFunction ? MaterialFunction->GetBaseFunctionInterface() : nullptr)
	{
		TArray<UMaterialFunctionInterface*> Functions;
		ParameterFunction->GetDependentFunctions(Functions);
		Functions.AddUnique(ParameterFunction);

		for (UMaterialFunctionInterface* Function : Functions)
		{
			for (UMaterialExpression* FunctionExpression : Function->GetExpressions())
			{
				if (!Predicate(FunctionExpression))
				{
					return false;
				}
			}
		}
	}
	return true;
}

bool FMaterialBuildEngineData::ForEachExpressionInMaterialAndFunctions(TFunctionRef<bool(UMaterialExpression*)> Predicate) const
{
	for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
	{
		if (!Predicate(Expression))
		{
			return false;
		}

		if (UMaterialFunctionInterface* MaterialFunction = UE::MaterialBuild::GetExpressionFunctionPointer(Expression))
		{
			if (!ForEachExpressionInFunction(MaterialFunction, Predicate))
			{
				return false;
			}
		}
		else if (TOptional<UE::MaterialBuild::FLayersInterfaces> LayersInterfaces = UE::MaterialBuild::GetExpressionLayers(Expression))
		{
			for (UMaterialFunctionInterface* Layer : LayersInterfaces->Layers)
			{
				if (Layer && !ForEachExpressionInFunction(Layer, Predicate))
				{
					return false;
				}
			}

			for (UMaterialFunctionInterface* Blend : LayersInterfaces->Blends)
			{
				if (Blend && !ForEachExpressionInFunction(Blend, Predicate))
				{
					return false;
				}
			}
		}
	}
	return true;
}

static UMaterialExpression* FindExpressionByGUIDRecursiveInternal(const FGuid& InGUID, TConstArrayView<TObjectPtr<UMaterialExpression>> InMaterialExpression, const UClass* ExpectedClass)
{
	auto MatchesExpectedClass = [ExpectedClass](UMaterialExpression* Expression) -> UMaterialExpression*
	{
		return (!ExpectedClass || Expression->IsA(ExpectedClass)) ? Expression : nullptr;
	};

	for (int32 ExpressionIndex = 0; ExpressionIndex < InMaterialExpression.Num(); ExpressionIndex++)
	{
		UMaterialExpression* ExpressionPtr = InMaterialExpression[ExpressionIndex];

		if (ExpressionPtr && ExpressionPtr->GetParameterExpressionId() == InGUID)
		{
			check(ExpressionPtr->bIsParameterExpression);
			return MatchesExpectedClass(ExpressionPtr);
		}
		else if (ExpressionPtr && ExpressionPtr->GetInnerParameter(InGUID, nullptr, nullptr))
		{
			return MatchesExpectedClass(ExpressionPtr);
		}
		else if (UMaterialFunctionInterface* MaterialFunction = UE::MaterialBuild::GetExpressionFunctionPointer(ExpressionPtr))
		{
			if (UMaterialExpression* Expression = FindExpressionByGUIDRecursiveInternal(InGUID, MaterialFunction->GetExpressions(), ExpectedClass))
			{
				return Expression;
			}
		}
		else if (TOptional<UE::MaterialBuild::FLayersInterfaces> LayersInterfaces = UE::MaterialBuild::GetExpressionLayers(ExpressionPtr))
		{
			for (const auto* Layer : LayersInterfaces->Layers)
			{
				if (Layer)
				{
					if (UMaterialExpression* Expression = FindExpressionByGUIDRecursiveInternal(InGUID, Layer->GetExpressions(), ExpectedClass))
					{
						return Expression;
					}
				}
			}

			for (const auto* Blend : LayersInterfaces->Blends)
			{
				if (Blend)
				{
					if (UMaterialExpression* Expression = FindExpressionByGUIDRecursiveInternal(InGUID, Blend->GetExpressions(), ExpectedClass))
					{
						return Expression;
					}
				}
			}
		}
	}

	return nullptr;
}

UMaterialExpression* FMaterialBuildEngineData::FindExpressionByGUIDInternal(const FGuid& InGUID, const UClass* ExpectedClass)
{
	return FindExpressionByGUIDRecursiveInternal(InGUID, GetBuildData().GetExpressions(), ExpectedClass);
}

static void UpdateTransientExpressionData(UMaterial& Material)
{
	for (UMaterialExpression* Expression : Material.GetPartial<FMaterialBuildData>().GetExpressions())
	{
		if (UMaterialExpressionMaterialFunctionCall* FunctionCall = Cast<UMaterialExpressionMaterialFunctionCall>(Expression))
		{
			// Update the function call node, so it can relink inputs and outputs as needed
			// Update even if MaterialFunctionNode->MaterialFunction is NULL, because we need to remove the invalid inputs in that case
			FunctionCall->UpdateFromFunctionResource();
		}
	}
}

/**
 * Call on the game thread before replacing cached expression data a material already has. Render commands already enqueued, such as the
 * UpdateStaticMeshesForMaterials command of an FMaterialUpdateContext, evaluate uniform expressions and read the default textures of that
 * data through GetDefaultTextureAtIdx, so they must finish before the game thread frees it.
 */
static void WaitForRenderingThreadBeforeReplacingCachedExpressionData()
{
	if (GIsThreadedRendering && IsInGameThread())
	{
		// Uniform expressions can be updated async using FUniformExpressionCacheAsyncUpdater. The task that can outlive
		// the render command which launched it while an FUniformExpressionCacheAsyncUpdateScope is open, so wait for that as well.
		ENQUEUE_RENDER_COMMAND(WaitForUniformExpressionCacheAsyncUpdates)(
			[](FRHICommandListImmediate&)
			{
				FUniformExpressionCacheAsyncUpdateScope::WaitForTask();
			});
		FlushRenderingCommands();
	}
}

#endif // WITH_EDITOR

#if WITH_EDITOR
void FMaterialBuildData::GetShaderTags(TArray<FName>& OutShaderTags) const
{
	const UMaterial& Owner = GetOwner();
	if (!Owner.CachedExpressionData || !Owner.CachedExpressionData->EditorOnlyData)
	{
		return;
	}

	OutShaderTags.Append(Owner.CachedExpressionData->EditorOnlyData->ShaderTags);
}

EMaterialTranslateValidationFlags FMaterialBuildData::GetMaterialTranslateValidationFlags() const
{
	const UMaterial& Owner = GetOwner();
	EMaterialTranslateValidationFlags Flags = EMaterialTranslateValidationFlags::None;
	if (!Owner.bRelaxRuntimeVirtualTextureRestrictions && !Owner.bRelaxRuntimeVirtualTextureRestrictionsForOldContent)
	{
		Flags |= EMaterialTranslateValidationFlags::Strict_RuntimeVirtualTexture;
	}
	return Flags;
}
#endif

#if WITH_EDITOR
bool FMaterialBuildData::NeedsRecompileForTextureEdit(UTexture const* InTexture) const
{
	const UMaterial& Owner = GetOwner();
	// A real hash that happens to equal MAX_uint64 is treated as unset, which only costs a redundant recompile
	const bool bCompareHash = GTextureStateInShaderMapHash && Owner.CachedForceRecompileTextureIdsHash != MAX_uint64;

	// Single walk that both finds InTexture and accumulates the same hash as GetForceRecompileTextureIdsHash
	bool bReferencesTexture = false;
	uint64 ForceRecompileTexturesHash = 0;
	TArray<UTexture*> ExpressionForceRecompileTextures;
	const TArray<TObjectPtr<UMaterialExpression>> Expressions = GetAllExpressions();
	for (const UMaterialExpression* MaterialExpression : Expressions)
	{
		if (!MaterialExpression)
		{
			continue;
		}

		if (!bReferencesTexture)
		{
			ExpressionForceRecompileTextures.Reset();
			MaterialExpression->GetTexturesForceMaterialRecompile(ExpressionForceRecompileTextures);
			bReferencesTexture = ExpressionForceRecompileTextures.Contains(InTexture);
			if (bReferencesTexture && !bCompareHash)
			{
				return true;
			}
		}

		if (bCompareHash)
		{
			ForceRecompileTexturesHash += MaterialExpression->GetTexturesForceMaterialRecompileHash();
		}
	}

	return bReferencesTexture && ForceRecompileTexturesHash != Owner.CachedForceRecompileTextureIdsHash;
}

void FMaterialBuildData::UpdateMaterialShaderCacheAndTextureReferences()
{
	UMaterial& Owner = GetOwner();
	//Cancel any current compilation jobs that are in flight for this material.
	Owner.CancelOutstandingCompilation();

	//Force a recompute of the DDC key
	Owner.CacheResourceShadersForRendering(true);
	
	// Ensure that the ReferencedTextureGuids array is up to date.
	if (GIsEditor)
	{
		Owner.UpdateLightmassTextureTracking();
	}

	// Ensure that any components with static elements using this material have their render state recreated
	// so changes are propagated to them. The preview material is only applied to the preview mesh component,
	// and that reregister is handled by the material editor.
	if (!Owner.bIsPreviewMaterial && !Owner.bIsFunctionPreviewMaterial && !Owner.bIsMaterialEditorStatsMaterial)
	{
		UE::Materials::GetMaterialHost().RecreateAllRenderStates();
	}
	// needed for UMaterial as it doesn't have the InitResources() override where this is called
	Owner.PropagateDataToMaterialProxy();
}

#endif //WITH_EDITOR

#if WITH_EDITORONLY_DATA
const FParameterGroupData* FMaterialBuildData::GetSortingGroup(const FString& InGroupName)
{
#if WITH_EDITOR
	UMaterialEditorOnlyData* LocalData = GetOwner().GetEditorOnlyData();
	if (LocalData)
	{
		return LocalData->ParameterGroupData.FindByKey(InGroupName);
	}
#endif
	return nullptr;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR

bool FMaterialBuildEngineData::UserRequestsConvertMaterialToSubstrateMaterial()
{
	UMaterial& Owner = GetOwner();
	bool bUpdated = false;
	UMaterialEditorOnlyData* EditorOnly = Owner.GetEditorOnlyData();
	if (Substrate::IsSubstrateEnabled() && EditorOnly && !EditorOnly->FrontMaterial.IsConnected())
	{
		const FScopedTransaction Transaction(LOCTEXT("SubstrateConversion", "Substrate Conversion"));

		GetTransientPackage()->Modify();
		EditorOnly->Modify();
		UE::MaterialBuild::GetEngineHost().ModifyMaterialGraph(Owner);
		Owner.Modify(true);

		bUpdated = UE::Materials::Private::FMaterialBuildEngineFixups::ConvertToSubstrate(Owner, true /*bAllowEmptyMaterialUpdate*/, true /*bRequestedByUser*/);
		if (bUpdated)
		{
			UE::MaterialBuild::GetEngineHost().RebuildMaterialGraph(Owner);

			GetTransientPackage()->MarkPackageDirty();
			EditorOnly->MarkPackageDirty();
			UE::MaterialBuild::GetEngineHost().MarkMaterialGraphPackageDirty(Owner);
			Owner.MarkPackageDirty();

			Owner.UpdateCachedExpressionData();

			Owner.PropagateDataToMaterialProxy();

			Owner.PostEditChange();

			Owner.ForceRecompileForRendering();
		}
	}
	return bUpdated;
}

template<typename InputType>
static void MoveExpressionInput(InputType& Src, InputType& OutDst)
{
	if (Src.IsConnected() || Src.IsConstant())
	{
		OutDst = MoveTemp(Src);
	}
}

// Expressions whose class can't be found load as null and get silently removed, so report them.
void UE::MaterialInterface::Private::LogDroppedMaterialExpressions(const UObject* Owner, int32 NumDropped)
{
	// The linker only warns about missing classes for public exports, so recover the class names from its export map.
	TArray<FString> ClassNames;
	if (const FLinkerLoad* Linker = Owner->GetLinker())
	{
		for (const FObjectExport& Export : Linker->ExportMap)
		{
			// bExportLoadFailed also covers other failures (outer, template, ...), so require an unresolved class import.
			const bool bClassMissing = Export.ClassIndex.IsImport() && !Linker->Imp(Export.ClassIndex).XObject;
			if (Export.bExportLoadFailed && bClassMissing && Export.OuterIndex.IsExport() && Linker->Exp(Export.OuterIndex).Object == Owner)
			{
				ClassNames.AddUnique(Linker->GetClassName(Export.ThisIndex).ToString());
			}
		}
	}

	UE_LOGF(LogMaterial, Warning, "%ls dropped %d expression(s) on load because their class could not be found%ls. "
		"Any connections through them are lost and the material may fail to compile. Recreate the missing nodes and resave the asset.",
		*Owner->GetFullName(), NumDropped,
		ClassNames.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (%s)"), *FString::Join(ClassNames, TEXT(", "))));
}
#endif // WITH_EDITOR

#if WITH_EDITOR

// The type of the parameter named Name of Expression: its own, or one it holds inside (see UMaterialExpression::GetInnerParameters).
static EMaterialParameterType GetExpressionParameterType(const UMaterialExpression& Expression, FName Name)
{
	if (Expression.HasAParameterName())
	{
		return Expression.GetParameterType();
	}
	TArray<TPair<FName, FMaterialParameterMetadata>> InnerParameters;
	Expression.GetInnerParameters(InnerParameters);
	const TPair<FName, FMaterialParameterMetadata>* InnerParameter = InnerParameters.FindByPredicate([Name](const TPair<FName, FMaterialParameterMetadata>& Candidate) { return Candidate.Key == Name; });
	return InnerParameter ? InnerParameter->Value.Value.Type : EMaterialParameterType::None;
}

static bool GetExpressionParameterName(const UMaterialExpression* Expression, FName& OutName)
{
	bool bRet = false;
	if (Expression->HasAParameterName())
	{
		OutName = Expression->GetParameterName();
		bRet = true;
	}
	return bRet;
}

bool FMaterialBuildEngineData::AddExpressionParameter(UMaterialExpression* Expression)
{
	if (!Expression)
	{
		return false;
	}

	if (Expression->HasAParameterName())
	{
		GetBuildData().EditorParameters.FindOrAdd(Expression->GetParameterName()).Add(Expression);
		return true;
	}

	// The expression is listed under each parameter it holds inside, e.g. those of a UMSL expression.
	TArray<TPair<FName, FMaterialParameterMetadata>> InnerParameters;
	Expression->GetInnerParameters(InnerParameters);
	for (const TPair<FName, FMaterialParameterMetadata>& InnerParameter : InnerParameters)
	{
		GetBuildData().EditorParameters.FindOrAdd(InnerParameter.Key).AddUnique(Expression);
	}
	return !InnerParameters.IsEmpty();
}

bool FMaterialBuildEngineData::RemoveExpressionParameter(UMaterialExpression* Expression)
{
	if (Expression && Expression->HasAParameterName())
	{
		const FName ParameterName = Expression->GetParameterName();
		TArray<UMaterialExpression*>* ExpressionList = GetBuildData().EditorParameters.Find(ParameterName);
		if (ExpressionList)
		{
			return ExpressionList->Remove(Expression) > 0;
		}
		return false;
	}

	// Listed under the parameters it held inside, which may have been renamed since.
	bool bRemoved = false;
	for (TPair<FName, TArray<UMaterialExpression*>>& ExpressionList : GetBuildData().EditorParameters)
	{
		bRemoved |= ExpressionList.Value.Remove(Expression) > 0;
	}
	return bRemoved;
}

bool UE::MaterialBuild::IsParameter(const UMaterialExpression* Expression)
{
	return Expression->HasAParameterName();
}

bool UE::MaterialBuild::IsDynamicParameter(const UMaterialExpression* Expression)
{
	if (Expression->IsA(UMaterialExpressionDynamicParameter::StaticClass()))
	{
		return true;
	}

	return false;
}

void FMaterialBuildEngineData::BuildEditorParameterList()
{
	GetBuildData().EditorParameters.Empty();
	for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
	{
		AddExpressionParameter(Expression);
	}
}

bool FMaterialBuildEngineData::HasDuplicateParameters(const UMaterialExpression* Expression)
{
	FName ExpressionName;
	if (GetExpressionParameterName(Expression, ExpressionName))
	{
		const TArray<UMaterialExpression*>* ExpressionList = GetBuildData().EditorParameters.Find(ExpressionName);
		if (ExpressionList)
		{
			const EMaterialParameterType ParameterType = Expression->GetParameterType();
			for (UMaterialExpression* CurNode : *ExpressionList)
			{
				if (CurNode != Expression && GetExpressionParameterType(*CurNode, ExpressionName) == ParameterType)
				{
					return true;
				}
			}
		}
	}

	return false;
}

bool FMaterialBuildEngineData::HasDuplicateDynamicParameters(const UMaterialExpression* InExpression)
{
	const UMaterialExpressionDynamicParameter* DynParam = Cast<UMaterialExpressionDynamicParameter>(InExpression);
	if (DynParam)
	{
		for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
		{
			UMaterialExpressionDynamicParameter* CheckDynParam = Cast<UMaterialExpressionDynamicParameter>(Expression);
			if (CheckDynParam != InExpression)
			{
				return true;
			}
		}
	}
	return false;
}

void FMaterialBuildEngineData::UpdateExpressionDynamicParameters(const UMaterialExpression* InExpression)
{
	const UMaterialExpressionDynamicParameter* DynParam = Cast<UMaterialExpressionDynamicParameter>(InExpression);
	if (DynParam)
	{
		for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
		{
			UMaterialExpressionDynamicParameter* CheckParam = Cast<UMaterialExpressionDynamicParameter>(Expression);
			if (CheckParam && CheckParam->CopyDynamicParameterProperties(DynParam))
			{
				CastChecked<UEdGraphNode>(CheckParam->GetPartial<FMaterialExpressionGraphData>().GraphNode)->ReconstructNode();
			}
		}
	}
}

void FMaterialBuildEngineData::PropagateExpressionParameterChanges(const UMaterialExpression* Parameter)
{
	FMaterialParameterMetadata Meta;
	if (Parameter->GetParameterValue(Meta))
	{
		PropagateExpressionParameterChanges(Parameter->GetParameterName(), Meta);
	}
}

void FMaterialBuildEngineData::PropagateExpressionParameterChanges(const FName& ParameterName, const FMaterialParameterMetadata& Meta)
{
	TArray<UMaterialExpression*>* ExpressionList = GetBuildData().EditorParameters.Find(ParameterName);
	if (ExpressionList && ExpressionList->Num() > 1)
	{
		for (UMaterialExpression* Expression : *ExpressionList)
		{
			const EMaterialExpressionSetParameterValueFlags Flags = EMaterialExpressionSetParameterValueFlags::NoUpdateExpressionGuid | EMaterialExpressionSetParameterValueFlags::AssignGroupAndSortPriority;
			if (Expression->SetParameterValue(ParameterName, Meta, Flags) && Expression->HasAParameterName())
			{
				// The comment of an expression holding several parameters, e.g. a UMSL expression, isn't the description of one.
				Expression->Modify();
				Expression->Desc = Meta.Description;

				// An expression of an asset no editor shows, e.g. one a script edits, has no node.
				if (UEdGraphNode* GraphNode = Expression->GetPartial<FMaterialExpressionGraphData>().GraphNode)
				{
					GraphNode->OnUpdateCommentText(Meta.Description);
				}
			}
		}
	}
}

void FMaterialBuildEngineData::UpdateExpressionParameterName(UMaterialExpression* Expression)
{
	for (TMap<FName, TArray<UMaterialExpression*>>::TIterator Iter(GetBuildData().EditorParameters); Iter; ++Iter)
	{
		if (Iter.Value().Remove(Expression) > 0)
		{
			if (Iter.Value().Num() == 0)
			{
				GetBuildData().EditorParameters.Remove(Iter.Key());
			}

			AddExpressionParameter(Expression);
			break;
		}
	}
}


void FMaterialBuildEngineData::RebuildShadingModelField()
{
	UE::Materials::Private::FMaterialBuildEngineFixups::RebuildShadingModelField(GetOwner());
}
#endif // WITH_EDITOR

#if WITH_EDITOR
void UE::MaterialBuild::CompileMaterialsForRemoteRecompile(
	const TArray<UMaterialInterface*>& MaterialsToCompile,
	EShaderPlatform ShaderPlatform,
	ITargetPlatform* TargetPlatform,
	TMap<FString, TArray<TRefCountPtr<FMaterialShaderMap> > >& OutShaderMaps)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMaterial::CompileMaterialsForRemoteRecompile);

	// Build a map from UMaterial / UMaterialInstance to the resources which are being compiled
	TMap<FString, TArray<TRefCountPtr<FMaterialResource>> > CompilingResources;

	// compile the requested materials
	for (int32 Index = 0; Index < MaterialsToCompile.Num(); Index++)
	{
		// get the material resource from the UMaterialInterface
		UMaterialInterface* Material = MaterialsToCompile[Index];
		UMaterialInstance* MaterialInstance = Cast<UMaterialInstance>(Material);
		UMaterial* BaseMaterial = Cast<UMaterial>(Material);

		TArray<FMaterialResourceForCooking> ResourcesForCooking;
		if (MaterialInstance && MaterialInstance->bHasStaticPermutationResource)
		{
			MaterialInstance->CacheResourceShadersForCooking(ShaderPlatform, ResourcesForCooking,
				EMaterialShaderPrecompileMode::Default, TargetPlatform, true /* Blocking */);
		}
		else if (BaseMaterial)
		{
			BaseMaterial->CacheResourceShadersForCooking(ShaderPlatform, ResourcesForCooking,
				TargetPlatform, true /* Blocking */);
		}

		if (!ResourcesForCooking.IsEmpty())
		{
			TArray<TRefCountPtr<FMaterialResource>>& ResourceArray = CompilingResources.Add(Material->GetPathName(), 
				TArray<TRefCountPtr<FMaterialResource>>());
			ResourceArray.Reserve(ResourcesForCooking.Num());
			for (FMaterialResourceForCooking& ResourceForCooking : ResourcesForCooking)
			{
				ResourceArray.Add(MoveTemp(ResourceForCooking.Resource));
			}
		}
	}

	// Wait until all compilation is finished and all of the gathered FMaterialResources have their GameThreadShaderMap up to date
	UE::Materials::GetMaterialBuildHost().FinishAllShaderCompilation();

	// This is heavy handed, but wait until we've set the render thread shader map before proceeding to delete the FMaterialResource below.
	// This is code that should be run on the cooker so shouldn't be a big deal.
	FlushRenderingCommands();

	for(TMap<FString, TArray<TRefCountPtr<FMaterialResource>> >::TIterator It(CompilingResources); It; ++It)
	{
		TArray<TRefCountPtr<FMaterialResource>>& ResourceArray = It.Value();
		TArray<TRefCountPtr<FMaterialShaderMap>>& OutShaderMapArray = OutShaderMaps.Add(It.Key(), TArray<TRefCountPtr<FMaterialShaderMap>>());

		for (int32 Index = 0; Index < ResourceArray.Num(); Index++)
		{
			TRefCountPtr<FMaterialResource> CurrentResource = MoveTemp(ResourceArray[Index]);
			OutShaderMapArray.Add(CurrentResource->GetGameThreadShaderMap());
		}
	}
}
#endif // WITH_EDITOR

#if WITH_EDITOR

FExpressionInput* FMaterialBuildData::GetExpressionInputForProperty(EMaterialProperty InProperty)
{
	return GetOwner().GetEditorOnlyData()->GetExpressionInputForProperty(InProperty);
}

static void SetMaterialInputDescription(FColorMaterialInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Float3;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = Input.UseConstant;
	OutDescription.bHidden = bHidden;
	const FLinearColor ConstantColor(Input.Constant);
	OutDescription.ConstantValue = UE::Shader::FValue(ConstantColor.R, ConstantColor.G, ConstantColor.B);
}

static void SetMaterialInputDescription(FVectorMaterialInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Float3;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = Input.UseConstant;
	OutDescription.bHidden = bHidden;
	OutDescription.ConstantValue = Input.Constant;
}

static void SetMaterialInputDescription(FVector2MaterialInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Float2;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = Input.UseConstant;
	OutDescription.bHidden = bHidden;
	OutDescription.ConstantValue = Input.Constant;
}

static void SetMaterialInputDescription(FScalarMaterialInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Float1;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = Input.UseConstant;
	OutDescription.bHidden = bHidden;
	OutDescription.ConstantValue = Input.Constant;
}

static void SetMaterialInputDescription(FShadingModelMaterialInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Int1;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = false;
	OutDescription.bHidden = bHidden;
}

static void SetMaterialInputDescription(FMaterialAttributesInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Struct;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = false;
	OutDescription.bHidden = bHidden;
}

static void SetMaterialInputDescription(FSubstrateMaterialInput& Input, bool bHidden, FMaterialInputDescription& OutDescription)
{
	OutDescription.Type = UE::Shader::EValueType::Struct;
	OutDescription.Input = &Input;
	OutDescription.bUseConstant = false;
	OutDescription.bHidden = bHidden;
}

// Maps the same properties as UMaterialEditorOnlyData::GetExpressionInputForProperty; a new material input goes in both.
bool FMaterialBuildData::GetExpressionInputDescription(EMaterialProperty InProperty, FMaterialInputDescription& OutDescription)
{
	UMaterialEditorOnlyData* EditorOnly = GetOwner().GetEditorOnlyData();
	switch (InProperty)
	{
	case MP_EmissiveColor: SetMaterialInputDescription(EditorOnly->EmissiveColor, false, OutDescription); return true;
	case MP_Opacity: SetMaterialInputDescription(EditorOnly->Opacity, false, OutDescription); return true;
	case MP_OpacityMask: SetMaterialInputDescription(EditorOnly->OpacityMask, false, OutDescription); return true;
	case MP_BaseColor: SetMaterialInputDescription(EditorOnly->BaseColor, false, OutDescription); return true;
	case MP_Metallic: SetMaterialInputDescription(EditorOnly->Metallic, false, OutDescription); return true;
	case MP_Specular: SetMaterialInputDescription(EditorOnly->Specular, false, OutDescription); return true;
	case MP_Roughness: SetMaterialInputDescription(EditorOnly->Roughness, false, OutDescription); return true;
	case MP_Anisotropy: SetMaterialInputDescription(EditorOnly->Anisotropy, false, OutDescription); return true;
	case MP_Normal: SetMaterialInputDescription(EditorOnly->Normal, false, OutDescription); return true;
	case MP_Tangent: SetMaterialInputDescription(EditorOnly->Tangent, false, OutDescription); return true;
	case MP_WorldPositionOffset: SetMaterialInputDescription(EditorOnly->WorldPositionOffset, false, OutDescription); return true;
	case MP_Displacement: SetMaterialInputDescription(EditorOnly->Displacement, false, OutDescription); return true;
	case MP_SubsurfaceColor: SetMaterialInputDescription(EditorOnly->SubsurfaceColor, false, OutDescription); return true;
	case MP_CustomData0: SetMaterialInputDescription(EditorOnly->ClearCoat, false, OutDescription); return true;
	case MP_CustomData1: SetMaterialInputDescription(EditorOnly->ClearCoatRoughness, false, OutDescription); return true;
	case MP_AmbientOcclusion: SetMaterialInputDescription(EditorOnly->AmbientOcclusion, false, OutDescription); return true;
	case MP_Refraction: SetMaterialInputDescription(EditorOnly->Refraction, false, OutDescription); return true;
	case MP_MaterialAttributes: SetMaterialInputDescription(EditorOnly->MaterialAttributes, false, OutDescription); return true;
	case MP_PixelDepthOffset: SetMaterialInputDescription(EditorOnly->PixelDepthOffset, false, OutDescription); return true;
	case MP_ShadingModel: SetMaterialInputDescription(EditorOnly->ShadingModelFromMaterialExpression, false, OutDescription); return true;
	case MP_SurfaceThickness: SetMaterialInputDescription(EditorOnly->SurfaceThickness, false, OutDescription); return true;
	case MP_FrontMaterial: SetMaterialInputDescription(EditorOnly->FrontMaterial, false, OutDescription); return true;
	default:
		if (InProperty >= MP_CustomizedUVs0 && InProperty <= MP_CustomizedUVs7)
		{
			SetMaterialInputDescription(EditorOnly->CustomizedUVs[InProperty - MP_CustomizedUVs0], false, OutDescription);
			return true;
		}
		return false;
	}
}

void FMaterialBuildEngineData::GetAllFunctionOutputExpressions(TArray<class UMaterialExpressionFunctionOutput*>& OutFunctionOutputs) const
{
	for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
	{
		UMaterialExpressionFunctionOutput* FunctionOutput = Cast<UMaterialExpressionFunctionOutput>(Expression);
		if (FunctionOutput)
		{
			OutFunctionOutputs.Add(FunctionOutput);
		}
	}
}

void FMaterialBuildEngineData::GetAllCustomOutputExpressions(TArray<class UMaterialExpressionCustomOutput*>& OutCustomOutputs) const
{
	for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
	{
		UMaterialExpressionCustomOutput* CustomOutput = Cast<UMaterialExpressionCustomOutput>(Expression);
		if (CustomOutput)
		{
			OutCustomOutputs.Add(CustomOutput);
		}
	}
}

void FMaterialBuildEngineData::GetAllExpressionsForCustomInterpolators(TArray<class UMaterialExpression*>& OutExpressions) const
{
	for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
	{
		if (Expression &&
			(Expression->IsA(UMaterialExpressionVertexInterpolator::StaticClass()) ||
			Expression->IsA(UMaterialExpressionMaterialFunctionCall::StaticClass()) ||
			Expression->IsA(UMaterialExpressionMaterialAttributeLayers::StaticClass())) )
		{
				OutExpressions.Add(Expression);
		}
	}
}

#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
bool FMaterialBuildEngineData::SupportsShadingModelOverride() const
{
	// If the material contains a Substrate's SubstrateShadingModels node, then we can support shading model override.
	// That is when SubstrateShadingModels nodes are used. And only if hidden conversion is not enabled, otherwise we always display it.
	bool Out = true;
	if (Substrate::IsSubstrateEnabled() && !Substrate::IsHiddenMaterialAssetConversionEnabled())
	{
		for (UMaterialExpression* Expression : GetBuildData().GetExpressions())
		{		
			if (UMaterialExpressionSubstrateShadingModels* ShadingModelNode = Cast<UMaterialExpressionSubstrateShadingModels>(Expression))
			{
				return true;
			}
		}
		Out = false;
	}
	return Out;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
bool FMaterialBuildEngineData::GetAllReferencedExpressions(TArray<UMaterialExpression*>& OutExpressions, struct FStaticParameterSet* InStaticParameterSet,
	ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality, ERHIShadingPath::Type InShadingPath, const bool bInRecurseIntoMaterialFunctions, TSet<UClass*>* InMobileCustomOutputExpressionTypesToQuery)
{
	using namespace MaterialBuildImpl;
	UMaterial& Owner = GetOwner();

	TSet<UMaterialExpression*> TmpExpressions;
	OutExpressions.Empty();

	// For mobile only consider nodes connected to material properties that affect mobile, and exclude any custom outputs
	if (InFeatureLevel <= ERHIFeatureLevel::ES3_1)
	{
		if (Owner.bUseMaterialAttributes)
		{
			TArray<UMaterialExpression*> MPRefdExpressions;
			if (GetExpressionsInPropertyChain(MP_MaterialAttributes, MPRefdExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, bInRecurseIntoMaterialFunctions) == true)
			{
				for (int32 AddIdx = 0; AddIdx < MPRefdExpressions.Num(); AddIdx++)
				{
					TmpExpressions.Add(MPRefdExpressions[AddIdx]);
				}
			}
		}
		else
		{
			for (FMobileProperty MobileProperty : GMobileRelevantMaterialProperties)
			{
				EMaterialProperty MaterialProp = MobileProperty.Property;
				TArray<UMaterialExpression*> MPRefdExpressions;
				if (GetExpressionsInPropertyChain(MaterialProp, MPRefdExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, bInRecurseIntoMaterialFunctions) == true)
				{
					for (int32 AddIdx = 0; AddIdx < MPRefdExpressions.Num(); AddIdx++)
					{
						TmpExpressions.Add(MPRefdExpressions[AddIdx]);
					}
				}
			}
		}

		// TODO: Need an actual ShaderPlatform for a more precise result. This just grabs the handiest one on the current machine.
		EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform(ERHIFeatureLevel::ES3_1);
		
		bool bMobileUseVirtualTexturing = UseVirtualTexturing(ShaderPlatform);
		if (bMobileUseVirtualTexturing || (InMobileCustomOutputExpressionTypesToQuery && InMobileCustomOutputExpressionTypesToQuery->Num() > 0))
		{
			TArray<class UMaterialExpressionCustomOutput*> CustomOutputExpressions;
			GetAllCustomOutputExpressions(CustomOutputExpressions);
			for (UMaterialExpressionCustomOutput* Expression : CustomOutputExpressions)
			{
				if ((bMobileUseVirtualTexturing && Expression->IsA<UMaterialExpressionRuntimeVirtualTextureOutput>()) ||
					(InMobileCustomOutputExpressionTypesToQuery && InMobileCustomOutputExpressionTypesToQuery->Contains(Expression->GetClass())))
				{
					TSet<FExpressionInput*> ProcessedInputs;
					RecursiveGetExpressionChain(Expression, ProcessedInputs, TmpExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, SF_NumFrequencies, MP_MAX, bInRecurseIntoMaterialFunctions);
				}
			}
		}
	}
	else
	{
	    for (int32 MPIdx = 0; MPIdx < MP_MAX; MPIdx++)
	    {
		    EMaterialProperty MaterialProp = EMaterialProperty(MPIdx);
		    TArray<UMaterialExpression*> MPRefdExpressions;
			if (GetExpressionsInPropertyChain(MaterialProp, MPRefdExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, bInRecurseIntoMaterialFunctions) == true)
			{
			    for (int32 AddIdx = 0; AddIdx < MPRefdExpressions.Num(); AddIdx++)
			    {
				    TmpExpressions.Add(MPRefdExpressions[AddIdx]);
			    }
		    }
	    }
    
	    TArray<class UMaterialExpressionCustomOutput*> CustomOutputExpressions;
	    GetAllCustomOutputExpressions(CustomOutputExpressions);
	    for (UMaterialExpressionCustomOutput* Expression : CustomOutputExpressions)
	    {
			TSet<FExpressionInput*> ProcessedInputs;
			RecursiveGetExpressionChain(Expression, ProcessedInputs, TmpExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, SF_NumFrequencies, MP_MAX, bInRecurseIntoMaterialFunctions);
		}

		// If this is a material function, we want to also trace function outputs
		TArray<class UMaterialExpressionFunctionOutput*> FunctionOutputExpressions;
		GetAllFunctionOutputExpressions(FunctionOutputExpressions);
		for (UMaterialExpressionFunctionOutput* Expression : FunctionOutputExpressions)
		{
			TSet<FExpressionInput*> ProcessedInputs;
			RecursiveGetExpressionChain(Expression, ProcessedInputs, TmpExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, SF_NumFrequencies, MP_MAX, bInRecurseIntoMaterialFunctions);
		}
	}


	OutExpressions = TmpExpressions.Array();

	return true;
}


bool FMaterialBuildEngineData::GetExpressionsInPropertyChain(EMaterialProperty InProperty, 
	TArray<UMaterialExpression*>& OutExpressions, struct FStaticParameterSet* InStaticParameterSet,
	ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality, ERHIShadingPath::Type InShadingPath, const bool bInRecurseIntoMaterialFunctions)
{
	TSet<UMaterialExpression*> TmpExpressions;
	OutExpressions.Empty();
	FExpressionInput* StartingExpression = GetBuildData().GetExpressionInputForProperty(InProperty);

	if (StartingExpression == NULL)
	{
		// Failed to find the starting expression
		return false;
	}

	TSet<FExpressionInput*> ProcessedInputs;
	if (StartingExpression->Expression)
	{
		ProcessedInputs.Add(StartingExpression);
		
		EShaderFrequency ShaderFrequency = SF_NumFrequencies;
		// These properties are "special", attempting to pass them to FMaterialAttributeDefinitionMap::GetShaderFrequency() will generate log spam
		if (!(InProperty == MP_MaterialAttributes || InProperty == MP_CustomOutput))
		{
			ShaderFrequency = FMaterialAttributeDefinitionMap::GetShaderFrequency(InProperty);
		}

		RecursiveGetExpressionChain(StartingExpression->Expression, ProcessedInputs, TmpExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, ShaderFrequency, InProperty, bInRecurseIntoMaterialFunctions);
	}
	OutExpressions = TmpExpressions.Array();
	return true;
}

bool FMaterialBuildEngineData::RecursiveGetExpressionChain(
	UMaterialExpression* InExpression, TSet<FExpressionInput*>& InOutProcessedInputs, 
	TSet<UMaterialExpression*>& OutExpressions, struct FStaticParameterSet* InStaticParameterSet,
	ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality, ERHIShadingPath::Type InShadingPath, EShaderFrequency InShaderFrequency, EMaterialProperty InProperty, const bool bInRecurseIntoMaterialFunctions)
{
	using namespace MaterialBuildImpl;

	OutExpressions.Add(InExpression);
	TArray<FExpressionInput*, TInlineAllocator<8>> Inputs;
	TArray<EShaderFrequency, TInlineAllocator<8>> InputsFrequency;
	
	UMaterialExpressionFeatureLevelSwitch* FeatureLevelSwitchExp;
	UMaterialExpressionQualitySwitch* QualitySwitchExp;
	UMaterialExpressionShadingPathSwitch* ShadingPathSwitchExp;
	UMaterialExpressionMakeMaterialAttributes* MakeMaterialAttributesExp;
	UMaterialExpressionSetMaterialAttributes* SetMaterialAttributesExp;
	UMaterialExpressionShaderStageSwitch* ShaderStageSwitchExp;
	UMaterialExpressionNamedRerouteUsage* RerouteUsageExp;
	UMaterialExpressionMaterialFunctionCall* MaterialFunctionCallExp;

	const bool bMobileOnly = InFeatureLevel <= ERHIFeatureLevel::ES3_1;

	// special case the various switch nodes to only follow the currently active path
	if (InFeatureLevel != ERHIFeatureLevel::Num && (FeatureLevelSwitchExp = Cast<UMaterialExpressionFeatureLevelSwitch>(InExpression)) != nullptr)
	{
		if (FeatureLevelSwitchExp->Inputs[InFeatureLevel].IsConnected())
		{
			Inputs.Add(&FeatureLevelSwitchExp->Inputs[InFeatureLevel]);
			InputsFrequency.Add(InShaderFrequency);
		}
		else
		{
			Inputs.Add(&FeatureLevelSwitchExp->Default);
			InputsFrequency.Add(InShaderFrequency);
		}
	}
	else if (InQuality != EMaterialQualityLevel::Num && (QualitySwitchExp = Cast<UMaterialExpressionQualitySwitch>(InExpression)) != nullptr)
	{
		if (QualitySwitchExp->Inputs[InQuality].IsConnected())
		{
			Inputs.Add(&QualitySwitchExp->Inputs[InQuality]);
			InputsFrequency.Add(InShaderFrequency);
		}
		else
		{
			Inputs.Add(&QualitySwitchExp->Default);
			InputsFrequency.Add(InShaderFrequency);
		}
	}
	else if (InShadingPath != ERHIShadingPath::Num && (ShadingPathSwitchExp = Cast<UMaterialExpressionShadingPathSwitch>(InExpression)) != nullptr)
	{
		if (ShadingPathSwitchExp->Inputs[InShadingPath].IsConnected())
		{
			Inputs.Add(&ShadingPathSwitchExp->Inputs[InShadingPath]);
			InputsFrequency.Add(InShaderFrequency);
		}
		else
		{
			Inputs.Add(&ShadingPathSwitchExp->Default);
			InputsFrequency.Add(InShaderFrequency);
		}
	}
	else if (InShaderFrequency != SF_NumFrequencies && (ShaderStageSwitchExp = Cast<UMaterialExpressionShaderStageSwitch>(InExpression)) != nullptr)
	{
		if (UMaterialExpressionShaderStageSwitch::ShouldUsePixelShaderInput(InShaderFrequency))
		{
			Inputs.Add(&ShaderStageSwitchExp->PixelShader);
			InputsFrequency.Add(InShaderFrequency);
		}
		else
		{
			Inputs.Add(&ShaderStageSwitchExp->VertexShader);
			InputsFrequency.Add(InShaderFrequency);
		}
	}
	else if ((MakeMaterialAttributesExp = Cast<UMaterialExpressionMakeMaterialAttributes>(InExpression)) != nullptr)
	{
		// MP_MAX means we want to follow all properties
		// MP_MaterialAttributes means we want to follow properties that are part of the material attributes, which, in the case of UMaterialExpressionMakeMaterialAttributes, means: every one of them
		if ((InProperty == MP_MAX) || (InProperty == MP_MaterialAttributes))
		{
			// If we're requested to return only the properties relevant for mobile, only follow up those: 
			if (bMobileOnly)
			{
				for (FMobileProperty MobileProperty : GMobileRelevantMaterialProperties)
				{
					FExpressionInput* Input = MakeMaterialAttributesExp->GetExpressionInput(MobileProperty.Property);
					if (Input != nullptr)
					{
						Inputs.Add(Input);
						InputsFrequency.Add(MobileProperty.Frequency);
					}
				}
			}
			else
			{
				// Follow all properties.
				Inputs.Empty(InExpression->CountInputs());
				for (FExpressionInputIterator It{ InExpression }; It; ++It)
				{
					Inputs.Push(It.Input);
				}

				InputsFrequency.Init(InShaderFrequency, Inputs.Num());
			}
		}
		else
		{
			// Only follow the specified InProperty.
			FExpressionInput* Input = MakeMaterialAttributesExp->GetExpressionInput(InProperty);
			if ((Input != nullptr) 
				&& (!bMobileOnly || UMaterial::IsPropertyRelevantForMobile(InProperty)))
			{
				Inputs.Add(Input);
				InputsFrequency.Add(InShaderFrequency);
			}
		}
	}
	else if ((SetMaterialAttributesExp = Cast<UMaterialExpressionSetMaterialAttributes>(InExpression)) != nullptr)
	{
		checkf(SetMaterialAttributesExp->GetInput(0) && (SetMaterialAttributesExp->GetInputValueType(0) == MCT_MaterialAttributes), TEXT("There must always be one input at least : the material attribute pin"));
		// Always add the material attribute input, so that we keep on traversing up the property chain : 
		Inputs.Add(SetMaterialAttributesExp->GetInput(0));
		InputsFrequency.Add(InShaderFrequency);

		TArray<EMaterialProperty> AttributeProperties;
		AttributeProperties.Reserve(SetMaterialAttributesExp->AttributeSetTypes.Num());
		Algo::Transform(SetMaterialAttributesExp->AttributeSetTypes, AttributeProperties, [](const FGuid& InAttributeID) { return FMaterialAttributeDefinitionMap::GetProperty(InAttributeID); });
		
		// MP_MAX means we want to follow all properties
		// MP_MaterialAttributes means we want to follow properties that are part of the material attributes, which, in the case of UMaterialExpressionSetMaterialAttributes, means: every one of them
		if ((InProperty == MP_MAX) || (InProperty == MP_MaterialAttributes))
		{
			// If we're requested to return only the properties relevant for mobile, only follow up those: 
			if (bMobileOnly)
			{
				for (FMobileProperty MobileProperty : GMobileRelevantMaterialProperties)
				{
					int32 FoundAttributeIndex = INDEX_NONE;
					if (AttributeProperties.Find(MobileProperty.Property, FoundAttributeIndex))
					{
						FExpressionInput* AttributeInput = SetMaterialAttributesExp->GetInput(FoundAttributeIndex + 1); // Need +1 for MaterialAttributes input pin.
						Inputs.Add(AttributeInput);
						InputsFrequency.Add(MobileProperty.Frequency);
					}
				}
			}
			else
			{
				// Follow all properties.
				Inputs.Empty(InExpression->CountInputs());
				for (FExpressionInputIterator It{ InExpression }; It; ++It)
				{
					Inputs.Push(It.Input);
				}
				InputsFrequency.Init(InShaderFrequency, Inputs.Num());
			}
		}
		else
		{
			// Only follow the specified InProperty.
			int32 FoundAttributeIndex = INDEX_NONE;
			if (AttributeProperties.Find(InProperty, FoundAttributeIndex))
			{
				FExpressionInput* AttributeInput = SetMaterialAttributesExp->GetInput(FoundAttributeIndex + 1); // Need +1 for MaterialAttributes input pin.
				if ((AttributeInput != nullptr)
					&& (!bMobileOnly || UMaterial::IsPropertyRelevantForMobile(InProperty)))
				{ 
					Inputs.Add(AttributeInput);
					InputsFrequency.Add(InShaderFrequency);
				}
			}
		}
	}
	else if ((RerouteUsageExp = Cast<UMaterialExpressionNamedRerouteUsage>(InExpression)) != nullptr)
	{
		// continue searching from the reroute declaration
		if (RerouteUsageExp->Declaration != nullptr)
		{
			RecursiveGetExpressionChain(RerouteUsageExp->Declaration, InOutProcessedInputs, OutExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, InShaderFrequency, InProperty, bInRecurseIntoMaterialFunctions);
		}
	}
	else if (bInRecurseIntoMaterialFunctions && (MaterialFunctionCallExp = Cast<UMaterialExpressionMaterialFunctionCall>(InExpression)) != nullptr)
	{
		// NOTE: we do the simple thing here, and assume that ALL of the MaterialFunction outputs are connected,
		// and that all of the inputs feed into each output.  This simplifies the problem enough that we don't need
		// to build another structure to track processed inputs within each MaterialFunctionCall separately.
		// However, it does mean that we may add some expression nodes (from inside MaterialFunction) to OutExpressions,
		// that would not be considered active by an analysis that traces actual connections into the MaterialFunction
		UMaterialFunctionInterface* MFI = MaterialFunctionCallExp->MaterialFunction.Get();
		if (MFI != nullptr)
		{
			TArray<FFunctionExpressionInput> FuncInputs;
			TArray<FFunctionExpressionOutput> FuncOutputs;
			MFI->GetInputsAndOutputs(FuncInputs, FuncOutputs);

			// here we assume ALL outputs of the MaterialFunctionCall are active
			for (FFunctionExpressionOutput& Out : FuncOutputs)
			{
				if (Out.ExpressionOutput)
				{
					Inputs.Add(&Out.ExpressionOutput->A);
					InputsFrequency.Add(InShaderFrequency);
				}
			}
		}

		// here we assume ALL inputs to the MaterialFunctionCall are active
		Inputs.Reserve(Inputs.Num() + InExpression->CountInputs());
		for (FExpressionInputIterator It{ InExpression }; It; ++It)
		{
			Inputs.Push(It.Input);
			InputsFrequency.Push(InShaderFrequency);
		}
	}
	else
	{
		Inputs.Empty(InExpression->CountInputs());
		for (FExpressionInputIterator It{ InExpression }; It; ++It)
		{
			Inputs.Push(It.Input);
		}

		InputsFrequency.Init(InShaderFrequency, Inputs.Num());
	}

	check(Inputs.Num() == InputsFrequency.Num());

	for (int32 InputIdx = 0; InputIdx < Inputs.Num(); InputIdx++)
	{
		FExpressionInput* InnerInput = Inputs[InputIdx];
		if (InnerInput != NULL)
		{
			if (!InOutProcessedInputs.Contains(InnerInput))
			{
				if (InnerInput->Expression)
				{
					bool bProcessInput = true;
					if (InStaticParameterSet != NULL)
					{
						// By default, static switches use B...
						// Is this a static switch parameter?
						//@todo. Handle Terrain weight map layer expression here as well!
						UMaterialExpressionStaticSwitchParameter* StaticSwitchExp = Cast<UMaterialExpressionStaticSwitchParameter>(InExpression);
						if (StaticSwitchExp != NULL)
						{
							bool bUseInputA = StaticSwitchExp->DefaultValue;
							FName StaticSwitchExpName = StaticSwitchExp->ParameterName;
							for (int32 CheckIdx = 0; CheckIdx < InStaticParameterSet->StaticSwitchParameters.Num(); CheckIdx++)
							{
								FStaticSwitchParameter& SwitchParam = InStaticParameterSet->StaticSwitchParameters[CheckIdx];
								if (SwitchParam.ParameterInfo.Name == StaticSwitchExpName)
								{
									// Found it...
									if (SwitchParam.bOverride == true)
									{
										bUseInputA = SwitchParam.Value;
										break;
									}
								}
							}

							if (bUseInputA == true)
							{
								if (InnerInput->Expression != StaticSwitchExp->A.Expression)
								{
									bProcessInput = false;
								}
							}
							else
							{
								if (InnerInput->Expression != StaticSwitchExp->B.Expression)
								{
									bProcessInput = false;
								}
							}
						}
					}

					if (bProcessInput == true)
					{
						InOutProcessedInputs.Add(InnerInput);
						RecursiveGetExpressionChain(InnerInput->Expression, InOutProcessedInputs, OutExpressions, InStaticParameterSet, InFeatureLevel, InQuality, InShadingPath, InputsFrequency[InputIdx], InProperty, bInRecurseIntoMaterialFunctions);
					}
				}
			}
		}
	}

	return true;
}
#endif // WITH_EDITOR

#if WITH_EDITOR
bool FMaterialBuildEngineData::CheckInValidStateForCompilation(class FMaterialCompiler* Compiler) const
{
	const UMaterial& Owner = GetOwner();
	bool bSuccess = true;
	
	// Check and report errors due to duplicate parameters set to distinct values.
	for (const auto& Param : Owner.CachedExpressionData->ParameterExpressionsAndValues)
	{
		const FString ParamName = Param.Key.ToString();
		const FMaterialCachedExpressionData::FParamExpressionsValues& ParameterExpressionsValues = Param.Value;
		if (ParameterExpressionsValues.bHasDuplicatesWithDifferentValues)
		{
			bSuccess = false;
			for (const auto& ExpressionsValues : ParameterExpressionsValues.ExpressionsValues)
			{
				UMaterialExpression* Expression = ExpressionsValues.Get<0>();
				const FString& ParamValue = ExpressionsValues.Get<1>();

				FString ErrorMessage = FString::Printf(TEXT("Parameter %s with default value %s from asset %s has duplicates with different default values."),
					*ParamName, *ParamValue, *Expression->GetAssetPathName());

				Compiler->AppendExpressionError(Expression,  *ErrorMessage);
			}
		}
	}
	return bSuccess;
}

#endif // WITH_EDITOR

#if WITH_EDITOR
bool FMaterialBuildData::IsPropertyActiveInEditor(EMaterialProperty InProperty) const
{
	const UMaterial& Owner = GetOwner();
	// explicitly DON'T use getters for BlendMode/ShadingModel...these getters may return an optimized value
	// we want the actual value that's been set by the user in the material editor
	return UMaterial::IsPropertyActiveInternal(InProperty,
		Owner.MaterialDomain,
		Owner.BlendMode,
		Owner.ShadingModels,
		Owner.TranslucencyLightingMode,
		Owner.RefractionMethod,
		Owner.IsTessellationEnabled(),
		Owner.IsPostProcessMaterialOutputingAlpha(),
		Owner.bUsesDistortion,
		Owner.IsShadingModelFromMaterialExpression(),
		Owner.IsTranslucencyWritingVelocity(),
		Owner.IsThinSurface(),
		Owner.IsPropertySupported(InProperty),
		Owner.GetEditorOnlyData()->FrontMaterial.IsConnected());
}
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
void UE::MaterialBuild::FlipExpressionPositions(TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions, TConstArrayView<TObjectPtr<UMaterialExpressionComment>> Comments, bool bScaleCoords, UMaterial* InMaterial)
{
	// Rough estimate of average increase in node size for the new editor
	const float PosScaling = bScaleCoords ? 1.25f : 1.0f;

	if (InMaterial)
	{
		int32& MaterialEditorX = InMaterial->GetPartial<FMaterialBuildData>().EditorX;
		MaterialEditorX = -MaterialEditorX;
	}
	for (int32 ExpressionIndex = 0; ExpressionIndex < Expressions.Num(); ExpressionIndex++)
	{
		UMaterialExpression* Expression = Expressions[ExpressionIndex];
		if (Expression)
		{
			Expression->MaterialExpressionEditorX = -Expression->MaterialExpressionEditorX * PosScaling;
			Expression->MaterialExpressionEditorY *= PosScaling;
		}
	}
	for (int32 ExpressionIndex = 0; ExpressionIndex < Comments.Num(); ExpressionIndex++)
	{
		UMaterialExpressionComment* Comment = Comments[ExpressionIndex];
		if (Comment)
		{
			Comment->MaterialExpressionEditorX = (-Comment->MaterialExpressionEditorX - Comment->SizeX) * PosScaling;
			Comment->MaterialExpressionEditorY *= PosScaling;
			Comment->SizeX *= PosScaling;
			Comment->SizeY *= PosScaling;
		}
	}
}

void UE::MaterialBuild::FixCommentPositions(TConstArrayView<TObjectPtr<UMaterialExpressionComment>> Comments)
{
	// equivalent to 1/1.25 * 0.25 to get the amount that should have been used when first flipping
	const float SizeScaling = 0.2f;

	for (int32 Index = 0; Index < Comments.Num(); Index++)
	{
		UMaterialExpressionComment* Comment = Comments[Index];
		Comment->MaterialExpressionEditorX -= Comment->SizeX * SizeScaling;
	}
}

bool FMaterialBuildData::HasFlippedCoordinates()
{
	UMaterial& Owner = GetOwner();
	uint32 ReversedInputCount = 0;
	uint32 StandardInputCount = 0;

	const int32 MaterialEditorX = EditorX;
	// Check inputs to see if they are right of the root node
	for (int32 InputIndex = 0; InputIndex < MP_MAX; InputIndex++)
	{
		FExpressionInput* Input = GetExpressionInputForProperty((EMaterialProperty)InputIndex);
		if (Input && Input->Expression)
		{
			if (Input->Expression->MaterialExpressionEditorX > MaterialEditorX)
			{
				++ReversedInputCount;
			}
			else
			{
				++StandardInputCount;
			}
		}
	}

	// Can't be sure coords are flipped if most are set out correctly
	return ReversedInputCount > StandardInputCount;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
bool UE::MaterialBuild::FixFeatureLevelNodesForSM6(TArray<UMaterialExpression*> const& InExpressions)
{
	bool bRequiredChange = false;
	for (int32 ExpressionIndex = 0; ExpressionIndex < InExpressions.Num(); ExpressionIndex++)
	{
		UMaterialExpressionFeatureLevelSwitch* Expression = Cast<UMaterialExpressionFeatureLevelSwitch>(InExpressions[ExpressionIndex]);
		if (Expression != nullptr)
		{
			FExpressionInput const& ExpressionSM5 = Expression->Inputs[ERHIFeatureLevel::SM5];
			FExpressionInput& ExpressionSM6 = Expression->Inputs[ERHIFeatureLevel::SM6];

			if (ExpressionSM5.IsConnected() && !ExpressionSM6.IsConnected())
			{
				ExpressionSM6.Connect(ExpressionSM5.OutputIndex, ExpressionSM5.Expression);
				bRequiredChange = true;
			}
		}
	}

	return bRequiredChange;
}
#endif // WITH_EDITOR


namespace UE::Materials::Private
{

struct FMaterialBuildAccess
{
#if WITH_EDITOR
	static void GatherCustomOutputExpressions(const FMaterialResource& Resource, TArray<UMaterialExpressionCustomOutput*>& OutCustomOutputs)
	{
		Resource.Material->GetPartial<FMaterialBuildEngineData>().GetAllCustomOutputExpressions(OutCustomOutputs);
	}

	static void GatherExpressionsForCustomInterpolators(const FMaterialResource& Resource, TArray<UMaterialExpression*>& OutExpressions)
	{
		Resource.Material->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsForCustomInterpolators(OutExpressions);
	}
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
	static void SerializeEditorOnly(UMaterial& Material, FArchive& Ar)
	{
#if WITH_EDITOR
		if (Material.MaterialDomain == MD_Volume && Ar.IsLoading() && Ar.CustomVer(FRenderingObjectVersion::GUID) < FRenderingObjectVersion::VolumeExtinctionBecomesRGB)
		{
			// Note: we work on _DEPRECATED data because that will be used later to create the EditorOnly data in PostLoad().
			FMaterialLegacyBuildData& LegacyData = Material.GetPartial<FMaterialLegacyBuildData>();
			if (LegacyData.Opacity_DEPRECATED.IsConnected()) // Base material input cannot have default values so we only deal with connected expression
			{
				// Change expression output from the Opacity to SubSurfaceColor that is now representing RGB extinction. Leave opacity connected as it is unused now anyway
				LegacyData.SubsurfaceColor_DEPRECATED.Connect(LegacyData.Opacity_DEPRECATED.OutputIndex, LegacyData.Opacity_DEPRECATED.Expression);
				// Now disconnect Opacity
				LegacyData.Opacity_DEPRECATED.Expression = nullptr;

				// Now force the material to recompile and we use a hash of the original StateId.
				// This is to avoid having different StateId each time we load the material and to not forever recompile it,i.e. use a cached version.
				static constexpr FGuid VolumeExtinctionBecomesRGBConversionGuid(TEXT("2768E88D-9B58-4C53-9CB9-75696D1DF0CD"));
				Material.ReleaseResourcesAndMutateDDCKey(VolumeExtinctionBecomesRGBConversionGuid);
			}
		}
#endif // WITH_EDITOR
	}

	static void PostLoadEditorOnlyPre(UMaterial& Material)
	{
	const int32 UE5MainVer = Material.GetLinkerCustomVersion(FUE5MainStreamObjectVersion::GUID);

	UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
	check(EditorOnly != nullptr);

	FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();

#if WITH_EDITOR
	// The legacy inputs exist only with the editor, so builds without it don't upgrade them
	FMaterialLegacyBuildData& LegacyData = Material.GetPartial<FMaterialLegacyBuildData>();

	MoveExpressionInput(LegacyData.BaseColor_DEPRECATED, EditorOnly->BaseColor);
	MoveExpressionInput(LegacyData.Metallic_DEPRECATED, EditorOnly->Metallic);
	MoveExpressionInput(LegacyData.Specular_DEPRECATED, EditorOnly->Specular);
	MoveExpressionInput(LegacyData.Roughness_DEPRECATED, EditorOnly->Roughness);
	MoveExpressionInput(LegacyData.Anisotropy_DEPRECATED, EditorOnly->Anisotropy);
	MoveExpressionInput(LegacyData.Normal_DEPRECATED, EditorOnly->Normal);
	MoveExpressionInput(LegacyData.Tangent_DEPRECATED, EditorOnly->Tangent);
	MoveExpressionInput(LegacyData.EmissiveColor_DEPRECATED, EditorOnly->EmissiveColor);
	MoveExpressionInput(LegacyData.Tangent_DEPRECATED, EditorOnly->Tangent);
	MoveExpressionInput(LegacyData.Opacity_DEPRECATED, EditorOnly->Opacity);
	MoveExpressionInput(LegacyData.OpacityMask_DEPRECATED, EditorOnly->OpacityMask);
	MoveExpressionInput(LegacyData.WorldPositionOffset_DEPRECATED, EditorOnly->WorldPositionOffset);
	MoveExpressionInput(LegacyData.SubsurfaceColor_DEPRECATED, EditorOnly->SubsurfaceColor);
	MoveExpressionInput(LegacyData.ClearCoat_DEPRECATED, EditorOnly->ClearCoat);
	MoveExpressionInput(LegacyData.ClearCoatRoughness_DEPRECATED, EditorOnly->ClearCoatRoughness);
	MoveExpressionInput(LegacyData.AmbientOcclusion_DEPRECATED, EditorOnly->AmbientOcclusion);
	MoveExpressionInput(LegacyData.Refraction_DEPRECATED, EditorOnly->Refraction);
	MoveExpressionInput(LegacyData.MaterialAttributes_DEPRECATED, EditorOnly->MaterialAttributes);
	MoveExpressionInput(LegacyData.PixelDepthOffset_DEPRECATED, EditorOnly->PixelDepthOffset);
	MoveExpressionInput(LegacyData.ShadingModelFromMaterialExpression_DEPRECATED, EditorOnly->ShadingModelFromMaterialExpression);
	MoveExpressionInput(LegacyData.FrontMaterial_DEPRECATED, EditorOnly->FrontMaterial);
	for (int32 i = 0; i < 8; ++i)
	{
		MoveExpressionInput(LegacyData.CustomizedUVs_DEPRECATED[i], EditorOnly->CustomizedUVs[i]);
	}

	// Only inputs from Break Material Attributes expressions need reordering, and expression classes exist only with the editor.
	const FPackageFileVersion UEVer = Material.GetLinkerUEVersion();
	const int32 RenderObjVer = Material.GetLinkerCustomVersion(FRenderingObjectVersion::GUID);
	DoMaterialAttributeReorder(&LegacyData.DiffuseColor_DEPRECATED, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&LegacyData.SpecularColor_DEPRECATED, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->BaseColor, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Metallic, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Specular, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Roughness, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Anisotropy, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Normal, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Tangent, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->EmissiveColor, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Opacity, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->OpacityMask, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->WorldPositionOffset, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->SubsurfaceColor, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->ClearCoat, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->ClearCoatRoughness, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->AmbientOcclusion, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Refraction, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[0], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[1], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[2], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[3], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[4], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[5], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[6], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->CustomizedUVs[7], UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->PixelDepthOffset, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->ShadingModelFromMaterialExpression, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->FrontMaterial, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->SurfaceThickness, UEVer, RenderObjVer, UE5MainVer);
	DoMaterialAttributeReorder(&EditorOnly->Displacement, UEVer, RenderObjVer, UE5MainVer);

	if (LegacyData.ParameterGroupData_DEPRECATED.Num() > 0)
	{
		ensure(EditorOnly->ParameterGroupData.Num() == 0);
		EditorOnly->ParameterGroupData = MoveTemp(LegacyData.ParameterGroupData_DEPRECATED);
	}

	if (LegacyData.Expressions_DEPRECATED.Num() > 0)
	{
		ensure(EditorOnly->ExpressionCollection.Expressions.Num() == 0);
		EditorOnly->ExpressionCollection.Expressions = MoveTemp(LegacyData.Expressions_DEPRECATED);
	}

	if (LegacyData.EditorComments_DEPRECATED.Num() > 0)
	{
		ensure(EditorOnly->ExpressionCollection.EditorComments.Num() == 0);
		EditorOnly->ExpressionCollection.EditorComments = MoveTemp(LegacyData.EditorComments_DEPRECATED);
	}
#endif // WITH_EDITOR

	// Can't use new material compilation validations on existing materials.
	Material.bRelaxRuntimeVirtualTextureRestrictionsForOldContent = (UE5MainVer < FUE5MainStreamObjectVersion::RuntimeVirtualTextureMaterialValidation);

	}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
	static int32 CompilePropertyAndSetMaterialProperty(const FMaterialResource& Resource, EMaterialProperty Property, FMaterialCompiler* Compiler, EShaderFrequency OverrideShaderFrequency, bool bUsePreviousFrameTime)
	{
	if (Compiler->ShouldStopTranslating())
	{
		return INDEX_NONE;
	}

	// needs to be called in this function!!
	// sets CurrentShaderFrequency
	Compiler->SetMaterialProperty(Property, OverrideShaderFrequency, bUsePreviousFrameTime);

	EShaderFrequency ShaderFrequency = Compiler->GetCurrentShaderFrequency();
	
	int32 SelectionColorIndex = INDEX_NONE;
	int32 SelectionColorToggle = INDEX_NONE;

	if (ShaderFrequency == SF_Pixel &&
		Resource.GetMaterialDomain() != MD_Volume &&
		Compiler->IsDevelopmentFeatureEnabled(NAME_SelectionColor))
	{
		// RGB stores SelectionColor value, A is toggle on/off switch for SelectionColor
		int32 SelectionColorVector = Compiler->VectorParameter(NAME_SelectionColor, FLinearColor::Transparent);
		SelectionColorIndex = Compiler->ComponentMask(SelectionColorVector, 1, 1, 1, 0);
		SelectionColorToggle = Compiler->ComponentMask(SelectionColorVector, 0, 0, 0, 1);
	}

	//Compile the material instance if we have one.
	UMaterialInterface* MaterialInterface = Resource.MaterialInstance ? static_cast<UMaterialInterface*>(Resource.MaterialInstance) : Resource.Material.Get();

	int32 Ret = INDEX_NONE;

	switch(Property)
	{
		case MP_EmissiveColor:
			if (SelectionColorIndex != INDEX_NONE)
			{
				// Alpha channel is used to as toggle between EmissiveColor and SelectionColor
				Ret = Compiler->Lerp(MaterialInterface->CompileProperty(Compiler, MP_EmissiveColor, MFCF_ForceCast), SelectionColorIndex, SelectionColorToggle);
			}
			else
			{
				Ret = MaterialInterface->CompileProperty(Compiler, MP_EmissiveColor);
			}
			break;

		case MP_DiffuseColor: 
			Ret = MaterialInterface->CompileProperty(Compiler, MP_DiffuseColor, MFCF_ForceCast);
			break;

		case MP_BaseColor: 
			Ret = MaterialInterface->CompileProperty(Compiler, MP_BaseColor, MFCF_ForceCast);
			break;

		case MP_Opacity:
		case MP_OpacityMask:
			// Force basic opaque surfaces to skip masked/translucent-only attributes.
			// Some features can force the material to create a masked variant which unintentionally runs this dormant code
			if (Resource.GetMaterialDomain() != MD_Surface || !IsOpaqueBlendMode(Resource.GetBlendMode()) || (Resource.GetShadingModels().IsLit() && !Resource.GetShadingModels().HasOnlyShadingModel(MSM_DefaultLit)))
			{
				Ret = MaterialInterface->CompileProperty(Compiler, Property);
			}
			else
			{
				Ret = FMaterialAttributeDefinitionMap::CompileDefaultExpression(Compiler, Property);
			}
			break;
		case MP_ShadingModel:
			Ret = MaterialInterface->CompileProperty(Compiler, Property);
			break;
		case MP_MaterialAttributes:
			Ret = MaterialInterface->CompileProperty(Compiler, Property);
			break;

		default:
			Ret = MaterialInterface->CompileProperty(Compiler, Property);
	};
	
	EMaterialValueType AttributeType = FMaterialAttributeDefinitionMap::GetValueType(Property);

	if (Ret != INDEX_NONE)
	{
		FMaterialUniformExpression* Expression = Compiler->GetParameterUniformExpression(Ret);

		if (Expression && Expression->IsConstant())
		{
			// Where possible we want to preserve constant expressions allowing default value checks
			EMaterialValueType ResultType = Compiler->GetParameterType(Ret);
			EMaterialValueType ExactAttributeType = (AttributeType == MCT_Float) ? MCT_Float1 : AttributeType;
			EMaterialValueType ExactResultType = (ResultType == MCT_Float) ? MCT_Float1 : ResultType;

			if (ExactAttributeType == ExactResultType)
			{
				return Ret;
			}
			else if (ResultType == MCT_Float || (ExactAttributeType == MCT_Float1 && ResultType & MCT_Float))
			{
				return Compiler->ComponentMask(Ret, true, ExactAttributeType >= MCT_Float2, ExactAttributeType >= MCT_Float3, ExactAttributeType >= MCT_Float4);
			}
		}
	}

	// MaterialAttributes are expected to give a void statement, don't need to cast that
	if (Property != MP_MaterialAttributes)
	{
		// Output should always be the right type for this property
		Ret = Compiler->ForceCast(Ret, AttributeType);
	}
	return Ret;
	}

	static int32 CompileCustomAttribute(const FMaterialResource& Resource, const FGuid& AttributeID, FMaterialCompiler* Compiler)
	{
		return Resource.Material->CompilePropertyEx(Compiler, AttributeID);
	}

	static void RemoveForcedDynamicStaticSwitches(const FMaterialResource& Resource, FStaticParameterSet& CompositedStaticParameters, EShaderPlatform Platform)
	{
		Resource.Material->GetPartial<FMaterialBuildData>().RemoveForcedDynamicStaticSwitches(CompositedStaticParameters, Platform);
	}

	static void PostLoadEditorPrePropagate(UMaterial& Material)
	{
		UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
		check(EditorOnly != nullptr);
		FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();

		// Clean up any removed material expression classes. If running in editor, also release resources and mutate DDC key.
		if (const int32 NumDropped = EditorOnly->ExpressionCollection.Expressions.Remove(nullptr))
		{
			UE::MaterialInterface::Private::LogDroppedMaterialExpressions(&Material, NumDropped);

			if (GIsEditor)
			{
				// Expressions changed: mutate with a fixed guid, so the StateId is the same in every session until resaved
				static const FGuid RemovedNullExpressionsTransformationGuid(0x7E03AE12, 0x94C64B51, 0xB3F29DA7, 0x5C18D064);
				Material.ReleaseResourcesAndMutateDDCKey(RemovedNullExpressionsTransformationGuid);
			}
		}

		if (!Material.StateId.IsValid())
		{
			// Fixup for some legacy content
			// This path means recompiling every time the material is loaded until it is saved
			Material.StateId = FGuid::NewGuid();
		}

		FMaterialBuildEngineFixups::BackwardsCompatibilityInputConversion(Material);
		FMaterialBuildEngineFixups::BackwardsCompatibilityVirtualTextureOutputConversion(Material);
		if (GMaterialsThatNeedDecalFix.Get(&Material))
		{
			GMaterialsThatNeedDecalFix.Clear(&Material);
			FMaterialBuildEngineFixups::BackwardsCompatibilityDecalConversion(Material);
		}

		// Capture whether this material arrived with the legacy assume opaque flag set.
		BuildData.bCanMaskedBeAssumedOpaqueWasSet = Material.bCanMaskedBeAssumedOpaque;

		if (GMaterialsThatNeedSamplerFixup.Get(&Material))
		{
			GMaterialsThatNeedSamplerFixup.Clear(&Material);
			for (UMaterialExpression* Expression : BuildData.GetExpressions())
			{
				UMaterialExpressionTextureBase* TextureExpression = Cast<UMaterialExpressionTextureBase>(Expression);
				if (TextureExpression && TextureExpression->Texture)
				{
					switch (TextureExpression->Texture->CompressionSettings)
					{
					case TC_Normalmap:
						TextureExpression->SamplerType = SAMPLERTYPE_Normal;
						break;

					case TC_Grayscale:
						TextureExpression->SamplerType = TextureExpression->Texture->SRGB ? SAMPLERTYPE_Grayscale : SAMPLERTYPE_LinearGrayscale;
						break;

					case TC_Masks:
						TextureExpression->SamplerType = SAMPLERTYPE_Masks;
						break;

					case TC_Alpha:
						TextureExpression->SamplerType = SAMPLERTYPE_Alpha;
						break;
					default:
						TextureExpression->SamplerType = TextureExpression->Texture->SRGB ? SAMPLERTYPE_Color : SAMPLERTYPE_LinearColor;
						break;
					}
				}
			}
		}
	}

	static void PostLoadEditorPostPropagate(UMaterial& Material)
	{
		const int32 FortMainVer = Material.GetLinkerCustomVersion(FFortniteMainBranchObjectVersion::GUID);

		// cooked materials will not have any expressions in them, so this will obliterate the saved cached expression data
		if (!Material.GetOutermost()->bIsCookedForEditor)
		{
			// Fix up if we are missing expressions
			if (Material.GetPartial<FMaterialBuildData>().GetExpressions().Num() == 0)
			{
				UE::MaterialBuild::GetEngineHost().InitExpressions(Material);
			}
			Material.UpdateCachedExpressionData();
		}
		else
		{
#if WITH_EDITORONLY_DATA
			// cooked materials will need to update their expressions, but not their cached expression data.
			UpdateTransientExpressionData(Material);
#endif
		}

		if (Substrate::IsSubstrateEnabled())
		{
			FMaterialBuildEngineFixups::ConvertLegacySubstrateSlabs(Material, FortMainVer);

			// Substrate materials conversion needs to be done after expressions are cached, otherwise material function won't have
			// valid inputs in certain cases
			if (FMaterialBuildEngineFixups::ConvertToSubstrate(Material, true /*bAllowEmptyMaterialUpdate*/, false /*bRequestedByUser*/))
			{
				// Call PropagateDataToMaterialProxy in order to propagate Subsurface profiles and specular profiles data to the material proxy
				Material.PropagateDataToMaterialProxy();
			}
		}

		// Avoid running the following checks when running cooks
		if (!IsRunningCookCommandlet())
		{
			if (Material.FloatPrecisionMode == EMaterialFloatPrecisionMode::MFPM_Half && Material.GetLinkerCustomVersion(FFortniteReleaseBranchCustomObjectVersion::GUID) < FFortniteReleaseBranchCustomObjectVersion::MaterialHalfPrecisionFixup)
			{
				if (UE::ShaderCompiler::GetDefaultShaderFloatPrecisionOverride(GetFeatureLevelShaderPlatform(ERHIFeatureLevel::ES3_1)) == UE::ShaderCompiler::EShaderFloatPrecisionOverride::Full)
				{
					// Choosing 'Use Half Precision' on a per material property in the Material Editor was not working as intended when the cvar r.Mobile.FloatPrecisionMode=2 (it was a no-op)
					// With this option now fixed, we revert this material's Float Precision option from Half --> Default to maintain the generated code the same and avoid performance/visual regressions
					Material.FloatPrecisionMode = EMaterialFloatPrecisionMode::MFPM_Default;

					const FText FloatPrecisionModeSelectedOnMaterial =
						FText::Format(LOCTEXT("MapCheck_Message_MaterialUseHalfPrecisionCheck",
							"Material {0} had the option \"Use Half Precision\" from Float Precision Mode checked. This option was not working as intended before so it's being reverted to Default to maintain previous behaviour."),
							FText::FromName(Material.GetFName()));

					FMessageLog("MapCheck").Warning()
						->AddToken(FTextToken::Create(FloatPrecisionModeSelectedOnMaterial))
						->AddToken(FActionToken::Create(LOCTEXT("MapCheck_SaveMaterialWithDefaultFloatingPointPrecision", "Please save the material to keep this change"),
							LOCTEXT("MapCheck_SaveMaterialWithDefaultFloatingPointPrecision_Desc", "Reverts this material precision from Half -> Default to preserve previous behaviour and saves it"),
							FOnActionTokenExecuted::CreateWeakLambda(&Material, [&Material]()
								{
									Material.Modify();
									Material.MarkPackageDirty();
									UPackage* Package = Material.GetOutermost();

									FSavePackageArgs SaveArgs;
									SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;

									const FString PackageFilename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
									UPackage::SavePackage(Package, &Material, *PackageFilename, SaveArgs);
								})));
				}
			}
		}

		// Reads the material's expressions, so it runs after they are cached and converted above.
		FMaterialBuildEngineFixups::UpdateUsedWithVolumetricCloud(Material);
	}

	static void PostLoadEditorPostCollections(UMaterial& Material)
	{
		const int32 UE5MainVer = Material.GetLinkerCustomVersion(FUE5MainStreamObjectVersion::GUID);
		UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
		check(EditorOnly != nullptr);

		if (GMaterialsThatNeedExpressionsFlipped.Get(&Material))
		{
			GMaterialsThatNeedExpressionsFlipped.Clear(&Material);
			UE::MaterialBuild::FlipExpressionPositions(Material.GetPartial<FMaterialBuildData>().GetExpressions(), EditorOnly->ExpressionCollection.EditorComments, true, &Material);
		}
		else if (GMaterialsThatNeedCoordinateCheck.Get(&Material))
		{
			GMaterialsThatNeedCoordinateCheck.Clear(&Material);
			if (Material.GetPartial<FMaterialBuildData>().HasFlippedCoordinates())
			{
				UE::MaterialBuild::FlipExpressionPositions(Material.GetPartial<FMaterialBuildData>().GetExpressions(), EditorOnly->ExpressionCollection.EditorComments, false, &Material);
			}
			UE::MaterialBuild::FixCommentPositions(EditorOnly->ExpressionCollection.EditorComments);
		}
		else if (GMaterialsThatNeedCommentFix.Get(&Material))
		{
			GMaterialsThatNeedCommentFix.Clear(&Material);
			UE::MaterialBuild::FixCommentPositions(EditorOnly->ExpressionCollection.EditorComments);
		}

		if (GMaterialsThatNeedFeatureLevelSM6Fix.Get(&Material))
		{
			GMaterialsThatNeedFeatureLevelSM6Fix.Clear(&Material);
			if (UE::MaterialBuild::FixFeatureLevelNodesForSM6(EditorOnly->ExpressionCollection.Expressions))
			{
				// Change this guid if you change the conversion logic.
				static constexpr FGuid BackwardsCompatibilityFeatureLevelSM6ConversionGuid(TEXT("FC75DED7-2FB3-463B-B56C-8295871A340C"));
				Material.ReleaseResourcesAndMutateDDCKey(BackwardsCompatibilityFeatureLevelSM6ConversionGuid);
			}
		}

		// Before, refraction was only enabled when the refraction pin was plugged in.
		// Now it is enabled only when not OFF. Otherwise:
		//    - if plugged the pin override the physically based material refraction
		//    - if unplugged the refraction is converted from the material F0.
		if (UE5MainVer < FUE5MainStreamObjectVersion::MaterialRefractionModeNone)
		{
			const bool bRefractionPinPluggedIn = FMaterialBuildEngineFixups::IsRefractionPinPluggedIn(Material, EditorOnly);

			// Update to the new variable, accounting for the old default value.
			Material.RefractionMethod = Material.RefractionMode_DEPRECATED;

			if (!bRefractionPinPluggedIn)
			{
				// The root node refraction pin was not plugged in so set refraction mode as none.
				// We do this for all domains and blending modes (translucent, opaque, etc).
				Material.RefractionMethod = RM_None;

				// Need to mutate since UPROPERTY like bUsesDistortion is changed and shaders need to recompile.
				static constexpr FGuid MaterialRefractionModeOFFConversionGuid(TEXT("094C0316-EA95-4B39-A3FA-CA126A92989B"));
				Material.ReleaseResourcesAndMutateDDCKey(MaterialRefractionModeOFFConversionGuid);
			}
			// else keep the current refraction mode.
		}
	}

	static void UpdateCachedExpressionData(UMaterial& Material)
	{
		//@note FH: temporary preemptive PostLoad until zenloader load ordering improvements
		Material.ConditionalPostLoad();

		TRACE_CPUPROFILER_EVENT_SCOPE(UMaterial::UpdateCachedExpressionData);

		if (Material.bLoadedCachedExpressionData)
		{
			const FMaterialCachedExpressionData& UsedCachedData = Material.GetCachedExpressionData();
			// Try to always use Editor Only Data textures in Editor, if it exists
			if (UsedCachedData.EditorOnlyData->EditorReferencedDefaultTextures.Num() != 0)
			{
				Material.ReferencedDefaultTextures = UsedCachedData.EditorOnlyData->EditorReferencedDefaultTextures;
			}

			// Don't need to rebuild cached data if it was serialized
			return;
		}

		FMaterialCachedExpressionData* LocalCachedExpressionData = new FMaterialCachedExpressionData();

		// Run graph analysis to harvest material information used to select which shader permutations are needed to be generated (e.g. detect what material properties are written to
		// taking under consideration the presence of static switches to select among two input subgraphs).
		LocalCachedExpressionData->AnalyzeMaterial(Material);

		if (LocalCachedExpressionData->bHasMaterialLayers)
		{
			// Set all layers as linked to parent (there is no parent for base UMaterials)
			LocalCachedExpressionData->EditorOnlyData->MaterialLayers.LinkAllLayersToParent();
		}

		LocalCachedExpressionData->Validate(Material);

		if (Substrate::IsSubstrateEnabled())
		{
			FMaterialBuildEngineFixups::UpdateSubstratePropertyConnectedMask(Material.GetEditorOnlyData(), LocalCachedExpressionData);
		}

		// Render commands in flight may still read the data being replaced.
		if (Material.CachedExpressionData)
		{
			WaitForRenderingThreadBeforeReplacingCachedExpressionData();
		}

		Material.CachedExpressionData.Reset(LocalCachedExpressionData);
		Material.GetEditorOnlyData()->CachedExpressionData = LocalCachedExpressionData->EditorOnlyData;
		Material.ReferencedDefaultTextures = Material.CachedExpressionData->EditorOnlyData->EditorReferencedDefaultTextures;

		UE::Materials::GetMaterialHost().NotifyReferencedTextureChanged(&Material);
	}

	static void PostEditChangePropertyInternal(UMaterial& Material, FPropertyChangedEvent& PropertyChangedEvent, FMaterialBuildEngineData::EPostEditChangeEffectOnShaders EffectOnShaders)
	{
	// Native callers can skip PreEditChange. Record cancellation before callbacks can read modified source; preserve duplicate handling below.
	if (PropertyChangedEvent.ChangeType != EPropertyChangeType::Duplicate)
	{
		FMaterialAsyncCacheTracker::Get().CancelForEdit(Material);
	}

	// PreEditChange is not enforced to be called before PostEditChange.
	// CacheResourceShadersForRendering if called will cause a rendering thread race condition with a debug mechanism (bDeletedThroughDeferredCleanup) if there is no flush or
	// FMaterialUpdateContext present.
	FlushRenderingCommands();

	Material.UMaterialInterface::PostEditChangeProperty(PropertyChangedEvent);

	FProperty* PropertyThatChanged = PropertyChangedEvent.Property;

	// Duplicate notifications bypass recompilation below. Finish any remaining pending cache; edits that notified PreEditChange were already cancelled.
	if (PropertyChangedEvent.ChangeType == EPropertyChangeType::Duplicate)
	{
		Material.FinishPendingShaderMaps();
	}

	//Cancel any current compilation jobs that are in flight for this material.
	Material.CancelOutstandingCompilation();

	const UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();

	if (Substrate::IsSubstrateEnabled() && FMaterialBuildEngineFixups::ShouldAllowSubstrateReset(EditorOnly))
	{
		// If a modification is made to the material, revert the auto-conversion version, to mark the material as 'edited'
		const bool bResetConversionVersion = PropertyThatChanged != nullptr || PropertyChangedEvent.ChangeType != EPropertyChangeType::Unspecified;
		if (bResetConversionVersion && EditorOnly)
		{
			Material.GetEditorOnlyData()->ResetSubstrateConversionVersion();
		}

		// Apply Substrate material conversion if needed.
		// For imported materials, the conversion won't happen during the PostLoad() phase. 
		// Usually material importers create material by code, and then calls PostEditChange(), which calls PostEditChangeProperty()
		// This late conversion ensures that imported materials are converted properly with Substrate.
		if (!FMaterialBuildEngineFixups::IsMaterialAlreadyConvertedToSubstrate(&Material, EditorOnly))
		{
			FMaterialBuildEngineFixups::ConvertToSubstrate(Material, false /*bAllowEmptyMaterialUpdate*/, false /*bRequestedByUser*/);
		}
	}

	// Check for distortion in material 
	Material.bUsesDistortion = Material.RefractionMethod != RM_None;

	// If BLEND_TranslucentColoredTransmittance is selected while Substrate is not enabled, force BLEND_Translucent blend mode
	if (!Substrate::IsSubstrateEnabled() && Material.BlendMode == BLEND_TranslucentColoredTransmittance)
	{
		Material.BlendMode = BLEND_Translucent;
	}

	bool bRequiresCompilation = true;
	if( PropertyThatChanged ) 
	{
		// Don't recompile the material if we only changed the PhysMaterial property.
		if (PropertyThatChanged->GetName() == TEXT("PhysMaterial") || PropertyThatChanged->GetName() == TEXT("PhysMaterialMask") || PropertyThatChanged->GetName() == TEXT("PhysicalMaterialMap"))
		{
			bRequiresCompilation = false;
		}
	}

	Material.TranslucencyDirectionalLightingIntensity = FMath::Clamp(Material.TranslucencyDirectionalLightingIntensity, .1f, 10.0f);

	// Don't want to recompile after a duplicate because it's just been done by PostLoad, nor during interactive changes to prevent constant recompilation while spinning properties.
	if( PropertyChangedEvent.ChangeType == EPropertyChangeType::Duplicate || PropertyChangedEvent.ChangeType == EPropertyChangeType::Interactive )
	{
		bRequiresCompilation = false;
	}
	
	if (bRequiresCompilation)
	{
		Material.UpdateCachedExpressionData();

		// When redirecting an object pointer, we trust that the DDC hash will detect the change and that we don't need to force a recompile.
		const bool bRegenerateId = PropertyChangedEvent.ChangeType != EPropertyChangeType::Redirected && EffectOnShaders != FMaterialBuildEngineData::EPostEditChangeEffectOnShaders::DoesNotInvalidate;
		Material.CacheResourceShadersForRendering(bRegenerateId, EMaterialShaderPrecompileMode::None);

		// Ensure that the ReferencedTextureGuids array is up to date.
		if (GIsEditor)
		{
			Material.UpdateLightmassTextureTracking();
		}

		// Ensure that any components with static elements using this material have their render state recreated
		// so changes are propagated to them. The preview material is only applied to the preview mesh component,
		// and that reregister is handled by the material editor.
		if (!Material.bIsPreviewMaterial && !Material.bIsFunctionPreviewMaterial && !Material.bIsMaterialEditorStatsMaterial)
		{
			UE::Materials::GetMaterialHost().RecreateAllRenderStates();
		}
	}

	// The edit is done, unless interactive, so the caches its notifications cancelled can begin again: those of this material if it
	// did not recompile above, and those of its instances.
	if (PropertyChangedEvent.ChangeType != EPropertyChangeType::Interactive)
	{
		FMaterialAsyncCacheTracker::Get().RecacheCancelledFor(Material);
	}

	// needed for UMaterial as it doesn't have the InitResources() override where this is called
	Material.PropagateDataToMaterialProxy();

	// many property changes can require rebuild of graph so always mark as changed
	// not interested in PostEditChange calls though as the graph may have instigated it
	if (PropertyThatChanged && Material.GetPartial<FMaterialGraphData>().MaterialGraph)
	{
		UE::MaterialBuild::GetEngineHost().RebuildMaterialGraph(Material);
	}
	}

	static bool SetMaterialUsageEditor(UMaterial& Material, int32 UsageInt)
	{
		const EMaterialUsage Usage = static_cast<EMaterialUsage>(UsageInt);
		// For materials which do not have their bUsedWith____ correctly set the DefaultMaterial<type> should be used in game
		// Leaving this GIsEditor ensures that in game on PC will not look different than on the Consoles as we will not be compiling shaders on the fly
		//
		// Using FApp::IsGame is not enough, during UWorld::SendAllEndOfFrameUpdates() it returns false even it PIE is running.
		// Ideally, FApp::IsGame should be revisited, but to avoid causing regressions, we also check IsPlayingSessionInEditor.
		const bool bIsGame = FApp::IsGame() || UE::MaterialBuild::GetEngineHost().IsPlayingSessionInEditor();
		if (GIsEditor && !bIsGame && Material.bAutomaticallySetUsageInEditor)
		{
			check(IsInGameThread());
			//Do not warn the user during automation testing
			if (!GIsAutomationTesting)
			{
				UE_LOGF(LogMaterial, Display, "Material %ls needed to set usage flag %ls", *Material.GetPathName(), *Material.GetUsageName(Usage));
			}

			// Scripted graph edits (MaterialEditingLibrary) don't run PostEditChange, so the cached
			// expression data can be stale here — and it feeds the shader map id we're about to compile against.
			Material.UpdateCachedExpressionData();

			// Open a material update context so this material can be modified safely.
			{
				FMaterialUpdateScope UpdateContext(
					// We need to sync with the rendering thread but don't reregister components
					// because SetMaterialUsage may be called during registration!
					EMaterialUpdateOptions::SyncWithRenderingThread
				);
				UpdateContext.AddMaterial(&Material);

				// If the flag is missing in the editor, set it, and recompile shaders.
				Material.SetUsageByFlag(Usage, true);

				// Mutate the Id deterministically per usage, so an unsaved material keeps the same Id in every session
				FGuid UsageTransformationGuid(0x3BD47C08u, 0x91E25AF6u, 0x6A80D13Bu, 0xE49C72D5u);
				UsageTransformationGuid.D ^= static_cast<uint32>(Usage) * 0x9E3779B9u;
				Material.ReleaseResourcesAndMutateDDCKey(UsageTransformationGuid);
				Material.CacheResourceShadersForRendering(false);
			}

			// Mark the package dirty so that hopefully it will be saved with the new usage flag.
			// This is important because the only way an artist can fix an infinite 'compile on load' scenario is by saving with the new usage flag
			if (!Material.MarkPackageDirty())
			{
				FFormatNamedArguments Arguments;
				Arguments.Add(TEXT("Material"), FText::FromString(Material.GetPathName()));
				Arguments.Add(TEXT("Usage"), FText::FromString(*Material.GetUsageName(Usage)));
				TSharedRef<FTokenizedMessage> Message = FMessageLog("MapCheck").Warning()
					->AddToken(FUObjectToken::Create(&Material));

				const UPackage* Package = Material.GetPackage();
				if (Package && Package->bIsCookedForEditor)
				{
					// A cooked package can never be dirtied or saved, so a fix action would do nothing.
					Message->AddToken(FTextToken::Create(FText::Format(LOCTEXT("MapCheck_SetMaterialUsagePrebuilt", "Material {Material} is missing the usage flag {Usage}. This prebuilt asset cannot be edited or saved in this editor, so the flag applies to this session only and the material may not render correctly when run outside the editor."), Arguments)));
				}
				else
				{
					// Dirtying is refused during package load, undo/redo and reload; the fix action lets the user mark the package dirty afterwards.
					Message->AddToken(FTextToken::Create(FText::Format(LOCTEXT("MapCheck_SetMaterialUsage", "Material {Material} was missing the usage flag {Usage}. If the material asset is not re-saved, it may not render correctly when run outside the editor."), Arguments)))
						->AddToken(FActionToken::Create(LOCTEXT("MapCheck_FixMaterialUsage", "Fix"), LOCTEXT("MapCheck_FixMaterialUsage_Desc", "Click to set the usage flag correctly and mark the asset file as needing to be saved."), FOnActionTokenExecuted::CreateUObject(&Material, &UMaterial::FixupMaterialUsageAfterLoad), true));
				}
				FMessageLog("MapCheck").Open(EMessageSeverity::Warning);
			}

			// Notify any open material editors.
			UE::MaterialBuild::GetEngineHost().OnMaterialUsageFlagsChanged(Material, Usage);
			return true;
		}
		else
		{
			const uint32 UsageFlagBit = (1u << Usage);
			if ((Material.UsageFlagWarnings & UsageFlagBit) == 0)
			{
				UE_LOGF(LogMaterial, Warning, "Material %ls missing usage flag %ls! Default Material will be used in game.", *Material.GetPathName(), *Material.GetUsageName(Usage));

				if (Material.bAutomaticallySetUsageInEditor)
				{
					UE_LOGF(LogMaterial, Warning, "     The material will recompile every editor launch until resaved.");
				}

				Material.UsageFlagWarnings |= UsageFlagBit;
			}

			// Return failure if the flag is missing in game, since compiling shaders in game is not supported on some platforms.
			return false;
		}
	}

	static void AllMaterialsCacheResourceShadersForRendering(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders)
	{
		FScopedSlowTask SlowTask(100.f, NSLOCTEXT("Engine", "CacheMaterialShadersMessage", "Caching material shaders"), true);
		if (bUpdateProgressDialog)
		{
			SlowTask.Visibility = ESlowTaskVisibility::ForceVisible;
			SlowTask.MakeDialog();
		}

		TArray<UObject*> MaterialArray;
		GetObjectsOfClass(UMaterial::StaticClass(), MaterialArray, true, RF_ClassDefaultObject, EInternalObjectFlags::None);
		float TaskIncrement = (float)100.0f / MaterialArray.Num();

		// ensure default materials are cached first. Default materials must be available to fallback to during async compile.
		MaterialArray.Sort([](const UObject& L, const UObject& R)
		{
			return ((const UMaterial&)L).IsDefaultMaterial() > ((const UMaterial&)R).IsDefaultMaterial();
		});

		// Default materials are cached completely first, then every other material begins so their translation DDC lookups overlap, and finishes as they complete.
		const EMaterialShaderPrecompileMode PrecompileMode = bCacheAllRemainingShaders ? EMaterialShaderPrecompileMode::Default : EMaterialShaderPrecompileMode::None;

		const int32 NumDefaultMaterials = (int32)Algo::CountIf(MaterialArray, [](const UObject* MaterialObj) { return ((const UMaterial*)MaterialObj)->IsDefaultMaterial(); });

		MaterialTranslation::CacheMaterialsForBulkRecompile(MaterialArray.Num(), NumDefaultMaterials,
			[&MaterialArray, PrecompileMode](int32 MaterialIndex)
			{
				((UMaterial*)MaterialArray[MaterialIndex])->BeginCacheResourceShadersForRendering(false, PrecompileMode);
			},
			[&MaterialArray, &SlowTask, bUpdateProgressDialog, TaskIncrement](int32 MaterialIndex)
			{
				((UMaterial*)MaterialArray[MaterialIndex])->FinishCacheResourceShadersForRendering();

				if (bUpdateProgressDialog)
				{
					SlowTask.EnterProgressFrame(TaskIncrement);
				}
			});
	}
#endif // WITH_EDITOR
};

#if WITH_EDITORONLY_DATA
#if WITH_EDITOR
void FMaterialResource_GatherCustomOutputExpressionsImpl(const FMaterialResource& Resource, TArray<UMaterialExpressionCustomOutput*>& OutCustomOutputs)
{
	FMaterialBuildAccess::GatherCustomOutputExpressions(Resource, OutCustomOutputs);
}

void FMaterialResource_GatherExpressionsForCustomInterpolatorsImpl(const FMaterialResource& Resource, TArray<UMaterialExpression*>& OutExpressions)
{
	FMaterialBuildAccess::GatherExpressionsForCustomInterpolators(Resource, OutExpressions);
}
#endif // WITH_EDITOR

void Material_SerializeEditorOnlyImpl(UMaterial& Material, FArchive& Ar)
{
	FMaterialBuildAccess::SerializeEditorOnly(Material, Ar);
}

void Material_PostLoadEditorOnlyPreImpl(UMaterial& Material)
{
	FMaterialBuildAccess::PostLoadEditorOnlyPre(Material);
}

void Material_PostLoadEditorOnlyExpressionsImpl(UMaterial& Material)
{
	// Ensure expressions have been postloaded before we use them for compiling
	// Any UObjects used by material compilation must be postloaded here
	for (UMaterialExpression* Expression : Material.GetPartial<FMaterialBuildData>().GetExpressions())
	{
		if (Expression)
		{
			Expression->ConditionalPostLoad();
		}
	}
}

bool Material_UpdateLightmassTextureTrackingImpl(UMaterial& Material)
{
	bool bTexturesHaveChanged = false;
	TArray<UTexture*> UsedTextures;
	TArray<FGuid>& ReferencedTextureGuids = Material.GetPartial<FMaterialBuildData>().ReferencedTextureGuids;

	Material.GetUsedTextures(UsedTextures);
	if (UsedTextures.Num() != ReferencedTextureGuids.Num())
	{
		bTexturesHaveChanged = true;
		// Just clear out all the guids and the code below will
		// fill them back in...
		ReferencedTextureGuids.Empty(UsedTextures.Num());
		ReferencedTextureGuids.AddZeroed(UsedTextures.Num());
	}

	for (int32 CheckIdx = 0; CheckIdx < UsedTextures.Num(); CheckIdx++)
	{
		UTexture* Texture = UsedTextures[CheckIdx];
		if (Texture)
		{
			if (ReferencedTextureGuids[CheckIdx] != Texture->GetLightingGuid())
			{
				ReferencedTextureGuids[CheckIdx] = Texture->GetLightingGuid();
				bTexturesHaveChanged = true;
			}
		}
		else
		{
			if (ReferencedTextureGuids[CheckIdx] != FGuid(0, 0, 0, 0))
			{
				ReferencedTextureGuids[CheckIdx] = FGuid(0, 0, 0, 0);
				bTexturesHaveChanged = true;
			}
		}
	}

	return bTexturesHaveChanged;
}

void Material_AppendReferencedTextureGuidsImpl(const UMaterial& Material, TArray<FGuid>& OutGuids)
{
	OutGuids.Append(Material.GetPartial<FMaterialBuildData>().ReferencedTextureGuids);
}

void Material_AddBuildDataReferencedObjectsImpl(UMaterial& Material, FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Material.GetPartial<FMaterialGraphData>().MaterialGraph, &Material);
}

bool Material_IsFrontMaterialConnectedImpl(const UMaterial& Material, bool bCheckRefractionMismatch)
{
#if WITH_EDITOR
	const UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
	if (!EditorOnly)
	{
		return false;
	}
	if (bCheckRefractionMismatch)
	{
		ensureMsgf(!(EditorOnly->Refraction.IsConnected() && !Material.GetCachedExpressionData().IsPropertyConnected(MP_Refraction)),
			TEXT("GetCachedExpressionData() says refraction isn't connected, but GetEditorOnlyData() says it is"));
	}
	return EditorOnly->FrontMaterial.IsConnected();
#else
	return false;
#endif
}

bool Material_IterateDependentFunctionsImpl(const UMaterial& Material, TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate)
{
#if WITH_EDITOR
	// Without the editor a material has no function call or layer expressions to follow
	for (UMaterialExpression* Expression : Material.GetPartial<FMaterialBuildData>().GetExpressions())
	{
		if (UMaterialExpressionMaterialFunctionCall* FunctionCall = Cast<UMaterialExpressionMaterialFunctionCall>(Expression))
		{
			if (!FunctionCall->IterateDependentFunctions(Predicate))
			{
				return false;
			}
		}
		else if (UMaterialExpressionMaterialAttributeLayers* Layers = Cast<UMaterialExpressionMaterialAttributeLayers>(Expression))
		{
			if (!Layers->IterateDependentFunctions(Predicate))
			{
				return false;
			}
		}
	}
#endif // WITH_EDITOR
	return true;
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
int32 FMaterialResource_CompilePropertyAndSetMaterialPropertyImpl(const FMaterialResource& Resource, EMaterialProperty Property, FMaterialCompiler* Compiler, EShaderFrequency OverrideShaderFrequency, bool bUsePreviousFrameTime)
{
	return FMaterialBuildAccess::CompilePropertyAndSetMaterialProperty(Resource, Property, Compiler, OverrideShaderFrequency, bUsePreviousFrameTime);
}

int32 FMaterialResource_CompileCustomAttributeImpl(const FMaterialResource& Resource, const FGuid& AttributeID, FMaterialCompiler* Compiler)
{
	return FMaterialBuildAccess::CompileCustomAttribute(Resource, AttributeID, Compiler);
}

void FMaterialResource_RemoveForcedDynamicStaticSwitchesImpl(const FMaterialResource& Resource, FStaticParameterSet& CompositedStaticParameters, EShaderPlatform Platform)
{
	FMaterialBuildAccess::RemoveForcedDynamicStaticSwitches(Resource, CompositedStaticParameters, Platform);
}

void Material_SerializeEditorImpl(UMaterial& Material, FArchive& Ar)
{
	// CachedExpressionData is moved to UMaterialInterface
	// Actual data will be regenerated on load in editor, so here we just need to handle skipping over any legacy data that might be in the archive
	{
		bool bLocalSavedCachedExpressionData_DEPRECATED = false;
		if (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) >= FUE5MainStreamObjectVersion::MaterialSavedCachedData &&
			Ar.CustomVer(FUE5ReleaseStreamObjectVersion::GUID) < FUE5ReleaseStreamObjectVersion::MaterialInterfaceSavedCachedData)
		{
			Ar << bLocalSavedCachedExpressionData_DEPRECATED;
		}

		if (Ar.IsLoading() && Material.GetPartial<FMaterialBuildData>().bSavedCachedExpressionData_DEPRECATED)
		{
			Material.GetPartial<FMaterialBuildData>().bSavedCachedExpressionData_DEPRECATED = false;
			bLocalSavedCachedExpressionData_DEPRECATED = true;
		}

		if (bLocalSavedCachedExpressionData_DEPRECATED)
		{
			FMaterialCachedExpressionData LocalCachedExpressionData;
			UScriptStruct* Struct = FMaterialCachedExpressionData::StaticStruct();
			Struct->SerializeTaggedProperties(Ar, (uint8*)&LocalCachedExpressionData, Struct, nullptr);
		}
	}

	if (Ar.UEVer() < VER_UE4_FLIP_MATERIAL_COORDS)
	{
		GMaterialsThatNeedExpressionsFlipped.Set(&Material);
	}
	else if (Ar.UEVer() < VER_UE4_FIX_MATERIAL_COORDS)
	{
		GMaterialsThatNeedCoordinateCheck.Set(&Material);
	}
	else if (Ar.UEVer() < VER_UE4_FIX_MATERIAL_COMMENTS)
	{
		GMaterialsThatNeedCommentFix.Set(&Material);
	}

	if (Ar.UEVer() < VER_UE4_ADD_LINEAR_COLOR_SAMPLER)
	{
		GMaterialsThatNeedSamplerFixup.Set(&Material);
	}

	if (Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::RemoveDecalBlendMode)
	{
		if (Material.MaterialDomain == MD_DeferredDecal)
		{
			GMaterialsThatNeedDecalFix.Set(&Material);
		}
	}

	if (Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::MaterialFeatureLevelNodeFixForSM6)
	{
		GMaterialsThatNeedFeatureLevelSM6Fix.Set(&Material);
	}
}

void Material_PostLoadEditorPrePropagateImpl(UMaterial& Material)
{
	FMaterialBuildAccess::PostLoadEditorPrePropagate(Material);
}

void Material_PostLoadEditorPostPropagateImpl(UMaterial& Material)
{
	FMaterialBuildAccess::PostLoadEditorPostPropagate(Material);
}

void Material_PostLoadEditorPostCollectionsImpl(UMaterial& Material)
{
	FMaterialBuildAccess::PostLoadEditorPostCollections(Material);
}

void Material_UpdateCachedExpressionDataImpl(UMaterial& Material)
{
	FMaterialBuildAccess::UpdateCachedExpressionData(Material);
}

bool Material_CanEditChangeImpl(const UMaterial& Material, const FProperty* InProperty)
{
	return FMaterialBuildEngineFixups::CanEditChange(Material, InProperty);
}

void Material_PostEditChangePropertyImpl(UMaterial& Material, FPropertyChangedEvent& PropertyChangedEvent)
{
	FMaterialBuildAccess::PostEditChangePropertyInternal(Material, PropertyChangedEvent, FMaterialBuildEngineData::EPostEditChangeEffectOnShaders::Default);
}

bool Material_GetGroupSortPriorityImpl(const UMaterial& Material, const FString& InGroupName, int32& OutSortPriority)
{
	const UMaterialEditorOnlyData* LocalData = Material.GetEditorOnlyData();
	if (LocalData)
	{
		const FParameterGroupData* ParameterGroupDataElement = LocalData->ParameterGroupData.FindByPredicate([&InGroupName](const FParameterGroupData& DataElement)
		{
			return InGroupName == DataElement.GroupName;
		});
		if (ParameterGroupDataElement != nullptr)
		{
			OutSortPriority = ParameterGroupDataElement->GroupSortPriority;
			return true;
		}
	}
	return false;
}

bool Material_GetTexturesInPropertyChainImpl(UMaterial& Material, EMaterialProperty InProperty, TArray<UTexture*>& OutTextures, TArray<FName>* OutTextureParamNames, FStaticParameterSet* InStaticParameterSet, ERHIFeatureLevel::Type InFeatureLevel, EMaterialQualityLevel::Type InQuality)
{
	TArray<UMaterialExpression*> ChainExpressions;
	if (Material.GetPartial<FMaterialBuildEngineData>().GetExpressionsInPropertyChain(InProperty, ChainExpressions, InStaticParameterSet, InFeatureLevel, InQuality) == true)
	{
		// Extract the texture and texture parameter expressions...
		for (int32 ExpressionIdx = 0; ExpressionIdx < ChainExpressions.Num(); ExpressionIdx++)
		{
			UMaterialExpression* MatExp = ChainExpressions[ExpressionIdx];
			if (MatExp != nullptr)
			{
				// Is it a texture sample or texture parameter sample?
				UMaterialExpressionTextureBase* TextureSampleExp = Cast<UMaterialExpressionTextureBase>(MatExp);
				if (TextureSampleExp != nullptr)
				{
					// Check the default texture...
					if (TextureSampleExp->Texture != nullptr)
					{
						OutTextures.Add(TextureSampleExp->Texture);
					}

					if (OutTextureParamNames != nullptr)
					{
						// If the expression is a parameter, add it's name to the texture names array
						UMaterialExpressionTextureSampleParameter* TextureSampleParamExp = Cast<UMaterialExpressionTextureSampleParameter>(MatExp);
						if (TextureSampleParamExp != nullptr)
						{
							OutTextureParamNames->AddUnique(TextureSampleParamExp->ParameterName);
						}
					}
				}
			}
		}

		return true;
	}

	return false;
}

// The root material inputs compiled with the property default: an inline constant where the property allows one, else
// the connected expression, else the attribute default cast to the input's type.
static int32 CompileRootInputWithDefault(FColorMaterialInput& Input, FMaterialCompiler& Compiler, EMaterialProperty Property)
{
	const bool bValidPropertyForInlineConstant = UE::MaterialTranslatorUtils::IsValidPropertyForInlineConst(Property);

	if (Input.UseConstant && bValidPropertyForInlineConstant)
	{
		// TWOSIDEDFOLIAGE_SUBSURFACECOLOR_HACK
		// For TwoSidedFoliage we default SubsurfaceColor to (0,0,0).
		// When the inline constant is the generic SubsurfaceColor default (1,1,1) then apply the modified default value.
		if (Property == MP_SubsurfaceColor &&
			Compiler.GetCompiledShadingModels().HasShadingModel(MSM_TwoSidedFoliage) &&
			FLinearColor(Input.Constant.R, Input.Constant.G, Input.Constant.B, 0.f) == FLinearColor(FMaterialAttributeDefinitionMap::GetDefaultValue(MP_SubsurfaceColor)))
		{
			return Compiler.Constant3(0.f, 0.f, 0.f);
		}

		return Compiler.Constant3(Input.Constant.R, Input.Constant.G, Input.Constant.B);
	}
	else if (Input.Expression)
	{
		int32 ResultIndex = Input.Compile(&Compiler);
		if (ResultIndex != INDEX_NONE)
		{
			return ResultIndex;
		}
	}

	return Compiler.ForceCast(FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, Property), MCT_Float3);
}

static int32 CompileRootInputWithDefault(FScalarMaterialInput& Input, FMaterialCompiler& Compiler, EMaterialProperty Property)
{
	const bool bValidPropertyForInlineConstant = UE::MaterialTranslatorUtils::IsValidPropertyForInlineConst(Property);

	if (Input.UseConstant && bValidPropertyForInlineConstant)
	{
		return Compiler.Constant(Input.Constant);
	}
	else if (Input.Expression)
	{
		int32 ResultIndex = Input.Compile(&Compiler);
		if (ResultIndex != INDEX_NONE)
		{
			return ResultIndex;
		}
	}

	return Compiler.ForceCast(FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, Property), MCT_Float1);
}

static int32 CompileRootInputWithDefault(FShadingModelMaterialInput& Input, FMaterialCompiler& Compiler, EMaterialProperty Property)
{
	if (Input.Expression)
	{
		int32 ResultIndex = Input.Compile(&Compiler);
		if (ResultIndex != INDEX_NONE)
		{
			return ResultIndex;
		}
	}

	return Compiler.ForceCast(FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, Property), MCT_ShadingModel, MFCF_ExactMatch);
}

static int32 CompileRootInputWithDefault(FSubstrateMaterialInput& Input, FMaterialCompiler& Compiler, EMaterialProperty Property)
{
	if (Input.Expression)
	{
		int32 ResultIndex = Input.Compile(&Compiler);
		if (ResultIndex != INDEX_NONE)
		{
			return ResultIndex;
		}
	}

	return Compiler.ForceCast(FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, Property), MCT_Substrate);
}

static int32 CompileRootInputWithDefault(FVectorMaterialInput& Input, FMaterialCompiler& Compiler, EMaterialProperty Property)
{
	const bool bValidPropertyForInlineConstant = UE::MaterialTranslatorUtils::IsValidPropertyForInlineConst(Property);

	if (Input.UseConstant && bValidPropertyForInlineConstant)
	{
		return Compiler.Constant3(Input.Constant.X, Input.Constant.Y, Input.Constant.Z);
	}
	else if (Input.Expression)
	{
		int32 ResultIndex = Input.Compile(&Compiler);
		if (ResultIndex != INDEX_NONE)
		{
			return ResultIndex;
		}
	}
	return Compiler.ForceCast(FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, Property), MCT_Float3);
}

static int32 CompileRootInputWithDefault(FVector2MaterialInput& Input, FMaterialCompiler& Compiler, EMaterialProperty Property)
{
	const bool bValidPropertyForInlineConstant = UE::MaterialTranslatorUtils::IsValidPropertyForInlineConst(Property);

	if (Input.UseConstant && bValidPropertyForInlineConstant)
	{
		return Compiler.Constant2(Input.Constant.X, Input.Constant.Y);
	}
	else if (Input.Expression)
	{
		int32 ResultIndex = Input.Compile(&Compiler);
		if (ResultIndex != INDEX_NONE)
		{
			return ResultIndex;
		}
	}

	return Compiler.ForceCast(FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, Property), MCT_Float2);
}

int32 Material_CompilePropertyExImpl(UMaterial& Material, FMaterialCompiler* Compiler, const FGuid& AttributeID)
{
	const EMaterialProperty Property = FMaterialAttributeDefinitionMap::GetProperty(AttributeID);
	UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();

	if( Material.bUseMaterialAttributes && MP_DiffuseColor != Property && MP_SpecularColor != Property && MP_FrontMaterial != Property)
	{
		return EditorOnly->MaterialAttributes.CompileWithDefault(Compiler, AttributeID);
	}

	switch (Property)
	{
		case MP_Opacity:				return CompileRootInputWithDefault(EditorOnly->Opacity, *Compiler, Property);
		case MP_OpacityMask:			return CompileRootInputWithDefault(EditorOnly->OpacityMask, *Compiler, Property);
		case MP_Metallic:				return CompileRootInputWithDefault(EditorOnly->Metallic, *Compiler, Property);
		case MP_Specular:				return CompileRootInputWithDefault(EditorOnly->Specular, *Compiler, Property);
		case MP_Roughness:				return CompileRootInputWithDefault(EditorOnly->Roughness, *Compiler, Property);
		case MP_Anisotropy:				return CompileRootInputWithDefault(EditorOnly->Anisotropy, *Compiler, Property);
		case MP_CustomData0:			return CompileRootInputWithDefault(EditorOnly->ClearCoat, *Compiler, Property);
		case MP_CustomData1:			return CompileRootInputWithDefault(EditorOnly->ClearCoatRoughness, *Compiler, Property);
		case MP_AmbientOcclusion:		return CompileRootInputWithDefault(EditorOnly->AmbientOcclusion, *Compiler, Property);
		case MP_Refraction:				return CompileRootInputWithDefault(EditorOnly->Refraction, *Compiler, Property);
		case MP_EmissiveColor:			return CompileRootInputWithDefault(EditorOnly->EmissiveColor, *Compiler, Property);
		case MP_BaseColor:				return CompileRootInputWithDefault(EditorOnly->BaseColor, *Compiler, Property);
		case MP_SubsurfaceColor:		return CompileRootInputWithDefault(EditorOnly->SubsurfaceColor, *Compiler, Property);
		case MP_Tangent:				return CompileRootInputWithDefault(EditorOnly->Tangent, *Compiler, Property);
		case MP_WorldPositionOffset:	return CompileRootInputWithDefault(EditorOnly->WorldPositionOffset, *Compiler, Property);
		case MP_Displacement:			return CompileRootInputWithDefault(EditorOnly->Displacement, *Compiler, Property);
		case MP_PixelDepthOffset:		return CompileRootInputWithDefault(EditorOnly->PixelDepthOffset, *Compiler, Property);
		case MP_ShadingModel:			return CompileRootInputWithDefault(EditorOnly->ShadingModelFromMaterialExpression, *Compiler, Property);
		case MP_SurfaceThickness:		return CompileRootInputWithDefault(EditorOnly->SurfaceThickness, *Compiler, Property);
		case MP_FrontMaterial:			return CompileRootInputWithDefault(EditorOnly->FrontMaterial, *Compiler, Property);

		case MP_Normal:
			// If material is not using tangent space normals, and nothing is connected to the normal pin,
			// instead of setting the normal to the constant use the vertex normal.
			if (!Material.bTangentSpaceNormal && EditorOnly->Normal.UseConstant)
			{
				return Compiler->VertexNormal();
			}
			return CompileRootInputWithDefault(EditorOnly->Normal, *Compiler, Property);

		default:
			if (Property >= MP_CustomizedUVs0 && Property <= MP_CustomizedUVs7)
			{
				const int32 TextureCoordinateIndex = Property - MP_CustomizedUVs0;

				if (TextureCoordinateIndex < Material.NumCustomizedUVs && EditorOnly->CustomizedUVs[TextureCoordinateIndex].Expression)
				{
					return CompileRootInputWithDefault(EditorOnly->CustomizedUVs[TextureCoordinateIndex], *Compiler, Property);
				}
				else
				{
					// The user did not customize this UV, pass through the vertex texture coordinates
					return Compiler->TextureCoordinate(TextureCoordinateIndex, false, false);
				}
			}
		
	}

	check(0);
	return INDEX_NONE;
}

bool Material_ShouldForcePlanePreviewImpl(UMaterial& Material)
{
	return FMaterialBuildEngineFixups::ShouldForcePlanePreview(Material);
}

bool Material_SetMaterialUsageEditorImpl(UMaterial& Material, int32 Usage)
{
	return FMaterialBuildAccess::SetMaterialUsageEditor(Material, Usage);
}

uint64 Material_GetForceRecompileTextureIdsHashImpl(const UMaterial& Material)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UMaterial::GetForceRecompileTextureIdsHash);
	if (!GTextureStateInShaderMapHash)
	{
		return 0;
	}

	uint64 ForceRecompileTexturesHash = 0;
	const TArray<TObjectPtr<UMaterialExpression>> Expressions = Material.GetPartial<FMaterialBuildData>().GetAllExpressions();
	for (const UMaterialExpression* MaterialExpression : Expressions)
	{
		if (!MaterialExpression)
		{
			continue;
		}

		const uint64 ExpressionForceRecompileTextureHashes = MaterialExpression->GetTexturesForceMaterialRecompileHash();
		ForceRecompileTexturesHash += ExpressionForceRecompileTextureHashes;
	}

	return ForceRecompileTexturesHash;
}

void Material_AllMaterialsCacheResourceShadersForRenderingImpl(bool bUpdateProgressDialog, bool bCacheAllRemainingShaders)
{
	FMaterialBuildAccess::AllMaterialsCacheResourceShadersForRendering(bUpdateProgressDialog, bCacheAllRemainingShaders);
}

void Material_PreSaveEditorImpl(UMaterial& Material, FObjectPreSaveContext ObjectSaveContext)
{
	// Saves the shader map derived data (e.g. Lightmass texture GUIDs), which is deferred while the shader map is pending.
	Material.FinishPendingShaderMaps();
	// Even where FinishPendingShaderMaps defers by design (inside a completion or recache), saving would persist stale data.
	FMaterialAsyncCacheTracker::Get().CheckFinished(Material, TEXT("PreSave"));
}

void Material_RebuildShadingModelFieldImpl(UMaterial& Material)
{
	Material.GetPartial<FMaterialBuildEngineData>().RebuildShadingModelField();
}
#endif // WITH_EDITOR

} // namespace UE::Materials::Private

#if WITH_EDITOR
void FMaterialBuildEngineData::PostEditChangePropertyInternal(FPropertyChangedEvent& PropertyChangedEvent, EPostEditChangeEffectOnShaders EffectOnShaders)
{
	UE::Materials::Private::FMaterialBuildAccess::PostEditChangePropertyInternal(GetOwner(), PropertyChangedEvent, EffectOnShaders);
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
