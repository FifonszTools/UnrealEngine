// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif // WITH_EDITOR
#include "MaterialExpressionMainDirectionalLight.generated.h"

#if WITH_EDITOR
UCLASS()
class UMaterialExpressionMainDirectionalLight : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

public:

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Em) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip)override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR


