// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Sim/WaterHeightfieldSimulation.h"

#include "GlobalShader.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "WaterProfiling.h"
#include "ShaderCompilerCore.h"
#include "ShaderPermutation.h"
#include "ShaderParameterStruct.h"
#include "WaterSceneExtension.h"
#include "Containers/Array.h"
#include "DynamicData/WaterInputsProxy.h"
#include "DynamicData/WaterRenderData.h"
#include "DynamicData/WaterRenderTargetInputs.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "HAL/IConsoleManager.h"
#include "Inputs/WaterInputProxy.h"
#include "Math/Interval.h"
#include "Math/Vector2D.h"

namespace WaterHeightfieldSimulation
{
	static constexpr double StepTime = 1.0 / 60.0;

	static TAutoConsoleVariable<int32> CVarWaterHeightfieldMaxStepsPerFrame(
		TEXT("r.Water.Heightfield.MaxStepsPerFrame"),
		3,
		TEXT("Maximum fixed 60 Hz simulation steps per frame, clamped to at least 1. Excess catch-up time is dropped. Does not change the simulation tick rate."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<int32> CVarWaterHeightfieldEnable(
		TEXT("r.Water.HeightfieldSim.Enable"),
		0,
		TEXT("Enable water heightfield simulation (0: disabled, 1: enabled). Requires the water atlas (r.Water.Atlas.Enable)."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<int32> CVarWaterHeightfieldResolution(
		TEXT("r.Water.Heightfield.Resolution"),
		512,
		TEXT("Resolution of the heightfield simulation texture, clamped to 128-2048 and rounded up to a multiple of 8."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterHeightfieldWorldExtent(
		TEXT("r.Water.Heightfield.WorldExtent"),
		1600.0f,
		TEXT("Base world extent of heightfield simulation in cm (at 1m altitude, default 16m)"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterHeightfieldAltitudeScale(
		TEXT("r.Water.Heightfield.AltitudeScale"),
		0.33f,
		TEXT("Scale factor for heightfield extent based on viewer altitude above 1m"),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterHeightfieldWaveSpeed(
		TEXT("r.Water.Heightfield.WaveSpeed"), 120.0f,
		TEXT("Wave speed in cm/s, limited to 0.65 texels per simulation step for stability."), ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterHeightfieldDamping(
		TEXT("r.Water.Heightfield.Damping"), 0.1f,
		TEXT("Velocity damping per second."), ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarWaterHeightfieldForwardShift(
		TEXT("r.Water.Heightfield.ForwardShift"),
		0.5f,
		TEXT("Shift the sim domain forward along the viewer's horizontal forward vector, as a fraction of the sim half extent"),
		ECVF_RenderThreadSafe);
}

class FWaterHeightfieldUpdateCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterHeightfieldUpdateCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterHeightfieldUpdateCS, FGlobalShader);

	static constexpr uint32 ThreadGroupSize = 8;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float2>, OutHeightfieldTexture)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float2>, InPreviousHeightfieldTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, InHeightfieldSampler)
		SHADER_PARAMETER(FVector2f, InPositionDelta)
		SHADER_PARAMETER(float, InWorldExtent)
		SHADER_PARAMETER(float, InPreviousWorldExtent)
		SHADER_PARAMETER(uint32, InSimResolution)
		SHADER_PARAMETER(float, InDeltaTime)
		SHADER_PARAMETER(float, InWaveSpeedSquared)
		SHADER_PARAMETER(float, InDamping)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterHeightfieldUpdateCS, "/Plugin/Water/Private/DynamicData/WaterHeightfieldUpdate.usf", "MainCS", SF_Compute);

class FWaterInputDisplacementFromHeightfieldCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterInputDisplacementFromHeightfieldCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterInputDisplacementFromHeightfieldCS, FGlobalShader);

	class FPackedDisplacement : SHADER_PERMUTATION_BOOL("WATER_PACKED_DISPLACEMENT");
	using FPermutationDomain = TShaderPermutationDomain<FPackedDisplacement>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		RDG_BUFFER_ACCESS(GenerateArgsBuffer, ERHIAccess::IndirectArgs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, InPageIndicesPerInput)
		SHADER_PARAMETER(uint32, InPageListIndex)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FWaterInputUniformParameters, WaterInput)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float2>, HeightfieldTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, HeightfieldSampler)
		SHADER_PARAMETER(FVector4f, Domain)
		SHADER_PARAMETER(float, SimResolution)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, InHashTablePayload)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, InSlotToAtlasPage)
		SHADER_PARAMETER(float, InPageExtentLOD0)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutDisplacements)
		SHADER_PARAMETER(uint32, InPageListStride)
		SHADER_PARAMETER(uint32, InPageResTotal)
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		// Displacement and normal compositing read the existing atlas values.
		// R16G16B16A16_FLOAT typed UAV loads are an optional D3D11 feature (supported on all D3D12-capable hardware).
		OutEnvironment.CompilerFlags.Add(CFLAG_AllowTypedUAVLoads);
	}
};
IMPLEMENT_GLOBAL_SHADER(FWaterInputDisplacementFromHeightfieldCS, "/Plugin/Water/Private/Inputs/WaterInputDisplacementFromHeightfield.usf", "MainCS", SF_Compute);

class FWaterInputDisplacementFromHeightfieldProxy : public FWaterInputProxy
{
public:
	explicit FWaterInputDisplacementFromHeightfieldProxy(uint32 ViewKey)
	{
		SetOwnerViewKey(ViewKey);
		SetPriority(MAX_int32);
		BoundsMode = EWaterInputBoundsMode::FromActorBounds;
		SetDebugLabel(TEXT("Heightfield simulation"));
	}

	/** Returns true if the zone or culling bounds changed. */
	bool UpdateOutput(const FWaterPlacedRenderTargetState& InOutput, FFloatInterval SurfaceZRange, float MaxWaveHeight)
	{
		const int32 PreviousZoneIndex = GetZoneIndex();
		const FBox PreviousBounds = GetBoundsAABB();

		Output = InOutput;
		SetZoneIndex(Output.Placement.ZoneIndex);
		const FVector2D HalfExtent(Output.Placement.WorldExtent * 0.5);
		const FVector2D Min = Output.Placement.WorldPosition - HalfExtent;
		const FVector2D Max = Output.Placement.WorldPosition + HalfExtent;
		const FBox DomainBounds(
			FVector(Min.X, Min.Y, SurfaceZRange.Min - MaxWaveHeight),
			FVector(Max.X, Max.Y, SurfaceZRange.Max + MaxWaveHeight));
		SetBounds(UE::Geometry::FOrientedBox3d(DomainBounds.GetCenter(), DomainBounds.GetExtent()));

		return PreviousZoneIndex != GetZoneIndex() || PreviousBounds != GetBoundsAABB();
	}

	virtual TConstArrayView<FWaterStageTypeId> GetSupportedStages() const override { return GetWaterStageTypes<FWaterStageDisplacement>(); }
	virtual bool UsesBlend(FWaterStageTypeId StageType) const override { return true; }

	// Normals pages store the full surface normal, including the simulated slope.
	virtual bool AffectsNormalsPages() const override { return true; }

	virtual const TCHAR* GetInputTypeName() const override { return TEXT("DisplacementFromHeightfield"); }

	virtual void Generate_RenderThread(FRDGBuilder& InGraphBuilder, const FWaterInputDispatchData& Dispatch) const override
	{
		const FWaterDisplacementInputDispatchData& DisplacementDispatch = Dispatch.Get<FWaterDisplacementInputDispatchData>();
		const FWaterInputGenerateData& GenerateData = DisplacementDispatch.GenerateData;

		check(AppliesToView(GenerateData.GetAtlasData().OwnerViewKey));
		FRDGTextureRef Texture = RegisterExternalTexture(InGraphBuilder, Output.Texture, TEXT("WaterHeightfield.Input"));
		// Track the read against the simulation's final update, including when that update changed the ping-pong output.
		InGraphBuilder.UseInternalAccessMode(Texture);

		FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);

		FWaterInputDisplacementFromHeightfieldCS::FParameters* Parameters = InGraphBuilder.AllocParameters<FWaterInputDisplacementFromHeightfieldCS::FParameters>();

		Parameters->GenerateArgsBuffer = GenerateData.GenerateArgsBuffer;

		Parameters->InPageIndicesPerInput = GenerateData.PageIndicesPerInputSRV;
		Parameters->InPageListIndex = GenerateData.PageListIndex;
		Parameters->InPageListStride = GenerateData.PageListStride;
		Parameters->InPageResTotal = GenerateData.GetAtlasData().PageResTotal;
		Parameters->WaterInput = CreateWaterInputUniformBuffer(InGraphBuilder, GenerateData);
		const FVector2f CenterTranslated(Output.Placement.WorldPosition + FVector2D(GenerateData.GetAtlasData().PreViewTranslation));
		Parameters->Domain = FVector4f(CenterTranslated.X, CenterTranslated.Y, Output.Placement.WorldExtent, static_cast<float>(Output.SliceIndex));
		Parameters->SimResolution = Texture->Desc.Extent.X;
		Parameters->HeightfieldTexture = InGraphBuilder.CreateSRV(Texture);
		Parameters->HeightfieldSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		Parameters->InHashTablePayload = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(GenerateData.GetAtlasData().HashTablePayloadBuffer));
		Parameters->InSlotToAtlasPage = GenerateData.GetAtlasData().SlotToAtlasPageSRV;

		Parameters->InPageExtentLOD0 = GenerateData.GetAtlasData().Ladder.AnchorPageExtent;

		Parameters->OutDisplacements = GenerateData.OutDisplacementsUAV;

		FWaterInputDisplacementFromHeightfieldCS::FPermutationDomain PermutationDomain;
		PermutationDomain.Set<FWaterInputDisplacementFromHeightfieldCS::FPackedDisplacement>(GenerateData.IsNormalsPhase());
		TShaderMapRef<FWaterInputDisplacementFromHeightfieldCS> Shader(ShaderMap, PermutationDomain);

		FComputeShaderUtils::AddPass(
			InGraphBuilder,
			RDG_EVENT_NAME("WaterInputDisplacementFromHeightfield (PageList %u)", GenerateData.PageListIndex),
			Shader,
			Parameters,
			GenerateData.GenerateArgsBuffer,
			GenerateData.PageListIndex * 4 * 4
		);
	}

private:
	// Persistent RHI ownership only; RDG references are created afresh for each generation graph.
	FWaterPlacedRenderTargetState Output;
};

const FWaterStageType& FWaterStageHeightfield::StaticType()
{
	static const FWaterStageType Type(TEXT("Heightfield"));
	return Type;
}

FWaterHeightfieldInputDispatchData::FWaterHeightfieldInputDispatchData(const FWaterGenerationContext& InContext)
	: FWaterInputDispatchData(GetWaterStageTypeId<FStageType>()), Context(InContext)
{
}

bool FWaterStageHeightfield::IsEnabled()
{
	return WaterAtlasLayout::IsAtlasEnabled() && WaterHeightfieldSimulation::CVarWaterHeightfieldEnable.GetValueOnAnyThread() != 0;
}

void FWaterStageHeightfield::Update_GameThread(const FWaterStageUpdateContext& Context)
{
	ResetIfDisabled_GameThread(Context, IsEnabled());
}

void FWaterStageHeightfield::Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context)
{


	if (!WaterAtlasLayout::IsAtlasEnabled() || WaterHeightfieldSimulation::CVarWaterHeightfieldEnable.GetValueOnRenderThread() == 0)
	{
		ResetSimulations();
		return;
	}

	FWaterRenderTargetDesc Desc;
	Desc.Name = TEXT("WaterHeightfield");
	Desc.Resolution = FMath::Clamp(WaterHeightfieldSimulation::CVarWaterHeightfieldResolution.GetValueOnRenderThread(), 128, 2048);
	Desc.Format = PF_G32R32F;
	Desc.bHistory = true;
	Desc.Resolution = WaterRenderTarget::AlignResolution(Desc.Resolution);

	PruneSimulations(Context.GetStaticInfo());

	bool bInputBoundsChanged = false;
	PrepareViews(Context, [&GraphBuilder, &Context, &Desc, &bInputBoundsChanged](const FSceneView& View, FViewSimulation& Simulation, bool bReset, double WaterLevelZ)
	{
		const int32 ZoneIndex = Simulation.ZoneIndex;
		FWaterPlacedRenderTarget& Target = Simulation.Target;
		const bool bReallocated = Target.Configure(Desc);

		bReset |= bReallocated;

		if (bReset)
		{
			Simulation.Clock.Reset();
			Simulation.SimulationTime = 0.0;
		}

		const int32 MaxStepsPerFrame = FMath::Max(1, WaterHeightfieldSimulation::CVarWaterHeightfieldMaxStepsPerFrame.GetValueOnRenderThread());
		const int32 NumUpdates = Simulation.Clock.AccumulateTime(View.Family->FrameCounter, Context.GetStaticInfo().Global.Time, WaterHeightfieldSimulation::StepTime, MaxStepsPerFrame);

		const FWaterSimulationPlacementSettings PlacementSettings{
			WaterHeightfieldSimulation::CVarWaterHeightfieldWorldExtent.GetValueOnRenderThread(),
			WaterHeightfieldSimulation::CVarWaterHeightfieldAltitudeScale.GetValueOnRenderThread(),
			WaterHeightfieldSimulation::CVarWaterHeightfieldForwardShift.GetValueOnRenderThread()};

		const FWaterRenderTargetPlacement Placement = WaterSimulation::ComputePlacement(View, WaterLevelZ, ZoneIndex, Target.GetResolution(), PlacementSettings);

		Target.PrepareOutput(GraphBuilder, Placement, NumUpdates, bReset);

		const FFloatInterval SurfaceZRange = Context.GetStaticInfo().GetZoneSurfaceZRange(ZoneIndex);
		if (!SurfaceZRange.IsValid())
		{
			Simulation.InputHandle.Reset();
			Simulation.DisplacementInput.Reset();
			return;
		}

		if (!Simulation.DisplacementInput)
		{
			Simulation.DisplacementInput = MakeShared<FWaterInputDisplacementFromHeightfieldProxy>(View.GetViewKey());
		}

		bInputBoundsChanged |= Simulation.DisplacementInput->UpdateOutput(Target.GetOutput(), SurfaceZRange, Context.GetStaticInfo().Global.MaxWaveHeight);

		if (!Simulation.InputHandle)
		{
			Simulation.InputHandle = Context.RegisterInput(Simulation.DisplacementInput.ToSharedRef());
		}
	});

	if (bInputBoundsChanged)
	{
		Context.RefreshInputBounds();
	}
}

void FWaterStageHeightfield::Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility)
{
	RDG_EVENT_SCOPE(GraphBuilder, "WaterHeightfield");


	for (const FSceneView* View : Context.GetWriterViews())
	{
		if (FViewSimulation* Simulation = Simulations.Find(View->GetViewKey()))
		{
			RenderView(GraphBuilder, Context, *View, Simulation->Target, Simulation->SimulationTime);
		}
	}
}

void FWaterStageHeightfield::RenderView(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, double& SimulationTime)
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
		Context.GetInputs<FWaterStageHeightfield>(), ObserverPositions, EWaterProfilingCategory::HeightfieldInput, Context.GetTimingCollector());

	while (Target.GetNumPendingUpdates() > 0)
	{
		SimulationTime += WaterHeightfieldSimulation::StepTime;
		SimulateStep(GraphBuilder, Context, View, Target, VisibleInputs, SimulationTime);
	}
}

void FWaterStageHeightfield::SimulateStep(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, const FSceneView& View, FWaterPlacedRenderTarget& Target, TConstArrayView<FWaterRenderTargetVisibleInput> VisibleInputs, double SimulationTime)
{
	const uint32 SimResolution = Target.GetResolution();
	const FWaterRenderTargetStorage::FUpdate Update = Target.BeginUpdate(GraphBuilder);
	const FVector3d PreViewTranslation = View.ViewMatrices.GetPreViewTranslation();
	const FWaterRenderTargetPlacement& Placement = Target.GetOutputPlacement();
	const FWaterRenderTargetPlacement& PreviousPlacement = Target.GetPreviousPlacement();

	FWaterHeightfieldUpdateCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FWaterHeightfieldUpdateCS::FParameters>();
	PassParameters->OutHeightfieldTexture = GraphBuilder.CreateUAV(Update.OutputTexture);
	PassParameters->InPreviousHeightfieldTexture = GraphBuilder.CreateSRV(Update.PreviousTexture);
	PassParameters->InHeightfieldSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
	// Subtract in double before uploading: history reprojection does not need absolute world coordinates.
	PassParameters->InPositionDelta = FVector2f(Placement.WorldPosition - PreviousPlacement.WorldPosition);
	PassParameters->InWorldExtent = Placement.WorldExtent;
	PassParameters->InPreviousWorldExtent = PreviousPlacement.WorldExtent;
	PassParameters->InSimResolution = SimResolution;
	PassParameters->InDeltaTime = static_cast<float>(WaterHeightfieldSimulation::StepTime);
	const float TexelSize = Placement.WorldExtent / SimResolution;
	const float WaveSpeed = FMath::Clamp(WaterHeightfieldSimulation::CVarWaterHeightfieldWaveSpeed.GetValueOnRenderThread(), 0.0f, 0.65f * TexelSize / PassParameters->InDeltaTime);
	PassParameters->InWaveSpeedSquared = WaveSpeed * WaveSpeed;
	PassParameters->InDamping = FMath::Max(0.0f, WaterHeightfieldSimulation::CVarWaterHeightfieldDamping.GetValueOnRenderThread());

	TShaderMapRef<FWaterHeightfieldUpdateCS> ComputeShader(GetGlobalShaderMap(GMaxRHIShaderPlatform));

	FComputeShaderUtils::AddPass(
		GraphBuilder,
		RDG_EVENT_NAME("WaterHeightfieldUpdate(View: %u)", View.GetViewKey()),
		ERDGPassFlags::Compute,
		ComputeShader,
		PassParameters,
		FComputeShaderUtils::GetGroupCount(FIntPoint(SimResolution, SimResolution), FIntPoint(FWaterHeightfieldUpdateCS::ThreadGroupSize, FWaterHeightfieldUpdateCS::ThreadGroupSize)));

	// Apply sources at each substep time, preserving their compositing order.
	FWaterHeightfieldInputDispatchData Dispatch(Context);
	Dispatch.SimulationTime = SimulationTime;

	auto SetInputDispatchData = [&Dispatch, &PreViewTranslation, &Placement, PassParameters, SimResolution](const FWaterRenderTargetVisibleInput& Input)
	{
		Dispatch.RenderTarget = Input.RenderTarget;
		Dispatch.RenderTarget.OutputUAV = PassParameters->OutHeightfieldTexture;
		Dispatch.RenderTarget.SliceIndex = 0;
		Dispatch.RenderTarget.Resolution = SimResolution;
		Dispatch.RenderTarget.PreViewTranslation = PreViewTranslation;
		Dispatch.RenderTarget.CenterTranslated = FVector2f(Placement.WorldPosition + FVector2D(PreViewTranslation));
		Dispatch.RenderTarget.WorldExtent = PassParameters->InWorldExtent;
	};

	for (const FWaterRenderTargetVisibleInput& Input : VisibleInputs)
	{
		SetInputDispatchData(Input);
		Input.Proxy->PrepareGenerate_RenderThread(GraphBuilder, Dispatch);
	}

	for (const FWaterRenderTargetVisibleInput& Input : VisibleInputs)
	{
		WATER_GPU_PROFILING_SCOPE(GraphBuilder, Context.GetTimingCollector(), EWaterProfilingCategory::HeightfieldInput, WaterProfiling::InputLabel(*Input.Proxy));
		SetInputDispatchData(Input);
		Input.Proxy->Generate_RenderThread(GraphBuilder, Dispatch);
	}

	Target.EndUpdate(GraphBuilder, Update);
}
