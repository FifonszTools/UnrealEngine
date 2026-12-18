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
#include "MaterialExpressionWaterFoamSim.generated.h"

/**
 * Returns simulated foam coverage, or zero outside the camera zone's simulation area.
 * Requires the water atlas (r.Water.Atlas.Enable 1) and foam simulation (r.Water.Foam.Enable 1).
 */
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI, meta=(DisplayName="Water Foam Sim", NewMaterialTranslator))
class UMaterialExpressionWaterFoamSim : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UMaterialExpressionWaterFoamSim(const FObjectInitializer& ObjectInitializer);

	/** Optional camera-relative world XY. Defaults to the water surface before wave displacement. */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput Position;

#if WITH_EDITOR
	virtual void Build(FMaterialEmitter& Em) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual FText GetCreationDescription() const override { return GetClass()->GetToolTipText(); }
	virtual void GetExpressionToolTip(TArray<FString>& Out) override { Super::GetExpressionToolTip(Out); Out.Add(GetCreationDescription().ToString()); }
	virtual FText GetKeywords() const override { return FText::FromString(TEXT("water foam simulation")); }
#endif
};
