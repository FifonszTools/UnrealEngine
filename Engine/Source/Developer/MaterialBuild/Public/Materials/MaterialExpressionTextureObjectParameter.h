// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Node which creates a texture parameter and outputs the texture object itself, instead of sampling the texture first.
 * This is used with material functions to implement texture parameters without actually putting the parameter in the function.
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "MaterialValueType.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#endif

#include "MaterialExpressionTextureObjectParameter.generated.h"

#define UE_API MATERIALBUILD_API

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=(Object, MaterialExpressionTextureSample), MinimalAPI, Partial, ScriptPackage=Engine)
class UMaterialExpressionTextureObjectParameter : public UMaterialExpressionTextureSampleParameter
{
	GENERATED_UCLASS_BODY()

	//~ Begin UMaterialExpressionTextureSampleParameter Interface
	UE_API virtual bool TextureIsValid(UTexture* InTexture, FString& OutMessage) override;
	//~ End UMaterialExpressionTextureSampleParameter Interface

	//~ Begin UMaterialExpression Interface
	UE_API virtual void Build(FMaterialEmitter& Emitter) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual EMaterialValueType GetOutputValueType(int32 InputIndex) override {return MCT_Texture;}
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR

#undef UE_API
