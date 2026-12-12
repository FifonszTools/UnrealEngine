// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionMakeMaterialAttributes.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object, MinimalAPI)
class UMaterialExpressionMakeMaterialAttributes : public UMaterialExpression
{
	GENERATED_BODY()

public:

	UPROPERTY()
	FExpressionInput BaseColor;

	UPROPERTY()
	FExpressionInput Metallic;

	UPROPERTY()
	FExpressionInput Specular;

	UPROPERTY()
	FExpressionInput Roughness;

	UPROPERTY()
	FExpressionInput Anisotropy;

	UPROPERTY()
	FExpressionInput EmissiveColor;

	UPROPERTY()
	FExpressionInput Opacity;

	UPROPERTY()
	FExpressionInput OpacityMask;

	UPROPERTY()
	FExpressionInput Normal;

	UPROPERTY()
	FExpressionInput Tangent;

	UPROPERTY()
	FExpressionInput WorldPositionOffset;

	UPROPERTY()
	FExpressionInput SubsurfaceColor;

	UPROPERTY()
	FExpressionInput ClearCoat;

	UPROPERTY()
	FExpressionInput ClearCoatRoughness;

	UPROPERTY()
	FExpressionInput AmbientOcclusion;

	UPROPERTY()
	FExpressionInput Refraction;

	UPROPERTY()
	FExpressionInput CustomizedUVs[8];

	UPROPERTY()
	FExpressionInput PixelDepthOffset;

	UPROPERTY()
	FExpressionInput ShadingModel;

	UPROPERTY()
	FExpressionInput Displacement;

	/** Get the input for a material property. Returns nullptr if the property isn't supported. */
	FExpressionInput* GetExpressionInput(EMaterialProperty InProperty);

	//~ Begin UObject Interface
	virtual void Serialize(FStructuredArchive::FRecord Record) override;
	//~ End UObject Interface

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest().EnableAttributePins(); }
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override {return true;}
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override;
	virtual int32 CompilePreview(class FMaterialCompiler* Compiler, int32 OutputIndex) override;

	uint64 GetConnectedInputs() const;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR



