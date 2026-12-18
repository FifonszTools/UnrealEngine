// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassRenderStateTeardown.h"

#include "ComponentRecreateRenderStateContext.h"
#include "ComponentReregisterContext.h"
#include "Engine/World.h"
#include "Mass/EntityManager.h"
#include "MassEntitySubsystem.h"
#include "Mass/EntityUtils.h"
#include "Mass/ExecutionContext.h"
#include "MassDestroyRenderStateContext.h"
#include "MassEngineSceneUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "MassRenderStateBindings.h"
#include "MassSubsystemBase.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Misc/Optional.h"
#include "Misc/NotNull.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RHIDefinitions.h"
#include "RenderingThread.h"
#include "StructUtils/StructView.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassRenderStateTeardown)

namespace UE::MassEngine::Mesh
{
	void DestroyAllRenderStateEntities(FMassEntityManager& EntityManager)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MassEngine::DestroyAllRenderStateEntities);

		auto DestroyMatchingEntities = [&EntityManager](TFunctionRef<void(FMassEntityQuery&)> ConfigureQuery)
		{
			FMassEntityQuery Query(EntityManager.AsShared());
			ConfigureQuery(Query);

			TArray<FMassEntityHandle> Entities;
			FMassExecutionContext Context(EntityManager);
			Query.ForEachEntityChunk(Context, [&Entities](FMassExecutionContext& ChunkContext)
			{
				Entities.Append(ChunkContext.GetEntities());
			});

			if (Entities.Num() > 0)
			{
				TArray<FMassArchetypeEntityCollection> Collections;
				UE::Mass::Utils::CreateEntityCollections(EntityManager, Entities, FMassArchetypeEntityCollection::NoDuplicates, Collections);
				EntityManager.BatchDestroyEntityChunks(Collections);
			}
		};

		// Run the destruction gameplay teardown already deferred, so their observers release proxies while the entities they reference are still alive.
		EntityManager.FlushCommands();

		// ISM instance entities first: their destroy observer dereferences the linked group entity, so the groups must still be alive when it runs.
		// The flush in between drains the commands that observer defers (e.g. the proxy-recreation tag removal on the linked group).
		DestroyMatchingEntities([](FMassEntityQuery& Query)
		{
			Query.AddRequirement<FMassRenderISMInstanceFragment>(EMassFragmentAccess::ReadOnly);
		});
		EntityManager.FlushCommands();

		// Then everything still holding render state of any kind:
		// the ISM group entities, any non-gameplay-owned primitive entity, the lights and the decals.
		DestroyMatchingEntities([](FMassEntityQuery& Query)
		{
			for (const FMassRenderStateBinding& Binding : UE::MassEngine::RenderState::GetBindings())
			{
				Query.AddRequirement(Binding.RenderStateFragmentType, EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Any);
			}
		});
		EntityManager.FlushCommands();
	}

	// Gathers every entity carrying the fragment before any mutation.
	// Invalidating can move an entity between archetypes underneath a live chunk iterator.
	TArray<FMassEntityHandle> GatherRenderStateEntities(FMassEntityManager& EntityManager, TNotNull<const UScriptStruct*> RenderStateFragmentType)
	{
		FMassEntityQuery Query(EntityManager.AsShared());
		Query.AddRequirement(RenderStateFragmentType, EMassFragmentAccess::ReadOnly);

		TArray<FMassEntityHandle> Entities;
		FMassExecutionContext Context(EntityManager);
		Query.ForEachEntityChunk(Context, [&Entities](FMassExecutionContext& ChunkContext)
		{
			Entities.Append(ChunkContext.GetEntities());
		});
		return Entities;
	}

	// Destroys every primitive and decal proxy of the kind into one removal batch, or releases every light's state stream entity,
	// and clears the created tags, so the next create pass rebuilds them.
	// No stale proxy may survive to the next render: this sweep also runs off a material shader-map recompile,
	// and one must not dispatch against the released uniform buffer. The renderer consumes the light deletions in the scene update that precedes it.
	// The fragment is read through the base type every kind's render-state fragment derives from
	// without adding members (see the static_asserts beside them).
	void InvalidateAllRenderState(FMassEntityManager& EntityManager, const FMassRenderStateBinding& Binding, FMassDestroyRenderStateContext* BatchingContext)
	{
		for (const FMassEntityHandle& Entity : GatherRenderStateEntities(EntityManager, Binding.RenderStateFragmentType))
		{
			const FStructView RenderStateFragment = EntityManager.GetFragmentDataStruct(Entity, Binding.RenderStateFragmentType);
			RenderStateFragment.Get<FMassRenderStateFragmentBase>().GetRenderStateHelper().InvalidateRenderState(BatchingContext);
		}
	}

	void RefreshAllRenderStateEntities(FMassEntityManager& EntityManager)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MassEngine::RefreshAllRenderStateEntities);

		// A world without a scene never created a proxy, so only the tags need clearing.
		// The helpers handle a null batch.
		// Flushed as the scope ends, so the primitive and decal removals reach the scene before the next render, as the light deletions do.
		TOptional<FMassDestroyRenderStateContext> BatchingContext;
		if (FSceneInterface* Scene = UE::MassEngine::GetScene(EntityManager))
		{
			BatchingContext.Emplace(Scene);
		}

		// Every kind:
		// light proxies, for one, capture their light function material at construction,
		// so the same recompile invalidates them.
		for (const FMassRenderStateBinding& Binding : UE::MassEngine::RenderState::GetBindings())
		{
			InvalidateAllRenderState(EntityManager, Binding, BatchingContext.GetPtrOrNull());
		}
	}

#if WITH_EDITOR
	void RetrySkippedRenderStateEntities(FMassEntityManager& EntityManager)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MassEngine::RetrySkippedRenderStateEntities);

		for (const FMassRenderStateBinding& Binding : UE::MassEngine::RenderState::GetBindings())
		{
			for (const FMassEntityHandle& Entity : GatherRenderStateEntities(EntityManager, Binding.RenderStateFragmentType))
			{
				const FStructView RenderStateFragment = EntityManager.GetFragmentDataStruct(Entity, Binding.RenderStateFragmentType);
				RenderStateFragment.Get<FMassRenderStateFragmentBase>().GetRenderStateHelper().OnRenderingAvailable();
			}
		}
	}
#endif // WITH_EDITOR
}

bool UMassRenderStateTeardownSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	// Created with the rest of the Mass core in a world that waits for a request.
	return UMassSubsystemBase::IsCoreCreationAllowed(Outer) && Super::ShouldCreateSubsystem(Outer);
}

bool UMassRenderStateTeardownSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	// Only the worlds that run the Mass render state processors need the sweep, which are the worlds hosting the Mass core.
	// An editor preview world recreates its scene and takes global reregisters like any editor world.
	// RPC and inactive worlds would just register a delegate that never has anything to do.
	return UMassSubsystemBase::DoesCoreSupportWorldType(WorldType);
}

void UMassRenderStateTeardownSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	PostWorldCleanupHandle = FWorldDelegates::OnPostWorldCleanup.AddUObject(this, &UMassRenderStateTeardownSubsystem::OnPostWorldCleanup);
#if WITH_EDITOR || WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	PreRecreateSceneHandle = FWorldDelegates::OnPreRecreateScene.AddUObject(this, &UMassRenderStateTeardownSubsystem::OnPreRecreateScene);
#endif // WITH_EDITOR || WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	GlobalReregisterDestroyedHandle = FGlobalComponentReregisterContext::OnGlobalComponentReregisterContextDestroyed().AddUObject(this
		, &UMassRenderStateTeardownSubsystem::OnGlobalRenderStateInvalidation);
	GlobalRecreateRenderStateDestroyedHandle = FGlobalComponentRecreateRenderStateContext::OnGlobalComponentRecreateRenderStateContextDestroyed().AddUObject(this
		, &UMassRenderStateTeardownSubsystem::OnGlobalRenderStateInvalidation);
#if WITH_EDITOR
	// Also on entry, so the Mass proxies leave with the components before the constructor's scene update.
	// The material editor's Apply reconstructs the edited UMaterial in place,
	// deleting the material render proxy the Mass mesh batches still point at, before it opens such a sweep.
	// Editor-only: no runtime path deletes a material render proxy under live mesh batches, and each refresh is a full entity gather.
	GlobalReregisterCreatedHandle = FGlobalComponentReregisterContext::OnGlobalComponentReregisterContextCreated().AddUObject(this
		, &UMassRenderStateTeardownSubsystem::OnGlobalRenderStateInvalidation);
	GlobalRecreateRenderStateCreatedHandle = FGlobalComponentRecreateRenderStateContext::OnGlobalComponentRecreateRenderStateContextCreated().AddUObject(this
		, &UMassRenderStateTeardownSubsystem::OnGlobalRenderStateInvalidation);
	RenderingAvailableHandle = FCoreRenderDelegates::GetOnRenderingAvailable().AddUObject(this, &UMassRenderStateTeardownSubsystem::OnRenderingAvailable);
#endif // WITH_EDITOR
}

void UMassRenderStateTeardownSubsystem::PreDeinitialize()
{
	FGlobalComponentReregisterContext::OnGlobalComponentReregisterContextDestroyed().Remove(GlobalReregisterDestroyedHandle);
	FGlobalComponentRecreateRenderStateContext::OnGlobalComponentRecreateRenderStateContextDestroyed().Remove(GlobalRecreateRenderStateDestroyedHandle);
	GlobalReregisterDestroyedHandle.Reset();
	GlobalRecreateRenderStateDestroyedHandle.Reset();
#if WITH_EDITOR
	FCoreRenderDelegates::GetOnRenderingAvailable().Remove(RenderingAvailableHandle);
	RenderingAvailableHandle.Reset();
	FGlobalComponentReregisterContext::OnGlobalComponentReregisterContextCreated().Remove(GlobalReregisterCreatedHandle);
	FGlobalComponentRecreateRenderStateContext::OnGlobalComponentRecreateRenderStateContextCreated().Remove(GlobalRecreateRenderStateCreatedHandle);
	GlobalReregisterCreatedHandle.Reset();
	GlobalRecreateRenderStateCreatedHandle.Reset();
#endif // WITH_EDITOR

	Super::PreDeinitialize();
}

void UMassRenderStateTeardownSubsystem::Deinitialize()
{
	FWorldDelegates::OnPostWorldCleanup.Remove(PostWorldCleanupHandle);
#if WITH_EDITOR || WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	FWorldDelegates::OnPreRecreateScene.Remove(PreRecreateSceneHandle);
#endif // WITH_EDITOR || WITH_RUNTIME_FEATURE_LEVEL_SWITCH

	Super::Deinitialize();
}

void UMassRenderStateTeardownSubsystem::OnPostWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
{
	// Only sweep the full-cleanup path: that is the one that deinitializes the entity manager (discarding pending commands) and releases the FScene.
	if (World != GetWorld() || !bCleanupResources)
	{
		return;
	}

	// A world built with InitializeScenes(false) never had an FScene, so no proxy was ever created and there is nothing to release.
	// Deliberately silent rather than an ensure: the sweep only exists to get proxies out before the scene is deleted.
	if (World->Scene == nullptr)
	{
		return;
	}

	if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World))
	{
		UE::MassEngine::Mesh::DestroyAllRenderStateEntities(EntitySubsystem->GetMutableEntityManager());
	}
}

#if WITH_EDITOR
void UMassRenderStateTeardownSubsystem::OnRenderingAvailable(const ERenderingAvailablePhase Phase)
{
	if (Phase != ERenderingAvailablePhase::Resources)
	{
		return;
	}

	if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(GetWorld()))
	{
		UE::MassEngine::Mesh::RetrySkippedRenderStateEntities(EntitySubsystem->GetMutableEntityManager());
	}
}
#endif // WITH_EDITOR

void UMassRenderStateTeardownSubsystem::OnPreRecreateScene(UWorld* World)
{
	// Queue proxy removals against the old scene before its render-thread release.
	if (World != GetWorld() || World->Scene == nullptr)
	{
		return;
	}

	if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World))
	{
		UE::MassEngine::Mesh::RefreshAllRenderStateEntities(EntitySubsystem->GetMutableEntityManager());
	}
}

void UMassRenderStateTeardownSubsystem::OnGlobalRenderStateInvalidation()
{
	// The source delegates are process-wide statics, so every world's subsystem instance gets this callback.
	// It fires regardless of which world's components the sweep that triggered it actually concerned.
	// On entry the Created broadcast precedes the constructor's scene update, so the batched removals land ahead of it.
	UWorld* World = GetWorld();
	if (!World || World->Scene == nullptr)
	{
		return;
	}

	if (UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World))
	{
		UE::MassEngine::Mesh::RefreshAllRenderStateEntities(EntitySubsystem->GetMutableEntityManager());
	}
}
