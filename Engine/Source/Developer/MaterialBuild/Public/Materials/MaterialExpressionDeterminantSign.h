// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif // WITH_EDITOR
#include "MaterialExpressionDeterminantSign.generated.h"

/**
 * Returns -1 if the primitive's local to world transform is mirrored (an odd number of negatively scaled axes), +1 otherwise.
 * Based on the primitive (component) transform only; per-instance transforms of instanced meshes are not taken into account.
 */
#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI, Partial, ScriptPackage=Engine)
class UMaterialExpressionDeterminantSign : public UMaterialExpressionExternalCodeBase
{
	GENERATED_BODY()

public:

	//~ Begin UMaterialExpression Interface
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual FText GetCreationDescription() const override;
	virtual FText GetKeywords() const override {return FText::FromString(TEXT("Primitive Data PrimitiveData"));}
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR



