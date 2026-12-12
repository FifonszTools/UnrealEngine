// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionLandscapeLayerSample.generated.h"

#define UE_API LANDSCAPE_API

class UTexture;
struct FMaterialParameterInfo;

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionLandscapeLayerSample : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerWeight)
	FName ParameterName;

	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerWeight)
	float PreviewWeight;

public:

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual bool CanRenameNode() const override { return true; }
	UE_API virtual FString GetEditableName() const override;
	UE_API virtual void SetEditableName(const FString& NewName) override;
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	UE_API virtual bool MatchesSearchQuery(const TCHAR* SearchQuery) override;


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
