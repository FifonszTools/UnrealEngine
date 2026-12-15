// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WaterGeneration.h"
#include "Containers/Array.h"
#include "DynamicData/WaterInputsProxy.h"
#include "DynamicData/WaterPlacedRenderTarget.h"
#include "DynamicData/WaterRenderTargetInputDispatch.h"
#include "Inputs/WaterInputDispatchData.h"
#include "Sim/WaterViewCentricSimulationStage.h"

class FWaterStageHeightfield;
class FWaterInputDisplacementFromHeightfieldProxy;
struct FWaterRenderTargetVisibleInput;

/** Stage identity and shared generation resources accompany the render-target input dispatch data. */
struct FWaterHeightfieldInputDispatchData : FWaterInputDispatchData
{
	using FStageType = FWaterStageHeightfield;

	/** Initialize heightfield input dispatch data. */
	explicit FWaterHeightfieldInputDispatchData(const FWaterGenerationContext& InContext);

	FWaterRenderTargetInputDispatchData RenderTarget;
	const FWaterGenerationContext& Context;
	double SimulationTime = 0.0;
};

/** Per-view heightfield resources; lifetime and scheduling metadata are supplied by the simulation base. */
struct FWaterHeightfieldViewSimulation : FWaterViewSimulation
{
	/** History and prepared output for this view. */
	FWaterPlacedRenderTarget Target;

	/** Persistent per-view input that exposes this simulation to displacement generation. */
	TSharedPtr<FWaterInputDisplacementFromHeightfieldProxy> DisplacementInput;

	/** Unregisters the displacement input when the view simulation is discarded. */
	FWaterInputHandle InputHandle;

	/** Elapsed fixed-step time used to evaluate authored sources. */
	double SimulationTime = 0.0;
};

/** Camera-following height/velocity wave simulation, updated at 60 Hz from authored inputs. */
class FWaterStageHeightfield final : public TWaterViewCentricSimulationStage<FWaterStageHeightfield, FWaterHeightfieldViewSimulation>
{
public:
	/** Return the heightfield stage type. */
	static const FWaterStageType& StaticType();
	static constexpr int32 Order = WaterStageOrder::Heightfield;

	/** Whether this simulation and its required atlas are enabled. Callable on either thread. */
	static bool IsEnabled();

	//~ Begin IWaterRenderStage interface
	virtual void Update_GameThread(const FWaterStageUpdateContext& Context) override;
	virtual void Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context) override;
	virtual void Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility) override;
	//~ End IWaterRenderStage interface

private:
	using FViewSimulation = FWaterHeightfieldViewSimulation;

	/** Advance heightfield for one view through its pending simulation steps. */
	void RenderView(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, double& SimulationTime);

	/** Advance heightfield by one fixed step and apply authored inputs. */
	void SimulateStep(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, TConstArrayView<FWaterRenderTargetVisibleInput> VisibleInputs, double SimulationTime);
};
