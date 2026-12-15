// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LightSceneExtension.h"

#include "Components/DirectionalLightSceneProxy.h"
#include "Components/LightComponent.h"
#include "GPUScene.h"
#include "LightSceneInfo.h"
#include "LightSceneProxy.h"
#include "LocalLightSceneProxy.h"
#include "LogRenderer.h"
#include "RenderCore.h"
#include "RenderUtils.h"
#include "SceneCore.h"
#include "Shadows/LightPrimitivePairSceneExtension.h"
#include "StateStream/StateStreamRenderInterface.h"

IMPLEMENT_SCENE_EXTENSION(FLightSceneExtension);

using FLightEntity = UE::StateStream::Light::FEntity;
using FLightContext = UE::StateStream::TRenderConsumerContext<FLightEntity>;
#if WITH_EDITOR
using FInvisibleLightEntity = UE::StateStream::Light::FInvisibleEntity;
using FInvisibleLightContext = UE::StateStream::TEntityConsumerContext<FInvisibleLightEntity>;
#endif

namespace UE::SceneExtension::Light::Private
{

/** Uploads a stationary light's build data into its component's depth map. */
void ApplyStaticShadowDepthMap(FRHICommandListBase& RHICmdList, const UE::StateStream::Light::FStaticShadowDepthMapComponent& ComponentData)
{
	FStaticShadowDepthMap* DepthMap = ComponentData.DepthMap;
	// Uploaded from build data invalidated since: released here, in stream order with the new upload. A release render command
	// sent by the component could run after this upload, from a scene update that consumes the recreated entity first.
	if (DepthMap->UploadedGeneration != ComponentData.Generation)
	{
		DepthMap->ReleaseResource();
		DepthMap->UploadedGeneration = ComponentData.Generation;
	}
	DepthMap->Data = ComponentData.Data;
	// Nothing to upload when the map is already initialized, as BeginInitResource did.
	DepthMap->InitResource(RHICmdList);
}

} // namespace UE::SceneExtension::Light::Private

void FLightSceneExtension::InitExtension(FScene& InScene)
{
	if (FStateStreamSceneExtension* StateStreamExtension = InScene.GetExtensionPtr<FStateStreamSceneExtension>())
	{
		StateStreamExtension->AddStateStreams<FLightEntity>();
#if WITH_EDITOR
		StateStreamExtension->AddStateStreams<FInvisibleLightEntity>();
#endif
	}
}

FLightSceneInfo* FLightSceneExtension::GetLightSceneInfo(const FPendingAddedLights& PendingAddedLights, SceneData::FLightId SceneLightId) const
{
	if (FLightSceneInfo* const* PendingAdd = PendingAddedLights.Find(SceneLightId.GetIndex()))
	{
		return *PendingAdd;
	}
	return Scene.LightSceneData.LightSceneInfoCompact[SceneLightId].LightSceneInfo;
}

const FLightSceneChangeSet& FLightSceneExtension::UpdateSceneLights(FRDGBuilder& GraphBuilder, FSceneExtensionsUpdaters& SceneExtensionsUpdaters)
{
	SCOPED_NAMED_EVENT(FScene_UpdateAllLightSceneInfos, FColor::Orange);

	FScene::FLightSceneData& LightSceneData = Scene.LightSceneData;

	struct FFLightSceneChangeSetAllocation
	{
		TArray<SceneData::FLightId, SceneRenderingAllocator> RemovedLightIds;
		TArray<SceneData::FLightId, SceneRenderingAllocator> AddedLightIds;
		explicit FFLightSceneChangeSetAllocation(int32 InPreUpdateMaxIndex)
			: RemovedLightsMask(false, InPreUpdateMaxIndex)
			, PreUpdateChangeSet{TConstArrayView<SceneData::FLightId>(RemovedLightIds), TConstArrayView<SceneData::FLightId>(), RemovedLightsMask, InPreUpdateMaxIndex, -1 }
			, PostUpdateChangeSet{TConstArrayView<SceneData::FLightId>(RemovedLightIds), TConstArrayView<SceneData::FLightId>(AddedLightIds), RemovedLightsMask, InPreUpdateMaxIndex, -1 }
		{}
		FSceneRendererLightBitArray RemovedLightsMask;

		// These are the accessors to the data that are read only and can be passed around by pointer or reference as they are kept alive in the alloc.
		FLightSceneChangeSet PreUpdateChangeSet;
		FLightSceneChangeSet PostUpdateChangeSet;
	};
	// Allocate change set storage with graph builder lifetime such that we can safely pass it to async tasks.
	FFLightSceneChangeSetAllocation& ChangeSetAlloc = *GraphBuilder.AllocObject<FFLightSceneChangeSetAllocation>(LightSceneData.GetMaxId());

	LightSceneData.BeginPreUpdate();

	FEntityIndexArray RemovedEntities;
	ProcessRemovedLights(ChangeSetAlloc.RemovedLightIds, ChangeSetAlloc.RemovedLightsMask, RemovedEntities);

	ChangeSetAlloc.PreUpdateChangeSet.RemovedLightIds = ChangeSetAlloc.RemovedLightIds;
	ChangeSetAlloc.PostUpdateChangeSet.RemovedLightIds = ChangeSetAlloc.RemovedLightIds;

	SceneExtensionsUpdaters.PreLightsUpdate(GraphBuilder, ChangeSetAlloc.PreUpdateChangeSet);

	LightSceneData.EndPreUpdate();

	LightSceneData.UnlockAllocations();
	RemoveSceneLights(ChangeSetAlloc.RemovedLightIds, RemovedEntities);
	FPendingAddedLights PendingAddedLights;
	AllocateSceneLights(PendingAddedLights);
	LightSceneData.LockAllocations();

	TransferStateStream(GraphBuilder.RHICmdList, PendingAddedLights);
	AddSceneLights(PendingAddedLights, ChangeSetAlloc.AddedLightIds);
#if WITH_EDITOR
	UpdateInvisibleLights(GraphBuilder.RHICmdList);
#endif

	ChangeSetAlloc.PostUpdateChangeSet.PostUpdateMaxIndex = LightSceneData.GetMaxId();
	ChangeSetAlloc.PostUpdateChangeSet.AddedLightIds = ChangeSetAlloc.AddedLightIds;
	return ChangeSetAlloc.PostUpdateChangeSet;
}

void FLightSceneExtension::ProcessRemovedLights(FLightIdArray& InOutRemovedLightIds, FSceneRendererLightBitArray& InOutRemovedLightsMask, FEntityIndexArray& OutRemovedEntities)
{
	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer)
	{
		return;
	}

	// A light created and deleted within one window was never bound: RemoveSceneLights frees its proxy.
	Consumer->ForeachDeletedEntities([&](const FLightEntity&, const FLightContext& Context)
	{
		const SceneData::FLightId SceneLightId = Context.SceneDataId;
		if (!SceneLightId.IsValid())
		{
			return;
		}
		InOutRemovedLightIds.Add(SceneLightId);
		InOutRemovedLightsMask[SceneLightId] = true;
		Scene.LightSceneData.DirtyState.MarkDeleted(SceneLightId);
		OutRemovedEntities.Add(Context.EntityIndex);

		// NumVisibleLights_AnyThread was counted down as the light unregistered (FSceneInterface::AdjustVisibleLights).
		DEC_DWORD_STAT(STAT_SceneLights);
	});
}

void FLightSceneExtension::RemoveSceneLights(TConstArrayView<SceneData::FLightId> RemovedLightIds, TConstArrayView<int32> RemovedEntities)
{
	FScene::FLightSceneData& LightSceneData = Scene.LightSceneData;
	for (const SceneData::FLightId SceneLightId : RemovedLightIds)
	{
		FLightSceneInfo* LightSceneInfo = LightSceneData.LightSceneInfoCompact[SceneLightId].LightSceneInfo;
		FScopeCycleCounter Context(LightSceneInfo->Proxy->GetStatId());
		Scene.RemoveLightSceneInfo_RenderThread(LightSceneInfo);
		LightSceneData.Free(SceneLightId);
	}

	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer)
	{
		check(RemovedEntities.IsEmpty());
		return;
	}

	// Their ids are freed: a stale binding would hide a recreated entity from the created walk.
	for (const int32 EntityIndex : RemovedEntities)
	{
		Consumer->RemoveRenderData<FLightEntity>(EntityIndex);
	}

	// Created and deleted within one window: no scene info ever adopts the proxy, and the scene owns it.
	Consumer->ForeachFilteredComponents(
		UE::StateStream::Filter::Created && UE::StateStream::Filter::Deleted && UE::StateStream::Filter::Valid<UE::StateStream::Light::FProxyComponent>,
		[](const UE::StateStream::TComponentIterator<FLightEntity>& ComponentIterator, const FLightContext&)
	{
		delete ComponentIterator.GetComponentData<UE::StateStream::Light::FProxyComponent>().SceneProxy;
	});
}

void FLightSceneExtension::AllocateSceneLights(FPendingAddedLights& OutPendingAddedLights)
{
	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer)
	{
		return;
	}

	// Created walks only report unbound entities, so each light is allocated once. RemoveSceneLights freed the proxy of one already deleted
	// (skipped here rather than filtered out: a !Deleted filter copies the whole valid set on every update).
	Consumer->ForeachFilteredComponents(
		UE::StateStream::Filter::Created && UE::StateStream::Filter::Valid<UE::StateStream::Light::FProxyComponent>,
		[this, Consumer, &OutPendingAddedLights](const UE::StateStream::TComponentIterator<FLightEntity>& ComponentIterator, const FLightContext& Context)
	{
		if (Context.bIsDeleted)
		{
			return;
		}

		FLightSceneProxy* SceneProxy = ComponentIterator.GetComponentData<UE::StateStream::Light::FProxyComponent>().SceneProxy;
		if (!SceneProxy)
		{
			return;
		}

		FLightSceneInfo* LightSceneInfo = new FLightSceneInfo(SceneProxy, true);
		SceneProxy->LightSceneInfo = LightSceneInfo;
		// NumVisibleLights_AnyThread was counted up as the light registered (FSceneInterface::AdjustVisibleLights).
		INC_DWORD_STAT(STAT_SceneLights);

		LightSceneInfo->Id = Scene.LightSceneData.Allocate(0 /* type ID TODO */);
		Consumer->AddRenderData<FLightEntity>(Context.EntityIndex, LightSceneInfo->Id.GetIndex());
		OutPendingAddedLights.Add(LightSceneInfo->Id.GetIndex(), LightSceneInfo);
	});
}

void FLightSceneExtension::TransferStateStream(FRHICommandListBase& RHICmdList, const FPendingAddedLights& PendingAddedLights)
{
	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer)
	{
		check(PendingAddedLights.IsEmpty());
		return;
	}

	FScene::FLightSceneData& LightSceneData = Scene.LightSceneData;

	// A light being added has no LightSceneInfoCompact until AddSceneLights, so its updates take an invalid id.
	auto IsPendingAdd = [&PendingAddedLights](SceneData::FLightId SceneLightId)
	{
		return PendingAddedLights.Contains(SceneLightId.GetIndex());
	};

	// Only local lights publish the radius and the clip ranges.
	// The radius goes before the transforms, so a light moved in the same update builds its compact data from the new radius.
	FLightIdArray ResizedLightIds;
	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FRadiusComponent& ComponentData, const FLightContext& Context)
	{
		const SceneData::FLightId SceneLightId = Context.SceneDataId;
		FLightSceneProxy* Proxy = GetLightSceneInfo(PendingAddedLights, SceneLightId)->Proxy;
		check(Proxy->IsLocalLight());
		static_cast<FLocalLightSceneProxy*>(Proxy)->UpdateRadius(ComponentData.Radius);
		if (!IsPendingAdd(SceneLightId))
		{
			ResizedLightIds.Add(SceneLightId);
		}
	});

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FLocalComponent& ComponentData, const FLightContext& Context)
	{
		FLightSceneProxy* Proxy = GetLightSceneInfo(PendingAddedLights, Context.SceneDataId)->Proxy;
		check(Proxy->IsLocalLight());
		static_cast<FLocalLightSceneProxy*>(Proxy)->UpdateClipRanges(ComponentData.ClipMin, ComponentData.ClipMax);
	});

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FTransformComponent& ComponentData, const FLightContext& Context)
	{
		SCOPE_CYCLE_COUNTER(STAT_UpdateSceneLightTime);
		const SceneData::FLightId SceneLightId = Context.SceneDataId;
		FLightSceneInfo* LightSceneInfo = GetLightSceneInfo(PendingAddedLights, SceneLightId);
		if (IsPendingAdd(SceneLightId))
		{
			// A new proxy has no transform to compare with, and its compact data and interactions are built when it is added.
			LightSceneInfo->Proxy->SetTransform(ComponentData.LightToWorld, ComponentData.Position);
		}
		else
		{
			Scene.UpdateLightTransform_RenderThread(SceneLightId, LightSceneInfo, ComponentData.LightToWorld, ComponentData.Position);
		}
	});

	// A resized light that did not move rebuilds its compact data from its new radius; the dirty walk below re-uploads it. Only a light
	// with shadow caster pairs also updates its pairs: the others had none built when they were added.
	const UE::Shadow::FLightPrimitivePairSceneExtension& LightPrimitivePairs = Scene.GetExtension<UE::Shadow::FLightPrimitivePairSceneExtension>();
	for (const SceneData::FLightId SceneLightId : ResizedLightIds)
	{
		if (!LightSceneData.TransformDirty.IsDirty(SceneLightId))
		{
			FLightSceneInfo* LightSceneInfo = GetLightSceneInfo(PendingAddedLights, SceneLightId);
			if (LightPrimitivePairs.HasLight(SceneLightId))
			{
				Scene.UpdateLightTransform_RenderThread(SceneLightId, LightSceneInfo, LightSceneInfo->Proxy->LightToWorld, LightSceneInfo->Proxy->Position);
			}
			else
			{
				LightSceneData.LightSceneInfoCompact.GetWriteReference(SceneLightId).Init(LightSceneInfo);
			}
		}
	}

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FColorComponent& ComponentData, const FLightContext& Context)
	{
		SCOPE_CYCLE_COUNTER(STAT_UpdateSceneLightTime);
		const SceneData::FLightId SceneLightId = Context.SceneDataId;
		FLightSceneProxy* Proxy = GetLightSceneInfo(PendingAddedLights, SceneLightId)->Proxy;

		// Mobile renderer:
		// a light with no color/intensity can cause the light to be ignored when rendering.
		// thus, lights that change state in this way must update the draw lists.
		if (GetFeatureLevelShadingPath(Scene.FeatureLevel) == EShadingPath::Mobile
			&& Proxy->GetLightType() == LightType_Directional
			&& ComponentData.Color.IsAlmostBlack() != Proxy->GetColor().IsAlmostBlack())
		{
			Scene.bScenesPrimitivesNeedStaticMeshElementUpdate = true;
			UE_CLOGF(!GIsEditor, LogRenderer, Log, "Forcing update for all mesh draw commands: Toggle directional light");
		}

		// Path Tracing: something about the light has changed, restart path traced accumulation
		Scene.InvalidatePathTracedOutput();

		Proxy->SetColor(ComponentData.Color);
		Proxy->IndirectLightingScale = ComponentData.IndirectLightingScale;
		Proxy->VolumetricScatteringIntensity = ComponentData.VolumetricScatteringIntensity;

		if (!IsPendingAdd(SceneLightId))
		{
			LightSceneData.LightSceneInfoCompact.GetWriteReference(SceneLightId).Color = ComponentData.Color;
		}
	});

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FFunctionComponent& ComponentData, const FLightContext& Context)
	{
		GetLightSceneInfo(PendingAddedLights, Context.SceneDataId)->Proxy->LightFunctionMaterial = ComponentData.MaterialProxy;
	});

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FTransmissionComponent& ComponentData, const FLightContext& Context)
	{
		// A mobile shadow-casting light has no transmission; elsewhere it needs dynamic shadows and no static shadowing.
		FLightSceneProxy* Proxy = GetLightSceneInfo(PendingAddedLights, Context.SceneDataId)->Proxy;
		if (ComponentData.bCastShadows && IsMobilePlatform(Scene.GetShaderPlatform()))
		{
			Proxy->bTransmission = false;
		}
		else
		{
			Proxy->bTransmission = ComponentData.bTransmission && Proxy->bCastDynamicShadow && !Proxy->bStaticShadowing;
		}
	});

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FSelectionComponent& ComponentData, const FLightContext& Context)
	{
		GetLightSceneInfo(PendingAddedLights, Context.SceneDataId)->Proxy->SetSelected(ComponentData.bIsSelected);
	});

	// Only directional lights publish these two. A live directional light takes these five fields and its sun disk colour scale;
	// the rest of both components is read at construction.
	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FDirectionalComponent& ComponentData, const FLightContext& Context)
	{
		FLightSceneProxy* Proxy = GetLightSceneInfo(PendingAddedLights, Context.SceneDataId)->Proxy;
		check(Proxy->GetLightType() == LightType_Directional);
		FDirectionalLightSceneProxy* DirectionalProxy = static_cast<FDirectionalLightSceneProxy*>(Proxy);
		DirectionalProxy->bEnableLightShaftOcclusion = ComponentData.bEnableLightShaftOcclusion;
		DirectionalProxy->LightShaftOverrideDirection = ComponentData.LightShaftOverrideDirection;
		DirectionalProxy->LightSourceAngle = ComponentData.LightSourceAngle;
		DirectionalProxy->LightSourceSoftAngle = ComponentData.LightSourceSoftAngle;
		DirectionalProxy->ShadowSourceAngleFactor = ComponentData.ShadowSourceAngleFactor;
	});

	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FAtmosphereComponent& ComponentData, const FLightContext& Context)
	{
		FLightSceneProxy* Proxy = GetLightSceneInfo(PendingAddedLights, Context.SceneDataId)->Proxy;
		check(Proxy->GetLightType() == LightType_Directional);
		static_cast<FDirectionalLightSceneProxy*>(Proxy)->SetAtmosphereSunDiskColorScale(ComponentData.AtmosphereSunDiskColorScale);
	});

	// Before the adds below, so a new stationary light is added with its depth map uploaded.
	Consumer->ForeachDirtyComponents([&](const UE::StateStream::Light::FStaticShadowDepthMapComponent& ComponentData, const FLightContext&)
	{
		UE::SceneExtension::Light::Private::ApplyStaticShadowDepthMap(RHICmdList, ComponentData);
	});

	// Any change re-uploads the light. Created entities count as dirty.
	auto GPUSceneDirtyRW = LightSceneData.GPUSceneDirty.GetWriteView();
	Consumer->ForeachDirtyEntities([&](const FLightEntity&, const FLightContext& Context)
	{
		GPUSceneDirtyRW.MarkDirty(Context.SceneDataId);
	});
}

void FLightSceneExtension::AddSceneLights(const FPendingAddedLights& PendingAddedLights, FLightIdArray& InOutAddedLightIds)
{
	// Added after their first values, so the compact, octree element and interactions are built from them.
	auto SceneLightSceneInfoCompact = Scene.LightSceneData.LightSceneInfoCompact.GetWriteView();
	for (const TPair<int32, FLightSceneInfo*>& PendingAdd : PendingAddedLights)
	{
		FLightSceneInfo* LightSceneInfo = PendingAdd.Value;
		SceneLightSceneInfoCompact[LightSceneInfo->Id] = FLightSceneInfoCompact(LightSceneInfo);
		Scene.AddLightSceneInfo_RenderThread(LightSceneInfo);
		InOutAddedLightIds.Add(LightSceneInfo->Id);
	}
}

#if WITH_EDITOR
void FLightSceneExtension::UpdateInvisibleLights(FRHICommandListBase& RHICmdList)
{
	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer)
	{
		check(InvisibleLightsByEntity.IsEmpty());
		return;
	}

	// Ungated walks: they report every entity, so the deleted walk runs first and the created walk skips what it deleted.
	Consumer->ForeachDeletedEntities([&](const FInvisibleLightEntity&, const FInvisibleLightContext& Context)
	{
		FLightSceneInfo* LightSceneInfo = nullptr;
		if (InvisibleLightsByEntity.RemoveAndCopyValue(Context.EntityIndex, LightSceneInfo))
		{
			DEC_DWORD_STAT(STAT_SceneLights);
			Scene.InvisibleLights.RemoveAt(LightSceneInfo->Id);
			delete LightSceneInfo->Proxy;
			delete LightSceneInfo;
			return;
		}

		// Created and deleted within one window: no scene info ever adopts the proxy, and the scene owns it.
		UE::StateStream::Light::FProxyComponent ProxyComponent;
		if (Consumer->ExtractComponentData<FInvisibleLightEntity>(Context.EntityIndex, ProxyComponent))
		{
			delete ProxyComponent.SceneProxy;
		}
	});

	Consumer->ForeachCreatedEntities([&](const FInvisibleLightEntity&, const FInvisibleLightContext& Context)
	{
		UE::StateStream::Light::FProxyComponent ProxyComponent;
		if (Context.bIsDeleted || !Consumer->ExtractComponentData<FInvisibleLightEntity>(Context.EntityIndex, ProxyComponent) || !ProxyComponent.SceneProxy)
		{
			return;
		}

		UE::StateStream::Light::FTransformComponent TransformComponent;
		if (Consumer->ExtractComponentData<FInvisibleLightEntity>(Context.EntityIndex, TransformComponent))
		{
			ProxyComponent.SceneProxy->SetTransform(TransformComponent.LightToWorld, TransformComponent.Position);
		}
		UE::StateStream::Light::FStaticShadowDepthMapComponent DepthMapComponent;
		if (Consumer->ExtractComponentData<FInvisibleLightEntity>(Context.EntityIndex, DepthMapComponent))
		{
			UE::SceneExtension::Light::Private::ApplyStaticShadowDepthMap(RHICmdList, DepthMapComponent);
		}

		FLightSceneInfo* LightSceneInfo = new FLightSceneInfo(ProxyComponent.SceneProxy, false);
		ProxyComponent.SceneProxy->LightSceneInfo = LightSceneInfo;
		INC_DWORD_STAT(STAT_SceneLights);
		LightSceneInfo->Id = Scene.InvisibleLights.Add(FLightSceneInfoCompact(LightSceneInfo));
		InvisibleLightsByEntity.Add(Context.EntityIndex, LightSceneInfo);
	});

	// The volume the stationary light overlap view mode draws: a hidden local light takes its radius and clip range changes.
	auto FindLocalLight = [this](const FInvisibleLightContext& Context) -> FLightSceneInfo*
	{
		FLightSceneInfo* const* LightSceneInfo = InvisibleLightsByEntity.Find(Context.EntityIndex);
		if (!LightSceneInfo)
		{
			return nullptr;
		}
		check((*LightSceneInfo)->Proxy->IsLocalLight());
		return *LightSceneInfo;
	};
	Consumer->ForeachDirtyComponents([this, &FindLocalLight](const UE::StateStream::Light::FRadiusComponent& ComponentData, const FInvisibleLightContext& Context)
	{
		if (FLightSceneInfo* LightSceneInfo = FindLocalLight(Context))
		{
			static_cast<FLocalLightSceneProxy*>(LightSceneInfo->Proxy)->UpdateRadius(ComponentData.Radius);
			Scene.InvisibleLights[LightSceneInfo->Id] = FLightSceneInfoCompact(LightSceneInfo);
		}
	});
	Consumer->ForeachDirtyComponents([&FindLocalLight](const UE::StateStream::Light::FLocalComponent& ComponentData, const FInvisibleLightContext& Context)
	{
		if (FLightSceneInfo* LightSceneInfo = FindLocalLight(Context))
		{
			static_cast<FLocalLightSceneProxy*>(LightSceneInfo->Proxy)->UpdateClipRanges(ComponentData.ClipMin, ComponentData.ClipMax);
		}
	});
}
#endif // WITH_EDITOR
