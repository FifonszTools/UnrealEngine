// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#if WITH_EDITOR
#include "Materials/MaterialExpressionCustomOutput.h"
#endif // WITH_EDITOR
#include "MaterialExpressionTranslucentShadowBlurRadius.generated.h"

// Editor only, like the other custom outputs: UMaterialExpressionCustomOutput lives in the editor MaterialBuild module.
#if WITH_EDITOR
/**
* Blurs the dynamic shadows (shadow maps and virtual shadow maps) received by translucent materials.
* Shadows are sampled around the pixel, in the local tangent plane, at a blue noise rotated offset of Radius cm.
* Only supported by the desktop renderer (forward lighting of translucent materials, Substrate and legacy).
* Ignored on mobile and on opaque and masked materials.
* Requires the r.Translucent.UsesShadowBlurRadius project setting to be set (enabled by default), otherwise ignored.
* Ignored when VSM Translucent Light Shadow Quality is > 0 since in this case a tracing is done to match the light shape/radius.
*/
UCLASS(collapsecategories, hidecategories=Object, meta = (DisplayName = "Translucent Shadow Blur Radius"), MinimalAPI)
class UMaterialExpressionTranslucentShadowBlurRadius : public UMaterialExpressionCustomOutput
{
	GENERATED_UCLASS_BODY()

	/**
	* Shadow blur radius in cm, in the local tangent plane. 0 disables the blur.
	*/
	UPROPERTY()
	FExpressionInput Radius;

	/** Blur the dynamic shadows of the directional light (shadow maps and virtual shadow map). Compiled out when disabled. */
	UPROPERTY(EditAnywhere, Category = TranslucentShadowBlur, meta = (DisplayName = "Enable for directional light"))
	uint32 bEnableForDirectionalLight : 1;

	/** Blur the dynamic shadows of the local lights (virtual shadow maps). Compiled out when disabled. */
	UPROPERTY(EditAnywhere, Category = TranslucentShadowBlur, meta = (DisplayName = "Enable for local lights"))
	uint32 bEnableForLocalLights : 1;

public:
	//~ Begin UMaterialExpression Interface
	virtual void Build(FMaterialEmitter& Emitter) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override;
	//~ End UMaterialExpression Interface

	//~ Begin UMaterialExpressionCustomOutput Interface
	virtual int32 GetNumOutputs() const override;
	virtual FString GetFunctionName() const override;
	virtual FString GetDisplayName() const override;
	//~ End UMaterialExpressionCustomOutput Interface
};
#endif // WITH_EDITOR
