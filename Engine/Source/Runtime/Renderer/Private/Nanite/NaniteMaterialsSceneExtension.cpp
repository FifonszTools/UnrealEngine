// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NaniteMaterialsSceneExtension.h"

#include "Async/ParallelFor.h"
#include "ComponentRecreateRenderStateContext.h"
#include "IndirectLightingSceneExtension.h"
#include "LogRenderer.h"
#include "Lumen/LumenSceneCardCapture.h"
#include "MaterialCache/MaterialCacheMeshProcessor.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/App.h"
#include "NaniteDrawList.h"
#include "NaniteSceneProxy.h"
#include "NaniteShading.h"
#include "PrimitiveTracing.h"
#include "RenderUtils.h"
#include "ScenePrivate.h"
#include "SpanAllocatorStatsSceneContext.h"

#if WITH_ODSC
#include "ODSC/ODSCManager.h"
#endif

static TAutoConsoleVariable<int32> CVarNaniteMaterialDataBufferMinSizeBytes(
	TEXT("r.Nanite.MaterialBuffers.MaterialDataMinSizeBytes"),
	4 * 1024,
	TEXT("The smallest size (in bytes) of the Nanite material data buffer."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarNanitePrimitiveMaterialDataBufferMinSizeBytes(
	TEXT("r.Nanite.MaterialBuffers.PrimitiveDataMinSizeBytes"),
	4 * 1024,
	TEXT("The smallest size (in bytes) of the Nanite per-primitive material data buffer."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarNaniteMaterialBufferAsyncUpdates(
	TEXT("r.Nanite.MaterialBuffers.AsyncUpdates"),
	true,
	TEXT("When non-zero, Nanite material data buffer updates are updated asynchronously."),
	ECVF_RenderThreadSafe
);

static int32 GNaniteMaterialBufferForceFullUpload = 0;
static FAutoConsoleVariableRef CVarNaniteMaterialBufferForceFullUpload(
	TEXT("r.Nanite.MaterialBuffers.ForceFullUpload"),
	GNaniteMaterialBufferForceFullUpload,
	TEXT("0: Do not force a full upload.\n")
	TEXT("1: Force one full upload on the next update.\n")
	TEXT("2: Force a full upload every frame."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarNaniteMaterialBufferDefrag(
	TEXT("r.Nanite.MaterialBuffers.Defrag"),
	true,
	TEXT("Whether or not to allow defragmentation of the Nanite material data buffer."),
	ECVF_RenderThreadSafe
);

static int32 GNaniteMaterialBufferForceDefrag = 0;
static FAutoConsoleVariableRef CVarNaniteMaterialBufferDefragForce(
	TEXT("r.Nanite.MaterialBuffers.Defrag.Force"),
	GNaniteMaterialBufferForceDefrag,
	TEXT("0: Do not force a full defrag.\n")
	TEXT("1: Force one full defrag on the next update.\n")
	TEXT("2: Force a full defrag every frame."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<float> CVarNaniteMaterialBufferDefragLowWaterMark(
	TEXT("r.Nanite.MaterialBuffers.Defrag.LowWaterMark"),
	0.375f,
	TEXT("Ratio of used to allocated memory at which to decide to defrag the Nanite material data buffer."),
	ECVF_RenderThreadSafe
);

static bool GNaniteClothRasterBins = true;
static FAutoConsoleVariableRef CVarNaniteClothRasterBins(
	TEXT("r.Nanite.Cloth.RasterBins"),
	GNaniteClothRasterBins,
	TEXT("Whether material sections with Nanite cloth rasterize in the cloth raster bins (the raster shaders' cloth permutation). ")
	TEXT("When false, they rasterize in the skinned bins and render skinned (their shading still evaluates cloth): for measuring ")
	TEXT("the cost of the cloth code in the raster shaders."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable*)
	{
		FGlobalComponentRecreateRenderStateContext Context;
	}),
	ECVF_RenderThreadSafe);

static int32 GNaniteMaterialBinCacheParallel = 1;
static FAutoConsoleVariableRef CVarNaniteCacheMaterialBinsParallel(
	TEXT("r.Nanite.CacheMaterialBinsParallel"),
	GNaniteMaterialBinCacheParallel,
	TEXT("Enable parallel caching of raster and shading bins for Nanite materials. 0=disabled, 1=enabled (default)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<bool> CVarNaniteCacheMaterialBinsAsync(
	TEXT("r.Nanite.CacheMaterialBinsAsync"),
	true,
	TEXT("Whether to cache raster and shading bins for Nanite materials in an async task."),
	ECVF_RenderThreadSafe);

#if WITH_EDITOR || WITH_ODSC
static TAutoConsoleVariable<bool> CVarNaniteRefreshStaleMaterialUB(
	TEXT("r.Nanite.MaterialBins.RefreshStaleMaterialUB"),
	true,
	TEXT("Whether to re-cache Nanite material bins that reference a material uniform buffer released by a shader recompile."),
	ECVF_RenderThreadSafe);
#endif

extern TAutoConsoleVariable<int32> CVarVirtualShadowMapNaniteAllowTessellationDirectional;
extern TAutoConsoleVariable<int32> CVarVirtualShadowMapNaniteAllowTessellationLocal;
static bool ShouldForceNaniteDisplacementFallback()
{
	return CVarVirtualShadowMapNaniteAllowTessellationDirectional.GetValueOnAnyThread() == 0 ||
		CVarVirtualShadowMapNaniteAllowTessellationLocal.GetValueOnAnyThread() == 0;
}

BEGIN_SHADER_PARAMETER_STRUCT(FNaniteMaterialsParameters, RENDERER_API)
	SHADER_PARAMETER(uint32, PrimitiveMaterialElementStride)
	SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, PrimitiveMaterialData)
	SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, MaterialData)
END_SHADER_PARAMETER_STRUCT()

DECLARE_SCENE_UB_STRUCT(FNaniteMaterialsParameters, NaniteMaterials, RENDERER_API)

namespace Nanite
{

static void GetDefaultMaterialsParameters(FNaniteMaterialsParameters& OutParameters, FRDGBuilder& GraphBuilder)
{
	auto DefaultBuffer = GraphBuilder.CreateSRV(GSystemTextures.GetDefaultByteAddressBuffer(GraphBuilder, 4u));
	OutParameters.PrimitiveMaterialElementStride = 0;
	OutParameters.PrimitiveMaterialData = DefaultBuffer;
	OutParameters.MaterialData = DefaultBuffer;
}


IMPLEMENT_SCENE_EXTENSION(FMaterialsSceneExtension);

bool FMaterialsSceneExtension::ShouldCreateExtension(FScene& InScene)
{
	return DoesRuntimeSupportNanite(GetFeatureLevelShaderPlatform(InScene.GetFeatureLevel()), true, true);
}

FMaterialsSceneExtension::FMaterialsSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, PrimitiveBins(InScene.PrimitiveData)
	, PrimitivesNeedingBinUpdate(InScene.PrimitiveData, TEXT("Nanite.PrimitivesNeedingBinUpdate"))
{
}

void FMaterialsSceneExtension::InitExtension(FScene& InScene)
{
#if NANITE_MATERIALS_USE_TLSF_ALLOCATOR
	// Size the TLSF-backed material buffer from the Nanite min-size CVar (dwords) rather than the GPUScene default.
	MaterialBufferAllocator.SetInitialMaxElements(FMath::Max(1, CVarNaniteMaterialDataBufferMinSizeBytes.GetValueOnAnyThread() / 4));
#endif

	const EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform(InScene.GetFeatureLevel());

	for (int32 NanitePass = 0; NanitePass < ENaniteMeshPass::Num; ++NanitePass)
	{
		const bool bBasePass = (ENaniteMeshPass::Type)NanitePass == ENaniteMeshPass::BasePass;	// Only basepass for now
		ShadingPipelines[NanitePass].Init(UseNaniteBindlessShading(ShaderPlatform) && bBasePass);
	}

	// Determine if we want to be initially enabled or disabled
	const bool bNaniteEnabled = UseNanite(ShaderPlatform);
	SetEnabled(bNaniteEnabled);

#if SPAN_ALLOCATOR_STATS
	// Surface the material buffer allocator in the SpanAllocator.Stats overlay (1 element = 1 dword). The allocators
	// are stable members, so they unregister themselves on destruction.
	FName SceneContext;
	bool bPrimaryScene = false;
	SpanAllocatorStats::GetSceneContext(InScene, SceneContext, bPrimaryScene);
	MaterialBufferAllocator.RegisterForStats(TEXT("Nanite.MaterialData"), sizeof(uint32), SceneContext, bPrimaryScene);
#if WITH_EDITOR
	HitProxyIDAllocator.RegisterForStats(TEXT("Nanite.HitProxyID"), sizeof(uint32), SceneContext, bPrimaryScene);
#endif
#endif
}

void FMaterialsSceneExtension::ReloadNaniteFixedFunctionBins()
{
	for (int32 NanitePass = 0; NanitePass < ENaniteMeshPass::Num; ++NanitePass)
	{
		RasterPipelines[NanitePass].ReloadFixedFunctionBins();
	}
}

TConstArrayView<FNaniteShadingBin> FMaterialsSceneExtension::GetNaniteShadingBins(SceneData::FPrimitiveId ScenePrimitiveId, ENaniteMeshPass::Type MeshPass) const
{
	if (PrimitiveBins.Contains(ScenePrimitiveId))
	{
		return PrimitiveBins[ScenePrimitiveId].ShadingBins[MeshPass];
	}
	return {};
}

bool FMaterialsSceneExtension::GetNaniteRasterBinsRenderCustomDepth(SceneData::FPrimitiveId ScenePrimitiveId) const
{
	return NaniteRasterBinsRenderCustomDepth.IsValidIndex(ScenePrimitiveId) && NaniteRasterBinsRenderCustomDepth[ScenePrimitiveId];
}

void FMaterialsSceneExtension::SetNaniteRasterBinsRenderCustomDepth(SceneData::FPrimitiveId ScenePrimitiveId, bool bValue)
{
	NaniteRasterBinsRenderCustomDepth.PadToId(ScenePrimitiveId);
	NaniteRasterBinsRenderCustomDepth[ScenePrimitiveId] = bValue;
}

void FMaterialsSceneExtension::RefreshNaniteRasterBins(FMaterialsPrimitiveBins& Bins, SceneData::FPrimitiveId ScenePrimitiveId, bool bShouldRenderCustomDepth)
{
	if (bShouldRenderCustomDepth == GetNaniteRasterBinsRenderCustomDepth(ScenePrimitiveId))
	{
		return;
	}

	FNaniteRasterPipelines& BasePassRasterPipelines = RasterPipelines[ENaniteMeshPass::BasePass];
	for (const FNaniteRasterBin& RasterBin : Bins.RasterBins[ENaniteMeshPass::BasePass])
	{
		if (bShouldRenderCustomDepth)
		{
			BasePassRasterPipelines.RegisterBinForCustomPass(RasterBin.BinIndex);
		}
		else
		{
			BasePassRasterPipelines.UnregisterBinForCustomPass(RasterBin.BinIndex);
		}
	}

	SetNaniteRasterBinsRenderCustomDepth(ScenePrimitiveId, bShouldRenderCustomDepth);
}

static void BuildNaniteMaterialBins(FScene* Scene, FPrimitiveSceneInfo* PrimitiveSceneInfo, bool bLumenEnabled, FNaniteMaterialListContext& MaterialListContext)
{
	FPrimitiveSceneProxy* Proxy = PrimitiveSceneInfo->Proxy;
	if (Proxy->IsNaniteMesh())
	{
		FSceneProxyBase* NaniteProxy = static_cast<FSceneProxyBase*>(Proxy);

		float WPODistance;
		const bool bHasWPODistance = NaniteProxy->GetInstanceWorldPositionOffsetDisableDistance(WPODistance);
		const float PixelProgrammableDistance = NaniteProxy->GetPixelProgrammableDistance();
		const float DisplacementFadeOutSize = NaniteProxy->GetMaterialDisplacementFadeOutSize();
		const bool bAnyPixelProgrammableMaterial = NaniteProxy->HasPixelProgrammableRaster();
		const bool bForceNaniteDisplacementFallback = ShouldForceNaniteDisplacementFallback();

		TArray<Nanite::FSceneProxyBase::FMaterialSection>& NaniteMaterialSections = NaniteProxy->GetMaterialSections();
		if (NaniteMaterialSections.Num() > 0)
		{
			for (int32 MeshPassIndex = 0; MeshPassIndex < ENaniteMeshPass::Num; ++MeshPassIndex)
			{
				switch (MeshPassIndex)
				{
					case ENaniteMeshPass::LumenCardCapture:
					{
						if (!LumenScene::HasPrimitiveNaniteMeshBatches(Proxy) || !bLumenEnabled)
						{
							continue;
						}
						break;
					}
					case ENaniteMeshPass::MaterialCache:
					{
						if (!Proxy->SupportsMaterialCache())
						{
							continue;
						}
						break;
					}
				}

				FNaniteMaterialListContext::FDeferredPipelines& PipelinesCommand = MaterialListContext.DeferredPipelines[MeshPassIndex].Emplace_GetRef();
				PipelinesCommand.PrimitiveSceneInfo = PrimitiveSceneInfo;

				for (int32 MaterialSectionIndex = 0; MaterialSectionIndex < NaniteMaterialSections.Num(); ++MaterialSectionIndex)
				{
					FSceneProxyBase::FMaterialSection& MaterialSection = NaniteMaterialSections[MaterialSectionIndex];
					check(MaterialSection.RasterMaterialProxy != nullptr);
					check(MaterialSection.ShadingMaterialProxy != nullptr);

					FNaniteMaterialListContext::FMaterialSectionData& MaterialSectionData = PipelinesCommand.MaterialSectionData.Emplace_GetRef();

					FNaniteRasterPipeline& RasterPipeline = MaterialSectionData.RasterPipeline;
					RasterPipeline.RasterMaterial = MaterialSection.RasterMaterialProxy;

					RasterPipeline.bTranslucent |= MaterialSection.bTranslucent;
					RasterPipeline.bIsTwoSided = !!MaterialSection.MaterialRelevance.bTwoSided;
					RasterPipeline.bCastShadow = MaterialSection.bCastShadow;

					// Spline and Skinned mesh are mutually exclusive
					RasterPipeline.bSkinnedMesh = NaniteProxy->IsSkinnedMesh();
					if (RasterPipeline.bSkinnedMesh)
					{
						RasterPipeline.bSplineMesh = false;
						RasterPipeline.bCloth = MaterialSection.bCloth && GNaniteClothRasterBins;
					}
					else
					{
						RasterPipeline.bSplineMesh = NaniteProxy->IsSplineMesh();
					}

					RasterPipeline.bWPOEnabled = MaterialSection.MaterialRelevance.bUsesWorldPositionOffset;
					RasterPipeline.bDisplacementEnabled = MaterialSection.MaterialRelevance.bUsesDisplacement;
					RasterPipeline.bPerPixelEval = MaterialSection.MaterialRelevance.bMasked || MaterialSection.MaterialRelevance.bUsesPixelDepthOffset;
					RasterPipeline.bVertexUVs = RasterPipeline.bPerPixelEval && (MaterialSection.MaterialRelevance.bUsesVertexInterpolator || MaterialSection.MaterialRelevance.bUsesCustomizedUVs);
					RasterPipeline.bFirstPersonLerp = MaterialSection.MaterialRelevance.bUsesFirstPersonInterpolation;

					RasterPipeline.DisplacementScaling = MaterialSection.DisplacementScaling;
					RasterPipeline.DisplacementFadeRange = MaterialSection.DisplacementFadeRange;

					RasterPipeline.bHasWPODistance = RasterPipeline.bWPOEnabled && !MaterialSection.bAlwaysEvaluateWPO && bHasWPODistance;
					RasterPipeline.bHasPixelDistance = RasterPipeline.bPerPixelEval && PixelProgrammableDistance > 0.0f;
					RasterPipeline.bHasDisplacementFadeOut = RasterPipeline.bDisplacementEnabled && DisplacementFadeOutSize > 0.0f;
					RasterPipeline.bRequiresDisplacementFallback = RasterPipeline.bDisplacementEnabled && bForceNaniteDisplacementFallback;

					// If the proxy has both pixel programmable distance and WPO disable distance, and the pixel distance is shorter,
					// then treat the pipeline as if it has no WPO distance. Fallback raster is chosen for the whole cluster, which
					// can have multiple associated raster bins. It's easier and more performant to branch over WPO than to push out
					// pixel programmable distances to fix visual issues, so we opt for the former.
					if (RasterPipeline.bHasWPODistance &&
						PixelProgrammableDistance > 0.0f &&
						PixelProgrammableDistance < WPODistance &&
						bAnyPixelProgrammableMaterial)
					{
						RasterPipeline.bHasWPODistance = false;
					}

					// Check if the raster pipeline is still compiling it's PSOs
					RasterPipeline.IsPSOPrecaching(Scene->GetFeatureLevel(), MaterialSectionData.RasterAsyncPSOCompilationEvents);

					FNaniteShadingPipeline& TriangleShadingPipeline = MaterialSectionData.TriangleShadingPipeline;
					if (RasterPipeline.bTranslucent)
					{
						check(!MaterialSection.bHasVoxels); // TODO: Not implemented
						bool bLoaded = LoadTranslucencyPassPipeline(*Scene, NaniteProxy, MaterialSection, RasterPipeline);
					}
					else
					{
						switch (MeshPassIndex)
						{
							case ENaniteMeshPass::BasePass:
							{
								bool bLoaded = LoadBasePassPipeline(*Scene, NaniteProxy, MaterialSection, false, false, TriangleShadingPipeline);
								check(bLoaded);

								FNaniteShadingPipeline& VoxelShadingPipeline = MaterialSectionData.VoxelShadingPipeline;
								if (MaterialSection.bHasVoxels)
								{
									LoadBasePassPipeline(*Scene, NaniteProxy, MaterialSection, true, false, VoxelShadingPipeline);
								}

								FNaniteShadingPipeline& CurveShadingPipeline = MaterialSectionData.CurveShadingPipeline;
								if (MaterialSection.bHasCurves)
								{
									LoadBasePassPipeline(*Scene, NaniteProxy, MaterialSection, false, true, CurveShadingPipeline);
								}
								break;
							}
							case ENaniteMeshPass::LumenCardCapture:
							{
								LoadLumenCardPipeline(*Scene, NaniteProxy, MaterialSection, TriangleShadingPipeline, MaterialSectionData.TriangleShadingAsyncPSOCompilationEvents);
								break;
							}
							case ENaniteMeshPass::MaterialCache:
							{
								LoadMaterialCacheNaniteShadingPipeline(*Scene, NaniteProxy, MaterialSection, TriangleShadingPipeline);
								break;
							}
						}
					} // Translucent
				}
			}
		}
	}
}

void FMaterialsSceneExtension::CacheNaniteMaterialBins(TConstArrayView<FPrimitiveSceneInfo*> SceneInfos)
{
	SCOPED_NAMED_EVENT(FPrimitiveSceneInfo_CacheNaniteMaterialBins, FColor::Emerald);
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(FPrimitiveSceneInfo_CacheNaniteMaterialBins);
	QUICK_SCOPE_CYCLE_COUNTER(STAT_CacheNaniteMaterialBins);

	const bool bNaniteEnabled = DoesPlatformSupportNanite(Scene.GetShaderPlatform());
	if (bNaniteEnabled)
	{
		const bool bLumenEnabled = DoesPlatformSupportLumenGI(GetFeatureLevelShaderPlatform(Scene.GetFeatureLevel()));

		TArray<FNaniteMaterialListContext, TInlineAllocator<8>> MaterialListContexts;

		if (GNaniteMaterialBinCacheParallel && FApp::ShouldUseThreadingForPerformance())
		{
			ParallelForWithTaskContext(
				MaterialListContexts,
				SceneInfos.Num(),
				[this, &SceneInfos, bLumenEnabled](FNaniteMaterialListContext& Context, int32 Index)
				{
					FTaskTagScope Scope(ETaskTag::EParallelRenderingThread);
					BuildNaniteMaterialBins(&Scene, SceneInfos[Index], bLumenEnabled, Context);
				}
			);
		}
		else
		{
			FNaniteMaterialListContext& MaterialListContext = MaterialListContexts.AddDefaulted_GetRef();
			for (FPrimitiveSceneInfo* PrimitiveSceneInfo : SceneInfos)
			{
				BuildNaniteMaterialBins(&Scene, PrimitiveSceneInfo, bLumenEnabled, MaterialListContext);
			}
		}

		if (MaterialListContexts.Num() > 0)
		{
			SCOPED_NAMED_EVENT(NaniteMaterialListApply, FColor::Emerald);
			for (FNaniteMaterialListContext& Context : MaterialListContexts)
			{
				Context.Apply(Scene, *this);
			}
		}

		// Primitive and material relevance
		{
			SCOPED_NAMED_EVENT(NaniteComputeRelevance, FColor::Orange);
			GetShadingPipelines(ENaniteMeshPass::BasePass).ComputeRelevance();
		}

		GetShadingPipelines(ENaniteMeshPass::BasePass).bBuildCommands = true;
		GetShadingPipelines(ENaniteMeshPass::LumenCardCapture).bBuildCommands = true;
		GetShadingPipelines(ENaniteMeshPass::MaterialCache).bBuildCommands = true;
	}
}

UE::Tasks::FTask FMaterialsSceneExtension::CacheNaniteMaterialBins(
	FRDGBuilder& GraphBuilder,
	TConstArrayView<FPrimitiveSceneInfo*> SceneInfos,
	const UE::Tasks::FTask& UpdateUniformExpressionsTask,
	bool bAsync)
{
	auto Params = Scene.PrimitiveData.MakeParameters()
		.Write(PrimitiveBins);

	if (FIndirectLightingSceneExtension* IndirectLightingExtension = Scene.GetExtensionPtr<FIndirectLightingSceneExtension>())
	{
		// Nanite base pass pipeline embeds the indirect lighting cache uniform buffer
		Params.Read(IndirectLightingExtension->GetUniformBuffersArray())
			.Read(IndirectLightingExtension->GetAllocationsArray());
	}

	// Loading a shading pipeline copies the material's uniform buffer out of its uniform expression cache.
	return ::SceneData::AddSetupTask(GraphBuilder, Params,
		{ .Prerequisites = { UpdateUniformExpressionsTask }, .bCondition = bAsync },
		[this, SceneInfos]
	{
		CacheNaniteMaterialBins(SceneInfos);
	});
}

void FMaterialsSceneExtension::RemoveCachedNaniteMaterialBins(FPrimitiveBinsWriteView& BinsView, SceneData::FPrimitiveId ScenePrimitiveId, const FPrimitiveSceneInfo* PrimitiveSceneInfo)
{
	// The callers filter on registration, only Nanite primitives register bins.
	check(BinsView.Contains(ScenePrimitiveId));
	check(PrimitiveSceneInfo->Proxy->IsNaniteMesh());

	const bool bRenderCustomDepth = GetNaniteRasterBinsRenderCustomDepth(ScenePrimitiveId);

	// Unregister each bin from the pipelines/visibility, then reset the entry.
	Nanite::FMaterialsPrimitiveBins& Bins = BinsView[ScenePrimitiveId];

	for (int32 MeshPassIndex = 0; MeshPassIndex < ENaniteMeshPass::Num; ++MeshPassIndex)
	{
		ENaniteMeshPass::Type MeshPassType = (ENaniteMeshPass::Type)MeshPassIndex;
		FNaniteRasterPipelines& PassRasterPipelines = GetRasterPipelines(MeshPassType);
		FNaniteShadingPipelines& PassShadingPipelines = GetShadingPipelines(MeshPassType);
		FNaniteVisibility& PassVisibility = GetVisibility(MeshPassType);

		TArray<FNaniteRasterBin>& NanitePassRasterBins = Bins.RasterBins[MeshPassIndex];
		for (int32 RasterBinIndex = 0; RasterBinIndex < NanitePassRasterBins.Num(); ++RasterBinIndex)
		{
			const FNaniteRasterBin& RasterBin = NanitePassRasterBins[RasterBinIndex];
			if (MeshPassType == ENaniteMeshPass::BasePass && bRenderCustomDepth)
			{
				// need to unregister these bins for custom pass first
				PassRasterPipelines.UnregisterBinForCustomPass(RasterBin.BinIndex);
			}
			PassRasterPipelines.Unregister(RasterBin);
		}

		TArray<FNaniteShadingBin>& NanitePassShadingBins = Bins.ShadingBins[MeshPassIndex];
		for (int32 ShadingBinIndex = 0; ShadingBinIndex < NanitePassShadingBins.Num(); ++ShadingBinIndex)
		{
			const FNaniteShadingBin& ShadingBin = NanitePassShadingBins[ShadingBinIndex];
			IF_RENDER_TRACING_ENABLED(RenderTracing::NaniteShadingBinUnregistered(*PrimitiveSceneInfo, PassShadingPipelines, ShadingBin, MeshPassIndex));
			PassShadingPipelines.Unregister(ShadingBin);
		}

		// Need to rebuild the shading commands list
		PassShadingPipelines.bBuildCommands = true;

		PassVisibility.RemoveReferences(PrimitiveSceneInfo);

		NanitePassRasterBins.Reset();
		NanitePassShadingBins.Reset();
		Bins.MaterialSlots[MeshPassIndex].Reset();
	}

	SetNaniteRasterBinsRenderCustomDepth(ScenePrimitiveId, false);
}

#if WITH_EDITOR || WITH_ODSC

void FMaterialsSceneExtension::MarkPrimitivesWithStaleMaterialBins()
{
	check(IsInRenderingThread());

#if !WITH_EDITOR
	// Outside the editor an ODSC update is the only release that is not followed by a render state recreate.
	if (!FODSCManager::IsODSCActive())
	{
		return;
	}
#endif

	if (!CVarNaniteRefreshStaleMaterialUB.GetValueOnRenderThread())
	{
		return;
	}

	// Releasing a buffer is the only way a cached pointer can go stale, so in the common case where nothing has been
	// released since the last update this costs a single compare, and neither the scan nor the task wait below happen.
	const uint32 ReleasedSerialNumber = FMaterialRenderProxy::GetReleasedUniformBufferSerialNumber();
	if (ReleasedSerialNumber == LastReleasedUniformBufferSerialNumber)
	{
		return;
	}
	LastReleasedUniformBufferSerialNumber = ReleasedSerialNumber;

#if UE_RENDER_TRACING_ENABLED
	const uint64 TraceScanID = RenderTracing::NaniteStaleBinScan(ReleasedSerialNumber);
#endif

	SCOPED_NAMED_EVENT(FMaterialsSceneExtension_MarkStaleNaniteMaterialBins, FColor::Orange);
	QUICK_SCOPE_CYCLE_COUNTER(STAT_MarkStaleNaniteMaterialBins);

	// Reads the material proxies' uniform expression caches, so it has to follow the update kicked off at the top of
	// UpdateAllPrimitiveSceneInfos.
	Scene.GetUpdateUniformExpressionsTask().Wait();

	const ERHIFeatureLevel::Type FeatureLevel = Scene.GetFeatureLevel();

	// Comparing the pointer rather than FMaterialRenderProxy::GetExpressionCacheSerialNumber: the serial is also bumped
	// by re-caches that update the buffer in place, which leave the cached pointer perfectly valid.
	TSet<int32> StaleBinIds;
	for (int32 MeshPassIndex = 0; MeshPassIndex < ENaniteMeshPass::Num; ++MeshPassIndex)
	{
		const FNaniteShadingPipelineMap& PipelineMap = ShadingPipelines[MeshPassIndex].GetShadingPipelineMap();
		for (auto Iter = PipelineMap.begin(); Iter != PipelineMap.end(); ++Iter)
		{
			const FNaniteShadingPipelines::FShadingId ShadingId = Iter.GetElementId();
			const FNaniteShadingEntry& ShadingEntry = PipelineMap.GetByElementId(ShadingId).Value;
			const FNaniteShadingPipeline* ShadingPipeline = ShadingEntry.ShadingPipeline.Get();

			// Passes other than the base pass never populate MaterialUB, so they have nothing to go stale.
			if (ShadingPipeline == nullptr || ShadingPipeline->MaterialUB == nullptr || ShadingPipeline->MaterialProxy == nullptr)
			{
				continue;
			}

			const FRHIUniformBuffer* CurrentUniformBuffer = ShadingPipeline->MaterialProxy->UniformExpressionCache[FeatureLevel].UniformBuffer.GetReference();
			if (ShadingPipeline->MaterialUB != CurrentUniformBuffer)
			{
				StaleBinIds.Add(ShadingId.GetIndex());
				IF_RENDER_TRACING_ENABLED(RenderTracing::NaniteStaleShadingBin(TraceScanID, MeshPassIndex, ShadingId.GetIndex(), ShadingEntry, CurrentUniformBuffer));
			}
		}
	}

	if (StaleBinIds.IsEmpty())
	{
		return;
	}

	// Only reached after a material recompile released a buffer out from under us, so the walk over every primitive
	// holding bins is rare enough to not be worth a reverse mapping.
	FScenePrimitiveDataRenderer& ScenePrimitiveData = Scene.PrimitiveData;
	auto Filter = ScenePrimitiveData.MakeFilter().All(PrimitiveBins);
#if UE_RENDER_TRACING_ENABLED
	const auto TraceSceneInfos = ScenePrimitiveData.SceneInfos.GetReadView();
#endif

	int32 NumMarked = 0;
	for (SceneData::FPrimitiveId ScenePrimitiveId : ScenePrimitiveData.GetIdView(Filter))
	{
		if (ScenePrimitiveData.DirtyState.IsDeleted(ScenePrimitiveId))
		{
			continue;
		}

		const FMaterialsPrimitiveBins& Bins = PrimitiveBins[ScenePrimitiveId];
		for (int32 MeshPassIndex = 0; MeshPassIndex < ENaniteMeshPass::Num; ++MeshPassIndex)
		{
			bool bMarked = false;
			for (const FNaniteShadingBin& ShadingBin : Bins.ShadingBins[MeshPassIndex])
			{
				if (StaleBinIds.Contains(ShadingBin.BinId))
				{
					PrimitivesNeedingBinUpdate.MarkDirty(ScenePrimitiveId);
					IF_RENDER_TRACING_ENABLED(RenderTracing::NaniteStaleBinPrimitiveMarked(TraceScanID, *TraceSceneInfos[ScenePrimitiveId], MeshPassIndex, ShadingBin.BinId));
					++NumMarked;
					bMarked = true;
					break;
				}
			}

			if (bMarked)
			{
				break;
			}
		}
	}

	UE_LOGF(LogRenderer, Log,
		"Nanite: re-caching material bins for %d primitive(s) across %d shading bin(s) left holding a released material uniform buffer.",
		NumMarked, StaleBinIds.Num());
}

#endif // WITH_EDITOR || WITH_ODSC

void FMaterialsSceneExtension::WaitForCacheMaterialBinsTask() const
{
	CSV_SCOPED_SET_WAIT_STAT(CacheNaniteMaterialBins);
	TaskHandles[CacheMaterialBinsTask].Wait();
}

ISceneExtensionUpdater* FMaterialsSceneExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

ISceneExtensionRenderer* FMaterialsSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	// We only need to create renderers when we're enabled
	if (!IsEnabled())
	{
		return nullptr;
	}

	return new FRenderer(InSceneRenderer, *this);
}

void FMaterialsSceneExtension::MarkCompletedStaticMeshUpdate(const SceneData::FPrimitiveId ScenePrimitiveId)
{
	check(IsInRenderingThread());
	if (Scene.PrimitiveData.IsValidIndex(ScenePrimitiveId))
	{
		CompletedStaticMeshUpdates.SetAndPad(ScenePrimitiveId, Scene.PrimitiveData.GetMaxId());
	}
}

#if WITH_EDITOR

FRDGBufferRef FMaterialsSceneExtension::CreateHitProxyIDBuffer(FRDGBuilder& GraphBuilder) const
{
	TaskHandles[UpdateHitProxyIDsTask].Wait();

	FRDGBufferRef Buffer;
	if (HitProxyIDs.Num() > 0)
	{
		Buffer = GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateByteAddressDesc(HitProxyIDs.Num() * sizeof(uint32)),
			TEXT("Nanite.HitProxyTableDataBuffer")
		);
		
		GraphBuilder.QueueBufferUpload(Buffer, MakeArrayView(HitProxyIDs.GetData(), HitProxyIDs.Num()));
	}
	else
	{
		Buffer = GSystemTextures.GetDefaultByteAddressBuffer(GraphBuilder, 4);
	}

	return Buffer;
}

#endif // WITH_EDITOR

#if WITH_DEBUG_VIEW_MODES

FRDGBufferRef FMaterialsSceneExtension::CreateDebugViewModeBuffer(FRDGBuilder& GraphBuilder) const
{
	TaskHandles[UpdateDebugViewModeTask].Wait();

	FRDGBufferRef Buffer;
	if (DebugViewData.Num() > 0)
	{
		Buffer = GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateByteAddressDesc(DebugViewData.Num() * sizeof(FNaniteMaterialDebugViewInfo)),
			TEXT("Nanite.DebugViewDataBuffer")
		);

		GraphBuilder.QueueBufferUpload(Buffer, MakeArrayView(DebugViewData.GetData(), DebugViewData.Num()));
	}
	else
	{
		Buffer = GSystemTextures.GetDefaultByteAddressBuffer(GraphBuilder, 4);
	}

	return Buffer;
}

#endif // WITH_DEBUG_VIEW_MODES

void FMaterialsSceneExtension::SetEnabled(bool bEnabled)
{
	if (bEnabled != IsEnabled())
	{
		if (bEnabled)
		{
			MaterialBuffers = MakeUnique<FMaterialBuffers>();
		}
		else
		{
			MaterialBuffers = nullptr;
			MaterialBufferAllocator.Reset();
			PrimitiveData.Reset();
		#if WITH_EDITOR
			HitProxyIDAllocator.Reset();
			HitProxyIDs.Reset();
		#endif
		#if WITH_DEBUG_VIEW_MODES
			DebugViewData.Reset();
		#endif
		}
	}
}

void FMaterialsSceneExtension::FinishMaterialBufferUpload(
	FRDGBuilder& GraphBuilder,
	FNaniteMaterialsParameters* OutParams)
{
	if (!IsEnabled())
	{
		return;
	}

	// Sync on dependent tasks
	UE::Tasks::Wait(
		MakeArrayView(
			{
				TaskHandles[AllocMaterialBufferTask],
				TaskHandles[UploadPrimitiveDataTask],
				TaskHandles[UploadMaterialDataTask]
			}
		)
	);

	FRDGBufferRef PrimitiveBuffer = nullptr;
	FRDGBufferRef MaterialBuffer = nullptr;

	const uint32 MinPrimitiveDataSize = PrimitiveData.GetMaxIndex() + 1;
	const uint32 MinMaterialDataSize = MaterialBufferAllocator.GetMaxSize();

	RDG_GPU_MASK_SCOPE(GraphBuilder, FRHIGPUMask::All());

	if (MaterialUploader.IsValid())
	{
		PrimitiveBuffer = MaterialUploader->PrimitiveDataUploader.ResizeAndUploadTo(
			GraphBuilder,
			MaterialBuffers->PrimitiveDataBuffer,
			MinPrimitiveDataSize
		);
		MaterialBuffer = MaterialUploader->MaterialDataUploader.ResizeAndUploadTo(
			GraphBuilder,
			MaterialBuffers->MaterialDataBuffer,
			MinMaterialDataSize
		);
		MaterialUploader = nullptr;
	}
	else
	{
		PrimitiveBuffer = MaterialBuffers->PrimitiveDataBuffer.ResizeBufferIfNeeded(GraphBuilder, MinPrimitiveDataSize);
		MaterialBuffer = MaterialBuffers->MaterialDataBuffer.ResizeBufferIfNeeded(GraphBuilder, MinMaterialDataSize);
	}

	if (OutParams != nullptr)
	{
		OutParams->PrimitiveMaterialData = GraphBuilder.CreateSRV(PrimitiveBuffer);
		OutParams->MaterialData = GraphBuilder.CreateSRV(MaterialBuffer);
	}
}

bool FMaterialsSceneExtension::ProcessBufferDefragmentation()
{
	// Consolidate spans
	MaterialBufferAllocator.Consolidate();
#if WITH_EDITOR
	HitProxyIDAllocator.Consolidate();
#endif

	// Decide to defragment the buffer when the used size dips below a certain multiple of the max used size.
	// Since the buffer allocates in powers of two, we pick the mid point between 1/4 and 1/2 in hopes to prevent
	// thrashing when usage is close to a power of 2.
	//
	// NOTES:
	//	* We only currently use the state of the material buffer's fragmentation to decide to defrag both buffers
	//	* Rather than trying to minimize number of moves/uploads, we just realloc and re-upload everything. This
	//	  could be implemented in a more efficient manner if the current method proves expensive.

	const bool bAllowDefrag = CVarNaniteMaterialBufferDefrag.GetValueOnRenderThread();
	static const int32 MinMaterialBufferSizeDwords = CVarNaniteMaterialDataBufferMinSizeBytes.GetValueOnRenderThread() / 4;
	const float LowWaterMarkRatio = CVarNaniteMaterialBufferDefragLowWaterMark.GetValueOnRenderThread();
	const int32 EffectiveMaxSize = FMath::RoundUpToPowerOfTwo(MaterialBufferAllocator.GetMaxSize());
	const int32 LowWaterMark = uint32(EffectiveMaxSize * LowWaterMarkRatio);
	const int32 UsedSize = MaterialBufferAllocator.GetSparselyAllocatedSize();
	
	if (!bAllowDefrag)
	{
		return false;
	}

	// check to force a defrag
	const bool bForceDefrag = GNaniteMaterialBufferForceDefrag != 0;
	if (GNaniteMaterialBufferForceDefrag == 1)
	{
		GNaniteMaterialBufferForceDefrag = 0;
	}
	
	if (!bForceDefrag && (EffectiveMaxSize <= MinMaterialBufferSizeDwords || UsedSize > LowWaterMark))
	{
		// No need to defragment
		return false;
	}

	MaterialBufferAllocator.Reset();
#if WITH_EDITOR
	HitProxyIDAllocator.Reset();
	HitProxyIDs.Reset();
#endif

	for (auto& Data : PrimitiveData)
	{
		if (Data.MaterialBufferOffset != INDEX_NONE)
		{
			Data.MaterialBufferOffset = INDEX_NONE;
			Data.MaterialBufferSizeDwords = 0;
		}
	#if WITH_EDITOR
		Data.HitProxyBufferOffset = INDEX_NONE;
	#endif
	}

	return true;
}

void FMaterialsSceneExtension::PostBuildNaniteShadingCommands(
	FRDGBuilder& GraphBuilder,
	const UE::Tasks::FTask& BuildDependency,
	ENaniteMeshPass::Type MeshPass
)
{
	if (!IsEnabled() || MeshPass != ENaniteMeshPass::BasePass)
	{
		return;
	}

#if WITH_DEBUG_VIEW_MODES

	const bool bEnableAsync = CVarNaniteMaterialBufferAsyncUpdates.GetValueOnRenderThread();

	// Launch a task to upload current debug view mode data
	TaskHandles[UpdateDebugViewModeTask] = GraphBuilder.AddSetupTask(
		[this, BuildDependency]
		{
			const FNaniteShadingCommands& PassShadingCommands = GetShadingCommands(ENaniteMeshPass::BasePass);
			check(BuildDependency.IsCompleted());

			DebugViewData.SetNumZeroed(PassShadingCommands.MaxShadingBin + 1u);
			for (const FNaniteShadingCommand& ShadingCommand : PassShadingCommands.Commands)
			{
				const FNaniteShadingPipeline* ShadingPipeline = ShadingCommand.Pipeline.Get();
				if (ShadingCommand.IsBindless())
				{
					for (uint32 ShadingBin : ShadingCommand.PipelineGroup->PipelineShadingBins)
					{
						FNaniteMaterialDebugViewInfo& DebugData = DebugViewData[ShadingBin];

						// Shading pipelines only run as compute shaders
						DebugData.InstructionCountCS = ShadingPipeline->InstructionCount;
						DebugData.LWCComplexityCS = ShadingPipeline->LWCComplexity;
					}
				}
				else
				{
					FNaniteMaterialDebugViewInfo& DebugData = DebugViewData[ShadingCommand.ArgsIndex];

					// Shading pipelines only run as compute shaders
					DebugData.InstructionCountCS = ShadingPipeline->InstructionCount;
					DebugData.LWCComplexityCS = ShadingPipeline->LWCComplexity;
				}

			}
		},
		MakeArrayView({ BuildDependency }),
		UE::Tasks::ETaskPriority::Normal,
		bEnableAsync
	);
#endif
}

FMaterialsSceneExtension::FMaterialBuffers::FMaterialBuffers() :
	PrimitiveDataBuffer(
		CVarNanitePrimitiveMaterialDataBufferMinSizeBytes.GetValueOnAnyThread() / 4,
		TEXT("Nanite.PrimitiveMaterialData")
	),
	MaterialDataBuffer(
		CVarNaniteMaterialDataBufferMinSizeBytes.GetValueOnAnyThread() / 4,
		TEXT("Nanite.MaterialData")
	)
{
}

FMaterialsSceneExtension::FUpdater::FUpdater(FMaterialsSceneExtension& InSceneData) :
	SceneData(&InSceneData),
	// Caching the bins creates shader pipelines, which is only safe off the render thread on some RHIs.
	bAsyncCacheMaterialBins(CVarNaniteCacheMaterialBinsAsync.GetValueOnRenderThread() && GRHISupportsMultithreadedShaderCreation),
	bEnableAsync(CVarNaniteMaterialBufferAsyncUpdates.GetValueOnRenderThread())
{
}

void FMaterialsSceneExtension::FUpdater::End()
{
	UE::Tasks::Wait(TaskHandles);
}

void FMaterialsSceneExtension::FUpdater::PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
{
	// If there was a pending upload from a prior update (due to the buffer never being used), finish the upload now.
	// This keeps the upload entries from growing unbounded and prevents any undefined behavior caused by any
	// updates that overlap primitives.
	SceneData->FinishMaterialBufferUpload(GraphBuilder);

	{
		check(IsInRenderingThread());

		QUICK_SCOPE_CYCLE_COUNTER(STAT_RemoveCachedNaniteMaterialBins);

		FScenePrimitiveDataRenderer& ScenePrimitiveData = SceneData->Scene.PrimitiveData;
		const auto SceneInfos = ScenePrimitiveData.SceneInfos.GetReadView();
		FPrimitiveBinsWriteView BinsView = SceneData->PrimitiveBins.GetWriteView();

		// Only the deleted primitives that actually registered bins.
		auto Filter = ScenePrimitiveData.MakeFilter()
			.OnlyDeleted()
			.All(SceneData->PrimitiveBins);

		for (SceneData::FPrimitiveId ScenePrimitiveId : ScenePrimitiveData.GetIdView(Filter))
		{
			SceneData->RemoveCachedNaniteMaterialBins(BinsView, ScenePrimitiveId, SceneInfos[ScenePrimitiveId]);
		}
	}

	{
		FScenePrimitiveDataRenderer& ScenePrimitiveData = SceneData->Scene.PrimitiveData;
		auto BinUpdateRW = SceneData->PrimitivesNeedingBinUpdate.GetWriteView();
		for (SceneData::FPrimitiveId ScenePrimitiveId : SceneData->CompletedStaticMeshUpdates)
		{
			// Skip ids that were freed since the mark was made, and primitives being deleted this update
			// An ID reallocated in an *earlier* update costs the new occupant one redundant rebuild.
			if (ScenePrimitiveData.IsValidIndex(ScenePrimitiveId) && !ScenePrimitiveData.DirtyState.IsDeleted(ScenePrimitiveId))
			{
				BinUpdateRW.MarkDirty(ScenePrimitiveId);
			}
		}
		SceneData->CompletedStaticMeshUpdates.Reset();
	}

#if WITH_EDITOR || WITH_ODSC
	// Marking here rather than in PostStaticMeshUpdate puts the primitives in PrimitivesNeedingBinUpdate before that
	// pass builds its filter, so the rebuild lands this update.
	SceneData->MarkPrimitivesWithStaleMaterialBins();
#endif

	// Update whether or not we are enabled based on in Nanite is enabled
	const bool bNaniteEnabled = UseNanite(GetFeatureLevelShaderPlatform(SceneData->Scene.GetFeatureLevel()));
	SceneData->SetEnabled(bNaniteEnabled);

	if (!SceneData->IsEnabled())
	{
		return;
	}

	SetTaskHandle(FreeBufferSpaceTask, GraphBuilder.AddSetupTask(
		[this, RemovedList=ChangeSet.RemovedPrimitiveIds]
		{
			// Remove and free material slot data for removed primitives
			// NOTE: Using the ID list instead of the primitive list since we're in an async task
			for (const auto& ScenePrimitiveId : RemovedList)
			{
				if (SceneData->PrimitiveData.IsValidIndex(ScenePrimitiveId.Index))
				{
					FMaterialsSceneExtension::FPrimitiveData& Data = SceneData->PrimitiveData[ScenePrimitiveId.Index];
					if (Data.MaterialBufferOffset != INDEX_NONE)
					{
						SceneData->MaterialBufferAllocator.Free(Data.MaterialBufferOffset, Data.MaterialBufferSizeDwords);
					}
				#if WITH_EDITOR
					if (Data.HitProxyBufferOffset != INDEX_NONE)
					{
						SceneData->HitProxyIDAllocator.Free(Data.HitProxyBufferOffset, Data.NumMaterials);
					}
				#endif

					SceneData->PrimitiveData.RemoveAt(ScenePrimitiveId.Index);
				}
			}

			// Check to force a full upload by CVar
			// NOTE: Doesn't currently discern which scene to affect
			bForceFullUpload = GNaniteMaterialBufferForceFullUpload != 0;
			if (GNaniteMaterialBufferForceFullUpload == 1)
			{
				GNaniteMaterialBufferForceFullUpload = 0;
			}

			bDefragging = SceneData->ProcessBufferDefragmentation();
			bForceFullUpload |= bDefragging;
		},
		UE::Tasks::ETaskPriority::Normal,
		bEnableAsync
	));
}

void FMaterialsSceneExtension::FUpdater::PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet)
{
	if (!SceneData->IsEnabled())
	{
		return;
	}

	// Cache the updated PrimitiveSceneInfos (this is safe as long as we only access it in updater funcs and RDG setup tasks)
	AddedList = ChangeSet.AddedPrimitiveSceneInfos;

	// Kick off a task to initialize added slots
	if (AddedList.Num() > 0)
	{
		SetTaskHandle(InitPrimitiveDataTask, GraphBuilder.AddSetupTask(
			[this]
			{
				for (auto PrimitiveSceneInfo : AddedList)
				{
					if (!PrimitiveSceneInfo->Proxy->IsNaniteMesh())
					{
						continue;
					}
					
					const int32 ScenePrimitiveId = PrimitiveSceneInfo->GetSceneDataId().Index;
					auto* NaniteProxy = static_cast<Nanite::FSceneProxyBase*>(PrimitiveSceneInfo->Proxy);

					// Error case: all Nanite meshes must have at least one material (check for errors from scene proxy creation).
					// We handle it gracefully by enforcing one material slot in the buffer, default initialized, causing binning
					// of *any* material index to be skipped (prevents corruption, GPU hangs/crashes)
					const int32 NumMaterials = FMath::Max(NaniteProxy->GetMaterialMaxIndex() + 1, 1);

					FPrimitiveData NewData;
					NewData.PrimitiveSceneInfo = PrimitiveSceneInfo;
					NewData.NumMaterials = NumMaterials;
					NewData.bHasUVDensities = NaniteProxy->HasDynamicDisplacement() || NaniteProxy->HasVoxels();
					SceneData->PrimitiveData.EmplaceAt(ScenePrimitiveId, NewData);

					if (!bForceFullUpload)
					{
						DirtyPrimitiveList.Add(ScenePrimitiveId);
					}
				}
			},
			MakeArrayView({ TaskHandles[FreeBufferSpaceTask] }),
			UE::Tasks::ETaskPriority::Normal,
			bEnableAsync
		));
	}

#if WITH_EDITOR
	auto AllocateAndStoreHitProxies = [this](FPrimitiveData& Data)
	{
		check(bForceFullUpload || Data.HitProxyBufferOffset == INDEX_NONE); // Sanity check

		auto NaniteProxy = static_cast<Nanite::FSceneProxyBase*>(Data.PrimitiveSceneInfo->Proxy);	
		auto& MaterialSections = NaniteProxy->GetMaterialSections();	

		Data.OverlayColor = NaniteProxy->GetOverlayColor().ToPackedABGR();
		
		// Check to allocate space in the hit proxy ID buffer
		const bool bNeedsMaterialHitProxies = Data.NumMaterials > 0 &&
			NaniteProxy->GetHitProxyMode() == Nanite::FSceneProxyBase::EHitProxyMode::MaterialSection;
	
		if (bNeedsMaterialHitProxies)
		{
			if (Data.HitProxyBufferOffset == INDEX_NONE)
			{
				Data.HitProxyBufferOffset = SceneData->HitProxyIDAllocator.Allocate(Data.NumMaterials);
			}
			SceneData->HitProxyIDs.SetNumUninitialized(SceneData->HitProxyIDAllocator.GetMaxSize());
	
			uint32 SectionIndex = 0;
			for (auto&& HitProxyID : NaniteProxy->GetHitProxyIds())
			{
				const int32 MaterialIndex = MaterialSections[SectionIndex].MaterialIndex;
				check(MaterialIndex < Data.NumMaterials);

				const uint32 Packed = HitProxyID.GetColor().ToPackedABGR();
				SceneData->HitProxyIDs[Data.HitProxyBufferOffset + MaterialIndex] = Packed;
				++SectionIndex;
			}
		}
	};

	// Launch a task to add the new primitives' material hit proxies to the buffer
	SetTaskHandle(UpdateHitProxyIDsTask, GraphBuilder.AddSetupTask(
		[this, AllocateAndStoreHitProxies]
		{
			if (bForceFullUpload)
			{
				for (auto& Data : SceneData->PrimitiveData)
				{
					AllocateAndStoreHitProxies(Data);
				}
			}
			else
			{
				for (auto PrimitiveSceneInfo : AddedList)
				{
					const int32 ScenePrimitiveId = PrimitiveSceneInfo->GetSceneDataId().Index;
					if (SceneData->PrimitiveData.IsValidIndex(ScenePrimitiveId))
					{
						AllocateAndStoreHitProxies(SceneData->PrimitiveData[ScenePrimitiveId]);
					}
				}
			}
		},
		MakeArrayView(
			{
				TaskHandles[FreeBufferSpaceTask],
				TaskHandles[InitPrimitiveDataTask]
			}
		),
		UE::Tasks::ETaskPriority::Normal,
		bEnableAsync
	));
#endif
}

void FMaterialsSceneExtension::FUpdater::PostStaticMeshUpdate(FRDGBuilder& GraphBuilder)
{
	FScenePrimitiveDataRenderer& ScenePrimitiveData = SceneData->Scene.PrimitiveData;
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_RemoveCachedNaniteMaterialBins);

		// Unregistering the old bins mutates the pipelines and visibility maps, so it stays on the render thread.
		const auto SceneInfos = ScenePrimitiveData.SceneInfos.GetReadView();
		FPrimitiveBinsWriteView BinsView = SceneData->PrimitiveBins.GetWriteView();

		auto Filter = ScenePrimitiveData.MakeFilter()
			.Dirty(ScenePrimitiveData.PendingAddStaticMeshes)
			.Dirty(ScenePrimitiveData.PrimitivesNeedingStaticMeshUpdate)
			.Dirty(SceneData->PrimitivesNeedingBinUpdate);

		auto IdView = ScenePrimitiveData.GetIdView(Filter);
		MaterialUpdateList.Reserve(IdView.GetUpperBoundCount());

		for (SceneData::FPrimitiveId ScenePrimitiveId : IdView)
		{
			FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[ScenePrimitiveId];
			if (BinsView.Contains(ScenePrimitiveId))
			{
				SceneData->RemoveCachedNaniteMaterialBins(BinsView, ScenePrimitiveId, PrimitiveSceneInfo);
				MaterialUpdateList.Add(PrimitiveSceneInfo);
			}
			else if (PrimitiveSceneInfo->Proxy->IsNaniteMesh())
			{
				// Not registered yet: nothing to remove, but the bins still need their first cache.
				MaterialUpdateList.Add(PrimitiveSceneInfo);
			}
		}
	}

	if (MaterialUpdateList.Num() > 0)
	{
		SetTaskHandle(CacheMaterialBinsTask, SceneData->CacheNaniteMaterialBins(
			GraphBuilder, MaterialUpdateList, SceneData->Scene.GetUpdateUniformExpressionsTask(), bAsyncCacheMaterialBins));
	}

	if (SceneData->IsEnabled())
	{
		UpdateMaterialBuffer(GraphBuilder);
	}
}

void FMaterialsSceneExtension::FUpdater::UpdateMaterialBuffer(FRDGBuilder& GraphBuilder)
{
	// Gets the information needed from the primitive for material slot data and allocates the appropriate space in the buffer
	// for the primitive's material info
	auto AllocSpaceForPrimitive = [this](FPrimitiveData& Data)
	{
		auto* NaniteProxy = static_cast<Nanite::FSceneProxyBase*>(Data.PrimitiveSceneInfo->Proxy);

		// Update the mesh pass count/mask here, now that material bins have been cached
		Data.NumMeshPasses = 0;
		Data.MeshPassMask = 0;

		const SceneData::FPrimitiveId ScenePrimitiveId = Data.PrimitiveSceneInfo->GetSceneDataId();
		if (SceneData->PrimitiveBins.Contains(ScenePrimitiveId))
		{
			const FMaterialsPrimitiveBins& Bins = SceneData->PrimitiveBins[ScenePrimitiveId];
			uint32 MeshPassBit = 1;
			for (const auto& PassMaterialSlots : Bins.MaterialSlots)
			{
				if (PassMaterialSlots.Num() > 0)
				{
					++Data.NumMeshPasses;
					Data.MeshPassMask |= MeshPassBit;
				}
				MeshPassBit <<= 1;
			}
		}

		const uint32 MaterialSlotSizeDwords = sizeof(FNaniteMaterialSlot::FPacked) / 4u;
		const uint32 UVDensitySize = Data.bHasUVDensities ? 4u : 0u;
		const uint32 NeededSize = Data.NumMaterials * (Data.NumMeshPasses * MaterialSlotSizeDwords + UVDensitySize);
		if (NeededSize != Data.MaterialBufferSizeDwords)
		{
			if (Data.MaterialBufferSizeDwords > 0)
			{
				SceneData->MaterialBufferAllocator.Free(Data.MaterialBufferOffset, Data.MaterialBufferSizeDwords);
			}
			Data.MaterialBufferOffset = NeededSize > 0 ? SceneData->MaterialBufferAllocator.Allocate(NeededSize) : INDEX_NONE;
			Data.MaterialBufferSizeDwords = NeededSize;

			if (!bForceFullUpload)
			{
				DirtyPrimitiveList.Add(Data.PrimitiveSceneInfo->GetSceneDataId().Index);
			}
		}
	};

	// Kick off the allocate task, with SceneData handling sync.
	auto AllocParams = SceneData->Scene.PrimitiveData.MakeParameters()
		.Read(SceneData->PrimitiveBins);
	SetTaskHandle(AllocMaterialBufferTask, ::SceneData::AddSetupTask(
		GraphBuilder, AllocParams,
		{
			.Prerequisites =
			{
				TaskHandles[FreeBufferSpaceTask],
				TaskHandles[InitPrimitiveDataTask]
			},
			.Priority = UE::Tasks::ETaskPriority::Normal,
			.bCondition = bEnableAsync
		},
		[this, AllocSpaceForPrimitive]
		{
			if (bDefragging)
			{
				for (auto& Data : SceneData->PrimitiveData)
				{
					AllocSpaceForPrimitive(Data);
				}
			}
			else
			{
				// Only check to reallocate space for primitives that have re-cached their material bins
				for (auto PrimitiveSceneInfo : MaterialUpdateList)
				{
					const int32 ScenePrimitiveId = PrimitiveSceneInfo->GetSceneDataId().Index;
					if (SceneData->PrimitiveData.IsValidIndex(ScenePrimitiveId))
					{
						AllocSpaceForPrimitive(SceneData->PrimitiveData[ScenePrimitiveId]);
					}
				}
			}

			// Only create a new uploader here if one of the two dependent upload tasks will use it
			if (bForceFullUpload || DirtyPrimitiveList.Num() > 0 || MaterialUpdateList.Num() > 0)
			{
				SceneData->MaterialUploader = MakeUnique<FUploader>();
			}
		}
	));

	auto UploadPrimitiveData = [this](const FPrimitiveData& Data)
	{
		static const uint32 PrimitiveSizeDwords = sizeof(FPackedPrimitiveData) / 4;
		const int32 ScenePrimitiveId = Data.PrimitiveSceneInfo->GetSceneDataId().Index;

		// Catch when/if no material buffer data is allocated for a primitive we're tracking.
		// This should be indicative of a bug.
		ensure(Data.MaterialBufferSizeDwords != INDEX_NONE);

		check(SceneData->MaterialUploader.IsValid()); // Sanity check
		SceneData->MaterialUploader->PrimitiveDataUploader.Add(Data.Pack(), ScenePrimitiveId);
	};

	// Kick off the primitive data upload task (synced when accessing the buffer)
	SetTaskHandle(UploadPrimitiveDataTask, GraphBuilder.AddSetupTask(
		[this, UploadPrimitiveData]
		{
			if (bForceFullUpload)
			{
				for (auto& Data : SceneData->PrimitiveData)
				{
					UploadPrimitiveData(Data);
				}
			}
			else
			{
				// Sort the array so we can skip duplicate entries
				DirtyPrimitiveList.Sort();
				int32 LastScenePrimitiveId = INDEX_NONE;
				for (auto ScenePrimitiveId : DirtyPrimitiveList)
				{
					if (ScenePrimitiveId != LastScenePrimitiveId &&
						SceneData->PrimitiveData.IsValidIndex(ScenePrimitiveId))
					{
						UploadPrimitiveData(SceneData->PrimitiveData[ScenePrimitiveId]);
					}
					LastScenePrimitiveId = ScenePrimitiveId;
				}
			}
		},
		MakeArrayView(
			{
			#if WITH_EDITOR
				TaskHandles[UpdateHitProxyIDsTask],
			#endif
				TaskHandles[AllocMaterialBufferTask],
			}
		),
		UE::Tasks::ETaskPriority::Normal,
		bEnableAsync
	));

	auto UploadMaterialData = [this](const FPrimitiveData& Data)
	{
		auto NaniteProxy = static_cast<const Nanite::FSceneProxyBase*>(Data.PrimitiveSceneInfo->Proxy);	
		auto& MaterialSections = NaniteProxy->GetMaterialSections();

		// Sanity checks
		check(SceneData->MaterialUploader.IsValid());
		check(Data.MaterialBufferOffset % FUploader::MaterialScatterStride == 0);
		check(Data.MaterialBufferSizeDwords % FUploader::MaterialScatterStride == 0);

		auto UploadData = SceneData->MaterialUploader->MaterialDataUploader.AddMultiple_GetRef(
			Data.MaterialBufferOffset / FUploader::MaterialScatterStride,
			Data.MaterialBufferSizeDwords
		);
		uint32* OutputBase = UploadData.GetData();
	
		// Fill the material slots
		check(IsAligned(OutputBase, alignof(FNaniteMaterialSlot::FPacked)));
		auto* MaterialSlotsOut = reinterpret_cast<FNaniteMaterialSlot::FPacked*>(OutputBase);
		uint32 MeshPassBit = 1;
		const SceneData::FPrimitiveId ScenePrimitiveId = Data.PrimitiveSceneInfo->GetSceneDataId();
		static const TArray<FNaniteMaterialSlot> EmptyMaterialSlots;
		const FMaterialsPrimitiveBins* Bins = SceneData->PrimitiveBins.Contains(ScenePrimitiveId) ? &SceneData->PrimitiveBins[ScenePrimitiveId] : nullptr;
		for (int32 MeshPassIndex = 0; MeshPassIndex < ENaniteMeshPass::Num; ++MeshPassIndex)
		{
			const TArray<FNaniteMaterialSlot>& PassMaterialSlots = Bins ? Bins->MaterialSlots[MeshPassIndex] : EmptyMaterialSlots;
			if (Data.MeshPassMask & MeshPassBit)
			{
				uint32 SectionIndex = 0;
				uint64 UninitializedSlots = Data.NumMaterials >= 64 ? ~0ull : (1ull << uint64(Data.NumMaterials)) - 1ull;
				for (auto& MaterialSlot : PassMaterialSlots)
				{
					const uint64 MaterialIndex = MaterialSections[SectionIndex].MaterialIndex;
					MaterialSlotsOut[MaterialIndex] = MaterialSlot.Pack();
					UninitializedSlots &= ~(1ull << MaterialIndex);
					SectionIndex++;
				}

				// Initialize any uninitialized material slots.
				// NOTE: Getting into this loop means at least one material slot doesn't have a mesh section for it.
				while (UninitializedSlots != 0)
				{
					const uint64 MaterialIndex = FMath::CountTrailingZeros64(UninitializedSlots);
					MaterialSlotsOut[MaterialIndex] = FNaniteMaterialSlot().Pack();
					UninitializedSlots &= ~(1ull << MaterialIndex);
				}

				MaterialSlotsOut += Data.NumMaterials;
			}
			MeshPassBit <<= 1;
		}
	
		if (Data.bHasUVDensities)
		{
			// Fill in the UV densities of the materials to be used by the domain shader for derivatives
			auto* UVDensitiesOut = reinterpret_cast<uint8*>(MaterialSlotsOut);
			check(IsAligned(UVDensitiesOut, alignof(float)));
			for (auto& MaterialSection : MaterialSections)
			{
				const uint32 MaterialDensitiesSize = sizeof(MaterialSection.LocalUVDensities);
				FMemory::Memcpy(&UVDensitiesOut[MaterialSection.MaterialIndex * MaterialDensitiesSize], &MaterialSection.LocalUVDensities, MaterialDensitiesSize);
			}
		}
	};

	// Kick off the material data upload task, with SceneData handling sync.
	auto UploadParams = SceneData->Scene.PrimitiveData.MakeParameters()
		.Read(SceneData->PrimitiveBins);
	SetTaskHandle(UploadMaterialDataTask, ::SceneData::AddSetupTask(
		GraphBuilder, UploadParams,
		{
			.Prerequisites = { TaskHandles[AllocMaterialBufferTask] },
			.Priority = UE::Tasks::ETaskPriority::Normal,
			.bCondition = bEnableAsync
		},
		[this, UploadMaterialData]
		{
			if (bForceFullUpload)
			{
				for (auto& Data : SceneData->PrimitiveData)
				{
					UploadMaterialData(Data);
				}
			}
			else
			{
				for (auto PrimitiveSceneInfo : MaterialUpdateList)
				{
					const int32 ScenePrimitiveId = PrimitiveSceneInfo->GetSceneDataId().Index;
					// A Nanite primitive may have no entry, e.g. when added while the extension was disabled (see SetEnabled).
					if (PrimitiveSceneInfo->Proxy->IsNaniteMesh() && SceneData->PrimitiveData.IsValidIndex(ScenePrimitiveId))
					{
						UploadMaterialData(SceneData->PrimitiveData[ScenePrimitiveId]);
					}
				}
			}
		}
	));

	if (!bEnableAsync)
	{
		// If disabling async, just finish the upload immediately
		SceneData->FinishMaterialBufferUpload(GraphBuilder);
	}
}

void FMaterialsSceneExtension::FRenderer::UpdateSceneUniformBuffer(
	FRDGBuilder& GraphBuilder,
	FSceneUniformBuffer& SceneUniformBuffer)
{
	// Not guaranteed because the condition may change _after_ the FRenderer is created
	if (!SceneData->IsEnabled())
	{
		return;
	}

	FNaniteMaterialsParameters Parameters;
	Parameters.PrimitiveMaterialElementStride = sizeof(FPackedPrimitiveData);
	SceneData->FinishMaterialBufferUpload(GraphBuilder, &Parameters);
	SceneUniformBuffer.Set(SceneUB::NaniteMaterials, Parameters);
}

} // namespace Nanite

IMPLEMENT_SCENE_UB_STRUCT(FNaniteMaterialsParameters, NaniteMaterials, Nanite::GetDefaultMaterialsParameters);
