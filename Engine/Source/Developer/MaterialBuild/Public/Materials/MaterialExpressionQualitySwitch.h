// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "MaterialQualityLevel.h"
#include "UObject/ObjectMacros.h"
#include "MaterialValueType.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionQualitySwitch.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, MinimalAPI, Partial, ScriptPackage=Engine)
class UMaterialExpressionQualitySwitch : public UMaterialExpression
{
	GENERATED_BODY()

public:

	/** Default connection, used when a specific quality level input is missing. */
	UPROPERTY()
	FExpressionInput Default;

	UPROPERTY()
	FExpressionInput Inputs[EMaterialQualityLevel::Num];

	//~ Begin UMaterialExpression Interface
#if WITH_EDITOR
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;

	virtual FName GetInputName(int32 InputIndex) const override;
	virtual bool IsInputConnectionRequired(int32 InputIndex) const override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override {return MCT_Unknown;}
	virtual EMaterialValueType GetOutputValueType(int32 InputIndex) override { return MCT_Unknown; }

	virtual bool IsResultSubstrateMaterial(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;

#endif // WITH_EDITOR
	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
