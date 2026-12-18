// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Materials/MaterialExpression.h"
#include "UObject/ObjectMacros.h"
#include "MaterialExpressionWaterNormal.generated.h"

/**
 * Connect Auto to the material's Normal input. It follows the material's Tangent Space Normal setting.
 * World and Tangent always return the water surface normal in the named space.
 * Where the normals atlas has no coverage, pixel shading uses the interpolated wave normal.
 */
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI, meta=(DisplayName="Water Normal", NewMaterialTranslator))
class UMaterialExpressionWaterNormal : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UMaterialExpressionWaterNormal(const FObjectInitializer& ObjectInitializer);

	/** Optional camera-relative world XY. Defaults to the water surface before wave displacement. */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput Position;

#if WITH_EDITOR
	virtual void Build(FMaterialEmitter& Em) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetConnectorToolTip(int32 InputIndex, int32 OutputIndex, TArray<FString>& OutToolTip) override;
	virtual FText GetKeywords() const override { return FText::FromString(TEXT("water normal detail waves")); }
#endif
};
