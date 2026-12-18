// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * This UV node generates texture coordinates in view space centered on the particle system's MacroUVPosition, with tiling controlled by the particle system's MacroUVRadius.
 * It is useful for mapping a 'macro' noise texture in a continuous manner onto all particles of a particle system.
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif // WITH_EDITOR
#include "MaterialExpressionParticleMacroUV.generated.h"

#if WITH_EDITOR
UCLASS(MinimalAPI, ScriptPackage=Engine)
class UMaterialExpressionParticleMacroUV : public UMaterialExpressionExternalCodeBase
{
	GENERATED_BODY()

public:

	//~ Begin UMaterialExpression Interface
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;

	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR



