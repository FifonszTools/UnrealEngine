// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "Materials/MaterialExpressionRerouteBase.h"
#include "MaterialExpressionReroute.generated.h"

#define UE_API MATERIALBUILD_API

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories=Object, DisplayName = "Reroute", MinimalAPI, Partial, ScriptPackage = Engine)
class UMaterialExpressionReroute : public UMaterialExpressionRerouteBase
{
	GENERATED_BODY()

public:

	/** Link to the input expression to be evaluated */
	UPROPERTY()
	FExpressionInput Input;

	//~ Begin UMaterialExpression Interface
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	UE_API virtual void GetCaption(TArray<FString>& OutCaptions) const override;

	UE_API virtual FText GetCreationDescription() const override;
	UE_API virtual FText GetCreationName() const override;
	UE_API virtual void Build(FMaterialEmitter& Emitter) override;
	//~ End UMaterialExpression Interface

protected:
	//~ Begin UMaterialExpressionRerouteBase Interface
	UE_API virtual bool GetRerouteInput(FExpressionInput& OutInput) const override;
	//~ End UMaterialExpressionRerouteBase Interface
};
#endif // WITH_EDITOR

#undef UE_API
