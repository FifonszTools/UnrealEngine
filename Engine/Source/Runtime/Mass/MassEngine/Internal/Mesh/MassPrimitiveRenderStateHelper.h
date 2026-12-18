// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MassRenderStateHelper.h"

#include "Components/ComponentInterfaces.h"
#include "Components/SceneComponent.h"
#include "Elements/Framework/TypedElementHandle.h"
#include "Engine/EngineTypes.h"
#include "HitProxies.h"
#include "Math/Transform.h"
#include "PipelineStateCache.h"
#include "PrimitiveSceneDesc.h"
#include "PrimitiveSceneInfoData.h"
#include "PSOPrecacheValidation.h"
#include "SceneTypes.h"
#include "Streaming/RenderAssetOwnerStreamingState.h"

struct FPrimitiveSceneProxyDesc;
struct FPrimitiveSceneDesc;
struct FMassEntityView;
struct FMassRenderPrimitiveFragment;
class URuntimeVirtualTexture;
enum EShaderPlatform : uint16;

#define UE_API MASSENGINE_API

/** Where a primitive is rendered. */
struct FMassPrimitiveRenderPose
{
	/** The world transform the primitive renders at. */
	FTransform Transform;

	/**
	 * Whether the entity is presented at a render-only pose: it carries a render offset or a mesh render transform override.
	 * UpdateTransform snaps a move published with it instead of blending it.
	 */
	bool bRenderOnly = false;
};

/**
 * Helper to handle all the communication to the renderer from Mass for all type of primitives.
 *
 * Implements the FMassRenderStateHelper operations over an FPrimitiveSceneProxy: the proxy creation state machine, PSO precaching,
 * the entity hit proxy and the in-place transform, selection and level-editing updates are shared by every primitive kind.
 * A kind supplies the desc, the proxy construction and RefreshFromFragments,
 * which re-derives the desc from the kind's authored fragments.
 */
struct FMassPrimitiveRenderStateHelper : FMassRenderStateHelper, IPrimitiveComponent
{
public:
	using Super = FMassRenderStateHelper;

	UE_API FMassPrimitiveRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment);
	UE_API virtual ~FMassPrimitiveRenderStateHelper() override;

	bool IsFirstPersonRelevant() const;

	FPrimitiveComponentId GetPrimitiveSceneId() const override;
	virtual UObject const* AdditionalStatObject() const
	{
		return nullptr;
	}

	UE_API FMatrix GetRenderMatrix() const;

	// Used by FStaticMeshComponentHelper/FInstancedStaticMeshComponentHelper
	FTransform GetComponentTransform() const
	{
		return GetTransform();
	}

	/** The bounds, visibility and custom data the primitive publishes on the entity. */
	UE_API const FMassRenderPrimitiveFragment& GetRenderPrimitiveFragment() const;
	UE_API FMassRenderPrimitiveFragment& GetMutableRenderPrimitiveFragment();

#if WITH_EDITOR
	UE_API virtual void NotifyRenderStateChanged();
	void UpdateSelection();
	void UpdateLevelInstanceEditingState();
	/** Whether the entity's publisher hid this primitive in the editor, read from FMassEditorVisualizationFragment. */
	UE_API bool IsHiddenInEditor() const;
#endif // WITH_EDITOR
	bool IsDrawnInGame() const;
	bool CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority NewPSOPrecachePriority = EPSOPrecachePriority::High);
	bool IsPSOPrecaching() const;
	/**
	 * Re-arms PSO precaching after a change that alters the collected PSOs
	 * (mesh, materials, or visual flags feeding the precache params).
	 * Clears the latch MarkPrecachePSOsRequired sets, so the next create pass collects and precaches again.
	 */
	UE_API virtual void InvalidatePSOPrecache();
	UE_API virtual void MarkPrecachePSOsRequired();
	void SetCollisionEnabled(bool bInCollisionEnabled);
	UE_API virtual void UpdateVisibility();
	/** Publishes RenderPose and the bounds of RenderPrimitiveFragment to the live render state. */
	void UpdateTransform(const FMassPrimitiveRenderPose& RenderPose, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment);
	UE_API bool IsRenderStateDelayed() const;

	EComponentMobility::Type GetMobility() const;

	//~ Begin FMassRenderStateHelper interface
	/** The entry point taking a removal batch, which the IPrimitiveComponent overload below would otherwise hide. */
	using FMassRenderStateHelper::DestroyRenderState;

	/**
	 * Detaches from the render asset streamer.
	 * The streamer keeps the primitive across proxy rebuilds, as it keeps a component across render state recreation.
	 */
	UE_API virtual void OnReleased() override;

	/**
	 * FMassSceneProxyCreatedTag, the primitive kinds' tag.
	 * A primitive kind that must be gated apart from the meshes overrides it.
	 */
	UE_API virtual TNotNull<const UScriptStruct*> GetSceneProxyCreatedTagType() const override;
	//~ End FMassRenderStateHelper interface

	//~ Begin IPrimitiveComponent interface
	UE_API virtual bool IsRenderStateDirty() const override;
	UE_API virtual bool IsRenderStateCreated() const override;
	UE_API virtual bool ShouldCreateRenderState() const override;
	UE_API virtual bool IsRegistered() const override;
	UE_API virtual bool IsUnreachable() const override;
	UE_API virtual bool IsStaticMobility() const override;
	UE_API virtual bool IsMipStreamingForced() const override;
	UE_API virtual UWorld* GetWorld() const override;
	UE_API virtual FSceneInterface* GetScene() const override;
	UE_API virtual FPrimitiveSceneProxy* GetSceneProxy() const override;

	/** The IPrimitiveComponent form of InvalidateRenderState, with no removal batch. */
	UE_API virtual void MarkRenderStateDirty() override;

	/**
	 * The engine's entry, reached outside the destroy pass by sweeps such as UStaticMesh::PreEditChange.
	 * Invalidates the render state when it is created or its creation was gated out.
	 * The passes then rebuild it from the asset as it stands, or run the gate again, whether or not the sweep recreates it.
	 */
	UE_API virtual void DestroyRenderState() override;

	/**
	 * The creation, reached from the create pass and from engine sweeps
	 * such as FStaticMeshComponentRecreateRenderStateContext on a mesh reimport.
	 * The created tag is the create pass's to add, once it finds the proxy in place.
	 */
	UE_API virtual void CreateRenderState(FRegisterComponentContext* Context) override;
	UE_API virtual FString GetName() const override;
	UE_API virtual FString GetFullName() const override;
	UE_API virtual FTransform GetTransform() const final;
	/**
	 * The world bounds last published to the scene, as the component path returns its cached bounds.
	 * The render asset streamer reads them from its async refresh task, so they must not resolve through the entity manager.
	 * Empty until the first proxy creation publishes them.
	 */
	UE_API virtual const FBoxSphereBounds& GetBounds() const override;
	UE_API virtual float GetLastRenderTimeOnScreen() const override;
	UE_API virtual void GetPrimitiveStats(FPrimitiveStats& PrimitiveStats) const override;
	UE_API virtual UObject* GetUObject() override;
	UE_API virtual const UObject* GetUObject() const override;
	UE_API virtual void PrecachePSOs() override;
	UE_API virtual UObject* GetOwner() const override;
	UE_API virtual FString GetOwnerName() const override;
	UE_API virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
	UE_API virtual FRenderAssetOwnerStreamingState& GetStreamingState() const override;
	UE_API virtual ULevel* GetComponentLevel() const override;
	UE_API virtual IPrimitiveComponent* GetLODParentPrimitive() const override;
	UE_API virtual float GetMinDrawDistance() const override;
	UE_API virtual float GetStreamingScale() const override;
	UE_API virtual void OnRenderAssetFirstLodChange(const UStreamableRenderAsset* RenderAsset, int32 FirstLodIndex) override;
	UE_API virtual UStreamableRenderAsset* GetStreamableNaniteAsset() const override;
	UE_API virtual void GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const override;
#if WITH_EDITOR
	UE_API virtual HHitProxy* CreateMeshHitProxy(int32 SectionIndex, int32 MaterialIndex) override;
#endif // WITH_EDITOR
	UE_API virtual HHitProxy* CreatePrimitiveHitProxies(TArray<TRefCountPtr<HHitProxy> >& OutHitProxies) override;
	//~ End IPrimitiveComponent interface

	//~ Begin Materials
	virtual UMaterialInterface* GetMaterial(int32 ElementIndex) const = 0;
	virtual int32 GetNumMaterials() const = 0;
	UE_API FPrimitiveMaterialPropertyDescriptor GetUsedMaterialPropertyDesc(EShaderPlatform InShaderPlatform) const;
	//~ End Materials

protected:
	/**
	 * Re-derives the desc, and the bounds where the kind computes them, from the entity's authored fragments for Changes.
	 * Called by ApplyChangesInPlace before anything is pushed to the proxy,
	 * so both the in-place updates and a rebuild read a current desc.
	 * Reads the entity's fragments: the derived fragments the kind's setup added
	 * are present by the time a signal reaches the entity.
	 * RenderTransform is the transform of GetRenderPose for EntityView.
	 * RenderPrimitiveFragment is GetMutableRenderPrimitiveFragment for EntityView.
	 */
	virtual void RefreshFromFragments(EMassRenderStateChange Changes, const FMassEntityView& EntityView, const FTransform& RenderTransform
		, FMassRenderPrimitiveFragment& RenderPrimitiveFragment) = 0;

	/**
	 * The pose the primitive renders at, read through EntityView: its world transform and whether it is a render-only pose.
	 * GetTransform answers the transform for the helper's own entity.
	 */
	UE_API virtual FMassPrimitiveRenderPose GetRenderPose(const FMassEntityView& EntityView) const;

	/** GetMutableRenderPrimitiveFragment read through EntityView, for a caller that already resolved the entity. */
	UE_API FMassRenderPrimitiveFragment& GetMutableRenderPrimitiveFragment(const FMassEntityView& EntityView);

	//~ Begin FMassRenderStateHelper interface
	/**
	 * Waits out a delayed PSO precache: Pending while it runs, and the delayed state reset once it is over.
	 * A kind that can run out of things to draw overrides it to answer NothingToPresent first.
	 */
	UE_API virtual EMassRenderStatePreCreateResult PreCreateRenderState() override;

	/** Remembers the entity is tagged without render state, so an invalidation runs the gate again. */
	UE_API virtual void OnCreateGatedOut() override;

	/**
	 * Clears the gated-out and rebuild-pending states, then hands over to CreatePrimitiveRenderState.
	 * Final so a kind replacing the creation cannot skip the clearing: past the gate, neither state holds.
	 */
	UE_API virtual EMassRenderStateCreateResult CreateRenderStateAfterGate(FMassCreateRenderStateContext& Context) final override;

	/**
	 * RefreshFromFragments for the kind, then the in-place updates the live proxy takes:
	 * transform, and in the editor selection and level-editing state.
	 * Any other handled change moved fields the proxy copied at construction,
	 * so the PSO precache is re-armed and RebuildProxy returned.
	 * A creation delayed on PSO precaching is released with the re-arm, since it waited on the stale collect.
	 */
	UE_API virtual EMassRenderStateApplyResult ApplyChangesInPlace(EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context) override;

	/**
	 * Removes the proxy from the scene and resets the creation state, a delayed creation included.
	 * Also drops the gated-out state: a caller reaching a gated-out primitive clears the created tag, releases the helper, or destroys the entity.
	 * The other callers, the resets of a delayed creation for two, never reach a gated-out primitive.
	 */
	UE_API virtual void ReleaseRenderState(FMassDestroyRenderStateContext* Context) override;

	/**
	 * Refuses the invalidation without live or delayed render state or a gated-out creation, and while a rebuild is already pending.
	 * An invalidation also arrives from a PSO callback that may land after the entity died,
	 * and from inside the create pass, where a tag removal would cancel the tag the pass is adding.
	 * A gated-out primitive is invalidated without render state, so the next create pass runs ShouldCreateRenderState again.
	 */
	UE_API virtual bool PreInvalidateRenderState() override;

	/**
	 * Marks the rebuild pending and raises RenderStateDirty, so the dirty pass re-arms the PSO precache.
	 * The render state is gone within the calling frame by then.
	 * Deferring its destruction is not safe:
	 * dirty can mean the proxy's cached material state (e.g. the raw MaterialUB captured in its Nanite shading pipelines)
	 * already references a uniform buffer released by a shader recompile,
	 * and any dispatch before a deferred rebuild binds freed memory.
	 */
	UE_API virtual void PostInvalidateRenderState() override;
	//~ End FMassRenderStateHelper interface

	/**
	 * The creation, once the create rule found no render state, no precache to wait on, and a gate that passed.
	 * The gated-out and rebuild-pending states are already cleared.
	 * Precaches the PSOs and creates the proxy: Done once it exists, Pending otherwise, so the pass retries.
	 * A kind that prepares state the proxy build reads, or presents through something other than a proxy, overrides it.
	 */
	UE_API virtual EMassRenderStateCreateResult CreatePrimitiveRenderState(FMassCreateRenderStateContext& Context);

	UE_API virtual void InitializeSceneProxyDescDynamicProperties();
	UE_API virtual void ResetSceneProxyDescUnsupportedProperties();
	virtual FPrimitiveSceneProxyDesc& GetSceneProxyDesc() = 0;
	virtual const FPrimitiveSceneProxyDesc& GetSceneProxyDesc() const = 0;
	virtual FPrimitiveSceneProxy* CreateSceneProxy(EMassSceneProxyCreationError* OutError) = 0;
	UE_API FPrimitiveSceneDesc BuildSceneDesc();

	/** Source type of the helper's primitive state stream entity: its most derived class, so the entities of one helper type share their value
	 *  pages (see StateStreamSceneProxyUtils.h). */
	UE_API virtual int32 GetEntitySourceTypeId() const;

	/**
	 * The entity's current world bounds, read from its render primitive fragment.
	 * Game thread only.
	 */
	UE_API const FBoxSphereBounds& GetFragmentWorldBounds() const;

	/**
	 * The category the proxy reports to the mesh draw command stats.
	 * FMassPrimitiveRenderStateHelper unless a kind carries a category authored on the entity.
	 */
	UE_API virtual FName GetMeshDrawCommandStatsCategory() const;

	/**
	 * Lifetime of a primitive in the render asset streamer, and how it stays in sync with it.
	 *
	 *  Game thread (Mass processors, UEngine::Tick)        Render asset streamer
	 *  ============================================        ================================================
	 *  CREATE
	 *  TryCreateRenderState, proxy in the scene
	 *    NotifyStreamingPrimitiveUpdated ---------------->  NotifyPrimitiveUpdated_Concurrent: pending list
	 *      (kinds with HasStreamableRenderAssets only)
	 *
	 *  Streamer tick, inside UEngine::Tick, every frame
	 *    EnsureCompletion of the previous async task
	 *    IncrementalUpdate ------------------------------>  ParallelFor that blocks the game thread:
	 *                                                         GetStreamingRenderAssetInfo, which may read
	 *                                                         the entity manager, then pending -> attached
	 *    start the async task --------------------------->  RefreshFull on a worker reads only GetBounds
	 *                                                         (the published SceneDesc.Bounds), IsStaticMobility,
	 *                                                         GetStreamingScale and GetLastRenderTimeOnScreen
	 *
	 *  REBUILD (dirty pass RebuildProxy, InvalidateRenderState)
	 *    DestroyRenderState ----------------------------->  stays attached, as a component does
	 *    TryCreateRenderState, notify again ------------->  re-read from the pending list
	 *
	 *  RELEASE (destroy observer, frame N)
	 *    DestroyRenderState, ReleaseRenderStateHelper
	 *      OnReleased, NotifyPrimitiveDetached ---------->  references nulled, removal deferred:
	 *                                                         the running async task may still hold the pointer
	 *    FMassRenderStateHelperReleaseQueue: batch stamped N
	 *        |
	 *  Streamer tick of frame N+1 at the latest --------->  that async task is complete
	 *        |   (a release before tick N is synced at tick N, one after it at tick N+1)
	 *  FCoreDelegates::OnEndFrame of frame N+1: batch -> BeginCleanup
	 *        |
	 *  Render thread drained: helper deleted on the game thread
	 *
	 *  An exiting engine or a commandlet broadcasts no further OnEndFrame, so its batches go straight to BeginCleanup.
	 */

	/** Whether the kind reports render assets through GetStreamingRenderAssetInfo, which gates its registration with the streamer. */
	UE_API virtual bool HasStreamableRenderAssets() const;

	/**
	 * Hands the primitive to the render asset streamer, which attaches it as dynamic on its next update.
	 * Called once the proxy is in the scene, as the component path does on render state creation.
	 */
	void NotifyStreamingPrimitiveUpdated() const;

	/**
	 * Detaches the primitive from the render asset streamer, which holds a raw pointer to it.
	 * Game thread only.
	 */
	void DetachFromStreamingManager();

	enum class EProxyCreationState : uint8
	{
		None, // Constructed/Initialized
		Creating, // Actively creating the proxy
		Created, // Proxy is now created
		Delayed // Proxy creation delayed (used when PSO precaching is not ready when creating proxy)
	};

	EProxyCreationState ProxyState = EProxyCreationState::None;
	bool bRenderStateDirty = false;

	/**
	 * Set when the create pass tagged the entity without a proxy because ShouldCreateRenderState refused it, so an invalidation re-runs the gate.
	 * Cleared by ReleaseRenderState, and by a create pass that gets past the gate.
	 */
	bool bCreateGatedOut = false;

	/**
	 * Whether the last transform CreateRenderState or UpdateTransform published was a render-only pose:
	 * the return to the simulated transform once it is cleared snaps too.
	 */
	bool bPoseOverridden = false;

private:
	bool UsePSOPrecacheFallbackMaterial() const;

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
public:
	UE_API virtual void OnPrecacheFinished(int32 JobSetThatJustCompleted);

protected:
	void RequestRecreateRenderStateWhenPSOPrecacheFinished(const FGraphEventArray& PSOPrecacheCompileEvents);
	void SetupPrecachePSOParams(FPSOPrecacheParams& Params);
	virtual void CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams) {}

	// Game-thread-only state: every writer (the create pass, the completion continuation, the invalidate)
	// runs on the game thread, which is what makes the plain int and the request array safe beside their atomic siblings.
	// Cached array of material PSO requests which can be used to boost the priority
	TArray<FMaterialPSOPrecacheRequestID> MaterialPSOPrecacheRequestIDs;
	// Atomic int used to track the last PSO precache events
	std::atomic<int> LatestPSOPrecacheJobSetCompleted = 0;
	int32 LatestPSOPrecacheJobSet = 0;
	// Helper flag to check if PSOs have been precached already
	std::atomic<bool> bPSOPrecacheCalled = false;
	std::atomic<bool> bPSOPrecacheRequired = false;
	// PSOs requested priority
	std::atomic<EPSOPrecachePriority> PSOPrecacheRequestPriority = EPSOPrecachePriority::Medium;
	static_assert((int)EPSOPrecachePriority::Highest < 1 << 2);
#endif

protected:
	// Copied data from fragment as scene proxy descriptors take a view on this array
	FCustomPrimitiveData CustomPrimitiveData;

	// The virtual textures of the fragment, resolved at each proxy build for the scene proxy descriptor to view.
	// A collected one is left out, so a primitive whose textures are all collected no longer asks for a virtual texture pass.
	// Not dereferenced after the build: an entry can be collected later.
	TArray<URuntimeVirtualTexture*> ResolvedRuntimeVirtualTextures;

	// Runtime data
	FPrimitiveSceneDesc SceneDesc;
	FPrimitiveSceneInfoData PrimitiveSceneData{};

	/** Attachment state with the render asset streamer. */
	mutable FRenderAssetOwnerStreamingState StreamingState;
};

#undef UE_API
