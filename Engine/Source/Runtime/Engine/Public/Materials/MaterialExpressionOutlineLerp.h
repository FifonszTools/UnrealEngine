// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Materials/OutlineLerpParameterNames.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#endif // WITH_EDITOR
#include "MaterialExpressionOutlineLerp.generated.h"

#if WITH_EDITOR
/**
 * Blends the scene color with its outline-tinted version:
 *   Max(lerp(LineScale * Desaturate(SceneColor), SceneColor, Outline), 0)
 * With a temporal upscaler that supports it (TSR), the outline is accumulated separately from the color and recombined
 * after upscaling, which removes line flicker. Replaces a Lerp + Max pair in post process materials; must drive Emissive
 * Color directly.
 */
UCLASS(collapsecategories, hidecategories = Object, meta = (DisplayName = "Outline Lerp"), MinimalAPI)
class UMaterialExpressionOutlineLerp : public UMaterialExpressionCustomOutput
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "The scene color before the outline (Scene Texture PostProcessInput0 or a color derived from it)."))
	FExpressionInput SceneColor;

	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "Line coverage: 1 = no line, 0 = full line, fractional values allowed.\nWith a supporting upscaler only lines that follow the geometry (depth, normals) are stabilized; anything else in this input lags behind at the history rate: animated normal maps, flipbooks, material-ID edges, painted or texture-driven outlines."))
	FExpressionInput Outline;

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Multiplier of the desaturated color on the line: 0 = black line, 1 = desaturated scene color, > 1 brighter. May vary per pixel (water or vegetation masks). Clamped to Line Scale Max. Defaults to 'Const Line Scale' if not connected."))
	FExpressionInput LineScale;

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "0..1, used as a mask (>= 0.5). Where set, the outline history is clamped to the current frame's neighborhood every frame instead of accumulating (like Responsive AA): lines not tied to geometry (water ripples, animated normals) stop blurring and follow their motion; static lines in the region stay stable. Defaults to 0."))
	FExpressionInput Responsive;

	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "0..1, used as a mask (>= 0.5). Where set, the line is baked into the color and handled by the upscaler's color history, as it was without this node; the outline history receives no line there. For regions where the color path looks better (dense foliage edges). Defaults to 0."))
	FExpressionInput Bypass;

	/** Only used if Line Scale is not connected. */
	UPROPERTY(EditAnywhere, Category = OutlineLerp, meta = (OverridingInputProperty = "LineScale"))
	float ConstLineScale = 1.0f;

	UPROPERTY(EditAnywhere, Category = OutlineLerp, meta = (DisplayName = "Desaturation Fraction", ToolTip = "The Fraction of the Desaturation."))
	float DesaturationFraction = 0.0f;

	UPROPERTY(EditAnywhere, Category = OutlineLerp, meta = (ToolTip = "Custom luminance factors for the desaturation."))
	FLinearColor LuminanceFactors;

	UPROPERTY(EditAnywhere, Category = OutlineLerp, meta = (ClampMin = "0.001", ToolTip = "Largest Line Scale the graph produces (2.0 for the default outline material). Sets the precision of the stored line scale."))
	float LineScaleMax = 2.0f;

	UPROPERTY(EditAnywhere, Category = OutlineLerp, meta = (ClampMin = "0.0", ToolTip = "0 = off. Above this circle-of-confusion radius (pixels) the line is blended into the color and blurred by depth of field instead of being drawn sharp."))
	float FocusFadeRadius = 0.0f;

public:
	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual FText GetKeywords() const override { return FText::FromString(TEXT("outline lerp tsr")); }
	//~ End UMaterialExpression Interface

	bool ValidatePlacement(FString& OutError) const;

	//~ Begin UMaterialExpressionCustomOutput Interface
	virtual int32 GetNumOutputs() const override { return 4; }
	virtual FString GetFunctionName() const override { return TEXT("GetOutlineLerpOutput"); }
	virtual FString GetDisplayName() const override { return TEXT("OutlineLerp"); }
	//~ End UMaterialExpressionCustomOutput Interface

	/** The node's properties as material parameters of the owning material, read by the upscaler. */
	static FName GetLuminanceFactorsParameterName() { return UE::Materials::OutlineLerp::GetLuminanceFactorsParameterName(); }
	static FName GetDesaturationFractionParameterName() { return UE::Materials::OutlineLerp::GetDesaturationFractionParameterName(); }
	static FName GetLineScaleMaxParameterName() { return UE::Materials::OutlineLerp::GetLineScaleMaxParameterName(); }
	static FName GetFocusFadeRadiusParameterName() { return UE::Materials::OutlineLerp::GetFocusFadeRadiusParameterName(); }
};
#endif // WITH_EDITOR
