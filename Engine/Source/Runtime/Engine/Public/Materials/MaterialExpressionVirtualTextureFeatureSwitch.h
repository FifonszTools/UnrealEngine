// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "MaterialValueType.h"
#include "MaterialValueType.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionVirtualTextureFeatureSwitch.generated.h"

#if WITH_EDITOR
/** Material output expression to switch logic according to whether virtual texturing is supported on this project, platform and feature level. */
UCLASS(collapsecategories, hidecategories = Object)
class UMaterialExpressionVirtualTextureFeatureSwitch : public UMaterialExpression
{
	GENERATED_BODY()

public:

	/** Used if virtual texture is not supported. */
	UPROPERTY()
	FExpressionInput No;

	/** Used if virtual texture is supported. */
	UPROPERTY()
	FExpressionInput Yes;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override { return MCT_Unknown; }
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override { return MCT_Unknown; }
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;

	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
