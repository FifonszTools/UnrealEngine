// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RenderingThread.h"
#include "RHI.h"
#include "RHITextureReference.h"
#include "WaterCommon.h"
#include "Sim/WaterFoamSimulation.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "Inputs/WaterInputProxy.h"
#include "Templates/SharedPointer.h"

/** Shared displacement routing and direction data for concrete wave generators. */
class FWaterInputWavesProxy : public FWaterInputProxy
{
public:
	virtual TConstArrayView<FWaterStageTypeId> GetSupportedStages() const override { return FoamGenerationStrength > 0.0f ? GetWaterStageTypes<FWaterStageDisplacement, FWaterStageFoam>() : GetWaterStageTypes<FWaterStageDisplacement>(); }
	virtual bool UsesBlend(FWaterStageTypeId StageType) const override { return false; }

	void SetCenter(const FVector& InCenter) { Center = InCenter; }
	void SetFlipDirection(bool bInFlipDirection) { bFlipDirection = bInFlipDirection; }

public:
	/** Gerstner attenuation depth in cm, overridden by the owning water body. */
	float TargetWaveMaskDepth = UE::Water::DefaultTargetWaveMaskDepth;

	/** Zero excludes this wave input from foam generation. */
	float FoamGenerationStrength = 1.0f;

	/** How the generator obtains its wave direction. */
	EWaterWaveDirectionMode DirectionMode = EWaterWaveDirectionMode::Directional;

	/** Unit XY heading for Directional mode. */
	FVector2f Direction = FVector2f(1, 0);

	/** Streaming-aware reference for shader binding. Read only on the render thread after publication. */
	FRHITexture* GetDirectionTexture_RenderThread() const { check(IsInRenderingThread()); return DirectionTexture ? DirectionTexture->GetReference() : nullptr; }

protected:
	/** World-space center for radial wave directions. */
	FVector Center = FVector::ZeroVector;

	/** Reverses radial, spline or flow-aligned directions. */
	bool bFlipDirection = false;

private:
	friend struct FWaterInputDirectionSettings;

	/** Shared with the initialization command so discarding an unpublished proxy is safe. Render-thread contents only. */
	TSharedPtr<FTextureReferenceRHIRef, ESPMode::ThreadSafe> DirectionTexture;
};
