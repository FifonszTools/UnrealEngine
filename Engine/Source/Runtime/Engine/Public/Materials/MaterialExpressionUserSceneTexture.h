// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionUserSceneTexture.generated.h"

#if WITH_EDITOR
UCLASS(MinimalAPI, collapsecategories, hidecategories=Object)
class UMaterialExpressionUserSceneTexture : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	/** UV in 0..1 range */
	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Ignored if not specified"))
	FExpressionInput Coordinates;

	/** User Scene Texture (screen space texture with a user specified name, written by a previous PostProcess shader) to make a lookup into */
	UPROPERTY(EditAnywhere, Category=UMaterialExpressionUserSceneTexture, meta=(DisplayName = "User Scene Texture", ShowAsInputPin = "Advanced"))
	FName UserSceneTexture;
	
	/** Whether to use point sampled texture lookup (default) or using [bi-linear] filtered (can be slower, avoid faceted lock with distortions) */
	UPROPERTY(EditAnywhere, Category=UMaterialExpressionUserSceneTexture, meta=(DisplayName = "Filtered", ShowAsInputPin = "Advanced"))
	bool bFiltered = false;

	/** Whether to clamp the texture lookup.  Necessary when sampling a UserSceneTexture at reduced resolution with filtering, to avoid blending out of bounds pixels. */
	UPROPERTY(EditAnywhere, Category=UMaterialExpressionUserSceneTexture, meta=(DisplayName = "Clamped", ShowAsInputPin = "Advanced"))
	bool bClamped;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR

