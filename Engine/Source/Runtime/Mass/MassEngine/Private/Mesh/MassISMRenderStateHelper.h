// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "MassStaticMeshRenderStateHelper.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "InstanceDataSceneProxy.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/Element.h"
#include "Mesh/MassEngineDynamicISMGroupUtils.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/UniquePtr.h"

class FInstanceDataManager;
struct FInstancedStaticMeshRandomSeed;
struct FMassEntityManager;
struct FMassRenderISMFragment;

namespace UE::MassEngine::Mesh
{

	/**
	 * Chunk memory size of the archetypes holding ISM group entities.
	 * A group entity stands for a whole instance batch, so its archetype holds tens of entities where an instance archetype holds thousands.
	 * Entities land in a chunk only when their shared fragment values match, so every distinct value set costs at least one chunk.
	 */
	constexpr int32 ISMGroupArchetypeChunkMemorySize = 8 * 1024;

	/** Optional fragment variants for an ISM group archetype; bit values index the debug-name table. */
	enum class EISMGroupArchetypeFlags : uint8
	{
		None = 0,
		MaterialOverrides = 1 << 0,
		EditorMesh = 1 << 1,
		Transform = 1 << 2,
	};
	ENUM_CLASS_FLAGS(EISMGroupArchetypeFlags);

	/** The composition of an ISM group entity for the requested variant flags. */
	FMassElementBitSet MakeISMGroupComposition(EISMGroupArchetypeFlags Flags);

	/**
	 * The archetype of the ISM group entities of the given variant, created on first use.
	 * FMassEntityManager::CreateArchetype is find-or-add on the composition and only warns on a chunk size mismatch,
	 * so every producer of group entities goes through here to get the same archetype with the same chunk size.
	 */
	FMassArchetypeHandle CreateISMGroupArchetype(FMassEntityManager& EntityManager, EISMGroupArchetypeFlags Flags);
}

/**
 * Subclass of FInstanceDataSceneProxy that exposes the protected InstanceSceneDataBuffers member,
 * so the Mass ISM dirty path can mutate it in place via BeginWriteAccess/EndWriteAccess instead of tearing down the whole SceneProxy on every transform change.
 * Mirrors the access pattern that UInstancedStaticMeshComponent uses via FISMCInstanceDataSceneProxy::Update.
 */
class FMassMutableInstanceDataSceneProxy : public FInstanceDataSceneProxy
{
public:
	using Super = FInstanceDataSceneProxy;

	FMassMutableInstanceDataSceneProxy() = default;

	explicit FMassMutableInstanceDataSceneProxy(FInstanceSceneDataBuffers&& InBuffers)
		: Super(MoveTemp(InBuffers))
	{}

	/**
	 * Non-const accessor for the protected base-class buffer.
	 * On the base FMassMutableInstanceDataSceneProxy (SlotBacked groups), FMassISMRenderStateHelper reopens the buffer via
	 * BeginWriteAccess on the render thread after publish (UpdateInstances via ENQUEUE_RENDER_COMMAND), keeping
	 * GetUpdateTaskInfo() null so the caller self-synchronizes.
	 * Subclass FMassAsyncInstanceDataSceneProxy overrides GetUpdateTaskInfo() to return non-null and mutates this buffer
	 * from async worker tasks dispatched through FInstanceDataHelpers::DispatchInstanceDataUpdateTask.
	 *
	 * GetInstanceIdIndexMap stays null on both classes, so nothing can resolve a stable FPrimitiveInstanceId through them
	 * (SlotBacked addresses instances by tombstoned PerInstanceSMData slot ordinals; DynamicDense replaces all instances densely).
	 */
	FInstanceSceneDataBuffers& GetMutableInstanceSceneDataBuffers()
	{
		return InstanceSceneDataBuffers;
	}
};

/**
 * Async-updatable subclass of FMassMutableInstanceDataSceneProxy used only by DynamicDense groups.
 * Keeps SlotBacked groups on the synchronous FMassMutableInstanceDataSceneProxy whose GetUpdateTaskInfo stays null.
 */
class FMassAsyncInstanceDataSceneProxy final : public FMassMutableInstanceDataSceneProxy
{
public:
	using Super = FMassMutableInstanceDataSceneProxy;

	FMassAsyncInstanceDataSceneProxy() = default;

	explicit FMassAsyncInstanceDataSceneProxy(FInstanceSceneDataBuffers&& InBuffers)
		: Super(MoveTemp(InBuffers))
	{
	}

	// FInstanceDataHelpers::DispatchInstanceDataUpdateTask holds a strong TSharedPtr in both the render command and worker task,
	// so destruction runs after worker completion. Calling WaitForUpdateCompletion here deadlocks when the worker drops the last ref.
	virtual ~FMassAsyncInstanceDataSceneProxy() override = default;

	virtual FInstanceDataUpdateTaskInfo* GetUpdateTaskInfo() override
	{
		return &UpdateTaskInfo;
	}

	void InitializeSync();

	void BeginUpdateCounters()
	{
		DecStatCounters();
	}

	void EndUpdateCounters()
	{
		IncStatCounters();
	}

private:
	FInstanceDataUpdateTaskInfo UpdateTaskInfo;
};

/**
 * Shared base for all MassEngine ISM render-state helpers (SlotBacked, DynamicDense, DynamicManaged).
 * Owns ISM scene proxy desc access, Nanite/ISM proxy creation, PSO precaching, and render-state release cleanup.
 */
struct FMassISMRenderStateHelperBase : FMassBaseStaticMeshRenderStateHelper
{
public:
	using Super = FMassBaseStaticMeshRenderStateHelper;

	FMassISMRenderStateHelperBase(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager
		, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment
		, const FMassRenderISMFragment& RenderStaticMeshFragment);
	virtual ~FMassISMRenderStateHelperBase() override = default;

	/** Group mode handled by this helper subclass, used to validate helper downcasts. */
	virtual EMassISMGroupMode GetGroupMode() const = 0;

	/** Source type of the helper's primitive state stream entity. */
	virtual int32 GetEntitySourceTypeId() const override;

	//~ Begin FMassRenderStateHelper interface
	virtual EMassRenderStateChange GetHandledChanges() const override
	{
		return EMassRenderStateChange::Transform | EMassRenderStateChange::RenderStateDirty;
	}

	virtual void ReleaseRenderState(FMassDestroyRenderStateContext* Context) override;
	//~ End FMassRenderStateHelper interface

	//~ Begin FMassMeshRenderStateHelper interface
	virtual UMaterialInterface* GetOverlayMaterial() const override;
	//~ End FMassMeshRenderStateHelper interface

protected:
	//~ Begin FMassPrimitiveRenderStateHelper interface
	virtual FMassPrimitiveRenderPose GetRenderPose(const FMassEntityView& EntityView) const override;
	virtual EMassRenderStateCreateResult CreatePrimitiveRenderState(FMassCreateRenderStateContext& Context) override;
	virtual FPrimitiveSceneProxyDesc& GetSceneProxyDesc() override;
	virtual const FPrimitiveSceneProxyDesc& GetSceneProxyDesc() const override;
	virtual void ResetSceneProxyDescUnsupportedProperties() override;
	//~ End FMassPrimitiveRenderStateHelper interface

	//~ Begin FMassBaseStaticMeshRenderStateHelper interface
	virtual FStaticMeshSceneProxyDesc& GetStaticMeshSceneProxyDesc() override;
	virtual const FStaticMeshSceneProxyDesc& GetStaticMeshSceneProxyDesc() const override;
	virtual FPrimitiveSceneProxy* CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite) override;
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	virtual void CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams) override;
#endif
	//~ End FMassBaseStaticMeshRenderStateHelper interface

	/** Produces or reuses the FInstanceDataSceneProxy attached to the scene proxy desc during CreateStaticMeshSceneProxy. */
	virtual TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> PrepareInstanceDataSceneProxy() = 0;

	const FMassRenderISMFragment& GetRenderISMFragment() const;
	FMassRenderISMFragment& GetMutableRenderISMFragment();

	virtual void InitializeSceneProxyDescDynamicProperties() override;

	friend class FInstancedStaticMeshComponentHelper;
};

/**
 * Helper to handle all the communication to the renderer from Mass for a SlotBacked instanced static mesh group.
 */
struct FMassISMRenderStateHelper : FMassISMRenderStateHelperBase
{
public:
	using Super = FMassISMRenderStateHelperBase;

	FMassISMRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager
		, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment
		, const FMassRenderISMFragment& RenderStaticMeshFragment);
	virtual ~FMassISMRenderStateHelper() override = default;

	virtual EMassISMGroupMode GetGroupMode() const override
	{
		return EMassISMGroupMode::SlotBacked;
	}

	/**
	 * In-place refresh of the live SceneProxy's per-instance buffer from the current PerInstanceSMData (and, in editor builds, PerInstanceHitProxy) on FMassRenderISMFragment.
	 * Skips the destroy/recreate-the-proxy cycle that UMassDirtyRenderISMInstanceProcessor used to trigger on every TransformChanged signal -
	 * destroying and recreating produces a one-frame gap on the GPU that manifests as flicker, especially under render-thread queue pressure.
	 * Refreshes the whole group buffer, so callers are expected to batch to one call per group per pass.
	 * Does not recompute the group's bounds: callers that moved or removed instances must refresh those on the primitive fragment first.
	 * Caller is expected to be on the game thread.
	 * No-op if the SceneProxy or DataProxy haven't been created yet (let CreateRenderState bring them up first).
	 */
	void UpdateInstances();

protected:
	//~ Begin FMassPrimitiveRenderStateHelper interface
	/**
	 * A group move rebuilds the bounds and re-uploads the instance buffer.
	 * The slots are stored relative to the group, and the GPU buffer bakes the group's LocalToWorld into them.
	 * Everything else authored on a group arrives through its instances, via UMassDirtyRenderISMInstanceProcessor.
	 */
	virtual void RefreshFromFragments(EMassRenderStateChange Changes, const FMassEntityView& EntityView, const FTransform& RenderTransform
		, FMassRenderPrimitiveFragment& RenderPrimitiveFragment) override;

	/**
	 * NothingToPresent for a group with no live instances, ahead of the precache wait.
	 * Such a group must not create render state, a zombie rendering nothing, so the create pass destroys the group entity instead.
	 * The tombstone paths queue that destroy themselves, and the command dedupes.
	 * A group an external producer populates empty has no pending destroy, so this check is what destroys it.
	 */
	virtual EMassRenderStatePreCreateResult PreCreateRenderState() override;
	//~ End FMassPrimitiveRenderStateHelper interface

	virtual TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> PrepareInstanceDataSceneProxy() override;

	TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe>& BuildInstanceData();

	/** Owns the active instance data proxy for SlotBacked groups. */
	TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> DataProxy{};
};

/**
 * Shared base for persistent dynamic ISM groups (DynamicDense and DynamicManaged) that survive 0-instance frames
 * without tearing down the Mass entity and cache material property flags across proxy builds.
 */
struct FMassDynamicISMRenderStateHelperBase : FMassISMRenderStateHelperBase
{
public:
	using Super = FMassISMRenderStateHelperBase;

	FMassDynamicISMRenderStateHelperBase(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager
		, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment
		, const FMassRenderISMFragment& RenderStaticMeshFragment);
	virtual ~FMassDynamicISMRenderStateHelperBase() override = default;

	//~ Begin IPrimitiveComponent interface
	virtual bool ShouldCreateRenderState() const override;
	//~ End IPrimitiveComponent interface

protected:
	// Dynamic groups are driven explicitly by UpdateDenseInstances/ApplyDelta and reject SetISMGroupTransform.
	virtual void RefreshFromFragments(EMassRenderStateChange Changes, const FMassEntityView& EntityView, const FTransform& RenderTransform
		, FMassRenderPrimitiveFragment& RenderPrimitiveFragment) override
	{
	}

	const FPrimitiveMaterialPropertyDescriptor& GetCachedMaterialPropertyDesc(EShaderPlatform InShaderPlatform, bool bForceRefresh = false);

	/** Cached material property flags refreshed on every scene proxy creation so per-frame dynamic updates avoid GetUsedMaterials. */
	FPrimitiveMaterialPropertyDescriptor CachedMaterialPropertyDesc;
	EShaderPlatform CachedMaterialShaderPlatform = SP_NumPlatforms;
};

/**
 * Helper for DynamicDense ISM groups: moves per-frame dense instance batches onto async worker tasks
 * with non-blocking proxy reuse across render-state recreates.
 */
struct FMassDynamicDenseISMRenderStateHelper final : FMassDynamicISMRenderStateHelperBase
{
public:
	using Super = FMassDynamicISMRenderStateHelperBase;

	FMassDynamicDenseISMRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager
		, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment
		, const FMassRenderISMFragment& RenderStaticMeshFragment);
	virtual ~FMassDynamicDenseISMRenderStateHelper() override = default;

	virtual EMassISMGroupMode GetGroupMode() const override
	{
		return EMassISMGroupMode::DynamicDense;
	}

	/**
	 * Moves a dense instance batch onto a worker task via FMassAsyncInstanceDataSceneProxy, or stages it until first proxy build.
	 * Empties InOutBatch while keeping unused arrays' capacity warm.
	 * Must be called on the game thread (mutates unsynchronized helper/fragment state;
	 * callers in UE::MassEngine::Mesh verify via check(IsInGameThread()) where DO_CHECK is enabled).
	 */
	void UpdateDenseInstances(UE::MassEngine::Mesh::FMassISMDenseBatchUpdate& InOutBatch);

	/**
	 * Generates per-instance random IDs for a dense batch, combining SubInstanceIndex into the entity hash when non-zero.
	 * Leaves SubInstanceIndex 0 bit-identical to an empty SubIndices view.
	 */
	static void BuildDenseInstanceRandomIDs(int32 NumInstances, int32 RandomSeed
		, const TArray<FInstancedStaticMeshRandomSeed>& AdditionalSeeds, TConstArrayView<FMassEntityHandle> EntityHandles
		, TConstArrayView<uint32> SubIndices, TArray<float>& OutRandomIDs);

#if WITH_DEV_AUTOMATION_TESTS
	bool HasPendingDenseBatch() const
	{
		return bHasPendingDenseBatch;
	}
	const TArray<FTransform>& GetPendingDenseTransforms() const
	{
		return PendingDenseBatch.Transforms;
	}
	const TArray<FTransform>& GetPendingDensePrevTransforms() const
	{
		return PendingDenseBatch.PrevTransforms;
	}
	const TArray<float>& GetPendingDenseCustomData() const
	{
		return PendingDenseBatch.CustomDataFloats;
	}
	const TArray<FMassEntityHandle>& GetPendingDenseEntityHandles() const
	{
		return PendingDenseBatch.InstanceEntityHandles;
	}
	const TArray<uint32>& GetPendingDenseSubIndices() const
	{
		return PendingDenseBatch.InstanceSubIndices;
	}
#endif // WITH_DEV_AUTOMATION_TESTS

protected:
	virtual TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> PrepareInstanceDataSceneProxy() override;

private:
	/** GT-side mirror of the latest dispatched proxy header and render matrix for non-blocking async header refreshes. */
	struct FDispatchedProxyState
	{
		FMatrix RenderMatrix = FMatrix::Identity;
		int32 NumInstances = 0;
		bool bHasPrevTransforms = false;
		bool bHasCustomData = false;
		int32 NumCustomDataFloats = 0;

		void Record(const FMatrix& InRenderMatrix, const int32 InNumInstances, const bool bInHasPrevTransforms
			, const bool bInHasCustomData, const int32 InNumCustomDataFloats)
		{
			RenderMatrix = InRenderMatrix;
			NumInstances = InNumInstances;
			bHasPrevTransforms = bInHasPrevTransforms;
			bHasCustomData = bInHasCustomData;
			NumCustomDataFloats = bInHasCustomData ? InNumCustomDataFloats : 0;
		}
	};

	TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> BuildDenseInstanceData();
	void RefreshDenseProxyHeader(const FPrimitiveMaterialPropertyDescriptor& PrimitiveMaterialDesc, bool bRenderMatrixChanged);
	void ResetPendingDenseBatch();

	TSharedPtr<FMassAsyncInstanceDataSceneProxy, ESPMode::ThreadSafe> AsyncDataProxy;

	/** Staged dense batch held when updated before the first scene proxy exists. */
	bool bHasPendingDenseBatch = false;
	UE::MassEngine::Mesh::FMassISMDenseBatchUpdate PendingDenseBatch;

	FDispatchedProxyState DispatchedState;
};

/**
 * Helper for DynamicManaged ISM groups: encapsulates FInstanceDataManager(nullptr) and authoritative instance arrays
 * privately so FInstanceDataManager remains the sole GT owner of its InstanceDataProxy.
 */
struct FMassDynamicManagedISMRenderStateHelper final : FMassDynamicISMRenderStateHelperBase
{
public:
	using Super = FMassDynamicISMRenderStateHelperBase;

	FMassDynamicManagedISMRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager
		, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment
		, const FMassRenderISMFragment& RenderStaticMeshFragment);
	virtual ~FMassDynamicManagedISMRenderStateHelper() override;

	virtual EMassISMGroupMode GetGroupMode() const override
	{
		return EMassISMGroupMode::DynamicManaged;
	}

	/**
	 * Applies incremental removals and additions, recalculates bounds, and flushes deltas through FInstanceDataManager.
	 * Must be called on the game thread (mutates unsynchronized helper/fragment/FInstanceDataManager state;
	 * callers in UE::MassEngine::Mesh verify via check(IsInGameThread()) where DO_CHECK is enabled).
	 */
	void ApplyDelta(const FTransform& GroupTransform, const UE::MassEngine::Mesh::FMassISMDeltaBatchUpdate& Delta
		, TArray<FPrimitiveInstanceId>* OutAddedIds);

#if WITH_DEV_AUTOMATION_TESTS
	const FInstanceDataManager* GetInstanceDataManager() const
	{
		return InstanceDataManager.Get();
	}
	const TArray<FTransform>& GetManagedTransforms() const
	{
		return ManagedTransforms;
	}
	const TArray<float>& GetManagedCustomData() const
	{
		return ManagedCustomData;
	}
	int32 GetManagedNumCustomDataFloats() const
	{
		return ManagedNumCustomDataFloats;
	}
#endif // WITH_DEV_AUTOMATION_TESTS

protected:
	virtual TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> PrepareInstanceDataSceneProxy() override;

private:
	bool FlushManagedInstancesInternal(bool bForceInitialFlush);

	TUniquePtr<FInstanceDataManager> InstanceDataManager;
	TArray<FTransform> ManagedTransforms;
	TArray<float> ManagedCustomData;
	int32 ManagedNumCustomDataFloats = 0;
};
