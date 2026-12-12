// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialEditorOnlyData.h"

#if WITH_EDITOR
#include "Materials/MaterialAttributeDefinitions.h"
#include "Materials/MaterialProperty.h"
#include "RenderUtils.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialEditorOnlyData)

#if WITH_EDITOR
namespace UE::MaterialEditorOnlyData::Private
{
	// Default version - This means that:
	//  * The material has run FMaterialBuildEngineFixups::ConvertToSubstrate() once, but no conversion was needed
	//  * Or that the material has been updated/touched since its conversion (e.g., manual edit)
	// In both case, there is no longer needs to rerun FMaterialBuildEngineFixups::ConvertToSubstrate()
	int32 GetSubstrateNoConversionVersion() { return 0; }

	// Invalid version - This means that the material has never run FMaterialBuildEngineFixups::ConvertToSubstrate()
	int32 GetSubstrateInvalidVersion() { return -1; }

	bool ShouldAllowSubstrateReset(const UMaterialEditorOnlyData* EditorOnly)
	{
		// We do reset the conversion to as "has been run" when Substrate is authored using the root node instead of FrontMaterial.
		return !Substrate::IsHiddenMaterialAssetConversionEnabled() || (EditorOnly && EditorOnly->FrontMaterial.IsConnected());
	}
}

UMaterialEditorOnlyData::UMaterialEditorOnlyData()
{
	BaseColor.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_BaseColor);
	Metallic.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Metallic).X;
	Specular.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Specular).X;
	Roughness.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Roughness).X;
	Anisotropy.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Anisotropy).X;
	Normal.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Normal);
	Tangent.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Tangent);
	EmissiveColor.Constant = FLinearColor(FMaterialAttributeDefinitions::GetDefaultValue(MP_EmissiveColor));
	Opacity.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Opacity).X;
	OpacityMask.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_OpacityMask).X;
	WorldPositionOffset.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_WorldPositionOffset);
	Displacement.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Displacement).X;
	SubsurfaceColor.Constant = FLinearColor(FMaterialAttributeDefinitions::GetDefaultValue(MP_SubsurfaceColor));
	ClearCoat.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_CustomData0).X;
	ClearCoatRoughness.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_CustomData1).X;
	AmbientOcclusion.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_AmbientOcclusion).X;
	Refraction.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_Refraction).X;
	SurfaceThickness.Constant = FMaterialAttributeDefinitions::GetDefaultValue(MP_SurfaceThickness).X;
	SubstrateConversionVersion = UE::MaterialEditorOnlyData::Private::GetSubstrateInvalidVersion();
	SubstrateVersion = UE::MaterialEditorOnlyData::Private::GetSubstrateInvalidVersion();
}

void UMaterialEditorOnlyData::ResetSubstrateConversionVersion()
{
	if (UE::MaterialEditorOnlyData::Private::ShouldAllowSubstrateReset(this))
	{
		SubstrateConversionVersion = UE::MaterialEditorOnlyData::Private::GetSubstrateNoConversionVersion();
	}
}

bool UMaterialEditorOnlyData::IsSubstrateAutoConverted() const
{
	return SubstrateConversionVersion > UE::MaterialEditorOnlyData::Private::GetSubstrateNoConversionVersion();
}

// Maps the same properties as Engine's FMaterialBuildData::GetExpressionInputDescription; a new material input goes in both.
FExpressionInput* UMaterialEditorOnlyData::GetExpressionInputForProperty(EMaterialProperty Property)
{
	switch (Property)
	{
	case MP_EmissiveColor: return &EmissiveColor;
	case MP_Opacity: return &Opacity;
	case MP_OpacityMask: return &OpacityMask;
	case MP_BaseColor: return &BaseColor;
	case MP_Metallic: return &Metallic;
	case MP_Specular: return &Specular;
	case MP_Roughness: return &Roughness;
	case MP_Anisotropy: return &Anisotropy;
	case MP_Normal: return &Normal;
	case MP_Tangent: return &Tangent;
	case MP_WorldPositionOffset: return &WorldPositionOffset;
	case MP_Displacement: return &Displacement;
	case MP_SubsurfaceColor: return &SubsurfaceColor;
	case MP_CustomData0: return &ClearCoat;
	case MP_CustomData1: return &ClearCoatRoughness;
	case MP_AmbientOcclusion: return &AmbientOcclusion;
	case MP_Refraction: return &Refraction;
	case MP_MaterialAttributes: return &MaterialAttributes;
	case MP_PixelDepthOffset: return &PixelDepthOffset;
	case MP_ShadingModel: return &ShadingModelFromMaterialExpression;
	case MP_SurfaceThickness: return &SurfaceThickness;
	case MP_FrontMaterial: return &FrontMaterial;
	default:
		if (Property >= MP_CustomizedUVs0 && Property <= MP_CustomizedUVs7)
		{
			return &CustomizedUVs[Property - MP_CustomizedUVs0];
		}
		return nullptr;
	}
}
#endif // WITH_EDITOR
