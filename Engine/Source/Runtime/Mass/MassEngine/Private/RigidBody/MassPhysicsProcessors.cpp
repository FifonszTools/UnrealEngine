// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassPhysicsProcessors.h"

#include "Chaos/ChaosUserEntity.h"
#include "Engine/World.h"
#include "Mass/EntityFragments.h"
#include "MassEnginePhysicsNotifications.h"
#include "MassEngineTypes.h"
#include "Mass/ExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Misc/HashBuilder.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "Physics/MassEnginePhysicsUtils.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "StaticMeshEngineData.h"
#include "VisualLogger/VisualLogger.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassPhysicsProcessors)

namespace UE::MassEngine::Private
{
// BH-RULE: TWeakObjectPtr::IsValid ignores MaybeUnreachable; GC sets Unreachable only after analysis, so a live object never reads invalid.
// BH-RULE: The batcher and the initializer run in one Mass phase; no game-thread write lands between forming a request and initializing it.
// BH-RULE: The batcher groups by the simulated and dynamic tags and checks bSimulatePhysics per body; the initializer's ensure is a diagnostic.
enum class EBodyType : uint8
{
	Static,
	NonSimulatedDynamic,
	SimulatedDynamic
};
}

//----------------------------------------------------------------------//
// UMassPhysicsBodyInstancesBatcher
//----------------------------------------------------------------------//
UMassPhysicsBodyInstancesBatcher::UMassPhysicsBodyInstancesBatcher(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, EntityQuery(*this)
	, OwnerManagedWithoutMeshQuery(*this)
{
	bRequiresGameThreadExecution = false;

	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::SetupBatchedInitializations;
}

void UMassPhysicsBodyInstancesBatcher::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddConstSharedRequirement<FMassStaticMeshFragment>();
	EntityQuery.AddConstSharedRequirement<FMassPhysicsCollisionSettingsFragment>();

	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassPhysicsBodyInstanceFragment>(EMassFragmentAccess::ReadWrite);

	// Init
	EntityQuery.AddTagRequirement<FMassPhysicsBodyInstanceInitializedTag>(EMassFragmentPresence::None);

	// An owner-managed body whose entity has no static mesh fragment: nothing above batches it.
	OwnerManagedWithoutMeshQuery.AddRequirement<FMassPhysicsBodyInstanceFragment>(EMassFragmentAccess::ReadOnly);
	OwnerManagedWithoutMeshQuery.AddConstSharedRequirement<FMassStaticMeshFragment>(EMassFragmentPresence::None);
	OwnerManagedWithoutMeshQuery.AddTagRequirement<FMassPhysicsBodyInstanceOwnerManagedTag>(EMassFragmentPresence::All);
	OwnerManagedWithoutMeshQuery.AddTagRequirement<FMassPhysicsBodyInstanceInitializedTag>(EMassFragmentPresence::None);

	// Create the batching entity and link it but let the UMassPhysicsBodyInstancesBatchInitializer initialize the instances
	FMassElementBitSet Bitset;
	Bitset.Add<FMassPhysicsBodyInstancesInitializationRequestFragment>();
	BatchInitializationRequestArchetype = EntityManager->CreateArchetype(Bitset, FMassArchetypeCreationParams{ "PhysicsBodyBatchInitializationRequest" });
	ProcessorEntityCreationRequirements.AddCreatedArchetype(Bitset);
}

void UMassPhysicsBodyInstancesBatcher::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	using namespace UE::MassEngine::Private;

	struct FBatchInfo
	{
		const FMassStaticMeshFragment& StaticMeshFragment;
		uint32 SourceSharedFragmentHash = 0;
		uint32 InstanceCount = 0;
		uint32 CurrentInstanceIndex = 0;
		EBodyType BodyType = EBodyType::Static;
		bool bOwnerManaged = false;
	};

	struct FBatches
	{
		const FMassPhysicsCollisionSettingsFragment* CollisionSettingsFragment = nullptr;
		TArray<FBatchInfo> BatchInfos;
		TArray<FMassEntityHandle> CreatedRequestEntities;
	};

	TArray<FBatches> Batches;

	auto RetrieveBatchInfo =
		[&Batches](const FMassStaticMeshFragment& StaticMeshFragment
			, const FMassPhysicsCollisionSettingsFragment* CollisionSettingsFragment
			, const EBodyType BodyType
			, const bool bOwnerManaged
			, const bool bCreateIfNotFound
			, FMassEntityHandle* OutRequestEntity = nullptr) -> FBatchInfo*
		{
			FBatches* Batch = Batches.FindByPredicate([CollisionSettingsFragment](const FBatches& Batch) { return Batch.CollisionSettingsFragment == CollisionSettingsFragment; });
			if (Batch == nullptr)
			{
				if (!bCreateIfNotFound)
				{
					return nullptr;
				}
				Batch = &Batches.Emplace_GetRef(CollisionSettingsFragment);
			}

			// Build the source shared fragment hash. Owner-managed instances get requests of their own: bOwnerManaged is per request.
			FHashBuilder HashBuilder;
			HashBuilder << &StaticMeshFragment << BodyType << bOwnerManaged;

			// Find if the batch info already exists, if not add it
			FBatchInfo* BatchInfo;
			int32 Index = Batch->BatchInfos.IndexOfByPredicate([Hash = HashBuilder.GetHash()](const FBatchInfo& EntityInfo) { return EntityInfo.SourceSharedFragmentHash == Hash; });
			if (Index == INDEX_NONE)
			{
				if (!bCreateIfNotFound)
				{
					return nullptr;
				}
				Index = Batch->BatchInfos.Num();
				BatchInfo = &Batch->BatchInfos.Emplace_GetRef(FBatchInfo{.StaticMeshFragment = StaticMeshFragment, .SourceSharedFragmentHash = HashBuilder.GetHash()});
				BatchInfo->BodyType = BodyType;
				BatchInfo->bOwnerManaged = bOwnerManaged;
			}
			else
			{
				BatchInfo = &Batch->BatchInfos[Index];
			}

			if (OutRequestEntity)
			{
				checkf(Index < Batch->CreatedRequestEntities.Num(), TEXT("Expecting all the entities to be created at this point"));
				*OutRequestEntity = Batch->CreatedRequestEntities[Index];
			}
			return BatchInfo;
		};

	// First, gather all the different request entities we need to create.
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[&RetrieveBatchInfo](const FMassExecutionContext& Context)
		{
			const FMassStaticMeshFragment& StaticMeshFragment = Context.GetConstSharedFragment<FMassStaticMeshFragment>();
			const FMassPhysicsCollisionSettingsFragment* ColliderFragment = Context.GetConstSharedFragmentPtr<FMassPhysicsCollisionSettingsFragment>();

			const EBodyType BodyType =
				Context.DoesArchetypeHaveTag<FMassPhysicsSimulatedBodyTag>() ?
				EBodyType::SimulatedDynamic
				: Context.DoesArchetypeHaveTag<FMassPhysicsDynamicBodyTag>() ?
				EBodyType::NonSimulatedDynamic
				: EBodyType::Static;
			const bool bOwnerManaged = Context.DoesArchetypeHaveTag<FMassPhysicsBodyInstanceOwnerManagedTag>();

			// Find the batch matching the shared fragment
			FBatchInfo* BatchInfo = RetrieveBatchInfo(StaticMeshFragment, ColliderFragment, BodyType, bOwnerManaged, /*bCreateIfNotFound*/true);
			checkf(BatchInfo, TEXT("Expecting the batch to be created"));
			BatchInfo->InstanceCount += Context.GetNumEntities();
		});

	// Batch create the mass entities for all batched initialization requests
	for (FBatches& Batch : Batches)
	{
		ExecutionContext.BatchCreateEntities(BatchInitializationRequestArchetype, Batch.BatchInfos.Num(), Batch.CreatedRequestEntities);
	}

	// Gather transforms for each entity and linked them to the created request entity
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[this, &RetrieveBatchInfo](FMassExecutionContext& Context)
		{
			const FMassStaticMeshFragment& StaticMeshFragment = Context.GetConstSharedFragment<FMassStaticMeshFragment>();
			const FMassPhysicsCollisionSettingsFragment* ColliderFragment = Context.GetConstSharedFragmentPtr<FMassPhysicsCollisionSettingsFragment>();
			const TConstArrayView<FTransformFragment> TransformFragments = Context.GetFragmentView<FTransformFragment>();
			const TArrayView<FMassPhysicsBodyInstanceFragment> BodyInstanceFragments = Context.GetMutableFragmentView<FMassPhysicsBodyInstanceFragment>();

			const bool bSimulated = Context.DoesArchetypeHaveTag<FMassPhysicsSimulatedBodyTag>();
			const bool bDynamic = Context.DoesArchetypeHaveTag<FMassPhysicsDynamicBodyTag>();

			const EBodyType BodyType =
				bSimulated ? EBodyType::SimulatedDynamic
				: bDynamic ? EBodyType::NonSimulatedDynamic
				: EBodyType::Static;
			const bool bOwnerManaged = Context.DoesArchetypeHaveTag<FMassPhysicsBodyInstanceOwnerManagedTag>();

			FMassEntityHandle RequestEntityHandle;
			FBatchInfo* BatchInfo = RetrieveBatchInfo(StaticMeshFragment, ColliderFragment, BodyType, bOwnerManaged, /*bCreateIfNotFound*/false, &RequestEntityHandle);
			checkf(BatchInfo, TEXT("Expecting the batch to be created"));
			checkf(BatchInfo->BodyType == BodyType, TEXT("Expecting the batch to be created"));
			uint32& InstanceIndex = BatchInfo->CurrentInstanceIndex;

			const FMassEntityManager& EntityManager = Context.GetEntityManagerChecked();

			FMassPhysicsBodyInstancesInitializationRequestFragment& RequestFragment = EntityManager.GetFragmentDataChecked<FMassPhysicsBodyInstancesInitializationRequestFragment>(RequestEntityHandle);
			RequestFragment.StaticMesh = BatchInfo->StaticMeshFragment.Mesh;
			RequestFragment.Transforms.Reserve(BatchInfo->InstanceCount);
			RequestFragment.InstanceBodies.Reserve(BatchInfo->InstanceCount);
			RequestFragment.ChaosUserDefinedEntity.Reserve(BatchInfo->InstanceCount);
			RequestFragment.BodyInstanceOwnerships.Reserve(BatchInfo->InstanceCount);
			RequestFragment.bDynamic = BodyType != EBodyType::Static;
			RequestFragment.bOwnerManaged = bOwnerManaged;

			UE_VLOG_UELOGF(this, LogMassEngine, Log, "Created initialization request for %d %ls body instances using mesh: %ls"
				, BatchInfo->InstanceCount
				, bSimulated ? TEXT("simulated dynamic") : bDynamic ? TEXT("non-simulated dynamic") : TEXT("static")
				, *GetPathNameSafe(BatchInfo->StaticMeshFragment.Mesh.Get()));

			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				ensureMsgf(!BodyInstanceFragments[*EntityIt].BodyInstanceOwnerObject.IsExplicitlyNull(), TEXT("BodyInstanceOwnerObject is required to determine the validity of the raw pointers"));
				if (BodyInstanceFragments[*EntityIt].BodyInstanceOwnerObject.IsValid())
				{
					verifyf(RequestFragment.Transforms.Add(TransformFragments[*EntityIt].GetTransform()) == InstanceIndex
						, TEXT("Expecting the added index to match the current instance"));

					// Fragment created from serialized data need to create the body
					if (!BodyInstanceFragments[*EntityIt].BodyInstance.IsValid())
					{
						BodyInstanceFragments[*EntityIt].BodyInstance = MakeShared<FBodyInstance>();

						// @todo: ChaosUserDefinedEntity is currently not required for "mass-only" version
					}
					verifyf(RequestFragment.InstanceBodies.Add(BodyInstanceFragments[*EntityIt].BodyInstance) == InstanceIndex
						, TEXT("Expecting the added index to match the current instance"));

					verifyf(RequestFragment.ChaosUserDefinedEntity.Add(BodyInstanceFragments[*EntityIt].ChaosUserDefinedEntity) == InstanceIndex
						, TEXT("Expecting the added index to match the current instance"));

					const FMassPhysicsBodyInstanceFragment& BodyInstanceFragment = BodyInstanceFragments[*EntityIt];
					verifyf(RequestFragment.BodyInstanceOwnerships.Add(FMassPhysicsBodyInstanceOwnership{
							.Owner = BodyInstanceFragment.BodyInstanceOwner
							, .SourceObject = BodyInstanceFragment.SourceObject
							, .LivenessObject = BodyInstanceFragment.BodyInstanceOwnerObject
							, .OnInitialized = BodyInstanceFragment.OnInitialized}) == InstanceIndex
						, TEXT("Expecting the added index to match the current instance"));

					ensure(bSimulated == RequestFragment.InstanceBodies[InstanceIndex]->bSimulatePhysics);
					InstanceIndex++;
				}
				else
				{
					UE_LOGF(LogMassEngine, Warning, "Skipped instance: its owner is no longer valid. Removing stale fragment.");
					Context.Defer().RemoveFragment<FMassPhysicsBodyInstanceFragment>(Context.GetEntity(*EntityIt));
				}

				// Tag unconditionally to exclude from future Batcher runs.
				// For valid entities this marks a successful batch; for stale-owner
				// entities this prevents an infinite retry (the owner is destroyed and IsValid() will never return true again).
				Context.Defer().AddTag<FMassPhysicsBodyInstanceInitializedTag>(Context.GetEntity(*EntityIt));
			}
		});

	// Nothing above visits an entity without a static mesh fragment, so an owner-managed body on one would wait forever.
	// Its owner hears that now and creates the body itself; the tag keeps the entity out of later runs.
	OwnerManagedWithoutMeshQuery.ForEachEntityChunk(ExecutionContext,
		[this](FMassExecutionContext& Context)
		{
			const TConstArrayView<FMassPhysicsBodyInstanceFragment> BodyInstanceFragments = Context.GetFragmentView<FMassPhysicsBodyInstanceFragment>();

			TArray<UE::MassEngine::Physics::FBodyInstanceInitializationNotification> Notifications;
			Notifications.Reserve(Context.GetNumEntities());
			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				const FMassPhysicsBodyInstanceFragment& BodyInstanceFragment = BodyInstanceFragments[*EntityIt];
				if (!BodyInstanceFragment.BodyInstanceOwnerObject.IsValid()) // -BH
				{
					UE_LOGF(LogMassEngine, Warning, "Skipped instance: its owner is no longer valid. Removing stale fragment.");
					Context.Defer().RemoveFragment<FMassPhysicsBodyInstanceFragment>(Context.GetEntity(*EntityIt));
				}
				else
				{
					UE_VLOG_UELOGF(this, LogMassEngine, Log, "Owner-managed body instance on an entity without a static mesh fragment. Its owner creates the body");
					if (BodyInstanceFragment.BodyInstance.IsValid() && BodyInstanceFragment.OnInitialized.IsBound())
					{
						Notifications.Add({.Ownership = {.LivenessObject = BodyInstanceFragment.BodyInstanceOwnerObject, .OnInitialized = BodyInstanceFragment.OnInitialized}
							, .BodyInstance = BodyInstanceFragment.BodyInstance, .Result = EMassPhysicsBodyInstanceInitializationResult::NoBodySetup});
					}
				}
				Context.Defer().AddTag<FMassPhysicsBodyInstanceInitializedTag>(Context.GetEntity(*EntityIt));
			}
			UE::MassEngine::Physics::NotifyBodyInstanceOwners(Context, MoveTemp(Notifications));
		});
}

//----------------------------------------------------------------------//
// UMassPhysicsBodyInstancesBatchInitializer
//----------------------------------------------------------------------//
UMassPhysicsBodyInstancesBatchInitializer::UMassPhysicsBodyInstancesBatchInitializer(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, EntityQuery(*this)
{
	bRequiresGameThreadExecution = !FPhysScene::SupportsAsyncPhysicsStateCreation();

	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);

	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::ProcessBatchedInitializations;
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::SetupBatchedInitializations);
}

void UMassPhysicsBodyInstancesBatchInitializer::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassPhysicsBodyInstancesInitializationRequestFragment>(EMassFragmentAccess::ReadWrite);
}

void UMassPhysicsBodyInstancesBatchInitializer::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	using namespace UE::MassEngine::Private;

	//////////////////////////////////////////////////////////////////////////////
	// Batch create the mass entities
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[this](FMassExecutionContext& Context)
		{
			const TArrayView<FMassPhysicsBodyInstancesInitializationRequestFragment> RequestFragments = Context.GetMutableFragmentView<FMassPhysicsBodyInstancesInitializationRequestFragment>();

			TRACE_CPUPROFILER_EVENT_SCOPE(UMassPhysicsBodyInstancesBatchInitializer::InitAllInstanceBodies);
			CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassPhysicsBodyInstancesBatchInitializer);

			TArray<FMassEntityHandle> EntitiesToDestroy;
			EntitiesToDestroy.Reserve(Context.GetNumEntities());
			TArray<UE::MassEngine::Physics::FBodyInstanceInitializationNotification> Notifications;

			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				EntitiesToDestroy.Add(Context.GetEntity(*EntityIt));

				FMassPhysicsBodyInstancesInitializationRequestFragment& RequestFragment = RequestFragments[*EntityIt];
				const int32 NumBodies = RequestFragment.InstanceBodies.Num();
				if (NumBodies == 0)
				{
					// The batcher leaves out every instance whose owner is gone, so a request can hold no body at all.
					UE_VLOG_UELOGF(this, LogMassEngine, Log, "Initialization request has no body instances left. Ignoring the request");
					continue;
				}

				if (!ensureMsgf(RequestFragment.Transforms.Num() == NumBodies
					, TEXT("Initialization request fragment was created with an incorrect number of transforms. Expecting %d but has %d"
						" Make sure all code paths properly fill the request.")
					, NumBodies
					, RequestFragment.Transforms.Num()))
				{
					continue;
				}

				if (!ensureMsgf(!RequestFragment.StaticMesh.IsExplicitlyNull()
					, TEXT("Initialization request fragment was created without a valid mesh."
						" Make sure all code paths properly fill the request.")))
				{
					continue;
				}

				const int32 NumOwnerships = RequestFragment.BodyInstanceOwnerships.Num();
				if (!ensureMsgf(NumOwnerships == 0 || NumOwnerships == NumBodies
					, TEXT("Initialization request fragment has %d ownerships for %d body instances. Provide one per instance or none."), NumOwnerships, NumBodies))
				{
					continue;
				}

				TArray<FBodyInstance*> Bodies;
				Bodies.Reserve(NumBodies);
				EBodyType CommonBodyType = RequestFragment.bDynamic ? EBodyType::NonSimulatedDynamic : EBodyType::Static;
				for (const TSharedPtr<FBodyInstance>& Instance : RequestFragment.InstanceBodies)
				{
					Bodies.Add(Instance.Get());
					if (Instance.IsValid() && Instance->bSimulatePhysics && CommonBodyType == EBodyType::NonSimulatedDynamic)
					{
						CommonBodyType = EBodyType::SimulatedDynamic;
					}
				}
				// One helper creates the batch in one mode, so a simulated instance in a static batch would come out static.
				for (const FBodyInstance* Instance : Bodies)
				{
					ensure(Instance == nullptr || Instance->bSimulatePhysics == (CommonBodyType == EBodyType::SimulatedDynamic)); // -BH
				}
				// A body whose ownership names no owner falls back to the request's; with that one gone it is not created, the others go on.
				// Garbage counts as gone: Get() gives null for it already.
				const bool bRequestOwnerGone = RequestFragment.BodyInstanceOwner.IsStale(/*bEvenIfPendingKill*/true);
				TArray<int32> BodiesWithoutOwner;
				if (NumOwnerships > 0 && bRequestOwnerGone)
				{
					for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
					{
						const FMassPhysicsBodyInstanceOwnership& Ownership = RequestFragment.BodyInstanceOwnerships[BodyIndex];
						if (Ownership.Owner == nullptr && Bodies[BodyIndex] != nullptr && !Ownership.IsStale())
						{
							Bodies[BodyIndex] = nullptr;
							BodiesWithoutOwner.Add(BodyIndex);
						}
					}
					if (!BodiesWithoutOwner.IsEmpty())
					{
						UE_VLOG_UELOGF(this, LogMassEngine, Log, "Specified instance's owner is no longer valid. %d bodies have no owner of their own and are not created", BodiesWithoutOwner.Num());
					}
				}

				TArray<EMassPhysicsBodyInstanceInitializationResult> Results;
				Results.Init(EMassPhysicsBodyInstanceInitializationResult::Skipped, NumBodies);

				const UStaticMesh* Mesh = RequestFragment.StaticMesh.Get();
				UBodySetup* BodySetup = Mesh != nullptr ? Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr;
				FPhysScene* PhysScene = GetWorld()->GetPhysicsScene();
				if (BodySetup == nullptr) // -BH
				{
					// Every owner hears it: a body waiting on Mass must not wait forever.
					UE_VLOG_UELOGF(this, LogMassEngine, Log, "%ls. Ignoring the request", Mesh == nullptr ? TEXT("Specified mesh is no longer valid") : TEXT("Invalid BodySetup in the specified mesh"));
					for (EMassPhysicsBodyInstanceInitializationResult& Result : Results)
					{
						Result = EMassPhysicsBodyInstanceInitializationResult::NoBodySetup;
					}
				}
				else if (NumOwnerships == 0 && bRequestOwnerGone)
				{
					UE_VLOG_UELOGF(this, LogMassEngine, Log, "Specified instance's owner is no longer valid. Ignoring the request");
					continue;
				}
				else if (PhysScene == nullptr)
				{
					// A world without a physics scene gives the owners no body either; they hear it rather than wait.
					UE_VLOG_UELOGF(this, LogMassEngine, Log, "The world has no physics scene. No body is created");
					for (EMassPhysicsBodyInstanceInitializationResult& Result : Results)
					{
						Result = EMassPhysicsBodyInstanceInitializationResult::NotCreated;
					}
				}
				else
				{
					TArray<FChaosUserDefinedEntity*> UserDefinedEntities;
					UserDefinedEntities.Reserve(RequestFragment.ChaosUserDefinedEntity.Num());
					for (const TSharedPtr<FChaosUserDefinedEntity>& UserDefinedEntity : RequestFragment.ChaosUserDefinedEntity)
					{
						UserDefinedEntities.Add(UserDefinedEntity.Get());
					}

					// An owner-managed body is never created twice: its owner writes later changes to the live body.
					const int32 NumInitializedBodies = UE::MassEngine::Physics::InitializeBodyInstances(*PhysScene, BodySetup
						, UE::MassEngine::Physics::FBodyInstancesInitializationParams{
							.Bodies = Bodies
							, .Transforms = RequestFragment.Transforms
							, .Ownerships = RequestFragment.BodyInstanceOwnerships
							, .UserDefinedEntities = UserDefinedEntities
							, .OutResults = Results
							, .PrimitiveComponent = RequestFragment.PrimitiveComponent
							, .BodyInstanceOwner = RequestFragment.BodyInstanceOwner.Get()
							, .bDynamic = RequestFragment.bDynamic
							, .bKeepInitializedBodies = RequestFragment.bOwnerManaged});
					for (const int32 BodyIndex : BodiesWithoutOwner)
					{
						Results[BodyIndex] = EMassPhysicsBodyInstanceInitializationResult::NotCreated;
					}

					UE_VLOG_UELOGF(this, LogMassEngine, Log, "Initialized %d of %d %ls body instances using mesh: %ls"
						, NumInitializedBodies
						, NumBodies
						, CommonBodyType == EBodyType::SimulatedDynamic ? TEXT("simulated dynamic") : CommonBodyType == EBodyType::NonSimulatedDynamic ? TEXT("non-simulated dynamic") : TEXT("static")
						, *GetPathNameSafe(Mesh));
				}

				// Every owner hears once per processed body, created or not. Reported outside the physics write lock: an owner may take its own.
				for (int32 BodyIndex = 0; BodyIndex < NumOwnerships; ++BodyIndex)
				{
					const FMassPhysicsBodyInstanceOwnership& Ownership = RequestFragment.BodyInstanceOwnerships[BodyIndex];
					const TSharedPtr<FBodyInstance>& Instance = RequestFragment.InstanceBodies[BodyIndex];
					if (Results[BodyIndex] == EMassPhysicsBodyInstanceInitializationResult::Skipped || !Instance.IsValid())
					{
						continue;
					}
					// An owner that went away since the body was initialized, or whose delegate expired, hears nothing; a body it got is
					// reported to no one, which terminates it. A body whose delegate was never bound stays with the entity.
					// -BH
					const bool bOwnerGone = Ownership.IsStale() || (Ownership.OnInitialized.GetHandle().IsValid() && !Ownership.OnInitialized.IsBound());
					if (bOwnerGone)
					{
						if (Results[BodyIndex] == EMassPhysicsBodyInstanceInitializationResult::Created)
						{
							Notifications.Add({.BodyInstance = Instance, .Result = Results[BodyIndex]});
						}
						continue;
					}
					if (!Ownership.OnInitialized.IsBound()) // -BH
					{
						continue;
					}
					Notifications.Add({.Ownership = Ownership, .BodyInstance = Instance, .Result = Results[BodyIndex]});
				}
			}

			UE::MassEngine::Physics::NotifyBodyInstanceOwners(Context, MoveTemp(Notifications));
			Context.Defer().DestroyEntities(EntitiesToDestroy);
		});
}

//----------------------------------------------------------------------//
// UMassPhysicsBodyInstanceReInitializer
//----------------------------------------------------------------------//
UMassPhysicsBodyInstanceReInitializer::UMassPhysicsBodyInstanceReInitializer(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, EntityQuery(*this)
{
	ObservedTypes.Append({
		FMassPhysicsDynamicBodyTag::StaticStruct()
		, FMassPhysicsSimulatedBodyTag::StaticStruct()
		, FMassPhysicsCollisionSettingsFragment::StaticStruct() });
	ObservedOperations = EMassObservedOperationFlags::All;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
}

void UMassPhysicsBodyInstanceReInitializer::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddTagRequirement<FMassPhysicsBodyInstanceInitializedTag>(EMassFragmentPresence::All);
	EntityQuery.AddTagRequirement<FMassPhysicsBodyInstanceOwnerManagedTag>(EMassFragmentPresence::None);
}

void UMassPhysicsBodyInstanceReInitializer::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	EntityQuery.ForEachEntityChunk(ExecutionContext, [this](const FMassExecutionContext& Context)
		{
			Context.GetEntityManagerChecked().Defer().PushCommand<FMassCommandRemoveElements<FMassPhysicsBodyInstanceInitializedTag>>(Context.GetEntities());
		});
}

//----------------------------------------------------------------------//
// UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor
//----------------------------------------------------------------------//
UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor::UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	ExecutionOrder.ExecuteBefore.Add(UE::Mass::ProcessorGroupNames::SetupBatchedInitializations);
}

void UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);

	if (const UWorld* World = GetWorld())
	{
		if (UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>())
		{
			SubscribeToSignal(*SignalSubsystem, UE::Mass::Signals::CollisionSettingsChanged);
		}
	}
}

void UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddTagRequirement<FMassPhysicsBodyInstanceInitializedTag>(EMassFragmentPresence::All);
	EntityQuery.AddTagRequirement<FMassPhysicsBodyInstanceOwnerManagedTag>(EMassFragmentPresence::None);
}

void UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor::SignalEntities(
	FMassEntityManager& EntityManager,
	FMassExecutionContext& ExecutionContext,
	FMassSignalNameLookup& EntitySignals)
{
	EntityQuery.ForEachEntityChunk(ExecutionContext, [](FMassExecutionContext& Context)
		{
			Context.Defer().RemoveTag<FMassPhysicsBodyInstanceInitializedTag>(Context.GetEntities());
		});
}
