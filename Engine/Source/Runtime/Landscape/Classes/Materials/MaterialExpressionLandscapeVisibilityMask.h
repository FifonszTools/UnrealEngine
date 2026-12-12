// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionLandscapeVisibilityMask.generated.h"

#define UE_API LANDSCAPE_API

class UTexture;
struct FMaterialParameterInfo;

#if WITH_EDITOR
UCLASS(collapseCategories, hideCategories=Object, MinimalAPI)
class UMaterialExpressionLandscapeVisibilityMask : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

public:

	//~ Begin UMaterialExpression Interface
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void Build(FMaterialEmitter& Em) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;


	/**
	 * Gets the landscape layer names
	 */
	UE_API virtual void GetLandscapeLayerNames(TArray<FName>& OutLayers) const override;
	UE_API virtual UObject* GetReferencedTexture() const override;
	UE_API virtual ReferencedTextureArray GetReferencedTextures() const override;
	virtual bool CanReferenceTexture() const override { return true; }
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR

#undef UE_API
