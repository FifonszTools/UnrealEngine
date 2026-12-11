// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif
#include "MaterialExpressionGoogleARCorePassthroughCamera.generated.h"

/**
* Implements a node sampling from the ARCore Passthrough external texture.
*/
#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object, Deprecated)
class UDEPRECATED_MaterialExpressionGoogleARCorePassthroughCamera : public UMaterialExpression
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to 'ConstCoordinate' if not specified"))
	FExpressionInput Coordinates;

	/** only used if Coordinates are not hooked up. */
	UPROPERTY(EditAnywhere, Category = UMaterialExpressionGoogleARCorePassthroughCamera)
	uint32 ConstCoordinate;

	//~ Begin UMaterialExpression Interface
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual int32 CompilePreview(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR

