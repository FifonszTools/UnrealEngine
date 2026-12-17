// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterViewExtension.h"
#include "EngineUtils.h"
#include "SceneView.h"
#include "WaterBodyManager.h"
#include "WaterInputsSubsystem.h"
#include "WaterMeshComponent.h"
#include "GerstnerWaterWaveSubsystem.h"
#include "WaterSubsystem.h"
#include "RHIResourceUtils.h"
#include "WaterMeshSceneProxy.h"
#include "WaterModule.h"
#include "WaterSceneExtension.h"
#include "WaterZoneActor.h"
#include "DynamicData/WaterRenderData.h"
#include "Engine/Engine.h"
#include "Engine/TextureRenderTarget2DArray.h"
#include "ShowFlags/EditorShowFlags.h"

static TAutoConsoleVariable<bool> CVarLocalTessellationFreeze(
	TEXT("r.Water.WaterMesh.LocalTessellation.Freeze"),
	false,
	TEXT("Pauses the local tessellation updates to allow the view to move forward without moving the sliding window.\n")
	TEXT("Can be used to view things outside the sliding window more closely."),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarWaterAtlasCapturesDriveResidency(
	TEXT("r.Water.Atlas.CapturesDriveResidency"),
	true,
	TEXT("Scene captures with a persistent view state (bCaptureEveryFrame or bAlwaysPersistRenderingState) drive water atlas residency like player views.\n")
	TEXT("Off: captures only sample whatever the persistent views keep resident. Reflections and stateless captures never drive."),
	ECVF_Default);

// Persistent observers drive atlas residency; every other view reads resident data. Reflections mirror a driving
// view, ortho projections have no meaningful height-driven ladder, and hit-proxy passes render no water data.
static bool IsWaterResidencyDriver(const FSceneView& InView)
{
	if (InView.GetViewKey() == 0 || !InView.IsPerspectiveProjection())
	{
		return false;
	}

	if (InView.bIsReflectionCapture || InView.bIsPlanarReflection || InView.bIsVirtualTexture)
	{
		return false;
	}

	if ((InView.bIsSceneCapture || InView.bIsSceneCaptureCube) && !CVarWaterAtlasCapturesDriveResidency.GetValueOnGameThread())
	{
		return false;
	}

	if (InView.Family && InView.Family->EngineShowFlags.As<FEditorShowFlags>().HitProxies)
	{
		return false;
	}

	return true;
}

// ----------------------------------------------------------------------------------

FWaterMeshGPUWork GWaterMeshGPUWork;

FWaterViewExtension::FWaterViewExtension(const FAutoRegister& AutoReg, UWorld* InWorld)
	: FWorldSceneViewExtension(AutoReg, InWorld)
	, WaterGPUData(MakeShared<FWaterGPUResources, ESPMode::ThreadSafe>())
{
}

FWaterViewExtension::~FWaterViewExtension()
{
}

// this delegates helps the editor view's WaterViewExtension detect scenarios when PIE ends, to make sure we schedule a forced bounds update
void FWaterViewExtension::OnWorldDestroyed(UWorld* InWorld)
{
	// this is needed because when switching back from PIE to Editor, there isn't a proper initialization of
	// the editor WaterViewExtension, since during PIE it is kept alive and not updated. Because of that when
	// PIE ends and we start updating the editor view extension, it can contain out of date values which can cause
	// water rendering artifacts until stepping out of bounds forces the first update.
	if (InWorld->IsPlayInEditor())
	{
		bRequestForcedBoundsUpdate = true;
	}
}

void FWaterViewExtension::Initialize()
{
	// Register the view extension to the Gerstner Wave subsystem so we can rebuild the water gpu data when waves change.
	if (UGerstnerWaterWaveSubsystem* GerstnerWaterWaveSubsystem = GEngine ? GEngine->GetEngineSubsystem<UGerstnerWaterWaveSubsystem>() : nullptr)
	{
		GerstnerWaterWaveSubsystem->Register(this);
	}

	ViewData.ResetLayout();

    FWorldDelegates::OnPreWorldFinishDestroy.AddRaw(this, &FWaterViewExtension::OnWorldDestroyed);

	QuadTreeKeyLocationMap.Empty();
}

void FWaterViewExtension::Deinitialize()
{
	ENQUEUE_RENDER_COMMAND(DeallocateWaterInstanceDataBuffer)
	(
		// Copy the shared ptr into a local copy for this lambda, this will increase the ref count and keep it alive on the renderthread until this lambda is executed
		[WaterGPUData=WaterGPUData](FRHICommandListImmediate& RHICmdList){}
	);

	if (UGerstnerWaterWaveSubsystem* GerstnerWaterWaveSubsystem = GEngine ? GEngine->GetEngineSubsystem<UGerstnerWaterWaveSubsystem>() : nullptr)
	{
		GerstnerWaterWaveSubsystem->Unregister(this);
	}

	ViewData.ResetLayout();

    FWorldDelegates::OnPreWorldFinishDestroy.RemoveAll(this);

	QuadTreeKeyLocationMap.Empty();
}

void FWaterViewExtension::UpdateGPUBuffers()
{
	if (ViewData.IsGPUDataDirty())
	{
		FWaterZoneStaticInfoUpdate Zones;
		FWaterViewDataManager::FGPUUploadData UploadData = ViewData.BuildGPUUploadData(GetWorld(), bAtlasEnabled ? &Zones : nullptr);
		FSceneInterface* Scene = bAtlasEnabled ? GetWorld()->Scene : nullptr;

		ENQUEUE_RENDER_COMMAND(AllocateWaterInstanceDataBuffer)
		(
			[WaterGPUData = WaterGPUData, UploadData = MoveTemp(UploadData), Scene, Zones = MoveTemp(Zones)](FRHICommandListImmediate& RHICmdList) mutable
			{
				if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
				{
					Extension->SetZoneStaticInfos_RenderThread(Zones);
				}

				WaterGPUData->ViewLayout = MoveTemp(UploadData.ViewLayout);

				WaterGPUData->AuxDataBuffer = UE::RHIResourceUtils::CreateBufferFromArray(
					RHICmdList,
					TEXT("WaterAuxDataBuffer"),
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::Static,
					ERHIAccess::SRVMask,
					MakeConstArrayView(UploadData.WaterAuxDataBuffer)
				);
				WaterGPUData->AuxDataSRV = RHICmdList.CreateShaderResourceView(
					WaterGPUData->AuxDataBuffer, 
					FRHIViewDesc::CreateBufferSRV()
						.SetType(FRHIViewDesc::EBufferType::Typed)
						.SetFormat(PF_A32B32G32R32F));
				
				WaterGPUData->WaterBodyDataBuffer = UE::RHIResourceUtils::CreateBufferFromArray(
					RHICmdList,
					TEXT("WaterBodyDataBuffer"),
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::Static,
					ERHIAccess::SRVMask,
					MakeConstArrayView(UploadData.WaterBodyDataBuffer)
				);
				WaterGPUData->WaterBodyDataSRV = RHICmdList.CreateShaderResourceView(
					WaterGPUData->WaterBodyDataBuffer, 
					FRHIViewDesc::CreateBufferSRV()
						.SetType(FRHIViewDesc::EBufferType::Typed)
						.SetFormat(PF_A32B32G32R32F));
			}
		);

		ViewData.ClearGPUDataDirty();
	}
}

void FWaterViewExtension::SetupViewFamily(FSceneViewFamily& InViewFamily)
{

}

void FWaterViewExtension::BeginRenderViewFamily(FSceneViewFamily& InViewFamily)
{
	const TWeakObjectPtr<UWorld> WorldPtr = GetWorld();

	if (!ensureMsgf(WorldPtr.IsValid(), TEXT("FWaterViewExtension::BeginRenderViewFamily was called while it's owning world is not valid! Lifetime of the WaterViewExtension is tied to the world, this should be impossible!")))
	{
		return;
	}

	TWeakPtr<FWaterViewExtension, ESPMode::ThreadSafe> WaterViewExtension = UWaterSubsystem::GetWaterViewExtensionWeakPtr(WorldPtr.Get());

	if (bUpdatingWaterInfo)
	{
		return;
	}

	TGuardValue<bool> UpdatingWaterInfoGuard(bUpdatingWaterInfo, true);
	const bool bFreezeUpdates = CVarLocalTessellationFreeze.GetValueOnGameThread();

	if (!bFreezeUpdates)
	{
		if (ViewData.UpdateViewLayout(WorldPtr.Get(), InViewFamily))
		{
			ENQUEUE_RENDER_COMMAND(WaterViewLayoutChanged)([WaterViewExtension](FRHICommandList& RHICmdList)
			{
				if (TSharedPtr<FWaterViewExtension, ESPMode::ThreadSafe> Pinned = WaterViewExtension.Pin())
				{
					Pinned->NonDataViewsQuadtreeKeys.Empty();
				}
			});
		}
	}

	ViewData.PrepareWaterZones(WorldPtr.Get());

	if (!bFreezeUpdates)
	{
		ViewData.PrepareViews(WorldPtr.Get(), InViewFamily, bRequestForcedBoundsUpdate);
	}

	const bool bWasAtlasEnabled = bAtlasEnabled;
	bAtlasEnabled = WaterAtlasLayout::IsAtlasEnabled();
	if (bWasAtlasEnabled != bAtlasEnabled)
	{
		// Rebuild the wave counts on a toggle so materials skip Gerstner displacement while the atlas supplies it.
		ViewData.MarkGPUDataDirty();
	}

	UpdateGPUBuffers();
	ViewData.UpdateQuadtrees();

	// On disable, remove input proxies and release the previous family's atlas and simulations once.
	if (bAtlasEnabled || bWasAtlasEnabled)
	{
		if (UWaterInputsSubsystem* Inputs = WorldPtr->GetSubsystem<UWaterInputsSubsystem>())
		{
			Inputs->UpdateRenderState(bAtlasEnabled);
		}

		const bool bHasWriters = UpdateViewObservers(InViewFamily);
		FSceneInterface* Scene = WorldPtr->Scene;
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			const FWaterStageUpdateContext Context{ WorldPtr.Get(), Scene, InViewFamily, bHasWriters };
			Extension->UpdateStages_GameThread(Context);
		}
	}

	bool bHadWaterZoneViewData = false;

	for (const FSceneView* View : InViewFamily.Views)
	{
		// Warning: Do not capture View in ENQUEUE_RENDER_COMMAND lambdas, since the RT's view hasn't been created yet,
		// so we would pass the GT view, which then would end up being a dangling pointer when accessed by the RT.

		if (FWaterViewDataManager::ShouldHaveWaterZoneViewData(*View))
		{
			bHadWaterZoneViewData = true;
		}
		else
		{
			// if !bShouldHaveWaterZoneViewData, we want to store the closest quadtree ID for this view (since it is not
			// going to have its own quadtree associated with it), so we can assign the WaterInfoTexture index of the view assigned to that quadtree
			for (AWaterZone* WaterZone : TActorRange<AWaterZone>(WorldPtr.Get()))
			{
				if (WaterZone->WaterInfoTextureArray.Get() == nullptr)
				{
					continue;
				}

				if (WaterZone->HasActorRegisteredAllComponents())
				{
					if (WaterZone->IsLocalOnlyTessellationEnabled())
					{
						UWaterMeshComponent* WaterMeshComponent = WaterZone->GetWaterMeshComponent();
						check(WaterMeshComponent != nullptr);

						FWaterMeshSceneProxy* SceneProxy = static_cast<FWaterMeshSceneProxy*>(WaterMeshComponent->GetSceneProxy());
						if (SceneProxy != nullptr)
						{
							const FVector2D ViewPosition2D(View->ViewMatrices.GetViewOrigin());
							FSceneViewStateInterface* ViewState = View->State;

							ENQUEUE_RENDER_COMMAND(WaterViewExtensionNonDataViewsQuadtreeKeysUpdate)(
								[WaterViewExtension, SceneProxy, ViewPosition2D, ViewState](FRHICommandList& THICmdList)
								{
									if (TSharedPtr<FWaterViewExtension, ESPMode::ThreadSafe> WaterViewExtensionPtr = WaterViewExtension.Pin(); WaterViewExtensionPtr.IsValid())
									{
										WaterViewExtensionPtr->NonDataViewsQuadtreeKeys.Add(ViewState, SceneProxy->FindBestQuadTreeForViewLocation(ViewPosition2D));
									}
								});

							UE_LOGF(LogWater, Verbose, "Water Zone (%ls) queued a search for the closest quadtree for a View (0x%p) which has no WaterInfo.", *GetNameSafe(WaterZone), View);
						}
					}
				}
			}
		}

	}

	// Only reset the flag if this view family contained views that could consume it.
	// Otherwise, a scene capture's view family (which has no water zone view data) would
	// clear the flag before the main camera's view family gets a chance to process it.
	if (bHadWaterZoneViewData && !bFreezeUpdates)
	{
		bRequestForcedBoundsUpdate = false;
	}
}

/** The view uses one zone for mesh LOD height, simulations and material samples without a water body.
 *  A camera outside all zones can still see water, so fall back to the nearest zone by XY bounds. */
static const AWaterZone* FindWaterZoneForView(const UWorld* World, const FVector2D& Position)
{
	const AWaterZone* BestZone = nullptr;
	double BestDistanceSquared = DBL_MAX;
	FWaterBodyManager::ForEachWaterZone(World, [&Position, &BestZone, &BestDistanceSquared](AWaterZone* Zone)
	{
		const FBox2D Bounds = Zone->GetZoneBounds2D();
		if (!Bounds.bIsValid || !WaterAtlasLayout::IsAtlasZoneIndex(Zone->GetWaterZoneIndex()))
		{
			return true;
		}

		// Containing zones all have distance zero. The manager visits equal-priority zones in index order.
		const double DistanceSquared = Bounds.ComputeSquaredDistanceToPoint(Position);
		if (!BestZone || DistanceSquared < BestDistanceSquared || (DistanceSquared == BestDistanceSquared && Zone->GetOverlapPriority() > BestZone->GetOverlapPriority()))
		{
			BestZone = Zone;
			BestDistanceSquared = DistanceSquared;
		}

		return true;
	});

	return BestZone;
}

bool FWaterViewExtension::UpdateViewObservers(const FSceneViewFamily& InViewFamily)
{
	check(IsInGameThread());
	FSceneInterface* Scene = GetWorld()->Scene;

	// A camera alone must not keep the atlases resident after the last zone streams out.
	if (!bAtlasEnabled || ViewData.GetZoneInfos().IsEmpty())
	{
		ENQUEUE_RENDER_COMMAND(ResetWaterAtlas)([Scene](FRHICommandListImmediate&)
		{
			if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
			{
				Extension->ResetAtlas_RenderThread();
			}
		});
		return false;
	}

	// Mesh proxies are borrowed by this command only. Other families keep their last resolved height.
	struct FObserverUpdate
	{
		uint32 Key;
		int32 PlayerIndex;
		FVector2D Position;
		const FWaterMeshSceneProxy* Mesh;
		FWaterAtlasViewParams Params;
	};

	TArray<FObserverUpdate, TInlineAllocator<4>> Updates;
	for (const FSceneView* View : InViewFamily.Views)
	{
		if (!IsWaterResidencyDriver(*View))
		{
			continue;
		}

		const FVector Origin = View->ViewMatrices.GetViewOrigin();
		const AWaterZone* Zone = FindWaterZoneForView(GetWorld(), FVector2D(Origin));
		const UWaterMeshComponent* Mesh = Zone ? Zone->GetWaterMeshComponent() : nullptr;

		FObserverUpdate& Update = Updates.AddDefaulted_GetRef();
		Update.Key = View->GetViewKey();
		Update.PlayerIndex = View->PlayerIndex;
		Update.Position = FVector2D(Origin);
		Update.Mesh = Mesh ? static_cast<const FWaterMeshSceneProxy*>(Mesh->GetSceneProxy()) : nullptr;
		Update.Params.ZoneIndex = Zone ? Zone->GetWaterZoneIndex() : INDEX_NONE;
		Update.Params.ObserverZ = Origin.Z;
		Update.Params.ScreenWidth = (float)View->UnscaledViewRect.Size().X;
		const float ViewFovM00 = View->ViewMatrices.GetViewToClip().M[0][0];
		Update.Params.TanHalfFovH = (ViewFovM00 > 0.0f) ? (1.0f / ViewFovM00) : 1.0f;
	}

	const bool bHasWriters = !Updates.IsEmpty();
	const UWaterSubsystem* Subsystem = UWaterSubsystem::GetWaterSubsystem(GetWorld());
	const float WaterTime = Subsystem ? Subsystem->GetWaterTimeSeconds() : 0.0f;

	ENQUEUE_RENDER_COMMAND(WaterViewSnapshot)([Scene, FrameCounter = InViewFamily.FrameCounter, WaterTime, Updates = MoveTemp(Updates)](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(Scene))
		{
			FWaterViewSnapshot& Snapshot = Extension->BeginViewFamily_RenderThread(FrameCounter, WaterTime);

			for (const FObserverUpdate& Update : Updates)
			{
				FWaterAtlasViewParams& Params = Snapshot.FindOrAdd(Update.Key);
				Params = Update.Params;

				if (Update.Mesh)
				{
					Params.WaterLevelZAtView = Update.Mesh->GetWaterHeightForLOD(Update.PlayerIndex, Update.Position);
				}
			}
		}
	});

	return bHasWriters;
}

void FWaterViewExtension::PostCaptureViewFamily(FSceneViewFamily& InViewFamily)
{
	if (!WaterAtlasLayout::IsAtlasEnabled())
	{
		return;
	}

	// Stateless captures share view key zero. AllViews gives each one its own index in this renderer.
	for (int32 ViewIndex = 0; ViewIndex < InViewFamily.AllViews.Num(); ++ViewIndex)
	{
		const FSceneView& View = *InViewFamily.AllViews[ViewIndex];
		if (View.CustomRenderPass || !IsWaterResidencyDriver(View))
		{
			const AWaterZone* Zone = FindWaterZoneForView(GetWorld(), FVector2D(View.ViewMatrices.GetViewOrigin()));
			FWaterReaderZones* Readers = InViewFamily.GetOrCreateExtentionData<FWaterReaderZones>();
			Readers->ZoneByViewIndex.Add(ViewIndex, Zone ? Zone->GetWaterZoneIndex() : INDEX_NONE);
		}
	}
}

void FWaterViewExtension::PreRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& InViewFamily)
{
	
}

void FWaterViewExtension::PreRenderView_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& InView)
{
	if (WaterGPUData->WaterBodyDataSRV && WaterGPUData->AuxDataSRV)
	{
		// TODO: Rename members on FSceneView in a separate CL. This will invalidate almost all shaders.
		InView.WaterDataBuffer = WaterGPUData->AuxDataSRV;
		InView.WaterIndirectionBuffer = WaterGPUData->WaterBodyDataSRV;
	}

	{
		const int32 PlayerIndex = (InView.PlayerIndex != INDEX_NONE) ? InView.PlayerIndex : 0;
		int32 WaterInfoTextureIndex = WaterGPUData->ViewLayout.PlayerIndices.Find(PlayerIndex);

		// check if this view is one of the queues without its own WaterZoneViewData, if it is assign the 
		// WaterInfoTextureIndex corresponding to the closest quadtree index we stored in NonDataViewsQuadtreeKeys
		const int32* QuadtreeKey = NonDataViewsQuadtreeKeys.Find(InView.State);
		if (QuadtreeKey != nullptr)
		{
			// swap the index with the one corresponding to the closest quadtree
			WaterInfoTextureIndex = WaterGPUData->ViewLayout.PlayerIndices.Find(*QuadtreeKey);
		}

		WaterInfoTextureIndex = (WaterInfoTextureIndex != INDEX_NONE) ? WaterInfoTextureIndex : 0;

		InView.WaterInfoTextureViewIndex = WaterInfoTextureIndex;
	}
}

void FWaterViewExtension::PreRenderBasePass_RenderThread(FRDGBuilder& GraphBuilder, bool bDepthBufferIsPopulated)
{
	for (FWaterMeshGPUWork::FCallback& Callback : GWaterMeshGPUWork.Callbacks)
	{
		Callback.Function(GraphBuilder, bDepthBufferIsPopulated);
	}
}

void FWaterViewExtension::MarkGPUDataDirty()
{
	ViewData.MarkGPUDataDirty();
}

void FWaterViewExtension::CreateSceneProxyQuadtrees(FWaterMeshSceneProxy* SceneProxy)
{
	for (auto& Pair : QuadTreeKeyLocationMap)
	{
		SceneProxy->CreateViewWaterQuadTree(Pair.Key, Pair.Value);
	}
}

void FWaterViewExtension::MarkWaterInfoTextureForRebuild(const UE::WaterInfo::FRenderingContext& RenderContext)
{
	ViewData.MarkWaterInfoTextureForRebuild(RenderContext);
}

void FWaterViewExtension::AddWaterZone(AWaterZone* InWaterZone)
{
	ViewData.AddWaterZone(InWaterZone);
}

void FWaterViewExtension::RemoveWaterZone(AWaterZone* InWaterZone)
{
	ViewData.RemoveWaterZone(InWaterZone);
}

bool FWaterViewExtension::GetZoneLocation(const AWaterZone* InWaterZone, int32 PlayerIndex, FVector& OutLocation) const
{
	return ViewData.GetZoneLocation(InWaterZone, PlayerIndex, OutLocation);
}
