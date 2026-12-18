// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneExtensions.h"
#include "SceneView.h"
#include "WaterRenderStageRegistry.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "DynamicData/WaterDataAtlasTypes.h"
#include "DynamicData/WaterRenderData.h"

class FSceneInterface;
class FSceneView;
class FWaterFFTCache;
class FWaterFFTSlopeVarianceCache;
class FWaterInputsProxy;
class FWaterInputProxy;
class FWaterProfilingCollector;
class FWaterQueryProxy;

/** Reader views borrow atlas data but may be in a different zone from the writer. */
struct FWaterReaderZones : ISceneViewFamilyExtentionData
{
	inline static const TCHAR* const GSubclassIdentifier = TEXT("FWaterReaderZones");
	virtual const TCHAR* GetSubclassIdentifier() const override { return GSubclassIdentifier; }

	/** AllViews index to zone index for this captured family only. */
	TMap<int32, int32> ZoneByViewIndex;
};

/** View data with CPU quadtree heights resolved on the render thread. */
struct FWaterViewSnapshot
{
	/** Keep other families' demand across frames without requerying their water meshes. */
	void BeginFamily(uint64 InFrameCounter);
	FWaterAtlasViewParams& FindOrAdd(uint32 ViewKey);
	const FWaterAtlasViewParams* Find(uint32 ViewKey) const;
	TConstArrayView<FWaterAtlasViewParams> GetViews() const { return ViewParams; }

	uint64 FrameCounter = MAX_uint64;

private:
	/** Tracks a view whose last known parameters still contribute to atlas sizing between renders. */
	struct FObserver
	{
		/** Persistent view key from FSceneView::GetViewKey(). */
		uint32 Key;

		/** Last game frame in which this view updated its parameters. BeginFamily uses this to expire inactive views. */
		uint64 LastSeenFrame;
	};

	/** Same order as the contiguous view parameters used for atlas sizing. */
	TArray<FObserver, TInlineAllocator<4>> Observers;
	TArray<FWaterAtlasViewParams, TInlineAllocator<4>> ViewParams;
	int32 FindIndex(uint32 ViewKey) const;
};

/** Owns the scene's render-thread water generation and simulation state. */
class FWaterSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(WATER_API, FWaterSceneExtension);

public:
	explicit FWaterSceneExtension(FScene& InScene);
	virtual ~FWaterSceneExtension() override;

	void RegisterStage_GameThread(FWaterStageRegistrationHandle Handle, TUniquePtr<IWaterRenderStage> Stage);
	void UnregisterStage_GameThread(FWaterStageRegistrationHandle Handle);

	void UpdateStages_GameThread(const FWaterStageUpdateContext& Context);

	template <typename StageType>
	StageType* FindStage_RT() const { return static_cast<StageType*>(FindStageByType_RT(GetWaterStageTypeId<StageType>())); }

	IWaterRenderStage* FindStageByType_RT(FWaterStageTypeId TypeId) const;

	/** Returns null if the scene has no water extension. */
	static FWaterSceneExtension* Get(FSceneInterface* SceneInterface);

	const TSharedPtr<FWaterProfilingCollector>& GetTimingCollector() const { return TimingCollector; }

	/** Fills one view block with safe divisors and disabled sampling flags. */
	static void GetDisabledViewSlots(TArrayView<FVector4f> OutSlots);

	/** Add or replace a component proxy. Passing null removes only this registration. */
	void SetWaterInputProxy_RenderThread(uint64 RegistrationId, TUniquePtr<FWaterInputProxy> Proxy);

	/** A zone can reuse its previous texture while an update is pending if it still owns the same index. */
	void SetZoneStaticInfos_RenderThread(const FWaterZoneStaticInfoUpdate& InUpdate);

	/** Drop cached texture references, observers and sampling history when the atlas switches off. */
	void ResetAtlas_RenderThread();

	const FWaterStaticInfoData& GetStaticInfo_RenderThread() const { return StaticInfo; }

	/** Refreshes the water clock and expires inactive observers before this family contributes its views. */
	FWaterViewSnapshot& BeginViewFamily_RenderThread(uint64 FrameCounter, float WaterTime);

	/** Atlas sizing uses the same observer heights as generation, including observers retained from other families. */
	TConstArrayView<FWaterAtlasViewParams> GetViewParams_RenderThread() const { return ViewSnapshot.GetViews(); }

	//~ Begin ISceneExtension interface
	/** Creates a renderer only when the atlas is enabled and the family is not rendering hit proxies. */
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	//~ End ISceneExtension interface

private:
	friend class FWaterInputComponentLifetimeTest;
	friend class FWaterInputPublicationTest;
	friend class FWaterGenerationContextTest;

	void RegisterStages();

	FWaterRenderStageRegistry RenderStages;
	const TSharedPtr<FWaterProfilingCollector> TimingCollector;

	/** The game thread borrows the stage until unregistration queues its destruction on the render thread. */
	struct FGameThreadStage
	{
		FWaterStageRegistrationHandle Handle;
		FWaterStageTypeId TypeId;
		int32 Order;
		IWaterRenderStage* Implementation;
	};

	/** Lets the game thread update stages in order without reading the render-thread registry. */
	TArray<FGameThreadStage> GameThreadStages;

	/** Registration and removal are disallowed while stage update hooks are running. */
	bool bUpdatingStages_GT = false;

	/** Last wave height sent to the render thread. */
	float LastMaxWaveHeight_GT = 0.0f;

	/** Each scene renderer keeps its own view family state. */
	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FWaterSceneExtension);

	public:
		/** Construction can run on the game thread, so access to render-thread state must wait until the render hooks. */
		FRenderer(FSceneRendererBase& InSceneRenderer, FWaterSceneExtension& InExtension)
			: ISceneExtensionRenderer(InSceneRenderer)
			, Extension(InExtension)
		{
		}

		//~ Begin ISceneExtensionRenderer interface
		/** Prepares writer resources and assigns sampling slots to every view in the family. */
		virtual void PreInitViews(FRDGBuilder& GraphBuilder) override;

		/** Publishes atlas resources, stage outputs and per-view sampling parameters through Scene.Water. */
		virtual void UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms) override;

		/** Runs generation stages for the family's writer views after water info is available. */
		virtual void PreRender(FRDGBuilder& GraphBuilder) override;
		//~ End ISceneExtensionRenderer interface

	private:
		/** Builds the writer's current and previous sampling parameters using its undisplaced water height. */
		void BindView_RT(const FSceneView& InView, const FWaterAtlasViewParams& ViewParams);

		/** Rebases the last writer's grid anchors into the reader's translated world space. */
		void BindBorrowedView_RT(const FSceneView& InView, int32 ZoneIndex);

		/** Lets each stage fill its view slots for the selected zone. */
		void BindStageView_RT(const FSceneView& InView, TArrayView<FVector4f> ViewSlots);

		/** Stores a view block and initializes any skipped blocks with disabled sampling values. */
		void SetViewSlots(int32 InViewSlotIndex, TConstArrayView<FVector4f> InSlots);

		FWaterSceneExtension& Extension;

		/** A family can use water info even when none of its views drive simulation. */
		bool bHasWaterViews = false;

		/** Owned by the render graph and borrowed between preparation and generation. */
		FWaterFFTCache* FFTCache = nullptr;

		/** Only these views drive atlas residency, culling and generation for this family. */
		TArray<const FSceneView*, TInlineAllocator<4>> WriterViews;
		TArray<FWaterAtlasViewParams, TInlineAllocator<4>> WriterParams;

		/** Packed sampling data indexed by WaterViewDataIndex. Block zero disables sampling. */
		TArray<FVector4f> PerViewSlots;
	};

	/** Shared by generation contexts and scoped input registrations. */
	TSharedPtr<FWaterInputsProxy> WaterInputsProxy;

	/** Keeps each component proxy registered until the component replaces or removes it. */
	TMap<uint64, FWaterInputHandle> AuthoredInputHandles;

	/** Slope statistics survive render graphs and are shared by inputs with the same spectrum. */
	TUniquePtr<FWaterFFTSlopeVarianceCache> FFTSlopeVarianceCache;

	/**
	 * The scene shares ownership of the queue without keeping the subsystem alive. The subsystem closes the queue during teardown.
	 * Only a view family updating the atlas can claim pending requests. Scenes without a query subsystem have no queue.
	 */
	TSharedPtr<FWaterQueryProxy, ESPMode::ThreadSafe> QueryProxy;

	FWaterStaticInfoData StaticInfo;

	FWaterViewSnapshot ViewSnapshot;

	/** Most recent anchor writer's sampling block for families without their own writer. */
	TArray<FVector4f> LastWriterSlots;

	/** Translation used to reconstruct the writer's world positions when a reader borrows its slots. */
	FVector3d LastWriterPreViewTranslation = FVector3d::ZeroVector;

	/** Per-writer displacement sampling state retained for motion vectors. */
	struct FPrevViewShapeAnchors
	{
		/** Grid centers and tile coordinates used to sample the previous displacement atlas. */
		WaterAtlasLayout::FWaterLadderGridAnchors Anchors;

		/** Absolute observer position for rebasing history into the current view. */
		FVector2d ObserverWorldXY = FVector2d::ZeroVector;

		/** World extent of a ring-zero page for this writer's previous ladder. */
		float AnchorPageExtent = 0.0f;

		/** Number of slots in the displacement table used with these anchors. */
		uint32 HashTableSize = 0;

		/** Render frame that published the anchors. Only consecutive frames can share history. */
		uint32 FrameNumber = 0;
	};

	/** Sampling history keyed by persistent view key across changes in packed atlas indices. */
	TMap<uint32, FPrevViewShapeAnchors> PrevShapeAnchorsByViewKey;

#if !NO_LOGGING
	/** Last reported normals page extent to suppress repeat messages. */
	float LastLoggedNormalsAnchor = -1.0f;

	/** Last reported displacement page extent to suppress repeat messages. */
	float LastLoggedShapeAnchor = -1.0f;
#endif // !NO_LOGGING
};
