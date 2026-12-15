// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ScenePrimitiveId.h"
#include "MeshPassProcessor.h"
#include "SceneExtensions.h"
#include "ScenePrivateBase.h"
#include "ScenePrimitiveDataRenderer.h"
#include "SceneRenderingAllocator.h"
#include "StaticMeshBatch.h"

class FRHICommandListBase;
class FSceneCullingRendererHierarchicalCullingQuery;
class FViewInfo;
struct FLODMask;

struct MeshDrawCommandKeyFuncs : TDefaultMapHashableKeyFuncs<FMeshDrawCommand, FMeshDrawCommandCount, false>
{
	/**
	 * @return True if the keys match.
	 */
	static inline bool Matches(KeyInitType A, KeyInitType B)
	{
		return A.MatchesForDynamicInstancing(B);
	}

	/** Calculates a hash index for a key. */
	static inline uint32 GetKeyHash(KeyInitType Key)
	{
		return Key.GetDynamicInstancingHash();
	}
};

using FStateBucketMap = Experimental::TRobinHoodHashMap<FMeshDrawCommand, FMeshDrawCommandCount, MeshDrawCommandKeyFuncs>;

/**
 * Scene static mesh draw state: the per-primitive static meshes and their cached mesh draw commands,
 * the cached mesh draw command state buckets and the static mesh id allocator.
 */
class FStaticMeshSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FStaticMeshSceneExtension);

public:
	/** The primitive's static meshes and relevances. Built by AddStaticMeshes; immutable until the next rebuild. */
	struct FStaticMeshes
	{
		/** The static mesh relevances. Must be in sync with Meshes. Kept in a separate array from Meshes for cache efficiency inside InitViews. */
		TArray<FStaticMeshBatchRelevance> Relevances;
		/** The static meshes. */
		TArray<FStaticMeshBatch> Meshes;

		FStaticMeshes() = default;
		// Move-only: FStaticMeshBatch is non-copyable (its destructor releases the scene-wide static mesh id).
		FStaticMeshes(FStaticMeshes&&) = default;
		FStaticMeshes& operator=(FStaticMeshes&&) = default;

		~FStaticMeshes()
		{
			// The meshes must be emptied by RemoveStaticMeshes before the primitive's id is freed:
			// it releases their scene-wide static mesh ids and OIT allocations.
			check(Meshes.Num() == 0);
		}
	};

	/** The primitive's cached mesh draw command infos. Built by CacheMeshDrawCommands. */
	struct FStaticMeshCommandInfos
	{
		struct FMeshCommandInfoRange
		{
			/** Every bit corresponds to one MeshPass. If a bit is set, then CommandInfos contains that mesh pass for this mesh. */
			FMeshPassMask CommandInfosMask;
			/** Starting offset of this mesh's command infos in CommandInfos. */
			uint16 CommandInfosBase = 0;
		};

		/** Per-mesh command info ranges, parallel to FStaticMeshes::Meshes. */
		TArray<FMeshCommandInfoRange> PerMesh;
		/** The cached mesh draw command infos for all static meshes, prefix-sum compacted. */
		TArray<FCachedMeshDrawCommandInfo> CommandInfos;

		/** Computes the index of the cached mesh draw command in CommandInfos for a given mesh and mesh pass; -1 when not cached. */
		int32 GetCommandInfoIndex(int32 MeshIndex, EMeshPass::Type MeshPass) const
		{
			// The entry is emptied when the cached commands are removed; report every mesh as uncached.
			if (!PerMesh.IsValidIndex(MeshIndex))
			{
				return -1;
			}

			const FMeshCommandInfoRange& Range = PerMesh[MeshIndex];

			if (!Range.CommandInfosMask.Get(MeshPass))
			{
				return -1;
			}

			// The command infos are compacted in mesh pass order: the index is the count of cached passes below this one.
			return Range.CommandInfosBase + Range.CommandInfosMask.GetNumBefore(MeshPass);
		}

		FStaticMeshCommandInfos() = default;
		FStaticMeshCommandInfos(FStaticMeshCommandInfos&&) = default;
		FStaticMeshCommandInfos& operator=(FStaticMeshCommandInfos&&) = default;

		~FStaticMeshCommandInfos()
		{
			// The command infos must be released by RemoveCachedMeshDrawCommands before the primitive's
			// id is freed: they hold state bucket references and persistent pipeline ids.
			check(CommandInfos.Num() == 0);
		}
	};

	using FStaticMeshesArray = FScenePrimitiveData::TDataArrayDirect<FStaticMeshes>;
	using FCommandInfosArray = FScenePrimitiveData::TDataArrayDirect<FStaticMeshCommandInfos>;
	using FStaticMeshesReadView = FScenePrimitiveData::TReadViewDirect<FStaticMeshes>;
	using FCommandInfosReadView = FScenePrimitiveData::TReadViewDirect<FStaticMeshCommandInfos>;

	friend class FStaticMeshSceneExtensionUpdater;

	explicit FStaticMeshSceneExtension(FScene& InScene);

	static bool ShouldCreateExtension(FScene& InScene)
	{
		// Preserve the legacy always-allocated semantics.
		return true;
	}

	virtual ISceneExtensionUpdater* CreateUpdater() override;

	/**
	 * Process PendingAddStaticMeshes and PrimitivesNeedingStaticMeshUpdate and perform the required updates.
	 *   PendingAddStaticMeshes -> full rebuild
	 *   PrimitivesNeedingStaticMeshUpdate -> Re-cache only.
	 * Must run after the dirty masks are locked.
	 */
	UE::Tasks::FTask ProcessPendingUpdates(FRDGBuilder& GraphBuilder, TArray<UE::Tasks::FTask>&& Prerequisites, bool bAsyncCacheMeshDrawCommands);

	/** Caches the mesh draw commands of every primitive rebuilding or re-caching its static mesh state this update. */
	UE::Tasks::FTask LaunchCacheMeshDrawCommandsTask(FRDGBuilder& GraphBuilder, TArray<UE::Tasks::FTask>&& Prerequisites, bool bAsyncCacheMeshDrawCommands);

	/** Queues the given primitives for a static mesh update; the next scene update releases and re-caches their draw state. */
	void UpdateStaticMeshes(TArrayView<FPrimitiveSceneInfo*> SceneInfos);

	/**
	 * Game thread. Queues every primitive of every scene for a static mesh update, including primitives without a component,
	 * which recreating render states misses. Use after a change to what the cached passes build.
	 */
	static void UpdateAllStaticMeshes();

	/** The LOD range spanned by the entry's meshes; MAX_int8/0 when it has none. */
	static void GetStaticMeshesLODRange(const FStaticMeshes& StaticMeshesEntry, int8& OutMinLOD, int8& OutMaxLOD)
	{
		OutMinLOD = MAX_int8;
		OutMaxLOD = 0;

		for (int32 MeshIndex = 0; MeshIndex < StaticMeshesEntry.Relevances.Num(); ++MeshIndex)
		{
			const FStaticMeshBatchRelevance& MeshRelevance = StaticMeshesEntry.Relevances[MeshIndex];
			OutMinLOD = FMath::Min(OutMinLOD, MeshRelevance.GetLODIndex());
			OutMaxLOD = FMath::Max(OutMaxLOD, MeshRelevance.GetLODIndex());
		}
	}

	FStateBucketMap& GetStateBuckets(EMeshPass::Type Pass) { return CachedMeshDrawCommandStateBuckets[Pass]; }
	const FStateBucketMap& GetStateBuckets(EMeshPass::Type Pass) const { return CachedMeshDrawCommandStateBuckets[Pass]; }

	int32 AllocateStaticMeshId()
	{
		return StaticMeshIds.Add(0);
	}

	void ReleaseStaticMeshId(int32 Id)
	{
		StaticMeshIds.RemoveAt(Id);
	}

	/** Upper bound of allocated static mesh ids; the index domain of the per-view static mesh visibility/fade maps. */
	int32 GetMaxStaticMeshIndex() const
	{
		return StaticMeshIds.GetMaxIndex();
	}

	SIZE_T GetAllocatedSize() const
	{
		return StaticMeshIds.GetAllocatedSize();
	}

	/** Declares the read access a declared task needs to read both the static meshes and their cached commands. */
	SceneData::FParameters& DeclareReadAccess(SceneData::FParameters& Params) const
	{
		return Params.Read(StaticMeshes)
			.Read(StaticMeshCommandInfos);
	}

	const FStaticMeshesArray& GetStaticMeshes() const
	{
		return StaticMeshes;
	}

	const FCommandInfosArray& GetStaticMeshCommandInfos() const
	{
		return StaticMeshCommandInfos;
	}

	/** Helper struct to group commonly used views and references when reading static mesh data. */
	class FStaticMeshReadContext
	{
	public:
		const FStaticMeshSceneExtension& StaticMeshSceneExtension;
		FStaticMeshesReadView StaticMeshes;
		FCommandInfosReadView StaticMeshCommandInfos;
	};

	FStaticMeshReadContext GetReadContext() const
	{
		return FStaticMeshReadContext { *this, StaticMeshes.GetReadView(), StaticMeshCommandInfos.GetReadView() };
	}
private:
	void DumpMeshDrawCommandMemoryStats();

	/** Builds the static meshes of the rebuild set (PendingAddStaticMeshes): DrawStaticElements and scene-wide id registration. */
	void AddStaticMeshes(FRHICommandListBase& RHICmdList);

	/** Caches the mesh draw commands of every primitive rebuilding or re-caching its static mesh state this update. */
	void CacheMeshDrawCommands();

	using FStaticMeshesWriteView = FScenePrimitiveData::TWriteViewDirect<FStaticMeshes>;
	using FCommandInfosWriteView = FScenePrimitiveData::TWriteViewDirect<FStaticMeshCommandInfos>;
	using FPrimitiveSceneInfosReadView = FScenePrimitiveData::TReadViewDirect<FPrimitiveSceneInfo*>;

	/**
	 * Releases the primitive's cached mesh draw commands: state bucket references and persistent pipeline ids. The caller owns the write view.
	 * The scene info is only used for render tracing.
	 */
	void RemoveCachedMeshDrawCommands(FCommandInfosWriteView& CommandInfosView, SceneData::FPrimitiveId ScenePrimitiveId, const FPrimitiveSceneInfo& PrimitiveSceneInfo);

	/** Releases the primitive's whole draw state: static meshes (ids, OIT allocations), cached commands and cached ray tracing state. The caller owns the write views. */
	void RemoveStaticMeshes(SceneData::FPrimitiveId ScenePrimitiveId, FStaticMeshesWriteView& MeshesView, FCommandInfosWriteView& CommandInfosView, const FPrimitiveSceneInfosReadView& PrimitiveSceneInfos);

	/** The per-primitive static meshes, keyed by persistent primitive index. */
	FStaticMeshesArray StaticMeshes;

	/** The per-primitive cached mesh draw command infos, keyed by persistent primitive index. */
	FCommandInfosArray StaticMeshCommandInfos;

	/** Instancing state buckets. Precomputed at mesh draw command caching time. */
	FStateBucketMap CachedMeshDrawCommandStateBuckets[EMeshPass::Num];

	/** 
	 * Id allocator for the static meshes in the scene, 
	 * TODO: Only used for the ID Contains a dummy value, should perhaps use a scene data ID & machinery?
	 */
	TSparseArray<int32> StaticMeshIds;
};
