// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif
#include "MaterialExpressionBounds.generated.h"

#if WITH_EDITOR
UENUM()
enum EMaterialExpressionBoundsType : uint8
{
	/** Instance local */
	MEILB_InstanceLocal UMETA(DisplayName = "Instance Local"),

	/** Object local */
	MEILB_ObjectLocal UMETA(DisplayName = "Object Local"),

	/** Skinned local */
	MEILB_PreSkinnedLocal UMETA(DisplayName = "Pre-Skinned Local"),
};

UCLASS(collapsecategories, hidecategories = Object, MinimalAPI)
class UMaterialExpressionBounds : public UMaterialExpressionExternalCodeBase
{
	GENERATED_UCLASS_BODY()

	enum OutputIndex
	{
		BoundsHalfExtentOutputIndex,
		BoundsExtentOutputIndex,
		BoundsMinOutputIndex,
		BoundsMaxOutputIndex,
	};

	/** The type of bounds to output */
	UPROPERTY(EditAnywhere, Category = MaterialExpressionBounds, meta = (DisplayName = "Type", ShowAsInputPin = "Advanced"))
	TEnumAsByte<EMaterialExpressionBoundsType> Type = MEILB_InstanceLocal;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetConnectorToolTip(int32 InputIndex, int32 OutputIndex, TArray<FString>& OutToolTip) override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;

	//~ End UMaterialExpression Interface

	TArray<FString> OutputToolTips;
};
#endif // WITH_EDITOR
