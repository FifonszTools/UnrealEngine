// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshes/StaticMeshSceneExtension.h"

#include "Async/ParallelFor.h"
#include "Decals/DecalRenderingCommon.h"
#include "HAL/LowLevelMemTracker.h"
#include "LogRenderer.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialRenderProxyDependencies.h"
#include "Modules/ModuleManager.h"
#include "ODSC/ODSCManager.h"
#include "PrimitiveDrawingUtils.h"
#include "PrimitiveSceneProxy.h"
#include "PrimitiveTracing.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "ScenePrivate.h"
#include "SceneData/ParallelFor.h"
#include "StateStream/StateStreamGameInterface.h"
#include "IndirectLightingSceneExtension.h"

int32 GDumpMeshDrawCommandMemoryStats = 0;
FAutoConsoleVariableRef CVarDumpMeshDrawCommandMemoryStats(
	TEXT("r.MeshDrawCommands.LogMeshDrawCommandMemoryStats"),
	GDumpMeshDrawCommandMemoryStats,
	TEXT("Whether to log mesh draw command memory stats on the next frame"),
	ECVF_RenderThreadSafe
	);

static int32 GMeshDrawCommandsCacheMultithreaded = 1;
static FAutoConsoleVariableRef CVarDrawCommandsCacheMultithreaded(
	TEXT("r.MeshDrawCommands.CacheMultithreaded"),
	GMeshDrawCommandsCacheMultithreaded,
	TEXT("Enable multithreading of draw command caching for static meshes. 0=disabled, 1=enabled (default)"),
	ECVF_RenderThreadSafe);

static int32 GMeshDrawCommandsBatchSize = 12;
static FAutoConsoleVariableRef CVarDrawCommandsCacheMultithreadedBatchSize(
	TEXT("r.MeshDrawCommands.BatchSize"),
	GMeshDrawCommandsBatchSize,
	TEXT("Batch size of cache mesh draw commands when multithreading of draw command caching is enabled"),
	ECVF_RenderThreadSafe);

IMPLEMENT_SCENE_EXTENSION(FStaticMeshSceneExtension);


class FCachedPassMeshDrawListContext : public FMeshPassDrawListContext
{
public:
	struct FMeshPassScope
	{
		FMeshPassScope(const FMeshPassScope&) = delete;
		FMeshPassScope& operator=(const FMeshPassScope&) = delete;

		inline FMeshPassScope(FCachedPassMeshDrawListContext& InContext, EMeshPass::Type MeshPass)
			: Context(InContext)
		{
			Context.BeginMeshPass(MeshPass);
		}

		inline ~FMeshPassScope()
		{
			Context.EndMeshPass();
		}
		
	private:
		FCachedPassMeshDrawListContext& Context;
	};

	FCachedPassMeshDrawListContext(FScene& InScene)
	: Scene(InScene)
	, StaticMeshExtension(InScene.GetExtension<FStaticMeshSceneExtension>())
	{
	}

	virtual void ReserveMemoryForCommands(int32 MaxCommandsExpected) {};
	virtual FMeshDrawCommand& AddCommand(FMeshDrawCommand& Initializer, uint32 NumElements) override final
	{
		checkf(CurrMeshPass < EMeshPass::Num, TEXT("BeginMeshPass() must be called before adding commands to this context"));
		ensureMsgf(CommandInfo.StateBucketId == -1, TEXT("GetCommandInfoAndReset() wasn't called since the last command was added"));

		if (NumElements == 1)
		{
			return Initializer;
		}
		else
		{
			MeshDrawCommandForStateBucketing = Initializer;
			return MeshDrawCommandForStateBucketing;
		}
	}
	void BeginMeshPass(EMeshPass::Type MeshPass)
	{
		checkf(CurrMeshPass == EMeshPass::Num, TEXT("BeginMeshPass() was called without a matching EndMeshPass()"));
		check(MeshPass < EMeshPass::Num);
		CurrMeshPass = MeshPass;
	}
	void EndMeshPass()
	{
		checkf(CurrMeshPass < EMeshPass::Num, TEXT("EndMeshPass() was called without matching BeginMeshPass()"));
		CurrMeshPass = EMeshPass::Num;
	}

	FCachedMeshDrawCommandInfo GetCommandInfoAndReset()
	{
		FCachedMeshDrawCommandInfo Ret = CommandInfo;
		CommandInfo.StateBucketId = -1;
		return Ret;
	}

	bool HasAnyLooseParameterBuffers() const { return bAnyLooseParameterBuffers; }	

protected:
	void FinalizeCommandCommon(
		const FMeshBatch& MeshBatch, 
		int32 BatchElementIndex,
		ERasterizerFillMode MeshFillMode,
		ERasterizerCullMode MeshCullMode,
		FMeshDrawCommandSortKey SortKey,
		EFVisibleMeshDrawCommandFlags Flags,
		const FGraphicsMinimalPipelineStateInitializer& PipelineState,
		const FMeshProcessorShaders* ShadersForDebugging,
		FMeshDrawCommand& MeshDrawCommand)
	{
		FGraphicsMinimalPipelineStateId PipelineId = FGraphicsMinimalPipelineStateId::GetPersistentId(PipelineState);

		MeshDrawCommand.SetDrawParametersAndFinalize(MeshBatch, BatchElementIndex, PipelineId, ShadersForDebugging);

		CommandInfo = FCachedMeshDrawCommandInfo(CurrMeshPass);
		CommandInfo.SortKey = SortKey;
		CommandInfo.CullingPayload = CreateCullingPayload(MeshBatch, MeshBatch.Elements[BatchElementIndex]);
		CommandInfo.MeshFillMode = MeshFillMode;
		CommandInfo.MeshCullMode = MeshCullMode;
		CommandInfo.Flags = Flags;

	#if DO_GUARD_SLOW
		FMeshDrawCommand MeshDrawCommandDebug = FMeshDrawCommand(MeshDrawCommand);
		check(MeshDrawCommandDebug.ShaderBindings.GetDynamicInstancingHash() == MeshDrawCommand.ShaderBindings.GetDynamicInstancingHash());
		check(MeshDrawCommandDebug.GetDynamicInstancingHash() == MeshDrawCommand.GetDynamicInstancingHash());

		if (Scene.GetShadingPath() == EShadingPath::Deferred)
		{
			ensureMsgf(MeshDrawCommand.VertexStreams.GetAllocatedSize() == 0, TEXT("Cached Mesh Draw command overflows VertexStreams. VertexStream inline size should be tweaked."));

			if (   CurrMeshPass == EMeshPass::BasePass
				|| CurrMeshPass == EMeshPass::DepthPass
				|| CurrMeshPass == EMeshPass::SecondStageDepthPass
				|| CurrMeshPass == EMeshPass::OnePassPointLightShadowDepth
				|| CurrMeshPass == EMeshPass::CSMShadowDepth
				|| CurrMeshPass == EMeshPass::VSMShadowDepth)
			{
				TArray<EShaderFrequency, TInlineAllocator<SF_NumFrequencies>> ShaderFrequencies;
				MeshDrawCommand.ShaderBindings.GetShaderFrequencies(ShaderFrequencies);

				int32 DataOffset = 0;
				for (int32 i = 0; i < ShaderFrequencies.Num(); i++)
				{
					FMeshDrawSingleShaderBindings SingleShaderBindings = MeshDrawCommand.ShaderBindings.GetSingleShaderBindings(ShaderFrequencies[i], DataOffset);
					if (SingleShaderBindings.GetParameterMapInfo().LooseParameterBuffers.Num() != 0)
					{
						bAnyLooseParameterBuffers = true;
					}
					ensureMsgf(SingleShaderBindings.GetParameterMapInfo().GetNumSRVs() == 0, TEXT("Cached Mesh Draw command uses individual SRVs.  This will break dynamic instancing in performance critical pass.  Use Uniform Buffers instead."));
					ensureMsgf(SingleShaderBindings.GetParameterMapInfo().GetNumTextureSamplers() == 0, TEXT("Cached Mesh Draw command uses individual Texture Samplers.  This will break dynamic instancing in performance critical pass.  Use Uniform Buffers instead."));
				}
			}
		}
	#endif
	}

	FScene& Scene;
	class FStaticMeshSceneExtension& StaticMeshExtension;
	FMeshDrawCommand MeshDrawCommandForStateBucketing;
	FCachedMeshDrawCommandInfo CommandInfo;
	EMeshPass::Type CurrMeshPass = EMeshPass::Num;
	bool bAnyLooseParameterBuffers = false;
};

class FCachedPassMeshDrawListContextImmediate : public FCachedPassMeshDrawListContext
{
public:
	FCachedPassMeshDrawListContextImmediate(FScene& InScene) : FCachedPassMeshDrawListContext(InScene) {}

	virtual void FinalizeCommand(
		const FMeshBatch& MeshBatch, 
		int32 BatchElementIndex,
		const FMeshDrawCommandPrimitiveIdInfo& IdInfo,
		ERasterizerFillMode MeshFillMode,
		ERasterizerCullMode MeshCullMode,
		FMeshDrawCommandSortKey SortKey,
		EFVisibleMeshDrawCommandFlags Flags,
		const FGraphicsMinimalPipelineStateInitializer& PipelineState,
		const FMeshProcessorShaders* ShadersForDebugging,
		FMeshDrawCommand& MeshDrawCommand) override final
	{
		// disabling this by default as it incurs a high cost in perf captures due to sheer volume.  Recommendation is to re-enable locally if you need to profile this particular code.
		// QUICK_SCOPE_CYCLE_COUNTER(STAT_FinalizeCachedMeshDrawCommand);

		FinalizeCommandCommon(
			MeshBatch, 
			BatchElementIndex,
			MeshFillMode,
			MeshCullMode,
			SortKey,
			Flags,
			PipelineState,
			ShadersForDebugging,
			MeshDrawCommand
		);

		Experimental::FHashElementId SetId;
		FStateBucketMap& BucketMap = StaticMeshExtension.GetStateBuckets(CurrMeshPass);
		auto hash = BucketMap.ComputeHash(MeshDrawCommand);
		{
			SetId = BucketMap.FindOrAddIdByHash(hash, MeshDrawCommand, FMeshDrawCommandCount());
			FMeshDrawCommandCount& DrawCount = BucketMap.GetByElementId(SetId).Value;
			DrawCount.Num++;
		}

		CommandInfo.StateBucketId = SetId.GetIndex();
	}
};

class FCachedPassMeshDrawListContextDeferred : public FCachedPassMeshDrawListContext
{
public:
	FCachedPassMeshDrawListContextDeferred(FScene& InScene) : FCachedPassMeshDrawListContext(InScene) {}

	virtual void ReserveMemoryForCommands(int32 MaxCommandsExpected) override final
	{
		if (LIKELY(MaxCommandsExpected))
		{
			DeferredCommands.Reserve(MaxCommandsExpected);
			DeferredCommandHashes.Reserve(DeferredCommands.Max());
		}
	}

	virtual void FinalizeCommand(
		const FMeshBatch& MeshBatch, 
		int32 BatchElementIndex,
		const FMeshDrawCommandPrimitiveIdInfo& IdInfo,
		ERasterizerFillMode MeshFillMode,
		ERasterizerCullMode MeshCullMode,
		FMeshDrawCommandSortKey SortKey,
		EFVisibleMeshDrawCommandFlags Flags,
		const FGraphicsMinimalPipelineStateInitializer& PipelineState,
		const FMeshProcessorShaders* ShadersForDebugging,
		FMeshDrawCommand& MeshDrawCommand) override final
	{
		// disabling this by default as it incurs a high cost in perf captures due to sheer volume.  Recommendation is to re-enable locally if you need to profile this particular code.
		// QUICK_SCOPE_CYCLE_COUNTER(STAT_FinalizeCachedMeshDrawCommand);

		FinalizeCommandCommon(
			MeshBatch, 
			BatchElementIndex,
			MeshFillMode,
			MeshCullMode,
			SortKey,
			Flags,
			PipelineState,
			ShadersForDebugging,
			MeshDrawCommand
		);

		const int32 Index = DeferredCommands.Add(MeshDrawCommand);
	
		// Cache the hash here to make the deferred finalize less expensive
		DeferredCommandHashes.Add(FStateBucketMap::ComputeHash(MeshDrawCommand));
		CommandInfo.StateBucketId = Index;
	}

	void DeferredFinalizeMeshDrawCommands(const TArrayView<TArray<FCachedMeshDrawCommandInfo>* const>& CommandInfoArrays, int32 Start, int32 End)
	{
		for (int32 SceneInfoIndex = Start; SceneInfoIndex < End; ++SceneInfoIndex)
		{
			for (auto& CmdInfo : *CommandInfoArrays[SceneInfoIndex])
			{
				check(CmdInfo.MeshPass < EMeshPass::Num);
				FStateBucketMap& BucketMap = StaticMeshExtension.GetStateBuckets(CmdInfo.MeshPass);
				int32 DeferredIndex = CmdInfo.StateBucketId;

				check(DeferredIndex >= 0 && DeferredIndex < DeferredCommands.Num());
				FMeshDrawCommand& Command = DeferredCommands[DeferredIndex];
				const Experimental::FHashType CommandHash = DeferredCommandHashes[DeferredIndex];

				Experimental::FHashElementId SetId = BucketMap.FindOrAddIdByHash(CommandHash, MoveTemp(Command), FMeshDrawCommandCount());
				FMeshDrawCommandCount& DrawCount = BucketMap.GetByElementId(SetId).Value;
				DrawCount.Num++;

				CmdInfo.StateBucketId = SetId.GetIndex();
			}
		}

		DeferredCommands.Reset();
		DeferredCommandHashes.Reset();
	}

private:
	TArray<FMeshDrawCommand> DeferredCommands;
	TArray<Experimental::FHashType> DeferredCommandHashes;
};

class FStaticMeshSceneExtensionUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FStaticMeshSceneExtension);

public:
	FStaticMeshSceneExtensionUpdater(FStaticMeshSceneExtension& InExtension) : Extension(InExtension) {}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override
	{
		// Release the draw state of primitives leaving the scene while their scene infos are still valid.
		FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;
		const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();

		auto MeshesRW = Extension.StaticMeshes.GetWriteView();
		auto CommandInfosRW = Extension.StaticMeshCommandInfos.GetWriteView();
		for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(PrimitiveData.MakeFilter().OnlyDeleted()))
		{
			Extension.RemoveStaticMeshes(ScenePrimitiveId, MeshesRW, CommandInfosRW, SceneInfos);
		}

		if (GDumpMeshDrawCommandMemoryStats)
		{
			GraphBuilder.AddPostExecuteCallback([this]
			{
				if (GDumpMeshDrawCommandMemoryStats)
				{
					GDumpMeshDrawCommandMemoryStats = 0;
					Extension.DumpMeshDrawCommandMemoryStats();
				}
			});
		}
	}

private:
	FStaticMeshSceneExtension& Extension;
};

FStaticMeshSceneExtension::FStaticMeshSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, StaticMeshes(InScene.PrimitiveData)
	, StaticMeshCommandInfos(InScene.PrimitiveData)
{
}

ISceneExtensionUpdater* FStaticMeshSceneExtension::CreateUpdater()
{
	return new FStaticMeshSceneExtensionUpdater(*this);
}

/** An implementation of FStaticPrimitiveDrawInterface that stores the drawn elements for the rendering thread to use. */
class FBatchingSPDI : public FStaticPrimitiveDrawInterface
{
public:

	FBatchingSPDI(FPrimitiveSceneInfo* InPrimitiveSceneInfo, FStaticMeshSceneExtension::FStaticMeshes& InEntry)
		: PrimitiveSceneInfo(InPrimitiveSceneInfo)
		, Entry(InEntry)
	{}

	// FStaticPrimitiveDrawInterface.
	virtual void SetHitProxy(FHitProxyId HitProxyId) final override
	{
		CurrentHitProxyId = HitProxyId;
	}

	virtual void ReserveMemoryForMeshes(int32 MeshNum) override
	{
		Entry.Relevances.Reserve(Entry.Relevances.Num() + MeshNum);
		Entry.Meshes.Reserve(Entry.Meshes.Num() + MeshNum);
	}

	virtual void DrawMesh(const FMeshBatch& Mesh, float ScreenSize) final override
	{
		if (Mesh.HasAnyDrawCalls())
		{
			checkSlow(IsInParallelRenderingThread());

			FPrimitiveSceneProxy* PrimitiveSceneProxy = PrimitiveSceneInfo->Proxy;
			const ERHIFeatureLevel::Type FeatureLevel = PrimitiveSceneInfo->Scene->GetFeatureLevel();

			if (!ValidateMeshBatch(Mesh, PrimitiveSceneProxy, FeatureLevel))
			{
				return;
			}

			FStaticMeshBatch& StaticMesh = Entry.Meshes.Emplace_GetRef(
				PrimitiveSceneInfo,
				Mesh,
				CurrentHitProxyId
			);

			PrepareMeshBatchPrimitiveUniformBuffer(StaticMesh, PrimitiveSceneProxy, FeatureLevel);
			// Volumetric self shadow mesh commands need to be generated every frame, as they depend on single frame uniform buffers with self shadow data.
			const bool bSupportsCachingMeshDrawCommands = SupportsCachingMeshDrawCommands(StaticMesh, FeatureLevel) && !PrimitiveSceneProxy->CastsVolumetricTranslucentShadow();

			const FMaterial& Material = Mesh.MaterialRenderProxy->GetIncompleteMaterialWithFallback(FeatureLevel);
			bool bUseSkyMaterial = Material.IsSky();
			bool bUseSingleLayerWaterMaterial = Material.GetShadingModels().HasShadingModel(MSM_SingleLayerWater);
			const bool bIsSubstrateToon = Material.GetShadingModels().HasShadingModel(MSM_Strata) && EnumHasAnyFlags(Material.MaterialGetSubstrateMaterialBsdfFeatures_RenderThread(), ESubstrateBsdfFeature::Toon);
			bool bSupportsNaniteRendering = SupportsNaniteRendering(StaticMesh.VertexFactory, PrimitiveSceneProxy, Mesh.MaterialRenderProxy, FeatureLevel);
			bool bSupportsGPUScene = StaticMesh.VertexFactory->SupportsGPUScene(FeatureLevel);
			bool bUseForWaterInfoTextureDepth = Mesh.bUseForWaterInfoTextureDepth;
			bool bUseForLumenSceneCapture = Mesh.bUseForLumenSurfaceCacheCapture;

			bool bUseAnisotropy = (Material.GetShadingModels().HasAnyShadingModel({MSM_DefaultLit, MSM_ClearCoat}) || bIsSubstrateToon) && Material.MaterialUsesAnisotropy_RenderThread() 
				&& IsOpaqueOrMaskedBlendMode(Material.GetBlendMode())
				&& !Material.MaterialWritesAnisotropyUAVFromBasePass_RenderThread(); // do not schedule the mesh in the anisotropy pass if the material writes to the anisotropy UAV from the base pass.

			uint8 DecalRenderTargetModeMask = 0;
			if (Mesh.IsDecal(FeatureLevel))
			{
				DecalRenderTargetModeMask = DecalRendering::GetDecalRenderTargetModeMask(Material, FeatureLevel);
			}

			Entry.Relevances.Emplace(
				StaticMesh,
				ScreenSize,
				bSupportsCachingMeshDrawCommands,
				bUseSkyMaterial,
				bUseSingleLayerWaterMaterial,
				bUseAnisotropy,
				bSupportsNaniteRendering,
				bSupportsGPUScene,
				bUseForWaterInfoTextureDepth,
				bUseForLumenSceneCapture,
				DecalRenderTargetModeMask,
				FeatureLevel
				);
		}
	}

private:
	FPrimitiveSceneInfo* PrimitiveSceneInfo;
	FStaticMeshSceneExtension::FStaticMeshes& Entry;
	FHitProxyId CurrentHitProxyId;
};

void FStaticMeshSceneExtension::AddStaticMeshes(FRHICommandListBase& RHICmdList)
{
	LLM_SCOPE(ELLMTag::StaticMesh);
	FScenePrimitiveDataRenderer& PrimitiveData = Scene.PrimitiveData;
	const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();

	const auto IdView = PrimitiveData.GetIdView(PrimitiveData.MakeFilter().Dirty(PrimitiveData.PendingAddStaticMeshes));

	// Create a write view that is is valid for (chunk-level) parallelism.
	FStaticMeshesWriteView MeshesView = StaticMeshes.GetWriteView(SceneData::EWriteViewFlags::ParallelAccess);

	// Note: The parallel for ditributes work over chunks, guaranteeing race-free access to each chunk (dirty mask, CoW, etc).
	SceneData::ParallelFor::ForEachId(TEXT("AddStaticMeshes_DrawStaticElements"), IdView, [&MeshesView, &SceneInfos, this](SceneData::FPrimitiveId ScenePrimitiveId)
	{
		SCOPED_NAMED_EVENT(FStaticMeshSceneExtension_AddStaticMeshes_DrawStaticElements, FColor::Magenta);
		FPrimitiveSceneInfo* SceneInfo = SceneInfos[ScenePrimitiveId];
		FStaticMeshes& Entry = MeshesView[ScenePrimitiveId];
		// RemoveStaleDrawState released any previous build before this task launched.
		check(Entry.Meshes.Num() == 0);
		// Lets baked material proxies register this primitive for a rebuild when an elided instance materializes.
		UE::MaterialInstance::FScopedRenderProxyDependent DependencyScope(&Scene, SceneInfo);
		// Cache the primitive's static mesh elements.
		FBatchingSPDI BatchingSPDI(SceneInfo, Entry);
		BatchingSPDI.SetHitProxy(SceneInfo->DefaultDynamicHitProxyId);
		SceneInfo->Proxy->DrawStaticElements(&BatchingSPDI);
		Entry.Meshes.Shrink();
		Entry.Relevances.Shrink();

		check(Entry.Relevances.Num() == Entry.Meshes.Num());
	});

	{
		const ERHIFeatureLevel::Type FeatureLevel = Scene.GetFeatureLevel();
		FOITSceneExtension& OITSceneExtension = Scene.GetExtension<FOITSceneExtension>();

		SCOPED_NAMED_EVENT(FStaticMeshSceneExtension_AddStaticMeshes_UpdateSceneArrays, FColor::Blue);
		FTaskTagScope TaskTagScope(ETaskTag::EParallelRenderingThread);
		for (SceneData::FPrimitiveId ScenePrimitiveId : IdView)
		{
			FPrimitiveSceneInfo* SceneInfo = SceneInfos[ScenePrimitiveId];
			FStaticMeshes& Entry = MeshesView[ScenePrimitiveId];

			// Allocate OIT index buffer where needed
			const bool bAllocateSortedTriangles = OIT::IsSortedTrianglesEnabled(GMaxRHIShaderPlatform) && SceneInfo->Proxy->SupportsSortedTriangles();

			for (int32 MeshIndex = 0; MeshIndex < Entry.Meshes.Num(); MeshIndex++)
			{
				FStaticMeshBatchRelevance& MeshRelevance = Entry.Relevances[MeshIndex];
				FStaticMeshBatch& Mesh = Entry.Meshes[MeshIndex];

				// Cached draw commands bind the material uniform buffer directly and never evaluate it lazily, so a proxy published since the
				// deferred cache update ran this frame (a material instance materialized off the game thread) would bind a null buffer.
				// This is serial and runs before any dynamic collector, so it cannot race the other evaluators.
				Mesh.MaterialRenderProxy->UpdateUniformExpressionCacheIfNeeded(RHICmdList, FeatureLevel);

				// Add the static mesh to the scene's static mesh list.
				const int32 StaticMeshId = AllocateStaticMeshId();
				Mesh.Id = StaticMeshId;
				MeshRelevance.Id = StaticMeshId;

				if (bAllocateSortedTriangles && OIT::IsCompatible(Mesh, FeatureLevel))
				{
					OITSceneExtension.Allocate(RHICmdList, EPrimitiveType(Mesh.Type), Mesh.Elements[0], Mesh.Elements[0].DynamicIndexBuffer);
				}
			}
		}
	}
}

void FStaticMeshSceneExtension::CacheMeshDrawCommands()
{
	SCOPED_NAMED_EVENT(FStaticMeshSceneExtension_CacheMeshDrawCommands, FColor::Emerald);
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(FStaticMeshSceneExtension_CacheMeshDrawCommands);

	QUICK_SCOPE_CYCLE_COUNTER(STAT_CacheMeshDrawCommands);

	FScenePrimitiveDataRenderer& PrimitiveData = Scene.PrimitiveData;

	auto IdView = PrimitiveData.GetIdView(PrimitiveData.MakeFilter()
		.Dirty(PrimitiveData.PendingAddStaticMeshes)
		.Dirty(PrimitiveData.PrimitivesNeedingStaticMeshUpdate));

	// Pre-construct the command info entries serially; the parallel workers only mutate the inner
	// arrays of distinct entries.
	struct FItem
	{
		SceneData::FPrimitiveId ScenePrimitiveId;
		FStaticMeshCommandInfos* StaticMeshCommandInfos;
	};
	TArray<FItem, SceneRenderingAllocator> Items;
	Items.Reserve(IdView.GetUpperBoundCount());

	auto StaticMeshesReadView = StaticMeshes.GetReadView();
	auto PrimitiveSceneInfos = Scene.PrimitiveData.SceneInfos.GetReadView();

	FCommandInfosWriteView CommandInfosView = StaticMeshCommandInfos.GetWriteView();
	for (SceneData::FPrimitiveId ScenePrimitiveId : IdView)
	{
		Items.Emplace(ScenePrimitiveId, &CommandInfosView[ScenePrimitiveId]);
	}
	
	// This reduce stuttering in editor by improving balancing of all the
	// shadermap processing. Keep it as it is for runtime as the requirements are different.
	const int BATCH_SIZE = WITH_EDITOR ? 1 : GMeshDrawCommandsBatchSize;
	const int NumBatches = (Items.Num() + BATCH_SIZE - 1) / BATCH_SIZE;

	auto DoWorkLambda = [this, &Items, &StaticMeshesReadView, &PrimitiveSceneInfos, BATCH_SIZE](FCachedPassMeshDrawListContext& DrawListContext, int32 Index)
	{
		SCOPED_NAMED_EVENT(FStaticMeshSceneExtension_CacheMeshDrawCommand, FColor::Green);

		struct FMeshInfoAndIndex
		{
			int32 ItemIndex;
			int32 MeshIndex;
		};

		TArray<FMeshInfoAndIndex, SceneRenderingAllocator> MeshBatches;
		MeshBatches.Reserve(3 * BATCH_SIZE);

		int LocalNum = FMath::Min((Index * BATCH_SIZE) + BATCH_SIZE, Items.Num());
		for (int32 ItemIndex = (Index * BATCH_SIZE); ItemIndex < LocalNum; ++ItemIndex)
		{
			const FItem& Item = Items[ItemIndex];
			FPrimitiveSceneInfo* SceneInfo = PrimitiveSceneInfos[Item.ScenePrimitiveId];
			const FStaticMeshes& MeshesEntry = StaticMeshesReadView[Item.ScenePrimitiveId];
			FStaticMeshCommandInfos& CommandInfosEntry = *Item.StaticMeshCommandInfos;

			check(CommandInfosEntry.CommandInfos.Num() == 0);
			CommandInfosEntry.CommandInfos.AddDefaulted(EMeshPass::Num * MeshesEntry.Meshes.Num());
			check(CommandInfosEntry.PerMesh.Num() == 0);
			CommandInfosEntry.PerMesh.AddDefaulted(MeshesEntry.Meshes.Num());
			FPrimitiveSceneProxy* SceneProxy = SceneInfo->Proxy;

			// Volumetric self shadow mesh commands need to be generated every frame, as they depend on single frame uniform buffers with self shadow data.
			if (!SceneProxy->CastsVolumetricTranslucentShadow())
			{
				for (int32 MeshIndex = 0; MeshIndex < MeshesEntry.Meshes.Num(); MeshIndex++)
				{
					const FStaticMeshBatch& Mesh = MeshesEntry.Meshes[MeshIndex];
					if (SupportsCachingMeshDrawCommands(Mesh))
					{
						MeshBatches.Add(FMeshInfoAndIndex{ ItemIndex, MeshIndex });
					}
				}
			}
		}

		const int32 NumCommonPassesExpected = 4;	// to avoid reserving too much, account only for heuristically likely passes like depth / velocity / base / something
		DrawListContext.ReserveMemoryForCommands(NumCommonPassesExpected * MeshBatches.Num());

		for (int32 PassIndex = 0; PassIndex < EMeshPass::Num; PassIndex++)
		{
			const EShadingPath ShadingPath = GetFeatureLevelShadingPath(Scene.GetFeatureLevel());
			EMeshPass::Type PassType = (EMeshPass::Type)PassIndex;

			if ((FPassProcessorManager::GetPassFlags(ShadingPath, PassType) & EMeshPassFlags::CachedMeshCommands) != EMeshPassFlags::None)
			{
				FCachedPassMeshDrawListContext::FMeshPassScope MeshPassScope(DrawListContext, PassType);

				FMeshPassProcessor* PassMeshProcessor = FPassProcessorManager::CreateMeshPassProcessor(ShadingPath, PassType, Scene.GetFeatureLevel(), &Scene, nullptr, &DrawListContext);

				if (PassMeshProcessor != nullptr)
				{
					for (const FMeshInfoAndIndex& MeshAndInfo : MeshBatches)
					{
						const FItem& Item = Items[MeshAndInfo.ItemIndex];
						FPrimitiveSceneInfo* SceneInfo = PrimitiveSceneInfos[Item.ScenePrimitiveId];
						const FStaticMeshes& MeshesEntry = StaticMeshesReadView[Item.ScenePrimitiveId];
						FStaticMeshCommandInfos& CommandInfosEntry = *Item.StaticMeshCommandInfos;
						const FStaticMeshBatch& Mesh = MeshesEntry.Meshes[MeshAndInfo.MeshIndex];

						FStaticMeshCommandInfos::FMeshCommandInfoRange& Range = CommandInfosEntry.PerMesh[MeshAndInfo.MeshIndex];

						check(!Range.CommandInfosMask.Get(PassType));

#if WITH_ODSC
						FODSCPrimitiveSceneInfoScope ODSCPrimitiveSceneInfoScope(SceneInfo);
#endif

						uint64 BatchElementMask = ~0ull;
						// NOTE: AddMeshBatch calls FCachedPassMeshDrawListContext::FinalizeCommand
						PassMeshProcessor->AddMeshBatch(Mesh, BatchElementMask, SceneInfo->Proxy);

						FCachedMeshDrawCommandInfo CommandInfo = DrawListContext.GetCommandInfoAndReset();
						if (CommandInfo.StateBucketId != -1)
						{
							static_assert(sizeof(Range.CommandInfosMask) * 8 >= EMeshPass::Num, "CommandInfosMask is too small to contain all mesh passes.");
							Range.CommandInfosMask.Set(PassType);
							Range.CommandInfosBase++;

							int CommandInfoIndex = MeshAndInfo.MeshIndex * EMeshPass::Num + PassType;
							FCachedMeshDrawCommandInfo& CurrentCommandInfo = CommandInfosEntry.CommandInfos[CommandInfoIndex];
							checkf(CurrentCommandInfo.MeshPass == EMeshPass::Num, TEXT("CommandInfos[%d] is not expected to be initialized yet. MeshPass is %d, but expected EMeshPass::Num (%d)."), CommandInfoIndex, CurrentCommandInfo.MeshPass, (int32)EMeshPass::Num);
							CurrentCommandInfo = CommandInfo;
						}
					}

					delete PassMeshProcessor;
				}
			}
		}

		for (int ItemIndex = (Index * BATCH_SIZE); ItemIndex < LocalNum; ++ItemIndex)
		{
			FStaticMeshCommandInfos& CommandInfosEntry = *Items[ItemIndex].StaticMeshCommandInfos;
			int PrefixSum = 0;
			for (int32 MeshIndex = 0; MeshIndex < CommandInfosEntry.PerMesh.Num(); MeshIndex++)
			{
				FStaticMeshCommandInfos::FMeshCommandInfoRange& Range = CommandInfosEntry.PerMesh[MeshIndex];
				if (Range.CommandInfosBase > 0)
				{
					EMeshPass::Type PassType = EMeshPass::DepthPass;
					int NewPrefixSum = PrefixSum;
					for (;;)
					{
						PassType = Range.CommandInfosMask.SkipEmpty(PassType);
						if (PassType == EMeshPass::Num)
						{
							break;
						}

						int CommandInfoIndex = MeshIndex * EMeshPass::Num + PassType;
						checkSlow(CommandInfoIndex >= NewPrefixSum);
						CommandInfosEntry.CommandInfos[NewPrefixSum] = CommandInfosEntry.CommandInfos[CommandInfoIndex];
						NewPrefixSum++;
						PassType = EMeshPass::Type(PassType + 1);
					}

#if DO_GUARD_SLOW
					int NumBits = Range.CommandInfosMask.GetNum();
					check(PrefixSum + NumBits == NewPrefixSum);
					int LastPass = -1;
					for (int32 TestIndex = PrefixSum; TestIndex < NewPrefixSum; TestIndex++)
					{
						int MeshPass = CommandInfosEntry.CommandInfos[TestIndex].MeshPass;
						check(MeshPass > LastPass);
						LastPass = MeshPass;
					}
#endif
					Range.CommandInfosBase = PrefixSum;
					PrefixSum = NewPrefixSum;
				}
			}

			CommandInfosEntry.CommandInfos.SetNum(PrefixSum, EAllowShrinking::No);
			CommandInfosEntry.CommandInfos.Shrink();
		}
	};

	bool bAnyLooseParameterBuffers = false;
	if (GMeshDrawCommandsCacheMultithreaded && FApp::ShouldUseThreadingForPerformance())
	{
		TArray<FCachedPassMeshDrawListContextDeferred> DrawListContexts;
		DrawListContexts.Reserve(NumBatches);
		for(int32 ContextIndex = 0; ContextIndex < NumBatches; ++ContextIndex)
		{
			DrawListContexts.Emplace(Scene);
		}

		ParallelForTemplate(
			NumBatches,
			[&DrawListContexts, &DoWorkLambda, AccessHandle = SceneData::CaptureTaskAccess()](int32 Index)
			{
				FTaskTagScope Scope(ETaskTag::EParallelRenderingThread);
				SceneData::FTaskAccessScope AccessScope(AccessHandle);
				DoWorkLambda(DrawListContexts[Index], Index);
			},
			EParallelForFlags::Unbalanced
		);

		if (NumBatches > 0)
		{
			SCOPED_NAMED_EVENT(DeferredFinalizeMeshDrawCommands, FColor::Emerald);

			TArray<TArray<FCachedMeshDrawCommandInfo>*, SceneRenderingAllocator> CommandInfoArrays;
			CommandInfoArrays.Reserve(Items.Num());
			for (FItem& Item : Items)
			{
				CommandInfoArrays.Add(&Item.StaticMeshCommandInfos->CommandInfos);
			}

			for (int32 Index = 0; Index < NumBatches; ++Index)
			{
				FCachedPassMeshDrawListContextDeferred& DrawListContext = DrawListContexts[Index];
				const int32 Start = Index * BATCH_SIZE;
				const int32 End = FMath::Min((Index * BATCH_SIZE) + BATCH_SIZE, Items.Num());
				DrawListContext.DeferredFinalizeMeshDrawCommands(CommandInfoArrays, Start, End);
				bAnyLooseParameterBuffers |= DrawListContext.HasAnyLooseParameterBuffers();
			}
		}
	}
	else
	{
		FCachedPassMeshDrawListContextImmediate DrawListContext(Scene);
		for (int32 Idx = 0; Idx < NumBatches; Idx++)
		{
			DoWorkLambda(DrawListContext, Idx);
		}
		bAnyLooseParameterBuffers = DrawListContext.HasAnyLooseParameterBuffers();
	}

#if UE_RENDER_TRACING_ENABLED
	if (RenderTracing::IsEnabled(ERenderTracingChannels::MaterialCache))
	{
		for (const FItem& Item : Items)
		{
			RenderTracing::MeshDrawCommandsCached(Scene, *PrimitiveSceneInfos[Item.ScenePrimitiveId], StaticMeshesReadView[Item.ScenePrimitiveId].Meshes, Item.StaticMeshCommandInfos->CommandInfos.Num());
		}
	}
#endif

#if DO_GUARD_SLOW
	{
		static int32 LogCount = 0;
		if (bAnyLooseParameterBuffers && (LogCount++ % 1000) == 0)
		{
			UE_LOGF(LogRenderer, Warning, "One or more Cached Mesh Draw commands use loose parameters. This causes overhead and will break dynamic instancing, potentially reducing performance further. Use Uniform Buffers instead.");
		}
	}
#endif

	if (!FParallelMeshDrawCommandPass::IsOnDemandShaderCreationEnabled())
	{
		FGraphicsMinimalPipelineStateId::InitializePersistentIds();
	}
}

UE::Tasks::FTask FStaticMeshSceneExtension::LaunchCacheMeshDrawCommandsTask(FRDGBuilder& GraphBuilder, TArray<UE::Tasks::FTask>&& Prerequisites, bool bAsyncCacheMeshDrawCommands)
{
	UE::Tasks::FTask CacheMeshDrawCommandsTask;

	auto& PrimitiveData = Scene.PrimitiveData;

	auto StaticMeshUpdateFilter = PrimitiveData.MakeFilter()
		.Dirty(PrimitiveData.PendingAddStaticMeshes)
		.Dirty(PrimitiveData.PrimitivesNeedingStaticMeshUpdate);

	if (PrimitiveData.GetIdView(StaticMeshUpdateFilter).GetUpperBoundCount() > 0)
	{
		auto Params = PrimitiveData.MakeParameters()
			.Read(PrimitiveData.InstanceDataAllocations)
			.Read(PrimitiveData.SceneInfos)
			.Read(PrimitiveData.PendingAddStaticMeshes)
			.Read(PrimitiveData.PrimitivesNeedingStaticMeshUpdate)
			.Read(StaticMeshes)
			.Write(StaticMeshCommandInfos);

		if (FIndirectLightingSceneExtension* IndirectLightingExtension = Scene.GetExtensionPtr<FIndirectLightingSceneExtension>())
		{
			// Cached mesh draw commands embed the indirect lighting cache uniform buffer and select shaders by allocation state.
			Params.Read(IndirectLightingExtension->GetUniformBuffersArray());
			Params.Read(IndirectLightingExtension->GetAllocationsArray());
		}

		CacheMeshDrawCommandsTask = SceneData::AddSetupTask(GraphBuilder, Params,
		{
			.Prerequisites = MoveTemp(Prerequisites),
			.bCondition = bAsyncCacheMeshDrawCommands,
		}, [this]
		{
			CacheMeshDrawCommands();
		});
	}
	return CacheMeshDrawCommandsTask;
}

void FStaticMeshSceneExtension::RemoveCachedMeshDrawCommands(FCommandInfosWriteView& CommandInfosView, SceneData::FPrimitiveId ScenePrimitiveId, const FPrimitiveSceneInfo& PrimitiveSceneInfo)
{
	checkSlow(IsInRenderingThread());

	FStaticMeshCommandInfos& Entry = CommandInfosView[ScenePrimitiveId];

	IF_RENDER_TRACING_ENABLED(RenderTracing::MeshDrawCommandsRemoved(PrimitiveSceneInfo, Entry.CommandInfos.Num()));

	for (int32 CommandIndex = 0; CommandIndex < Entry.CommandInfos.Num(); ++CommandIndex)
	{
		const FCachedMeshDrawCommandInfo& CachedCommand = Entry.CommandInfos[CommandIndex];

		if (CachedCommand.StateBucketId != INDEX_NONE)
		{
			EMeshPass::Type PassIndex = CachedCommand.MeshPass;
			FGraphicsMinimalPipelineStateId CachedPipelineId;

			{
				FStateBucketMap& BucketMap = GetStateBuckets(PassIndex);
				auto& ElementKVP = BucketMap.GetByElementId(CachedCommand.StateBucketId);
				CachedPipelineId = ElementKVP.Key.CachedPipelineId;

				FMeshDrawCommandCount& StateBucketCount = ElementKVP.Value;
				check(StateBucketCount.Num > 0);
				StateBucketCount.Num--;
				if (StateBucketCount.Num == 0)
				{
					BucketMap.RemoveByElementId(CachedCommand.StateBucketId);
				}
			}

			FGraphicsMinimalPipelineStateId::RemovePersistentId(CachedPipelineId);
		}
	}

	Entry.PerMesh.Empty();
	Entry.CommandInfos.Empty();
}

void FStaticMeshSceneExtension::RemoveStaticMeshes(SceneData::FPrimitiveId ScenePrimitiveId, FStaticMeshesWriteView& MeshesView, FCommandInfosWriteView& CommandInfosView, const FPrimitiveSceneInfosReadView& PrimitiveSceneInfos)
{
	{
		FStaticMeshes& Entry = MeshesView[ScenePrimitiveId];

		const bool bDeallocateSortedTriangles = OIT::IsSortedTrianglesEnabled(GMaxRHIShaderPlatform);
		FOITSceneExtension& OITSceneExtension = Scene.GetExtension<FOITSceneExtension>();
		for (int32 MeshIndex = 0; MeshIndex < Entry.Meshes.Num(); MeshIndex++)
		{
			FStaticMeshBatch& Mesh = Entry.Meshes[MeshIndex];

			// Deallocate potential OIT dynamic index buffer
			if (bDeallocateSortedTriangles && Mesh.Elements.Num() > 0)
			{
				OITSceneExtension.Deallocate(Mesh.Elements[0]);
			}

			// Release the scene-wide static mesh id; pairs with the registration in AddStaticMeshes.
			ReleaseStaticMeshId(Mesh.Id);
			Mesh.Id = INDEX_NONE;
		}

		// Remove static meshes from the scene. The Nanite material bins are dropped by FMaterialsSceneExtension,
		// which picks the primitive up either as deleted or through PendingAddStaticMeshes.
		Entry.Meshes.Empty();
		Entry.Relevances.Empty();
	}

	RemoveCachedMeshDrawCommands(CommandInfosView, ScenePrimitiveId, *PrimitiveSceneInfos[ScenePrimitiveId]);
#if RHI_RAYTRACING
	// Note: When moved to its own scene extension, remove friend class FStaticMeshSceneExtension decl in FPrimitiveSceneInfo
	PrimitiveSceneInfos[ScenePrimitiveId]->RemoveCachedRayTracingPrimitives();
#endif
}

UE::Tasks::FTask FStaticMeshSceneExtension::ProcessPendingUpdates(FRDGBuilder& GraphBuilder, TArray<UE::Tasks::FTask>&& Prerequisites, bool bAsyncCacheMeshDrawCommands)
{
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_FStaticMeshSceneExtension_RemoveStaleDrawState);

		FScenePrimitiveDataRenderer& PrimitiveData = Scene.PrimitiveData;
		const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();

		auto Filter = PrimitiveData.MakeFilter()
			.Dirty(PrimitiveData.PendingAddStaticMeshes)
			.Dirty(PrimitiveData.PrimitivesNeedingStaticMeshUpdate);

		FStaticMeshesWriteView MeshesView = StaticMeshes.GetWriteView();
		FCommandInfosWriteView CommandInfosView = StaticMeshCommandInfos.GetWriteView();
		for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
		{
			if (PrimitiveData.PendingAddStaticMeshes.IsDirty(ScenePrimitiveId))
			{
				RemoveStaticMeshes(ScenePrimitiveId, MeshesView, CommandInfosView, SceneInfos);
			}
			else
			{
				// Re-cache only: the meshes stay and just the commands derived from them are rebuilt.
				RemoveCachedMeshDrawCommands(CommandInfosView, ScenePrimitiveId, *SceneInfos[ScenePrimitiveId]);
			}
		}
	}

	auto AddStaticMeshesParams = Scene.PrimitiveData.MakeParameters()
		.Read(Scene.PrimitiveData.SceneInfos)
		.Read(Scene.PrimitiveData.PendingAddStaticMeshes)
		.Write(StaticMeshes);

	// Builds the static meshes of the rebuild set; the re-cache set keeps its meshes and only rebuilds
	// the cached commands derived from them below.
	UE::Tasks::FTask AddStaticMeshesTask = SceneData::AddCommandListSetupTask(GraphBuilder, AddStaticMeshesParams,
	{
		.Prerequisites = MoveTemp(Prerequisites),
		.Priority = UE::Tasks::ETaskPriority::High,
		.bCondition = bAsyncCacheMeshDrawCommands,
	},
		[this](FRHICommandListBase& RHICmdList)
	{
		SCOPED_NAMED_EVENT(StaticMeshUpdate, FColor::Emerald);

		AddStaticMeshes(RHICmdList);
	});

	return AddStaticMeshesTask;
}

void FStaticMeshSceneExtension::UpdateStaticMeshes(TArrayView<FPrimitiveSceneInfo*> SceneInfos)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FStaticMeshSceneExtension_UpdateStaticMeshes);
	TRACE_CPUPROFILER_EVENT_SCOPE(FStaticMeshSceneExtension_UpdateStaticMeshes);

	auto NeedsUpdateRW = Scene.PrimitiveData.PrimitivesNeedingStaticMeshUpdate.GetWriteView();
	for (FPrimitiveSceneInfo* SceneInfo : SceneInfos)
	{
		SceneData::FPrimitiveId ScenePrimitiveId  = SceneInfo->GetSceneDataId();
		if (ScenePrimitiveId.IsValid())
		{
			// The next scene update's re-cache pass releases and rebuilds the stale draw state.
			NeedsUpdateRW.MarkDirty(ScenePrimitiveId);
		}
	}
}

void FStaticMeshSceneExtension::UpdateAllStaticMeshes()
{
	// Console variable callbacks can run at boot, before the Renderer module starts and before any scene exists. GetRendererModule() would start it there.
	IRendererModule* RendererModule = FModuleManager::GetModulePtr<IRendererModule>(TEXT("Renderer"));
	if (!RendererModule)
	{
		return;
	}

	TArray<FScene*> Scenes;
	for (FSceneInterface* SceneInterface : RendererModule->GetAllocatedScenes())
	{
		if (FScene* Scene = SceneInterface->GetRenderScene())
		{
			Scenes.Add(Scene);
		}
	}

	if (Scenes.IsEmpty())
	{
		return;
	}

	// Primitive adds from recreated render states can go through render command pipes; sync them so the update runs after them.
	UE::RenderCommandPipe::FSyncScope SyncScope;

	ENQUEUE_SCENE_UPDATE(UpdateAllStaticMeshes, Scenes)(
		[Scenes = MoveTemp(Scenes)](FRHICommandListImmediate& RHICmdList)
		{
			for (FScene* Scene : Scenes)
			{
				// Adds the primitives the recreated render states queued before marking them, as UpdateStaticMeshesForMaterials does.
				Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);

				TArray<FPrimitiveSceneInfo*> SceneInfos;
				Scene->PrimitiveComponentIdToInfoMap.GenerateValueArray(SceneInfos);
				Scene->GetExtension<FStaticMeshSceneExtension>().UpdateStaticMeshes(SceneInfos);
			}
		});
}

void FStaticMeshSceneExtension::DumpMeshDrawCommandMemoryStats()
{
	SIZE_T TotalCachedMeshDrawCommands = 0;
	SIZE_T TotalStaticMeshCommandInfos = 0;

	struct FPassStats
	{
		SIZE_T CachedMeshDrawCommandBytes = 0;
		SIZE_T PSOBytes = 0;
		SIZE_T ShaderBindingInlineBytes = 0;
		SIZE_T ShaderBindingHeapBytes = 0;
		SIZE_T VertexStreamsInlineBytes = 0;
		SIZE_T DebugDataBytes = 0;
		SIZE_T DrawCommandParameterBytes = 0;
		uint32 NumCommands = 0;
	};

	FPassStats AllPassStats[EMeshPass::Num];
	TArray<bool> StateBucketAccounted[EMeshPass::Num];
	for (int32 PassIndex = 0; PassIndex < EMeshPass::Num; PassIndex++)
	{
		StateBucketAccounted[PassIndex].Empty(GetStateBuckets((EMeshPass::Type)PassIndex).GetMaxIndex());
		StateBucketAccounted[PassIndex].AddZeroed(GetStateBuckets((EMeshPass::Type)PassIndex).GetMaxIndex());
	}

	auto Filter = Scene.PrimitiveData.MakeFilter();

	auto StaticMeshCommandInfosView = StaticMeshCommandInfos.GetReadView();

	// Compute upper bounds for mesh draw commands
	for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(Filter))
	{
		const FStaticMeshSceneExtension::FStaticMeshCommandInfos& CommandInfosEntry = StaticMeshCommandInfosView[ScenePrimitiveId];
		TotalStaticMeshCommandInfos += CommandInfosEntry.PerMesh.GetAllocatedSize() + CommandInfosEntry.CommandInfos.GetAllocatedSize();

		for (int32 CommandIndex = 0; CommandIndex < CommandInfosEntry.CommandInfos.Num(); ++CommandIndex)
		{
			const FCachedMeshDrawCommandInfo& CachedCommand = CommandInfosEntry.CommandInfos[CommandIndex];
			int PassIndex = CachedCommand.MeshPass;
			const FMeshDrawCommand* MeshDrawCommandPtr = nullptr;

			if (CachedCommand.StateBucketId != INDEX_NONE)
			{
				if (!StateBucketAccounted[PassIndex][CachedCommand.StateBucketId])
				{
					StateBucketAccounted[PassIndex][CachedCommand.StateBucketId] = true;
					MeshDrawCommandPtr = &GetStateBuckets((EMeshPass::Type)PassIndex).GetByElementId(CachedCommand.StateBucketId).Key;
				}
			}

			if (MeshDrawCommandPtr)
			{
				const FMeshDrawCommand& MeshDrawCommand = *MeshDrawCommandPtr;
				FPassStats& PassStats = AllPassStats[CachedCommand.MeshPass];
				SIZE_T CommandBytes = sizeof(MeshDrawCommand) + MeshDrawCommand.GetAllocatedSize();
				PassStats.CachedMeshDrawCommandBytes += CommandBytes;
				TotalCachedMeshDrawCommands += MeshDrawCommand.GetAllocatedSize();
				PassStats.PSOBytes += sizeof(MeshDrawCommand.CachedPipelineId);
				PassStats.ShaderBindingInlineBytes += sizeof(MeshDrawCommand.ShaderBindings);
				PassStats.ShaderBindingHeapBytes += MeshDrawCommand.ShaderBindings.GetAllocatedSize();
				PassStats.VertexStreamsInlineBytes += sizeof(MeshDrawCommand.VertexStreams);
				PassStats.DebugDataBytes += MeshDrawCommand.GetDebugDataSize();
				PassStats.DrawCommandParameterBytes += sizeof(MeshDrawCommand.IndexBuffer) + sizeof(MeshDrawCommand.FirstIndex) + sizeof(MeshDrawCommand.NumPrimitives) + sizeof(MeshDrawCommand.NumInstances) + sizeof(MeshDrawCommand.VertexParams); //-V568
				PassStats.NumCommands++;
			}
		}
	}

	for (int32 PassIndex = 0; PassIndex < EMeshPass::Num; PassIndex++)
	{
		TotalCachedMeshDrawCommands += GetStateBuckets((EMeshPass::Type)PassIndex).GetAllocatedSize();
	}

	for (int32 i = 0; i < EMeshPass::Num; i++)
	{
		const FPassStats& PassStats = AllPassStats[i];

		if (PassStats.NumCommands > 0)
		{
			UE_LOGF(LogRenderer, Log, "%ls: %.1fKb for %u CachedMeshDrawCommands", GetMeshPassName((EMeshPass::Type)i), PassStats.CachedMeshDrawCommandBytes / 1024.0f, PassStats.NumCommands);

			if (PassStats.CachedMeshDrawCommandBytes > 1024 && i <= EMeshPass::BasePass)
			{
				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes PSO", PassStats.PSOBytes / (float)PassStats.NumCommands);
				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes ShaderBindingInline", PassStats.ShaderBindingInlineBytes / (float)PassStats.NumCommands);
				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes ShaderBindingHeap", PassStats.ShaderBindingHeapBytes / (float)PassStats.NumCommands);
				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes VertexStreamsInline", PassStats.VertexStreamsInlineBytes / (float)PassStats.NumCommands);
				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes DebugData", PassStats.DebugDataBytes / (float)PassStats.NumCommands);
				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes DrawCommandParameters", PassStats.DrawCommandParameterBytes / (float)PassStats.NumCommands);

				const SIZE_T Other = PassStats.CachedMeshDrawCommandBytes -
					(PassStats.PSOBytes +
					PassStats.ShaderBindingInlineBytes +
					PassStats.ShaderBindingHeapBytes +
					PassStats.VertexStreamsInlineBytes +
					PassStats.DebugDataBytes +
					PassStats.DrawCommandParameterBytes);

				UE_LOGF(LogRenderer, Log, "     avg %.1f bytes Other", Other / (float)PassStats.NumCommands);
			}
		}
	}

	UE_LOGF(LogRenderer, Log, "sizeof(FMeshDrawCommand) %zu", sizeof(FMeshDrawCommand));
	UE_LOGF(LogRenderer, Log, "Total cached MeshDrawCommands %.3fMb", TotalCachedMeshDrawCommands / 1024.0f / 1024.0f);
	UE_LOGF(LogRenderer, Log, "Primitive StaticMeshCommandInfos %.1fKb", TotalStaticMeshCommandInfos / 1024.0f);
	UE_LOGF(LogRenderer, Log, "PSO persistent Id table %.1fKb %d elements", FGraphicsMinimalPipelineStateId::GetPersistentIdTableSize() / 1024.0f, FGraphicsMinimalPipelineStateId::GetPersistentIdNum());
	UE_LOGF(LogRenderer, Log, "PSO one frame Id %.1fKb", FGraphicsMinimalPipelineStateId::GetLocalPipelineIdTableSize() / 1024.0f);
}
