// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "MaterialValueType.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#endif // WITH_EDITOR
#include "MaterialExpressionTangentOutput.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionTangentOutput : public UMaterialExpressionCustomOutput
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(meta = (RequiredInput = "true"))
	FExpressionInput Input;

	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override { return MCT_Float; }

	virtual int32 GetNumOutputs() const override { return 1; }
	virtual FString GetFunctionName() const override { return TEXT("GetTangentOutput"); }
	virtual FString GetDisplayName() const override { return TEXT("CustomEyeTangent"); }
};
#endif // WITH_EDITOR
