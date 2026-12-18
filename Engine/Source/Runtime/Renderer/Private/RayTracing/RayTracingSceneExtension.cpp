// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RayTracing/RayTracingSceneExtension.h"
#include "ShowFlags/LightingShowFlags.h"

#if RHI_RAYTRACING

#include "ScenePrimitiveUpdates.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "SceneViewExtension.h"
#include "ScreenDebugCanvas.h"
#include "Lumen/Lumen.h"
#include "Lumen/LumenHardwareRayTracingCommon.h"
#include "Lumen/LumenRadianceCache.h"
#include "Lumen/LumenReSTIRGather.h"
#include "Lumen/LumenReflections.h"
#include "Lumen/LumenSceneData.h"
#include "Lumen/LumenSceneRenderer.h"
#include "Lumen/LumenScreenProbeGather.h"
#include "Lumen/LumenShortRangeAO.h"
#include "Lumen/LumenVisualize.h"
#include "Lumen/LumenWorldCache.h"
#include "Lumen/RayTracedTranslucency.h"
#include "LumenPT/LumenPT.h"
#include "LumenPT/LumenPTVisualize.h"
#include "LumenPT/LumenPTWorldCache.h"
#include "MegaLights/MegaLights.h"
#include "Nanite/NaniteRayTracing.h"
#include "Nanite/NaniteRayTracingSceneExtension.h"
#include "NaniteSceneProxy.h"
#include "PathTracing.h"
#include "RayTracing/RayTracing.h"
#include "RayTracing/RayTracingDebug.h"
#include "RayTracing/RayTracingMaterialHitShaders.h"
#include "RayTracing/RayTracingShadows.h"
#include "RayTracing/RaytracingOptions.h"
#include "RayTracingDynamicGeometryUpdateManager.h"
#include "RayTracing/RayTracingGeometryManager.h"
#include "RenderUtils.h"

IMPLEMENT_SCENE_EXTENSION(FRayTracingSceneExtension);

static TAutoConsoleVariable<int32> CVarRayTracingAsyncBuild(
	TEXT("r.RayTracing.AsyncBuild"),
	0,
	TEXT("Whether to build ray tracing acceleration structures on async compute queue.\n"),
	ECVF_RenderThreadSafe
);

static int32 GRayTracingSBTImmediateRelease = 1;
static FAutoConsoleVariableRef CVarRayTracingSBTImmediateRelease(
	TEXT("r.RayTracing.SBT.ImmediateRelease"),
	GRayTracingSBTImmediateRelease,
	TEXT("When enabled, SBTs are released immediately when not needed by the current ViewFamily\n")
	TEXT(" 0: SBTs are kept alive for re-use during the same frame and can improve performance of multi-viewfamily scenarios\n")
	TEXT(" 1: SBTs are released immediately when not needed by current ViewFamily"),
	ECVF_RenderThreadSafe
);

static int32 GRayTracingMultiGpuTLASMask = 0;
static FAutoConsoleVariableRef CVarRayTracingMultiGpuTLASMask(
	TEXT("r.RayTracing.MultiGpuMaskTLAS"),
	GRayTracingMultiGpuTLASMask,
	TEXT("For Multi-GPU, controls which GPUs TLAS and material pipeline updates run on.  (default = 0)\n")
	TEXT(" 0: Run TLAS and material pipeline updates on all GPUs.  Original behavior -- the optimized version is disabled for now due to a bug.\n")
	TEXT(" 1: Run TLAS and material pipeline updates masked to the active view's GPUs to improve performance.  BLAS updates still run on all GPUs.")
);

DECLARE_CYCLE_STAT(TEXT("Wait RayTracing Dynamic Bindings"), STAT_WaitRayTracingDynamicBindings, STATGROUP_SceneRendering);
DECLARE_CYCLE_STAT(TEXT("Wait Ray Tracing Scene Initialization"), STAT_WaitRayTracingSceneInitTask, STATGROUP_SceneRendering);
DECLARE_CYCLE_STAT(TEXT("Wait Ray Tracing Visible Shader Bindings Finalize"), STAT_WaitRayTracingVisibleShaderBindingsFinalizeTask, STATGROUP_SceneRendering);

DECLARE_GPU_STAT(RayTracingScene);

BEGIN_SHADER_PARAMETER_STRUCT(FSetRayTracingBindingsPassParams, )
	SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
	SHADER_PARAMETER_STRUCT_REF(FLumenHardwareRayTracingUniformBufferParameters, LumenHardwareRayTracingUniformBuffer)
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FSetRayTracingBindingsInlinePassParams, )
	RDG_BUFFER_ACCESS(InlineRayTracingBindingDataBuffer, ERHIAccess::CopyDest)
END_SHADER_PARAMETER_STRUCT()

static void DeduplicateRayGenerationShaders(TArray<FRHIRayTracingShader*>& RayGenShaders)
{
	TSet<FRHIRayTracingShader*> UniqueRayGenShaders;
	for (FRHIRayTracingShader* Shader : RayGenShaders)
	{
		UniqueRayGenShaders.Add(Shader);
	}

	RayGenShaders = UniqueRayGenShaders.Array();
}

static void FillPrimitiveRayTracingData(FRayTracingSceneExtension::FPrimitiveRayTracingData& OutPrimitiveRayTracingData, const FPrimitiveSceneProxy* SceneProxy)
{
	OutPrimitiveRayTracingData.bDrawInGame = SceneProxy->IsDrawnInGame();
	OutPrimitiveRayTracingData.bRayTracingFarField = SceneProxy->IsRayTracingFarField();
	OutPrimitiveRayTracingData.bRetainWhileHidden = SceneProxy->CastsHiddenShadow() || SceneProxy->AffectsIndirectLightingWhileHidden();
	OutPrimitiveRayTracingData.bIsVisibleInSceneCaptures = !SceneProxy->IsHiddenInSceneCapture();
	OutPrimitiveRayTracingData.bIsVisibleInSceneCapturesOnly = SceneProxy->IsVisibleInSceneCaptureOnly();
	OutPrimitiveRayTracingData.LightingChannelMask = SceneProxy->GetLightingChannelMask();
	OutPrimitiveRayTracingData.bHasRayTracingRepresentation = SceneProxy->HasRayTracingRepresentation();
	OutPrimitiveRayTracingData.RayTracingGeometryGroupHandle = SceneProxy->GetRayTracingGeometryGroupHandle();
	OutPrimitiveRayTracingData.ProxyGeometryType = SceneProxy->GetRayTracingProxyType();
}

static bool IsRelevantToPathTracing(const FRayTracingSceneExtension::FPrimitiveRayTracingData& PrimitiveRayTracingData, const FPrimitiveSceneProxy* SceneProxy)
{
	return SceneProxy->IsRayTracingRelevant()
		&& SceneProxy->IsVisibleInRayTracing()
		&& (PrimitiveRayTracingData.bDrawInGame || PrimitiveRayTracingData.bRetainWhileHidden)
		&& SceneProxy->ShouldRenderInMainPass();
}

static Experimental::FHashElementId FindCullingGroupId(const Experimental::TRobinHoodHashMap<int32, FRayTracingSceneExtension::FRayTracingCullingGroup>& CullingGroups, const FPrimitiveSceneProxy* SceneProxy)
{
	Experimental::FHashElementId CullingGroupId;
	const int32 RayTracingGroupId = SceneProxy->GetRayTracingGroupId();
	if (RayTracingGroupId != FPrimitiveSceneProxy::InvalidRayTracingGroupId)
	{
		CullingGroupId = CullingGroups.FindId(RayTracingGroupId);
	}

	return CullingGroupId;
}

#if DO_CHECK

void FRayTracingSceneExtension::CheckPrimitiveRayTracingData(SceneData::FPrimitiveId ScenePrimitiveId) const
{
	const FPrimitiveRayTracingData& PrimitiveRayTracingData = PrimitiveRayTracingDatas[ScenePrimitiveId];
	const FPrimitiveSceneProxy* SceneProxy = Scene.PrimitiveData.SceneInfos[ScenePrimitiveId]->Proxy;

	check(PrimitiveRayTracingData.RayTracingGeometryGroupHandle == SceneProxy->GetRayTracingGeometryGroupHandle());
	check(PrimitiveRayTracingData.bDrawInGame == SceneProxy->IsDrawnInGame());
	check(PrimitiveRayTracingData.bRayTracingFarField == SceneProxy->IsRayTracingFarField());
	check(PrimitiveRayTracingData.bRetainWhileHidden == (SceneProxy->CastsHiddenShadow() || SceneProxy->AffectsIndirectLightingWhileHidden()));
	check(PrimitiveRayTracingData.bIsVisibleInSceneCaptures == !SceneProxy->IsHiddenInSceneCapture());
	check(PrimitiveRayTracingData.bIsVisibleInSceneCapturesOnly == SceneProxy->IsVisibleInSceneCaptureOnly());
	check(PrimitiveRayTracingData.LightingChannelMask == SceneProxy->GetLightingChannelMask());
	check(PrimitiveRayTracingData.bHasRayTracingRepresentation == SceneProxy->HasRayTracingRepresentation());
	check(PrimitiveRayTracingData.ProxyGeometryType == SceneProxy->GetRayTracingProxyType());

	check(RelevantToPathTracing[ScenePrimitiveId] == IsRelevantToPathTracing(PrimitiveRayTracingData, SceneProxy));

	check(PrimitiveRayTracingGroupIds[ScenePrimitiveId] == FindCullingGroupId(CullingGroups, SceneProxy));
}

#endif // DO_CHECK

class FRayTracingSceneExtensionUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FRayTracingSceneExtensionUpdater, FRayTracingSceneExtension);

public:
	FRayTracingSceneExtensionUpdater(FRayTracingSceneExtension& InExtension)
		: Extension(InExtension)
	{
	}

	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingSceneExtensionUpdater::PreSceneUpdate);

		const FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;

		const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();
		const auto PrimitiveRayTracingDatas = Extension.PrimitiveRayTracingDatas.GetReadView();
		const auto PrimitiveRayTracingGroupIds = Extension.PrimitiveRayTracingGroupIds.GetReadView();

		for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(PrimitiveData.MakeFilter().OnlyDeleted()))
		{
			UnregisterRemovedPrimitive(SceneInfos[ScenePrimitiveId], PrimitiveRayTracingDatas[ScenePrimitiveId]);

			RemoveFromCullingGroup(ScenePrimitiveId, PrimitiveRayTracingGroupIds[ScenePrimitiveId]);

			if (Extension.RelevantToPathTracing[ScenePrimitiveId])
			{
				bNeedPathTracedInvalidation = true;
			}
		}
	}

	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingSceneExtensionUpdater::PostSceneUpdate);

		FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;

		Extension.PrimitiveRayTracingFlags.SetNum(Extension.Scene.GetMaxPersistentPrimitiveIndex());

		UpdateCullingGroups();

		{
			const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();
			auto PrimitiveRayTracingDatasRW = Extension.PrimitiveRayTracingDatas.GetWriteView();

			auto Filter = PrimitiveData.MakeFilter()
				.Dirty(PrimitiveData.IsDrawnChanged)
				.Dirty(PrimitiveData.LightingChannelMask)
				.IncludeAdded();

			for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
			{
				const FPrimitiveSceneProxy* SceneProxy = SceneInfos[ScenePrimitiveId]->Proxy;

				FRayTracingSceneExtension::FPrimitiveRayTracingData& PrimitiveRayTracingData = PrimitiveRayTracingDatasRW[ScenePrimitiveId];

				if (PrimitiveData.DirtyState.IsAdded(ScenePrimitiveId))
				{
					FillPrimitiveRayTracingData(PrimitiveRayTracingData, SceneProxy);

					RegisterAddedPrimitive(SceneInfos[ScenePrimitiveId], PrimitiveRayTracingData);

					// Persistent ids are reused, so clear the flags left behind by the previous occupant of this slot.
					Extension.PrimitiveRayTracingFlags[ScenePrimitiveId] = ERayTracingPrimitiveFlags::None;
				}
				else
				{
					if (PrimitiveData.IsDrawnChanged.IsDirty(ScenePrimitiveId))
					{
						PrimitiveRayTracingData.bDrawInGame = SceneProxy->IsDrawnInGame();
					}

					if (PrimitiveData.LightingChannelMask.IsDirty(ScenePrimitiveId))
					{
						PrimitiveRayTracingData.LightingChannelMask = SceneProxy->GetLightingChannelMask();
					}
				}

				const bool bWasRelevantToPathTracing = Extension.RelevantToPathTracing[ScenePrimitiveId];
				bool bIsRelevantToPathTracing = bWasRelevantToPathTracing;

				if (PrimitiveData.DirtyState.IsAdded(ScenePrimitiveId) || PrimitiveData.IsDrawnChanged.IsDirty(ScenePrimitiveId))
				{
					bIsRelevantToPathTracing = IsRelevantToPathTracing(PrimitiveRayTracingData, SceneProxy);
				}

				if (bIsRelevantToPathTracing != bWasRelevantToPathTracing)
				{
					Extension.RelevantToPathTracing.Set(ScenePrimitiveId, bIsRelevantToPathTracing);
					bNeedPathTracedInvalidation = true;
				}
			}
		}

		{
			const auto Transforms = PrimitiveData.Transforms.GetReadView();

			auto Filter = PrimitiveData.MakeFilter()
				.Dirty(PrimitiveData.Transforms)
				.Dirty(PrimitiveData.InstanceData)
				.All(Extension.RelevantToPathTracing);

			for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
			{
				if (PrimitiveData.InstanceData.IsDirty(ScenePrimitiveId)
					|| !Transforms[ScenePrimitiveId].Equals(Transforms.GetPreviousValue(ScenePrimitiveId), SMALL_NUMBER))
				{
					bNeedPathTracedInvalidation = true;
					break;
				}
			}
		}

		if (bNeedPathTracedInvalidation)
		{
			Extension.Scene.InvalidatePathTracedOutput();
		}
	}

private:
	static void InitCullingGroupData(FRayTracingSceneExtension::FRayTracingCullingGroup& CullingGroup, const FPrimitiveBounds& MemberBounds)
	{
		CullingGroup.Bounds = MemberBounds.BoxSphereBounds;
		CullingGroup.MinDrawDistance = MemberBounds.MinDrawDistance;
	}

	static void MergeCullingGroupData(FRayTracingSceneExtension::FRayTracingCullingGroup& CullingGroup, const FPrimitiveBounds& MemberBounds)
	{
		CullingGroup.Bounds = CullingGroup.Bounds + MemberBounds.BoxSphereBounds;
		CullingGroup.MinDrawDistance = FMath::Max(CullingGroup.MinDrawDistance, MemberBounds.MinDrawDistance);
	}

	void MarkCullingGroupDirty(Experimental::FHashElementId CullingGroupId)
	{
		DirtyCullingGroups.FindOrAdd(CullingGroupId.GetIndex());
	}

	void RemoveFromCullingGroup(SceneData::FPrimitiveId ScenePrimitiveId, Experimental::FHashElementId CullingGroupId)
	{
		if (!CullingGroupId.IsValid())
		{
			return;
		}

		FRayTracingSceneExtension::FRayTracingCullingGroup& CullingGroup = Extension.CullingGroups.GetByElementId(CullingGroupId).Value;
		CullingGroup.Primitives.RemoveSingleSwap(ScenePrimitiveId);

		if (CullingGroup.Primitives.IsEmpty())
		{
			// The element id may be recycled by a group created in PostSceneUpdate, which initializes its aggregate data itself.
			DirtyCullingGroups.Remove(CullingGroupId.GetIndex());
			Extension.CullingGroups.RemoveByElementId(CullingGroupId);
		}
		else
		{
			MarkCullingGroupDirty(CullingGroupId);
		}
	}

	// Links added primitives into their groups, merging their bounds incrementally, then fully recomputes the aggregate data of every group
	// that lost a member or has a member whose bounds or draw distance changed. Must run before the cached group ids are consumed.
	void UpdateCullingGroups()
	{
		FScenePrimitiveDataRenderer& PrimitiveData = Extension.Scene.PrimitiveData;

		const auto PrimitiveBounds = PrimitiveData.PrimitiveBounds.GetReadView();

		{
			const auto SceneInfos = PrimitiveData.SceneInfos.GetReadView();
			auto PrimitiveRayTracingGroupIdsRW = Extension.PrimitiveRayTracingGroupIds.GetWriteView();

			// Transform, instance and draw distance updates all reach PrimitiveBounds before the extensions' PostSceneUpdate.
			auto Filter = PrimitiveData.MakeFilter()
				.Dirty(PrimitiveData.PrimitiveBounds)
				.IncludeAdded();

			for (SceneData::FPrimitiveId ScenePrimitiveId : PrimitiveData.GetIdView(Filter))
			{
				if (PrimitiveData.DirtyState.IsAdded(ScenePrimitiveId))
				{
					// Always written, since persistent ids are reused and the slot may hold the previous occupant's group id.
					Experimental::FHashElementId CullingGroupId;

					const int32 RayTracingGroupId = SceneInfos[ScenePrimitiveId]->Proxy->GetRayTracingGroupId();
					if (RayTracingGroupId != FPrimitiveSceneProxy::InvalidRayTracingGroupId)
					{
						bool bIsAlreadyInMap = false;
						CullingGroupId = Extension.CullingGroups.FindOrAddId(RayTracingGroupId, FRayTracingSceneExtension::FRayTracingCullingGroup(), bIsAlreadyInMap);

						FRayTracingSceneExtension::FRayTracingCullingGroup& CullingGroup = Extension.CullingGroups.GetByElementId(CullingGroupId).Value;
						CullingGroup.Primitives.Add(ScenePrimitiveId);

						// Merging into a group that is also marked dirty is harmless, the full recompute below overwrites it.
						if (bIsAlreadyInMap)
						{
							MergeCullingGroupData(CullingGroup, PrimitiveBounds[ScenePrimitiveId]);
						}
						else
						{
							InitCullingGroupData(CullingGroup, PrimitiveBounds[ScenePrimitiveId]);
						}
					}

					PrimitiveRayTracingGroupIdsRW[ScenePrimitiveId] = CullingGroupId;
				}
				else if (PrimitiveRayTracingGroupIdsRW[ScenePrimitiveId].IsValid())
				{
					MarkCullingGroupDirty(PrimitiveRayTracingGroupIdsRW[ScenePrimitiveId]);
				}
			}
		}

		for (const int32 CullingGroupIndex : DirtyCullingGroups)
		{
			FRayTracingSceneExtension::FRayTracingCullingGroup& CullingGroup = Extension.CullingGroups.GetByElementId(Experimental::FHashElementId(CullingGroupIndex)).Value;
			check(!CullingGroup.Primitives.IsEmpty());

			InitCullingGroupData(CullingGroup, PrimitiveBounds[CullingGroup.Primitives[0]]);

			for (int32 MemberIndex = 1; MemberIndex < CullingGroup.Primitives.Num(); ++MemberIndex)
			{
				MergeCullingGroupData(CullingGroup, PrimitiveBounds[CullingGroup.Primitives[MemberIndex]]);
			}
		}
	}

	void RegisterAddedPrimitive(FPrimitiveSceneInfo* PrimitiveSceneInfo, const FRayTracingSceneExtension::FPrimitiveRayTracingData& PrimitiveRayTracingData)
	{
		if (!PrimitiveRayTracingData.bHasRayTracingRepresentation)
		{
			return;
		}

		FPrimitiveSceneProxy* SceneProxy = PrimitiveSceneInfo->Proxy;

		if (!PrimitiveRayTracingData.RayTracingGeometryGroupHandle.IsNull())
		{
			// TODO: investigate registering proxy when data is actually cached (for example, in FPrimitiveSceneInfo::CacheRayTracingPrimitives(...))	
			FRayTracingGeometryManager::Get().RegisterProxyWithCachedRayTracingState(SceneProxy, PrimitiveRayTracingData.RayTracingGeometryGroupHandle);
		}

		if (Nanite::UsesNaniteRayTracing(*SceneProxy))
		{
			Nanite::GRayTracingManager.Add(PrimitiveSceneInfo);
		}
	}

	void UnregisterRemovedPrimitive(FPrimitiveSceneInfo* PrimitiveSceneInfo, const FRayTracingSceneExtension::FPrimitiveRayTracingData& PrimitiveRayTracingData)
	{
		FPrimitiveSceneProxy* SceneProxy = PrimitiveSceneInfo->Proxy;

		ensureMsgf(PrimitiveRayTracingData.bHasRayTracingRepresentation == SceneProxy->HasRayTracingRepresentation(),
			TEXT("Stale bHasRayTracingRepresentation detected. Primitive might have missed requests to update cached ray tracing state."));

		if (!PrimitiveRayTracingData.bHasRayTracingRepresentation)
		{
			return;
		}

		if (!PrimitiveRayTracingData.RayTracingGeometryGroupHandle.IsNull())
		{
			FRayTracingGeometryManager::Get().UnregisterProxyWithCachedRayTracingState(SceneProxy, PrimitiveRayTracingData.RayTracingGeometryGroupHandle);
		}

		if (SceneProxy->IsNaniteMesh())
		{
			Nanite::GRayTracingManager.Remove(PrimitiveSceneInfo);
		}
	}

	FRayTracingSceneExtension& Extension;

	// FHashElementId::GetIndex() of the FRayTracingSceneExtension::CullingGroups entries to recompute.
	Experimental::TRobinHoodHashSet<int32> DirtyCullingGroups;

	bool bNeedPathTracedInvalidation = false;
};

FRayTracingSceneExtension::FRayTracingSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, CachedRayTracingData(InScene.PrimitiveData)
	, PrimitiveRayTracingDatas(InScene.PrimitiveData)
	, RelevantToPathTracing(InScene.PrimitiveData)
	, PrimitiveRayTracingGroupIds(InScene.PrimitiveData)
	, bCachedRayTracingExcludeDecals(RayTracing::ShouldExcludeDecals())
{
	DynamicGeometryUpdateManager = MakePimpl<FRayTracingDynamicGeometryUpdateManager>();
}

void FRayTracingSceneExtension::ApplyWorldOffset(const FVector& InOffset)
{
	for (auto& CullingGroupPair : CullingGroups)
	{
		CullingGroupPair.Value.Bounds.Origin += InOffset;
	}
}

void FRayTracingSceneExtension::InitExtension(FScene& InScene)
{
	// PostSceneUpdate needs the pre-update transform to tell an actual move from a redundant transform update.
	InScene.PrimitiveData.Transforms.EnableCopyOnWrite();
}

bool FRayTracingSceneExtension::ShouldCreateExtension(FScene& Scene)
{
	return IsRayTracingAllowed();
}

ISceneExtensionUpdater* FRayTracingSceneExtension::CreateUpdater()
{
	return new FRayTracingSceneExtensionUpdater(*this);
}

void FRayTracingSceneExtension::ReleaseUnusedPersistentSBTs()
{
	if (GRayTracingSBTImmediateRelease)
	{
		RayTracingPersistentSBTState.MaterialSBT.bUsedThisFrame = false;
		RayTracingPersistentSBTState.PathTracingSBT.bUsedThisFrame = false;
		RayTracingPersistentSBTState.InlineSBT.bUsedThisFrame = false;
		return;
	}

	auto ReleaseSBTIfUnused = [&](FRayTracingPersistentSBTState::FTrackedSBT& TrackedSBT)
	{
		if (TrackedSBT.ID != INDEX_NONE && !TrackedSBT.bUsedThisFrame)
		{
			RayTracingSBT.ReleasePersistentSBT(TrackedSBT.ID);
			TrackedSBT.Reset();
		}
	};

	ReleaseSBTIfUnused(RayTracingPersistentSBTState.MaterialSBT);
	ReleaseSBTIfUnused(RayTracingPersistentSBTState.PathTracingSBT);
	ReleaseSBTIfUnused(RayTracingPersistentSBTState.InlineSBT);

	RayTracingPersistentSBTState.MaterialSBT.bUsedThisFrame = false;
	RayTracingPersistentSBTState.PathTracingSBT.bUsedThisFrame = false;
	RayTracingPersistentSBTState.InlineSBT.bUsedThisFrame = false;
}

void FRayTracingSceneExtension::EndFrame()
{
	ReleaseUnusedPersistentSBTs();
	RayTracingSBT.EndFrame();
}

void FRayTracingSceneExtension::GatherRayGenShaders(
	const FSceneRenderer& SceneRenderer,
	const FLumenSceneFrameTemporaries& LumenFrameTemporaries,
	bool bIsPathTracing,
	TArray<FRHIRayTracingShader*>& OutRayGenShaders) const
{
	const TArray<FViewInfo>& Views = SceneRenderer.Views;
	const FViewFamilyInfo& ViewFamily = SceneRenderer.ViewFamily;
	const EShaderPlatform ShaderPlatform = SceneRenderer.ShaderPlatform;

	if (bIsPathTracing)
	{
		for (const FViewInfo& View : Views)
		{
			PathTracing::PrepareRayTracing(View, Scene, OutRayGenShaders);
		}
	}
	else
	{
		RayTracingDebug::PrepareRayTracing(ViewFamily, OutRayGenShaders);

		if (!IsForwardShadingEnabled(ShaderPlatform))
		{
			for (const FViewInfo& View : Views)
			{
				RayTracingShadows::PrepareRayTracing(View, OutRayGenShaders);
				RayTracing::PrepareGlobalIlluminationPlugin(View, OutRayGenShaders);
				RayTracing::PrepareVolumetricFogShadows(View, Scene, OutRayGenShaders);

				if (DoesPlatformSupportLumenGI(ShaderPlatform) && Lumen::UseHardwareRayTracing(ViewFamily))
				{
					if (SceneRenderer.IsLumenEnabled(View))
					{
						const EDiffuseIndirectMethod DiffuseIndirectMethod = LumenFrameTemporaries.GetViewMethods(View).DiffuseIndirectMethod;
						LumenScreenProbeGather::PrepareHardwareRayTracing(View, DiffuseIndirectMethod, OutRayGenShaders);
						LumenShortRangeAO::PrepareHardwareRayTracing(View, OutRayGenShaders);
						LumenRadianceCache::PrepareHardwareRayTracing(View, DiffuseIndirectMethod, OutRayGenShaders);
						LumenReflections::PrepareHardwareRayTracing(View, DiffuseIndirectMethod, OutRayGenShaders);
						LumenReSTIRGather::PrepareHardwareRayTracing(View, DiffuseIndirectMethod, OutRayGenShaders);
						LumenVisualize::PrepareHardwareRayTracing(View, DiffuseIndirectMethod, OutRayGenShaders);
						LumenWorldCache::PrepareHardwareRayTracing(View, DiffuseIndirectMethod, OutRayGenShaders);
					}

					RayTracedTranslucency::PrepareHardwareRayTracing(View, Views, OutRayGenShaders);
				}

				MegaLights::PrepareHardwareRayTracing(View, Scene, OutRayGenShaders);
				MegaLights::PrepareHardwareRayTracingVisualize(View, OutRayGenShaders);

				LumenPT::PrepareHardwareRayTracing(View, OutRayGenShaders);
				LumenPTWorldCache::PrepareHardwareRayTracing(View, OutRayGenShaders);
				LumenPTVisualize::PrepareHardwareRayTracing(View, OutRayGenShaders);
			}
		}
	}
}

void FRayTracingSceneExtension::SetupPipelineStatesAndSBT(
	FRDGBuilder& GraphBuilder,
	FSceneRenderer& SceneRenderer,
	const FLumenSceneFrameTemporaries& LumenFrameTemporaries,
	bool bAnyInlineHardwareRayTracingPassEnabled,
	bool& bOutIsUsingFallbackRTPSO)
{
	TArray<FViewInfo>& Views = SceneRenderer.Views;
	if (!IsRayTracingEnabled() || Views.IsEmpty())
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingSceneExtension::SetupPipelineStatesAndSBT);

	if (!GRHISupportsRayTracingShaders && !GRHISupportsInlineRayTracing)
	{
		return;
	}

	const EShaderPlatform ShaderPlatform = SceneRenderer.ShaderPlatform;
	const bool bIsPathTracing = SceneRenderer.ViewFamily.EngineShowFlags.As<FLightingShowFlags>().PathTracing;
	const bool bHasShaderBindingLayout = RayTracing::GetShaderBindingLayout(ShaderPlatform) != nullptr;

	uint32 MaxLocalBindingDataSize = 0;
	ERayTracingShaderBindingMode ShaderBindingMode = ERayTracingShaderBindingMode::Disabled;
	bool bMaterialRayTracingSBTRequired = false;

	FRayTracingPersistentSBTState::FTrackedSBT& MaterialOrPathTracingSBT = bIsPathTracing
		? RayTracingPersistentSBTState.PathTracingSBT
		: RayTracingPersistentSBTState.MaterialSBT;

	if (GRHISupportsRayTracingShaders)
	{
		TArray<FRHIRayTracingShader*> RayGenShaders;
		RayGenShaders.Reserve(256);

		GatherRayGenShaders(SceneRenderer, LumenFrameTemporaries, bIsPathTracing, RayGenShaders);

		if (Views.Num() > 1)
		{
			DeduplicateRayGenerationShaders(RayGenShaders);
		}

		if (RayGenShaders.Num())
		{
			RayTracing::CreateMaterialPipeline(GraphBuilder, SceneRenderer, *this, RayGenShaders, MaxLocalBindingDataSize, bOutIsUsingFallbackRTPSO);

			EnumAddFlags(ShaderBindingMode, ERayTracingShaderBindingMode::RTPSO);
			bMaterialRayTracingSBTRequired = true;

			if (bHasShaderBindingLayout && MaterialOrPathTracingSBT.ID == INDEX_NONE)
			{
				MaterialOrPathTracingSBT.ID = RayTracingSBT.AllocatePersistentSBTID(GraphBuilder.RHICmdList, ERayTracingShaderBindingMode::RTPSO);
			}

			MaterialOrPathTracingSBT.bUsedThisFrame = true;
		}
		else if (GRayTracingSBTImmediateRelease && MaterialOrPathTracingSBT.ID != INDEX_NONE)
		{
			RayTracingSBT.ReleasePersistentSBT(MaterialOrPathTracingSBT.ID);
			MaterialOrPathTracingSBT.Reset();
		}
	}

	if (bAnyInlineHardwareRayTracingPassEnabled && GRHIGlobals.RayTracing.RequiresInlineRayTracingSBT)
	{
		if (RayTracingPersistentSBTState.InlineSBT.ID == INDEX_NONE)
		{
			RayTracingPersistentSBTState.InlineSBT.ID = RayTracingSBT.AllocatePersistentSBTID(GraphBuilder.RHICmdList, ERayTracingShaderBindingMode::Inline);
		}

		RayTracingPersistentSBTState.InlineSBT.bUsedThisFrame = true;
		EnumAddFlags(ShaderBindingMode, ERayTracingShaderBindingMode::Inline);
	}
	else if (GRayTracingSBTImmediateRelease && RayTracingPersistentSBTState.InlineSBT.ID != INDEX_NONE)
	{
		RayTracingSBT.ReleasePersistentSBT(RayTracingPersistentSBTState.InlineSBT.ID);
		RayTracingPersistentSBTState.InlineSBT.Reset();
	}

	if (ShaderBindingMode != ERayTracingShaderBindingMode::Disabled)
	{
		RayTracingSBT.CheckPersistentRHI(GraphBuilder.RHICmdList, MaxLocalBindingDataSize);

		if (bHasShaderBindingLayout)
		{
			bool bFirstViewWithRayTracingPass = true;

			for (FViewInfo& View : Views)
			{
				if (View.bHasAnyRayTracingPass)
				{
					if (MaterialOrPathTracingSBT.ID != INDEX_NONE)
					{
						View.MaterialRayTracingData.ShaderBindingTable = RayTracingSBT.GetPersistentSBT(MaterialOrPathTracingSBT.ID);

						if (!GRayTracingSBTImmediateRelease)
						{
							if (View.MaterialRayTracingData.PipelineState)
							{
								MaterialOrPathTracingSBT.LastValidPipelineState = View.MaterialRayTracingData.PipelineState;
							}
							else if (MaterialOrPathTracingSBT.LastValidPipelineState)
							{
								View.MaterialRayTracingData.PipelineState = MaterialOrPathTracingSBT.LastValidPipelineState;
							}
						}
					}
					else
					{
						View.MaterialRayTracingData.ShaderBindingTable = nullptr;
					}

					View.bOwnsShaderBindingTables = bFirstViewWithRayTracingPass;
					bFirstViewWithRayTracingPass = false;
				}
			}
		}
		else
		{
			for (FViewInfo& View : Views)
			{
				if (!View.bHasAnyRayTracingPass)
				{
					continue;
				}

				View.bTransientShaderBindingTables = true;

				if (bMaterialRayTracingSBTRequired)
				{
					View.MaterialRayTracingData.ShaderBindingTable = RayTracingSBT.AllocateTransientRHI(
						GraphBuilder.RHICmdList,
						ERayTracingShaderBindingMode::RTPSO,
						ERayTracingHitGroupIndexingMode::Allow,
						MaxLocalBindingDataSize);
				}
			}
		}

		if (RayTracingPersistentSBTState.InlineSBT.ID != INDEX_NONE)
		{
			FRDGBufferRef InlineBindingDataBuffer = RayTracingSBT.GetPersistentInlineBindingDataBuffer(GraphBuilder, RayTracingPersistentSBTState.InlineSBT.ID);

			for (FViewInfo& View : Views)
			{
				if (View.bHasAnyRayTracingPass)
				{
					View.InlineRayTracingBindingDataBuffer = InlineBindingDataBuffer;
				}
			}
		}
	}
}

void FRayTracingSceneExtension::DispatchWorldUpdates(
	FRDGBuilder& GraphBuilder,
	FSceneRenderer& SceneRenderer,
	FRDGBufferRef& OutDynamicGeometryScratchBuffer,
	ERHIPipeline ResourceAccessPipelines)
{
	OutDynamicGeometryScratchBuffer = nullptr;

	check(IsRayTracingEnabled() && !SceneRenderer.Views.IsEmpty());

	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingSceneExtension::DispatchWorldUpdates);

	FRayTracingScene& RayTracingScene = Scene.RayTracingScene;

	{
		SCOPE_CYCLE_COUNTER(STAT_WaitRayTracingSceneInitTask);
		RayTracingScene.InitTask.Wait();
		RayTracingScene.InitTask = {};
	}

	const bool bRayTracingAsyncBuild = CVarRayTracingAsyncBuild.GetValueOnRenderThread() != 0 && GRHISupportsRayTracingAsyncBuildAccelerationStructure;
	const ERDGPassFlags ComputePassFlags = bRayTracingAsyncBuild ? ERDGPassFlags::AsyncCompute : ERDGPassFlags::Compute;
	FSceneUniformBuffer& SceneUniforms = SceneRenderer.GetSceneUniforms();

	Nanite::GRayTracingManager.PreRender(GraphBuilder, SceneUniforms, Scene.GPUScene, SceneRenderer.GetActiveSceneTexturesConfig().Extent);

	RDG_GPU_MASK_SCOPE(GraphBuilder, GRayTracingMultiGpuTLASMask ? GraphBuilder.RHICmdList.GetGPUMask() : FRHIGPUMask::All());

	DynamicGeometryUpdateManager->AddDynamicGeometryUpdatePass(
		GraphBuilder,
		ComputePassFlags,
		SceneRenderer.GetSceneUniformBufferRef(GraphBuilder),
		ResourceAccessPipelines,
		OutDynamicGeometryScratchBuffer);

	if (FRayTracingScene::IsTracingFeedbackFrozen())
	{
		// Shown in every view mode, since a frozen set silently keeps skipping the same dynamic updates.
		SceneRenderer.OnGetOnScreenMessages.AddLambda([](FScreenMessageWriter& ScreenMessageWriter) -> void
			{
				static const FText Message = NSLOCTEXT("Renderer", "RayTracingFeedbackFrozen",
					"Ray tracing feedback is frozen.");
				ScreenMessageWriter.DrawLine(Message, 10, FColor::Orange);
			});
	}

	{
		RDG_EVENT_SCOPE_STAT(GraphBuilder, RayTracingScene, "RayTracingScene");

		RayTracingScene.Update(GraphBuilder, SceneUniforms, &Scene.GPUScene, ComputePassFlags);
		RayTracingScene.Build(GraphBuilder, ComputePassFlags | ERDGPassFlags::NeverCull, OutDynamicGeometryScratchBuffer);
	}

	GraphBuilder.AddDispatchHint();
}

void FRayTracingSceneExtension::SetupRenderingData(
	FRDGBuilder& GraphBuilder,
	FSceneRenderer& SceneRenderer,
	const FLumenSceneFrameTemporaries& LumenFrameTemporaries,
	RayTracing::FGatherInstancesTaskData& RayTracingGatherInstancesTaskData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingSceneExtension::SetupRenderingData);

	RDG_GPU_MASK_SCOPE(GraphBuilder, GRayTracingMultiGpuTLASMask ? GraphBuilder.RHICmdList.GetGPUMask() : FRHIGPUMask::All());

	TArray<FViewInfo>& Views = SceneRenderer.Views;
	const FViewFamilyInfo& ViewFamily = SceneRenderer.ViewFamily;
	const bool bIsPathTracing = ViewFamily.EngineShowFlags.As<FLightingShowFlags>().PathTracing;

	bool bAnyInlineHardwareRayTracingPassEnabled = false;

	for (const TSharedRef<ISceneViewExtension, ESPMode::ThreadSafe>& ViewExtension : ViewFamily.ViewExtensions)
	{
		if (EnumHasAnyFlags(ViewExtension->GetFlags(), ESceneViewExtensionFlags::RequiresHardwareInlineRayTracing))
		{
			bAnyInlineHardwareRayTracingPassEnabled = true;
		}
	}

	for (FViewInfo& View : Views)
	{
		if (View.bHasAnyRayTracingPass)
		{
			LumenHardwareRayTracing::SetupUniformBuffer(View);
		}

		if (Lumen::AnyLumenHardwareRayTracingPassEnabled(&Scene, View)
			|| MegaLights::UseHardwareRayTracing(ViewFamily)
			|| RayTracingDebug::UseInlineHardwareRayTracing(ViewFamily)
			|| LumenPT::IsEnabled(ViewFamily)
			|| LumenWorldCache::IsEnabled(ViewFamily))
		{
			bAnyInlineHardwareRayTracingPassEnabled = true;
		}
	}

	const bool bShouldRenderNanite = SceneRenderer.ShouldRenderNanite();

	SceneRenderer.GetSceneExtensionRenderer<FNaniteRayTracingSceneExtensionRenderer>().UpdateUniformBuffer(GraphBuilder, bShouldRenderNanite);

	{
		SCOPE_CYCLE_COUNTER(STAT_WaitRayTracingDynamicBindings);
		RayTracing::WaitForDynamicBindings(RayTracingGatherInstancesTaskData);
	}

	bool bIsUsingFallbackRTPSO = false;
	SetupPipelineStatesAndSBT(GraphBuilder, SceneRenderer, LumenFrameTemporaries, bAnyInlineHardwareRayTracingPassEnabled, bIsUsingFallbackRTPSO);

	{
		SCOPE_CYCLE_COUNTER(STAT_WaitRayTracingVisibleShaderBindingsFinalizeTask);
		RayTracing::FinishGatherVisibleShaderBindings(RayTracingGatherInstancesTaskData);
	}

	TConstArrayView<FRayTracingShaderBindingData> VisibleRayTracingShaderBindings = RayTracing::GetVisibleShaderBindings(RayTracingGatherInstancesTaskData);
	FRayTracingShaderBindingDataOneFrameArray& DirtyPersistentRayTracingShaderBindings = GraphBuilder.AllocArray<FRayTracingShaderBindingData>();

	bool bRequireBindingsUpdate = false;

	for (const FViewInfo& View : Views)
	{
		bRequireBindingsUpdate |= View.MaterialRayTracingData.ShaderBindingTable || (RayTracingPersistentSBTState.InlineSBT.ID != INDEX_NONE);
	}

	if (bRequireBindingsUpdate)
	{
		const bool bForceAllDirty = bIsUsingFallbackRTPSO;
		DirtyPersistentRayTracingShaderBindings = RayTracingSBT.GetDirtyBindings(VisibleRayTracingShaderBindings, bForceAllDirty);
	}

	FRDGBufferRef LumenHardwareRayTracingHitDataBuffer = nullptr;
	if (bAnyInlineHardwareRayTracingPassEnabled)
	{
		LumenHardwareRayTracingHitDataBuffer = SceneRenderer.GetSceneExtensionRenderer<FLumenSceneRenderer>().SetupHardwareRayTracingHitGroupBuffer(GraphBuilder, VisibleRayTracingShaderBindings);
	}

	FRDGPassRef SharedRayTracingBindingsPass = nullptr;
	FSceneRenderingBulkObjectAllocator& Allocator = SceneRenderer.Allocator;

	for (FViewInfo& View : Views)
	{
		View.LumenHardwareRayTracingHitDataBuffer = LumenHardwareRayTracingHitDataBuffer;

		if (!View.bOwnsShaderBindingTables)
		{
			View.RayTracingBindingsPass = SharedRayTracingBindingsPass;
			continue;
		}

		if (View.MaterialRayTracingData.ShaderBindingTable)
		{
			RayTracing::SetupMaterialHitGroupBindings(
				GraphBuilder,
				SceneRenderer,
				*this,
				View,
				View.bTransientShaderBindingTables ? VisibleRayTracingShaderBindings : DirtyPersistentRayTracingShaderBindings);
		}

		FSetRayTracingBindingsPassParams* PassParams = GraphBuilder.AllocParameters<FSetRayTracingBindingsPassParams>();
		PassParams->Scene = SceneRenderer.GetSceneUniformBufferRef(GraphBuilder);
		PassParams->LumenHardwareRayTracingUniformBuffer = View.LumenHardwareRayTracingUniformBuffer;

		const FPathTracingLightFunctionMap* PathTracingLightFunctionMap = bIsPathTracing ? GetPathTracingLightFunctionMap(GraphBuilder) : nullptr;
		View.RayTracingBindingsPass = GraphBuilder.AddPass(RDG_EVENT_NAME("SetRayTracingBindings"), PassParams, ERDGPassFlags::Copy | ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[RenderScene = &Scene, &Allocator, PassParams, bIsPathTracing, &View, PathTracingLightFunctionMap](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(SetRayTracingBindings);

				check(View.MaterialRayTracingData.PipelineState || View.MaterialRayTracingData.MaterialBindings.Num() == 0);

				if (View.MaterialRayTracingData.PipelineState && (View.MaterialRayTracingData.MaterialBindings.Num() || View.MaterialRayTracingData.CallableBindings.Num()))
				{
					SetRayTracingShaderBindings(RHICmdList, Allocator, View.MaterialRayTracingData);

					if (bIsPathTracing)
					{
						PathTracing::SetupDefaultMissShader(RHICmdList, View);
						BindLightFunctionShadersPathTracing(RHICmdList, RenderScene, PathTracingLightFunctionMap, View, PassParams->Scene->GetRHI());
					}
					else
					{
						RayTracing::SetupDefaultMissShader(RHICmdList, View);
					}

					RHICmdList.CommitShaderBindingTable(View.MaterialRayTracingData.ShaderBindingTable);
				}
				else if (View.MaterialRayTracingData.ShaderBindingTable && !View.bTransientShaderBindingTables)
				{
					// Persistent records go stale when a geometry they bind takes over other resources (compaction, streaming) without any binding of this frame changing.
					// The commit rebinds them, and is a no-op when nothing is stale.
					RHICmdList.CommitShaderBindingTable(View.MaterialRayTracingData.ShaderBindingTable);
				}
			});

		if (!View.bTransientShaderBindingTables && View.MaterialRayTracingData.ShaderBindingTable)
		{
			SharedRayTracingBindingsPass = View.RayTracingBindingsPass;
		}
	}

	if (!bIsPathTracing && (RayTracingPersistentSBTState.InlineSBT.ID != INDEX_NONE))
	{
		FViewInfo::FRayTracingData* InlineRayTracingData = GraphBuilder.AllocObject<FViewInfo::FRayTracingData>();
		InlineRayTracingData->ShaderBindingTable = RayTracingSBT.GetPersistentSBT(RayTracingPersistentSBTState.InlineSBT.ID);

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingSceneExtension::SetupInlineHardwareRaytracingHitGroupBindings);

			const uint32 ShaderSlotsPerSegment = RayTracingSBT.GetNumShaderSlotsPerSegment();
			AddRayTracingLocalShaderBindingWriterTasks(GraphBuilder, DirtyPersistentRayTracingShaderBindings, InlineRayTracingData->MaterialBindings,
				[ShaderSlotsPerSegment, &RayTracingMeshCommands = CachedRayTracingMeshCommands](const FRayTracingShaderBindingData& RTShaderBindingData, FRayTracingLocalShaderBindingWriter* BindingWriter)
				{
					const FRayTracingMeshCommand& MeshCommand = RTShaderBindingData.GetRayTracingMeshCommand(RayTracingMeshCommands);

					for (uint32 SlotIndex = 0; SlotIndex < ShaderSlotsPerSegment; ++SlotIndex)
					{
						FRayTracingLocalShaderBindings& Binding = BindingWriter->AddWithExternalParameters();
						Binding.RecordIndex = RTShaderBindingData.SBTRecordIndex + SlotIndex;
						Binding.Geometry = RTShaderBindingData.RayTracingGeometry;
						Binding.SegmentIndex = MeshCommand.GeometrySegmentIndex;
						Binding.BindingType = RTShaderBindingData.BindingType;
						Binding.UserData = 0;
					}
				});
		}

		{
			FSetRayTracingBindingsInlinePassParams* PassParams = GraphBuilder.AllocParameters<FSetRayTracingBindingsInlinePassParams>();
			PassParams->InlineRayTracingBindingDataBuffer = RayTracingSBT.GetPersistentInlineBindingDataBuffer(GraphBuilder, RayTracingPersistentSBTState.InlineSBT.ID);

			GraphBuilder.AddPass(RDG_EVENT_NAME("SetRayTracingBindingsInline"), PassParams, ERDGPassFlags::Copy | ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[PassParams, &Allocator, InlineRayTracingData](FRDGAsyncTask, FRHICommandList& RHICmdList)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(SetRayTracingBindingsInline);

					SetRayTracingShaderBindings(RHICmdList, Allocator, *InlineRayTracingData);

					RHICmdList.CommitShaderBindingTable(InlineRayTracingData->ShaderBindingTable, PassParams->InlineRayTracingBindingDataBuffer->GetRHI());
				});
		}
	}

	GraphBuilder.AddPass(RDG_EVENT_NAME("UnlockStaticSBTAllocations"), ERDGPassFlags::NeverCull,
		[&SBT = RayTracingSBT](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			SBT.ResetStaticAllocationLock();
		}
	);
}

#endif // RHI_RAYTRACING
