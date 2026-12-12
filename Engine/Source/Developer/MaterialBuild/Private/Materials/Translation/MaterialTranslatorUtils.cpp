// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/MaterialTranslatorUtils.h"

#if WITH_EDITOR

#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/Texture.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildUtils.h"
#include "Materials/MaterialExpression.h"
#include "Misc/AsciiSet.h"
#include "RenderUtils.h"
#include "RHIShaderFormatDefinitions.inl"
#include "SubstrateDefinitions.h"

static int32 GLWCEnabled = 1;
static FAutoConsoleVariableRef CVarLWCEnabled(
	TEXT("r.MaterialEditor.LWCEnabled"),
	GLWCEnabled,
	TEXT("Enable generation of LWC values in materials. If disabled, materials will perform all operations at float-precision")
);

namespace UE::MaterialTranslatorUtils
{

const TCHAR* GetVTAddressMode(TextureAddress Address)
{
	switch (Address)
	{
		case TA_Wrap: return TEXT("VTADDRESSMODE_WRAP");
		case TA_Clamp: return TEXT("VTADDRESSMODE_CLAMP");
		case TA_Mirror: return TEXT("VTADDRESSMODE_MIRROR");
		default: checkNoEntry(); return nullptr;
	}
}

void GetTextureAddressForSamplerSource(const UTexture* InTexture, ESamplerSourceMode InSamplerSource, TextureAddress& OutStaticAddressX, TextureAddress& OutStaticAddressY, TextureAddress& OutStaticAddressZ)
{
	UE::MaterialBuild::GetTextureAddressForSamplerSource(InTexture, InSamplerSource, OutStaticAddressX, OutStaticAddressY, OutStaticAddressZ);
}

bool IsLWCEnabled()
{
	return GLWCEnabled != 0;
}

int32 GetLWCTruncateMode()
{
	return UE::MaterialBuild::GetLWCTruncateMode();
}

EMaterialCommonBasis GetMaterialCommonBasis(EMaterialVectorCoordTransformSource X)
{
	static const EMaterialCommonBasis ConversionTable[] = {
		MCB_Tangent,					// TRANSFORMSOURCE_Tangent
		MCB_Local,						// TRANSFORMSOURCE_Local
		MCB_World,						// TRANSFORMSOURCE_World
		MCB_View,						// TRANSFORMSOURCE_View
		MCB_Camera,						// TRANSFORMSOURCE_Camera
		MCB_MeshParticle,				// TRANSFORMSOURCE_Particle
		MCB_Instance,					// TRANSFORMSOURCE_Instance
	};
	static_assert(
		EMaterialVectorCoordTransformSource::TRANSFORMSOURCE_MAX == UE_ARRAY_COUNT(ConversionTable),
		"Mapping of enum EMaterialVectorCoordTransformSource to EMaterialCommonBasis is out of sync; ConversionTable[] array needs to be updated!");
	return ConversionTable[X];
}

EMaterialCommonBasis GetMaterialCommonBasis(EMaterialVectorCoordTransform X)
{
	static const EMaterialCommonBasis ConversionTable[] = {
		MCB_Tangent,					// TRANSFORM_Tangent
		MCB_Local,						// TRANSFORM_Local
		MCB_World,						// TRANSFORM_World
		MCB_View,						// TRANSFORM_View
		MCB_Camera,						// TRANSFORM_Camera
		MCB_MeshParticle,				// TRANSFORM_Particle
		MCB_Instance,					// TRANSFORM_Instance
	};
	static_assert(
		EMaterialVectorCoordTransform::TRANSFORM_MAX == UE_ARRAY_COUNT(ConversionTable),
		"Mapping of enum EMaterialVectorCoordTransform to EMaterialCommonBasis is out of sync; ConversionTable[] array needs to be updated!");
	return ConversionTable[X];
}

EMaterialCommonBasis GetMaterialCommonBasis(EMaterialPositionTransformSource X)
{
	static const EMaterialCommonBasis ConversionTable[] = {
		MCB_Local,						// TRANSFORMPOSSOURCE_Local
		MCB_World,						// TRANSFORMPOSSOURCE_World
		MCB_PeriodicWorld,				// TRANSFORMPOSSOURCE_PeriodicWorld
		MCB_TranslatedWorld,			// TRANSFORMPOSSOURCE_TranslatedWorld
		MCB_FirstPerson,				// TRANSFORMPOSSOURCE_FirstPersonTranslatedWorld
		MCB_View,						// TRANSFORMPOSSOURCE_View
		MCB_Camera,						// TRANSFORMPOSSOURCE_Camera
		MCB_MeshParticle,				// TRANSFORMPOSSOURCE_Particle
		MCB_Instance,					// TRANSFORMPOSSOURCE_Instance
	};
	static_assert(
		EMaterialPositionTransformSource::TRANSFORMPOSSOURCE_MAX == UE_ARRAY_COUNT(ConversionTable),
		"Mapping of enum EMaterialPositionTransformSource to EMaterialCommonBasis is out of sync; ConversionTable[] array needs to be updated!");
	return ConversionTable[X];
}

bool IsFloatPowerOfTwo(float InValue)
{
	return ((*reinterpret_cast<int*>(&InValue)) & 0x007FFFFF) == 0; // zero mantisse
}

} // namespace UE::MaterialTranslatorUtils


namespace UE::MaterialTranslatorUtils
{

FString GenerateUserSceneTextureRemapHLSLDefines(const FMaterialCompilationOutput& CompilationOutput)
{
	if (CompilationOutput.UserSceneTextureInputs.IsEmpty())
	{
		return TEXT("");
	}

	FString UserSceneTextureEnumRemap;
	FString UserSceneTextureNameRemap;
	int32 PostProcessIndex = 0;
	for (int32 UserIndex = 0; UserIndex < CompilationOutput.UserSceneTextureInputs.Num();)
	{
		if (PostProcessIndex >= (int32)UE::Materials::MaxPostProcessMaterialInputs)
		{
			// If we run out of slots, go ahead and generate something that will still compile -- this should be detected and fail earlier.
			UserSceneTextureEnumRemap.Appendf(TEXT("#define PPI_UserSceneTexture%d -1\n"), UserIndex);
			UserIndex++;
		}
		else if (CompilationOutput.IsSceneTextureUsed((ESceneTextureId)(PPI_PostProcessInput0 + PostProcessIndex)))
		{
			// This slot is used by a SceneTexture node somewhere else in the material, skip over it
			PostProcessIndex++;
		}
		else
		{
			UserSceneTextureEnumRemap.Appendf(TEXT("#define PPI_UserSceneTexture%d PPI_PostProcessInput%d\n"), UserIndex, PostProcessIndex);

			// If the name is a token, add another define including the name.  This allows custom HLSL to easily reference a named input,
			// without worrying about the remapping of the name.
			constexpr FAsciiSet TokenStartChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
			constexpr FAsciiSet TokenContinueChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";

			FString UserInputName = CompilationOutput.UserSceneTextureInputs[UserIndex].ToString();
			if (TokenStartChars.Test(UserInputName[0]) && FAsciiSet::HasOnly(UserInputName, TokenContinueChars))
			{
				UserSceneTextureNameRemap.Appendf(TEXT("#define PPIUser_%s PPI_PostProcessInput%d\n"), *UserInputName, PostProcessIndex);
			}

			UserIndex++;
			PostProcessIndex++;
		}
	}

	return UserSceneTextureEnumRemap + TEXT("\n") + UserSceneTextureNameRemap;
}

FString SceneTextureIdToHLSLString(ESceneTextureId TexId)
{
	// PPI_UserSceneTexture0-6 are emitted as symbols rather than numbers, so they can be remapped later using defines generated by the function above.
	if (TexId >= PPI_UserSceneTexture0 && TexId <= PPI_UserSceneTexture6)
	{
		return FString::Printf(TEXT("PPI_UserSceneTexture%d"), TexId - PPI_UserSceneTexture0);
	}
	else
	{
		return FString::Printf(TEXT("%d"), TexId);
	}
}

EWorldPositionIncludedOffsets GetWorldPositionTypeWithOrigin(EPositionOrigin PositionOrigin, bool IncludeOffsets)
{
	switch (PositionOrigin)
	{
	case EPositionOrigin::Absolute: return IncludeOffsets ? WPT_Default : WPT_ExcludeAllShaderOffsets;
	case EPositionOrigin::CameraRelative: return IncludeOffsets ? WPT_CameraRelative : WPT_CameraRelativeNoOffsets;
	default: checkNoEntry();
	}
	return WPT_Default;
}

FName GetWorldPositionInputName(EPositionOrigin PositionOrigin)
{
	switch (PositionOrigin)
	{
	case EPositionOrigin::CameraRelative: return TEXT("Translated World Position");
	case EPositionOrigin::Absolute: return TEXT("World Position");
	default: checkNoEntry();
	}
	return FName();
}

// FMaterialResource::IsTranslucencyAfterDOFEnabled
static bool IsTranslucencyAfterDOFEnabled(UMaterial* Material)
{
	return Material->TranslucencyPass == MTP_AfterDOF
		&& !Material->IsUIMaterial()
		&& !Material->IsDeferredDecal();
}

// FMaterialResource::IsTranslucencyAfterMotionBlurEnabled
static bool IsTranslucencyAfterMotionBlurEnabled(UMaterial* Material)
{
	return Material->TranslucencyPass == MTP_AfterMotionBlur
		&& !Material->IsUIMaterial()
		&& !Material->IsDeferredDecal();
}

EMaterialValueType GetTexturePropertyValueType(EMaterialValueType TextureType)
{
	return (TextureType == MCT_VolumeTexture || TextureType == MCT_Texture2DArray || TextureType == MCT_SparseVolumeTexture) ? MCT_Float3 : MCT_Float2;
}

void FinalCompileValidation(
	UMaterial* Material,
	const FMaterialCompilationOutput& MaterialCompilationOutput,
	FMaterialShadingModelField MaterialShadingModels,
	EBlendMode BlendMode,
	ETranslucencyLightingMode TranslucencyLightingMode,
	bool bHasFrontMaterialExpr,
	EShaderPlatform Platform,
	TArray<FString>& OutErrors)
{
	const bool bSubstrateEnabled = Substrate::IsSubstrateEnabled();
	const bool bSubstrateHiddenConversionEnabled = Substrate::IsHiddenMaterialAssetConversionEnabled();
	const bool bSubstrateFrontMaterialPluggedIn = bHasFrontMaterialExpr;
	const EMaterialDomain Domain = Material->MaterialDomain;
	const IMaterialBuildEngineHost& EngineHost = UE::MaterialBuild::GetEngineHost();

	// If Substrate is enabled or if this is a Substrate material cooked/used in non-Substrate mode, 
	// we disable this warning as Substrate supports 'colored transmittance only' mode (i.e, modulate).
	if (!bSubstrateEnabled && !bHasFrontMaterialExpr && IsModulateBlendMode(BlendMode) && MaterialShadingModels.IsLit() && !Material->IsDeferredDecal())
	{
		OutErrors.Add(TEXT("Dynamically lit translucency is not supported for BLEND_Modulate materials."));
	}

	if (Domain == MD_Surface)
	{
		if (IsModulateBlendMode(BlendMode) && IsTranslucencyAfterDOFEnabled(Material) && !(RHISupportsDualSourceBlending(Platform) || IsMobilePlatform(Platform)))
		{
			OutErrors.Add(TEXT("Translucency after DOF with BLEND_Modulate is only allowed on mobile platforms or desktop platforms that support dual-blending. Consider using BLEND_Translucent with black emissive"));
		}
	}

	if (MaterialCompilationOutput.RequiresSceneColorCopy())
	{
		if (Domain != MD_Surface)
		{
			OutErrors.Add(TEXT("Only 'surface' material domain can use the scene color node."));
		}
		else if (!IsTranslucentBlendMode(BlendMode))
		{
			OutErrors.Add(TEXT("Only translucent materials can use the scene color node."));
		}
	}

	if (IsAlphaHoldoutBlendMode(BlendMode) && !Material->IsPostProcessMaterial())
	{
		if (!MaterialShadingModels.IsUnlit())
		{
			OutErrors.Add(TEXT("Alpha Holdout blend mode must use unlit shading model."));
		}

		const int32 FnMainVersion = Material->GetLinkerCustomVersion(FFortniteMainBranchObjectVersion::GUID);

		// Note: As a retroactive fix for content failing to cook, we use the closest fn main version change to constrain the error only to recently created materials.
		if (FnMainVersion > FFortniteMainBranchObjectVersion::LandscapeTargetLayersInLandscapeActor)
		{
			if (IsTranslucencyAfterDOFEnabled(Material) || IsTranslucencyAfterMotionBlurEnabled(Material))
			{
				// We must write into the alpha channel of the SceneColor now for later translucents rendered after DOF to be able to be affected by the alpha.
				OutErrors.Add(TEXT("Alpha Holdout blend mode must use BeforeDOF under Translucency / Advanced / Translucency Pass."));
			}
		}
	}

	if (Domain == MD_Volume && BlendMode != BLEND_Additive)
	{
		OutErrors.Add(TEXT("Volume materials must use an Additive blend mode."));
	}
	if (Domain == MD_Volume && Material->GetUsageByFlag(MATUSAGE_SkeletalMesh))
	{
		OutErrors.Add(TEXT("Volume materials are not compatible with skinned meshes: they are voxelised as boxes anyway. Please disable UsedWithSkeletalMesh on the material."));
	}

	if (Domain == MD_LightFunction && !IsOpaqueBlendMode(BlendMode))
	{
		OutErrors.Add(TEXT("Light function materials must be opaque."));
	}

	if (Domain == MD_LightFunction && MaterialShadingModels.IsLit())
	{
		OutErrors.Add(TEXT("Light function materials must use unlit."));
	}

	if (Domain == MD_PostProcess && MaterialShadingModels.IsLit())
	{
		OutErrors.Add(TEXT("Post process materials must use unlit."));
	}

	if (Material->bAllowNegativeEmissiveColor && MaterialShadingModels.IsLit())
	{
		OutErrors.Add(TEXT("Only unlit materials can output negative emissive color."));
	}

	if (Material->bIsSky && (!MaterialShadingModels.IsUnlit() || !(IsOpaqueOrMaskedBlendMode(BlendMode))))
	{
		OutErrors.Add(TEXT("Sky materials must be opaque or masked, and unlit. They are expected to completely replace the background."));
	}

	if (MaterialShadingModels.HasShadingModel(MSM_SingleLayerWater))
	{
		if (!IsOpaqueOrMaskedBlendMode(BlendMode))
		{
			OutErrors.Add(TEXT("SingleLayerWater materials must be opaque or masked."));
		}
		if (!MaterialShadingModels.HasOnlyShadingModel(MSM_SingleLayerWater))
		{
			OutErrors.Add(TEXT("SingleLayerWater materials cannot be combined with other shading models.")); // Simply untested for now
		}

		if (!EngineHost.HasMaterialOutputExpression(*Material, EMaterialOutputExpression::SingleLayerWater)
			&& (!bSubstrateEnabled || (bSubstrateHiddenConversionEnabled && !bSubstrateFrontMaterialPluggedIn))
			)
		{
			OutErrors.Add(TEXT("SingleLayerWater materials requires the use of SingleLayerWaterMaterial output node."));
		}
	}

	if (MaterialShadingModels.HasShadingModel(MSM_ThinTranslucent))
	{
		if (!IsTranslucentOnlyBlendMode(BlendMode))
		{
			OutErrors.Add(TEXT("ThinTranslucent materials must be translucent."));
		}

		if (TranslucencyLightingMode != ETranslucencyLightingMode::TLM_SurfacePerPixelLighting)
		{
			OutErrors.Add(TEXT("ThinTranslucent materials must use Surface Per Pixel Lighting (Translucency->LightingMode=Surface ForwardShading).\n"));
		}
		if (!MaterialShadingModels.HasOnlyShadingModel(MSM_ThinTranslucent))
		{
			OutErrors.Add(TEXT("ThinTranslucent materials cannot be combined with other shading models.")); // Simply untested for now
		}
		if (!EngineHost.HasMaterialOutputExpression(*Material, EMaterialOutputExpression::ThinTranslucent))
		{
			OutErrors.Add(TEXT("ThinTranslucent materials requires the use of ThinTranslucentMaterial output node."));
		}
		if (IsTranslucencyAfterMotionBlurEnabled(Material))
		{
			// We don't currently have a separate translucency modulation pass for After Motion Blur
			OutErrors.Add(TEXT("ThinTranslucent materials are not currently supported in the \"After Motion Blur\" translucency pass."));
		}
	}

	if (EngineHost.HasMaterialOutputExpression(*Material, EMaterialOutputExpression::AbsorptionMedium))
	{
		// User placed an AbsorptionMedium node, make sure default lit is being used
		if (!MaterialShadingModels.HasShadingModel(MSM_DefaultLit))
		{
			OutErrors.Add(TEXT("AbsorptionMedium custom output requires Default Lit shading model."));
		}
		if (Material->RefractionMethod != RM_IndexOfRefraction && Material->RefractionMethod != RM_IndexOfRefractionFromF0)
		{
			OutErrors.Add(TEXT("AbsorptionMedium custom output requires \"Index of Refraction\" as the \"Refraction Mode\"."));
		}
	}

	if (Domain == MD_DeferredDecal && !(IsTranslucentOnlyBlendMode(BlendMode) || BlendMode == BLEND_AlphaComposite || IsModulateBlendMode(BlendMode)))
	{
		// We could make the change for the user but it would be confusing when going to DeferredDecal and back
		// or we would have to pay a performance cost to make the change more transparently.
		// The change saves performance as with translucency we don't need to test for MeshDecals in all opaque rendering passes
		const TCHAR* AllowedBlendModes = bSubstrateEnabled ? 
			TEXT("TranslucentGreyTransmittance, TranslucentColorTransmittance, AlphaComposite (Premultiplied Alpha), or ColoredTransmittanceOnly.") :
			TEXT("Translucent, AlphaComposite(Premultiplied Alpha), or Modulate.");

		OutErrors.Add(FString::Printf(TEXT("Material using the DeferredDecal domain can only use the Blend Modes %s"), AllowedBlendModes));
	}

	const int32 NumPostProcessInputs = MaterialCompilationOutput.GetNumPostProcessInputsUsed();
	const int32 MaxPostProcessInputs = (int32)UE::Materials::MaxPostProcessMaterialInputs;
	if (NumPostProcessInputs > MaxPostProcessInputs)
	{
		OutErrors.Add(FString::Printf(TEXT("Maximum Scene Texture post process inputs exceeded (%d > %d), between SceneTexture nodes with PostProcessInputs or UserSceneTexture nodes."), NumPostProcessInputs, MaxPostProcessInputs));
	}

	if (IsModulateBlendMode(BlendMode) && IsTranslucencyAfterMotionBlurEnabled(Material))
	{
		// We don't currently have a separate translucency modulation pass for After Motion Blur
		OutErrors.Add(TEXT("Blend Mode \"Modulate\" materials are not currently supported in the \"After Motion Blur\" translucency pass."));
	}
}

bool IsDevelopmentFeatureEnabled(const FName& FeatureName, EShaderPlatform Platform, UMaterial* Material)
{
	if (FeatureName == NAME_SelectionColor)
	{
		// This is an editor-only feature (see FDefaultMaterialInstance::GetVectorValue).

		// Determine if we're sure the editor will never run using the target shader platform.
		// The list below may not be comprehensive enough, but it definitely includes platforms which won't use selection color for sure.
		const bool bEditorMayUseTargetShaderPlatform = IsPCPlatform(Platform);
		static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.CompileShadersForDevelopment"));
		const bool bCompileShadersForDevelopment = (CVar && CVar->GetValueOnAnyThread() != 0);

		return
			// Does the material explicitly forbid development features?
			Material->bAllowDevelopmentShaderCompile
			// Can the editor run using the current shader platform?
			&& bEditorMayUseTargetShaderPlatform
			// Are shader development features globally disabled?
			&& bCompileShadersForDevelopment;
	}

	return true;
}

}  // namespace UE::MaterialTranslatorUtils


#endif // WITH_EDITOR
