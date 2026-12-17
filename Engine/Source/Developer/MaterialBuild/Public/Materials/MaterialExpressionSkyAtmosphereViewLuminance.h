// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif // WITH_EDITOR
#include "MaterialExpressionSkyAtmosphereViewLuminance.generated.h"

#if WITH_EDITOR
UCLASS(Partial, ScriptPackage=Engine)
class UMaterialExpressionSkyAtmosphereViewLuminance : public UMaterialExpressionExternalCodeBase
{
	GENERATED_BODY()

	/** Sample the sky atmosphere using WorldDirection instead of the default camera-to-pixel V direction. */
	UPROPERTY()
	FExpressionInput WorldDirection;

	// Compiles the input, which needs the legacy compiler.
	friend struct FMaterialExpressionSkyAtmosphereViewLuminanceTranslation;

public:

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR


