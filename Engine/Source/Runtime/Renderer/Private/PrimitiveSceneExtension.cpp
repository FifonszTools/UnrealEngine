// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PrimitiveSceneExtension.h"

#include "LogRenderer.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneProxy.h"
#include "PrimitiveTracing.h"
#include "RenderCore.h"
#include "SceneExtensions.h"
#include "Shadows/LightPrimitivePairSceneExtension.h"
#include "StateStream/StateStreamSceneExtension.h"
#include "Streaming/SimpleStreamableAssetManager.h"

IMPLEMENT_SCENE_EXTENSION(FPrimitiveSceneExtension);

using FPrimitiveEntity = UE::StateStream::Primitive::FEntity;
using FPrimitiveContext = UE::StateStream::TRenderConsumerContext<FPrimitiveEntity>;
using FPrimitiveProxyComponent = UE::StateStream::Primitive::FProxyComponent;
using FPrimitiveTransformComponent = UE::StateStream::Primitive::FTransformComponent;

void FPrimitiveSceneExtension::InitExtension(FScene& InScene)
{
	if (FStateStreamSceneExtension* StateStreamExtension = InScene.GetExtensionPtr<FStateStreamSceneExtension>())
	{
		StateStreamExtension->AddStateStreams<FPrimitiveEntity>();
	}
}

void FPrimitiveSceneExtension::BeginUpdateScenePrimitives(FRDGBuilder& GraphBuilder, FSceneUpdateChangeSetStorage& ChangeSetStorage,
	TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& DeletedPrimitives, FPendingEntities& OutPendingEntities)
{
	ProcessRemovedPrimitives(ChangeSetStorage, DeletedPrimitives, OutPendingEntities.Removed);

	// Before the added primitives take their transform and anything reads the frame's transforms: a primitive added while the frame blends
	// toward its teleport takes the transform as written. The tag walks go by entity, bound or not.
	SnapTaggedTransforms();

	ProcessAddedPrimitives(GraphBuilder.RHICmdList, ChangeSetStorage.AddedPrimitiveSceneInfos, OutPendingEntities.Added, DeletedPrimitives);

	// Before the scene extensions release the removed primitives' cached draw state.
	IF_RENDER_TRACING_ENABLED(RenderTracing::PrimitivesRemovedFromScene(ChangeSetStorage.RemovedPrimitiveSceneInfos));
}

void FPrimitiveSceneExtension::EndUpdateScenePrimitives(const FSceneUpdateChangeSetStorage& ChangeSetStorage, const FPendingEntities& PendingEntities)
{
	Scene.PrimitiveData.EndPreUpdate();

	Scene.PrimitiveData.UnlockAllocations();
	RemoveScenePrimitives(ChangeSetStorage.RemovedPrimitiveSceneInfos, PendingEntities.Removed);
	AllocateScenePrimitives(ChangeSetStorage.AddedPrimitiveSceneInfos, PendingEntities.Added);
	Scene.PrimitiveData.LockAllocations();
}

void FPrimitiveSceneExtension::AddCreateCommand(int32 EntityIndex)
{
	if (UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene))
	{
		RenderConsumer->EnqueueCreateCommand<FPrimitiveEntity>(EntityIndex);
	}
}

void FPrimitiveSceneExtension::RemoveStreamlessPrimitive(FPrimitiveSceneProxy& SceneProxy, int32 EntityIndex)
{
	if (FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneProxy.GetPrimitiveSceneInfo())
	{
		PrimitiveSceneInfo->bStreamlessRemoved = true;
		StreamlessRemoves.Emplace(PrimitiveSceneInfo, EntityIndex);
	}
}

void FPrimitiveSceneExtension::ProcessRemovedPrimitives(FSceneUpdateChangeSetStorage& ChangeSetStorage,
	TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& DeletedPrimitives, FEntityIndexArray& RemovedEntities)
{
	UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!RenderConsumer)
	{
		// Never added without a consumer, nor ever will be: only its scene info and proxy go
		for (const TPair<FPrimitiveSceneInfo*, int32>& StreamlessRemove : StreamlessRemoves)
		{
			StreamlessRemove.Key->bPendingDelete = true;
			DeletedPrimitives.Add(StreamlessRemove.Key);
		}
		StreamlessRemoves.Reset();
		return;
	}

	auto RemoveScenePrimitive = [&](const SceneData::FPrimitiveId ScenePrimitiveId, const int32 EntityIndex)
	{
		FPrimitiveSceneInfo* PrimitiveSceneInfo = Scene.PrimitiveData.SceneInfos[ScenePrimitiveId];
		PrimitiveSceneInfo->bPendingDelete = true;
		DeletedPrimitives.Add(PrimitiveSceneInfo);
		ChangeSetStorage.RemovedPrimitiveSceneInfos.Add(PrimitiveSceneInfo);
		ChangeSetStorage.RemovedPrimitiveIds.Add(ScenePrimitiveId);
		RemovedEntities.Add(EntityIndex);

		// Flag that this will be deleted.
		Scene.PrimitiveData.DirtyState.MarkDeleted(ScenePrimitiveId);
	};

	// The releases this update consumes: each one's remove command, which destroyed its resources, ran before it. Unbound: it was created and
	// released (the walk below).
	RenderConsumer->ForeachDeletedEntities([&](const FPrimitiveEntity&, const FPrimitiveContext& ConsumerContext)
	{
		const SceneData::FPrimitiveId ScenePrimitiveId = ConsumerContext.SceneDataId;
		if (ScenePrimitiveId.IsValid())
		{
			RemoveScenePrimitive(ScenePrimitiveId, ConsumerContext.EntityIndex);
		}
	});

	// Releases that reached no stream, which no update will consume. An unbound one's creation is not consumed yet: ProcessAddedPrimitives
	// deletes it then.
	for (const TPair<FPrimitiveSceneInfo*, int32>& StreamlessRemove : StreamlessRemoves)
	{
		const SceneData::FPrimitiveId ScenePrimitiveId = StreamlessRemove.Key->GetSceneDataId();
		if (ScenePrimitiveId.IsValid())
		{
			RemoveScenePrimitive(ScenePrimitiveId, StreamlessRemove.Value);
		}
	}
	StreamlessRemoves.Reset();

	// Created and released before this update: the primitive never reached the scene, which only deletes its scene info and proxy.
	RenderConsumer->ForeachFilteredComponents(
		UE::StateStream::Filter::Created && UE::StateStream::Filter::Deleted && UE::StateStream::Filter::Valid<FPrimitiveProxyComponent>,
		[&DeletedPrimitives](const UE::StateStream::TComponentIterator<FPrimitiveEntity>& ComponentIterator, const FPrimitiveContext& ConsumerContext)
	{
		FPrimitiveSceneProxy* SceneProxy = ComponentIterator.GetComponentData<FPrimitiveProxyComponent>().SceneProxy;
		FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneProxy ? SceneProxy->GetPrimitiveSceneInfo() : nullptr;

		// Skip rather than crash when the proxy or its scene info is null. A proxy with no scene info
		// is leaked, as nothing else deletes it.
		if (!PrimitiveSceneInfo)
		{
			UE_LOGF(LogRenderer, Warning, "ProcessRemovedPrimitives: created and released primitive entity %d has %ls (owner %ls); skipped.",
				ConsumerContext.EntityIndex, SceneProxy ? TEXT("a proxy with no scene info") : TEXT("no scene proxy"),
				SceneProxy ? *SceneProxy->GetOwnerName().ToString() : TEXT("unknown"));
			return;
		}

		PrimitiveSceneInfo->bPendingDelete = true;
		DeletedPrimitives.Add(PrimitiveSceneInfo);
	});
}

void FPrimitiveSceneExtension::ProcessAddedPrimitives(FRHICommandListBase& RHICmdList, TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& AddedPrimitives,
	FEntityIndexArray& AddedEntities, TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& DeletedPrimitives) const
{
	UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!RenderConsumer)
	{
		return;
	}

	// Created walks only report entities not bound to a scene id yet, so each primitive is added once.
	RenderConsumer->ForeachFilteredComponents(
		UE::StateStream::Filter::Created && !UE::StateStream::Filter::Deleted && UE::StateStream::Filter::Valid<FPrimitiveProxyComponent>
			&& UE::StateStream::Filter::Valid<FPrimitiveTransformComponent>,
		[&RHICmdList, &AddedPrimitives, &AddedEntities, &DeletedPrimitives](const UE::StateStream::TComponentIterator<FPrimitiveEntity>& ComponentIterator,
			const FPrimitiveContext& ConsumerContext)
	{
		FPrimitiveSceneProxy* SceneProxy = ComponentIterator.GetComponentData<FPrimitiveProxyComponent>().SceneProxy;
		FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneProxy->GetPrimitiveSceneInfo();

		// Removed streamless before the renderer consumed its creation: deleted, never added, and left unbound so its later ticks skip it.
		if (PrimitiveSceneInfo->bStreamlessRemoved)
		{
			PrimitiveSceneInfo->bPendingDelete = true;
			DeletedPrimitives.Add(PrimitiveSceneInfo);
			return;
		}

		FScopeCycleCounter CycleCounter(SceneProxy->GetStatId());

		// The scene's add command, which runs before this update, set the proxy's transform and created its resources: a move since is applied here.
		// A world shift seals the tick before its scene update (FScene::ApplyWorldOffset, ENQUEUE_SCENE_UPDATE), so no creation waits in an open tick
		// to be added at its position from before the shift.
		const FPrimitiveTransformComponent& TransformComponent = ComponentIterator.GetComponentData<FPrimitiveTransformComponent>();
		ApplyAddedTransform(RHICmdList, *SceneProxy, TransformComponent.LocalToWorld, TransformComponent.WorldBounds, TransformComponent.LocalBounds,
			TransformComponent.AttachmentRootPosition);

		check(!PrimitiveSceneInfo->GetSceneDataId().IsValid());
		AddedPrimitives.Add(PrimitiveSceneInfo);
		AddedEntities.Add(ConsumerContext.EntityIndex);
	});
}

void FPrimitiveSceneExtension::ApplyAddedTransform(FRHICommandListBase& RHICmdList, FPrimitiveSceneProxy& SceneProxy, const FMatrix& LocalToWorld,
	const FBoxSphereBounds& WorldBounds, const FBoxSphereBounds& LocalBounds, const FVector& AttachmentRootPosition)
{
	// The add command set the transform the primitive had when it was added: usually the entity's. The proxy pads its bounds by its
	// displacement, which the redundancy test accounts for; it is deprecated for game thread callers, this one is on the render thread.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	const bool bRedundant = SceneProxy.WouldSetTransformBeRedundant_AnyThread(LocalToWorld, WorldBounds, LocalBounds, AttachmentRootPosition);
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
	if (!bRedundant)
	{
		SceneProxy.SetTransform(RHICmdList, LocalToWorld, WorldBounds, LocalBounds, AttachmentRootPosition);

		// Registered with the bounds the primitive had when the game thread added it
		FSimpleStreamableAssetManager::UpdateStreamingState(&SceneProxy, LocalToWorld, WorldBounds);
	}
}

void FPrimitiveSceneExtension::RemoveScenePrimitives(TConstArrayView<FPrimitiveSceneInfo*> RemovedPrimitives, TConstArrayView<int32> RemovedEntities)
{
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(RemovePrimitiveSceneInfos);
	SCOPE_CYCLE_COUNTER(STAT_RemoveScenePrimitiveTime);

	UE::Shadow::FLightPrimitivePairSceneExtension& LightPrimitivePairs = Scene.GetExtension<UE::Shadow::FLightPrimitivePairSceneExtension>();
	for (FPrimitiveSceneInfo* PrimitiveSceneInfo : RemovedPrimitives)
	{
		FPrimitiveSceneProxy* SceneProxy = PrimitiveSceneInfo->Proxy;
		FScopeCycleCounter Context(SceneProxy->GetStatId());

		Scene.PrimitiveComponentIdToInfoMap.Remove(PrimitiveSceneInfo->PrimitiveComponentId);

		DEC_MEMORY_STAT_BY(STAT_PrimitiveInfoMemory, sizeof(*PrimitiveSceneInfo) + SceneProxy->GetMemoryFootprint());

		LightPrimitivePairs.RemovePrimitive(*PrimitiveSceneInfo);

		Scene.PrimitiveData.Free(PrimitiveSceneInfo->ScenePrimitiveId);
		PrimitiveSceneInfo->ScenePrimitiveId = SceneData::FPrimitiveId{};
	}

	// Their ids are freed: a stale binding would hand the next primitive allocated with one of them a released entity's updates.
	if (UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene))
	{
		for (const int32 EntityIndex : RemovedEntities)
		{
			RenderConsumer->RemoveRenderData<FPrimitiveEntity>(EntityIndex);
		}
	}
}

void FPrimitiveSceneExtension::AllocateScenePrimitives(TConstArrayView<FPrimitiveSceneInfo*> AddedPrimitives, TConstArrayView<int32> AddedEntities)
{
	UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene);
	check(RenderConsumer || AddedPrimitives.IsEmpty());

	for (int32 AddedIndex = 0; AddedIndex < AddedPrimitives.Num(); ++AddedIndex)
	{
		FPrimitiveSceneInfo* PrimitiveSceneInfo = AddedPrimitives[AddedIndex];

		// TODO: This should be decoupled from the proxy and probably replaced with an archetype thing, or type registration system - somehow.
		const Experimental::FHashElementId TypeId = Scene.PrimitiveTypeIdTable.FindOrAddId(FScene::FPrimitiveSceneProxyType(PrimitiveSceneInfo->Proxy));
		const SceneData::FPrimitiveId ScenePrimitiveId = Scene.PrimitiveData.Allocate(TypeId.GetIndex());
		PrimitiveSceneInfo->ScenePrimitiveId = ScenePrimitiveId;

		// The primitive's updates now reach it through its entity.
		RenderConsumer->AddRenderData<FPrimitiveEntity>(AddedEntities[AddedIndex], ScenePrimitiveId.GetIndex());
	}
}

void FPrimitiveSceneExtension::SnapTaggedTransforms()
{
	UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!RenderConsumer)
	{
		return;
	}

	// The tags of the ticks the frame blends toward, on every frame of the blend: those ticks share the interpolated tick's time, so the
	// snap shows the tagged write. A tag from a tick the frame shows as written is not seen, nor a later blend snapped for it.
	const auto SnapTaggedEntity = [RenderConsumer](const FPrimitiveEntity&, const FPrimitiveContext& ConsumerContext)
	{
		RenderConsumer->SnapComponentData<FPrimitiveEntity, FPrimitiveTransformComponent>(ConsumerContext.EntityIndex);
	};
	RenderConsumer->ForeachTaggedEntities<UE::StateStream::Primitive::FTeleportTag>(SnapTaggedEntity, UE::StateStream::ETagWindow::Blended);
	RenderConsumer->ForeachTaggedEntities<UE::StateStream::Primitive::FSnapTransformTag>(SnapTaggedEntity, UE::StateStream::ETagWindow::Blended);
}
