// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WaterGeneration.h"
#include "DynamicData/WaterPlacedRenderTarget.h"
#include "DynamicData/WaterRenderTargetInputDispatch.h"
#include "DynamicData/WaterRenderTargetViewArray.h"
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

	/** Reserves the output slices and placements needed by scene and view bindings. */
	virtual void Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context) override;

	/** Advances writer simulations and copies their final outputs to the published array. */
	virtual void Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility) override;

	/** Selects the view's foam slice or the nearest available writer in its zone. */
	virtual void BindView_RenderThread(const FSceneView& View, int32 ZoneIndex, TArrayView<FVector4f> OutViewSlots) const override;

	/** Binds the published foam array when simulation output is available. */
	virtual void BindScene_RenderThread(FRDGBuilder& GraphBuilder, FWaterSceneParameters& OutParameters) const override;
	//~ End IWaterRenderStage interface

private:
	friend class FWaterFoamDisableTest;

	using FViewSimulation = FWaterFoamViewSimulation;

	/** Releases the published array together with the simulation histories. */
	virtual void ResetSimulations() override;

	/** Foam textures and placements shared by writer and reader views. */
	FWaterRenderTargetViewArray ViewArray;

	/** Advance foam for one view through its pending simulation steps. */
	void RenderView(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target);

	/** Advance foam by one fixed step and apply authored inputs. */
	void SimulateStep(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, TConstArrayView<FWaterRenderTargetVisibleInput> VisibleInputs);
};
