// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "SpanAllocator.h"
#include "Containers/Map.h"
#include "SceneExtensions.h"
#include "NaniteDefinitions.h"
#include "NaniteMaterials.h"
#include "NaniteVisibility.h"
#include "RendererPrivateUtils.h"
#include "PrimitiveSceneInfo.h"
#include "ScenePrivateBase.h" 
#include "ScenePrimitiveDataRenderer.h" 

// Selects the suballocator backing the Nanite material data buffer (and, in editor, the hit-proxy buffer).
// Set to 0 uses legacy FSpanAllocator
// Set to 1 uses TLSF adapter (same element-offset interface, grows on demand).
#ifndef NANITE_MATERIALS_USE_TLSF_ALLOCATOR
#define NANITE_MATERIALS_USE_TLSF_ALLOCATOR 1
#endif

#if NANITE_MATERIALS_USE_TLSF_ALLOCATOR
#include "GpuTlsfSpanAllocatorAdapter.h"
#endif

class FNaniteMaterialsParameters;

namespace Nanite
{

#if NANITE_MATERIALS_USE_TLSF_ALLOCATOR
using FMaterialsSpanAllocator = FGpuTlsfSpanAllocatorAdapter;
#else
using FMaterialsSpanAllocator = FSpanAllocator;
#endif

struct FMaterialsPrimitiveBins
{
	TArray<FNaniteRasterBin>    RasterBins[ENaniteMeshPass::Num];
	TArray<FNaniteShadingBin>   ShadingBins[ENaniteMeshPass::Num];
	TArray<FNaniteMaterialSlot> MaterialSlots[ENaniteMeshPass::Num];
};

class FMaterialsSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FMaterialsSceneExtension);

public:
	using ISceneExtension::ISceneExtension;
	FMaterialsSceneExtension(FScene& InScene);

	class FUpdater;

	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FMaterialsSceneExtension);
	
	public:
		FRenderer(FSceneRendererBase& InSceneRenderer, FMaterialsSceneExtension& InSceneData) : ISceneExtensionRenderer(InSceneRenderer), SceneData(&InSceneData) {}
		virtual void UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& Buffer) override;

	private:
		FMaterialsSceneExtension* SceneData = nullptr;
	};

	friend class FUpdater;

	static bool ShouldCreateExtension(FScene& InScene);

	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionUpdater* CreateUpdater() override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;

	struct FLifetimeTag { };
	TWeakPtr<FLifetimeTag> GetLifetimeToken() const { return LifetimeToken; }

	void MarkCompletedStaticMeshUpdate(const SceneData::FPrimitiveId ScenePrimitiveId);

#if WITH_EDITOR
	FRDGBufferRef CreateHitProxyIDBuffer(FRDGBuilder& GraphBuilder) const;
#endif
#if WITH_DEBUG_VIEW_MODES
	FRDGBufferRef CreateDebugViewModeBuffer(FRDGBuilder& GraphBuilder) const;
#endif

	void PostBuildNaniteShadingCommands(
		FRDGBuilder& GraphBuilder,
		const UE::Tasks::FTask& BuildDependency,
		ENaniteMeshPass::Type MeshPass
	);

	FNaniteShadingCommands&       GetShadingCommands (ENaniteMeshPass::Type MeshPass)       { return ShadingCommands[MeshPass]; }
	const FNaniteShadingCommands& GetShadingCommands (ENaniteMeshPass::Type MeshPass) const { return ShadingCommands[MeshPass]; }
	FNaniteRasterPipelines&       GetRasterPipelines (ENaniteMeshPass::Type MeshPass)       { return RasterPipelines[MeshPass]; }
	const FNaniteRasterPipelines& GetRasterPipelines (ENaniteMeshPass::Type MeshPass) const { return RasterPipelines[MeshPass]; }
	FNaniteShadingPipelines&      GetShadingPipelines(ENaniteMeshPass::Type MeshPass)       { return ShadingPipelines[MeshPass]; }
	const FNaniteShadingPipelines&GetShadingPipelines(ENaniteMeshPass::Type MeshPass) const { return ShadingPipelines[MeshPass]; }
	FNaniteVisibility&            GetVisibility      (ENaniteMeshPass::Type MeshPass)       { return Visibility[MeshPass]; }
	const FNaniteVisibility&      GetVisibility      (ENaniteMeshPass::Type MeshPass) const { return Visibility[MeshPass]; }

	void ReloadNaniteFixedFunctionBins();

	TConstArrayView<FNaniteShadingBin> GetNaniteShadingBins(SceneData::FPrimitiveId ScenePrimitiveId, ENaniteMeshPass::Type MeshPass) const;
	auto GetPrimitiveBinsWriteView() { return PrimitiveBins.GetWriteView(); }
	const auto& GetPrimitiveBins() const { return PrimitiveBins; }
	bool ContainsPrimitiveBins(SceneData::FPrimitiveId ScenePrimitiveId) const { return PrimitiveBins.Contains(ScenePrimitiveId); }
	void RefreshNaniteRasterBins(FMaterialsPrimitiveBins& Bins, SceneData::FPrimitiveId ScenePrimitiveId, bool bShouldRenderCustomDepth);
	bool GetNaniteRasterBinsRenderCustomDepth(SceneData::FPrimitiveId ScenePrimitiveId) const;
	void SetNaniteRasterBinsRenderCustomDepth(SceneData::FPrimitiveId ScenePrimitiveId, bool bValue);

	/** The task that caches the bins this update; consumers that read bins or pipelines must wait on it. */
	const UE::Tasks::FTask& GetCacheMaterialBinsTask() const { return TaskHandles[CacheMaterialBinsTask]; }
	void WaitForCacheMaterialBinsTask() const;

private:
	using FPrimitiveBinsWriteView = FScenePrimitiveData::TWriteViewSparse<FMaterialsPrimitiveBins>;

	/** Constructs Nanite raster and shading bin information for unique material instances found within the scene. */
	void CacheNaniteMaterialBins(TConstArrayView<FPrimitiveSceneInfo*> SceneInfos);

	/** Launches CacheNaniteMaterialBins as an RDG setup task. */
	UE::Tasks::FTask CacheNaniteMaterialBins(
		FRDGBuilder& GraphBuilder,
		TConstArrayView<FPrimitiveSceneInfo*> SceneInfos,
		const UE::Tasks::FTask& UpdateUniformExpressionsTask,
		bool bAsync
	);

	/** Removes Nanite raster and shading bin information for a primitive from the scene. */
	void RemoveCachedNaniteMaterialBins(FPrimitiveBinsWriteView& BinsView, SceneData::FPrimitiveId ScenePrimitiveId, const FPrimitiveSceneInfo* PrimitiveSceneInfo);

#if WITH_EDITOR || WITH_ODSC
	/**
	 * Marks primitives whose cached shading bins hold a released material uniform buffer, so the regular bin update
	 * path re-caches them. A shading pipeline copies the material's uniform buffer as a raw pointer, but the entry is
	 * only evicted once the last primitive referencing it goes away. Recompiling a material, in the editor or through
	 * an ODSC update on a cooked client, releases that buffer via FMaterialRenderProxy::InvalidateUniformExpressionCache
	 * without telling us, leaving the entry dangling until an unrelated primitive removal happens to clean it up.
	 *
	 * Cheap to call every update: it early-outs on FMaterialRenderProxy::GetReleasedUniformBufferSerialNumber() unless
	 * a buffer has actually been released since the last call, and outside the editor it does nothing at all unless an
	 * ODSC client is running. Must be called on the render thread.
	 */
	void MarkPrimitivesWithStaleMaterialBins();
#endif

	enum ETask : uint32
	{
		CacheMaterialBinsTask,
		FreeBufferSpaceTask,
		InitPrimitiveDataTask,
		AllocMaterialBufferTask,
		UploadPrimitiveDataTask,
		UploadMaterialDataTask,
	#if WITH_EDITOR
		UpdateHitProxyIDsTask,
	#endif
	#if WITH_DEBUG_VIEW_MODES
		UpdateDebugViewModeTask,
	#endif

		NumTasks
	};

	struct FPackedPrimitiveData
	{
		uint32 MaterialBufferOffset;
		uint32 MaterialMaxIndex : 8;
		uint32 MeshPassMask : 8;
		uint32 bHasUVDensities : 1;
	#if WITH_EDITOR
		uint32 HitProxyBufferOffset;
		uint32 OverlayColor;
	#endif
	};

	struct FPrimitiveData
	{
		FPrimitiveSceneInfo* PrimitiveSceneInfo = nullptr;
		uint32 MaterialBufferOffset = INDEX_NONE;
		uint32 MaterialBufferSizeDwords = 0;
		uint8 NumMaterials = 0;
		uint8 NumMeshPasses = 0;
		uint8 MeshPassMask = 0;
		bool bHasUVDensities = false;
	#if WITH_EDITOR
		uint32 HitProxyBufferOffset = INDEX_NONE;
		uint32 OverlayColor = 0;
	#endif

		FPackedPrimitiveData Pack() const
		{
			FPackedPrimitiveData Output;
			Output.MaterialBufferOffset = MaterialBufferOffset;
			Output.MaterialMaxIndex = NumMaterials - 1;
			Output.MeshPassMask = MeshPassMask;
			Output.bHasUVDensities = bHasUVDensities;
		#if WITH_EDITOR
			Output.HitProxyBufferOffset = HitProxyBufferOffset;
			Output.OverlayColor = OverlayColor;
		#endif
			return Output;
		}
	};

	class FMaterialBuffers
	{
	public:
		FMaterialBuffers();

		TPersistentByteAddressBuffer<FPackedPrimitiveData> PrimitiveDataBuffer;
		TPersistentByteAddressBuffer<uint32> MaterialDataBuffer;
	};
	
	class FUploader
	{
	public:
		static constexpr int32 MaterialScatterStride = 4;
		TByteAddressBufferScatterUploader<FPackedPrimitiveData> PrimitiveDataUploader;
		TByteAddressBufferScatterUploader<uint32, MaterialScatterStride> MaterialDataUploader;
	};
	
	bool IsEnabled() const { return MaterialBuffers.IsValid(); }
	void SetEnabled(bool bEnabled);
	void FinishMaterialBufferUpload(
		FRDGBuilder& GraphBuilder,
		FNaniteMaterialsParameters* OutParams = nullptr
	);
	bool ProcessBufferDefragmentation();

	FMaterialsSpanAllocator MaterialBufferAllocator;
	TSparseArray<FPrimitiveData> PrimitiveData;
	TUniquePtr<FMaterialBuffers> MaterialBuffers;
	TUniquePtr<FUploader> MaterialUploader;
#if WITH_EDITOR
	FMaterialsSpanAllocator HitProxyIDAllocator;
	TArray<uint32> HitProxyIDs;
#endif
#if WITH_DEBUG_VIEW_MODES
	TArray<FNaniteMaterialDebugViewInfo> DebugViewData;
#endif
	TStaticArray<UE::Tasks::FTask, NumTasks> TaskHandles;

	TSharedPtr<FLifetimeTag> LifetimeToken = MakeShared<FLifetimeTag>();
	// Marked when a pending async request finishes, uses FScenePrimitiveDirtyArray as they do not follow the life-cycle of the built-in dirty masks.
	FScenePrimitiveDirtyArray CompletedStaticMeshUpdates;

	FNaniteShadingCommands ShadingCommands[ENaniteMeshPass::Num];

	FNaniteRasterPipelines  RasterPipelines[ENaniteMeshPass::Num];
	FNaniteShadingPipelines ShadingPipelines[ENaniteMeshPass::Num];

	FNaniteVisibility Visibility[ENaniteMeshPass::Num];

	FScenePrimitiveData::TDataArraySparse<FMaterialsPrimitiveBins> PrimitiveBins;
	// CompletedStaticMeshUpdates transferred into the update's life-cycle by PreSceneUpdate, so PostStaticMeshUpdate can filter on it.
	FScenePrimitiveData::FDataArrayDirty PrimitivesNeedingBinUpdate;
	FScenePrimitiveBitArray NaniteRasterBinsRenderCustomDepth;

#if WITH_EDITOR || WITH_ODSC
	// Value of FMaterialRenderProxy::GetReleasedUniformBufferSerialNumber() that MarkPrimitivesWithStaleMaterialBins last scanned for.
	uint32 LastReleasedUniformBufferSerialNumber = 0;
#endif
};

class FMaterialsSceneExtension::FUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FMaterialsSceneExtension);
	friend FMaterialsSceneExtension;

public:
	FUpdater(FMaterialsSceneExtension& InSceneData);
	virtual void End() override;
	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override;
	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override;
	virtual void PostStaticMeshUpdate(FRDGBuilder& GraphBuilder) override;

private:
	/** Reallocates and uploads the material slot data of the primitives in MaterialUpdateList. */
	void UpdateMaterialBuffer(FRDGBuilder& GraphBuilder);

	FMaterialsSceneExtension* SceneData = nullptr;
	TConstArrayView<FPrimitiveSceneInfo*> AddedList;
	TArray<FPrimitiveSceneInfo*, FSceneRenderingArrayAllocator> MaterialUpdateList;
	TArray<int32, FSceneRenderingArrayAllocator> DirtyPrimitiveList;
	const bool bAsyncCacheMaterialBins = false;
	const bool bEnableAsync = true;
	bool bForceFullUpload = false;
	bool bDefragging = false;

	TStaticArray<UE::Tasks::FTask, FMaterialsSceneExtension::NumTasks> TaskHandles;

	void SetTaskHandle(ETask TaskType, const UE::Tasks::FTask& Task)
	{
		SceneData->TaskHandles[TaskType] = Task;
		TaskHandles[TaskType] = Task;
	}
};

} // namespace Nanite

