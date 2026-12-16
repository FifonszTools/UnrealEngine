// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WaterGeneration.h"
#include "DynamicData/WaterPlacedRenderTarget.h"
#include "DynamicData/WaterRenderTargetInputDispatch.h"
#include "Inputs/WaterInputDispatchData.h"
#include "Sim/WaterViewCentricSimulationStage.h"

class FWaterStageFoam;
struct FWaterDataAtlasData;
struct FWaterRenderTargetVisibleInput;

/** Stage identity and shared generation resources accompany the render-target input dispatch data. */
struct FWaterFoamInputDispatchData : FWaterInputDispatchData
{
	using FStageType = FWaterStageFoam;

	/** Initialize foam input dispatch data. */
	explicit FWaterFoamInputDispatchData(const FWaterGenerationContext& InContext);

	FWaterRenderTargetInputDispatchData RenderTarget;
	const FWaterGenerationContext& Context;

	// Borrowed wave evaluation metadata; foam never reads the displacement atlas texture.
	const FWaterDataAtlasData* ShapeAtlas = nullptr;
	const FWaterDataAtlasData* NormalsAtlas = nullptr;
	int32 ZoneIndex = INDEX_NONE;
	float DeltaTime = 0.0f;
	float GenerationStrength = 0.0f;
	float PinchThreshold = 0.0f;
	float UnresolvedVarianceScale = 0.0f;
};

/** Per-view foam resources; lifetime and scheduling metadata are supplied by the simulation base. */
struct FWaterFoamViewSimulation : FWaterViewSimulation
{
	/** History and prepared output for this view. */
	FWaterPlacedRenderTarget Target;
};

/** Camera-following foam, updated at a fixed rate from wave sources and authored inputs. */
class FWaterStageFoam final : public TWaterViewCentricSimulationStage<FWaterStageFoam, FWaterFoamViewSimulation>
{
public:
	/** Return the foam stage type. */
	WATER_API static const FWaterStageType& StaticType();
	static constexpr int32 Order = WaterStageOrder::Foam;

	/** Whether this simulation and its required atlas are enabled. Callable on either thread. */
	static bool IsEnabled();

	//~ Begin IWaterRenderStage interface
	virtual void Update_GameThread(const FWaterStageUpdateContext& Context) override;
	virtual void Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context) override;
	virtual void Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility) override;
	//~ End IWaterRenderStage interface

private:
	friend class FWaterFoamDisableTest;

	// Only accessed on the game thread; avoid queuing a reset on every disabled frame.
	bool bWasEnabled = true;

	using FViewSimulation = FWaterFoamViewSimulation;

	/** Advance foam for one view through its pending simulation steps. */
	void RenderView(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target);

	/** Advance foam by one fixed step and apply authored inputs. */
	void SimulateStep(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, TConstArrayView<FWaterRenderTargetVisibleInput> VisibleInputs);
};
