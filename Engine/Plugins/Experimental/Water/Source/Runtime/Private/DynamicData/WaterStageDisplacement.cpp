// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DynamicData/WaterStageDisplacement.h"

#include "SceneView.h"
#include "ConvexVolume.h"
#include "CoreGlobals.h"
#include "GlobalShader.h"
#include "RenderCaptureInterface.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHI.h"
#include "RHIGPUReadback.h"
#include "WaterBodyManager.h"
#include "WaterCommon.h"
#include "WaterInputsSubsystem.h"
#include "WaterMeshComponent.h"
#include "WaterModule.h"
#include "WaterProfiling.h"
#include "WaterSceneExtension.h"
#include "RenderingThread.h"
#include "WaterViewDataDefinitions.h"
#include "WaterZoneActor.h"
#include "DynamicData/WaterDataAtlas.h"
#include "DynamicData/WaterInputsProxy.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Inputs/WaterInputProxy.h"
#include "Inputs/WaterInputTileCull.h"
#include "Math/Box2D.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
#include "Tasks/Task.h"
#include "UObject/SoftObjectPath.h"

// Log every CPU input cull: each input's visible/culled verdict and why (view frustum / request position /
// beyond MaxDistance), plus the cull parameters. Logs every frame while enabled.
#define WATER_CULLING_LOG 0

DECLARE_GPU_STAT_NAMED(FWaterInputs_Generate, TEXT("FWaterInputs::Generate"));

DECLARE_DWORD_COUNTER_STAT(TEXT("Water Inputs Visible"), STAT_WaterInputsVisible, STATGROUP_Water);
DECLARE_DWORD_COUNTER_STAT(TEXT("Water Inputs CPU-Culled"), STAT_WaterInputsCPUCulled, STATGROUP_Water);

namespace WaterStageDisplacement
{
	static bool bCPUCull = true;
	static FAutoConsoleVariableRef CVarCPUCull(
		TEXT("r.Water.Inputs.CPUCull"),
		bCPUCull,
		TEXT("Cull water inputs on the CPU before generation: against each view's frustum/clipmap coverage and page-request positions (water queries), and dropping inputs whose max-distance fade weight has reached zero. Culled inputs skip their generation dispatches."),
		ECVF_RenderThreadSafe);

	/** Inputs whose per-frame weight falls below this are skipped entirely. */
	static constexpr float MinInputWeight = 0.001f;

	static bool bTriggerRenderCapture = false;
	static FAutoConsoleVariableRef CVarTriggerRenderCapture(
		TEXT("r.Water.Inputs.TriggerRenderCapture"),
		bTriggerRenderCapture,
		TEXT("Trigger a render capture of the water input passes."),
		ECVF_RenderThreadSafe);

	static bool bAtlasFullClear = false;
	static FAutoConsoleVariableRef CVarAtlasFullClear(
		TEXT("r.Water.Atlas.FullClear"),
		bAtlasFullClear,
		TEXT("Clear the full atlas textures each frame instead of only the resident pages. Debug aid: with the default indirect clear, never-resident atlas regions hold stale data, which is harmless at runtime but noisy in atlas visualizers and GPU captures."),
		ECVF_RenderThreadSafe);

	static bool bOverlapDispatches = true;
	static FAutoConsoleVariableRef CVarOverlapDispatches(
		TEXT("r.Water.Inputs.OverlapDispatches"),
		bOverlapDispatches,
		TEXT("Allow generation dispatches of water inputs that are in different water zones or whose XY bounds don't overlap to run concurrently on the GPU, by skipping the displacement atlas UAV barriers between them. Requires r.RDG.OverlapUAVs (default on)."),
		ECVF_RenderThreadSafe);
}

class FWaterAtlasDispatchArgsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterAtlasDispatchArgsCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterAtlasDispatchArgsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageCounter)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutDispatchArgs)
		SHADER_PARAMETER(FUintVector2, InDispatchDimensionLimit)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(uint32, InAtlasPageCapacity)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterAtlasDispatchArgsCS, "/Plugin/Water/Private/DynamicData/WaterAtlasClear.usf", "BuildArgsCS", SF_Compute);

// Build after every writer has allocated its pages; reuse for all clears and resolves of this atlas.
static FRDGBufferRef AddAtlasDispatchArgsPass(FRDGBuilder& GraphBuilder, const FWaterDataAtlasData& AtlasData, FGlobalShaderMap* ShaderMap)
{
	FRDGBufferRef DispatchArgs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc(3), TEXT("WaterAtlas.DispatchArgs"));
	FWaterAtlasDispatchArgsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FWaterAtlasDispatchArgsCS::FParameters>();
	Parameters->InAtlasPageCounter = GraphBuilder.CreateSRV(AtlasData.ArgsBuffer, PF_R32_UINT);
	Parameters->OutDispatchArgs = GraphBuilder.CreateUAV(DispatchArgs, PF_R32_UINT);
	Parameters->InDispatchDimensionLimit = FUintVector2(GRHIMaxDispatchThreadGroupsPerDimension.X, GRHIMaxDispatchThreadGroupsPerDimension.Y);
	Parameters->InPageResTotal = AtlasData.PageResTotal;
	Parameters->InAtlasPageCapacity = AtlasData.AtlasPageCapacity;
	TShaderMapRef<FWaterAtlasDispatchArgsCS> Shader(ShaderMap);
	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("WaterAtlasDispatchArgs"), Shader, Parameters, FIntVector(1, 1, 1));
	return DispatchArgs;
}

class FWaterAtlasClearCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterAtlasClearCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterAtlasClearCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		RDG_BUFFER_ACCESS(AtlasArgsBuffer, ERHIAccess::IndirectArgs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageCounter)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutAtlas)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(uint32, InAtlasPageCapacity)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterAtlasClearCS, "/Plugin/Water/Private/DynamicData/WaterAtlasClear.usf", "MainCS", SF_Compute);

// Zeroes only resident pages using bounded, wrapped arguments derived from the page-pool counter.
static void AddAtlasIndirectClearPass(FRDGBuilder& InGraphBuilder, const FWaterDataAtlasData& InAtlasData, FGlobalShaderMap* InShaderMap, const TCHAR* InLabel)
{
	FWaterAtlasClearCS::FParameters* PassParameters = InGraphBuilder.AllocParameters<FWaterAtlasClearCS::FParameters>();
	FRDGBufferRef DispatchArgs = AddAtlasDispatchArgsPass(InGraphBuilder, InAtlasData, InShaderMap);
	PassParameters->AtlasArgsBuffer = DispatchArgs;
	PassParameters->InAtlasPageCounter = InGraphBuilder.CreateSRV(InAtlasData.ArgsBuffer, PF_R32_UINT);
	PassParameters->OutAtlas = InAtlasData.AtlasRDGTextureUAV;
	PassParameters->InPageResTotal = InAtlasData.PageResTotal;
	PassParameters->InAtlasPageCapacity = InAtlasData.AtlasPageCapacity;

	TShaderMapRef<FWaterAtlasClearCS> ComputeShader(InShaderMap);

	FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterAtlasClear(%s)", InLabel), ComputeShader, PassParameters, DispatchArgs, 0);
}

class FWaterAtlasResolveNormalsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterAtlasResolveNormalsCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterAtlasResolveNormalsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		RDG_BUFFER_ACCESS(AtlasArgsBuffer, ERHIAccess::IndirectArgs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageCounter)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageToSlot)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, InHashTablePayload)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint2>, InDisplacement)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutNormals)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(uint32, InPageResUsable)
		SHADER_PARAMETER(uint32, InAtlasPageCapacity)
		SHADER_PARAMETER(uint32, InOwnerViewKey)
		SHADER_PARAMETER(float, InPageExtentLOD0)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterAtlasResolveNormalsCS, "/Plugin/Water/Private/DynamicData/WaterAtlasResolveNormals.usf", "MainCS", SF_Compute);

// Zeroes the composed-displacement scratch of the resident normals pages only, dispatched off the atlas args.
class FWaterAtlasClearComposedDisplacementCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterAtlasClearComposedDisplacementCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterAtlasClearComposedDisplacementCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		RDG_BUFFER_ACCESS(AtlasArgsBuffer, ERHIAccess::IndirectArgs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageCounter)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InAtlasPageToSlot)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, InHashTablePayload)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<uint2>, OutDisplacement)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(uint32, InAtlasPageCapacity)
		SHADER_PARAMETER(uint32, InOwnerViewKey)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterAtlasClearComposedDisplacementCS, "/Plugin/Water/Private/DynamicData/WaterAtlasResolveNormals.usf", "ClearCS", SF_Compute);

// Turns an atlas's per-zone page counters into the per-zone input cull's indirect args.
class FWaterZonePageArgsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterZonePageArgsCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterZonePageArgsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InZonePageCount)
		SHADER_PARAMETER(uint32, InAtlasPageCapacity)
		SHADER_PARAMETER_ARRAY(FUintVector4, InZoneNumInputs, [WATER_MAX_ZONES])
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint32>, OutZoneInputCullArgs)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterZonePageArgsCS, "/Plugin/Water/Private/DynamicData/WaterZonePageArgs.usf", "MainCS", SF_Compute);

namespace WaterStageDisplacement
{
	// Two inputs conflict when they are in the same zone and their XY bounds intersect: the input shaders skip writes where
	// the bounds-derived weight is zero, so an input's write footprint in the atlas is exactly its XY bounds (even when disjoint
	// inputs share atlas pages). Inputs of different zones write disjoint pages (pages are keyed per zone), so they never conflict.
	// Conflicting dispatches read-modify-write shared texels and must stay ordered.
	static bool BoundsOverlapXY(const FBox& A, const FBox& B)
	{
		return A.Min.X <= B.Max.X && B.Min.X <= A.Max.X
			&& A.Min.Y <= B.Max.Y && B.Min.Y <= A.Max.Y;
	}

	static bool InputsConflict(const FWaterInputProxy& A, const FWaterInputProxy& B)
	{
		return A.GetZoneIndex() == B.GetZoneIndex() && BoundsOverlapXY(A.GetBoundsAABB(), B.GetBoundsAABB());
	}
}

FBox FWaterStageDisplacement::FInputList::GetBounds() const
{
	FBox Result(EForceInit::ForceInit);
	for (const FWaterInputProxy* Input : Inputs)
	{
		Result += Input->GetBoundsAABB();
	}

	return Result;
}

void FWaterStageDisplacement::FInputList::Initialize(TConstArrayView<const FWaterInputProxy*> InInputs)
{
	FWaterZoneCullBounds BoundsByZone[WATER_MAX_ZONES];
	Inputs.Reset(InInputs.Num());
	for (const FWaterInputProxy* Input : InInputs)
	{
		const int32 ZoneIndex = Input->GetZoneIndex();
		if (WaterAtlasLayout::IsAtlasZoneIndex(ZoneIndex))
		{
			Inputs.Add(Input);
			FWaterZoneCullBounds& Zone = BoundsByZone[ZoneIndex];
			Zone.ZoneIndex = ZoneIndex;
			Zone.Bounds += Input->GetBoundsAABB();
		}
	}

	// Page culling expects a compact list in zone index order.
	ZoneBounds.Reset();
	for (const FWaterZoneCullBounds& Zone : BoundsByZone)
	{
		if (Zone.ZoneIndex != INDEX_NONE)
		{
			ZoneBounds.Add(Zone);
		}
	}
}

// Descs for the two data atlas instances. The atlas classes are data-agnostic; these supply the naming,
// page format and ladder policies.
static const FWaterDataAtlasDesc GWaterDisplacementAtlasDesc =
{
	.Label = TEXT("Displacement"),
	.Stats = EWaterDataAtlasStats::Displacement,
	// Shape displacement pages are finite-differenced: half4 displacement, forward-difference gutter.
	.PageKind = EWaterPageKind::Shape,
	.PageFormat = { WaterAtlasLayout::DisplacementAtlasFormat, WATER_SHAPE_PAGE_GUTTER },
	.ComputeLadder = &WaterAtlasLayout::GetShapeLadderConfig,
	// The shape anchor must track the geometry LOD ladder exactly at any altitude, so it never clamps
	// to the allocation reservation; only its ring count does.
	.bClampAnchorToReservation = false,
	// Motion vectors finite-difference the shape.
	.bKeepPrevFrame = true,
};

static const FWaterDataAtlasDesc GWaterNormalsAtlasDesc =
{
	.Label = TEXT("Normals"),
	.Stats = EWaterDataAtlasStats::Normals,
	// Normals pages hold XYZ world normals remapped to RGB10A2 UNORM for hardware bilinear filtering.
	.PageKind = EWaterPageKind::Normals,
	.PageFormat = { WaterAtlasLayout::NormalsAtlasFormat, WATER_NORMALS_PAGE_GUTTER },
	.ComputeLadder = &WaterAtlasLayout::GetNormalsLadderConfig,
	.FixedPageResTotal = WATER_NORMALS_PAGE_RES_TOTAL,
	// The normals anchor is demand-driven and the reservation is its refinement floor: finer would need
	// more rings/pages than were allocated.
	.bClampAnchorToReservation = true,
};

const FWaterStageType& FWaterStageDisplacement::StaticType()
{
	static const FWaterStageType Type(TEXT("Displacement"));
	return Type;
}

FWaterDisplacementInputDispatchData::FWaterDisplacementInputDispatchData(
	const FWaterInputGenerateData& InGenerateData, const FWaterZoneStaticInfo& InZoneInfo, const FWaterGlobalStaticInfo& InGlobalInfo, int32 InZoneIndex, FWaterFFTCache& InFFTCache)
	: FWaterInputDispatchData(GetWaterStageTypeId<FStageType>()), GenerateData(InGenerateData), ZoneInfo(InZoneInfo), GlobalInfo(InGlobalInfo), ZoneIndex(InZoneIndex), FFTCache(InFFTCache)
{
}

/** One view's indirect args. Inputs can be destroyed before the copy finishes, so retain only their labels. */
struct FWaterStageDisplacement::FInputPageReadback
{
	TSharedRef<FRHIGPUBufferReadback> Buffer = MakeShared<FRHIGPUBufferReadback>(FName("WaterInputPageCounts"));
	TArray<FString> Labels;
	uint32 ViewKey = 0;

	bool TryLog() const
	{
		// RDG updates the readback fence while recording the copy.
		if (!FRDGBuilder::GetAsyncExecuteTask().IsCompleted() || !Buffer->IsReady())
		{
			return false;
		}

		// Each indirect dispatch has four uints, with the overlapping page count in X.
		constexpr uint32 ArgStride = 4;
		const uint32 Size = Labels.Num() * WATER_PAGE_KIND_COUNT * ArgStride * sizeof(uint32);
		if (const uint32* Args = static_cast<const uint32*>(Buffer->Lock(Size)))
		{
			UE_LOGF(LogWater, Display, "Water input page counts for view %u", ViewKey);
			for (const FString& Label : Labels)
			{
				UE_LOGF(LogWater, Display, "  %ls  ShapePages %u  NormalsPages %u", *Label, Args[WATER_PAGE_KIND_SHAPE * ArgStride], Args[WATER_PAGE_KIND_NORMALS * ArgStride]);
				Args += WATER_PAGE_KIND_COUNT * ArgStride;
			}

			Buffer->Unlock();
		}

		return true;
	}
};

FWaterStageDisplacement::FWaterStageDisplacement() = default;
FWaterStageDisplacement::~FWaterStageDisplacement() = default;

void FWaterStageDisplacement::UpdateViewData_RenderThread(const FWaterDisplacementViewData& ViewData, TConstArrayView<FWaterAtlasViewParams> ViewParams)
{
	check(IsInRenderingThread());
	if (ViewParams.IsEmpty())
	{
		DisplacementAtlas.Reset();
		NormalsAtlas.Reset();
		return;
	}

	// Keep the current atlas allocation until the mesh provides valid sizing.
	const FWaterDisplacementZoneSettings& Zones = ViewData.ZoneSettings;
	if (Zones.GeometryQuadEdgeLength <= 0.0f || Zones.LOD0Distance <= 0.0f || Zones.GeometryMaxLOD < 0)
	{
		return;
	}

	if (!DisplacementAtlas)
	{
		DisplacementAtlas = MakeUnique<FWaterDataAtlas>(GWaterDisplacementAtlasDesc);
		NormalsAtlas = MakeUnique<FWaterDataAtlas>(GWaterNormalsAtlasDesc);
		for (IWaterDataAtlasPageRequestor* Requestor : PageRequestors)
		{
			DisplacementAtlas->AddPageRequestor_RT(Requestor);
		}
	}

	DisplacementAtlas->UpdateForViews_RenderThread(ViewParams, Zones.GeometryQuadEdgeLength, Zones.LOD0Distance, Zones.GeometryMaxLOD, Zones.MaxStackedZones, ViewData.DebugWorld);
	NormalsAtlas->UpdateForViews_RenderThread(ViewParams, Zones.GeometryQuadEdgeLength, Zones.LOD0Distance, Zones.GeometryMaxLOD, Zones.MaxStackedZones, ViewData.DebugWorld);
}

void FWaterStageDisplacement::RegisterPageRequestor_RenderThread(IWaterDataAtlasPageRequestor* Requestor)
{
	check(IsInRenderingThread());
	if (Requestor)
	{
		PageRequestors.AddUnique(Requestor);
		if (DisplacementAtlas)
		{
			DisplacementAtlas->AddPageRequestor_RT(Requestor);
		}
	}
}

void FWaterStageDisplacement::UnregisterPageRequestor_RenderThread(IWaterDataAtlasPageRequestor* Requestor)
{
	check(IsInRenderingThread());
	PageRequestors.Remove(Requestor);
	if (DisplacementAtlas)
	{
		DisplacementAtlas->RemovePageRequestor_RT(Requestor);
	}
}

void FWaterStageDisplacement::Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context)
{
	FrameSettings = WaterAtlasLayout::ReadWaterAtlasSettings();
	if (Context.GetWriterViews().IsEmpty())
	{
		return;
	}

	const FSceneView& AnchorView = *Context.GetWriterViews()[0];
	const TConstArrayView<FWaterAtlasViewParams> ViewParams = Context.GetViewParams();
	const double WaterLevelZ = ViewParams[0].WaterLevelZAtView;
	if (DisplacementAtlas)
	{
		DisplacementAtlas->BeginFrame_RT(GraphBuilder, AnchorView, Context.GetInputsProxy() != nullptr, WaterLevelZ, Context.GetViewParams(), FrameSettings);

		for (int32 ViewIndex = 0; ViewIndex < Context.GetWriterViews().Num(); ++ViewIndex)
		{
			DisplacementAtlas->PrepareView_RT(*Context.GetWriterViews()[ViewIndex], ViewParams[ViewIndex].WaterLevelZAtView, FrameSettings);
		}
	}

	if (NormalsAtlas)
	{
		NormalsAtlas->BeginFrame_RT(GraphBuilder, AnchorView, Context.GetInputsProxy() != nullptr, WaterLevelZ, Context.GetViewParams(), FrameSettings);

		for (int32 ViewIndex = 0; ViewIndex < Context.GetWriterViews().Num(); ++ViewIndex)
		{
			NormalsAtlas->PrepareView_RT(*Context.GetWriterViews()[ViewIndex], ViewParams[ViewIndex].WaterLevelZAtView, FrameSettings);
		}
	}
}

void FWaterStageDisplacement::Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility)
{
	InputPageReadbacks.RemoveAllSwap([](const TUniquePtr<FInputPageReadback>& Readback) { return Readback->TryLog(); });

	if (!DisplacementAtlas || !NormalsAtlas || Context.GetWriterViews().IsEmpty())
	{
		return;
	}

	FFrame* Frame = GraphBuilder.AllocObject<FFrame>(Context);
	Frame->DisplacementAtlas = DisplacementAtlas.Get();
	Frame->NormalsAtlas = NormalsAtlas.Get();

	if (bDumpInputPages && InputPageReadbacks.IsEmpty())
	{
		Frame->RequestedReadbacks = &InputPageReadbacks;
		bDumpInputPages = false;
	}

	Frame->Render_RT(GraphBuilder, Context, ZoneViewVisibility);
}

void FWaterStageDisplacement::FFrame::Render_RT(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility)
{
	const TSharedPtr<const FWaterInputsProxy> InputsProxy = Context.GetInputsProxy();

	const FInputList* InputList = InputsProxy ? &InputsProxy->GetDisplacementInputs() : nullptr;

	InputsCullData.Reset();
	VisibleZoneIndices.Reset();

	CullZones.Reset();

	if (InputList)
	{
		CullZones.Append(InputList->GetZoneBounds());
	}

	// Populate shape pages for all views and query requests, generate displacement, then cull and generate normals pages.
	// Queue debug and page-count readbacks after both atlases are complete.
	const FWaterDataAtlasData* ShapeAtlasData = DisplacementAtlas->GetAtlasData_RT();
	if (InputList && ShapeAtlasData && !ZoneViewVisibility.IsEmpty())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FWaterStageDisplacement::GenerateWaterData);

		const FWaterDataAtlasData* NormalsAtlasData = NormalsAtlas->GetAtlasData_RT();
		if (WaterStageDisplacement::bAtlasFullClear)
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::AtlasClear);
			AddClearUAVPass(GraphBuilder, ShapeAtlasData->AtlasRDGTextureUAV, FVector4f::Zero());
			if (NormalsAtlasData)
			{
				AddClearUAVPass(GraphBuilder, NormalsAtlasData->AtlasRDGTextureUAV, FLinearColor(0.5f, 0.5f, 1.0f, 0.0f));
			}
		}

		TArray<uint32, TInlineAllocator<4>> GeneratedViewKeys;
		TArray<FPreparedView*, TInlineAllocator<4>> PreparedViews;
		FPreparedView* PrimaryView = nullptr;

		for (const FWaterZoneViewVisibility& Visibility : ZoneViewVisibility)
		{
			const uint32 ViewKey = Visibility.View->GetViewKey();
			if (GeneratedViewKeys.Contains(ViewKey))
			{
				continue;
			}

			GeneratedViewKeys.Add(ViewKey);
			const FWaterDataAtlasData* ViewShapeData = DisplacementAtlas->GetViewData_RT(ViewKey);
			if (!ViewShapeData)
			{
				continue;
			}

			InputsCullData.Reset();
			VisibleZoneIndices.Reset();

			{
				WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::PageTableUpdate, {}, Visibility.View->PrimaryViewIndex);
				PopulateDisplacementPagesForView_RT(GraphBuilder, Visibility, *ViewShapeData);
			}

			FPreparedView* PreparedView = GraphBuilder.AllocObject<FPreparedView>();
			PreparedView->Visibility = &Visibility;
			PreparedView->CullData = InputsCullData;
			PreparedView->GenerateData.ShapeAtlasData = *ViewShapeData;
			if (const FWaterDataAtlasData* ViewNormalsData = NormalsAtlas->GetViewData_RT(ViewKey))
			{
				PreparedView->GenerateData.NormalsAtlasData = *ViewNormalsData;
			}

			PreparedViews.Add(PreparedView);

			if (ViewKey == ShapeAtlasData->OwnerViewKey)
			{
				PrimaryView = PreparedView;
			}
		}

		// Give visible water in every view first claim on the shared page pool. Only the primary view generates inputs for query pages.
		if (PrimaryView && DisplacementAtlas->HasPageRequestors_RT())
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::PageRequests);
			DisplacementAtlas->ProcessPageRequestors_RT(GraphBuilder, PrimaryView->CullData);
		}

		FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
		if (!WaterStageDisplacement::bAtlasFullClear)
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::AtlasClear);
			AddAtlasIndirectClearPass(GraphBuilder, *ShapeAtlasData, ShaderMap, TEXT("Shape"));
		}

		for (FPreparedView* PreparedView : PreparedViews)
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::WaterInputs);
			PrepareInputs_RT(GraphBuilder, *PreparedView, Context.GetStaticInfo(), *InputList);
			GeneratePhase_RT(GraphBuilder, *PreparedView, Context.GetStaticInfo(), EWaterPageKind::Shape);
		}

		// Normals page culling samples displacement, so allocate all normals pages only after shape generation is complete.
		for (FPreparedView* PreparedView : PreparedViews)
		{
			if (PreparedView->GenerateData.NormalsAtlasData && !PreparedView->VisibleInputs.IsEmpty())
			{
				VisibleZoneIndices = PreparedView->VisibleZoneIndices;
				WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::PageTableUpdate, {}, PreparedView->Visibility->View->PrimaryViewIndex);
				PopulateNormalsPages_RT(GraphBuilder, MakeArrayView(PreparedView->Visibility, 1),
					PreparedView->GenerateData.ShapeAtlasData, Context.GetStaticInfo());
			}
		}

		if (NormalsAtlasData)
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::WaterInputs);
			NormalsDispatchArgs = AddAtlasDispatchArgsPass(GraphBuilder, *NormalsAtlasData, ShaderMap);
			for (FPreparedView* PreparedView : PreparedViews)
			{
				GeneratePhase_RT(GraphBuilder, *PreparedView, Context.GetStaticInfo(), EWaterPageKind::Normals);
			}
		}

		if (RequestedReadbacks)
		{
			for (const FPreparedView* PreparedView : PreparedViews)
			{
				if (PreparedView->VisibleInputs.IsEmpty())
				{
					continue;
				}

				FInputPageReadback& Readback = *RequestedReadbacks->Add_GetRef(MakeUnique<FInputPageReadback>());
				Readback.ViewKey = PreparedView->Visibility->View->GetViewKey();
				for (const FWaterInputProxy* Input : PreparedView->VisibleInputs)
				{
					Readback.Labels.Add(Input->GetDebugLabel());
				}

				FRDGBufferRef Args = PreparedView->GenerateData.GenerateArgsBuffer;
				Readback.Buffer->ResetReady();
				AddReadbackBufferPass(GraphBuilder, RDG_EVENT_NAME("WaterInputPageCounts"), Args,
					[Buffer = Readback.Buffer, Args](FRDGAsyncTask, FRHICommandList& RHICmdList)
					{
						Buffer->EnqueueCopy(RHICmdList, Args->GetRHI(), Args->Desc.GetSize());
					});
			}
		}

		// Both atlases are complete; readbacks include every writer view.
		DisplacementAtlas->EnqueuePageDebugReadback_RT(GraphBuilder);
		NormalsAtlas->EnqueuePageDebugReadback_RT(GraphBuilder);

		// Page-count stats readbacks, now that both page-pool counters are final.
		DisplacementAtlas->EnqueuePageCountReadback_RT(GraphBuilder);
		NormalsAtlas->EnqueuePageCountReadback_RT(GraphBuilder);
	}
}

const FWaterDataAtlasData* FWaterStageDisplacement::GetDisplacementData() const
{
	return DisplacementAtlas ? DisplacementAtlas->GetAtlasData_RT() : nullptr;
}

void FWaterStageDisplacement::FFrame::PopulateDisplacementPagesForView_RT(FRDGBuilder& GraphBuilder, const FWaterZoneViewVisibility& Visibility, const FWaterDataAtlasData& ShapeAtlasData)
{
	const FSceneView& InView = *Visibility.View;

	// Match the GPU page cull's snapshotted coverage origin; input distance fades still use the actual camera position.
	FWaterInputsCullData::FView& CullView = InputsCullData.Views.AddDefaulted_GetRef();
	{
		CullView.Frustum = Visibility.Frustum;
		CullView.ObserverPosition = InView.ViewMatrices.GetViewOrigin();
		CullView.ObserverXY = FVector2D(ShapeAtlasData.ObserverPositionWorldSpace);

		const uint32 NumRings = DisplacementAtlas->GetAllocatedNumRings_RT();
		const uint64 CoarsestRingScale = NumRings > 0 ? (uint64(1) << (NumRings - 1)) : uint64(1);
		const double CoarsestPageExtent = (double)ShapeAtlasData.Ladder.AnchorPageExtent * (double)CoarsestRingScale;
		// Two coarsest pages of slack for clipmap grid snapping.
		CullView.CoverageHalfExtent = (0.5 * (double)WATER_SHAPE_PAGES_PER_RING_SIDE + 2.0) * CoarsestPageExtent;
		InputsCullData.RequestPageExtent = CoarsestPageExtent;
	}

	TArray<FWaterZoneCullBounds, TInlineAllocator<4>> ShapeZones;
	for (const FWaterZoneCullBounds& Zone : CullZones)
	{
		if (Visibility.ZoneIndices.Contains(Zone.ZoneIndex))
		{
			ShapeZones.Add(Zone);
		}
	}

	if (!ShapeZones.IsEmpty())
	{

		DisplacementAtlas->PopulatePagesForView_RT(GraphBuilder, InView, ShapeZones);
	}
}

void FWaterStageDisplacement::FFrame::PopulateNormalsPages_RT(FRDGBuilder& GraphBuilder, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility, const FWaterDataAtlasData& ShapeAtlasData, const FWaterStaticInfoData& StaticInfo)
{
	for (const FWaterZoneViewVisibility& ViewVisibility : ZoneViewVisibility)
	{

		for (const FWaterZoneCullBounds& Zone : CullZones)
		{
			if (ViewVisibility.ZoneIndices.Contains(Zone.ZoneIndex) && VisibleZoneIndices.Contains(Zone.ZoneIndex))
			{
				NormalsAtlas->PopulatePagesForViewDeferred_RT(GraphBuilder, ShapeAtlasData, *ViewVisibility.View, StaticInfo.GetZone(Zone.ZoneIndex), Zone);
			}
		}
	}
}

void FWaterStageDisplacement::FFrame::PrepareInputs_RT(FRDGBuilder& InGraphBuilder, FPreparedView& PreparedView, const FWaterStaticInfoData& InWaterStaticInfo, const FInputList& InputList)
{
	const TConstArrayView<const FWaterInputProxy*> Inputs = InputList.Inputs;
	FWaterInputGenerateData& GenerateData = PreparedView.GenerateData;
	const FWaterDataAtlasData& InShapeAtlasData = GenerateData.ShapeAtlasData;
	const FWaterDataAtlasData* InNormalsAtlasData = GenerateData.NormalsAtlasData.GetPtrOrNull();
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);

	if (Inputs.IsEmpty())
	{
		return;
	}

	// CPU cull: inputs that can't contribute to any resident page this frame are dropped before any
	// pass setup, so their generation dispatches never run.
	FCullResults& CullResults = PreparedView.CullResults;
	const bool bProfileCull = TimingCollector && WaterProfiling::IsEnabled();
	const double StartSeconds = bProfileCull ? FPlatformTime::Seconds() : 0.0;
	CullInputs(InputList, PreparedView.CullData, InShapeAtlasData.OwnerViewKey, CullResults);
	if (bProfileCull)
	{
		TimingCollector->ReportTiming({EWaterProfilingCategory::CullInputsCPU}, (FPlatformTime::Seconds() - StartSeconds) * 1000.0, GFrameCounterRenderThread);
	}

	SET_DWORD_STAT(STAT_WaterInputsVisible, CullResults.VisibleInputIndices.Num());
	SET_DWORD_STAT(STAT_WaterInputsCPUCulled, Inputs.Num() - CullResults.VisibleInputIndices.Num());

	if (CullResults.VisibleInputIndices.IsEmpty())
	{
		return;
	}

	// Compacted survivor list, preserving compositing order. Everything below (bounds array, page lists,
	// generate args, batches) is indexed by position in this list.
	TArray<const FWaterInputProxy*, TInlineAllocator<InlineInputCapacity>>& VisibleInputs = PreparedView.VisibleInputs;
	for (const int32 InputIndex : CullResults.VisibleInputIndices)
	{
		VisibleInputs.Add(Inputs[InputIndex]);
	}

	const uint32 NumInputs = VisibleInputs.Num();
	for (uint32 InputIndex = 0; InputIndex < NumInputs; ++InputIndex)
	{
		PreparedView.VisibleZoneIndices.AddUnique(VisibleInputs[InputIndex]->GetZoneIndex());
	}

	// Shared context for the cull and generation passes below: both atlases' data plus the per-(input, kind) page lists and indirect dispatch args.
	{
		// One page list per (input, kind): list slot = InputIndex * WATER_PAGE_KIND_COUNT + kind. One shared
		// stride sized for the largest atlas, so any kind's list fits at any slot.
		const uint32 NumPageLists = NumInputs * WATER_PAGE_KIND_COUNT;
		GenerateData.PageListStride = FMath::Max(InShapeAtlasData.AtlasPageCapacity, InNormalsAtlasData ? InNormalsAtlasData->AtlasPageCapacity : 0u);
		GenerateData.MaxTotalPageIndices = GenerateData.PageListStride * NumPageLists;

		// List of overlapping pages for each (input, kind).
		// Input0 shape             Input0 normals            Input1 shape ...
		// Page0 Page1 ... Page1023 Page0 Page1 ... Page1023
		{
			GenerateData.PageIndicesPerInput = InGraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), GenerateData.MaxTotalPageIndices), TEXT("WaterInputs.PageIndicesPerInput"));
			GenerateData.PageIndicesPerInputSRV = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(GenerateData.PageIndicesPerInput, PF_R32_UINT));
		}

		// Allocate buffer - indirect args, one entry per (input, kind).
		// Input0 shape: ( OverlappingPageCount, GroupsPerPage, 1, 0 }; Input0 normals: ( ... }; Input1 shape: ...
		{
			FRDGBufferDesc ArgsDesc = FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), NumPageLists * 4);
			ArgsDesc.Usage |= BUF_SourceCopy;
			GenerateData.GenerateArgsBuffer = InGraphBuilder.CreateBuffer(ArgsDesc, TEXT("WaterInputs.GenerateArgs"));

			// Groups-per-page of each kind's generation dispatch; a kind whose atlas is absent gets 0 (its lists are never dispatched).
			uint32 PageGroupsXPerKind[WATER_PAGE_KIND_COUNT];
			PageGroupsXPerKind[WATER_PAGE_KIND_SHAPE] = InShapeAtlasData.PageResTotal / WATER_ATLAS_BLOCK_SIZE;
			PageGroupsXPerKind[WATER_PAGE_KIND_NORMALS] = InNormalsAtlasData ? InNormalsAtlasData->PageResTotal / WATER_ATLAS_BLOCK_SIZE : 0;

			TArray<uint32> GenerateArgs;
			GenerateArgs.Reserve(NumPageLists * 4);
			for (uint32 InputIndex = 0; InputIndex < NumInputs; ++InputIndex)
			{
				for (uint32 PageKind = 0; PageKind < WATER_PAGE_KIND_COUNT; ++PageKind)
				{
					const uint32 PageGroupsX = PageGroupsXPerKind[PageKind];
					GenerateArgs.Add(0); // Page count
					const uint32 GroupsPerPage = PageKind == WATER_PAGE_KIND_NORMALS && InNormalsAtlasData
						? FMath::DivideAndRoundUp(uint32(WATER_NORMALS_DISPLACEMENT_PAGE_RES * WATER_NORMALS_DISPLACEMENT_PAGE_RES), uint32(WATER_ATLAS_THREADS_PER_GROUP))
						: PageGroupsX * PageGroupsX;
					GenerateArgs.Add(GroupsPerPage);
					GenerateArgs.Add(1);
					GenerateArgs.Add(0); // Unused
				}
			}

			InGraphBuilder.QueueBufferUpload(GenerateData.GenerateArgsBuffer, GenerateArgs.GetData(), GenerateArgs.Num() * sizeof(GenerateArgs[0]));
		}
	}

	// Each input binds its own zone's static info (one input only ever affects one zone).
	auto MakeDispatch = [&GenerateData, &InWaterStaticInfo, &Cache = FFTCache](const FWaterInputProxy& Input)
	{
		return FWaterDisplacementInputDispatchData(GenerateData, InWaterStaticInfo.GetZone(Input.GetZoneIndex()), InWaterStaticInfo.Global, Input.GetZoneIndex(), Cache);
	};

	// Prepare each surviving input before culling its tiles and generating displacement.
	for (uint32 InputIndex = 0; InputIndex < NumInputs; ++InputIndex)
	{
		GenerateData.SetPageListForInput(InputIndex);

		const FWaterDisplacementInputDispatchData Dispatch = MakeDispatch(*VisibleInputs[InputIndex]);
		VisibleInputs[InputIndex]->PrepareGenerate_RenderThread(InGraphBuilder, Dispatch);
	}

	AddZoneInputCullPasses(InGraphBuilder, GenerateData, InWaterStaticInfo, MakeArrayView(VisibleInputs.GetData(), NumInputs), ShaderMap, EWaterPageKind::Shape);

	// Inputs sharing an overlap batch have pairwise disjoint XY bounds, so their dispatches can never write the
	// same atlas texel and are safe to run without UAV barriers between them. Batches are packed over the
	// surviving inputs so culling an input can merge the batches around it.
	AssignOverlapBatches(MakeArrayView(VisibleInputs.GetData(), NumInputs), PreparedView.BatchIndices);
}

void FWaterStageDisplacement::FFrame::GeneratePhase_RT(FRDGBuilder& InGraphBuilder, FPreparedView& PreparedView,
	const FWaterStaticInfoData& InWaterStaticInfo, EWaterPageKind PageKind)
{
	FWaterInputGenerateData& GenerateData = PreparedView.GenerateData;
	if (PreparedView.VisibleInputs.IsEmpty() || (PageKind == EWaterPageKind::Normals && !GenerateData.NormalsAtlasData))
	{
		return;
	}

	RDG_EVENT_SCOPE_STAT(InGraphBuilder, FWaterInputs_Generate, "FWaterInputs::Generate(Kind: %u)", (uint32)PageKind);

	RenderCaptureInterface::FScopedCapture RenderCapture(WaterStageDisplacement::bTriggerRenderCapture, InGraphBuilder, TEXT("WaterInputs"));
	WaterStageDisplacement::bTriggerRenderCapture = false;

	const FWaterDataAtlasData& InShapeAtlasData = GenerateData.ShapeAtlasData;
	const FWaterDataAtlasData* InNormalsAtlasData = GenerateData.NormalsAtlasData.GetPtrOrNull();
	const TArray<const FWaterInputProxy*, TInlineAllocator<InlineInputCapacity>>& VisibleInputs = PreparedView.VisibleInputs;
	const TArray<int32, TInlineAllocator<InlineInputCapacity>>& BatchIndices = PreparedView.BatchIndices;
	const FCullResults& CullResults = PreparedView.CullResults;
	const uint32 NumInputs = VisibleInputs.Num();
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
	GenerateData.PageKind = PageKind;

	auto MakeDispatch = [&GenerateData, &InWaterStaticInfo, &Cache = FFTCache](const FWaterInputProxy& Input)
	{
		return FWaterDisplacementInputDispatchData(GenerateData, InWaterStaticInfo.GetZone(Input.GetZoneIndex()), InWaterStaticInfo.Global, Input.GetZoneIndex(), Cache);
	};

	if (PageKind == EWaterPageKind::Shape)
	{
		// Phase 1: generate every input's overlapping shape pages, in compositing order.
		FRDGTextureUAVRef BatchUAV = InShapeAtlasData.AtlasRDGTextureUAV;
		for (uint32 InputIndex = 0; InputIndex < NumInputs; ++InputIndex)
		{
			GenerateData.SetPageListForInput(InputIndex);
			GenerateData.InputWeight = CullResults.Weights[InputIndex];

			if (WaterStageDisplacement::bOverlapDispatches && (InputIndex == 0 || BatchIndices[InputIndex] != BatchIndices[InputIndex - 1]))
			{
				// Batch members have disjoint XY bounds or different zones, so they never write the same atlas texel.
				// Sharing one handle permits overlap within the batch; a fresh handle retains ordering against earlier batches.
				BatchUAV = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(InShapeAtlasData.AtlasRDGTexture, 0), ERDGUnorderedAccessViewFlags::SkipBarrier);
			}

			GenerateData.OutDisplacementsUAV = BatchUAV;

			// Inputs with dependent dispatches must retain their internal barriers.
			GenerateData.OutDisplacementsTrackedUAV = InShapeAtlasData.AtlasRDGTextureUAV;

			const FWaterDisplacementInputDispatchData Dispatch = MakeDispatch(*VisibleInputs[InputIndex]);

			WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::WaveInputShape, WaterProfiling::InputLabel(*VisibleInputs[InputIndex]));
			VisibleInputs[InputIndex]->Generate_RenderThread(InGraphBuilder, Dispatch);
		}
	}
	else
	{
		AddZoneInputCullPasses(InGraphBuilder, GenerateData, InWaterStaticInfo, MakeArrayView(VisibleInputs.GetData(), NumInputs), ShaderMap, EWaterPageKind::Normals);

		// Compose once at the normals ladder's resolution, including one derivative halo texel.
		const FIntPoint ScratchExtent = InNormalsAtlasData->AtlasRDGTexture->Desc.Extent / int32(WATER_NORMALS_PAGE_RES_TOTAL) * int32(WATER_NORMALS_DISPLACEMENT_PAGE_RES);
		const FRDGTextureRef Displacement = InGraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(ScratchExtent, WaterAtlasLayout::NormalsDisplacementFormat, FClearValueBinding::None, TexCreate_UAV | TexCreate_ShaderResource), TEXT("WaterNormals.ComposedDisplacement"));
		const FRDGTextureUAVRef DisplacementUAV = InGraphBuilder.CreateUAV(Displacement);
		{
			// Only this view's resident pages are cleared; inputs and the resolve never touch scratch outside them.
			FWaterAtlasClearComposedDisplacementCS::FParameters* ClearParameters = InGraphBuilder.AllocParameters<FWaterAtlasClearComposedDisplacementCS::FParameters>();
			ClearParameters->AtlasArgsBuffer = NormalsDispatchArgs;
			ClearParameters->InAtlasPageCounter = InGraphBuilder.CreateSRV(InNormalsAtlasData->ArgsBuffer, PF_R32_UINT);
			ClearParameters->InAtlasPageToSlot = InGraphBuilder.CreateSRV(InNormalsAtlasData->AtlasPageToSlotBuffer, PF_R32_UINT);
			ClearParameters->InHashTablePayload = InGraphBuilder.CreateSRV(InNormalsAtlasData->HashTablePayloadBuffer);
			ClearParameters->OutDisplacement = DisplacementUAV;
			ClearParameters->InPageResTotal = InNormalsAtlasData->PageResTotal;
			ClearParameters->InAtlasPageCapacity = InNormalsAtlasData->AtlasPageCapacity;
			ClearParameters->InOwnerViewKey = InNormalsAtlasData->OwnerViewKey;
			TShaderMapRef<FWaterAtlasClearComposedDisplacementCS> ClearShader(ShaderMap);
			FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterNormalsComposedDisplacementClear"), ClearShader, ClearParameters, NormalsDispatchArgs, 0);
		}

		FRDGTextureUAVRef BatchUAV = DisplacementUAV;
		int32 PrevDispatchedBatch = INDEX_NONE;
		for (uint32 InputIndex = 0; InputIndex < NumInputs; ++InputIndex)
		{
			if (!VisibleInputs[InputIndex]->AffectsNormalsPages())
			{
				continue;
			}

			GenerateData.SetPageListForInput(InputIndex);
			GenerateData.InputWeight = CullResults.Weights[InputIndex];

			// Compare against the previous input actually dispatched in this phase; skipped inputs
			// would otherwise let two different-batch dispatches share the skip-barrier UAV.
			if (WaterStageDisplacement::bOverlapDispatches && BatchIndices[InputIndex] != PrevDispatchedBatch)
			{
				// Batch members write disjoint texels in the composed-displacement scratch, including its derivative halos.
				// Share a handle within the batch; a fresh handle orders it after previous batches and the initial clear.
				BatchUAV = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(Displacement, 0), ERDGUnorderedAccessViewFlags::SkipBarrier);
			}

			PrevDispatchedBatch = BatchIndices[InputIndex];
			GenerateData.OutDisplacementsUAV = BatchUAV;
			// Keep dependent dispatches ordered within an otherwise independent input batch.
			GenerateData.OutDisplacementsTrackedUAV = DisplacementUAV;

			const FWaterDisplacementInputDispatchData Dispatch = MakeDispatch(*VisibleInputs[InputIndex]);

			WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::WaveInputNormals, WaterProfiling::InputLabel(*VisibleInputs[InputIndex]));
			VisibleInputs[InputIndex]->Generate_RenderThread(InGraphBuilder, Dispatch);
		}

		FWaterAtlasResolveNormalsCS::FParameters* Parameters = InGraphBuilder.AllocParameters<FWaterAtlasResolveNormalsCS::FParameters>();
		Parameters->AtlasArgsBuffer = NormalsDispatchArgs;
		Parameters->InAtlasPageCounter = InGraphBuilder.CreateSRV(InNormalsAtlasData->ArgsBuffer, PF_R32_UINT);
		Parameters->InAtlasPageToSlot = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(InNormalsAtlasData->AtlasPageToSlotBuffer, PF_R32_UINT));
		Parameters->InHashTablePayload = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(InNormalsAtlasData->HashTablePayloadBuffer));
		Parameters->InDisplacement = Displacement;
		Parameters->OutNormals = InNormalsAtlasData->AtlasRDGTextureUAV;
		Parameters->InPageResTotal = InNormalsAtlasData->PageResTotal;
		Parameters->InPageResUsable = InNormalsAtlasData->UsableRes;
		Parameters->InAtlasPageCapacity = InNormalsAtlasData->AtlasPageCapacity;
		Parameters->InOwnerViewKey = InNormalsAtlasData->OwnerViewKey;
		Parameters->InPageExtentLOD0 = InNormalsAtlasData->Ladder.AnchorPageExtent;

		TShaderMapRef<FWaterAtlasResolveNormalsCS> ResolveShader(ShaderMap);
		FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterAtlasResolveNormals"), ResolveShader, Parameters, NormalsDispatchArgs, 0);
	}
}

void FWaterStageDisplacement::FFrame::AddZoneInputCullPasses(FRDGBuilder& InGraphBuilder, FWaterInputGenerateData& InGenerateData,
	const FWaterStaticInfoData& InWaterStaticInfo, TConstArrayView<const FWaterInputProxy*> InVisibleInputs, FGlobalShaderMap* InShaderMap, EWaterPageKind InPageKindFilter)
{
	// The filtered kind's atlas: each zone's resident pages are matched against that zone's visible inputs only.
	const FWaterDataAtlasData& AtlasData = InPageKindFilter == EWaterPageKind::Normals ? InGenerateData.NormalsAtlasData.GetValue() : InGenerateData.ShapeAtlasData;
	const uint32 NumInputs = InVisibleInputs.Num();

	// Visible inputs grouped by zone, preserving their index in the visible list (the page-list slot).
	TStaticArray<TArray<uint32, TInlineAllocator<8>>, WATER_MAX_ZONES> InputsPerZone;
	for (uint32 InputIndex = 0; InputIndex < NumInputs; ++InputIndex)
	{
		const int32 ZoneIndex = InVisibleInputs[InputIndex]->GetZoneIndex();
		if (ensure(ZoneIndex >= 0 && ZoneIndex < WATER_MAX_ZONES))
		{
			InputsPerZone[ZoneIndex].Add(InputIndex);
		}
	}

	// Each input in a zone reuses the same GPU-derived candidate dispatch arguments.
	FRDGBufferRef ZoneArgsBuffer = InGraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), WATER_MAX_ZONES * 3), TEXT("WaterInputs.ZoneInputCullArgs"));
	const FRDGBufferSRVRef ZonePageCountSRV = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(AtlasData.ZonePageCountBuffer, PF_R32_UINT));
	{
		WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::InputCull);
		FWaterZonePageArgsCS::FParameters* ArgsParameters = InGraphBuilder.AllocParameters<FWaterZonePageArgsCS::FParameters>();
		ArgsParameters->InZonePageCount = ZonePageCountSRV;
		ArgsParameters->InAtlasPageCapacity = AtlasData.AtlasPageCapacity;
		for (int32 ZoneIndex = 0; ZoneIndex < WATER_MAX_ZONES; ++ZoneIndex)
		{
			ArgsParameters->InZoneNumInputs[ZoneIndex] = FUintVector4(InputsPerZone[ZoneIndex].IsEmpty() ? 0u : 1u, 0u, 0u, 0u);
		}
		ArgsParameters->OutZoneInputCullArgs = InGraphBuilder.CreateUAV(ZoneArgsBuffer, PF_R32_UINT);

		TShaderMapRef<FWaterZonePageArgsCS> ArgsShader(InShaderMap);
		FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterZoneInputCullArgs(Kind: %u)", (uint32)InPageKindFilter), ArgsShader, ArgsParameters, FIntVector(1, 1, 1));
	}

	const FRDGBufferSRVRef PayloadSRV = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(AtlasData.HashTablePayloadBuffer));
	const FRDGBufferSRVRef PageToSlotSRV = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(AtlasData.AtlasPageToSlotBuffer, PF_R32_UINT));
	const FRDGBufferSRVRef ZonePageListSRV = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(AtlasData.ZonePageListBuffer, PF_R32_UINT));
	// Each input owns a unique ListIndex: its counter and bounded page-list range cannot overlap another cull's writes.
	// Culls read shared page data, never each other's outputs. Reuse these handles to overlap them; uploads and the
	// later UAV-to-indirect/SRV transitions still order initialization and generation around the entire cull group.
	const FRDGBufferUAVRef PageIndicesUAV = InGraphBuilder.CreateUAV(FRDGBufferUAVDesc(InGenerateData.PageIndicesPerInput, PF_R32_UINT), ERDGUnorderedAccessViewFlags::SkipBarrier);
	const FRDGBufferUAVRef GenerateArgsUAV = InGraphBuilder.CreateUAV(FRDGBufferUAVDesc(InGenerateData.GenerateArgsBuffer, PF_R32_UINT), ERDGUnorderedAccessViewFlags::SkipBarrier);

	for (int32 ZoneIndex = 0; ZoneIndex < WATER_MAX_ZONES; ++ZoneIndex)
	{
		const TArray<uint32, TInlineAllocator<8>>& ZoneInputs = InputsPerZone[ZoneIndex];
		if (ZoneInputs.IsEmpty())
		{
			continue;
		}

		for (uint32 InputIndex : ZoneInputs)
		{
			const FWaterInputProxy& Input = *InVisibleInputs[InputIndex];
			if (InPageKindFilter == EWaterPageKind::Normals && !Input.AffectsNormalsPages())
			{
				continue;
			}

			FWaterInputTileCullData CullData;
			CullData.WorldOrigin = -FVector2D(AtlasData.PreViewTranslation);
			CullData.CandidateArgsOffset = ZoneIndex * 3 * sizeof(uint32);
			CullData.Parameters.Emplace<FWaterInputAtlasTileCullParameters>();
			FWaterInputAtlasTileCullParameters& Parameters = CullData.Parameters.Get<FWaterInputAtlasTileCullParameters>();
			Parameters.CandidateArgs = ZoneArgsBuffer;
			Parameters.InOwnerViewKey = AtlasData.OwnerViewKey;
			Parameters.InHashTablePayload = PayloadSRV;
			Parameters.InAtlasPageToSlot = PageToSlotSRV;
			Parameters.InZonePageCount = ZonePageCountSRV;
			Parameters.InZonePageList = ZonePageListSRV;
			Parameters.InZonePageListStride = AtlasData.GetZonePageListStride();
			Parameters.InZoneIndex = (uint32)ZoneIndex;
			Parameters.InAtlasPageCapacity = AtlasData.AtlasPageCapacity;
			Parameters.InPageAnchorExtent = AtlasData.Ladder.AnchorPageExtent;
			Parameters.InPageResTotal = AtlasData.PageResTotal;

			for (uint32 LOD = 0; LOD < WATER_MAX_ANCHOR_LODS; ++LOD)
			{
				Parameters.InLadderGridAnchors[LOD] = AtlasData.LadderGridAnchors.PerLOD[LOD];
			}

			const FBox& Bounds = Input.GetBoundsAABB();
			Parameters.InputBounds = FVector4f(
				(float)(Bounds.Min.X - CullData.WorldOrigin.X), (float)(Bounds.Min.Y - CullData.WorldOrigin.Y),
				(float)(Bounds.Max.X - CullData.WorldOrigin.X), (float)(Bounds.Max.Y - CullData.WorldOrigin.Y));

			const uint32 ListIndex = InputIndex * WATER_PAGE_KIND_COUNT + (uint32)InPageKindFilter;

			Parameters.OutputTileOffset = ListIndex * InGenerateData.PageListStride;
			Parameters.OutputArgsOffset = ListIndex * 4;
			Parameters.OutTileIndices = PageIndicesUAV;
			Parameters.OutGenerateArgs = GenerateArgsUAV;

			WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector,
				InPageKindFilter == EWaterPageKind::Shape ? EWaterProfilingCategory::WaveInputShape : EWaterProfilingCategory::WaveInputNormals,
				WaterProfiling::InputLabel(Input));
			Input.CullTiles_RenderThread(InGraphBuilder, CullData);
		}
	}
}

void FWaterStageDisplacement::FFrame::CullInputs(const FInputList& InputList, const FWaterInputsCullData& InCullData, uint32 OwnerViewKey, FCullResults& OutResults) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FWaterStageDisplacement::CullInputs);

	const TConstArrayView<const FWaterInputProxy*> Inputs = InputList.Inputs;

	OutResults.VisibleInputIndices.Reset();
	OutResults.Weights.Reset();

	// The distance fade weight itself always applies (it is a content setting), but dropping zero-weight
	// inputs is a culling optimization gated by r.Water.Inputs.CPUCull like the view cull.
	const bool bViewCull = WaterStageDisplacement::bCPUCull && InCullData.bEnabled && !InCullData.Views.IsEmpty();

#if WATER_CULLING_LOG
	if (!bViewCull)
	{
		const TCHAR* Reason = !WaterStageDisplacement::bCPUCull ? TEXT("r.Water.Inputs.CPUCull=0")
			: !InCullData.bEnabled ? TEXT("a page requestor could not enumerate its positions on the CPU")
			: TEXT("no views recorded");
		UE_LOGF(LogWater, Log, "[Water] Input cull report: view culling DISABLED (%ls), only the max-distance fade applies. %d inputs:", Reason, Inputs.Num());
	}
	else
	{
		UE_LOGF(LogWater, Log, "[Water] Input cull report: %d views, %d request positions (request margin %.0fm):", InCullData.Views.Num(), InCullData.RequestPositionsXY.Num(), InCullData.RequestPageExtent / 100.0);

		for (int32 ViewIndex = 0; ViewIndex < InCullData.Views.Num(); ++ViewIndex)
		{
			const FWaterInputsCullData::FView& View = InCullData.Views[ViewIndex];
			UE_LOGF(LogWater, Log, "  View %d: observer (%.0f, %.0f), coverage half-extent %.0fm", ViewIndex, View.ObserverXY.X, View.ObserverXY.Y, View.CoverageHalfExtent / 100.0);
		}
	}
#endif

	TArray<FVector, TInlineAllocator<4>> ObserverPositions;
	for (const FWaterInputsCullData::FView& View : InCullData.Views)
	{
		ObserverPositions.Add(View.ObserverPosition);
	}

	// Other inputs can move the surface vertically. Use the zone's page culling height range while retaining each input's XY footprint.
	FVector2d ZoneZBands[WATER_MAX_ZONES];
	for (const FWaterZoneCullBounds& Zone : InputList.GetZoneBounds())
	{
		ZoneZBands[Zone.ZoneIndex] = FVector2d(Zone.Bounds.Min.Z, Zone.Bounds.Max.Z);
	}

	// Matches the horizontal displacement expansion in the GPU shape page cull: displaced geometry can
	// be pulled horizontally into view from just outside a footprint. The tighter normals page cull needs
	// no extra margin here - a normals page only exists where a resident shape page was sampled, so this
	// shape-coverage mirror already covers both phases.
	const double HorizontalDisplacementMargin = WaterDisplacementBounds::GetMaxHorizontalDisplacement();

	for (int32 InputIndex = 0; InputIndex < Inputs.Num(); ++InputIndex)
	{
		// View routing is mandatory even when optional bounds culling is disabled.
		if (!Inputs[InputIndex]->AppliesToView(OwnerViewKey))
		{
			continue;
		}

		const float InputWeight = Inputs[InputIndex]->ComputeWeight(ObserverPositions);
		if (WaterStageDisplacement::bCPUCull && InputWeight < WaterStageDisplacement::MinInputWeight)
		{
#if WATER_CULLING_LOG
			UE_LOGF(LogWater, Log, "  CULLED  '%ls' (%ls) beyond MaxDistance %.0fm", *Inputs[InputIndex]->GetDebugLabel(), Inputs[InputIndex]->GetInputTypeName(), Inputs[InputIndex]->GetMaxDistance() / 100.0f);
#endif
			continue;
		}

		const FBox& Bounds = Inputs[InputIndex]->GetBoundsAABB();
		const int32 InputZoneIndex = Inputs[InputIndex]->GetZoneIndex();
		const FVector2d BoundsMin(Bounds.Min.X - HorizontalDisplacementMargin, Bounds.Min.Y - HorizontalDisplacementMargin);
		const FVector2d BoundsMax(Bounds.Max.X + HorizontalDisplacementMargin, Bounds.Max.Y + HorizontalDisplacementMargin);

		bool bVisible = !bViewCull;
#if WATER_CULLING_LOG
		int32 KeptByViewIndex = INDEX_NONE;
		FVector2D KeptByPosition = FVector2D::ZeroVector;
#endif

		if (bViewCull)
		{
			const FVector2d ZBand = ZoneZBands[InputZoneIndex];
			for (int32 ViewIndex = 0; ViewIndex < InCullData.Views.Num(); ++ViewIndex)
			{
				const FWaterInputsCullData::FView& View = InCullData.Views[ViewIndex];

				// No page exists outside the clipmap coverage square around this view's observer.
				const FVector2d CoverageMin = View.ObserverXY - View.CoverageHalfExtent;
				const FVector2d CoverageMax = View.ObserverXY + View.CoverageHalfExtent;
				if (BoundsMax.X < CoverageMin.X || BoundsMin.X > CoverageMax.X ||
					BoundsMax.Y < CoverageMin.Y || BoundsMin.Y > CoverageMax.Y)
				{
					continue;
				}

				// Clip to the coverage square so a large input can't pass the frustum test via a region with no pages.
				const FVector2d ClippedMin(FMath::Max(BoundsMin.X, CoverageMin.X), FMath::Max(BoundsMin.Y, CoverageMin.Y));
				const FVector2d ClippedMax(FMath::Min(BoundsMax.X, CoverageMax.X), FMath::Min(BoundsMax.Y, CoverageMax.Y));

				const FVector Center(0.5 * (ClippedMin.X + ClippedMax.X), 0.5 * (ClippedMin.Y + ClippedMax.Y), 0.5 * (ZBand.X + ZBand.Y));
				const FVector Extent(0.5 * (ClippedMax.X - ClippedMin.X), 0.5 * (ClippedMax.Y - ClippedMin.Y), 0.5 * (ZBand.Y - ZBand.X));

				if (View.Frustum.IntersectBox(Center, Extent))
				{
					bVisible = true;
#if WATER_CULLING_LOG
					KeptByViewIndex = ViewIndex;
#endif
					break;
				}
			}

			// Page-request positions (e.g. water queries) force pages resident wherever they land, so any input
			// whose footprint can share a page with one must generate for correct results.
			if (!bVisible)
			{
				for (int32 PositionIndex = 0; PositionIndex < InCullData.RequestPositionsXY.Num(); ++PositionIndex)
				{
					// A request only keeps inputs of its own zone alive (untagged requests keep any zone).
					const int32 RequestZoneIndex = InCullData.RequestZoneIndices.IsValidIndex(PositionIndex) ? InCullData.RequestZoneIndices[PositionIndex] : INDEX_NONE;
					if (RequestZoneIndex != INDEX_NONE && RequestZoneIndex != InputZoneIndex)
					{
						continue;
					}

					const FVector2D& Position = InCullData.RequestPositionsXY[PositionIndex];
					if (Position.X >= BoundsMin.X - InCullData.RequestPageExtent && Position.X <= BoundsMax.X + InCullData.RequestPageExtent &&
						Position.Y >= BoundsMin.Y - InCullData.RequestPageExtent && Position.Y <= BoundsMax.Y + InCullData.RequestPageExtent)
					{
						bVisible = true;
#if WATER_CULLING_LOG
						KeptByPosition = Position;
#endif
						break;
					}
				}
			}
		}

#if WATER_CULLING_LOG
		{
			const FString Label = FString::Printf(TEXT("'%s' (%s)"), *Inputs[InputIndex]->GetDebugLabel(), Inputs[InputIndex]->GetInputTypeName());
			const FString WeightSuffix = InputWeight < 1.0f ? FString::Printf(TEXT(", distance weight %.2f"), InputWeight) : FString();
			if (KeptByViewIndex != INDEX_NONE)
			{
				UE_LOGF(LogWater, Log, "  VISIBLE %ls - view %d frustum%ls", *Label, KeptByViewIndex, *WeightSuffix);
			}
			else if (bVisible && bViewCull)
			{
				UE_LOGF(LogWater, Log, "  VISIBLE %ls - request position (%.0f, %.0f)%ls", *Label, KeptByPosition.X, KeptByPosition.Y, *WeightSuffix);
			}
			else if (bVisible)
			{
				UE_LOGF(LogWater, Log, "  VISIBLE %ls - view culling disabled%ls", *Label, *WeightSuffix);
			}
			else
			{
				UE_LOGF(LogWater, Log, "  CULLED  %ls", *Label);
			}
		}
#endif

		if (bVisible)
		{
			OutResults.VisibleInputIndices.Add(InputIndex);
			OutResults.Weights.Add(InputWeight);
		}
	}

#if WATER_CULLING_LOG
	UE_LOGF(LogWater, Log, "[Water] Input cull report: %d visible, %d culled.", OutResults.VisibleInputIndices.Num(), Inputs.Num() - OutResults.VisibleInputIndices.Num());
#endif
}

void FWaterStageDisplacement::AssignOverlapBatches(TConstArrayView<const FWaterInputProxy*> InInputs, TArray<int32, TInlineAllocator<InlineInputCapacity>>& OutBatchIndices)
{
	// Greedy run packing in compositing order: grow the batch until an input conflicts with a member, then start
	// a new batch. Boundary barriers order against ALL earlier inputs, so members need only be pairwise disjoint.
	OutBatchIndices.SetNum(InInputs.Num());

	int32 CurrentBatch = 0;
	int32 CurrentBatchFirstInput = 0;

	for (int32 InputIndex = 0; InputIndex < InInputs.Num(); ++InputIndex)
	{
		for (int32 MemberIndex = CurrentBatchFirstInput; MemberIndex < InputIndex; ++MemberIndex)
		{
			if (WaterStageDisplacement::InputsConflict(*InInputs[InputIndex], *InInputs[MemberIndex]))
			{
				++CurrentBatch;
				CurrentBatchFirstInput = InputIndex;
				break;
			}
		}

		OutBatchIndices[InputIndex] = CurrentBatch;
	}
}

TRDGUniformBufferRef<FWaterInputUniformParameters> FWaterInputProxy::CreateWaterInputUniformBuffer(FRDGBuilder& InGraphBuilder, const FWaterInputGenerateData& InGenerateData) const
{
	FWaterInputUniformParameters* Parameters = InGraphBuilder.AllocParameters<FWaterInputUniformParameters>();

	Parameters->IsNormalsBand = InGenerateData.GetIsNormalsBand();
	Parameters->ShapeRing0TexelSize = InGenerateData.ShapeAtlasData.GetTexelSizeLOD0();
	Parameters->PageResUsable = InGenerateData.GetPageResUsable();

	for (uint32 LodIndex = 0; LodIndex < WATER_MAX_ANCHOR_LODS; ++LodIndex)
	{
		Parameters->LadderGridAnchors[LodIndex] = InGenerateData.GetAtlasData().LadderGridAnchors.PerLOD[LodIndex];
	}

	return InGraphBuilder.CreateUniformBuffer(Parameters);
}

/** Each zone needs its own page for the same XY tile. Even a small overlap can increase capacity for the whole atlas. */
static int32 ComputeMaxStackedZones(TConstArrayView<FBox2D> Bounds)
{
	// Each overlap starts at a pair of lower edges. Half-open bounds exclude zones that only touch.
	int32 MaxStacked = 0;
	for (const FBox2D& X : Bounds)
	{
		for (const FBox2D& Y : Bounds)
		{
			const FVector2D Corner(X.Min.X, Y.Min.Y);
			int32 Depth = 0;
			for (const FBox2D& Zone : Bounds)
			{
				if (Corner.X >= Zone.Min.X && Corner.X < Zone.Max.X && Corner.Y >= Zone.Min.Y && Corner.Y < Zone.Max.Y)
				{
					++Depth;
				}
			}

			MaxStacked = FMath::Max(MaxStacked, Depth);
		}
	}

	return MaxStacked;
}

/** Zone notifications can arrive in batches while a level streams. Recompute once when the atlas next needs the count. */
struct FWaterStageDisplacement::FZoneOverlapCache
{
	void OnWaterZonesChanged(bool, const FSoftObjectPath&) { MaxStackedZones = INDEX_NONE; }

	/** Zero is a valid result for an empty world. */
	int32 MaxStackedZones = INDEX_NONE;
};

FWaterDisplacementZoneSettings FWaterStageDisplacement::GetZoneSettings_GameThread(UWorld* World)
{
	check(IsInGameThread());

	if (!ZoneOverlapCache)
	{
		if (UWaterInputsSubsystem* Inputs = UWorld::GetSubsystem<UWaterInputsSubsystem>(World))
		{
			ZoneOverlapCache = MakeShared<FZoneOverlapCache, ESPMode::ThreadSafe>();
			Inputs->OnWaterZonesChanged.AddSP(ZoneOverlapCache.ToSharedRef(), &FZoneOverlapCache::OnWaterZonesChanged);
		}
	}

	// Mesh detail can change independently of the zone bounds, for example when scalability changes.
	FWaterDisplacementZoneSettings Settings;
	const bool bUpdateOverlap = !ZoneOverlapCache || ZoneOverlapCache->MaxStackedZones == INDEX_NONE;
	TArray<FBox2D, TInlineAllocator<WATER_MAX_ZONES>> Bounds;
	int32 NumZones = 0;
	int32 NumZonesWithMesh = 0;

	FWaterBodyManager::ForEachWaterZone(World, [&Settings, &Bounds, bUpdateOverlap, &NumZones, &NumZonesWithMesh](AWaterZone* WaterZone)
	{
		if (!WaterAtlasLayout::IsAtlasZoneIndex(WaterZone->GetWaterZoneIndex()))
		{
			return true;
		}

		++NumZones;

		if (bUpdateOverlap)
		{
			const FBox2D ZoneBounds = WaterZone->GetZoneBounds2D();
			if (ZoneBounds.bIsValid)
			{
				Bounds.Add(ZoneBounds);
			}
		}

		// Take all three LOD settings from the finest mesh so the atlas follows that mesh's detail transitions.
		if (const UWaterMeshComponent* WaterMesh = WaterZone->GetWaterMeshComponent())
		{
			++NumZonesWithMesh;
			const float EdgeLength = WaterMesh->GetLOD0QuadEdgeLength();

			if (EdgeLength > 0.0f && (Settings.GeometryQuadEdgeLength == 0.0f || EdgeLength < Settings.GeometryQuadEdgeLength))
			{
				Settings.GeometryQuadEdgeLength = EdgeLength;
				Settings.LOD0Distance = WaterMesh->GetLOD0Distance();
				// The mesh caps its vertical LOD at the last level of its quadtree.
				Settings.GeometryMaxLOD = WaterMesh->GetWaterQuadTreeBuilder().GetTreeDepth() - 1;
			}
		}

		return true;
	});

	Settings.MaxStackedZones = bUpdateOverlap ? ComputeMaxStackedZones(Bounds) : ZoneOverlapCache->MaxStackedZones;

	if (bUpdateOverlap && ZoneOverlapCache)
	{
		ZoneOverlapCache->MaxStackedZones = Settings.MaxStackedZones;
	}

#if !NO_LOGGING
	// A zero edge length is expected until the first registered zone has built its mesh.
	static float LastLoggedQuadEdgeLength = -1.0f;
	if (Settings.GeometryQuadEdgeLength != LastLoggedQuadEdgeLength)
	{
		UE_LOGF(LogWater, VeryVerbose, "Water geometry densest (LOD0) non-diagonal quad edge length = %.2f cm (LOD0 geometry used out to %.1f cm; %d supported water zones, %d with a water mesh). Atlas min shape texel size follows this unless r.Water.Atlas.Displacement.OverrideMinTexelSize is set.",
			Settings.GeometryQuadEdgeLength, Settings.LOD0Distance, NumZones, NumZonesWithMesh);
		LastLoggedQuadEdgeLength = Settings.GeometryQuadEdgeLength;
	}
#endif

	return Settings;
}

void FWaterStageDisplacement::Update_GameThread(const FWaterStageUpdateContext& Context)
{
	check(IsInGameThread());

	FWaterDisplacementViewData ViewData;
	if (Context.bHasAtlasWriters)
	{
		ViewData.DebugWorld = Context.World;
		ViewData.ZoneSettings = GetZoneSettings_GameThread(Context.World);
	}

	// An empty observer list releases both atlases, including on disable and zone removal.
	ENQUEUE_RENDER_COMMAND(UpdateWaterDisplacementViewData)([SceneInterface = Context.Scene, ViewData = MoveTemp(ViewData)](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(SceneInterface))
		{
			if (FWaterStageDisplacement* Stage = Extension->FindStage_RT<FWaterStageDisplacement>())
			{
				Stage->UpdateViewData_RenderThread(ViewData, Extension->GetViewParams_RenderThread());
			}
		}
	});
}
