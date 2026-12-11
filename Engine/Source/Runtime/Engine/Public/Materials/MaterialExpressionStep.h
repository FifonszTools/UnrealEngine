// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionStep.generated.h"

#if WITH_EDITOR
UCLASS(MinimalAPI)
class UMaterialExpressionStep : public UMaterialExpression
{
	GENERATED_BODY()

public:

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to 'ConstY' if not specified"))
	FExpressionInput Y;

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to 'ConstX' if not specified"))
	FExpressionInput X;

	/** only used if Y is not hooked up */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionStep, meta = (OverridingInputProperty = "Y"))
	float ConstY = 0.0f;

	/** only used if X is not hooked up */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionStep, meta = (OverridingInputProperty = "X"))
	float ConstX = 1.0f;


	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual FText GetKeywords() const override { return FText::FromString(TEXT("Step")); }
	virtual FText GetCreationName() const override { return FText::FromString(TEXT("Step")); }

	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
