// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#endif // WITH_EDITOR
#include "MaterialExpressionTextureSampleParameter2DArray.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object, MinimalAPI)
class UMaterialExpressionTextureSampleParameter2DArray : public UMaterialExpressionTextureSampleParameter
{
	GENERATED_BODY()

public:

	// Begin UMaterialExpression Interface
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	// End UMaterialExpression Interface

	// Begin UMaterialExpressionTextureSampleParameter Interface
	virtual bool TextureIsValid( UTexture* InTexture, FString& OutMessage) override;
	virtual bool IsAllowedIn(const UObject* MaterialOrFunction) const override;
	virtual const TCHAR* GetRequirements();
	// End UMaterialExpressionTextureSampleParameter Interface

	// Begin UMaterialExpressionTextureBase Interface
	virtual bool IsAllowedTextureAsset(const FAssetData& AssetData) const override;
	// End UMaterialExpressionTextureBase Interface
};
#endif // WITH_EDITOR