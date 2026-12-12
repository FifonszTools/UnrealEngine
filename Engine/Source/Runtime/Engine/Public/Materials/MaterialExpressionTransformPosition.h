// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionEnums.h"
#endif // WITH_EDITOR
#include "MaterialExpressionTransformPosition.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI)
class UMaterialExpressionTransformPosition : public UMaterialExpression
{
	GENERATED_BODY()

public:

	/** input expression for this transform */
	UPROPERTY()
	FExpressionInput Input;

	/** source format of the position that will be transformed */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionTransformPosition, meta=(DisplayName = "Source", ShowAsInputPin = "Advanced", InvalidEnumValues="TRANSFORMPOSSOURCE_FirstPersonTranslatedWorld"))
	TEnumAsByte<enum EMaterialPositionTransformSource> TransformSourceType = TRANSFORMPOSSOURCE_Local;

	/** type of transform to apply to the input expression */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionTransformPosition, meta=(DisplayName = "Destination", ShowAsInputPin = "Advanced"))
	TEnumAsByte<enum EMaterialPositionTransformSource> TransformType = TRANSFORMPOSSOURCE_Local;

	/** scale of the tiles used in Periodic World Space */
	UPROPERTY(meta=(DisplayName = "Periodic World Tile Size", ToolTip = "Distance the camera can move before the world origin is moved", RequiredInput = "false"))
	FExpressionInput PeriodicWorldTileSize;

	/** Interpolates between translated world space and first person space. Valid range is [0, 1], from translated world space to first person space. */
	UPROPERTY(meta = (DisplayName = "First Person Interpolation Alpha", ToolTip = "Interpolates between world space and first person space. Valid range is [0, 1], from world space to first person space. Defaults to 'ConstFirstPersonInterpolationAlpha' if not specified.", RequiredInput = "false"))
	FExpressionInput FirstPersonInterpolationAlpha;

	/** only used if PeriodicWorldTileSize is not hooked up */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionTransformPosition, meta=(DisplayName = "Periodic World Tile Size", ClampMin=0.0001, UIMax=524288.0, OverridingInputProperty = "PeriodicWorldTileSize", EditCondition=bUsesPeriodicWorldPosition, EditConditionHides, HideEditConditionToggle))
	float ConstPeriodicWorldTileSize = 32.0;

	/** Only used if FirstPersonInterpolationAlpha is not hooked up. Interpolates between translated world space and first person space. Valid range is [0, 1], from translated world space to first person space. */
	UPROPERTY(EditAnywhere, Category=MaterialExpressionTransformPosition, meta=(DisplayName = "First Person Interpolation Alpha", UIMin = 0.0f, UIMax = 1.0f, ClampMin = 0.0f, ClampMax = 1.0f, OverridingInputProperty = "FirstPersonInterpolationAlpha", EditCondition = bUsesFirstPersonInterpolationAlpha, EditConditionHides, HideEditConditionToggle))
	float ConstFirstPersonInterpolationAlpha = 1.0f;

private:
	UPROPERTY()
	bool bUsesPeriodicWorldPosition = false;
	
	UPROPERTY()
	bool bUsesFirstPersonInterpolationAlpha = false;

public:

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Em) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetConnectorToolTip(int32 InputIndex, int32 OutputIndex, TArray<FString>& OutToolTip) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	UE_DEPRECATED_OVERRIDE(5.5, "Use FExpressionInputIterator instead or GetInput() directly.")
	virtual TArrayView<FExpressionInput*> GetInputsView() override;
	virtual FExpressionInput* GetInput(int32 InputIndex) override;
	virtual FName GetInputName(int32 InputIndex) const override;
	virtual void PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent) override;
	//~ End UMaterialExpression Interface

private:
	int32 GetAbsoluteInputIndex(int32 InputIndex);
};
#endif // WITH_EDITOR

