// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif
#include "MaterialExpressionDecalMipmapLevel.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object)
class UMaterialExpressionDecalMipmapLevel : public UMaterialExpressionExternalCodeBase
{
	GENERATED_UCLASS_BODY()

	/** The texture's size */
	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to '(Const Width, Const Height)' if not specified"))
	FExpressionInput TextureSize;

	/** only used if TextureSize is not hooked up */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionDecalMipmapLevel, meta=(OverridingInputProperty = "TextureSize"))
	float ConstWidth;
	
	UPROPERTY(EditAnywhere, Category = MaterialExpressionDecalMipmapLevel, meta=(OverridingInputProperty = "TextureSize"))
	float ConstHeight;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Em) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
