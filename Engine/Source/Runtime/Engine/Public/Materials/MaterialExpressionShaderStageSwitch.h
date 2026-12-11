// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "RHIDefinitions.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpression.h"
#endif // WITH_EDITOR
#include "MaterialExpressionShaderStageSwitch.generated.h"

#if WITH_EDITOR
UCLASS(collapsecategories, hidecategories = Object, MinimalAPI)
class UMaterialExpressionShaderStageSwitch : public UMaterialExpression
{
	GENERATED_BODY()

public:

	static inline bool ShouldUsePixelShaderInput(EShaderFrequency InShaderFrequency)
	{
		// Compute is considered pixel shader here, as the majority of material behavior that depends on pixel shader also allows compute shader
		return (InShaderFrequency == SF_Pixel || InShaderFrequency == SF_Compute);
	}

	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "Input will be used in pixel (or compute) shader stages"))
	FExpressionInput PixelShader;

	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "Input will be in vertex (or tessellation) shader stages"))
	FExpressionInput VertexShader;

	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual FBuildParams GetBuildParams() const override { return UMaterialExpression::GetBuildParams().EnableOnDemandInputRequest(); }
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual FText GetKeywords() const override { return FText::FromString(TEXT("vertex pixel shader")); }

	//~ End UMaterialExpression Interface
};
#endif // WITH_EDITOR
