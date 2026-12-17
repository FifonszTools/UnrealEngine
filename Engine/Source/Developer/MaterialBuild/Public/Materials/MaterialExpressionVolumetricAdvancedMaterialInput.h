// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif // WITH_EDITOR
#include "MaterialExpressionVolumetricAdvancedMaterialInput.generated.h"

#if WITH_EDITOR
UCLASS(MinimalAPI, ScriptPackage=Engine)
class UMaterialExpressionVolumetricAdvancedMaterialInput : public UMaterialExpressionExternalCodeBase
{
	GENERATED_UCLASS_BODY()

	//~ Begin UMaterialExpression Interface
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	//~ End UMaterialExpression Interface
};

// Removed in UE 6.0
UCLASS(Experimental, Hidden, Deprecated, ScriptPackage=Engine, meta = (DeprecationMessage = "VolumetricCloudEmptySpaceSkippingInput has been removed"))
class UDEPRECATED_MaterialExpressionVolumetricCloudEmptySpaceSkippingInput : public UMaterialExpressionExternalCodeBase
{
	GENERATED_UCLASS_BODY()

public:

	virtual void Build(FMaterialEmitter& Emitter) override { }
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override { return INDEX_NONE; }
};
#endif // WITH_EDITOR


