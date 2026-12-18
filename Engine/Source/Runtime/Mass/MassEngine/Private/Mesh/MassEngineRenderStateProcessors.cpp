// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassEngineRenderStateProcessors.h"

#include "Mass/CommandBuffer.h"
#include "Mass/EntityFragments.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverProcessor.h"
#include "MassCreateRenderStateContext.h"
#include "MassDestroyRenderStateContext.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEngineRenderPoseFragments.h"
#include "MassEngineRenderPoseUtils.h"
#include "MassEngineSceneUtils.h"
#include "MassEngineTypes.h"
#include "MassRenderStateBindings.h"
#include "MassRenderStateCreatedTagCommands.h"
#include "MassSignalSubsystem.h"
#include "MassUpdateRenderStateContext.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassEngineMeshRenderPoseUtils.h"
#include "Mesh/MassEngineMeshUtils.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Mesh/MassStaticMeshRenderStateBinding.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Optional.h"
#include "RenderDeferredCleanup.h"
#include "RenderingThread.h"
#if WITH_EDITOR
#include "Editor.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassEngineRenderStateProcessors)

namespace UE::MassEngine::RenderState::Private
{
	// The one predicate behind the create processor's work gate and its Execute guard.
	static bool SceneAcceptsProxies(const FMassEntityManager& EntityManager)
	{
		return UE::MassEngine::GetScene(EntityManager) != nullptr && UE::MassEngine::IsScenePurged(EntityManager.GetWorld()) == false;
	}

	// Keeps stolen render state helpers alive until BeginCleanup deletes them on the game thread, once the render thread has drained.
	// Chosen over a ticker hop because it survives engine shutdown; see the call site for what the fence does not cover.
	class FMassRenderStateHelperCleanup : public FDeferredCleanupInterface
	{
	public:
		explicit FMassRenderStateHelperCleanup(TArray<TSharedPtr<FMassRenderStateHelper>>&& InHelpers)
			: Helpers(MoveTemp(InHelpers))
		{
		}

	private:
		TArray<TSharedPtr<FMassRenderStateHelper>> Helpers;
	};

	// Holds released helpers until the end of the frame after their release, then hands them to BeginCleanup.
	// The render asset streamer's async refresh task can still dereference a detached primitive until the next streamer tick waits on it,
	// and FlushRenderingCommands runs the BeginCleanup fence without waiting on that task.
	// The lifetime diagram on FMassPrimitiveRenderStateHelper::HasStreamableRenderAssets shows the frame ordering.
	class FMassRenderStateHelperReleaseQueue
	{
	public:
		static FMassRenderStateHelperReleaseQueue& Get()
		{
			static FMassRenderStateHelperReleaseQueue Instance;
			return Instance;
		}

		void Enqueue(TArray<TSharedPtr<FMassRenderStateHelper>>&& Helpers)
		{
			check(IsInGameThread());
			// No further FCoreDelegates::OnEndFrame may come once the engine exits, and a commandlet never broadcasts it.
			if (bEngineExiting || IsEngineExitRequested() || IsRunningCommandlet())
			{
				BeginCleanup(new FMassRenderStateHelperCleanup(MoveTemp(Helpers)));
				return;
			}

			if (!EndFrameHandle.IsValid())
			{
				EndFrameHandle = FCoreDelegates::OnEndFrame.AddRaw(this, &FMassRenderStateHelperReleaseQueue::ReleaseExpiredBatches);
				EnginePreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FMassRenderStateHelperReleaseQueue::ReleaseAllOnEngineExit);
			}

			if (Batches.IsEmpty() || Batches.Last().Frame != GFrameCounter)
			{
				Batches.Add({GFrameCounter, MoveTemp(Helpers)});
			}
			else
			{
				Batches.Last().Helpers.Append(MoveTemp(Helpers));
			}
		}

	private:
		struct FBatch
		{
			uint64 Frame = 0;
			TArray<TSharedPtr<FMassRenderStateHelper>> Helpers;
		};

		void ReleaseExpiredBatches()
		{
			int32 NumExpired = 0;
			while (NumExpired < Batches.Num() && Batches[NumExpired].Frame < GFrameCounter)
			{
				BeginCleanup(new FMassRenderStateHelperCleanup(MoveTemp(Batches[NumExpired].Helpers)));
				++NumExpired;
			}
			Batches.RemoveAt(0, NumExpired, EAllowShrinking::No);
		}

		// The engine loop stops ticking, so the remaining helpers go to the fence, which survives shutdown.
		void ReleaseAllOnEngineExit()
		{
			bEngineExiting = true;
			for (FBatch& Batch : Batches)
			{
				BeginCleanup(new FMassRenderStateHelperCleanup(MoveTemp(Batch.Helpers)));
			}
			Batches.Reset();
			FCoreDelegates::OnEndFrame.Remove(EndFrameHandle);
			FCoreDelegates::OnEnginePreExit.Remove(EnginePreExitHandle);
		}

		TArray<FBatch> Batches;
		FDelegateHandle EndFrameHandle;
		FDelegateHandle EnginePreExitHandle;
		bool bEngineExiting = false;
	};

	// The element types the observed operation touches, empty outside an observer execution.
	static TConstArrayView<const UScriptStruct*> GetTypesInOperation(const FMassExecutionContext& ExecutionContext)
	{
		const FMassObserverExecutionContext* ObserverContext = ExecutionContext.GetAuxData().GetPtr<FMassObserverExecutionContext>();
		return ObserverContext ? ObserverContext->GetTypesInOperation() : TConstArrayView<const UScriptStruct*>();
	}

	static bool ContainsAny(const TConstArrayView<const UScriptStruct*> Types, const TConstArrayView<const UScriptStruct*> Candidates)
	{
		for (const UScriptStruct* Candidate : Candidates)
		{
			if (Types.Contains(Candidate))
			{
				return true;
			}
		}
		return false;
	}

	// Registers one member query per binding, FirstBindingIndex onward,
	// and validates the table the processors are about to drive.
	// Mass requires the queries to be the processor's own member variables,
	// hence arrays of MaxBindings rather than one per table entry.
	static void RegisterBindingQueries(UMassProcessor& Processor, const TArrayView<FMassEntityQuery> Queries, const int32 FirstBindingIndex = 0)
	{
		const TConstArrayView<FMassRenderStateBinding> Bindings = GetBindings();
		checkf(Bindings.Num() <= MaxBindings, TEXT("The render-state binding table outgrew the per-binding query arrays; raise UE::MassEngine::RenderState::MaxBindings"));
		for (int32 BindingIndex = FirstBindingIndex; BindingIndex < Bindings.Num(); ++BindingIndex)
		{
			checkf(Bindings[BindingIndex].DerivedTypes.Contains(Bindings[BindingIndex].RenderStateFragmentType)
				, TEXT("Binding %s must list its render-state fragment among its derived types, or the strip pass never removes it"), *Bindings[BindingIndex].Name.ToString());
			Processor.RegisterQuery(Queries[BindingIndex - FirstBindingIndex]);
		}
	}

	static void ConfigureISMGroupQuery(FMassEntityQuery& Query)
	{
		Query.AddRequirement<FMassPrimitiveRenderStateFragment>(EMassFragmentAccess::ReadWrite);
		Query.AddRequirement<FMassRenderISMFragment>(EMassFragmentAccess::ReadWrite);
		Query.AddRequirement<FMassRenderPrimitiveFragment>(EMassFragmentAccess::ReadWrite);
		Query.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
		Query.AddRequirement<FMassRenderOffsetFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
		UE::MassEngine::Mesh::AddMeshRenderTransformOverrideRequirement(Query);
	}

	// One batched command per command buffer: its runtime-typed AddElements and RemoveElements push one command per call.
	// A pass pushes the entities of one chunk in one call.
	static void AddCreatedTag(FMassExecutionContext& Context, const TConstArrayView<FMassEntityHandle> Entities, const FMassRenderStateBinding& Binding)
	{
		if (!Entities.IsEmpty())
		{
			Context.Defer().PushCommand<FMassCommandAddCreatedTags>(Entities, Binding.SceneProxyCreatedTagType);
		}
	}

	static void RemoveCreatedTag(FMassExecutionContext& Context, const TConstArrayView<FMassEntityHandle> Entities, const FMassRenderStateBinding& Binding)
	{
		if (!Entities.IsEmpty())
		{
			Context.Defer().PushCommand<FMassCommandRemoveCreatedTags>(Entities, Binding.SceneProxyCreatedTagType);
		}
	}

	// The binding's render-state fragments of one chunk,
	// seen through the base type every kind derives from without adding members.
	// The static_asserts beside the derived types pin that.
	static TArrayView<FMassRenderStateFragmentBase> GetRenderStateFragments(FMassExecutionContext& Context, const FMassRenderStateBinding& Binding)
	{
		return Context.GetMutableFragmentView<FMassRenderStateFragmentBase>(Binding.RenderStateFragmentType);
	}

	static void CreateChunk(FMassExecutionContext& Context, const FMassRenderStateBinding& Binding, FMassCreateRenderStateContext& CreateContext
		, TArray<FMassEntityHandle>& CreatedEntitiesScratch)
	{
		CreatedEntitiesScratch.Reset();
		const TArrayView<FMassRenderStateFragmentBase> RenderStateFragments = GetRenderStateFragments(Context, Binding);
		for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
		{
			const FMassEntityHandle Entity = Context.GetEntity(*EntityIt);
			FMassRenderStateHelper& Helper = RenderStateFragments[*EntityIt].GetRenderStateHelper();
			// The helper clears the tag on its own in InvalidateRenderState, so the two views of the kind's tag must agree.
			checkf(Helper.GetSceneProxyCreatedTagType() == Binding.SceneProxyCreatedTagType
				, TEXT("Binding %s and its helper disagree on the created tag"), *Binding.Name.ToString());
			switch (Helper.TryCreateRenderState(CreateContext))
			{
			case EMassRenderStateCreateResult::Done:
				CreatedEntitiesScratch.Add(Entity);
				break;
			case EMassRenderStateCreateResult::Pending:
				break;
			case EMassRenderStateCreateResult::DestroyEntity:
				Context.Defer().DestroyEntity(Entity);
				break;
			}
		}
		AddCreatedTag(Context, CreatedEntitiesScratch, Binding);
	}

	static void ApplyChangesChunk(FMassExecutionContext& Context, const FMassRenderStateBinding& Binding, FMassSignalNameLookup& EntitySignals, TArray<FName>& SignalsScratch
		, FMassUpdateRenderStateContext& UpdateContext, TArray<FMassEntityHandle>& RebuiltEntitiesScratch)
	{
		RebuiltEntitiesScratch.Reset();
		const TArrayView<FMassRenderStateFragmentBase> RenderStateFragments = GetRenderStateFragments(Context, Binding);
		// An invalidation clears the tag before this pass sees its signal, and the create pass of this stage then rebuilds and tags the entity.
		// A removal issued here would land after that addition in the stage's flush, and leave the rebuilt entity untagged.
		const bool bEntitiesCarryCreatedTag = Context.DoesArchetypeHaveTag(Binding.SceneProxyCreatedTagType);
		for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
		{
			const FMassEntityHandle Entity = Context.GetEntity(*EntityIt);

			SignalsScratch.Reset();
			EntitySignals.GetSignalsForEntity(Entity, SignalsScratch);
			EMassRenderStateChange Changes = EMassRenderStateChange::None;
			for (const FName& Signal : SignalsScratch)
			{
				Changes |= GetChangeForSignal(Signal);
			}

			// Only the bits this kind acts on:
			// the other kinds on the entity get their own pass, and a change none of them handles is not a rebuild.
			FMassRenderStateHelper& Helper = RenderStateFragments[*EntityIt].GetRenderStateHelper();
			Changes &= Helper.GetHandledChanges();
			if (Changes == EMassRenderStateChange::None)
			{
				continue;
			}

			if (Helper.ApplyChanges(Changes, UpdateContext) == EMassRenderStateApplyResult::RebuildProxy)
			{
				Helper.DestroyRenderState(UpdateContext.GetDestroyContext());
				if (bEntitiesCarryCreatedTag)
				{
					RebuiltEntitiesScratch.Add(Entity);
				}
			}
		}
		RemoveCreatedTag(Context, RebuiltEntitiesScratch, Binding);
	}

	static void DestroyChunk(FMassExecutionContext& Context, const FMassRenderStateBinding& Binding, FMassDestroyRenderStateContext* DestroyContext
		, TArray<TSharedPtr<FMassRenderStateHelper>>& HelpersPendingRelease, const bool bEntityDestroyed)
	{
		const TArrayView<FMassRenderStateFragmentBase> RenderStateFragments = GetRenderStateFragments(Context, Binding);
		for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
		{
			RenderStateFragments[*EntityIt].GetRenderStateHelper().DestroyRenderState(DestroyContext);
			// A stolen helper outlives its entity, but its fragment getters resolve through the dead EntityHandle.
			// Only GetStaticMesh guards for that, answering nullptr once released for the editor object-cache drain (see OnReleased).
			// It is kept alive only so the scene's raw FPrimitiveSceneInfoData pointer stays valid until the deferred delete.
			HelpersPendingRelease.Add(RenderStateFragments[*EntityIt].ReleaseRenderStateHelper());
		}
		if (!bEntityDestroyed)
		{
			RemoveCreatedTag(Context, Context.GetEntities(), Binding);
		}
	}
}

// ----------------------------------------------------------------------//
// UMassSetupRenderStateProcessor
//----------------------------------------------------------------------//
UMassSetupRenderStateProcessor::UMassSetupRenderStateProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// The kinds' setups read class default objects and build render-state helpers, both game-thread state.
	bRequiresGameThreadExecution = true;
	// A dedicated server world presents nothing, so the helpers and derived fragments built there would never be used.
	// A listen server world carries the Client flag and keeps the pass.
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Standalone | EProcessorExecutionFlags::Client | EProcessorExecutionFlags::EditorWorld);
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Setup);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::SetupRenderState;

	UE::MassEngine::RenderState::Private::RegisterBindingQueries(*this, BindingQueries);
}

void UMassSetupRenderStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		const FMassRenderStateBinding& Binding = Bindings[BindingIndex];
		FMassEntityQuery& Query = BindingQueries[BindingIndex];

		UE::MassEngine::RenderPose::AddRequirements(Query);
		Binding.ConfigureSetupQuery(Query);
		// Absent derived fragments: an entity is set up once per kind,
		// and drops out of the query as soon as the deferred addition lands.
		for (const UScriptStruct* DerivedType : Binding.DerivedTypes)
		{
			Query.AddRequirement(DerivedType, EMassFragmentAccess::ReadOnly, EMassFragmentPresence::None);
		}
	}
}

void UMassSetupRenderStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		const FMassRenderStateBinding& Binding = Bindings[BindingIndex];
		BindingQueries[BindingIndex].ForEachEntityChunk(ExecutionContext,
			[&Binding, &EntityManager](FMassExecutionContext& Context)
			{
				Binding.SetupChunk(Context, EntityManager);
			});
	}
}

// ----------------------------------------------------------------------//
// UMassCreateRenderStateProcessor
//----------------------------------------------------------------------//
UMassCreateRenderStateProcessor::UMassCreateRenderStateProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bRequiresGameThreadExecution = true; // @todo revisit if the execution is required on game thread
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// The Apply stage, after Setup, whose end-of-stage command flush lands the derived render-state fragments this pass consumes.
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Apply);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::CreateRenderState;
	// Orders this pass after the setup group when a config override returns both to one tick-group phase.
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::SetupRenderState);
	// Runs after dirty consumption and PSO-precache invalidation so per-frame state is deterministic before creation.
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::UpdateRenderState);

	UE::MassEngine::RenderState::Private::RegisterBindingQueries(*this, BindingQueries);
	RegisterQuery(ISMGroupQuery);
}

void UMassCreateRenderStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		FMassEntityQuery& Query = BindingQueries[BindingIndex];
		Query.AddRequirement(Bindings[BindingIndex].RenderStateFragmentType, EMassFragmentAccess::ReadWrite);
		if (Bindings[BindingIndex].RenderStateFragmentType == FMassPrimitiveRenderStateFragment::StaticStruct())
		{
			// ISM group entities are handled by ISMGroupQuery below so synthetic groups do not require FTransformFragment.
			Query.AddRequirement<FMassRenderISMFragment>(EMassFragmentAccess::None, EMassFragmentPresence::None);
		}
		// Every non-ISM kind's helper reads the entity transform, and the primitive helper's GetTransform asserts on it.
		// Requiring it here keeps an entity whose transform was stripped ahead of its deferred render-fragment removal out of the pass.
		UE::MassEngine::RenderPose::AddRequirements(Query);
		UE::MassEngine::Mesh::AddMeshRenderTransformOverrideRequirement(Query);
		Query.AddTagRequirement(Bindings[BindingIndex].SceneProxyCreatedTagType, EMassFragmentPresence::None);
	}

	UE::MassEngine::RenderState::Private::ConfigureISMGroupQuery(ISMGroupQuery);
	ISMGroupQuery.AddTagRequirement<FMassSceneProxyCreatedTag>(EMassFragmentPresence::None);
}

bool UMassCreateRenderStateProcessor::HasPendingWork(const FMassEntityManager& EntityManager)
{
	// The entities stay untagged while the pass waits for a scene (see Execute), so the query match alone would keep the stage running.
	return UE::MassEngine::RenderState::Private::SceneAcceptsProxies(EntityManager) && Super::HasPendingWork(EntityManager);
}

void UMassCreateRenderStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	// The editor world keeps ticking while PIE runs with its scene purged.
	// The placeholder scene would drop any proxy created now, so the whole pass waits for UWorld::RestoreScene with its entities untagged in the query.
	// A world without a scene never draws, so its entities stay untagged too.
	if (UE::MassEngine::RenderState::Private::SceneAcceptsProxies(EntityManager) == false)
	{
		return;
	}

	FMassCreateRenderStateContext CreateContext(EntityManager);
	TArray<FMassEntityHandle> CreatedEntitiesScratch;

	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		const FMassRenderStateBinding& Binding = Bindings[BindingIndex];
		BindingQueries[BindingIndex].ForEachEntityChunk(ExecutionContext, [&Binding, &CreateContext, &CreatedEntitiesScratch](FMassExecutionContext& Context)
			{
				UE::MassEngine::RenderState::Private::CreateChunk(Context, Binding, CreateContext, CreatedEntitiesScratch);
			});
	}

	const FMassRenderStateBinding& StaticMeshBinding = UE::MassEngine::RenderState::GetStaticMeshBinding();
	ISMGroupQuery.ForEachEntityChunk(ExecutionContext, [&StaticMeshBinding, &CreateContext, &CreatedEntitiesScratch](FMassExecutionContext& Context)
		{
			UE::MassEngine::RenderState::Private::CreateChunk(Context, StaticMeshBinding, CreateContext, CreatedEntitiesScratch);
		});

	const bool bAddedPrimitives = CreateContext.HasPrimitiveContext();
	CreateContext.Process();

#if WITH_EDITOR
	// Make sure any new created hit proxies are taken into account by the ProxyMap
	if (bAddedPrimitives && GEditor)
	{
		GEditor->RedrawLevelEditingViewports(/*bInvalidateProxies*/true);
	}
#endif // WITH_EDITOR
}

// ----------------------------------------------------------------------//
// UMassRenderStateDirtyUpdateProcessor
//----------------------------------------------------------------------//
UMassRenderStateDirtyUpdateProcessor::UMassRenderStateDirtyUpdateProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bRequiresGameThreadExecution = true; // @todo revisit if the execution is required on game thread
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// The Apply stage, after Setup, so the frame's publications and the derived fragments the Setup stage landed are both in place.
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Apply);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::UpdateRenderState;
	// Orders this pass after the setup group when a config override returns both to one tick-group phase.
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::SetupRenderState);

	// The base class registered EntityQuery, which serves the first binding.
	UE::MassEngine::RenderState::Private::RegisterBindingQueries(*this, ExtraBindingQueries, /*FirstBindingIndex*/1);
	RegisterQuery(ISMGroupQuery);
}

FMassEntityQuery& UMassRenderStateDirtyUpdateProcessor::GetBindingQuery(const int32 BindingIndex)
{
	return BindingIndex == 0 ? EntityQuery : ExtraBindingQueries[BindingIndex - 1];
}

void UMassRenderStateDirtyUpdateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);

	if (const UWorld* World = GetWorld())
	{
		if (UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>())
		{
			for (const FName& Signal : UE::MassEngine::RenderState::GetSubscribedSignals())
			{
				SubscribeToSignal(*SignalSubsystem, Signal);
			}
		}
	}
}

void UMassRenderStateDirtyUpdateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		FMassEntityQuery& Query = GetBindingQuery(BindingIndex);
		Query.AddRequirement(Bindings[BindingIndex].RenderStateFragmentType, EMassFragmentAccess::ReadWrite);
		if (Bindings[BindingIndex].RenderStateFragmentType == FMassPrimitiveRenderStateFragment::StaticStruct())
		{
			// ISM group entities are handled by ISMGroupQuery below so synthetic groups do not require FTransformFragment.
			Query.AddRequirement<FMassRenderISMFragment>(EMassFragmentAccess::None, EMassFragmentPresence::None);
		}
		// As in the create pass: the helpers read the transform with checked accessors,
		// and the light and decal kinds keep their render state past a transform removal until their own fragments go.
		UE::MassEngine::RenderPose::AddRequirements(Query);
		UE::MassEngine::Mesh::AddMeshRenderTransformOverrideRequirement(Query);
	}

	UE::MassEngine::RenderState::Private::ConfigureISMGroupQuery(ISMGroupQuery);
}

void UMassRenderStateDirtyUpdateProcessor::SignalEntities(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext, FMassSignalNameLookup& EntitySignals)
{
	// One context for the whole pass: the removals of proxies being rebuilt reach the scene in one call per proxy kind.
	// In-place light updates go through the light state stream and are not batched here.
	// UMassSignalProcessorBase calls SignalEntities once per signalled archetype,
	// so the batches span the entities of one archetype, not the frame.
	FMassUpdateRenderStateContext UpdateContext(EntityManager);
	TArray<FName> SignalsScratch;
	TArray<FMassEntityHandle> RebuiltEntitiesScratch;

	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		const FMassRenderStateBinding& Binding = Bindings[BindingIndex];
		GetBindingQuery(BindingIndex).ForEachEntityChunk(ExecutionContext
			, [&Binding, &EntitySignals, &SignalsScratch, &UpdateContext, &RebuiltEntitiesScratch](FMassExecutionContext& Context)
			{
				UE::MassEngine::RenderState::Private::ApplyChangesChunk(Context, Binding, EntitySignals, SignalsScratch, UpdateContext, RebuiltEntitiesScratch);
			});
	}

	const FMassRenderStateBinding& StaticMeshBinding = UE::MassEngine::RenderState::GetStaticMeshBinding();
	ISMGroupQuery.ForEachEntityChunk(ExecutionContext
		, [&StaticMeshBinding, &EntitySignals, &SignalsScratch, &UpdateContext, &RebuiltEntitiesScratch](FMassExecutionContext& Context)
		{
			UE::MassEngine::RenderState::Private::ApplyChangesChunk(Context, StaticMeshBinding, EntitySignals, SignalsScratch
				, UpdateContext, RebuiltEntitiesScratch);
		});
	// The context flushes as it goes out of scope, on the game thread the pass runs on.
}

// ----------------------------------------------------------------------//
// UMassDestroyRenderStateProcessor
//----------------------------------------------------------------------//
UMassDestroyRenderStateProcessor::UMassDestroyRenderStateProcessor()
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	ObservedOperations = EMassObservedOperationFlags::Remove;
	bRequiresGameThreadExecution = true; // @todo revisit if the execution is required on game thread

	for (const FMassRenderStateBinding& Binding : UE::MassEngine::RenderState::GetBindings())
	{
		ObservedTypes.Add(Binding.RenderStateFragmentType);
	}
	UE::MassEngine::RenderState::Private::RegisterBindingQueries(*this, BindingQueries);
}

void UMassDestroyRenderStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		BindingQueries[BindingIndex].AddRequirement(Bindings[BindingIndex].RenderStateFragmentType, EMassFragmentAccess::ReadWrite);
	}
}

void UMassDestroyRenderStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	using namespace UE::MassEngine::RenderState::Private;

	TOptional<FMassDestroyRenderStateContext> BatchingContext;
	if (FSceneInterface* Scene = UE::MassEngine::GetScene(EntityManager))
	{
		BatchingContext.Emplace(Scene);
	}

	// The scene keeps a raw pointer to each primitive helper's PrimitiveSceneData until a later FScene::Update consumes the proxy removal, so the helpers must outlive it.
	// They move to the release queue below, whose deferred-cleanup fence deletes them on the game thread once the render thread has caught up.
	// Light and decal helpers ride the same fence.
	// The delay costs them nothing.
	TArray<TSharedPtr<FMassRenderStateHelper>> HelpersPendingRelease;

	// On the DestroyEntity path the entity and its tags cease to exist right after this observer runs, so the created-tag removal is pure waste.
	// It is only meaningful on the explicit fragment-removal path.
	const bool bEntityDestroyed = UE::MassEngine::Mesh::IsDestroyEntityPass(ExecutionContext);

	// The observer runs once per batch however many of its observed types the operation removes,
	// so only the fragment types actually leaving are released.
	// An entity losing its light state keeps its mesh and decal state, and the other way round.
	const TConstArrayView<const UScriptStruct*> TypesInOperation = GetTypesInOperation(ExecutionContext);
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		const FMassRenderStateBinding& Binding = Bindings[BindingIndex];
		if (!TypesInOperation.Contains(Binding.RenderStateFragmentType))
		{
			continue;
		}

		FMassEntityQuery& Query = BindingQueries[BindingIndex];
		HelpersPendingRelease.Reserve(HelpersPendingRelease.Num() + Query.GetNumMatchingEntities(MakeArrayView(&ExecutionContext.GetEntityCollection(), 1)));
		Query.ForEachEntityChunk(ExecutionContext, [&Binding, &BatchingContext, &HelpersPendingRelease, bEntityDestroyed](FMassExecutionContext& Context)
			{
				DestroyChunk(Context, Binding, BatchingContext.GetPtrOrNull(), HelpersPendingRelease, bEntityDestroyed);
			});
	}

	if (BatchingContext.IsSet())
	{
		BatchingContext->Process();
	}

	if (!HelpersPendingRelease.IsEmpty())
	{
		// Narrows the dangling window rather than closing it: the FPrimitiveSceneInfo holding the raw pointer survives until the next FScene::Update,
		// which this fence does not run. Closing it means moving the payload out of the helper entirely, tracked separately.
		FMassRenderStateHelperReleaseQueue::Get().Enqueue(MoveTemp(HelpersPendingRelease));
	}
}

// ----------------------------------------------------------------------//
// UMassStripRenderStateProcessor
//----------------------------------------------------------------------//
UMassStripRenderStateProcessor::UMassStripRenderStateProcessor()
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	ObservedOperations = EMassObservedOperationFlags::Remove;
	bRequiresGameThreadExecution = true;

	for (const FMassRenderStateBinding& Binding : UE::MassEngine::RenderState::GetBindings())
	{
		for (const UScriptStruct* TriggerType : Binding.StripTriggerTypes)
		{
			ObservedTypes.AddUnique(TriggerType);
		}
	}
	UE::MassEngine::RenderState::Private::RegisterBindingQueries(*this, BindingQueries);
}

void UMassStripRenderStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();

	// Present derived fragments: only an entity the kind was set up on has anything to strip.
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		for (const UScriptStruct* DerivedType : Bindings[BindingIndex].DerivedTypes)
		{
			BindingQueries[BindingIndex].AddRequirement(DerivedType, EMassFragmentAccess::ReadOnly);
		}
	}
}

void UMassStripRenderStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	using namespace UE::MassEngine::RenderState::Private;

	// On the DestroyEntity path UMassDestroyRenderStateProcessor
	// already runs with the full composition and releases the proxies.
	// The removals below would target an entity that is dead by flush time,
	// which the command buffer validates and drops anyway.
	if (UE::MassEngine::Mesh::IsDestroyEntityPass(ExecutionContext))
	{
		return;
	}

	// The observer runs once per batch however many of its observed types the operation removes,
	// so every kind with a trigger in the operation is stripped.
	const TConstArrayView<const UScriptStruct*> TypesInOperation = GetTypesInOperation(ExecutionContext);
	const TConstArrayView<FMassRenderStateBinding> Bindings = UE::MassEngine::RenderState::GetBindings();
	for (int32 BindingIndex = 0; BindingIndex < Bindings.Num(); ++BindingIndex)
	{
		const FMassRenderStateBinding& Binding = Bindings[BindingIndex];
		if (!ContainsAny(TypesInOperation, Binding.StripTriggerTypes))
		{
			continue;
		}

		BindingQueries[BindingIndex].ForEachEntityChunk(ExecutionContext, [&Binding](FMassExecutionContext& Context)
			{
				Context.Defer().RemoveElements(Context.GetEntities(), Binding.DerivedTypes);
			});
	}
}
