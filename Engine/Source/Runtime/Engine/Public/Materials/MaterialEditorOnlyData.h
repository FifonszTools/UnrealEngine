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

#define UE_API ENGINE_API

class UAssetUserData;
// The generated code of the input structs below names UMaterialExpression in every target, also where its header isn't included.
class UMaterialExpression;

// Material input structs.
//@warning: manually mirrored in MaterialExpressionIO.h
#if !CPP      //noexport struct
USTRUCT(noexport)
struct FMaterialInput
{
	/** Material expression that this input is connected to, or NULL if not connected. */
	UPROPERTY()
	TObjectPtr<class UMaterialExpression> Expression;

	/** Index into Expression's outputs array that this input is connected to. */
	UPROPERTY()
	int32 OutputIndex;

	/** 
	 * Optional name of the input.  
	 * Note that this is the only member which is not derived from the output currently connected. 
	 */
	UPROPERTY()
	FName InputName;

	UPROPERTY()
	int32 Mask;

	UPROPERTY()
	int32 MaskR;

	UPROPERTY()
	int32 MaskG;

	UPROPERTY()
	int32 MaskB;

	UPROPERTY()
	int32 MaskA;
};
#endif

#if !CPP      //noexport struct
USTRUCT(noexport)
struct FColorMaterialInput : public FMaterialInput
{
	UPROPERTY()
	uint32 UseConstant : 1;

	UPROPERTY()
	FLinearColor Constant;

	FColorMaterialInput() :
		UseConstant(0) {}
};
#endif

#if !CPP      //noexport struct
USTRUCT(noexport)
struct FScalarMaterialInput : public FMaterialInput
{
	UPROPERTY()
	uint32 UseConstant : 1;

	UPROPERTY()
	float Constant;

	FScalarMaterialInput() :
		UseConstant(0) {}
};
#endif

#if !CPP      //noexport struct
USTRUCT(noexport)
struct FShadingModelMaterialInput : public FMaterialInput
{
	// No support for constant
};
#endif

#if !CPP      //noexport struct
USTRUCT(noexport)
struct FSubstrateMaterialInput : public FMaterialInput
{
	// No support for constant
};
#endif

#if !CPP      //noexport struct
USTRUCT(noexport)
struct FVectorMaterialInput : public FMaterialInput
{
	UPROPERTY()
	uint32 UseConstant : 1;

	UPROPERTY()
	FVector3f Constant;

	FVectorMaterialInput:
		UseConstant(0) {}
};
#endif

#if !CPP      //noexport struct
USTRUCT(noexport)
struct FVector2MaterialInput : public FMaterialInput
{
	UPROPERTY()
	uint32 UseConstant : 1;

	UPROPERTY()
	float ConstantX=0.0f;

	UPROPERTY()
	float ConstantY=0.0f;

	FVector2MaterialInput:
		UseConstant(0) {}
};
#endif

#if WITH_EDITOR
struct FMaterialInputDescription
{
	FExpressionInput* Input = nullptr;
	UE::Shader::EValueType Type = UE::Shader::EValueType::Void;
	UE::Shader::FValue ConstantValue;
	bool bUseConstant = false;
	bool bHidden = false;
};
#endif // WITH_EDITOR

USTRUCT()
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
#if WITH_EDITOR
UCLASS(MinimalAPI, Optional)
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
};
#endif // WITH_EDITOR

#undef UE_API
