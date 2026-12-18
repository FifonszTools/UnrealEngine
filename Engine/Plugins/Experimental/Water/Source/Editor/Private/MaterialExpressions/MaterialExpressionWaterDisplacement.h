// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Materials/MaterialExpression.h"
#include "UObject/Class.h"
#include "UObject/ObjectMacros.h"
#include "MaterialExpressionWaterDisplacement.generated.h"

/**
 * Returns the wave offset in cm as XYZ, horizontal XY or vertical Z. The water mesh already applies this offset.
 * Requires the water atlas (r.Water.Atlas.Enable 1).
 */
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI, meta=(DisplayName="Water Displacement", NewMaterialTranslator))
class UMaterialExpressionWaterDisplacement : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UMaterialExpressionWaterDisplacement(const FObjectInitializer& ObjectInitializer);

	/** Optional camera-relative world XY. Defaults to the water surface before wave displacement. */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput Position;

#if WITH_EDITOR
	virtual void Build(FMaterialEmitter& Em) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual FText GetCreationDescription() const override { return GetClass()->GetToolTipText(); }
	virtual void GetExpressionToolTip(TArray<FString>& Out) override { Super::GetExpressionToolTip(Out); Out.Add(GetCreationDescription().ToString()); }
	virtual FText GetKeywords() const override { return FText::FromString(TEXT("water displacement waves")); }
#endif
};
