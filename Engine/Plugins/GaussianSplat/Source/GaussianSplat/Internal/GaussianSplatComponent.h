// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/SceneComponent.h"
#include "GaussianSplat.h"
#include "UObject/WeakObjectPtr.h"

#include "GaussianSplatComponent.generated.h"

#define UE_API GAUSSIANSPLAT_API

class IGaussianSplatRenderer;
class UGaussianSplatEditSession;

UCLASS(BlueprintType, PrioritizeCategories = "GaussianSplat", meta = (Valkyrie_DevelopmentStatus = "Experimental", UEFN_DevelopmentStatus = "Experimental"))
class UGaussianSplatComponent : public USceneComponent
{
	GENERATED_UCLASS_BODY()

public:

	UPROPERTY(EditAnywhere, Category = "GaussianSplat")
	TObjectPtr<UGaussianSplat> Asset;

	UPROPERTY(EditAnywhere, Category = "GaussianSplat", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float PointScaleFactor;

	UPROPERTY(EditAnywhere, Category = "GaussianSplat", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float OpacityScale;

	/**
	 * Option to preserve original SDR splats colors by inverting UE's tonemapper filmic tone curve.
	 * 
	 * The filmic curve inversion (with default blue correction) is approximated with a pre-baked LUT.
	 * Note that the more accurate standard ACES 2.0 inversion is not yet supported.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GaussianSplat", meta = (DisplayName = "Invert UE Tone Curve"))
	bool bInvertToneCurve;

	// 0 leaves the splat color untouched; 1 applies the full LUT inverse.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GaussianSplat", AdvancedDisplay, meta = (ClampMin = "0.0", ClampMax = "1.0", UIMin = "0.0", UIMax = "1.0", EditCondition = "bInvertToneCurve", EditConditionHides))
	float InverseToneCurveStrength;

	// When enabled, the tone-curve inversion also undoes UE's default expand-gamut step.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GaussianSplat", AdvancedDisplay, meta = (DisplayName = "Invert Default Expand Gamut", EditCondition = "bInvertToneCurve", EditConditionHides))
	bool bInvertExpandGamut;

public:

	UE_API bool HasValidSplatData() const;

	/** Sets the relative rotation and scale to the Asset's LocalRotation and LocalScale. Does nothing if Asset is not valid. */
	UE_API void ApplyAssetLocalTransform();

	//~ Begin UActorComponent interface
	UE_API virtual void OnRegister() override;
	UE_API virtual void OnUnregister() override;
	//~ End UActorComponent interface

#if WITH_EDITOR
	//~ Begin UObject interface
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	//~ End UObject interface
#endif

#if WITH_EDITORONLY_DATA
	// Returns the edit session whose edits this component draws while it shows the session's source preview, or null.
	UGaussianSplatEditSession* GetEditSession() const { return EditSession.Get(); }

	// Sets the session returned by GetEditSession. Called by UGaussianSplatEditSession.
	void SetEditSession(UGaussianSplatEditSession* InEditSession);

	// Records that the edits drawn by this component changed: its edit session's edits, or the session itself.
	void MarkEditPreviewChanged() const { bEditPreviewChanged = true; }

	// Returns whether the edits changed since the last call, and clears the flag.
	bool ConsumeEditPreviewChanged() const
	{
		const bool bChanged = bEditPreviewChanged;
		bEditPreviewChanged = false;
		return bChanged;
	}
#endif

private:
	/** The renderer chosen at OnRegister; cleared on OnUnregister. Lifetime owned by the renderer's module. */
	IGaussianSplatRenderer* ActiveRenderer = nullptr;

#if WITH_EDITORONLY_DATA
	TWeakObjectPtr<UGaussianSplatEditSession> EditSession;
	mutable bool bEditPreviewChanged = false;
#endif
};

#undef UE_API
