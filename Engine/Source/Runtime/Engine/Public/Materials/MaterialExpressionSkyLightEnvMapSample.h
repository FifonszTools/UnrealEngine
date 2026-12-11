// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionSkyLightEnvMapSample.generated.h"

#if WITH_EDITOR
UCLASS()
class UMaterialExpressionSkyLightEnvMapSample : public UMaterialExpressionExternalCodeBase
{
	GENERATED_BODY()

public:

	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "The direction to sample the cubemap from"))
	FExpressionInput Direction;
	
	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "The roughness used to specifiy the sharpness of the sample."))
	FExpressionInput Roughness;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;

	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR


