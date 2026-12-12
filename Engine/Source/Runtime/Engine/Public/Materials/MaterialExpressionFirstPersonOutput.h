// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionCustomOutput.h"
#endif // WITH_EDITOR
#include "MaterialExpressionFirstPersonOutput.generated.h"

#if WITH_EDITOR
/** Material output expression for writing first person rendering properties. */
UCLASS(MinimalAPI, collapsecategories, hidecategories = Object)
class UMaterialExpressionFirstPersonOutput : public UMaterialExpressionCustomOutput
{
	GENERATED_UCLASS_BODY()

	/** Interpolates between world space and first person space. Valid range is [0, 1], from world space to first person space. */
	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Interpolates between world space and first person space. Valid range is [0, 1], from world space to first person space. Defaults to 'ConstFirstPersonInterpolationAlpha' if not specified."))
	FExpressionInput FirstPersonInterpolationAlpha;

	/** Only used if FirstPersonInterpolationAlpha is not hooked up. Interpolates between world space and first person space. Valid range is [0, 1], from world space to first person space. */
	UPROPERTY(EditAnywhere, Category = "First Person", meta = (OverridingInputProperty = "FirstPersonInterpolationAlpha", UIMin = 0.0f, UIMax = 1.0f, ClampMin = 0.0f, ClampMax = 1.0f))
	float ConstFirstPersonInterpolationAlpha = 1.0f;

public:
	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;

	//~ End UMaterialExpression Interface

	//~ Begin UMaterialExpressionCustomOutput Interface
	virtual int32 GetNumOutputs() const override;
	virtual FString GetFunctionName() const override;
	virtual FString GetDisplayName() const override;
	virtual bool NeedsPreviousFrameEvaluation() override { return true; }
	virtual EShaderFrequency GetShaderFrequency(uint32 OutputIndex) override { return SF_Vertex; }
	//~ End UMaterialExpressionCustomOutput Interface
};
#endif // WITH_EDITOR
