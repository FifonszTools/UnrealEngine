// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionLandscapeLayerCoords.generated.h"

#define UE_API LANDSCAPE_API

UENUM()
enum ETerrainCoordMappingType : int
{
	TCMT_Auto,
	TCMT_XY,
	TCMT_XZ,
	TCMT_YZ,
	TCMT_MAX,
};

UENUM()
enum ELandscapeCustomizedCoordType : int
{
	/** Don't use customized UV, just use original UV. */
	LCCT_None,
	LCCT_CustomUV0,
	LCCT_CustomUV1,
	LCCT_CustomUV2,
	/** Use original WeightMapUV, which could not be customized. */
	LCCT_WeightMapUV,
	LCCT_MAX,
};

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionLandscapeLayerCoords : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	/** Determines the mapping place to use on the terrain. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerCoords)
	TEnumAsByte<enum ETerrainCoordMappingType> MappingType;

	/** Determines the mapping place to use on the terrain. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerCoords)
	TEnumAsByte<enum ELandscapeCustomizedCoordType> CustomUVType;

	/** Uniform scale to apply to the mapping. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerCoords)
	float MappingScale;

	/** Rotation to apply to the mapping. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerCoords)
	float MappingRotation;

	/** Offset to apply to the mapping along U. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerCoords)
	float MappingPanU;

	/** Offset to apply to the mapping along V. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerCoords)
	float MappingPanV;

	//~ Begin UMaterialExpression Interface
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void Build(FMaterialEmitter& Em) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR

#undef UE_API
