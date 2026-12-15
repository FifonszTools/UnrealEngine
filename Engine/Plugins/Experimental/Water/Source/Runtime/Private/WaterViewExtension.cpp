// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterViewExtension.h"
#include "EngineUtils.h"
#include "SceneView.h"
#include "WaterMeshComponent.h"
#include "GerstnerWaterWaveSubsystem.h"
#include "WaterSubsystem.h"
#include "RHIResourceUtils.h"
#include "WaterMeshSceneProxy.h"
#include "WaterModule.h"
#include "WaterZoneActor.h"

static TAutoConsoleVariable<bool> CVarLocalTessellationFreeze(
	TEXT("r.Water.WaterMesh.LocalTessellation.Freeze"),
	false,
	TEXT("Pauses the local tessellation updates to allow the view to move forward without moving the sliding window.\n")
	TEXT("Can be used to view things outside the sliding window more closely."),
	ECVF_Default);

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
		FWaterViewDataManager::FGPUUploadData UploadData = ViewData.BuildGPUUploadData(GetWorld());

		ENQUEUE_RENDER_COMMAND(AllocateWaterInstanceDataBuffer)
		(
			[WaterGPUData=WaterGPUData, UploadData=MoveTemp(UploadData)](FRHICommandListImmediate& RHICmdList) mutable
			{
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

	UpdateGPUBuffers();

	ViewData.UpdateQuadtrees();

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
							const FVector2D ViewPosition2D = FVector2D(View->ViewLocation);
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
