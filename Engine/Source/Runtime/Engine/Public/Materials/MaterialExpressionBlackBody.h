// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionBlackBody.generated.h"

#if WITH_EDITOR
UCLASS(MinimalAPI)
class UMaterialExpressionBlackBody : public UMaterialExpression
{
	GENERATED_BODY()

public:

	/** Temperature */
	UPROPERTY()
	FExpressionInput Temp;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;

	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
