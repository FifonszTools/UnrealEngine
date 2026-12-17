// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WaterInfoRendering.h"
#include "Math/Box2D.h"
#include "Math/Vector4.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class AWaterZone;
class FSceneView;
class FSceneViewFamily;
class FWaterMeshSceneProxy;
class ULocalPlayer;
class UTextureRenderTarget2DArray;
class UWorld;
struct FWaterZoneStaticInfoUpdate;

/** Owns game-thread water view data, texture scheduling and quadtree updates. GPU publication remains in FWaterViewExtension. */
class FWaterViewDataManager
{
public:
	/** Maps players to GPU view-data slots, independently of each zone's current texture-slice assignments. */
	struct FWaterViewLayout
	{
		/** Controller ID for each slot, with zero as the fallback for views without a player ID. */
		TArray<int32, TInlineAllocator<4>> PlayerIndices { 0 };

		/** Player identities let us detect replacement even when controller IDs are unchanged. */
		TArray<TWeakObjectPtr<ULocalPlayer>, TInlineAllocator<4>> LocalPlayers;

		/** Changes whenever the player mapping or identities change, requesting new water-info updates. */
		uint64 Revision = 1;
	};

	/** CPU snapshot whose buffers and player mapping must be published together. */
	struct FGPUUploadData
	{
		/** Packed body records indexed by registered water-body index. */
		TArray<FVector4f> WaterBodyDataBuffer;

		/** Header followed by zone, per-view and wave records in the shader's buffer layout. */
		TArray<FVector4f> WaterAuxDataBuffer;

		/** Player mapping matching the per-view records and stride in WaterAuxDataBuffer. */
		FWaterViewLayout ViewLayout;
	};

	struct FWaterZoneInfo
	{
		UE::WaterInfo::FRenderingContext RenderContext;

		/** Contents of a physical texture slice, independent of the current player-slot order. */
		struct FTextureSlice
		{
			int32 PlayerIndex = INDEX_NONE;
			FVector Center = FVector::ZeroVector;
		};

		/** Texture whose slices are described below; replacement invalidates the old slice assignments. */
		TWeakObjectPtr<UTextureRenderTarget2DArray> Texture;

		/** Updated when a write is scheduled, and retained while a replacement layout is pending. */
		TArray<FTextureSlice, TInlineAllocator<4>> TextureSlices;

		/** Reuse this player's slice or take one that no current player owns. */
		int32 FindSliceForUpdate(TConstArrayView<int32> PlayerIndices, int32 ViewIndex) const;

		/** Use the player's slice or another scheduled slice. Returns null before the first write. */
		const FTextureSlice* GetTextureSlice(int32 PlayerIndex, int32& OutSliceIndex) const;

		/** Layout last requested for texture preparation; zero means no request has been made. */
		uint64 LayoutRevision = 0;

		/** Whether the zone is included in the manager's current iteration. */
		bool bActive = false;

		/** Waiting for a render context with a texture sized for this zone's required views. */
		bool bTextureRebuildPending = true;

		/** Tessellation mode used to prepare the current view and texture layout. */
		bool bLocalOnlyTessellation = false;

		/**
		 * For each water zone, per view: store the bounds of the tile from which the water zone was last rendered.
		 * When the view location crosses the bounds, submit a new update to reflect the new active area
		 */
		struct FWaterZoneViewInfo
		{
			TOptional<FBox2D> UpdateBounds;
			FVector Center = FVector(ForceInit);
			FWaterMeshSceneProxy* OldSceneProxy = nullptr;

			// bIsDirty is used to force water info texture update for this WaterZone
			bool bIsDirty = true;

			// bShouldUpdateQuadtree is set to true when the water info texture is update, 
			// to make sure the quadtree for this WaterZone is also updated
			bool bShouldUpdateQuadtree = false;
		};

		TArray<FWaterZoneViewInfo, TInlineAllocator<4>> ViewInfos;
	};

	/** Collects player views and resizes zone entries. Returns true when capture mappings must be reset before texture scheduling. */
	bool UpdateViewLayout(UWorld* World, const FSceneViewFamily& InViewFamily);

	/** Reconciles zone eligibility and requests any required texture rebuilds, including while view movement is frozen. */
	void PrepareWaterZones(UWorld* World);

	/** Schedules texture updates for eligible views. Call after layout and zone preparation, before publishing GPU data. */
	void PrepareViews(UWorld* World, FSceneViewFamily& InViewFamily, bool bForceBoundsUpdate);

	/** Queues mesh updates for prepared view coordinates. Call after GPU publication. */
	void UpdateQuadtrees();

	/** Whether this view drives water-info updates or reuses another view's quadtree. */
	static bool ShouldHaveWaterZoneViewData(const FSceneView& InView);

	/** Records the zone's replacement render context and requests texture updates. */
	void MarkWaterInfoTextureForRebuild(const UE::WaterInfo::FRenderingContext& RenderContext);

	/** Initializes a newly registered zone without changing existing zones or player slots. */
	void AddWaterZone(AWaterZone* InWaterZone);

	/** Removes a registered zone and requests a new GPU upload. */
	void RemoveWaterZone(AWaterZone* InWaterZone);

	/** Returns initialized coordinates for a registered zone and player, including while texture updates are pending. */
	bool GetZoneLocation(const AWaterZone* InWaterZone, int32 PlayerIndex, FVector& OutLocation) const;

	/** Restores the initial player layout during extension initialization and teardown. */
	void ResetLayout() { ViewLayout = FWaterViewLayout(); }

	/** Read-only zone records for zone queries; all mutations belong to this manager. */
	const TWeakObjectPtrKeyMap<AWaterZone, FWaterZoneInfo>& GetZoneInfos() const { return WaterZoneInfos; }

	/** Supply OutAtlasZones to gather atlas bounds and texture slices instead of packing legacy Gerstner waves. */
	FGPUUploadData BuildGPUUploadData(const UWorld* World, FWaterZoneStaticInfoUpdate* OutAtlasZones = nullptr) const;

	/** Includes external changes to body, wave or zone data as well as preparation changes. */
	void MarkGPUDataDirty() { bGPUDataDirty = true; }
	bool IsGPUDataDirty() const { return bGPUDataDirty; }

	/** Called after the extension queues buffers and the matching layout for publication. */
	void ClearGPUDataDirty() { bGPUDataDirty = false; }

private:
	/** Schedules one view's texture updates, preserving its previous coordinates if scheduling fails. */
	void PrepareView(UWorld* World, FSceneViewFamily& InViewFamily, FSceneView& InView);

	/** Updates the sliding window or fixed zone coordinates before a texture update. */
	static void UpdateViewInfo(AWaterZone& WaterZone, const FVector& ViewOrigin, FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo);

	/** Resolves a view to the player layout; unmatched scene captures use the first slot. */
	int32 GetViewIndex(const FSceneView& InView) const;

	static void DrawDebugInfo(int32 ViewIndex, const FVector& ViewOrigin, const FWaterZoneInfo::FWaterZoneViewInfo& ViewInfo);

	/** Snapshot of a local player, independent of the view family currently being rendered. */
	struct FLocalPlayerInfo
	{
		/** Identity used to detect replacement without keeping the player alive. */
		TWeakObjectPtr<ULocalPlayer> Player;

		/** Controller ID used by the player's views; INDEX_NONE maps to the fallback slot. */
		int32 PlayerIndex = INDEX_NONE;

		/** Whether the player has a controller and a viewport with nonzero size. */
		bool bCanRender = false;
	};

	/** Reconciles observed player IDs, retaining previously observed players while they remain active. Returns whether the layout changed. */
	bool UpdateLayout(TConstArrayView<int32> ObservedPlayerIndices, TConstArrayView<FLocalPlayerInfo> LocalPlayers);

	int32 GetViewIndex(int32 PlayerIndex) const { return ViewLayout.PlayerIndices.Find(PlayerIndex); }

	/** Initializes only the new zone, preserving the layout and preparation of existing zones. */
	void AddZone(AWaterZone* Zone, const FVector& Center);

	/** Removes preparation state and requests publication of the changed zone set. */
	void RemoveZone(AWaterZone* Zone);

	/** Reconciles a zone's eligibility and layout. Returns true when its water-info texture needs rebuilding. */
	bool UpdateZone(FWaterZoneInfo& ZoneInfo, bool bActive, bool bLocalOnlyTessellation, const FVector& Center);

	/** Records a supplied render context; zero slices means its texture is unavailable. */
	void SetRenderContext(FWaterZoneInfo& ZoneInfo, const UE::WaterInfo::FRenderingContext& Context, int32 NumTextureSlices);

	/** Retains a refresh request on each view until that view's update is scheduled. */
	void MarkAllViewsDirty();

	/** Whether movement or invalidation requires rendering this view's water info. */
	bool NeedsViewUpdate(const FWaterZoneInfo& ZoneInfo, int32 ViewIndex, const FVector2D& ViewLocation) const;

	/** Publish the coordinates and destination of a scheduled water-info update together. */
	void RecordViewUpdate(FWaterZoneInfo& ZoneInfo, int32 ViewIndex, int32 SliceIndex);

	/** Required player-to-view mapping; zones prepare against this layout's revision. */
	FWaterViewLayout ViewLayout;

	/** Preparation state for every registered zone, including zones currently excluded from iteration. */
	TWeakObjectPtrKeyMap<AWaterZone, FWaterZoneInfo> WaterZoneInfos;

	/** Data changed since the last GPU upload was queued. Cleared after queuing the matching buffers and layout. */
	bool bGPUDataDirty = true;
};
