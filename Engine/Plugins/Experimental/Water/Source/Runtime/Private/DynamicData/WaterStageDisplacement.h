// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderGraphFwd.h"
#include "WaterGeneration.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "DynamicData/WaterDataAtlasTypes.h"
#include "DynamicData/WaterRenderData.h"
#include "Inputs/WaterInputDispatchData.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FGlobalShaderMap;
class FSceneView;
class FWaterDataAtlas;
class FWaterInputProxy;
class FWaterInputsProxy;
class FWaterProfilingCollector;
class FWaterStageDisplacement;
class IWaterDataAtlasPageRequestor;

class UWorld;

/** Mesh detail and zone overlap used to size the atlases for a view family. */
struct FWaterDisplacementZoneSettings
{
	/** Smallest LOD0 quad edge in cm across rebuilt zone meshes, or zero until a mesh is ready. */
	float GeometryQuadEdgeLength = 0.0f;

	/** Distance in cm at which the selected mesh transitions out of LOD0. */
	float LOD0Distance = 0.0f;

	/** Coarsest LOD supported by the selected mesh, or -1 before its quadtree is built. */
	int32 GeometryMaxLOD = -1;

	/** Maximum number of zones covering the same XY position, used to size the atlas. */
	int32 MaxStackedZones = 0;
};

/** Atlas configuration supplied by the caller before preparing the corresponding view family. */
struct FWaterDisplacementViewData
{
	TWeakObjectPtr<UWorld> DebugWorld;

	/** Copied for this family so later changes on the game thread cannot affect queued work. */
	FWaterDisplacementZoneSettings ZoneSettings;
};

/** Displacement owns page routing and phase selection; inputs borrow the current phase's data.
 *  Built per input: ZoneInfo is the static info of the single zone the input affects. */
struct FWaterDisplacementInputDispatchData : FWaterInputDispatchData
{
	using FStageType = FWaterStageDisplacement;

	FWaterDisplacementInputDispatchData(const FWaterInputGenerateData& InGenerateData, const FWaterZoneStaticInfo& InZoneInfo, const FWaterGlobalStaticInfo& InGlobalInfo, int32 InZoneIndex, FWaterFFTCache& InFFTCache);

	const FWaterInputGenerateData& GenerateData;
	// Static water info of the input's zone; not ready (null texture) while that zone streams in.
	const FWaterZoneStaticInfo& ZoneInfo;
	// Water time, shared by all zones.
	const FWaterGlobalStaticInfo& GlobalInfo;
	int32 ZoneIndex = INDEX_NONE;
	FWaterFFTCache& FFTCache;
};

/** Explicitly configured displacement stage; graph-owned working state is isolated per generating family. */
class FWaterStageDisplacement final : public TWaterRenderStage<FWaterStageDisplacement>
{
public:
	WATER_API static const FWaterStageType& StaticType();
	static constexpr int32 Order = WaterStageOrder::Displacement;

	FWaterStageDisplacement();
	virtual ~FWaterStageDisplacement() override;

	void RequestInputPageCounts_RT() { bDumpInputPages = true; }

	/** Queue the current family's observer data and atlas sizing, or release the atlases when generation is disabled. */
	virtual void Update_GameThread(const FWaterStageUpdateContext& Context) override;

	static constexpr uint32 InlineInputCapacity = 32;

	/** Cached culling data, refreshed when input membership, bounds or zones change. Owns no proxies or graph resources. */
	class FInputList
	{
	public:
		/** Inputs without a valid zone (negative, or at least WATER_MAX_ZONES) are dropped: they are neither culled nor generated. */
		void Initialize(TConstArrayView<const FWaterInputProxy*> InInputs);
		FBox GetBounds() const;

		/** Union of each zone's input bounds, one entry per zone holding inputs, in ascending zone index. */
		TConstArrayView<FWaterZoneCullBounds> GetZoneBounds() const { return ZoneBounds; }

	private:
		friend class FWaterStageDisplacement;
		TArray<const FWaterInputProxy*> Inputs;
		TArray<FWaterZoneCullBounds> ZoneBounds;
	};

	/** Apply the caller's atlas configuration on the render thread before preparing its view family. */
	void UpdateViewData_RenderThread(const FWaterDisplacementViewData& ViewData, TConstArrayView<FWaterAtlasViewParams> ViewParams);
	void RegisterPageRequestor_RenderThread(IWaterDataAtlasPageRequestor* Requestor);
	void UnregisterPageRequestor_RenderThread(IWaterDataAtlasPageRequestor* Requestor);

	FWaterDataAtlas* GetDisplacementAtlas() const { return DisplacementAtlas.Get(); }
	FWaterDataAtlas* GetNormalsAtlas() const { return NormalsAtlas.Get(); }
	const WaterAtlasLayout::FWaterAtlasSettings& GetFrameSettings() const { return FrameSettings; }

	virtual void Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context) override;
	virtual void Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility) override;

	/** Current family's atlas allocation, or null. Contents are generated by Render_RenderThread; borrow only during the hook. */
	const FWaterDataAtlasData* GetDisplacementData() const;

	/** Assign consecutive, non-overlapping batches while preserving compositing order.
	 *  Inputs of different zones never share atlas pages, so they never conflict; within a zone, XY overlap orders them. */
	static void AssignOverlapBatches(TConstArrayView<const FWaterInputProxy*> InInputs, TArray<int32, TInlineAllocator<InlineInputCapacity>>& OutBatchIndices);

private:
	friend class FWaterDisplacementZoneSettingsTest;

	/** Match the finest registered water mesh and reuse the world's overlap count until a zone changes. */
	FWaterDisplacementZoneSettings GetZoneSettings_GameThread(UWorld* World);

	struct FZoneOverlapCache;

	/** The game-thread delegate holds a weak reference so the render thread can release the stage safely. */
	TSharedPtr<FZoneOverlapCache, ESPMode::ThreadSafe> ZoneOverlapCache;

	struct FInputPageReadback;
	TArray<TUniquePtr<FInputPageReadback>> InputPageReadbacks;
	bool bDumpInputPages = false;

	struct FFrame
	{
		explicit FFrame(const FWaterGenerationContext& Context) : FFTCache(Context.GetFFTCache()), TimingCollector(Context.GetTimingCollector()) {}

		/** Orchestrate this family: populate view and query pages, generate both atlases, then queue readbacks. */
		void Render_RT(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility);

		/** Populate displacement pages for one view's visible zones and record its CPU input-culling bounds. */
		void PopulateDisplacementPagesForView_RT(FRDGBuilder& GraphBuilder, const FWaterZoneViewVisibility& Visibility, const FWaterDataAtlasData& ShapeAtlasData);

		/** Populate normals pages across all views, culling against generated displacement in zones with surviving inputs. */
		void PopulateNormalsPages_RT(FRDGBuilder& GraphBuilder, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility, const FWaterDataAtlasData& ShapeAtlasData, const FWaterStaticInfoData& StaticInfo);

		// Per-zone input cull run for one page kind: per-zone indirect args, then one indirect dispatch per zone with visible inputs.
		void AddZoneInputCullPasses(FRDGBuilder& InGraphBuilder, FWaterInputGenerateData& InGenerateData, const FWaterStaticInfoData& InWaterStaticInfo, TConstArrayView<const FWaterInputProxy*> InVisibleInputs, FGlobalShaderMap* InShaderMap, EWaterPageKind InPageKindFilter);

		/** Indices into the supplied input list and corresponding distance-fade weights for inputs surviving CPU culling. */
		struct FCullResults
		{
			TArray<int32, TInlineAllocator<InlineInputCapacity>> VisibleInputIndices;
			TArray<float, TInlineAllocator<InlineInputCapacity>> Weights;
		};

		// Retained between shape and normals phases so each view keeps its own culling, weights and dispatch resources.
		struct FPreparedView
		{
			const FWaterZoneViewVisibility* Visibility = nullptr;
			FWaterInputsCullData CullData;
			FCullResults CullResults;
			FWaterInputGenerateData GenerateData;
			TArray<const FWaterInputProxy*, TInlineAllocator<InlineInputCapacity>> VisibleInputs;
			TArray<int32, TInlineAllocator<InlineInputCapacity>> BatchIndices;
			TArray<int32, TInlineAllocator<4>> VisibleZoneIndices;
		};

		/** Cull inputs and prepare per-view dispatch resources for both generation phases. */
		void PrepareInputs_RT(FRDGBuilder& GraphBuilder, FPreparedView& PreparedView, const FWaterStaticInfoData& StaticInfo, const FInputList& InputList);

		/** Generate one atlas for this view after all views' pages in that atlas have been allocated and cleared. */
		void GeneratePhase_RT(FRDGBuilder& GraphBuilder, FPreparedView& PreparedView, const FWaterStaticInfoData& StaticInfo, EWaterPageKind PageKind);

		/** Select inputs that can contribute to view or query pages, applying distance fades and conservative bounds tests. */
		void CullInputs(const FInputList& InputList, const FWaterInputsCullData& InCullData, uint32 OwnerViewKey, FCullResults& OutResults) const;

		// Atlas storage belongs to the displacement stage; borrowed only while generating this family.
		FWaterDataAtlas* DisplacementAtlas = nullptr;
		FWaterDataAtlas* NormalsAtlas = nullptr;
		FRDGBufferRef NormalsDispatchArgs = nullptr;
		FWaterInputsCullData InputsCullData;

		// Input-bearing zones and the zones surviving CPU input culling for the deferred normals pass.
		TArray<FWaterZoneCullBounds, TInlineAllocator<4>> CullZones;
		TArray<int32, TInlineAllocator<4>> VisibleZoneIndices;

		FWaterFFTCache& FFTCache;
		TSharedPtr<FWaterProfilingCollector> TimingCollector;
		TArray<TUniquePtr<FInputPageReadback>>* RequestedReadbacks = nullptr;
	};

	TUniquePtr<FWaterDataAtlas> DisplacementAtlas;
	TUniquePtr<FWaterDataAtlas> NormalsAtlas;

	// Registered independently of atlas residence; callers unregister before deleting requestors.
	TArray<IWaterDataAtlasPageRequestor*> PageRequestors;

	// Latched during preparation, then consumed by this family's binding calculations.
	WaterAtlasLayout::FWaterAtlasSettings FrameSettings;
};
