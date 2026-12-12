// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"
#include "MaterialValueType.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionLandscapeLayerWeight.generated.h"

#define UE_API LANDSCAPE_API

class UTexture;
struct FMaterialParameterInfo;

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionLandscapeLayerWeight : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to 'ConstBase' if not specified"))
	FExpressionInput Base;

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Ignored if not specified"))
	FExpressionInput Layer;

	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerWeight)
	FName ParameterName;

	UPROPERTY(EditAnywhere, Category=MaterialExpressionLandscapeLayerWeight)
	float PreviewWeight;

	/** only used if Base is not hooked up */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionLandscapeLayerWeight, meta = (OverridingInputProperty = "Base"))
	FVector ConstBase;

public:

	//~ Begin UMaterialExpression Interface
	UE_API virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	UE_API virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	UE_API virtual void Build(FMaterialEmitter& Em) override;
	virtual bool CanRenameNode() const override { return true; }
	UE_API virtual FString GetEditableName() const override;
	UE_API virtual void SetEditableName(const FString& NewName) override;
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	UE_API virtual bool MatchesSearchQuery(const TCHAR* SearchQuery) override;
	UE_API virtual UObject* GetReferencedTexture() const override;
	UE_API virtual ReferencedTextureArray GetReferencedTextures() const override;
	virtual bool CanReferenceTexture() const override { return true; }
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override {return static_cast<EMaterialValueType>(MCT_Float | MCT_MaterialAttributes);}

	/**
	 * Gets the landscape layer names
	 */
	UE_API virtual void GetLandscapeLayerNames(TArray<FName>& OutLayers) const override;
	//~ End UMaterialExpression Interface

	//~ Begin UObject Interface
	/**
	 * Do any object-specific cleanup required immediately after loading an object,
	 * and immediately after any undo/redo.
	 */
	UE_API virtual void PostLoad() override;
	//~ End UObject Interface
};
#endif // WITH_EDITOR

#undef UE_API
