// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "Misc/Guid.h"
#include "Curves/CurveLinearColor.h"
#include "Curves/CurveFloat.h"
#include "ToonProfile.generated.h"

#define UE_API RENDERASSETS_API

class UTexture;
class UTexture2D;

UENUM(ScriptPackage=Engine)
enum class EToonProfileSpecularIndirectReflectionCubemapTextureMode : uint8
{
	World,
	View,
};

// Struct with all the settings we want in UToonProfile, separate to make it easer to pass this data around in the engine.
USTRUCT(BlueprintType, ScriptPackage=Engine)
struct FToonProfileStruct
{
	GENERATED_USTRUCT_BODY()

	/**
	* Defines the diffuse ramp.
	*/
	UPROPERTY(Category = "Diffuse", EditAnywhere, meta = (AllowZoomOutput = "false", ShowZoomButtons = "false", ViewMinInput = "0", ViewMaxInput = "1", ViewMinOutput = "0", ViewMaxOutput = "1", TimelineLength = "1", ShowInputGridNumbers="false", ShowOutputGridNumbers="false"))
	FRuntimeCurveLinearColor DiffuseRamp;

	/**
	 * The texture containing ramp offset for diffuse. It is recommended for it to be grey scale level in [0, 1], internally remapped to [-1, 1] for positive and negative offset. A distance field is recommended.
	 */
	UPROPERTY(Category = "Diffuse", EditAnywhere)
	TObjectPtr<UTexture> DiffuseRampOffsetTexture;

	/**
	 * The strength of the offset applied by the ramp offset texture to the diffuse ramp.
	 */
	UPROPERTY(Category = "Diffuse", EditAnywhere, meta = (UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0))
	float DiffuseRampOffsetStrength;

	/**
	 * The multiplier applied on UVs before sampling.
	 */
	UPROPERTY(Category = "Diffuse", EditAnywhere, meta = (UIMin = 1.0, UIMax = 100.0, ClampMin = 1.0, SliderExponent = 2.0))
	float DiffuseRampOffsetSize;

	/**
	* Defines the specular ramp.
	*/
	UPROPERTY(Category = "Specular", EditAnywhere, meta = (AllowZoomOutput = "false", ShowZoomButtons = "false", ViewMinInput = "0", ViewMaxInput = "1", ViewMinOutput = "0", ViewMaxOutput = "1", TimelineLength = "1", ShowInputGridNumbers="false", ShowOutputGridNumbers="false"))
	FRuntimeCurveLinearColor SpecularRamp;

	/**
	 * The texture containing ramp offset for specular. It is recommended for it to be grey scale level in [0, 1], internally remapped to [-1, 1] for positive and negative offset. A distance field is recommended.
	 */
	UPROPERTY(Category = "Specular", EditAnywhere)
	TObjectPtr<UTexture> SpecularRampOffsetTexture;

	/**
	 * The strength of the offset applied by the ramp offset texture to the specular ramp.
	 */
	UPROPERTY(Category = "Specular", EditAnywhere, meta = (UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0))
	float SpecularRampOffsetStrength;

	/**
	 * The multiplier applied on UVs before sampling.
	 */
	UPROPERTY(Category = "Specular", EditAnywhere, meta = (UIMin = 1.0, UIMax = 100.0, ClampMin = 1.0, SliderExponent = 2.0))
	float SpecularRampOffsetSize;

	/**
	* Defines how deep light will penetrate inside the model for the shadow map occluder distance. 
	* This is effectively the extinction (unit=1/meter) of the virtual mesh medium. A value of 1 means that exp(-1)=36% of the energy will remain after 1 meter.
	*/
	UPROPERTY(Category = "Shadow", EditAnywhere, meta = (DisplayName = "Shadow Extinction", UIMin = 0.0, UIMax = 10.0, ClampMin = 0.0, ClampMax = 100.0, SliderExponent = 2.0))
	float ShadowExtinctionCoefficient;

	/**
	* Defines the curve distribution used to control how the four channels for the shadow hatching pattern texture are distributed along the evaluated shadow/transmittance.
	* Shadow/Transmittance => Shadow hatching ramp evaluation => Value is used to interpolate the shadow hatching pattern RGBA channels (1.0 maps to white, 0.75 to R, 0.5 to G, 0.25 to B, 0.0 to A)
	*/
	UPROPERTY(Category = "Shadow", EditAnywhere, meta = (AllowZoomOutput = "false", ShowZoomButtons = "false", ViewMinInput = "0", ViewMaxInput = "1", ViewMinOutput = "0", ViewMaxOutput = "1", TimelineLength = "1", ShowInputGridNumbers = "false", ShowOutputGridNumbers = "false"))
	FRuntimeFloatCurve ShadowHatchingPatternDistributionRamp;

	/**
	 * The shadow texture defining the hatching pattern applied to the grey scale shadow. 
	 * R applied first close onto the lit front surface and progressively G, B and A channels lerped when away from the lit front surface as the shadow/transmittance gets darker.
	 * Typically R, G, B and A would have light to bold hatching bHasDiffuseDitherPatternTexturepattern.
	 */
	UPROPERTY(Category = "Shadow", EditAnywhere)
	TObjectPtr<UTexture> ShadowHatchingPatternTexture;

	/**
	 * The multiplier applied on UVs before sampling.
	 */
	UPROPERTY(Category = "Shadow", EditAnywhere, meta = (UIMin = 1.0, UIMax = 100.0, ClampMin = 1.0, SliderExponent = 2.0))
	float ShadowHatchingPatternSize;

	/**
	 * The uniform strength of the shadow hatching pattern.
	 */
	UPROPERTY(Category = "Shadow", EditAnywhere, meta = (UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0))
	float ShadowHatchingPatternStrength;

	/**
	 * The color lighting fades to as it gets shadowed. Direct diffuse and specular lighting are multiplied by lerp(ShadowColor, 1, Transmittance).
	 * Black means a regular shadow.
	 * Ignored (treated as black) when "Diffuse Ramp Includes Shadow" is enabled or when r.Substrate.Experimental.ToonUnifiedDiffuse=1.
	 * Performance: a non-black color disables the fully-shadowed lighting early out, so every light affecting a pixel using this profile is evaluated even where it is fully shadowed.
	 * Default: black. Range for each RGB component is [0, 1].
	 */
	UPROPERTY(Category = "Shadow", EditAnywhere, meta = (HideAlphaChannel))
	FLinearColor ShadowColor;

	/**
	 * The scale the diffuse global illumination contribution.
	 */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Diffuse Indirect Scale", UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0))
	float DiffuseIndirectScale;

	/**
	 * The scale the specular global illumination contribution.
	 */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Specular Indirect Scale", UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0))
	float SpecularIndirectScale;

	/**
	 * The diffuse curve applied on the environment lighting, using the main directional light for directionality.
	 */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Environment Diffuse Ramp", AllowZoomOutput = "false", ShowZoomButtons = "false", ViewMinInput = "0", ViewMaxInput = "1", ViewMinOutput = "0", ViewMaxOutput = "1", TimelineLength = "1", ShowInputGridNumbers = "false", ShowOutputGridNumbers = "false"))
	FRuntimeCurveLinearColor EnvDiffuseRamp;

	/**
	 * The specular curve applied on the environment lighting, using the main directional light for directionality.
	 */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Environment Specular Ramp", AllowZoomOutput = "false", ShowZoomButtons = "false", ViewMinInput = "0", ViewMaxInput = "1", ViewMinOutput = "0", ViewMaxOutput = "1", TimelineLength = "1", ShowInputGridNumbers = "false", ShowOutputGridNumbers = "false"))
	FRuntimeCurveLinearColor EnvSpecularRamp;

	/** Cubemap to use for extra reflection control. Requires r.Substrate.Experimental.ToonGIReflection=1. */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Specular Indirect Reflection Cubemap"))
	TObjectPtr<class UTextureCube> SpecularIndirectReflectionCubemapTexture;

	/** Whether the cubemap uses World or view aligned reflections. Requires r.Substrate.Experimental.ToonGIReflection=1. */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Specular Indirect Reflection Cubemap Mode", UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0, ClampMax = 1.0))
	EToonProfileSpecularIndirectReflectionCubemapTextureMode SpecularIndirectReflectionCubemapTextureMode;

	/** 2D texture to use for extra reflection control. The texture should use spherical mapping. Requires r.Substrate.Experimental.ToonGIReflection=1. */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Specular Indirect Reflection 2D Texture"))
	TObjectPtr<class UTexture2D> SpecularIndirectReflection2DTexture;

	/** Make the Specular Indirect Reflection Texture weight the regular GI contribution when 0 or additive when 1. Requires r.Substrate.Experimental.ToonGIReflection=1. */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Specular Indirect Reflection Texture Additive", UIMin = 0.0, UIMax = 1.0, ClampMin = 0.0, ClampMax = 1.0))
	float SpecularIndirectReflectionTextureAdditive;

	/** Scale the Specular Indirect Reflection Texture contribution. Requires r.Substrate.Experimental.ToonGIReflection=1. */
	UPROPERTY(Category = "Global Illumination", EditAnywhere, meta = (DisplayName = "Specular Indirect Reflection Texture Color", UIMin = 0.0, ClampMin = 0.0))
	FLinearColor SpecularIndirectReflectionTextureColor;

	/**
	 * Experimental. Include shadows as part of the unified diffuse ramp evaluation.
	 * When enabled, "Shadow Color" is ignored (treated as black).
	 */
	UPROPERTY(Category = "Experimental", EditAnywhere, meta = (DisplayName = "Diffuse Ramp Includes Shadow"))
	uint8 bDiffuseRampIncludeShadow : 1;

	UE_API FToonProfileStruct();

	void Invalidate()
	{
		*this = FToonProfileStruct();
	}

	float GetShadowExtinctionCoefficientInInvCentimeter() const
	{
		// Convert from 1/m to 1/cm
		return ShadowExtinctionCoefficient * (1.0f / 100.0f);
	}

	/**
	 * Whether ShadowColor is rendered. It is treated as black when the diffuse ramp includes the shadow or
	 * r.Substrate.Experimental.ToonUnifiedDiffuse is on (shadowed lights carry no weight there), so the editor greys it out then.
	 */
	UE_API bool IsShadowColorSupported() const;
};

/**
 * Toon profile asset, can be specified at a material. 
 * Don't change at runtime. All properties in here are per material.
 */
UCLASS(autoexpandcategories = ToonProfile, MinimalAPI, ScriptPackage=Engine, meta = (DevelopmentStatus = "Experimental"))
class UToonProfile : public UObject
{
	GENERATED_UCLASS_BODY()

	UPROPERTY(Category = UToonProfile, EditAnywhere, meta = (ShowOnlyInnerProperties))
	struct FToonProfileStruct Settings;

	UPROPERTY()
	FGuid Guid;

	//~ Begin UObject Interface
	virtual void BeginDestroy() override;
	virtual void PostLoad() override;
	virtual void PostDuplicate(EDuplicateMode::Type DuplicateMode) override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual bool CanEditChange(const FProperty* InProperty) const override;
#endif
	//~ End UObject Interface

#if WITH_EDITOR
	struct FCurveBinding
	{
		FDelegateHandle OnUpdateCurveDelegateHandle;
		TWeakObjectPtr<UCurveBase> Curve; // Keep a weak pointer to the curve to know from which curve we should remove the delegate.
	};
	FCurveBinding DiffuseRampCurveBinding;
	FCurveBinding EnvDiffuseRampCurveBinding;
	FCurveBinding SpecularRampCurveBinding;
	FCurveBinding EnvSpecularRampCurveBinding;
	FCurveBinding ShadowHatchingRampCurveBinding;
	void RemoveCurveDelegateHandle();
	void UpdateCurveDelegateHandle();
#endif
};

#undef UE_API
