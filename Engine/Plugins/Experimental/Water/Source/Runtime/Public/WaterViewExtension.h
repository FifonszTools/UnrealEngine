// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneViewExtension.h"
#include "WaterViewDataManager.h"
#include "Misc/ScopeLock.h"


class AWaterZone;
class FWaterMeshSceneProxy;

class FWaterViewExtension : public FWorldSceneViewExtension
{
public:
	FWaterViewExtension(const FAutoRegister& AutoReg, UWorld* InWorld);
	~FWaterViewExtension();

	void Initialize();
	void Deinitialize();

	// FSceneViewExtensionBase implementation : 
	virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override;

	/** Publishes zone and observer snapshots after scheduling this family's water info updates. */
	virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override;

	/** Captures zones for readers, including custom pass views added after BeginRenderViewFamily. */
	virtual void PostCaptureViewFamily(FSceneViewFamily& InViewFamily) override;

	virtual void PreRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& InViewFamily) override;

	/** Binds the view's water info buffers and texture slice. */
	virtual void PreRenderView_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& InView) override;
	virtual void PreRenderBasePass_RenderThread(FRDGBuilder& GraphBuilder, bool bDepthBufferIsPopulated) override;
	// End FSceneViewExtensionBase implementation

	WATER_API void MarkWaterInfoTextureForRebuild(const UE::WaterInfo::FRenderingContext& RenderContext);

	WATER_API void MarkGPUDataDirty();

	WATER_API void AddWaterZone(AWaterZone* InWaterZone);
	WATER_API void RemoveWaterZone(AWaterZone* InWaterZone);

	WATER_API bool GetZoneLocation(const AWaterZone* InWaterZone, int32 PlayerIndex, FVector& OutLocation) const;

	void CreateSceneProxyQuadtrees(FWaterMeshSceneProxy* SceneProxy);

	using FWaterZoneInfo = FWaterViewDataManager::FWaterZoneInfo;

	const TWeakObjectPtrKeyMap<AWaterZone, FWaterZoneInfo>& GetWaterZoneInfos() const { return ViewData.GetZoneInfos(); }

private:
	/** Owns game-thread zone/view preparation, texture scheduling and quadtree updates. */
	FWaterViewDataManager ViewData;

	struct FWaterGPUResources
	{
		/** Render-thread mapping published together with these buffers. */
		FWaterViewDataManager::FWaterViewLayout ViewLayout;

		FBufferRHIRef WaterBodyDataBuffer;
		FShaderResourceViewRHIRef WaterBodyDataSRV;

		FBufferRHIRef AuxDataBuffer;
		FShaderResourceViewRHIRef AuxDataSRV;
	};

	TSharedRef<FWaterGPUResources, ESPMode::ThreadSafe> WaterGPUData;

	TMap<FSceneViewStateInterface*, int32> NonDataViewsQuadtreeKeys;

	/** Prevents water-info rendering from recursively preparing this extension's views. */
	bool bUpdatingWaterInfo = false;

	/** A mode change refreshes legacy wave data and gives atlas stages one final update to release resources. */
	bool bAtlasEnabled = false;

	bool bRequestForcedBoundsUpdate = false;

	// store the locations of every active water mesh scene proxy quad tree based on the key
	TMap<int32, FVector2D> QuadTreeKeyLocationMap;

	/** Publishes all registered zone records and view entries together with their player mapping. */
	void UpdateGPUBuffers();

	/** Queues only this family's observers after mesh updates. Returns whether the family drives atlas sizing. */
	bool UpdateViewObservers(const FSceneViewFamily& InViewFamily);

	void OnWorldDestroyed(UWorld* InWorld);
};

struct FWaterMeshGPUWork
{
	struct FCallback
	{
		class FWaterMeshSceneProxy* Proxy = nullptr;
		TFunction<void(FRDGBuilder&, bool)> Function;
	};
	TArray<FCallback> Callbacks;
};

extern FWaterMeshGPUWork GWaterMeshGPUWork;
