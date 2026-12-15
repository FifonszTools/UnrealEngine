// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionBlend.generated.h"

UENUM(ScriptPackage=Engine)
enum class EMaterialExpressionBlendMode : uint8
{
	Blend,
	UseA,
	UseB,
};

#if WITH_EDITOR
UCLASS(MinimalAPI, CollapseCategories, HideCategories = Object, Partial, ScriptPackage=Engine, meta=(NewMaterialTranslator))
class UMaterialExpressionBlend : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FExpressionInput A;

	UPROPERTY()
	FExpressionInput B;

	UPROPERTY()
	FExpressionInput Alpha;

	UPROPERTY(EditAnywhere, Category=MaterialExpressionBlend)
	EMaterialExpressionBlendMode PixelAttributesBlendMode;
	
	UPROPERTY(EditAnywhere, Category=MaterialExpressionBlend)
	EMaterialExpressionBlendMode VertexAttributesBlendMode;

	//~ Begin UMaterialExpression Interface
	virtual void 				GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType 	GetInputValueType(int32 InputIndex) override;
	virtual EMaterialValueType 	GetOutputValueType(int32 OutputIndex) override;
	virtual bool 				IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual void 				Build(FMaterialEmitter& Emitter) override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
