// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionEnums.h"
#endif // WITH_EDITOR
#include "MaterialExpressionLocalPosition.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionLocalPosition : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(EditAnywhere, Category=MaterialExpressionLocalPosition, meta=(DisplayName = "Shader Offsets", ShowAsInputPin = "Advanced"))
	EPositionIncludedOffsets IncludedOffsets = EPositionIncludedOffsets::IncludeOffsets;

	UPROPERTY(EditAnywhere, Category=MaterialExpressionLocalPosition, meta=(DisplayName = "Local Origin", ShowAsInputPin = "Advanced"))
	ELocalPositionOrigin LocalOrigin = ELocalPositionOrigin::Instance;
	
	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual FText GetKeywords() const override {return FText::FromString(TEXT("position preskinned local instance primitive"));}
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
