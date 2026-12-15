// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "MaterialValueType.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionBlendMaterialAttributes.generated.h"

UENUM(ScriptPackage=Engine)
namespace EMaterialAttributeBlend
{
	enum Type : int
	{
		Blend,
		UseA,
		UseB
	};
}

UENUM(ScriptPackage=Engine)
namespace EMaterialAttributeBlendFunction
{
	enum Type : int
	{
		Horizontal,
		Vertical
	};
}

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object, MinimalAPI, Partial, ScriptPackage=Engine)
class UMaterialExpressionBlendMaterialAttributes : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	UPROPERTY()
 	FMaterialAttributesInput A;

	UPROPERTY()
 	FMaterialAttributesInput B;

	UPROPERTY()
	FExpressionInput Alpha;

	// Optionally skip blending attributes of this type.
	UPROPERTY(EditAnywhere, Category=MaterialAttributes)
	TEnumAsByte<EMaterialAttributeBlend::Type> PixelAttributeBlendType = EMaterialAttributeBlend::Blend;

	// Optionally skip blending attributes of this type.
	UPROPERTY(EditAnywhere, Category=MaterialAttributes)
	TEnumAsByte<EMaterialAttributeBlend::Type> VertexAttributeBlendType = EMaterialAttributeBlend::Blend;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	virtual FExpressionInput* GetInput(int32 InputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual FName GetInputName(int32 InputIndex) const override;
	virtual bool IsInputConnectionRequired(int32 InputIndex) const override {return true;}
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override {return true;}
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override {return InputIndex == 2 ? MCT_Float1 : MCT_MaterialAttributes;}
	//~ End UMaterialExpression Interface
};


/** Deprecated blend expression used by substrate material layers prototype. */
UCLASS(collapsecategories, hidecategories = Object, MinimalAPI, Partial, ScriptPackage=Engine, meta = (Private))
class UMaterialExpressionLegacyBlendMaterialAttributes : public UMaterialExpressionBlendMaterialAttributes
{
	GENERATED_UCLASS_BODY()

public:

	UPROPERTY()
	FExpressionInput VertexAttribute_UseA;

	UPROPERTY()
	FExpressionInput VertexAttribute_UseB;

	UPROPERTY()
	FExpressionInput PixelAttribute_UseA;

	UPROPERTY()
	FExpressionInput PixelAttribute_UseB;

	UPROPERTY(EditAnywhere, Category = MaterialAttributes)
	TEnumAsByte<EMaterialAttributeBlendFunction::Type> BlendFunctionType;
};
#endif // WITH_EDITOR
