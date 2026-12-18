// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterSceneExtension.h"

#include "GlobalRenderResources.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphEvent.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RenderResource.h"
#include "RHIResources.h"
#include "RHIResourceUtils.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "SceneUniformBuffer.h"
#include "SceneView.h"
#include "ShaderParameterMacros.h"
#include "SystemTextures.h"
#include "WaterBodyManager.h"
#include "WaterCommon.h"
#include "WaterGeneration.h"
#include "WaterModule.h"
#include "WaterProfiling.h"
#include "WaterQueryProxy.h"
#include "WaterQuerySubsystem.h"
#include "WaterSceneParameters.h"
#include "WaterSubsystem.h"
#include "WaterViewDataDefinitions.h"
#include "DynamicData/WaterDataAtlas.h"
#include "DynamicData/WaterDataAtlasStorage.h"
#include "DynamicData/WaterInputsProxy.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "Engine/World.h"
#include "Inputs/WaterInputProxy.h"
#include "Math/Box.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ShowFlags/EditorShowFlags.h"
#include "Sim/WaterFoamSimulation.h"
#include "Sim/WaterHeightfieldSimulation.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectKey.h"
#include "Inputs/FFT/WaterFFT.h"

IMPLEMENT_SCENE_EXTENSION(FWaterSceneExtension);

#if HAS_GPU_STATS && RDG_EVENTS
static FWaterProfilingId GetStageTimingId(FWaterStageTypeId Type)
{
	if (Type == GetWaterStageTypeId<FWaterStageDisplacement>())
	{
		return {EWaterProfilingCategory::WaterDisplacements};
	}

	if (Type == GetWaterStageTypeId<FWaterStageHeightfield>())
	{
		return {EWaterProfilingCategory::HeightfieldUpdate};
	}

	if (Type == GetWaterStageTypeId<FWaterStageFoam>())
	{
		return {EWaterProfilingCategory::FoamUpdate};
	}

	return {EWaterProfilingCategory::UncategorizedInput, Type.GetName()};
}
#endif

void FWaterViewSnapshot::BeginFamily(uint64 InFrameCounter)
{
	if (FrameCounter == InFrameCounter)
	{
		return;
	}

	FrameCounter = InFrameCounter;
	constexpr uint64 MaxUnseenFrames = 600;
	for (int32 Index = Observers.Num() - 1; Index >= 0; --Index)
	{
		if (FrameCounter - Observers[Index].LastSeenFrame > MaxUnseenFrames)
		{
			Observers.RemoveAtSwap(Index);
			ViewParams.RemoveAtSwap(Index);
		}
	}
}

int32 FWaterViewSnapshot::FindIndex(uint32 ViewKey) const
{
	return Observers.IndexOfByPredicate([ViewKey](const FObserver& Observer) { return Observer.Key == ViewKey; });
}

FWaterAtlasViewParams& FWaterViewSnapshot::FindOrAdd(uint32 ViewKey)
{
	const int32 Index = FindIndex(ViewKey);
	if (Index == INDEX_NONE)
	{
		Observers.Add({ ViewKey, FrameCounter });
		return ViewParams.AddDefaulted_GetRef();
	}

	Observers[Index].LastSeenFrame = FrameCounter;
	return ViewParams[Index];
}

const FWaterAtlasViewParams* FWaterViewSnapshot::Find(uint32 ViewKey) const
{
	const int32 Index = FindIndex(ViewKey);
	return Index != INDEX_NONE ? &ViewParams[Index] : nullptr;
}

FWaterSceneExtension::FWaterSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, TimingCollector(MakeShared<FWaterProfilingCollector>())
{
	if (UWaterQuerySubsystem* Queries = UWorld::GetSubsystem<UWaterQuerySubsystem>(InScene.GetWorld()))
	{
		QueryProxy = Queries->Proxy;
	}

	WaterInputsProxy = MakeShared<FWaterInputsProxy>();
	FFTSlopeVarianceCache = MakeUnique<FWaterFFTSlopeVarianceCache>();
	RegisterStages();
}

FWaterSceneExtension::~FWaterSceneExtension()
{
	AuthoredInputHandles.Reset();
}

void FWaterSceneExtension::RegisterStages()
{
	RenderStages.Register(MakeUnique<FWaterStageHeightfield>());
	RenderStages.Register(MakeUnique<FWaterStageDisplacement>());
	RenderStages.Register(MakeUnique<FWaterStageFoam>());

	for (const FWaterRenderStageRegistry::FStage& Stage : RenderStages.GetAllRegisteredStages())
	{
		GameThreadStages.Add({ Stage.Handle, Stage.TypeId, Stage.Order, Stage.Implementation.Get() });
	}
}

void FWaterSceneExtension::RegisterStage_GameThread(FWaterStageRegistrationHandle Handle, TUniquePtr<IWaterRenderStage> Stage)
{
	check(IsInGameThread() && !bUpdatingStages_GT);
	check(Handle.IsValid() && Stage);
	const FWaterStageTypeId TypeId = Stage->GetTypeId();
	const int32 Order = Stage->GetOrder();
	const bool bTypeInUse = GameThreadStages.ContainsByPredicate([TypeId](const FGameThreadStage& Entry)
	{
		return Entry.TypeId == TypeId;
	});
	const bool bAccepted = ensureMsgf(!bTypeInUse, TEXT("Water stage registration failed: stage type %s is already registered in this scene."), TypeId.GetName());
	if (bAccepted)
	{
		GameThreadStages.Add({ Handle, TypeId, Order, Stage.Get() });
		GameThreadStages.StableSort([](const FGameThreadStage& A, const FGameThreadStage& B)
		{
			return A.Order < B.Order;
		});
	}

	// Even a rejected stage is destroyed on the render thread, matching accepted stages' lifetime contract.
	ENQUEUE_RENDER_COMMAND(RegisterWaterStage)([ScenePointer = &Scene, Handle, bAccepted, Stage = MoveTemp(Stage)](FRHICommandListImmediate&) mutable
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(ScenePointer); Extension && bAccepted)
		{
			Extension->RenderStages.RegisterWithHandle(Handle, MoveTemp(Stage));
		}
	});
}

void FWaterSceneExtension::UnregisterStage_GameThread(FWaterStageRegistrationHandle Handle)
{
	check(IsInGameThread() && !bUpdatingStages_GT);
	GameThreadStages.RemoveAll([Handle](const FGameThreadStage& Stage)
	{
		return Stage.Handle == Handle;
	});

	ENQUEUE_RENDER_COMMAND(UnregisterWaterStage)([ScenePointer = &Scene, Handle](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(ScenePointer))
		{
			Extension->RenderStages.Unregister(Handle);
		}
	});
}

void FWaterSceneExtension::UpdateStages_GameThread(const FWaterStageUpdateContext& Context)
{
	check(IsInGameThread() && !bUpdatingStages_GT);
	TRACE_CPUPROFILER_EVENT_SCOPE(WaterStageUpdate);
	TGuardValue<bool> UpdatingStages(bUpdatingStages_GT, true);

	const FWaterBodyManager* Manager = UWaterSubsystem::GetWaterBodyManager(Context.World);
	const float MaxWaveHeight = Manager ? Manager->GetGlobalMaxWaveHeight() : 0.0f;
	if (MaxWaveHeight != LastMaxWaveHeight_GT)
	{
		LastMaxWaveHeight_GT = MaxWaveHeight;
		ENQUEUE_RENDER_COMMAND(UpdateWaterMaxWaveHeight)([ScenePointer = &Scene, MaxWaveHeight](FRHICommandListImmediate&)
		{
			if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(ScenePointer))
			{
				Extension->StaticInfo.Global.MaxWaveHeight = MaxWaveHeight;
			}
		});
	}

	for (const FGameThreadStage& Stage : GameThreadStages)
	{
		Stage.Implementation->Update_GameThread(Context);
	}
}

IWaterRenderStage* FWaterSceneExtension::FindStageByType_RT(FWaterStageTypeId TypeId) const
{
	check(IsInRenderingThread());
	return RenderStages.Find(TypeId);
}

// Slot layout and packing are documented in Shaders/Shared/WaterViewDataDefinitions.h, shared with the shader side.
namespace WaterSceneUB
{
	constexpr int32 SlotParamsDisplacements = WATER_VIEW_SLOT_PARAMS_DISPLACEMENTS;
	constexpr int32 SlotParamsNormals = WATER_VIEW_SLOT_PARAMS_NORMALS;
	constexpr int32 SlotMisc = WATER_VIEW_SLOT_MISC;
	constexpr int32 SlotFoam = WATER_VIEW_SLOT_FOAM;
	constexpr int32 SlotObserver = WATER_VIEW_SLOT_OBSERVER;
	constexpr int32 SlotShapeGridAnchors = WATER_VIEW_SLOT_SHAPE_GRID_ANCHORS;
	constexpr int32 SlotNormalsGridAnchors = WATER_VIEW_SLOT_NORMALS_GRID_ANCHORS;
	constexpr int32 SlotPrevParamsDisplacements = WATER_VIEW_SLOT_PREV_PARAMS_DISPLACEMENTS;
	constexpr int32 SlotPrevObserver = WATER_VIEW_SLOT_PREV_OBSERVER;
	constexpr int32 SlotPrevShapeGridAnchors = WATER_VIEW_SLOT_PREV_SHAPE_GRID_ANCHORS;
	constexpr int32 SlotStride = WATER_VIEW_SLOT_STRIDE;
}

DECLARE_SCENE_UB_STRUCT(FWaterSceneParameters, Water, )

void FWaterSceneExtension::GetDisabledViewSlots(TArrayView<FVector4f> OutSlots)
{
	check(OutSlots.Num() == WaterSceneUB::SlotStride);
	for (FVector4f& Slot : OutSlots)
	{
		Slot = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
	}

	// An unbound view can share a live atlas. WaterPageKey rejects out-of-range owners even when the mesh supplies a zone.
	const float InvalidOwner = FMath::AsFloat(WATER_PAGE_KEY_MAX_VIEWS);
	OutSlots[WATER_VIEW_SLOT_PAGE_OWNERS] = FVector4f(InvalidOwner, InvalidOwner, 0.0f, 0.0f);

	// Keep page extents and hash table sizes positive for division and modulo.
	OutSlots[WaterSceneUB::SlotParamsDisplacements] = FVector4f(1.0f, 1.0f, 1.0f, 1.0f);
	OutSlots[WaterSceneUB::SlotParamsNormals] = FVector4f(1.0f, 0.0f, 0.0f, 0.0f); // .y == 0 disables the normals path
	OutSlots[WaterSceneUB::SlotMisc] = FVector4f(1.0f, 0.0f, -1.0f, 0.0f); // .z == -1: no default zone
	OutSlots[WaterSceneUB::SlotFoam] = FVector4f(0.0f, 0.0f, 10000.0f, -1.0f); // .w == -1: no simulated zone
	OutSlots[WaterSceneUB::SlotPrevParamsDisplacements] = FVector4f(1.0f, 1.0f, 0.0f, 0.0f); // .w == 0 disables previous-frame sampling
}

static FRDGBufferSRVRef CreateWaterPerViewDataSRV(FRDGBuilder& GraphBuilder, TConstArrayView<FVector4f> InSlots)
{
	const FRDGBufferRef Buffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), InSlots.Num()), TEXT("Water.PerViewData"));
	GraphBuilder.QueueBufferUpload(Buffer, InSlots);
	return GraphBuilder.CreateSRV(Buffer, PF_A32B32G32R32F);
}

/** Immutable fallbacks shared by all scenes without an active water atlas. */
class FWaterSceneFallbackBuffers : public FRenderResource
{
public:
	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
		const FRHIBufferCreateDesc CreateDesc = FRHIBufferCreateDesc::CreateVertex(TEXT("Water.EmptyHashTable"), sizeof(uint32))
			.AddUsage(BUF_Static | BUF_ShaderResource)
			.SetInitialState(ERHIAccess::SRVMask);

		EmptyHashTable = UE::RHIResourceUtils::CreateBufferWithValue(RHICmdList, CreateDesc, uint32(0));
		EmptyHashTableSRV = RHICmdList.CreateShaderResourceView(EmptyHashTable, FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R32_UINT));

		FVector4f Slots[WaterSceneUB::SlotStride];
		FWaterSceneExtension::GetDisabledViewSlots(MakeArrayView(Slots));

		const TCHAR* Name = TEXT("Water.DisabledViewData");
		FRDGBufferDesc Desc = FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), WaterSceneUB::SlotStride);
		Desc.Usage = BUF_Static | BUF_ShaderResource | BUF_VertexBuffer;
		FBufferRHIRef Buffer = UE::RHIResourceUtils::CreateBufferFromArray(RHICmdList, Name, Desc.Usage, ERHIAccess::SRVMask, MakeConstArrayView(Slots));
		DisabledViewData = new FRDGPooledBuffer(RHICmdList, MoveTemp(Buffer), Desc, Desc.NumElements, Name);
	}

	virtual void ReleaseRHI() override
	{
		DisabledViewData.SafeRelease();
		EmptyHashTableSRV.SafeRelease();
		EmptyHashTable.SafeRelease();
	}

	FShaderResourceViewRHIRef EmptyHashTableSRV;
	TRefCountPtr<FRDGPooledBuffer> DisabledViewData;

private:
	FBufferRHIRef EmptyHashTable;
};

static TGlobalResource<FWaterSceneFallbackBuffers> GWaterSceneFallbackBuffers;

static void GetDefaultWaterSceneParameters(FWaterSceneParameters& OutParameters, FRDGBuilder& GraphBuilder)
{
	const FRDGTextureSRVRef BlackAtlas = GraphBuilder.CreateSRV(RegisterExternalTexture(GraphBuilder, GBlackTextureWithSRV->TextureRHI, TEXT("Water.Black")));
	const FRDGBufferSRVRef EmptyTable = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultBuffer<uint32>(GraphBuilder), PF_R32_UINT);
	OutParameters.DisplacementsAtlas = BlackAtlas;
	OutParameters.NormalsAtlas = BlackAtlas;
	OutParameters.DisplacementsHashTable = EmptyTable;
	OutParameters.DisplacementsSlotToAtlasPage = EmptyTable;
	OutParameters.NormalsHashTable = EmptyTable;
	OutParameters.NormalsSlotToAtlasPage = EmptyTable;
	OutParameters.PrevDisplacementsAtlas = GBlackTextureWithSRV->ShaderResourceViewRHI;
	OutParameters.PrevDisplacementsHashTable = GWaterSceneFallbackBuffers.EmptyHashTableSRV;
	OutParameters.PrevDisplacementsSlotToAtlasPage = GWaterSceneFallbackBuffers.EmptyHashTableSRV;
	OutParameters.FoamTextures = RegisterExternalTexture(GraphBuilder, GBlackArrayTexture->TextureRHI, TEXT("Water.BlackArray"));
	OutParameters.DisplacementPageResTotal = 1;

	const FRDGBufferRef DisabledSlots = GraphBuilder.RegisterExternalBuffer(GWaterSceneFallbackBuffers.DisabledViewData, ERDGBufferFlags::SkipTracking);
	OutParameters.PerViewData = GraphBuilder.CreateSRV(DisabledSlots, PF_A32B32G32R32F);
}

IMPLEMENT_SCENE_UB_STRUCT(FWaterSceneParameters, Water, GetDefaultWaterSceneParameters);

FWaterSceneExtension* FWaterSceneExtension::Get(FSceneInterface* SceneInterface)
{
	FScene* RenderScene = SceneInterface ? SceneInterface->GetRenderScene() : nullptr;
	return RenderScene ? RenderScene->GetExtensionPtr<FWaterSceneExtension>() : nullptr;
}

void FWaterSceneExtension::SetWaterInputProxy_RenderThread(uint64 RegistrationId, TUniquePtr<FWaterInputProxy> Proxy)
{
	check(IsInRenderingThread());
	if (!ensureMsgf(WaterInputsProxy->InputConsumptionDepth == 0, TEXT("Cannot update authored water inputs while input lists are in use.")))
	{
		return;
	}

	AuthoredInputHandles.Remove(RegistrationId);
	if (Proxy)
	{
		AuthoredInputHandles.Add(RegistrationId, WaterInputsProxy->RegisterInput(MakeShareable(Proxy.Release()), RegistrationId));
	}
}

void FWaterSceneExtension::SetZoneStaticInfos_RenderThread(const FWaterZoneStaticInfoUpdate& InUpdate)
{
	check(IsInRenderingThread());

	StaticInfo.UpdateZones(InUpdate);
}

void FWaterSceneExtension::ResetAtlas_RenderThread()
{
	check(IsInRenderingThread());
	StaticInfo.Zones.Reset();
	ViewSnapshot = {};
	LastWriterSlots.Reset();
	PrevShapeAnchorsByViewKey.Reset();
}

FWaterViewSnapshot& FWaterSceneExtension::BeginViewFamily_RenderThread(uint64 FrameCounter, float WaterTime)
{
	check(IsInRenderingThread());
	StaticInfo.Global.Time = WaterTime;
	if (ViewSnapshot.FrameCounter != FrameCounter)
	{
		for (auto It = PrevShapeAnchorsByViewKey.CreateIterator(); It; ++It)
		{
			if (GFrameNumberRenderThread - It.Value().FrameNumber > 1)
			{
				It.RemoveCurrent();
			}
		}
	}

	ViewSnapshot.BeginFamily(FrameCounter);
	return ViewSnapshot;
}

ISceneExtensionRenderer* FWaterSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	// Callable from both threads, so gate on the cvar, not the render-thread residence pointers; a mismatch during a toggle costs one frame of the default block.
	// With no renderer, the registered default Scene.Water factory publishes the safe disabled block.
	if (!WaterAtlasLayout::IsAtlasEnabled())
	{
		return nullptr;
	}

	// Hit-proxy renders drive PreRender but must never clear the page tables or generate; they get the disabled block.
	if (EngineShowFlags.As<FEditorShowFlags>().HitProxies)
	{
		return nullptr;
	}

	return new FRenderer(InSceneRenderer, *this);
}

void FWaterSceneExtension::FRenderer::PreInitViews(FRDGBuilder& GraphBuilder)
{
	// No view family on the bare scene-primitive-rendering path.
	if (GetSceneRenderer().GetViewFamily() == nullptr)
	{
		return;
	}

	FSceneRenderer& SceneRenderer = static_cast<FSceneRenderer&>(GetSceneRenderer());
	if (SceneRenderer.Views.IsEmpty())
	{
		return;
	}

	// Families without water views keep the default water info index.
	bHasWaterViews = SceneRenderer.Views[0].WaterInfoTextureViewIndex != INDEX_NONE;
	if (!bHasWaterViews || Extension.ViewSnapshot.FrameCounter != SceneRenderer.ViewFamily.FrameCounter)
	{
		return;
	}

	// A capture may have stopped driving residency while its old observer is still retained for atlas sizing.
	const FWaterReaderZones* Readers = SceneRenderer.ViewFamily.GetExtentionData<FWaterReaderZones>();
	WriterViews.Reset();
	WriterParams.Reset();
	for (FViewInfo& View : SceneRenderer.Views)
	{
		if (Readers && Readers->ZoneByViewIndex.Contains(View.SceneRendererPrimaryViewId))
		{
			continue;
		}

		if (const FWaterAtlasViewParams* Params = Extension.ViewSnapshot.Find(View.GetViewKey()))
		{
			WriterViews.Add(&View);
			WriterParams.Add(*Params);
		}
	}

	// Every view in the renderer gets its own slot block (CRP views included). Block 0 is the reserved disabled
	// block: it is never assigned, so unbound views (INDEX_NONE, clamped to 0 in the shader) read disabled data.
	for (int32 ViewIndex = 0; ViewIndex < SceneRenderer.AllViews.Num(); ++ViewIndex)
	{
		SceneRenderer.AllViews[ViewIndex]->WaterViewDataIndex = ViewIndex + 1;
	}

	// Writer families begin the atlas frame and bind writer slots first, so this family's readers borrow fresh anchors.
	if (!WriterViews.IsEmpty())
	{
		const FSceneView& AnchorView = *WriterViews[0];
		FFTCache = GraphBuilder.AllocObject<FWaterFFTCache>(GraphBuilder, *Extension.FFTSlopeVarianceCache, Extension.TimingCollector);
		FWaterGenerationContext Context(WriterViews, Extension.StaticInfo, WriterParams, Extension.WaterInputsProxy, *FFTCache, Extension, FWaterGenerationContext::EPhase::Prepare);

		for (const FWaterRenderStageRegistry::FStage& Stage : Extension.RenderStages.GetAllRegisteredStages())
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, Extension.TimingCollector, GetStageTimingId(Stage.TypeId));
			Stage.Implementation->Prepare_RenderThread(GraphBuilder, Context);
		}

		for (int32 Index = 0; Index < WriterViews.Num(); ++Index)
		{
			BindView_RT(*WriterViews[Index], WriterParams[Index]);
		}

		Extension.LastWriterSlots = TArray<FVector4f>(MakeArrayView(PerViewSlots).Slice(AnchorView.WaterViewDataIndex * WaterSceneUB::SlotStride, WaterSceneUB::SlotStride));
		Extension.LastWriterPreViewTranslation = AnchorView.ViewMatrices.GetPreViewTranslation();
	}

	for (FViewInfo* View : SceneRenderer.AllViews)
	{
		if (!WriterViews.Contains(View))
		{
			const int32* ZoneIndex = Readers ? Readers->ZoneByViewIndex.Find(View->SceneRendererPrimaryViewId) : nullptr;
			BindBorrowedView_RT(*View, ZoneIndex ? *ZoneIndex : INDEX_NONE);
		}
	}
}

void FWaterSceneExtension::FRenderer::BindBorrowedView_RT(const FSceneView& InView, int32 ZoneIndex)
{
	FVector4f ViewSlots[WaterSceneUB::SlotStride];

	const FWaterStageDisplacement* Stage = Extension.FindStage_RT<FWaterStageDisplacement>();
	const FWaterDataAtlas* Shape = Stage ? Stage->GetDisplacementAtlas() : nullptr;
	if (Shape && Shape->GetAtlasData_RT() && Extension.LastWriterSlots.Num() == WaterSceneUB::SlotStride)
	{
		FMemory::Memcpy(ViewSlots, Extension.LastWriterSlots.GetData(), sizeof(ViewSlots));

		// Hash sizes and page indices are valid only for the allocation the writer populated.
		const FWaterDataAtlas* Normals = Stage->GetNormalsAtlas();
		if (!Normals || !Normals->GetAtlasData_RT())
		{
			ViewSlots[WaterSceneUB::SlotParamsNormals].Y = 0.0f;
		}

		if (!Shape->GetPrevFrameData_RT())
		{
			ViewSlots[WaterSceneUB::SlotPrevParamsDisplacements].W = 0.0f;
		}

		// The block's positional components are in the writer's translated world; shift them into this view's.
		// Anchor .zw components are bit-cast world tile ints and stay as-is.
		const FVector3d DeltaTranslation = InView.ViewMatrices.GetPreViewTranslation() - Extension.LastWriterPreViewTranslation;
		const FVector2f Delta2D((float)DeltaTranslation.X, (float)DeltaTranslation.Y);
		ViewSlots[WaterSceneUB::SlotObserver].X += Delta2D.X;
		ViewSlots[WaterSceneUB::SlotObserver].Y += Delta2D.Y;
		ViewSlots[WaterSceneUB::SlotPrevObserver].X += Delta2D.X;
		ViewSlots[WaterSceneUB::SlotPrevObserver].Y += Delta2D.Y;
		for (int32 AnchorLOD = 0; AnchorLOD < WATER_MAX_ANCHOR_LODS; ++AnchorLOD)
		{
			ViewSlots[WaterSceneUB::SlotShapeGridAnchors + AnchorLOD].X += Delta2D.X;
			ViewSlots[WaterSceneUB::SlotShapeGridAnchors + AnchorLOD].Y += Delta2D.Y;
			ViewSlots[WaterSceneUB::SlotNormalsGridAnchors + AnchorLOD].X += Delta2D.X;
			ViewSlots[WaterSceneUB::SlotNormalsGridAnchors + AnchorLOD].Y += Delta2D.Y;
			ViewSlots[WaterSceneUB::SlotPrevShapeGridAnchors + AnchorLOD].X += Delta2D.X;
			ViewSlots[WaterSceneUB::SlotPrevShapeGridAnchors + AnchorLOD].Y += Delta2D.Y;
		}
	}
	else
	{
		GetDisabledViewSlots(MakeArrayView(ViewSlots, WaterSceneUB::SlotStride));
	}

	if (ViewSlots[WaterSceneUB::SlotMisc].Z >= 0.0f)
	{
		ViewSlots[WaterSceneUB::SlotMisc].Z = static_cast<float>(ZoneIndex);
	}

	BindStageView_RT(InView, MakeArrayView(ViewSlots, WaterSceneUB::SlotStride));

	SetViewSlots(InView.WaterViewDataIndex, MakeArrayView(ViewSlots, WaterSceneUB::SlotStride));
}

void FWaterSceneExtension::FRenderer::BindStageView_RT(const FSceneView& InView, TArrayView<FVector4f> ViewSlots)
{
	const int32 ZoneIndex = static_cast<int32>(ViewSlots[WaterSceneUB::SlotMisc].Z);
	for (const FWaterRenderStageRegistry::FStage& Stage : Extension.RenderStages.GetAllRegisteredStages())
	{
		Stage.Implementation->BindView_RenderThread(InView, ZoneIndex, ViewSlots);
	}
}

void FWaterSceneExtension::FRenderer::BindView_RT(const FSceneView& InView, const FWaterAtlasViewParams& ViewParams)
{
	const double WaterLevelZAtView = ViewParams.WaterLevelZAtView;
	const FWaterStageDisplacement* DisplacementStage = Extension.FindStage_RT<FWaterStageDisplacement>();
	const FWaterDataAtlas* DisplacementAtlas = DisplacementStage ? DisplacementStage->GetDisplacementAtlas() : nullptr;

	using namespace WaterAtlasLayout;

	// Slots must be written even with no atlas (disabled values), so every writer view's block exists in PerViewSlots.
	FVector4f ViewSlots[WaterSceneUB::SlotStride];
	GetDisabledViewSlots(MakeArrayView(ViewSlots, WaterSceneUB::SlotStride));

	const uint32 ViewKey = InView.GetViewKey();
	const FWaterDataAtlasData* ShapeAtlasData = DisplacementAtlas ? DisplacementAtlas->GetViewData_RT(ViewKey) : nullptr;
	if (ShapeAtlasData)
	{
		const double ObserverZ = InView.ViewMatrices.GetViewOrigin().Z;
		const FVector3d& PreViewTranslation = ShapeAtlasData->PreViewTranslation;

		// Default sampling zone for materials that do not specify their own.
		ViewSlots[WaterSceneUB::SlotMisc].Z = static_cast<float>(ViewParams.ZoneIndex);

		// Sample the same grid and page table that this writer used to generate displacement.
		{
			const FWaterDataAtlasStorage& Storage = DisplacementAtlas->GetStorage_RT();
			const uint32 OwnerViewIndex = ShapeAtlasData->GetOwnerViewIndex();
			FMemory::Memcpy(&ViewSlots[WATER_VIEW_SLOT_PAGE_OWNERS].X, &OwnerViewIndex, sizeof(OwnerViewIndex));

			const FLadderConfig& ViewLadder = ShapeAtlasData->Ladder;
			const uint32 HashTableSize = ShapeAtlasData->GetHashTableSize();

#if !NO_LOGGING
			// Each shape re-anchor rekeys and regenerates every shape page. VeryVerbose: the shape anchor moves freely with viewer height, so this fires near-constantly in flight.
			if (ViewLadder.AnchorPageExtent != Extension.LastLoggedShapeAnchor)
			{
				UE_LOGF(LogWater, VeryVerbose, "Water shape anchor %.1f to %.1f cm (frame %u).", Extension.LastLoggedShapeAnchor, ViewLadder.AnchorPageExtent, GFrameNumberRenderThread);
				Extension.LastLoggedShapeAnchor = ViewLadder.AnchorPageExtent;
			}
#endif // !NO_LOGGING

			// .z = static atlas rows (actual texture height, used for UV normalization - must not be dynamic)
			const FWaterDataAtlasStorage::FAllocationParams& AllocParams = Storage.GetAllocationParams_RT();
			ViewSlots[WaterSceneUB::SlotParamsDisplacements] = FVector4f(ViewLadder.AnchorPageExtent, Storage.GetAtlasWidthPages(), Storage.GetAtlasHeightPages(), (float)HashTableSize);
			ViewSlots[WaterSceneUB::SlotMisc].Y = GetShapeHeightLODAlpha(ObserverZ, WaterLevelZAtView, AllocParams.PageResTotal, AllocParams.MinShapeTexelSize, AllocParams.LOD0Distance, AllocParams.GeometryMaxLOD);

			const FWaterLadderGridAnchors& ShapeGridAnchors = ShapeAtlasData->LadderGridAnchors;
			// The writer is at -PreViewTranslation, so its translated XY is already zero.
			ViewSlots[WaterSceneUB::SlotObserver].Z = (float)ShapeGridAnchors.NumLODs;
			for (int32 AnchorLOD = 0; AnchorLOD < WATER_MAX_ANCHOR_LODS; ++AnchorLOD)
			{
				ViewSlots[WaterSceneUB::SlotShapeGridAnchors + AnchorLOD] = ShapeGridAnchors.PerLOD[AnchorLOD];
			}

			// Previous-frame shape block: the anchors this view sampled with last frame, rebased into this
			// frame's translated space. Must be read before the stash below overwrites them.
			const FPrevViewShapeAnchors* PrevAnchors = (ViewKey != 0) ? Extension.PrevShapeAnchorsByViewKey.Find(ViewKey) : nullptr;
			const FWaterDataAtlasPrevFrameData* PrevFrame = DisplacementAtlas->GetPrevFrameData_RT();
			if (PrevFrame && PrevFrame->WriterViewKeys.Contains(ViewKey) && PrevAnchors && PrevAnchors->FrameNumber + 1 == GFrameNumberRenderThread && PrevAnchors->AnchorPageExtent > 0.0f)
			{
				// Extent and hash size come from the stash: with several conducting families per frame the
				// atlas-level snapshot holds the last family's ladder, and the anchors must match their own extent.
				const uint32 PrevOwnerViewIndex = PrevFrame->ViewIndices->Find(ViewKey);
				FMemory::Memcpy(&ViewSlots[WATER_VIEW_SLOT_PAGE_OWNERS].Y, &PrevOwnerViewIndex, sizeof(PrevOwnerViewIndex));
				ViewSlots[WaterSceneUB::SlotPrevParamsDisplacements] = FVector4f(PrevAnchors->AnchorPageExtent, (float)PrevAnchors->HashTableSize, 0.0f, 1.0f);
				ViewSlots[WaterSceneUB::SlotPrevObserver] = FVector4f((float)(PrevAnchors->ObserverWorldXY.X + PreViewTranslation.X), (float)(PrevAnchors->ObserverWorldXY.Y + PreViewTranslation.Y), 0.0f, 0.0f);

				for (int32 AnchorLOD = 0; AnchorLOD < WATER_MAX_ANCHOR_LODS; ++AnchorLOD)
				{
					// .xy rebuilt from the exact double grid centers; .zw are bit-cast absolute tile ints and copy through.
					FVector4f Anchor = PrevAnchors->Anchors.PerLOD[AnchorLOD];
					Anchor.X = (float)(PrevAnchors->Anchors.GridCenterWorld[AnchorLOD].X + PreViewTranslation.X);
					Anchor.Y = (float)(PrevAnchors->Anchors.GridCenterWorld[AnchorLOD].Y + PreViewTranslation.Y);
					ViewSlots[WaterSceneUB::SlotPrevShapeGridAnchors + AnchorLOD] = Anchor;
				}
			}

			// Stash this frame's sampling anchors for next frame's previous-frame block.
			if (ViewKey != 0)
			{
				FPrevViewShapeAnchors& Stash = Extension.PrevShapeAnchorsByViewKey.FindOrAdd(ViewKey);
				Stash.Anchors = ShapeGridAnchors;
				Stash.ObserverWorldXY = FVector2d(ShapeAtlasData->ObserverPositionWorldSpace);
				Stash.AnchorPageExtent = ViewLadder.AnchorPageExtent;
				Stash.HashTableSize = HashTableSize;
				Stash.FrameNumber = GFrameNumberRenderThread;
			}
		}

		const FWaterDataAtlas* NormalsAtlas = DisplacementStage->GetNormalsAtlas();
		if (const FWaterDataAtlasData* NormalsAtlasData = NormalsAtlas ? NormalsAtlas->GetViewData_RT(ViewKey) : nullptr)
		{
			const FWaterDataAtlasStorage& Storage = NormalsAtlas->GetStorage_RT();
			const FLadderConfig& ViewLadder = NormalsAtlasData->Ladder;

			// Normals params for the pixel shader: anchor extent, ring density (0 disables), normals atlas
			// rows (static texture height for UV normalization).
			ViewSlots[WaterSceneUB::SlotParamsNormals] = ViewLadder.IsEnabled()
				? FVector4f(ViewLadder.AnchorPageExtent, (float)ViewLadder.ClipmapRes, (float)Storage.GetAtlasHeightPages(), 0.0f)
				: FVector4f(1.0f, 0.0f, 0.0f, 0.0f);
			ViewSlots[WaterSceneUB::SlotMisc].X = (float)FMath::Max(NormalsAtlasData->GetHashTableSize(), 1u);

			const FWaterLadderGridAnchors& NormalsGridAnchors = NormalsAtlasData->LadderGridAnchors;
			ViewSlots[WaterSceneUB::SlotObserver].W = (float)NormalsGridAnchors.NumLODs;
			for (int32 AnchorLOD = 0; AnchorLOD < WATER_MAX_ANCHOR_LODS; ++AnchorLOD)
			{
				ViewSlots[WaterSceneUB::SlotNormalsGridAnchors + AnchorLOD] = NormalsGridAnchors.PerLOD[AnchorLOD];
			}

#if !NO_LOGGING
			// Log only on change so flying around does not spam, but every re-anchor is visible - each one
			// rekeys all normals pages (full normals regen), so this doubles as the anchor-thrash monitor.
			if (ViewLadder.AnchorPageExtent != Extension.LastLoggedNormalsAnchor)
			{
				const FWaterDataAtlasStorage::FAllocationParams& AllocParams = Storage.GetAllocationParams_RT();
				const uint32 UsableRes = AllocParams.PageResTotal - AllocParams.GutterTexels;
				const float NormalsTexelSize = ViewLadder.IsEnabled() ? ViewLadder.AnchorPageExtent / (float)UsableRes : 0.0f;
				const float PixelsPerTexel = DisplacementStage->GetFrameSettings().NormalsPixelsPerTexel;
				const float TargetTexelSize = GetNormalsTargetTexelSize(ObserverZ, WaterLevelZAtView, ViewParams.ScreenWidth, ViewParams.TanHalfFovH, PixelsPerTexel);

				// Normals texel above target means a clamp is limiting the ladder (allocation ceiling).
				UE_LOGF(LogWater, VeryVerbose, "Water normals anchor %.1f to %.1f cm: height %.1f cm, normals texel %.2f cm vs target %.2f cm%ls (ClipmapRes %u, rings %u).",
					Extension.LastLoggedNormalsAnchor, ViewLadder.AnchorPageExtent,
					FMath::Abs(ObserverZ - WaterLevelZAtView),
					NormalsTexelSize, TargetTexelSize,
					NormalsTexelSize > TargetTexelSize ? TEXT(" (CLAMPED)") : TEXT(""),
					ViewLadder.ClipmapRes, ViewLadder.NumRings);

				Extension.LastLoggedNormalsAnchor = ViewLadder.AnchorPageExtent;
			}
#endif // !NO_LOGGING
		}

		BindStageView_RT(InView, MakeArrayView(ViewSlots, WaterSceneUB::SlotStride));
	}

	SetViewSlots(InView.WaterViewDataIndex, MakeArrayView(ViewSlots, WaterSceneUB::SlotStride));
}

static TArray<FWaterZoneViewVisibility, TInlineAllocator<4>> BuildZoneViewVisibility(TConstArrayView<const FSceneView*> WriterViews, const FWaterStaticInfoData& StaticInfo, const FWaterInputsProxy* Inputs)
{
	TArray<FBox, TInlineAllocator<4>> ZoneBounds;
	for (const FWaterZoneStaticInfo& Zone : StaticInfo.Zones)
	{
		ZoneBounds.Add(Zone.SurfaceBounds);
	}

	// Explicitly assigned inputs can extend beyond their zone's bounds.
	if (Inputs)
	{
		for (const FWaterInputProxy* Input : Inputs->GetAllInputs())
		{
			const int32 ZoneIndex = Input->GetZoneIndex();
			if (ZoneBounds.IsValidIndex(ZoneIndex) && StaticInfo.Zones[ZoneIndex].ZoneObjectKey != FObjectKey())
			{
				ZoneBounds[ZoneIndex] += Input->GetBoundsAABB();
			}
		}
	}

	const double HorizontalDisplacement = WaterDisplacementBounds::GetMaxHorizontalDisplacement();
	const FVector DisplacementMargin(HorizontalDisplacement, HorizontalDisplacement, StaticInfo.Global.MaxWaveHeight);
	TArray<FWaterZoneViewVisibility, TInlineAllocator<4>> ViewVisibility;

	for (const FSceneView* View : WriterViews)
	{
		FWaterZoneViewVisibility& Visibility = ViewVisibility.AddDefaulted_GetRef();
		Visibility.View = View;
		GetViewFrustumBounds(Visibility.Frustum, View->ViewMatrices.GetWorldToClip(), /*bUseNearPlane=*/ true);

		for (int32 ZoneSlot = 0; ZoneSlot < ZoneBounds.Num(); ++ZoneSlot)
		{
			const FBox& Bounds = ZoneBounds[ZoneSlot];
			if (Bounds.IsValid && Visibility.Frustum.IntersectBox(Bounds.GetCenter(), Bounds.GetExtent() + DisplacementMargin))
			{
				Visibility.ZoneIndices.Add(ZoneSlot);
			}
		}
	}

	return ViewVisibility;
}

void FWaterSceneExtension::FRenderer::PreRender(FRDGBuilder& GraphBuilder)
{
	const FWaterStageDisplacement* DisplacementStage = Extension.FindStage_RT<FWaterStageDisplacement>();
	FWaterDataAtlas* DisplacementAtlas = DisplacementStage ? DisplacementStage->GetDisplacementAtlas() : nullptr;

	if (!bHasWaterViews)
	{
		return;
	}

	const bool bGenerate = DisplacementAtlas && !WriterViews.IsEmpty();
	if (bGenerate)
	{
		// Water info is shared with the legacy renderer; keep it readable outside this generation graph.
		TArray<FRHITexture*, TInlineAllocator<4>> WaterInfoTextures;
		WaterInfoTextures.Add(GBlackArrayTexture->TextureRHI.GetReference());
		for (const FWaterZoneStaticInfo& Zone : Extension.StaticInfo.Zones)
		{
			if (Zone.TextureArray)
			{
				WaterInfoTextures.AddUnique(Zone.TextureArray.GetReference());
			}
		}

		for (FRHITexture* WaterInfoTexture : WaterInfoTextures)
		{
			FRDGTextureRef Texture = RegisterExternalTexture(GraphBuilder, WaterInfoTexture, TEXT("Water.Info"));
			GraphBuilder.UseInternalAccessMode(Texture);
			GraphBuilder.UseExternalAccessMode(Texture, ERHIAccess::SRVMask);
		}

		RDG_EVENT_SCOPE(GraphBuilder, "WaterGeneration");

		check(FFTCache);
		FWaterGenerationContext Context(WriterViews, Extension.StaticInfo, WriterParams, Extension.WaterInputsProxy, *FFTCache, Extension, FWaterGenerationContext::EPhase::Generate);
		const TArray<FWaterZoneViewVisibility, TInlineAllocator<4>> ZoneViewVisibility = BuildZoneViewVisibility(WriterViews, Extension.StaticInfo, Extension.WaterInputsProxy.Get());

		// Scope page requests to this graph and its primary writer, including when the atlas is reallocated.
		TOptional<FWaterQueryBatch> Batch;
		if (Extension.QueryProxy && Extension.QueryProxy->HasPending() && DisplacementStage->GetDisplacementData())
		{
			Batch.Emplace(Extension.StaticInfo);
			Extension.QueryProxy->BeginBatch(*Batch);
			DisplacementAtlas->AddPageRequestor_RT(&Batch.GetValue());
		}

		for (const FWaterRenderStageRegistry::FStage& Stage : Extension.RenderStages.GetAllRegisteredStages())
		{
			WATER_GPU_PROFILING_SCOPE(GraphBuilder, Extension.TimingCollector, GetStageTimingId(Stage.TypeId));
			Stage.Implementation->Render_RenderThread(GraphBuilder, Context, ZoneViewVisibility);
		}

		if (Batch)
		{
			DisplacementAtlas->RemovePageRequestor_RT(&Batch.GetValue());

			WATER_GPU_PROFILING_SCOPE(GraphBuilder, Extension.TimingCollector, EWaterProfilingCategory::WaterQueries);
			Extension.QueryProxy->EndBatch(GraphBuilder, *Batch, *DisplacementStage->GetDisplacementData());
		}

		FFTCache = nullptr;
	}
}

void FWaterSceneExtension::FRenderer::SetViewSlots(int32 InViewSlotIndex, TConstArrayView<FVector4f> InSlots)
{
	check(InSlots.Num() == WaterSceneUB::SlotStride);
	// A negative index would Memcpy out of bounds where the TArray range check compiles out.
	check(InViewSlotIndex >= 0);
	const int32 RequiredNum = (InViewSlotIndex + 1) * WaterSceneUB::SlotStride;
	if (PerViewSlots.Num() < RequiredNum)
	{
		// Views can arrive out of order; unfilled blocks must still be safe to read.
		const int32 FirstNewBlock = PerViewSlots.Num() / WaterSceneUB::SlotStride;
		PerViewSlots.SetNum(RequiredNum);
		for (int32 BlockIndex = FirstNewBlock; BlockIndex <= InViewSlotIndex; ++BlockIndex)
		{
			GetDisabledViewSlots(MakeArrayView(PerViewSlots).Slice(BlockIndex * WaterSceneUB::SlotStride, WaterSceneUB::SlotStride));
		}
	}

	FMemory::Memcpy(&PerViewSlots[InViewSlotIndex * WaterSceneUB::SlotStride], InSlots.GetData(), WaterSceneUB::SlotStride * sizeof(FVector4f));
}

void FWaterSceneExtension::FRenderer::UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms)
{
	const FWaterStageDisplacement* DisplacementStage = Extension.FindStage_RT<FWaterStageDisplacement>();
	FWaterDataAtlas* DisplacementAtlas = DisplacementStage ? DisplacementStage->GetDisplacementAtlas() : nullptr;
	FWaterDataAtlas* NormalsAtlas = DisplacementStage ? DisplacementStage->GetNormalsAtlas() : nullptr;

	FWaterSceneParameters Parameters;
	GetDefaultWaterSceneParameters(Parameters, GraphBuilder);

	if (DisplacementAtlas)
	{
		const FWaterDataAtlasRDGSRVs DisplacementsSRVs = DisplacementAtlas->GetRDGSRVs_RT(GraphBuilder);
		if (DisplacementsSRVs.AtlasSRV)
		{
			Parameters.DisplacementsAtlas = DisplacementsSRVs.AtlasSRV;
		}

		if (DisplacementsSRVs.HashTableSRV)
		{
			Parameters.DisplacementsHashTable = DisplacementsSRVs.HashTableSRV;
		}

		if (DisplacementsSRVs.SlotToAtlasPageSRV)
		{
			Parameters.DisplacementsSlotToAtlasPage = DisplacementsSRVs.SlotToAtlasPageSRV;
		}

		const FWaterDataAtlasStorage& DisplacementsStorage = DisplacementAtlas->GetStorage_RT();
		Parameters.DisplacementPageResTotal = DisplacementsStorage.IsAllocated()
			? DisplacementsStorage.GetAllocationParams_RT().PageResTotal
			: WATER_SHAPE_PAGE_GUTTER + 1;

		if (DisplacementAtlas->GetPrevFrameData_RT())
		{
			const FWaterDataAtlasSRVs PrevFrameSRVs = DisplacementAtlas->GetPrevFrameSRVs_RT();
			if (PrevFrameSRVs.AtlasSRV)
			{
				Parameters.PrevDisplacementsAtlas = PrevFrameSRVs.AtlasSRV;
			}

			if (PrevFrameSRVs.HashTableSRV)
			{
				Parameters.PrevDisplacementsHashTable = PrevFrameSRVs.HashTableSRV;
			}

			if (PrevFrameSRVs.SlotToAtlasPageSRV)
			{
				Parameters.PrevDisplacementsSlotToAtlasPage = PrevFrameSRVs.SlotToAtlasPageSRV;
			}
		}
	}

	if (NormalsAtlas)
	{
		const FWaterDataAtlasRDGSRVs NormalsSRVs = NormalsAtlas->GetRDGSRVs_RT(GraphBuilder);
		if (NormalsSRVs.AtlasSRV)
		{
			Parameters.NormalsAtlas = NormalsSRVs.AtlasSRV;
		}

		if (NormalsSRVs.HashTableSRV)
		{
			Parameters.NormalsHashTable = NormalsSRVs.HashTableSRV;
		}

		if (NormalsSRVs.SlotToAtlasPageSRV)
		{
			Parameters.NormalsSlotToAtlasPage = NormalsSRVs.SlotToAtlasPageSRV;
		}
	}

	for (const FWaterRenderStageRegistry::FStage& Stage : Extension.RenderStages.GetAllRegisteredStages())
	{
		Stage.Implementation->BindScene_RenderThread(GraphBuilder, Parameters);
	}

	if (!PerViewSlots.IsEmpty())
	{
		Parameters.PerViewData = CreateWaterPerViewDataSRV(GraphBuilder, PerViewSlots);
	}

	SceneUniforms.Set(SceneUB::Water, Parameters);
}
