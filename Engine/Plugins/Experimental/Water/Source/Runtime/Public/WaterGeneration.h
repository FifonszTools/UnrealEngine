// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ConvexVolume.h"
#include "CoreGlobals.h"
#include "CoreTypes.h"
#include "RenderGraphFwd.h"
#include "WaterStageType.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Inputs/WaterInputRegistration.h"
#include "Math/Vector4.h"
#include "Misc/AssertionMacros.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

class FSceneInterface;
class FSceneViewFamily;
class UWorld;
class FSceneView;
class FWaterFFTCache;
class FWaterProfilingCollector;
class FWaterInputProxy;
class FWaterInputsProxy;
class FWaterSceneExtension;
class IWaterRenderStage;
class FWaterSceneParameters;
struct FWaterStaticInfoData;
struct FWaterAtlasViewParams;

/** Identifies one registration request, independently of its stage type. Default construction produces an invalid handle. */
class FWaterStageRegistrationHandle
{
public:
	FWaterStageRegistrationHandle() = default;

	/** A valid token does not imply that registration was accepted or that the stage is still registered. */
	bool IsValid() const { return Id != 0; }

	bool operator==(const FWaterStageRegistrationHandle& Other) const = default;

private:
	friend class FWaterRenderStageRegistry;

	explicit FWaterStageRegistrationHandle(uint64 InId) : Id(InId) {}

	/** Unique registration request ID; zero denotes an invalid handle. */
	uint64 Id = 0;
};


namespace WaterStageOrder
{
	// Lower orders run first; values do not identify stage types.
	inline constexpr int32 Heightfield = 500;
	inline constexpr int32 Displacement = 1000;
	inline constexpr int32 Foam = 2000;
}

/** Per-view zone visibility supplied by renderer integrations. */
struct FWaterZoneViewVisibility
{
	const FSceneView* View = nullptr;
	FConvexVolume Frustum;
	TArray<int32, TInlineAllocator<4>> ZoneIndices;
};

/** Borrowed data for one generating view family. Stages must not retain this context or its graph resources. */
class FWaterGenerationContext
{
public:
	WATER_API ~FWaterGenerationContext();
	FWaterGenerationContext(const FWaterGenerationContext&) = delete;
	FWaterGenerationContext& operator=(const FWaterGenerationContext&) = delete;

	/** Persistent cameras driving this family; reader-only views are excluded. */
	TConstArrayView<const FSceneView*> GetWriterViews() const { return WriterViews; }

	/** Water time snapshotted on the game thread before this family. */
	WATER_API float GetTime() const;

	/** Observer parameters in GetWriterViews() order, including each view's zone and water height. */
	TConstArrayView<FWaterAtlasViewParams> GetViewParams() const { return ViewParams; }

	/** Static zone data borrowed for this hook; supplied by the caller. */
	const FWaterStaticInfoData& GetStaticInfo() const { return StaticInfo; }

	/** Read-only access to the input manager and its cached displacement bounds. */
	TSharedPtr<const FWaterInputsProxy> GetInputsProxy() const { return Inputs; }

	/** Wave textures shared by the displacement and foam stages during generation. */
	FWaterFFTCache& GetFFTCache() const { return FFTCache; }
	const TSharedPtr<FWaterProfilingCollector>& GetTimingCollector() const;

	/** Preparation only, after updating registered inputs' bounds or zones. */
	WATER_API void RefreshInputBounds() const;

	/** Borrow inputs in compositing order. During preparation, reacquire after registration changes; during generation, valid until the hook ends. */
	template <typename StageType>
	TConstArrayView<const FWaterInputProxy*> GetInputs() const { return GetInputsByType(GetWaterStageTypeId<StageType>()); }

	/** Preparation only. Retain the token while the input should participate; generation rejects new registrations. */
	[[nodiscard]] WATER_API FWaterInputHandle RegisterInput(TSharedRef<FWaterInputProxy> Input) const;

	/** Borrow the exact registered stage type during this hook; null when absent. */
	template <typename StageType>
	StageType* FindStage() const { return static_cast<StageType*>(FindStageByType(GetWaterStageTypeId<StageType>())); }

private:
	friend class FWaterSceneExtension;
	friend class FWaterGenerationContextTest;
	friend class FWaterWaveFoamTest;
	enum class EPhase : uint8 { Prepare, Generate };

	WATER_API IWaterRenderStage* FindStageByType(FWaterStageTypeId StageType) const;
	WATER_API TConstArrayView<const FWaterInputProxy*> GetInputsByType(FWaterStageTypeId StageType) const;

	FWaterGenerationContext(TConstArrayView<const FSceneView*> InWriterViews, const FWaterStaticInfoData& InStaticInfo, TConstArrayView<FWaterAtlasViewParams> InViewParams,
		TSharedPtr<FWaterInputsProxy> InInputs, FWaterFFTCache& InFFTCache, FWaterSceneExtension& InScene, EPhase InPhase);

	/** Borrowed from this family's renderer. */
	TConstArrayView<const FSceneView*> WriterViews;

	/** Parameters parallel to WriterViews, borrowed for this hook. */
	TConstArrayView<FWaterAtlasViewParams> ViewParams;

	/** Zone resources and water time borrowed for this hook. */
	const FWaterStaticInfoData& StaticInfo;

	/** Retains the input manager while its lists are consumed. */
	TSharedPtr<FWaterInputsProxy> Inputs;

	FWaterFFTCache& FFTCache;

	/** Scene owner used for stage lookup. */
	FWaterSceneExtension& Scene;

	/** Preparation permits registration; generation freezes borrowed input lists. */
	const EPhase Phase;
};

/** Borrowed game-thread inputs. Only valid during Update_GameThread; copy values needed by queued render work. */
struct FWaterStageUpdateContext
{
	UWorld* World = nullptr;
	FSceneInterface* Scene = nullptr;
	const FSceneViewFamily& ViewFamily;

	/** Only writer families can resize the atlas. Readers need the pages from the last writer. */
	bool bHasAtlasWriters = false;
};

/** One step in water generation, such as displacement or foam, that prepares resources and generates output for rendering.
 *  The registry keeps stages in GetOrder() order; the water renderer calls their game-thread and render-thread methods. */
class IWaterRenderStage
{
public:
	virtual ~IWaterRenderStage() = default;
	virtual FWaterStageTypeId GetTypeId() const = 0;
	virtual int32 GetOrder() const = 0;

	/** Gather inputs before this family's render commands. Only access game-thread state; queue value snapshots for render-thread state.
	 *  Context references must not escape this call.
	 *  Do not register or unregister stages from this hook. */
	virtual void Update_GameThread(const FWaterStageUpdateContext& Context) {}

	/** Select output resources and transforms before bindings are built. Also runs without an atlas so stages can release dependent resources.
	 *  View uniform buffers and generated displacement data are not available yet. */
	virtual void Prepare_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context) {}

	/** Fill this stage's per-view slots after preparation, also for reader-only families. ZoneIndex is the view's default zone, or INDEX_NONE.
	 *  Slots are initialized by the renderer; overwrite only this stage's fields, including disabled values. Do not retain the view or output. */
	virtual void BindView_RenderThread(const FSceneView& View, int32 ZoneIndex, TArrayView<FVector4f> OutViewSlots) const {}

	/** Fill this stage's scene resource bindings after preparation, also for reader-only families. Defaults are already bound.
	 *  Register resources with GraphBuilder so RDG tracks subsequent scene reads. Do not retain OutParameters. */
	virtual void BindScene_RenderThread(FRDGBuilder& GraphBuilder, FWaterSceneParameters& OutParameters) const {}

	/** Generate the prepared output after view initialization. Context and zone visibility are borrowed only for this call. */
	virtual void Render_RenderThread(FRDGBuilder& GraphBuilder, const FWaterGenerationContext& Context, TConstArrayView<FWaterZoneViewVisibility> ZoneViewVisibility) = 0;

private:
	template <typename StageType> friend class TWaterRenderStage;
	IWaterRenderStage() = default;
};

/** Binds a concrete final stage to its own type descriptor and class-defined order. */
template <typename StageType>
class TWaterRenderStage : public IWaterRenderStage
{
public:
	virtual FWaterStageTypeId GetTypeId() const override final { return GetWaterStageTypeId<StageType>(); }
	virtual int32 GetOrder() const override final { return StageType::Order; }

protected:
	/** Allow intermediate stage bases while retaining the concrete StageType identity. */
	TWaterRenderStage() = default;
};

namespace WaterGeneration
{
	namespace Private
	{
		WATER_API FWaterStageRegistrationHandle RegisterStageInstance(FSceneInterface& Scene, TUniquePtr<IWaterRenderStage> Stage);
	}

	/** Call on the game thread while Scene is alive. Transfers ownership; the stage joins GT update dispatch immediately and RT registration is queued.
	 *  Registration does not schedule frame work. Renderer integration supplies update calls and render-thread hook dispatch.
	 *  Stages are ordered by their class-defined order, preserving registration order for ties.
	 *  Stage types must be unique per scene; duplicates ensure and are rejected. The handle identifies the request, not successful registration.
	 *  Unregistering a rejected request is harmless. Stage state must be safe to use and destroy on the render thread. */
	template <typename StageType, typename... ArgTypes>
	[[nodiscard]] FWaterStageRegistrationHandle RegisterStage(FSceneInterface& Scene, ArgTypes&&... Args)
	{
		check(IsInGameThread());
		static_assert(std::is_base_of_v<TWaterRenderStage<StageType>, StageType> && std::is_final_v<StageType>);
		return Private::RegisterStageInstance(Scene, MakeUnique<StageType>(Forward<ArgTypes>(Args)...));
	}

	/** Call on the game thread. Stops game-thread updates immediately and queues RT removal after earlier rendering work.
	 *  The stage stays owned until removal. Independently owned state requires a render fence before destruction.
	 *  Call before Scene is destroyed; GPU resource lifetime must also cover passes already enqueued by the stage. */
	WATER_API void UnregisterStage(FSceneInterface& Scene, FWaterStageRegistrationHandle Handle);
}
