// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialEditorEvents.h"

#include "Logging/MessageLog.h"
#include "Logging/TokenizedMessage.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/MaterialCachedDataAnalysis.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionTextureBase.h"
#include "Materials/MaterialInterfaceExtension.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "ShaderCompilerCore.h"
#include "UObject/FortniteReleaseBranchCustomObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/RenderingObjectVersion.h"
#include "UObject/SavePackage.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "UObject/UE5ReleaseStreamObjectVersion.h"
#include "UObject/UObjectAnnotation.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialEditorEvents)

#if WITH_EDITOR

#define LOCTEXT_NAMESPACE "Material"

// Load fixups that a material's archive versions call for, recorded in SerializeEditor and applied in PostLoad.
static FUObjectAnnotationSparseBool GMaterialsThatNeedSamplerFixup;
static FUObjectAnnotationSparseBool GMaterialsThatNeedExpressionsFlipped;
static FUObjectAnnotationSparseBool GMaterialsThatNeedCoordinateCheck;
static FUObjectAnnotationSparseBool GMaterialsThatNeedCommentFix;
static FUObjectAnnotationSparseBool GMaterialsThatNeedDecalFix;
static FUObjectAnnotationSparseBool GMaterialsThatNeedFeatureLevelSM6Fix;

namespace UE::MaterialBuild::Private
{
	template<typename InputType>
	static void MoveExpressionInput(InputType& Src, InputType& OutDst)
	{
		if (Src.IsConnected() || Src.IsConstant())
		{
			OutDst = MoveTemp(Src);
		}
	}

	// Lets the function calls of a cooked material relink their inputs and outputs, which its saved cached expression data doesn't cover.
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

	/**
	 * 'Use Half Precision' did nothing on mobile while r.Mobile.FloatPrecisionMode=2. Materials saved before the fix that
	 * chose it go back to Default, so their generated code, performance and look stay as they were; the map check offers
	 * to save the change.
	 */
	static void RevertLegacyHalfPrecision(UMaterial& Material)
	{
		if (Material.FloatPrecisionMode != EMaterialFloatPrecisionMode::MFPM_Half
			|| Material.GetLinkerCustomVersion(FFortniteReleaseBranchCustomObjectVersion::GUID) >= FFortniteReleaseBranchCustomObjectVersion::MaterialHalfPrecisionFixup
			|| UE::ShaderCompiler::GetDefaultShaderFloatPrecisionOverride(GetFeatureLevelShaderPlatform(ERHIFeatureLevel::ES3_1)) != UE::ShaderCompiler::EShaderFloatPrecisionOverride::Full)
		{
			return;
		}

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

void FMaterialEditorEvents::SerializeEditor(FArchive& Ar)
{
	UMaterial& Material = GetOwner();

	// CachedExpressionData is moved to UMaterialInterface
	// Actual data will be regenerated on load in editor, so here we just need to handle skipping over any legacy data that might be in the archive
	{
		bool bLocalSavedCachedExpressionData_DEPRECATED = false;
		if (Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) >= FUE5MainStreamObjectVersion::MaterialSavedCachedData &&
			Ar.CustomVer(FUE5ReleaseStreamObjectVersion::GUID) < FUE5ReleaseStreamObjectVersion::MaterialInterfaceSavedCachedData)
		{
			Ar << bLocalSavedCachedExpressionData_DEPRECATED;
		}

		FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();
		if (Ar.IsLoading() && BuildData.bSavedCachedExpressionData_DEPRECATED)
		{
			BuildData.bSavedCachedExpressionData_DEPRECATED = false;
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

void FMaterialEditorEvents::SerializeEditorOnly(FArchive& Ar)
{
	UMaterial& Material = GetOwner();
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
}

void FMaterialEditorEvents::PostLoadEditorOnlyPre()
{
	using UE::MaterialBuild::Private::MoveExpressionInput;

	UMaterial& Material = GetOwner();
	const int32 UE5MainVer = Material.GetLinkerCustomVersion(FUE5MainStreamObjectVersion::GUID);

	UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
	check(EditorOnly != nullptr);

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

	// Only inputs from Break Material Attributes expressions need reordering, and that expression class is Engine's.
	UE::MaterialBuild::GetEngineHost().ReorderMaterialAttributeInputs(Material);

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

	// Can't use new material compilation validations on existing materials.
	Material.bRelaxRuntimeVirtualTextureRestrictionsForOldContent = (UE5MainVer < FUE5MainStreamObjectVersion::RuntimeVirtualTextureMaterialValidation);
}

void FMaterialEditorEvents::PostLoadEditorOnlyExpressions()
{
	// Ensure expressions have been postloaded before we use them for compiling
	// Any UObjects used by material compilation must be postloaded here
	for (UMaterialExpression* Expression : GetOwner().GetPartial<FMaterialBuildData>().GetExpressions())
	{
		if (Expression)
		{
			Expression->ConditionalPostLoad();
		}
	}
}

void FMaterialEditorEvents::PostLoadEditorPrePropagate()
{
	UMaterial& Material = GetOwner();
	UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
	check(EditorOnly != nullptr);
	FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();

	// Clean up any removed material expression classes. If running in editor, also release resources and mutate DDC key.
	if (const int32 NumDropped = EditorOnly->ExpressionCollection.Expressions.Remove(nullptr))
	{
		UE::MaterialBuild::LogDroppedMaterialExpressions(&Material, NumDropped);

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

	const bool bNeedsDecalFix = GMaterialsThatNeedDecalFix.Get(&Material);
	if (bNeedsDecalFix)
	{
		GMaterialsThatNeedDecalFix.Clear(&Material);
	}
	UE::MaterialBuild::GetEngineHost().ApplyLegacyPostLoadFixups(Material, bNeedsDecalFix);
	if (GMaterialsThatNeedSamplerFixup.Get(&Material))
	{
		GMaterialsThatNeedSamplerFixup.Clear(&Material);
		for (UMaterialExpression* Expression : BuildData.GetExpressions())
		{
			if (UMaterialExpressionTextureBase* TextureExpression = Cast<UMaterialExpressionTextureBase>(Expression))
			{
				TextureExpression->FixLegacySamplerType();
			}
		}
	}

	// Capture whether this material arrived with the legacy assume opaque flag set. The virtual texture output conversion above
	// can set it, and the sampler fixup doesn't read it.
	BuildData.bCanMaskedBeAssumedOpaqueWasSet = Material.bCanMaskedBeAssumedOpaque;
}

void FMaterialEditorEvents::PostLoadEditorPostPropagate()
{
	UMaterial& Material = GetOwner();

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
		// cooked materials will need to update their expressions, but not their cached expression data.
		UE::MaterialBuild::Private::UpdateTransientExpressionData(Material);
	}

	UE::MaterialBuild::GetEngineHost().ApplyPostPropagateFixups(Material);

	// Avoid running the following checks when running cooks
	if (!IsRunningCookCommandlet())
	{
		UE::MaterialBuild::Private::RevertLegacyHalfPrecision(Material);
	}
}

void FMaterialEditorEvents::PostLoadEditorPostCollections()
{
	UMaterial& Material = GetOwner();
	const int32 UE5MainVer = Material.GetLinkerCustomVersion(FUE5MainStreamObjectVersion::GUID);
	UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
	check(EditorOnly != nullptr);
	FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();

	if (GMaterialsThatNeedExpressionsFlipped.Get(&Material))
	{
		GMaterialsThatNeedExpressionsFlipped.Clear(&Material);
		UE::MaterialBuild::FlipExpressionPositions(BuildData.GetExpressions(), EditorOnly->ExpressionCollection.EditorComments, true, &Material);
	}
	else if (GMaterialsThatNeedCoordinateCheck.Get(&Material))
	{
		GMaterialsThatNeedCoordinateCheck.Clear(&Material);
		if (BuildData.HasFlippedCoordinates())
		{
			UE::MaterialBuild::FlipExpressionPositions(BuildData.GetExpressions(), EditorOnly->ExpressionCollection.EditorComments, false, &Material);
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
		if (UE::MaterialBuild::GetEngineHost().FixFeatureLevelNodesForSM6(EditorOnly->ExpressionCollection.Expressions))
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
		const bool bRefractionPinPluggedIn = UE::MaterialBuild::GetEngineHost().IsRefractionPinPluggedIn(Material);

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

void FMaterialEditorEvents::UpdateCachedExpressionData()
{
	UMaterial& Material = GetOwner();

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
	UE::MaterialBuild::AnalyzeMaterialGraphCachedExpressionData(*LocalCachedExpressionData, Material, nullptr);

	if (LocalCachedExpressionData->bHasMaterialLayers)
	{
		// Set all layers as linked to parent (there is no parent for base UMaterials)
		LocalCachedExpressionData->EditorOnlyData->MaterialLayers.LinkAllLayersToParent();
	}

	UE::MaterialBuild::ValidateMaterialCachedExpressionData(*LocalCachedExpressionData, Material);

	if (Substrate::IsSubstrateEnabled())
	{
		UE::MaterialBuild::GetEngineHost().UpdateSubstratePropertyConnectedMask(*Material.GetEditorOnlyData(), *LocalCachedExpressionData);
	}

	// Render commands in flight may still read the data being replaced.
	if (Material.CachedExpressionData)
	{
		UE::MaterialBuild::Private::WaitForRenderingThreadBeforeReplacingCachedExpressionData();
	}

	Material.CachedExpressionData.Reset(LocalCachedExpressionData);
	Material.GetEditorOnlyData()->CachedExpressionData = LocalCachedExpressionData->EditorOnlyData;
	Material.ReferencedDefaultTextures = Material.CachedExpressionData->EditorOnlyData->EditorReferencedDefaultTextures;

	Material.GetPartial<FMaterialInterfaceExtension>().OnEditorReferencedTexturesChanged();
}

void FMaterialEditorEvents::AnalyzeCachedExpressionData(FMaterialCachedExpressionData& CachedData, const FMaterialLayersFunctions* LayersOverrides)
{
	UE::MaterialBuild::AnalyzeMaterialGraphCachedExpressionData(CachedData, GetOwner(), LayersOverrides);
}

void FMaterialEditorEvents::ValidateCachedExpressionData(FMaterialCachedExpressionData& CachedData)
{
	UE::MaterialBuild::ValidateMaterialCachedExpressionData(CachedData, GetOwner());
}

void FMaterialEditorEvents::AppendReferencedTextureGuids(TArray<FGuid>& OutGuids) const
{
	OutGuids.Append(GetOwner().GetPartial<FMaterialBuildData>().ReferencedTextureGuids);
}

uint64 FMaterialEditorEvents::GetForceRecompileTextureIdsHash() const
{
	return GetOwner().GetPartial<FMaterialBuildData>().GetForceRecompileTextureIdsHash();
}

void FMaterialEditorEvents::RemoveForcedDynamicStaticSwitches(FStaticParameterSet& InOutParameters, EShaderPlatform ShaderPlatform) const
{
	GetOwner().GetPartial<FMaterialBuildData>().RemoveForcedDynamicStaticSwitches(InOutParameters, ShaderPlatform);
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_EDITOR
