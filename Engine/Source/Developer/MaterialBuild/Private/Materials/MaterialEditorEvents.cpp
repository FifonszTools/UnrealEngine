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
#include "Materials/MaterialExpressionCloudLayer.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureOutput.h"
#include "Materials/MaterialExpressionTextureBase.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialInput.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialOutput.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInterfaceExtension.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialShared.h"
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

// The function that converts diffuse and specular color inputs, loaded and rooted by the first material that needs it.
static UMaterialFunction* GConvertFromDiffSpecMaterialFunction = nullptr;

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

	// Only inputs from Break Material Attributes expressions need reordering.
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

void FMaterialEditorEvents::BackwardsCompatibilityInputConversion()
{
	UMaterial& Material = GetOwner();
	if( Material.ShadingModel != MSM_Unlit )
	{
		FMaterialLegacyBuildData& LegacyData = Material.GetPartial<FMaterialLegacyBuildData>();
		UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
		bool bIsDS = LegacyData.DiffuseColor_DEPRECATED.IsConnected() || LegacyData.SpecularColor_DEPRECATED.IsConnected();
		bool bIsBMS = EditorOnly->BaseColor.IsConnected() || EditorOnly->Metallic.IsConnected() || EditorOnly->Specular.IsConnected();

		if( bIsDS && !bIsBMS )
		{
			if (!GConvertFromDiffSpecMaterialFunction)
			{
				GConvertFromDiffSpecMaterialFunction = LoadObject< UMaterialFunction >(nullptr, TEXT("/Engine/Functions/Engine_MaterialFunctions01/Shading/ConvertFromDiffSpec.ConvertFromDiffSpec"), nullptr, LOAD_None, nullptr);
				checkf(GConvertFromDiffSpecMaterialFunction, TEXT("Cannot load ConvertFromDiffSpec"));
				GConvertFromDiffSpecMaterialFunction->AddToRoot();
				check(!GConvertFromDiffSpecMaterialFunction->HasAnyFlags(RF_NeedLoad | RF_NeedPostLoad));
			}

			check( GConvertFromDiffSpecMaterialFunction );

			UMaterialExpressionMaterialFunctionCall* FunctionExpression = NewObject<UMaterialExpressionMaterialFunctionCall>(&Material);
			EditorOnly->ExpressionCollection.Expressions.Add( FunctionExpression );

			FunctionExpression->MaterialExpressionEditorX += 200;

			FunctionExpression->MaterialFunction = GConvertFromDiffSpecMaterialFunction;
			FunctionExpression->UpdateFromFunctionResource();

			if( LegacyData.DiffuseColor_DEPRECATED.IsConnected() )
			{
				FunctionExpression->GetInput(0)->Connect( LegacyData.DiffuseColor_DEPRECATED.OutputIndex, LegacyData.DiffuseColor_DEPRECATED.Expression );
			}

			if( LegacyData.SpecularColor_DEPRECATED.IsConnected() )
			{
				FunctionExpression->GetInput(1)->Connect( LegacyData.SpecularColor_DEPRECATED.OutputIndex, LegacyData.SpecularColor_DEPRECATED.Expression );
			}

			EditorOnly->BaseColor.Connect( 0, FunctionExpression );
			EditorOnly->Metallic.Connect( 1, FunctionExpression );
			EditorOnly->Specular.Connect( 2, FunctionExpression );
		}
	}
}

void FMaterialEditorEvents::BackwardsCompatibilityVirtualTextureOutputConversion()
{
	UMaterial& Material = GetOwner();

	// Remove MD_RuntimeVirtualTexture support and replace with an explicit UMaterialExpressionRuntimeVirtualTextureOutput.
	if (Material.MaterialDomain == MD_RuntimeVirtualTexture)
	{
		// Change this guid if you change the conversion code below
		static constexpr FGuid BackwardsCompatibilityVirtualTextureOutputConversionGuid(TEXT("BABD7074-001F-4FC2-BDE5-3A0C436F4414"));

		UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();

		Material.MaterialDomain = MD_Surface;

		if (!Material.bUseMaterialAttributes)
		{
			const FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();
			// Create a new UMaterialExpressionRuntimeVirtualTextureOutput node and route the old material attribute output to it.
			UMaterialExpressionRuntimeVirtualTextureOutput* OutputExpression = NewObject<UMaterialExpressionRuntimeVirtualTextureOutput>(&Material);
			EditorOnly->ExpressionCollection.Expressions.Add(OutputExpression);

			OutputExpression->MaterialExpressionEditorX = BuildData.EditorX;
			OutputExpression->MaterialExpressionEditorY = BuildData.EditorY - 300;

			if (EditorOnly->BaseColor.IsConnected())
			{
				OutputExpression->GetInput(0)->Connect(EditorOnly->BaseColor.OutputIndex, EditorOnly->BaseColor.Expression);
			}
			if (EditorOnly->Specular.IsConnected())
			{
				OutputExpression->GetInput(1)->Connect(EditorOnly->Specular.OutputIndex, EditorOnly->Specular.Expression);
			}
			if (EditorOnly->Roughness.IsConnected())
			{
				OutputExpression->GetInput(2)->Connect(EditorOnly->Roughness.OutputIndex, EditorOnly->Roughness.Expression);
			}
			if (EditorOnly->Normal.IsConnected())
			{
				if (Material.bTangentSpaceNormal)
				{
					OutputExpression->GetInput(3)->Connect(EditorOnly->Normal.OutputIndex, EditorOnly->Normal.Expression);
				}
				else
				{
					// Apply the tangent space to world transform that would be applied in the material output.
					UMaterialExpressionTransform* TransformExpression = NewObject<UMaterialExpressionTransform>(&Material);
					EditorOnly->ExpressionCollection.Expressions.Add(TransformExpression);

					TransformExpression->MaterialExpressionEditorX = BuildData.EditorX - 300;
					TransformExpression->MaterialExpressionEditorY = BuildData.EditorY - 300;
					TransformExpression->TransformSourceType = TRANSFORMSOURCE_Tangent;
					TransformExpression->TransformType = TRANSFORM_World;
					TransformExpression->Input.Connect(EditorOnly->Normal.OutputIndex, EditorOnly->Normal.Expression);

					OutputExpression->GetInput(3)->Connect(0, TransformExpression);
				}
			}
			if (EditorOnly->Opacity.IsConnected())
			{
				OutputExpression->GetInput(5)->Connect(EditorOnly->Opacity.OutputIndex, EditorOnly->Opacity.Expression);
			}

			if (!IsOpaqueBlendMode(Material.BlendMode))
			{
				// Full alpha blend modes were mostly/always used with MD_RuntimeVirtualTexture to allow pin connections.
				// But we will assume the intention for any associated MD_Surface output is opaque or alpha mask and force convert here.
				if (EditorOnly->Opacity.IsConnected())
				{
					EditorOnly->OpacityMask.Connect(EditorOnly->Opacity.OutputIndex, EditorOnly->Opacity.Expression);
					EditorOnly->Opacity.Expression = nullptr;
				}
				Material.BlendMode = EditorOnly->OpacityMask.IsConnected() ? BLEND_Masked : BLEND_Opaque;
				Material.bCanMaskedBeAssumedOpaque = !EditorOnly->OpacityMask.Expression && !(EditorOnly->OpacityMask.UseConstant && EditorOnly->OpacityMask.Constant < 0.999f);
			}
		}

		// Recompile after changes with a guid representing the conversion applied here.
		Material.ReleaseResourcesAndMutateDDCKey(BackwardsCompatibilityVirtualTextureOutputConversionGuid);
	}
}

void FMaterialEditorEvents::BackwardsCompatibilityDecalConversion()
{
	UMaterial& Material = GetOwner();

	// Change this guid if you change the conversion code below
	static constexpr FGuid BackwardsCompatibilityDecalConversionGuid(TEXT("352069F8-1B8C-406A-9B88-6946BCDF2C10"));

	UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();

	// Move stain and alpha composite setting into material blend mode.
	if (Material.DecalBlendMode == DBM_AlphaComposite)
	{
		Material.BlendMode = BLEND_AlphaComposite;
	}
	else if (Material.DecalBlendMode == DBM_Stain)
	{
		Material.BlendMode = BLEND_Modulate;
	}
	else
	{
		Material.BlendMode = BLEND_Translucent;
	}

	// Disconnect outputs according to old DBuffer blend mode.
	if (Material.DecalBlendMode == DBM_DBuffer_Normal || Material.DecalBlendMode == DBM_DBuffer_Roughness || Material.DecalBlendMode == DBM_DBuffer_NormalRoughness)
	{
		EditorOnly->BaseColor.Expression = nullptr;
	}
	if (Material.DecalBlendMode == DBM_DBuffer_Color || Material.DecalBlendMode == DBM_DBuffer_Roughness || Material.DecalBlendMode == DBM_DBuffer_ColorRoughness || Material.DecalBlendMode == DBM_AlphaComposite)
	{
		EditorOnly->Normal.Expression = nullptr;
	}
	if (Material.DecalBlendMode == DBM_DBuffer_Color || Material.DecalBlendMode == DBM_DBuffer_Normal || Material.DecalBlendMode == DBM_DBuffer_ColorNormal)
	{
		EditorOnly->Roughness.Expression = EditorOnly->Specular.Expression = EditorOnly->Metallic.Expression = nullptr;
	}

	// Previously translucent decals used default values in all unconnected attributes (except for normal).
	// For backwards compatibility we connect those attributes with defaults.
	if (Material.DecalBlendMode == DBM_Translucent || Material.DecalBlendMode == DBM_AlphaComposite || Material.DecalBlendMode == DBM_Stain)
	{
		const FMaterialBuildData& BuildData = Material.GetPartial<FMaterialBuildData>();
		if (!EditorOnly->BaseColor.IsConnected() || !EditorOnly->Metallic.IsConnected())
		{
			UMaterialExpressionConstant* Expression = NewObject<UMaterialExpressionConstant>(&Material);
			EditorOnly->ExpressionCollection.Expressions.Add(Expression);

			Expression->MaterialExpressionEditorX = BuildData.EditorX - 100;
			Expression->MaterialExpressionEditorY = BuildData.EditorY - 120;
			Expression->R = 0.f;

			if (!EditorOnly->BaseColor.IsConnected())
			{
				EditorOnly->BaseColor.Connect(0, Expression);
			}
			if (!EditorOnly->Metallic.IsConnected())
			{
				EditorOnly->Metallic.Connect(0, Expression);
			}
		}

		if (!EditorOnly->Roughness.IsConnected() || !EditorOnly->Specular.IsConnected())
		{
			UMaterialExpressionConstant* Expression = NewObject<UMaterialExpressionConstant>(&Material);
			EditorOnly->ExpressionCollection.Expressions.Add(Expression);

			Expression->MaterialExpressionEditorX = BuildData.EditorX - 100;
			Expression->MaterialExpressionEditorY = BuildData.EditorY - 60;
			Expression->R = .5f;

			if (!EditorOnly->Roughness.IsConnected())
			{
				EditorOnly->Roughness.Connect(0, Expression);
			}
			if (!EditorOnly->Specular.IsConnected())
			{
				EditorOnly->Specular.Connect(0, Expression);
			}
		}
	}

	// Recompile after changes with a guid representing the conversion applied here.
	Material.ReleaseResourcesAndMutateDDCKey(BackwardsCompatibilityDecalConversionGuid);
}

void FMaterialEditorEvents::UpdateUsedWithVolumetricCloud(int32 UE5MainVer, TFunctionRef<void(TFunctionRef<bool(UMaterialExpression*)>)> ForEachExpression)
{
	UMaterial& Material = GetOwner();
	if (Material.MaterialDomain == MD_Volume && UE5MainVer < FUE5MainStreamObjectVersion::MaterialHasIsUsedWithVolumetricCloudFlag)
	{
		bool bHasCloudExpression = false;
		ForEachExpression([&bHasCloudExpression](UMaterialExpression* Expression)
		{
			bHasCloudExpression = Expression && (Expression->IsA<UMaterialExpressionCloudSampleAttribute>()
				|| Expression->IsA<UMaterialExpressionVolumetricAdvancedMaterialOutput>()
				|| Expression->IsA<UMaterialExpressionVolumetricAdvancedMaterialInput>());
			return !bHasCloudExpression;
		});

		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		Material.bUsedWithVolumetricCloud = bHasCloudExpression;
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
		if (bHasCloudExpression)
		{
			static constexpr FGuid BackwardsCompatibilityUsedWithVolumetricCloudConversionGuid(TEXT("6F6336BF-D377-4FA5-9887-A7457BE6DE92"));
			Material.ReleaseResourcesAndMutateDDCKey(BackwardsCompatibilityUsedWithVolumetricCloudConversionGuid);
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
	BackwardsCompatibilityInputConversion();
	BackwardsCompatibilityVirtualTextureOutputConversion();
	if (bNeedsDecalFix)
	{
		BackwardsCompatibilityDecalConversion();
	}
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
