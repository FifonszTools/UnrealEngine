// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif // WITH_EDITOR
#include "MaterialExpressionScalarBlueNoise.generated.h"

#if WITH_EDITOR
UCLASS(MinimalAPI, Partial, ScriptPackage=Engine)
class UMaterialExpressionScalarBlueNoise : public UMaterialExpressionExternalCodeBase
{
	GENERATED_UCLASS_BODY()

	// Later, we could add a 2D Position input if needed to overide pixel position

	//~ Begin UMaterialExpression Interface
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual void GetConnectorToolTip(int32 InputIndex, int32 OutputIndex, TArray<FString>& OutToolTip) override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
