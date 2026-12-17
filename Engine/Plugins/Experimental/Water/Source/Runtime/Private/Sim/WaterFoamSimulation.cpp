// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Sim/WaterFoamSimulation.h"

#include "GlobalShader.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "WaterFoamUpdateCS.h"
#include "WaterProfiling.h"
#include "WaterSceneExtension.h"
#include "WaterSceneParameters.h"
#include "WaterViewDataDefinitions.h"
#include "Containers/Array.h"
#include "DynamicData/WaterDataAtlas.h"
#include "DynamicData/WaterRenderData.h"
#include "DynamicData/WaterRenderTargetInputs.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "HAL/IConsoleManager.h"
#include "Inputs/WaterInputProxy.h"

namespace WaterFoamSimulation
{
	static constexpr double StepTime = 1.0 / 30.0;
	// Picked a reasonable value. At less than 15fps, foam simulation will slow down (instead of adding more compute cost).
	static constexpr int32 MaxStepsPerFrame = 2;

	static TAutoConsoleVariable<int32> CVarWaterFoamEnable(
		TEXT("r.Water.Foam.Enable"),
		0,
		TEXT("Enable water foam simulation (0: disabled, 1: enabled). The simulation uses wave inputs and only runs when the water atlas is enabled (r.Water.Atlas.Enable)."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<int32> CVarWaterFoamResolution(
		TEXT("r.Water.Foam.Resolution"),
		512,
		TEXT("Resolution of the foam simulation texture, clamped to 128-2048 and rounded up to a multiple of 8."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamWorldExtent(
		TEXT("r.Water.Foam.WorldExtent"),
		1600.0f,
		TEXT("Base world extent of foam simulation in cm (at 1m altitude, default 16m)"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamAltitudeScale(
		TEXT("r.Water.Foam.AltitudeScale"),
		0.33f,
		TEXT("Scale factor for foam extent based on viewer altitude above 1m"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamFadeRate(
		TEXT("r.Water.Foam.FadeRate"),
		0.15f,
		TEXT("Foam fade rate per second (0-1, higher = faster fade)"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamGenerationStrength(
		TEXT("r.Water.Foam.GenerationStrength"),
		30.0f,
		TEXT("Wave foam generation rate per second"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamPinchThreshold(
		TEXT("r.Water.Foam.PinchThreshold"),
		0.7f,
		TEXT("Threshold for pinch detection to generate foam"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamUnresolvedVarianceScale(
		TEXT("r.Water.Foam.UnresolvedVarianceScale"),
		1.0f,
		TEXT("Scale unresolved FFT slope variance as a foam compression proxy, including each input's chop squared. 0 uses resolved compression only."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterFoamForwardShift(
		TEXT("r.Water.Foam.ForwardShift"),
		0.5f,
		TEXT("Shift the sim domain forward along the viewer's horizontal forward vector, as a fraction of the sim half extent"),
		ECVF_RenderThreadSafe);
}

IMPLEMENT_GLOBAL_SHADER(FWaterFoamUpdateCS, "/Plugin/Water/Private/DynamicData/WaterFoamUpdate.usf", "MainCS", SF_Compute);

const FWaterStageType& FWaterStageFoam::StaticType()
{
	static const FWaterStageType Type(TEXT("Foam"));
	return Type;
}

FWaterFoamInputDispatchData::FWaterFoamInputDispatchData(const FWaterGenerationContext& InContext)
	: FWaterInputDispatchData(GetWaterStageTypeId<FStageType>()), Context(InContext)
{
}

bool FWaterStageFoam::IsEnabled()
{
	return WaterAtlasLayout::IsAtlasEnabled() && WaterFoamSimulation::CVarWaterFoamEnable.GetValueOnAnyThread() != 0;
}

void FWaterStageFoam::Update_GameThread(const FWaterStageUpdateContext& Context)
{
	ResetIfDisabled_GameThread(Context, IsEnabled());
}

void FWaterStageFoam::BindView_RenderThread(const FSceneView& View, int32 ZoneIndex, TArrayView<FVector4f> OutViewSlots) const
{
	OutViewSlots[WATER_VIEW_SLOT_FOAM] = FVector4f(0.0f, 0.0f, 10000.0f, -1.0f);
	OutViewSlots[WATER_VIEW_SLOT_MISC].W = 0.0f;

	if (ZoneIndex == INDEX_NONE)
	{
		return;
	}

	// Use the published placement: on frames without an update, it can lag behind the camera.
	if (const FWaterPlacedRenderTargetState* State = ViewArray.FindStateForView(View.GetViewKey(), ZoneIndex, FVector2D(View.ViewMatrices.GetViewOrigin())))
	{
		const FVector2D RelativePosition = State->Placement.WorldPosition + FVector2D(View.ViewMatrices.GetPreViewTranslation());
		OutViewSlots[WATER_VIEW_SLOT_FOAM] = FVector4f(RelativePosition.X, RelativePosition.Y, State->Placement.WorldExtent, (float)State->Placement.ZoneIndex);
		OutViewSlots[WATER_VIEW_SLOT_MISC].W = (float)State->SliceIndex;
	}
}

void FWaterStageFoam::BindScene_RenderThread(FRDGBuilder& GraphBuilder, FWaterSceneParameters& OutParameters) const
{
	if (ViewArray.GetTexture())
	{
		OutParameters.FoamTextures = RegisterExternalTexture(GraphBuilder, ViewArray.GetTexture(), TEXT("WaterFoam.Views"));
	}
}

void FWaterStageFoam::ResetSimulations()
{
	TWaterViewCentricSimulationStage::ResetSimulations();
	ViewArray.Reset();
}

void FWaterStageFoam::Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context)
{
	const FWaterStageDisplacement* DisplacementStage = Context.FindStage<FWaterStageDisplacement>();
	if (!DisplacementStage || !DisplacementStage->GetDisplacementData() || WaterFoamSimulation::CVarWaterFoamEnable.GetValueOnRenderThread() == 0)
	{
		ResetSimulations();
		return;
	}

	FWaterRenderTargetDesc Desc;
	Desc.Name = TEXT("WaterFoam");
	Desc.Resolution = FMath::Clamp(WaterFoamSimulation::CVarWaterFoamResolution.GetValueOnRenderThread(), 128, 2048);
	Desc.Format = PF_R8;
	Desc.bHistory = true;
	Desc.Resolution = WaterRenderTarget::AlignResolution(Desc.Resolution);

	PruneSimulations(Context.GetStaticInfo());

	// PrepareViews only visits the current view family, but the foam array includes every retained view.
	// Resize and clear their targets together because all slices must have the same resolution.
	for (TPair<uint32, FViewSimulation>& Entry : Simulations)
	{
		FViewSimulation& Simulation = Entry.Value;
		const FWaterRenderTargetPlacement PreviousPlacement = Simulation.Target.GetPreviousPlacement();
		if (Simulation.Target.Configure(Desc))
		{
			Simulation.Clock.Reset();
			Simulation.Target.PrepareOutput(GraphBuilder, PreviousPlacement, 0, true);
		}
	}

	PrepareViews(Context, [&GraphBuilder, &Context, &Desc](const FSceneView& View, FViewSimulation& Simulation, bool bReset, double WaterLevelZ)
	{
		const int32 ZoneIndex = Simulation.ZoneIndex;
		FWaterPlacedRenderTarget& Target = Simulation.Target;
		const bool bReallocated = Target.Configure(Desc);

		bReset |= bReallocated;

		if (bReset)
		{
			Simulation.Clock.Reset();
		}

		const int32 NumUpdates = Simulation.Clock.AccumulateTime(View.Family->FrameCounter, Context.GetStaticInfo().Global.Time, WaterFoamSimulation::StepTime, WaterFoamSimulation::MaxStepsPerFrame);

		const FWaterSimulationPlacementSettings PlacementSettings{
			WaterFoamSimulation::CVarWaterFoamWorldExtent.GetValueOnRenderThread(),
			WaterFoamSimulation::CVarWaterFoamAltitudeScale.GetValueOnRenderThread(),
			WaterFoamSimulation::CVarWaterFoamForwardShift.GetValueOnRenderThread()};

		const FWaterRenderTargetPlacement Placement = WaterSimulation::ComputePlacement(View, WaterLevelZ, ZoneIndex, Target.GetResolution(), PlacementSettings);

		Target.PrepareOutput(GraphBuilder, Placement, NumUpdates, bReset);
	});

	// Reserve the final textures and array slices before scene/view bindings are built. Rendering fills them later.
	TArray<FWaterRenderTargetViewOutput> Outputs;
	for (const TPair<uint32, FViewSimulation>& Entry : Simulations)
	{
		Outputs.Add({Entry.Key, Entry.Value.Target.GetOutput()});
	}

	ViewArray.Prepare(TEXT("WaterFoam.Views"), Outputs);
}

void FWaterStageFoam::Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility)
{
	if (Simulations.IsEmpty())
	{
		return;
	}

	for (const FSceneView* View : Context.GetWriterViews())
	{
		if (FViewSimulation* Simulation = Simulations.Find(View->GetViewKey()))
		{
			RenderView(GraphBuilder, Context, *View, Simulation->Target);
		}
	}

	// Copy after all catch-up steps and inputs, so readers see the final result for every writer.
	// We could avoid this copy by simulating directly into array slices with persistent view-to-slice assignments.
	// That would also need to preserve contents when resizing the array and track history swaps independently per view.
	ViewArray.Publish(GraphBuilder);
}

void FWaterStageFoam::RenderView(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target)
{
	if (Target.GetNumPendingUpdates() == 0)
	{
		return;
	}

	TArray<FVector, TInlineAllocator<4>> ObserverPositions;
	for (const FSceneView* WriterView : Context.GetWriterViews())
	{
		ObserverPositions.Add(WriterView->ViewMatrices.GetViewOrigin());
	}

	// Catch-up steps share one output placement, so their input coverage and tile lists can be reused.
	const uint32 SimResolution = Target.GetResolution();
	const TArray<FWaterRenderTargetVisibleInput> VisibleInputs = BuildWaterRenderTargetInputs(
		GraphBuilder, Target.GetOutputPlacement(), SimResolution, View.GetViewKey(),
		Context.GetInputs<FWaterStageFoam>(), ObserverPositions, EWaterProfilingCategory::FoamInput, Context.GetTimingCollector());

	while (Target.GetNumPendingUpdates() > 0)
	{
		SimulateStep(GraphBuilder, Context, View, Target, VisibleInputs);
	}
}

void FWaterStageFoam::SimulateStep(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, TConstArrayView<FWaterRenderTargetVisibleInput> VisibleInputs)
{
	const FWaterStageDisplacement* DisplacementStage = Context.FindStage<FWaterStageDisplacement>();

	check(DisplacementStage && DisplacementStage->GetDisplacementData());
	const FWaterDataAtlasData* ViewAtlasData = DisplacementStage->GetDisplacementAtlas()->GetViewData_RT(View.GetViewKey());

	check(ViewAtlasData);
	const FWaterDataAtlasData& InAtlasData = *ViewAtlasData;
	const uint32 SimResolution = Target.GetResolution();

	const FWaterRenderTargetStorage::FUpdate Update = Target.BeginUpdate(GraphBuilder);

	FWaterFoamUpdateCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FWaterFoamUpdateCS::FParameters>();
	PassParameters->OutFoamTexture = GraphBuilder.CreateUAV(Update.OutputTexture);
	PassParameters->InPreviousFoamTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(Update.PreviousTexture));
	PassParameters->InFoamSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
	PassParameters->InFoamSliceIndex = 0;

	// Sim centers are uploaded in the atlas snapshot's translated world space, converted in double; the CPU state stays absolute double.
	const FVector3d& PreViewTranslation = InAtlasData.PreViewTranslation;
	PassParameters->InCurrentPositionTranslated = FVector2f((float)(Target.GetOutputPlacement().WorldPosition.X + PreViewTranslation.X), (float)(Target.GetOutputPlacement().WorldPosition.Y + PreViewTranslation.Y));
	PassParameters->InWorldExtent = Target.GetOutputPlacement().WorldExtent;
	PassParameters->InSimResolution = SimResolution;

	// Previous-frame center re-expressed with the current frame's translation, so both centers share one space.
	PassParameters->InPreviousPositionTranslated = FVector2f((float)(Target.GetPreviousPlacement().WorldPosition.X + PreViewTranslation.X), (float)(Target.GetPreviousPlacement().WorldPosition.Y + PreViewTranslation.Y));
	PassParameters->InPreviousWorldExtent = Target.GetPreviousPlacement().WorldExtent;

	PassParameters->InDeltaTime = static_cast<float>(WaterFoamSimulation::StepTime);
	PassParameters->InFoamFadeRate = WaterFoamSimulation::CVarWaterFoamFadeRate.GetValueOnRenderThread();

	TShaderMapRef<FWaterFoamUpdateCS> ComputeShader(GetGlobalShaderMap(GMaxRHIShaderPlatform));

	{

		FComputeShaderUtils::AddPass(
			GraphBuilder,
			RDG_EVENT_NAME("WaterFoamUpdate(View: %u)", View.GetViewKey()),
			ERDGPassFlags::Compute,
			ComputeShader,
			PassParameters,
			FComputeShaderUtils::GetGroupCount(FIntPoint(SimResolution, SimResolution), FIntPoint(FWaterFoamUpdateCS::ThreadGroupSize, FWaterFoamUpdateCS::ThreadGroupSize)));
	}

	// Inject wave sources and authored overrides after decay, in stage compositing order on every simulation step.
	FWaterFoamInputDispatchData Dispatch(Context);
	Dispatch.ShapeAtlas = ViewAtlasData;
	Dispatch.NormalsAtlas = DisplacementStage->GetNormalsAtlas() ? DisplacementStage->GetNormalsAtlas()->GetViewData_RT(View.GetViewKey()) : nullptr;
	Dispatch.ZoneIndex = Target.GetOutputPlacement().ZoneIndex;
	Dispatch.DeltaTime = PassParameters->InDeltaTime;
	Dispatch.GenerationStrength = FMath::Max(0.0f, WaterFoamSimulation::CVarWaterFoamGenerationStrength.GetValueOnRenderThread());
	Dispatch.PinchThreshold = WaterFoamSimulation::CVarWaterFoamPinchThreshold.GetValueOnRenderThread();
	Dispatch.UnresolvedVarianceScale = FMath::Max(0.0f, WaterFoamSimulation::CVarWaterFoamUnresolvedVarianceScale.GetValueOnRenderThread());

	auto SetInputDispatchData = [&Dispatch, &PreViewTranslation, PassParameters, SimResolution](const FWaterRenderTargetVisibleInput& Input)
	{
		Dispatch.RenderTarget = Input.RenderTarget;
		Dispatch.RenderTarget.OutputUAV = PassParameters->OutFoamTexture;
		Dispatch.RenderTarget.SliceIndex = PassParameters->InFoamSliceIndex;
		Dispatch.RenderTarget.Resolution = SimResolution;
		Dispatch.RenderTarget.PreViewTranslation = PreViewTranslation;
		Dispatch.RenderTarget.CenterTranslated = PassParameters->InCurrentPositionTranslated;
		Dispatch.RenderTarget.WorldExtent = PassParameters->InWorldExtent;
	};

	for (const FWaterRenderTargetVisibleInput& Input : VisibleInputs)
	{
		SetInputDispatchData(Input);

		Input.Proxy->PrepareGenerate_RenderThread(GraphBuilder, Dispatch);
	}

	for (const FWaterRenderTargetVisibleInput& Input : VisibleInputs)
	{
		WATER_GPU_PROFILING_SCOPE(GraphBuilder, Context.GetTimingCollector(), EWaterProfilingCategory::FoamInput, WaterProfiling::InputLabel(*Input.Proxy));
		SetInputDispatchData(Input);

		Input.Proxy->Generate_RenderThread(GraphBuilder, Dispatch);
	}

	Target.EndUpdate(GraphBuilder, Update);
}
