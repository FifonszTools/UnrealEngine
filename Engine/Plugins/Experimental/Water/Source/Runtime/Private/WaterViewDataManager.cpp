// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterViewDataManager.h"
#include "CoreGlobals.h"
#include "GerstnerWaterWaves.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "WaterBodyComponent.h"
#include "WaterBodyManager.h"
#include "WaterInfoRendering.h"
#include "WaterMeshComponent.h"
#include "WaterMeshSceneProxy.h"
#include "WaterModule.h"
#include "WaterSubsystem.h"
#include "WaterZoneActor.h"
#include "DynamicData/WaterRenderData.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Engine/TextureRenderTarget2DArray.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"
#include "Math/Float16.h"
#include "ShowFlags/EditorShowFlags.h"

static TAutoConsoleVariable<float> CVarLocalTessellationUpdateMargin(
	TEXT("r.Water.WaterMesh.LocalTessellation.UpdateMargin"),
	15000.,
	TEXT("Controls the minimum distance between the view and the edge of the dynamic water mesh when local tessellation is enabled.\n")
	TEXT("If the view is less than UpdateMargin units away from the edge, it moves the sliding window forward."),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarAllowSceneCaptureWaterInfoUpdates(
	TEXT("r.Water.WaterInfo.AllowSceneCaptureUpdates"),
	false,
	TEXT("When enabled, 2D scene capture views are allowed to update the water info texture and water quadtree, the same way commandlets already do.\n")
	TEXT("Intended for editor tools that render exclusively through scene captures (e.g. automated minimap captures), where no regular view may render the water info beforehand."),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarDrawPerViewDebugInfo(
	TEXT("r.Water.WaterInfo.DrawPerViewDebugInfo"),
	false,
	TEXT("Enable this to draw WaterZoneInfo debug information per view."),
	ECVF_Default);

bool FWaterViewDataManager::UpdateLayout(TConstArrayView<int32> ObservedPlayerIndices, TConstArrayView<FLocalPlayerInfo> LocalPlayers)
{
	// Captures consume the last prepared layout without creating new player slots.
	if (ObservedPlayerIndices.IsEmpty())
	{
		return false;
	}

	FWaterViewLayout NewLayout;
	NewLayout.PlayerIndices.Empty();

	for (int32 PlayerIndex : ObservedPlayerIndices)
	{
		NewLayout.PlayerIndices.AddUnique(PlayerIndex != INDEX_NONE ? PlayerIndex : 0);
	}

	// Players can render in separate families. Retain previously observed players until their viewport or identity goes away.
	for (const FLocalPlayerInfo& Player : LocalPlayers)
	{
		const int32 PlayerIndex = Player.PlayerIndex != INDEX_NONE ? Player.PlayerIndex : 0;

		if (ViewLayout.LocalPlayers.Contains(Player.Player) && ViewLayout.PlayerIndices.Contains(PlayerIndex) && Player.bCanRender)
		{
			NewLayout.PlayerIndices.AddUnique(PlayerIndex);
		}

		if (NewLayout.PlayerIndices.Contains(PlayerIndex))
		{
			NewLayout.LocalPlayers.Add(Player.Player);
		}
	}

	NewLayout.PlayerIndices.Sort();

	if (NewLayout.PlayerIndices == ViewLayout.PlayerIndices && NewLayout.LocalPlayers == ViewLayout.LocalPlayers)
	{
		return false;
	}

	NewLayout.Revision = ViewLayout.Revision + 1;

	// Every registered zone uses the same GPU stride, including zones currently excluded from iteration.
	for (auto& Pair : WaterZoneInfos)
	{
		FWaterZoneInfo& ZoneInfo = Pair.Value;
		check(ZoneInfo.ViewInfos.Num() == ViewLayout.PlayerIndices.Num());

		TArray<FWaterZoneInfo::FWaterZoneViewInfo, TInlineAllocator<4>> NewViewInfos;

		// Slot numbers can change when players leave; keep each player's coordinates attached to its ID.
		for (int32 PlayerIndex : NewLayout.PlayerIndices)
		{
			const int32 OldViewIndex = ViewLayout.PlayerIndices.Find(PlayerIndex);
			FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo = NewViewInfos.AddDefaulted_GetRef();

			if (OldViewIndex != INDEX_NONE)
			{
				ViewInfo = ZoneInfo.ViewInfos[OldViewIndex];
			}
			else
			{
				// Use an existing center until this player's first water-info update supplies its own.
				ViewInfo.Center = ZoneInfo.ViewInfos[0].Center;
			}

			ViewInfo.bIsDirty = true;
		}

		ZoneInfo.ViewInfos = MoveTemp(NewViewInfos);
	}

	ViewLayout = MoveTemp(NewLayout);

	MarkGPUDataDirty();

	return true;
}

void FWaterViewDataManager::AddZone(AWaterZone* Zone, const FVector& Center)
{
	check(Zone != nullptr && !WaterZoneInfos.Contains(Zone));

	FWaterZoneInfo& ZoneInfo = WaterZoneInfos.Emplace(Zone);

	// Registration can precede the first regular view or texture update, so all published slots need initial coordinates.
	ZoneInfo.ViewInfos.AddDefaulted(ViewLayout.PlayerIndices.Num());

	for (FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo : ZoneInfo.ViewInfos)
	{
		ViewInfo.Center = Center;
	}

	MarkGPUDataDirty();
}

void FWaterViewDataManager::RemoveZone(AWaterZone* Zone)
{
	WaterZoneInfos.FindAndRemoveChecked(Zone);
	MarkGPUDataDirty();
}

bool FWaterViewDataManager::UpdateZone(FWaterZoneInfo& ZoneInfo, bool bActive, bool bLocalOnlyTessellation, const FVector& Center)
{
	const bool bBecameActive = bActive && !ZoneInfo.bActive;

	if (ZoneInfo.bActive != bActive)
	{
		ZoneInfo.bActive = bActive;
		MarkGPUDataDirty();
	}

	if (!bActive)
	{
		return false;
	}

	// Empty zones do not supply a render context to refresh their coordinates.
	if (!bLocalOnlyTessellation && ZoneInfo.TextureSlices.IsEmpty())
	{
		for (FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo : ZoneInfo.ViewInfos)
		{
			if (ViewInfo.Center != Center)
			{
				ViewInfo.Center = Center;
				MarkGPUDataDirty();
			}
		}
	}

	if (!bBecameActive && ZoneInfo.LayoutRevision == ViewLayout.Revision && ZoneInfo.bLocalOnlyTessellation == bLocalOnlyTessellation)
	{
		return false;
	}

	ZoneInfo.LayoutRevision = ViewLayout.Revision;
	ZoneInfo.bLocalOnlyTessellation = bLocalOnlyTessellation;

	for (FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo : ZoneInfo.ViewInfos)
	{
		ViewInfo.bIsDirty = true;

		if (!bLocalOnlyTessellation)
		{
			ViewInfo.Center = Center;
		}
	}

	// Only texture scheduling waits for the new context. Existing coordinates remain available for GPU publication.
	ZoneInfo.bTextureRebuildPending = true;
	ZoneInfo.RenderContext = {};

	MarkGPUDataDirty();

	return true;
}

void FWaterViewDataManager::SetRenderContext(FWaterZoneInfo& ZoneInfo, const UE::WaterInfo::FRenderingContext& Context, int32 NumTextureSlices)
{
	if (ZoneInfo.Texture != Context.TextureRenderTarget || ZoneInfo.TextureSlices.Num() != NumTextureSlices)
	{
		ZoneInfo.Texture = Context.TextureRenderTarget;
		ZoneInfo.TextureSlices.Reset();
		ZoneInfo.TextureSlices.AddDefaulted(FMath::Max(NumTextureSlices, 0));
	}

	ZoneInfo.RenderContext = Context;

	// A local zone needs one slice per player; a nonlocal zone shares one slice between all players.
	const int32 RequiredSlices = ZoneInfo.bLocalOnlyTessellation ? ZoneInfo.ViewInfos.Num() : 1;
	ZoneInfo.bTextureRebuildPending = NumTextureSlices <= 0 || NumTextureSlices != RequiredSlices;

	for (FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo : ZoneInfo.ViewInfos)
	{
		ViewInfo.bIsDirty = true;
	}

	MarkGPUDataDirty();
}

void FWaterViewDataManager::MarkAllViewsDirty()
{
	// Views in later families must retain the request after the first family consumes it.
	for (auto& Pair : WaterZoneInfos)
	{
		for (FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo : Pair.Value.ViewInfos)
		{
			ViewInfo.bIsDirty = true;
		}
	}
}

bool FWaterViewDataManager::NeedsViewUpdate(const FWaterZoneInfo& ZoneInfo, int32 ViewIndex, const FVector2D& ViewLocation) const
{
	const FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo = ZoneInfo.ViewInfos[ViewIndex];
	const bool bBoundsChanged = ZoneInfo.bLocalOnlyTessellation && (!ViewInfo.UpdateBounds.IsSet() || !ViewInfo.UpdateBounds->IsInside(ViewLocation));
	return bBoundsChanged || ViewInfo.bIsDirty;
}

int32 FWaterViewDataManager::FWaterZoneInfo::FindSliceForUpdate(TConstArrayView<int32> PlayerIndices, int32 ViewIndex) const
{
	if (!bLocalOnlyTessellation)
	{
		return 0;
	}

	// View slots can move while another view family still needs its previous texture contents.
	const int32 PlayerIndex = PlayerIndices[ViewIndex];
	const int32 ExistingSlice = TextureSlices.IndexOfByPredicate([PlayerIndex](const FTextureSlice& Slice)
	{
		return Slice.PlayerIndex == PlayerIndex;
	});

	if (ExistingSlice != INDEX_NONE)
	{
		return ExistingSlice;
	}

	// On a new texture, keep the normal slice order even if the second view renders first.
	const auto CanReuse = [PlayerIndices](const FTextureSlice& Slice)
	{
		return !PlayerIndices.Contains(Slice.PlayerIndex);
	};

	if (TextureSlices.IsValidIndex(ViewIndex) && CanReuse(TextureSlices[ViewIndex]))
	{
		return ViewIndex;
	}

	return TextureSlices.IndexOfByPredicate(CanReuse);
}

void FWaterViewDataManager::RecordViewUpdate(FWaterZoneInfo& ZoneInfo, int32 ViewIndex, int32 SliceIndex)
{
	FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo = ZoneInfo.ViewInfos[ViewIndex];
	ViewInfo.bIsDirty = false;
	ViewInfo.bShouldUpdateQuadtree = true;

	FWaterZoneInfo::FTextureSlice& Slice = ZoneInfo.TextureSlices[SliceIndex];
	Slice.PlayerIndex = ViewLayout.PlayerIndices[ViewIndex];
	Slice.Center = ViewInfo.Center;

	if (!ZoneInfo.bLocalOnlyTessellation)
	{
		for (FWaterZoneInfo::FWaterZoneViewInfo& OtherView : ZoneInfo.ViewInfos)
		{
			OtherView.Center = ViewInfo.Center;
			OtherView.bIsDirty = false;
		}
	}

	// Publish the new coordinates in the same view family that schedules their texture update.
	MarkGPUDataDirty();
}

const FWaterViewDataManager::FWaterZoneInfo::FTextureSlice* FWaterViewDataManager::FWaterZoneInfo::GetTextureSlice(int32 PlayerIndex, int32& OutSliceIndex) const
{
	// Captures can run between player updates. Always use the chosen slice's own center when borrowing it.
	OutSliceIndex = 0;
	const FTextureSlice* Result = nullptr;

	for (int32 Index = 0; Index < TextureSlices.Num(); ++Index)
	{
		const FTextureSlice& Slice = TextureSlices[Index];

		if (Slice.PlayerIndex == INDEX_NONE)
		{
			continue;
		}

		const bool bMatchesPlayer = Slice.PlayerIndex == PlayerIndex;

		if (Result == nullptr || bMatchesPlayer)
		{
			OutSliceIndex = Index;
			Result = &Slice;
		}

		if (!bLocalOnlyTessellation || bMatchesPlayer)
		{
			break;
		}
	}

	return Result;
}

bool FWaterViewDataManager::UpdateViewLayout(UWorld* World, const FSceneViewFamily& InViewFamily)
{
	TArray<int32, TInlineAllocator<4>> ObservedPlayerIndices;

	for (const FSceneView* View : InViewFamily.Views)
	{
		if (!View->bIsSceneCapture && ShouldHaveWaterZoneViewData(*View))
		{
			ObservedPlayerIndices.Add(View->PlayerIndex);
		}
	}

	TArray<FLocalPlayerInfo, TInlineAllocator<4>> LocalPlayers;

	if (const UGameInstance* GameInstance = World->GetGameInstance())
	{
		for (ULocalPlayer* Player : GameInstance->GetLocalPlayers())
		{
			LocalPlayers.Add({ Player, Player->GetControllerId(), Player->PlayerController && Player->Size.X > 0.0f && Player->Size.Y > 0.0f });
		}
	}

	return UpdateLayout(ObservedPlayerIndices, LocalPlayers);
}

void FWaterViewDataManager::PrepareWaterZones(UWorld* World)
{
	TSet<AWaterZone*> ActiveZones;

	FWaterBodyManager::ForEachWaterZone(World, [&ActiveZones](AWaterZone* Zone)
	{
		if (Zone->HasActorRegisteredAllComponents())
		{
			ActiveZones.Add(Zone);
		}

		return true;
	});

	for (auto& Pair : WaterZoneInfos)
	{
		AWaterZone* Zone = Pair.Key.Get();

		if (Zone == nullptr || !ActiveZones.Contains(Zone))
		{
			UpdateZone(Pair.Value, false, false, FVector::ZeroVector);
			continue;
		}

		const bool bLocalOnlyTessellation = Zone->IsLocalOnlyTessellationEnabled();

		if (UpdateZone(Pair.Value, true, bLocalOnlyTessellation, Zone->GetActorLocation()))
		{
			Zone->WaterInfoTextureArrayNumSlices = bLocalOnlyTessellation ? ViewLayout.PlayerIndices.Num() : 1;
			Zone->MarkForRebuild(EWaterZoneRebuildFlags::UpdateWaterInfoTexture);
		}
	}
}

void FWaterViewDataManager::PrepareViews(UWorld* World, FSceneViewFamily& InViewFamily, bool bForceBoundsUpdate)
{
	if (bForceBoundsUpdate)
	{
		MarkAllViewsDirty();
	}

	for (const FSceneView* View : InViewFamily.Views)
	{
		if (ShouldHaveWaterZoneViewData(*View))
		{
			PrepareView(World, InViewFamily, *const_cast<FSceneView*>(View));
		}
	}
}

void FWaterViewDataManager::UpdateQuadtrees()
{
	for (auto& Pair : WaterZoneInfos)
	{
		AWaterZone* Zone = Pair.Key.Get();
		const UWaterMeshComponent* Mesh = Zone ? Zone->GetWaterMeshComponent() : nullptr;
		FWaterMeshSceneProxy* Proxy = Mesh ? static_cast<FWaterMeshSceneProxy*>(Mesh->GetSceneProxy()) : nullptr;

		if (Proxy)
		{
			FWaterZoneInfo& ZoneInfo = Pair.Value;

			if (ZoneInfo.bActive && ZoneInfo.bLocalOnlyTessellation)
			{
				for (int32 ViewIndex = 0; ViewIndex < ZoneInfo.ViewInfos.Num(); ++ViewIndex)
				{
					FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo = ZoneInfo.ViewInfos[ViewIndex];

					if (ViewInfo.UpdateBounds.IsSet() && (ViewInfo.bShouldUpdateQuadtree || Proxy != ViewInfo.OldSceneProxy))
					{
						const int32 Key = ViewLayout.PlayerIndices[ViewIndex];
						const FVector2D Center = ViewInfo.UpdateBounds->GetCenter();
						ENQUEUE_RENDER_COMMAND(WaterViewExtensionQuadtreeUpdate)([Proxy, Key, Center](FRHICommandList& RHICmdList)
						{
							if (!Proxy->CreateViewWaterQuadTree(Key, Center))
							{
								const bool bUpdated = Proxy->UpdateViewWaterQuadTree(Key, Center);
								check(bUpdated);
							}
						});

						ViewInfo.bShouldUpdateQuadtree = false;
						ViewInfo.OldSceneProxy = Proxy;
					}
				}
			}
		}
	}
}

int32 FWaterViewDataManager::GetViewIndex(const FSceneView& InView) const
{
	check(IsInGameThread());
	const int32 PlayerIndex = (InView.PlayerIndex != INDEX_NONE) ? InView.PlayerIndex : 0;
	const int32 ViewIndex = GetViewIndex(PlayerIndex);

	return InView.bIsSceneCapture && ViewIndex == INDEX_NONE ? 0 : ViewIndex;
}

void FWaterViewDataManager::UpdateViewInfo(AWaterZone& WaterZone, const FVector& ViewOrigin, FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo)
{
	if (!WaterZone.IsLocalOnlyTessellationEnabled())
	{
		ViewInfo.UpdateBounds.Reset();
		ViewInfo.Center = WaterZone.GetActorLocation();
		return;
	}

	const UWaterMeshComponent* WaterMesh = WaterZone.GetWaterMeshComponent();
	check(WaterMesh);

	// TODO: Should we account for r.Water.WaterMesh.LODCountBias as GetGlobalWaterMeshCenter() does?
	ViewInfo.Center = ViewOrigin.GridSnap(WaterMesh->GetTileSize());

	// Keep a non-empty update region even when the margin exceeds the sliding window.
	const FVector2D SlidingWindowHalfExtent(WaterZone.GetDynamicWaterInfoExtent() / 2.0);
	const FVector2D UpdateMargin(CVarLocalTessellationUpdateMargin.GetValueOnGameThread());
	const FVector2D UpdateExtents = FVector2D::Max(FVector2D(1., 1.), SlidingWindowHalfExtent - UpdateMargin);
	ViewInfo.UpdateBounds.Emplace(FVector2D(ViewInfo.Center) - UpdateExtents, FVector2D(ViewInfo.Center) + UpdateExtents);
}

void FWaterViewDataManager::PrepareView(UWorld* World, FSceneViewFamily& InViewFamily, FSceneView& InView)
{
	const int32 ViewIndex = GetViewIndex(InView);
	check(ViewIndex != INDEX_NONE);

	// ViewLocation can be cleared before BeginRenderViewFamily. Use the same origin as the water mesh.
	const FVector ViewOrigin = InView.ViewMatrices.GetViewOrigin();

	FWaterBodyManager::ForEachWaterZone(World, [this, &InViewFamily, &InView, World, ViewIndex, ViewOrigin](AWaterZone* Zone)
	{
		FWaterZoneInfo& ZoneInfo = WaterZoneInfos.FindChecked(Zone);

		if (!ZoneInfo.bActive || ZoneInfo.bTextureRebuildPending)
		{
			return true;
		}

		FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo = ZoneInfo.ViewInfos[ViewIndex];

		if (NeedsViewUpdate(ZoneInfo, ViewIndex, FVector2D(ViewOrigin)))
		{
			const FWaterZoneInfo::FWaterZoneViewInfo PreviousViewInfo = ViewInfo;
			UpdateViewInfo(*Zone, ViewOrigin, ViewInfo);

			const int32 SliceIndex = ZoneInfo.FindSliceForUpdate(ViewLayout.PlayerIndices, ViewIndex);

			if (!UE::WaterInfo::ScheduleWaterInfoTextureUpdate(InViewFamily, InView, World->Scene, ZoneInfo.RenderContext, SliceIndex, ViewInfo.Center))
			{
				ViewInfo = PreviousViewInfo;
				ViewInfo.bIsDirty = true;
				return true;
			}

			RecordViewUpdate(ZoneInfo, ViewIndex, SliceIndex);
		}

		if (CVarDrawPerViewDebugInfo.GetValueOnGameThread())
		{
			DrawDebugInfo(ViewIndex, ViewOrigin, ViewInfo);
		}

		return true;
	});
}

bool FWaterViewDataManager::ShouldHaveWaterZoneViewData(const FSceneView& InView)
{
	// Don't dirty the water info texture when we're rendering from a scene capture (unless we're in a commandlet in order to support world partition minimap captures).
	// Due to the frame delay after marking the texture as dirty, scene captures wouldn't have the right texture anyways.
	// #todo_water [roey]: Once we have no frame-delay for updating the texture and lesser performance impact, we can re-enable updates within scene captures.
	// r.Water.WaterInfo.AllowSceneCaptureUpdates extends the commandlet exception to editor tools that capture exclusively via scene captures (e.g. minimap automation).
	const bool bAllowSceneCaptureUpdates = IsRunningCommandlet() || CVarAllowSceneCaptureWaterInfoUpdates.GetValueOnGameThread();
	return (!InView.bIsSceneCapture || bAllowSceneCaptureUpdates) && !InView.bIsSceneCaptureCube && !InView.bIsReflectionCapture && !InView.bIsPlanarReflection && !InView.bIsVirtualTexture 
		// Also don't update water info texture when rendering hit proxies as it bypasses custom render passes 
		&& !InView.Family->EngineShowFlags.As<FEditorShowFlags>().HitProxies;
}

void FWaterViewDataManager::DrawDebugInfo(int32 ViewIndex, const FVector& ViewOrigin, const FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo)
{
	if (GEngine)
	{
		FVector2D Center = FVector2D::Zero();
		FVector2D Extents = FVector2D::Zero();

		if (ViewInfo.UpdateBounds.IsSet())
		{
			ViewInfo.UpdateBounds.GetValue().GetCenterAndExtents(Center, Extents);
		}

		const FColor Colors[4] = { FColor::Yellow, FColor::Green, FColor::Red, FColor::Blue };

		if (ViewIndex >= 0 && ViewIndex < UE_ARRAY_COUNT(Colors))
		{
			const int32 StartingOffset = ViewIndex * 3;

			GEngine->AddOnScreenDebugMessage(StartingOffset, 0.01f, Colors[ViewIndex], FString::Printf(TEXT("View %d Location: %f, %f, %f"), ViewIndex, ViewOrigin.X, ViewOrigin.Y, ViewOrigin.Z));
			GEngine->AddOnScreenDebugMessage(StartingOffset + 1, 0.01f, Colors[ViewIndex], FString::Printf(TEXT("Center: %f, %f; Extents: %f, %f"), Center.X, Center.Y, Extents.X, Extents.Y));
			GEngine->AddOnScreenDebugMessage(StartingOffset + 2, 0.01f, Colors[ViewIndex], FString::Printf(TEXT("Snapped Center: %f, %f"), ViewInfo.Center.X, ViewInfo.Center.Y));
		}
	}
}

void FWaterViewDataManager::MarkWaterInfoTextureForRebuild(const UE::WaterInfo::FRenderingContext& RenderContext)
{
	FWaterZoneInfo* ZoneInfo = WaterZoneInfos.Find(RenderContext.ZoneToRender);

	if (ZoneInfo == nullptr)
	{
		return;
	}

	const int32 NumSlices = IsValid(RenderContext.TextureRenderTarget) ? RenderContext.TextureRenderTarget->Slices : 0;
	SetRenderContext(*ZoneInfo, RenderContext, NumSlices);
}

void FWaterViewDataManager::AddWaterZone(AWaterZone* InWaterZone)
{
	check(InWaterZone != nullptr);
	AddZone(InWaterZone, InWaterZone->GetActorLocation());

	UE_LOGF(LogWater, Verbose, "Water Zone (%ls): AddWaterZone was called.", *GetNameSafe(InWaterZone));
}

void FWaterViewDataManager::RemoveWaterZone(AWaterZone* InWaterZone)
{
	check(InWaterZone != nullptr);
	RemoveZone(InWaterZone);

	UE_LOGF(LogWater, Verbose, "Water Zone (%ls): RemoveWaterZone was called.", *GetNameSafe(InWaterZone));
}

bool FWaterViewDataManager::GetZoneLocation(const AWaterZone* InWaterZone, int32 PlayerIndex, FVector& OutLocation) const
{
	check(IsInGameThread());

	if (InWaterZone && ensure(InWaterZone->HasActorRegisteredAllComponents()))
	{
		const FWaterZoneInfo* WaterZoneInfo = WaterZoneInfos.Find(InWaterZone);

		if (ensure(WaterZoneInfo))
		{
			int32 ViewPlayerIndex = GetViewIndex(PlayerIndex);

			if (WaterZoneInfo->ViewInfos.IsValidIndex(ViewPlayerIndex))
			{
				int32 SliceIndex;
				const FWaterZoneInfo::FTextureSlice* Slice = WaterZoneInfo->GetTextureSlice(PlayerIndex, SliceIndex);
				OutLocation = Slice ? Slice->Center : WaterZoneInfo->ViewInfos[ViewPlayerIndex].Center;
				return true;
			}
		}
	}

	UE_LOGF(LogWater, Verbose, "Water Zone (%ls) called FWaterViewDataManager::GetZoneLocation() but didn't get a valid location because of missing/uninitialized WaterZoneInfo->ViewInfos.", *GetNameSafe(InWaterZone));
	return false;
}

/** Appends the data the render thread needs to cull this zone and sample its water info texture during atlas generation. */
static void AddAtlasZone(FWaterZoneStaticInfoUpdate& Update, const AWaterZone& Zone, const FWaterViewDataManager::FWaterZoneInfo& ZoneInfo, const FFloatInterval& SurfaceZ)
{
	const int32 ZoneIndex = Zone.GetWaterZoneIndex();
	if (!WaterAtlasLayout::IsAtlasZoneIndex(ZoneIndex))
	{
		UE_LOGF(LogWater, Warning, "Water zone '%ls' (index %d) exceeds the atlas limit of %d zones.", *Zone.GetName(), ZoneIndex, WATER_MAX_ZONES);
		return;
	}

	FWaterZoneStaticInfoUpdate::FEntry& Entry = Update.Entries.AddDefaulted_GetRef();
	Entry.ZoneIndex = ZoneIndex;
	FWaterZoneStaticInfo& Info = Entry.Info;
	Info.ZoneObjectKey = FObjectKey(&Zone);
	Info.OverlapPriority = Zone.GetOverlapPriority();

	const FBox2D Bounds = Zone.GetZoneBounds2D();
	if (Bounds.bIsValid && SurfaceZ.IsValid())
	{
		Info.SurfaceBounds = FBox(FVector(Bounds.Min, SurfaceZ.Min), FVector(Bounds.Max, SurfaceZ.Max));
	}

	// Keep the zone identity and surface bounds even before the first water info texture is ready.
	const UTextureRenderTarget2DArray* Texture = ZoneInfo.Texture.Get();
	if (!Texture)
	{
		return;
	}

	// Atlas shaders select a slice by world position, so they need the coverage of every populated slice.
	// Map physical slices, including a previous player's window while its replacement is pending.
	const FVector2D HalfExtent(Zone.GetDynamicWaterInfoExtent() * 0.5);
	const int32 NumSlices = FMath::Min(ZoneInfo.TextureSlices.Num(), WATER_INFO_MAX_SLICES);
	for (int32 SliceIndex = 0; SliceIndex < NumSlices; ++SliceIndex)
	{
		const FWaterViewDataManager::FWaterZoneInfo::FTextureSlice& Slice = ZoneInfo.TextureSlices[SliceIndex];
		if (Slice.PlayerIndex != INDEX_NONE)
		{
			const FVector2D Center(Slice.Center);
			Info.SliceAABBs[SliceIndex] = FVector4d(Center.X - HalfExtent.X, Center.Y - HalfExtent.Y, Center.X + HalfExtent.X, Center.Y + HalfExtent.Y);
			Info.NumSlices = SliceIndex + 1;
		}
	}

	if (Info.NumSlices > 0)
	{
		Info.HeightExtents = Zone.GetWaterHeightExtents();
		Info.GroundZMin = Zone.GetGroundZMin();
		Entry.TextureReference = Texture->TextureReference.TextureReferenceRHI;
	}
}

FWaterViewDataManager::FGPUUploadData FWaterViewDataManager::BuildGPUUploadData(const UWorld* World, FWaterZoneStaticInfoUpdate* OutAtlasZones) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Water::RebuildWaterGPUData);

	check(World != nullptr);
	FWaterBodyManager* WaterBodyManager = UWaterSubsystem::GetWaterBodyManager(World);
	check(WaterBodyManager);

	// Shrink the water manager storage to avoid over-preallocating in the WaterBodyDataBuffer.
	WaterBodyManager->Shrink();

	struct FWaterBodyData
	{
		float WaterZoneIndex;
		float WaveDataIndex;
		float NumWaves;
		float TargetWaveMaskDepth;
		float FixedVelocityXY; // Packed as two 16 bit floats. X is in the lower 16 bits.
		float FixedVelocityZ;
		float FixedZHeight;
		float FixedWaterDepth;
	};

	static_assert(sizeof(FWaterBodyData) == 2 * sizeof(FVector4f));

	struct FWaterZoneData
	{
		FVector2f Extent;
		FVector2f HeightExtent;
		float GroundZMin;
		float bIsLocalOnlyTessellation;

		float _Padding[2] = {}; // Unused

		FWaterZoneData(const FVector2f& InExtent, const FVector2f& InHeightExtent, float InGroundZMin, float bInIsLocalOnlyTessellation)
			: Extent(InExtent), HeightExtent(InHeightExtent), GroundZMin(InGroundZMin), bIsLocalOnlyTessellation(bInIsLocalOnlyTessellation) {}
	};

	static_assert(sizeof(FWaterZoneData) == 2 * sizeof(FVector4f));

	struct FGerstnerWaveData
	{
		FVector2f Direction;
		float WaveLength;
		float Amplitude;
		float Steepness;

		float _Padding[3]; // Unused

		FGerstnerWaveData(const FGerstnerWave& Wave)
			: Direction(FVector2D(Wave.Direction)), WaveLength(Wave.WaveLength), Amplitude(Wave.Amplitude), Steepness(Wave.Steepness) {}
	};

	static_assert(sizeof(FGerstnerWaveData) == 2 * sizeof(FVector4f));

	struct FWaterZoneViewData
	{
		FVector2f Location;

		float TextureSliceIndex;
		float _Padding = 0.0f; // Unused

		FWaterZoneViewData(const FVector2f& InLocation, int32 InTextureSliceIndex)
			: Location(InLocation), TextureSliceIndex(InTextureSliceIndex)
		{
		}
	};

	static_assert(sizeof(FWaterZoneViewData) == sizeof(FVector4f));

	// Water Body Data Buffer layout:
	// -------------------------------------------------------------------------------
	// || WaterZoneIndex | WaveDataIndex | NumWaves | (Other members) ||   ...   ||
	// -------------------------------------------------------------------------------
	//
	// Water Aux Data Buffer layout:
	// -----------------------------------------------------------------------------
	// ||| WaterZone Data | ... || WaterZoneView Data | ... || GerstnerWaveData | ... |||
	// -----------------------------------------------------------------------------
	//

	int32 MaxZoneIndex = 0;

	for (const auto& Pair : WaterZoneInfos)
	{
		if (const AWaterZone* Zone = Pair.Key.Get())
		{
			MaxZoneIndex = FMath::Max(MaxZoneIndex, Zone->GetWaterZoneIndex() + 1);
		}
	}

	const int32 NumViews = ViewLayout.PlayerIndices.Num();
	check(NumViews > 0);

	// Gather each zone's surface height range during the body upload so atlas culling needs no second pass over the bodies.
	TArray<FFloatInterval, TInlineAllocator<4>> SurfaceHeights;
	if (OutAtlasZones)
	{
		OutAtlasZones->Entries.Reset();
		SurfaceHeights.SetNum(MaxZoneIndex);
	}

	TArray<FWaterBodyData> WaterBodyData;
	TArray<FGerstnerWaveData> WaveData;
	{
		const int32 NumWaterBodies =  WaterBodyManager->NumWaterBodies();
		// Pre-set up to the max water body index. Some entries may be empty and NumWaterBodies != MaxIndex
		WaterBodyData.SetNumZeroed(WaterBodyManager->MaxWaterBodyIndex());

		TMap<const UGerstnerWaterWaves*, int32> GerstnerWavesIndices;

		const bool bAtlasEnabled = OutAtlasZones != nullptr;
		WaterBodyManager->ForEachWaterBodyComponent([&WaterBodyData, &WaveData, &GerstnerWavesIndices, &SurfaceHeights, bAtlasEnabled](UWaterBodyComponent* WaterBodyComponent)
		{
			const AWaterZone* WaterZone = WaterBodyComponent->GetWaterZone();
			const int32 WaterZoneIndex = WaterZone ? WaterZone->GetWaterZoneIndex() : -1;

			const FVector FixedVelocity = WaterBodyComponent->GetConstantVelocity();

			check(WaterBodyComponent->GetWaterBodyIndex() < WaterBodyData.Num());
			FWaterBodyData& WaterBodyDataEntry = WaterBodyData[WaterBodyComponent->GetWaterBodyIndex()];
			WaterBodyDataEntry.WaterZoneIndex = WaterZoneIndex;
			WaterBodyDataEntry.TargetWaveMaskDepth = WaterBodyComponent->TargetWaveMaskDepth;
			WaterBodyDataEntry.FixedVelocityXY = FMath::AsFloat(static_cast<uint32>(FFloat16(FixedVelocity.X).Encoded) | static_cast<uint32>(FFloat16(FixedVelocity.Y).Encoded) << 16u);
			WaterBodyDataEntry.FixedVelocityZ = static_cast<float>(FixedVelocity.Z);
			WaterBodyDataEntry.FixedZHeight = WaterBodyComponent->GetConstantSurfaceZ();
			WaterBodyDataEntry.FixedWaterDepth = WaterBodyComponent->GetConstantDepth();

			// Zone streaming bounds include the bed and can extend far beyond the surfaces we need to cull.
			if (bAtlasEnabled && SurfaceHeights.IsValidIndex(WaterZoneIndex))
			{
				const FFloatInterval Range = WaterBodyComponent->GetSurfaceZRange();
				if (Range.IsValid())
				{
					SurfaceHeights[WaterZoneIndex].Include(Range.Min);
					SurfaceHeights[WaterZoneIndex].Include(Range.Max);
				}
			}

			// Only water mesh tiles receive atlas displacement. Standalone meshes still need their material to apply Gerstner waves.
			const bool bDisplacedByAtlas = bAtlasEnabled && WaterBodyComponent->ShouldGenerateWaterMeshTile();
			if (!bDisplacedByAtlas && WaterBodyComponent->HasWaves())
			{
				const UWaterWavesBase* WaterWavesBase = WaterBodyComponent->GetWaterWaves();
				check(WaterWavesBase != nullptr);
				if (const UGerstnerWaterWaves* GerstnerWaves = Cast<const UGerstnerWaterWaves>(WaterWavesBase->GetWaterWaves()))
				{
					int32* WaveDataIndex = GerstnerWavesIndices.Find(GerstnerWaves);

					if (WaveDataIndex == nullptr)
					{
						// Where the data for this set of waves starts
						const int32 WaveDataBase = WaveData.Num();

						WaveDataIndex = &GerstnerWavesIndices.Add(GerstnerWaves, WaveDataBase);

						// Some max value
						constexpr int32 MaxWavesPerGerstnerWaves = 4096;

						const TArray<FGerstnerWave>& Waves = GerstnerWaves->GetGerstnerWaves();
						
						// Allocate for the waves in this water body
						const int32 NumWaves = FMath::Min(Waves.Num(), MaxWavesPerGerstnerWaves);
						WaveData.AddZeroed(NumWaves);

						for (int32 WaveIndex = 0; WaveIndex < NumWaves; WaveIndex++)
						{
							const uint32 WavesDataIndex = WaveDataBase + WaveIndex;
							WaveData[WavesDataIndex] = FGerstnerWaveData(Waves[WaveIndex]);
						}
					}

					const TArray<FGerstnerWave>& Waves = GerstnerWaves->GetGerstnerWaves();

					check(WaveDataIndex);

					WaterBodyDataEntry.WaveDataIndex = *WaveDataIndex;
					WaterBodyDataEntry.NumWaves = Waves.Num();
				}
			}

			return true;
		});
	}

	TArray<FWaterZoneData> WaterZoneData;
	TArray<FWaterZoneViewData> WaterZoneViewData;
	WaterZoneData.SetNumZeroed(MaxZoneIndex);
	WaterZoneViewData.SetNumZeroed(MaxZoneIndex * NumViews);

	// Pack each zone's water info parameters and each view's texture slice for material sampling.
	// When the atlas is enabled, the same loop builds its culling bounds from the surface heights gathered in the water body pass above.
	for (const auto& Pair : WaterZoneInfos)
	{
		const AWaterZone* Zone = Pair.Key.Get();
		const FWaterZoneInfo& ZoneInfo = Pair.Value;

		if (Zone == nullptr)
		{
			continue;
		}

		const int32 ZoneIndex = Zone->GetWaterZoneIndex();
		check(ZoneIndex >= 0 && ZoneInfo.ViewInfos.Num() == NumViews);
		WaterZoneData[ZoneIndex] = FWaterZoneData(FVector2f(FVector2D(Zone->GetDynamicWaterInfoExtent())), Zone->GetWaterHeightExtents(), Zone->GetGroundZMin(), Zone->IsLocalOnlyTessellationEnabled() ? 1.0f : -1.0f);

		if (OutAtlasZones)
		{
			AddAtlasZone(*OutAtlasZones, *Zone, ZoneInfo, SurfaceHeights[ZoneIndex]);
		}

		for (int32 ViewIndex = 0; ViewIndex < NumViews; ++ViewIndex)
		{
			int32 SliceIndex;
			const FWaterZoneInfo::FTextureSlice* Slice = ZoneInfo.GetTextureSlice(ViewLayout.PlayerIndices[ViewIndex], SliceIndex);
			const FVector& Center = Slice ? Slice->Center : ZoneInfo.ViewInfos[ViewIndex].Center;
			WaterZoneViewData[ZoneIndex * NumViews + ViewIndex] = FWaterZoneViewData(FVector2f(FVector2D(Center)), SliceIndex);
		}
	}

	FGPUUploadData UploadData;

	// The first element of the WaterDataBuffer contains the offsets to each of the sub-buffers and the number of view data.
	// X = WaterZoneDataOffset
	// Y = WaterWaveDataOffset
	// Z = WaterViewDataOffset
	// W = NumWaterViewData
	UploadData.WaterAuxDataBuffer.AddZeroed();

	// Transform the individual arrays into the single buffer:
	{
		/** Copy a buffer of arbitrary PoD into a float4 resource array. Returns the starting offset of the source buffer in the dest buffer. */
		auto AppendDataToFloat4Buffer = []<typename T>(TArray<FVector4f>& Dest, const TArray<T>& Source)
		{
			constexpr int32 NumFloat4PerElement = (sizeof(T) / sizeof(FVector4f));
			const int32 StartOffset = Dest.Num();
			Dest.AddUninitialized(Source.Num() * NumFloat4PerElement);
			FMemory::Memcpy(
				Dest.GetData() + StartOffset,
				Source.GetData(),
				Source.Num() * sizeof(T));
			return StartOffset;
		};

		AppendDataToFloat4Buffer(UploadData.WaterBodyDataBuffer, WaterBodyData);

		const int32 ZoneDataOffset = AppendDataToFloat4Buffer(UploadData.WaterAuxDataBuffer, WaterZoneData);
		const int32 ZoneViewDataOffset = AppendDataToFloat4Buffer(UploadData.WaterAuxDataBuffer, WaterZoneViewData);
		const int32 WaveDataOffset = AppendDataToFloat4Buffer(UploadData.WaterAuxDataBuffer, WaveData);

		// Store the offsets to each sub-buffer in the first entry.
		// If this layout ever changes, corresponding decode functions must be updated in GerstnerWaveFunctions.ush!
		FVector4f& OffsetData = UploadData.WaterAuxDataBuffer[0];
		OffsetData.X = ZoneDataOffset;
		OffsetData.Y = WaveDataOffset;
		OffsetData.Z = ZoneViewDataOffset;
		OffsetData.W = NumViews;
	}

	if (UploadData.WaterBodyDataBuffer.Num() == 0)
	{
		// Provide a complete body record for the shader's two float4 reads, even when there are no bodies.
		UploadData.WaterBodyDataBuffer.AddZeroed(sizeof(FWaterBodyData) / sizeof(FVector4f));
	}

	UploadData.ViewLayout = ViewLayout;

	return UploadData;
}
