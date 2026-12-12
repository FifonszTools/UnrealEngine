// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif

#include "ExternalTextureMaterialExpression.generated.h"

UENUM()
enum EARKitTextureType : int
{
	TextureY,
	TextureCbCr,
};

#if WITH_EDITOR
/**
* Implements a node sampling from the ARKit Passthrough external textures.
*/
UCLASS(collapsecategories, hidecategories = Object, Deprecated)
class UDEPRECATED_MaterialExpressionARKitPassthroughCamera : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to 'ConstCoordinate' if not specified"))
	FExpressionInput Coordinates;

	/** Only used if Coordinates is not hooked up */
	UPROPERTY(EditAnywhere, Category = UMaterialExpressionARKitPassthroughCamera)
	uint32 ConstCoordinate;

	UPROPERTY(EditAnywhere, Category = UMaterialExpressionARKitPassthroughCamera)
	TEnumAsByte<enum EARKitTextureType> TextureType;

	//~ UMaterialExpression
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	//~ UMaterialExpression
};
#endif // WITH_EDITOR
