// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionRgbToHsv.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object, MinimalAPI)
class UMaterialExpressionRgbToHsv : public UMaterialExpression
{
	GENERATED_BODY()

public:

	UPROPERTY()
	FExpressionInput Input;

	//~ Begin UMaterialExpressionMaterialX Interface
	virtual void Build(FMaterialEmitter& Em) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual FText GetKeywords() const override {return FText::FromString(TEXT("rgbtohsv"));}
	//~ End UMaterialExpressionMaterialX Interface
};
#endif // WITH_EDITOR

