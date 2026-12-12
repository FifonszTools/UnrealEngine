// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInterfaceEditorOnlyData.h"
#include "Shader/ShaderTypes.h"
#include "StaticParameterSet.h"
#include "Templates/SharedPointer.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionCollection.h"
#endif // WITH_EDITOR

#include "MaterialEditorOnlyData.generated.h"

#define UE_API MATERIALBUILD_API

class UAssetUserData;
enum EMaterialProperty : int;

#if WITH_EDITOR
struct FMaterialInputDescription
{
	FExpressionInput* Input = nullptr;
	UE::Shader::EValueType Type = UE::Shader::EValueType::Void;
	UE::Shader::FValue ConstantValue;
	bool bUseConstant = false;
	bool bHidden = false;
};

USTRUCT(ScriptPackage=Engine)
struct FParameterGroupData
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Group Sorting")
	FString GroupName;

	UPROPERTY(EditAnywhere, Category = "Group Sorting")
	int32 GroupSortPriority;

	FParameterGroupData()
	{
		GroupName = FString();
		GroupSortPriority = 0;
	}

	FParameterGroupData(const FString& InString)
		: GroupName(InString),
		GroupSortPriority(0)
	{
	}

	FParameterGroupData(const FString& InString, int32 InSortPriority)
	:	GroupName(InString),
		GroupSortPriority(InSortPriority)
	{
	}

	bool operator<(const FParameterGroupData& Other) const
	{
		return GroupName < Other.GroupName;
	}

	friend uint32 GetTypeHash(const FParameterGroupData& InGroupData)
	{
		return GetTypeHash(InGroupData.GroupName);
	}

	bool operator==(const FParameterGroupData& Other) const
	{
		return GroupName == Other.GroupName;
	}
};

// The material graph. Optional, so cooked games never load it, and it exists only in editor targets.
UCLASS(MinimalAPI, Optional, ScriptPackage=Engine)
class UMaterialEditorOnlyData : public UMaterialInterfaceEditorOnlyData
{
	GENERATED_BODY()
public:
	UMaterialEditorOnlyData();

	// Reflection
	UPROPERTY()
	FColorMaterialInput BaseColor;

	UPROPERTY()
	FScalarMaterialInput Metallic;

	UPROPERTY()
	FScalarMaterialInput Specular;

	UPROPERTY()
	FScalarMaterialInput Roughness;

	UPROPERTY()
	FScalarMaterialInput Anisotropy;

	UPROPERTY()
	FVectorMaterialInput Normal;

	UPROPERTY()
	FVectorMaterialInput Tangent;

	UPROPERTY()
	FColorMaterialInput EmissiveColor;

	// Transmission.
	UPROPERTY()
	FScalarMaterialInput Opacity;

	UPROPERTY()
	FScalarMaterialInput OpacityMask;

	/** Adds to world position in the vertex shader. */
	UPROPERTY()
	FVectorMaterialInput WorldPositionOffset;

	UPROPERTY()
	FScalarMaterialInput Displacement;

	/** Inner material color, only used for ShadingModel=Subsurface */
	UPROPERTY()
	FColorMaterialInput SubsurfaceColor;

	/**  */
	UPROPERTY()
	FScalarMaterialInput ClearCoat;

	/**  */
	UPROPERTY()
	FScalarMaterialInput ClearCoatRoughness;

	/** output ambient occlusion to the GBuffer */
	UPROPERTY()
	FScalarMaterialInput AmbientOcclusion;

	/**
	 * output refraction index for translucent rendering
	 * Air:1.0 Water:1.333 Ice:1.3 Glass:~1.6 Diamond:2.42
	 */
	UPROPERTY()
	FScalarMaterialInput Refraction;

	/**
	 * These inputs are evaluated in the vertex shader and allow artists to do arbitrary vertex shader operations and access them in the pixel shader.
	 * When unconnected or hidden they default to passing through the vertex UVs.
	 */
	UPROPERTY()
	FVector2MaterialInput CustomizedUVs[8];

	UPROPERTY()
	FMaterialAttributesInput MaterialAttributes;

	UPROPERTY()
	FScalarMaterialInput PixelDepthOffset;

	UPROPERTY()
	FShadingModelMaterialInput ShadingModelFromMaterialExpression;

	UPROPERTY()
	FScalarMaterialInput SurfaceThickness;

	UPROPERTY()
	FSubstrateMaterialInput FrontMaterial;

	UPROPERTY()
	FMaterialExpressionCollection ExpressionCollection;

	/** Controls where this parameter group is displayed in a material instance parameter list.  The lower the number the higher up in the parameter list. */
	UPROPERTY(EditAnywhere, EditFixedSize, Category = "Group Sorting")
	TArray<FParameterGroupData> ParameterGroupData;

	/** Store the version of the Substrate's auto-conversion applied to this material if any (default, no conversion =-1). */
	UPROPERTY()
	int32 SubstrateConversionVersion;

	/** Store the version of the Substrate code used by this material (default, no version =-1). */
	UPROPERTY()
	int32 SubstrateVersion;

	/** Store Verse type descriptor container for material parameter reflection. */
	UPROPERTY(Instanced)
	TObjectPtr<UAssetUserData> VerseTypeDataContainer;

	/** Whether the material has been auto - converted at load time, and hasn't been saved. */
	UPROPERTY()
	bool bIsSubsutrateAutoConvertedAndNotSaved = false;

	/** Reset the version of the Substrate's auto-conversion applied to this material */
	UE_API void ResetSubstrateConversionVersion();

	/** Return true if the Substrate's auto-conversion applied to this material */
	UE_API bool IsSubstrateAutoConverted() const;

	/** The input that sets Property, or null when the material has no input for it. */
	UE_API FExpressionInput* GetExpressionInputForProperty(EMaterialProperty Property);
};
#endif // WITH_EDITOR

#undef UE_API
