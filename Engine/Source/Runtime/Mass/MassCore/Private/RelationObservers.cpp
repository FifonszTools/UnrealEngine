// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/RelationObservers.h"
#include "Mass/TypeManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverManager.h"
#include "Mass/TestableEnsures.h"

namespace UE::Mass::Relations::Private
{
	/**
	 * Gathers what a Destroy policy tears down for RoleEntity: the relation entities referenced by Container, and the partners those
	 * relation entities name in PartnerRole.
	 * Container's handles store entity indices only, so both are validated through the relation entity's fragment, whose handles
	 * carry serial numbers: a relation entity whose fragment does not name RoleEntity is skipped, and so is a partner that is no
	 * longer valid, since its index may already belong to an unrelated entity.
	 * A handle whose relation entity is not active yields no fragment and is skipped whole. That includes a relation entity still
	 * reserved because its creation is deferred: destroying RoleEntity in that window does not cascade to the partner, and the
	 * relation entity, once created, outlives RoleEntity.
	 * The same window defeats exclusive-role eviction in FRelationManager: giving a participant a new partner while the relation entity
	 * of its previous relation is still reserved does not destroy that relation entity.
	 * It is created later and stays live, so the previous partner keeps listing the participant and its destruction policy still applies to it.
	 * @param EntityManager owner of the entities referenced by Container
	 * @param RoleEntity the participant being destroyed
	 * @param PartnerRole the role the partners play, i.e. the role whose handles Container holds
	 * @param Container RoleEntity's RoleMap container for PartnerRole
	 * @param InOutEntitiesToDestroy receives the relation entities and live partners
	 */
	void GatherDestroyPolicyTargets(const FMassEntityManager& EntityManager, const FMassEntityHandle RoleEntity, const ERelationRole PartnerRole
		, TConstArrayView<FMassRelationRoleInstanceHandle> Container
		, TArray<FMassEntityHandle>& InOutEntitiesToDestroy)
	{
		// upper bound: a relation entity and its partner per handle
		// with slack, since callers accumulate into one array across a chunk's entities
		InOutEntitiesToDestroy.ReserveWithSlack(InOutEntitiesToDestroy.Num() + 2 * Container.Num());
		for (const FMassRelationRoleInstanceHandle& InstanceHandle : Container)
		{
			const FMassEntityHandle RelationEntity = InstanceHandle.GetRelationEntityHandle(EntityManager);
			// FRelationManager::CreateRelationInstances builds every relation entity with FMassRelationFragment itself
			const FMassRelationFragment* RelationFragment = EntityManager.GetFragmentDataPtr<FMassRelationFragment>(RelationEntity);
			if (RelationFragment == nullptr)
			{
				continue;
			}

			const bool bPartnerIsObject = (PartnerRole == ERelationRole::Object);
			if ((bPartnerIsObject ? RelationFragment->Subject : RelationFragment->Object) != RoleEntity)
			{
				continue;
			}

			InOutEntitiesToDestroy.Add(RelationEntity);
			const FMassEntityHandle Partner = bPartnerIsObject ? RelationFragment->Object : RelationFragment->Subject;
			if (EntityManager.IsEntityValid(Partner))
			{
				InOutEntitiesToDestroy.Add(Partner);
			}
		}
	}
}

//-----------------------------------------------------------------------------
// UMassRelationObserver
//-----------------------------------------------------------------------------

#include UE_INLINE_GENERATED_CPP_BY_NAME(RelationObservers)
UMassRelationObserver::UMassRelationObserver()
	: EntityQuery(*this)
{
	bAutoRegisterWithObserverRegistry = false;
	ObservedOperations = EMassObservedOperationFlags::None;
}

void UMassRelationObserver::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
}

void UMassRelationObserver::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	checkf(!ObservedTypes.IsEmpty(), TEXT("ObservedTypes must be populated before ConfigureQueries is called"));
	const UScriptStruct* PrimaryObservedType = GetSingleObservedTypeChecked();
	check(PrimaryObservedType);
	checkf(UE::Mass::IsA<FMassFragment>(PrimaryObservedType) || UE::Mass::IsA<FMassTag>(PrimaryObservedType)
		, TEXT("Only tags and fragments are valid observed types for RelationObservers. Received %s")
		, *PrimaryObservedType->GetName());

	if (UE::Mass::IsA<FMassTag>(PrimaryObservedType))
	{
		EntityQuery.AddTagRequirement(*PrimaryObservedType, EMassFragmentPresence::All);
	}
	else // UE::Mass::IsA<FMassFragment>(PrimaryObservedType)
	{
		EntityQuery.AddRequirement(PrimaryObservedType, ObservedTypeAccess);
	}

	if (bAutoAddRelationFragmentRequirement || bAutoAddRelationTagRequirement)
	{
		const UE::Mass::FRelationManager& RelationManager = EntityManager->GetRelationManager();
		const UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(RelationTypeHandle);

		if (bAutoAddRelationTagRequirement)
		{
			const TNotNull<const UScriptStruct*> RelationTag = RelationData.Traits.GetRelationTagType();
			if (RelationTag != PrimaryObservedType)
			{
				EntityQuery.AddTagRequirement(*RelationTag, EMassFragmentPresence::All);
			}
		}

		if (bAutoAddRelationFragmentRequirement)
		{
			const TNotNull<const UScriptStruct*> RelationFragmentType = RelationData.Traits.RelationFragmentType;
			if (UE::Mass::IsA<FMassFragment>(RelationFragmentType) && RelationFragmentType != PrimaryObservedType)
			{
				EntityQuery.AddRequirement(RelationFragmentType, RelationFragmentAccessType, EMassFragmentPresence::All);
			}
		}
	}

	DebugDescription = FString::Printf(TEXT("RelationType: %s ObservedType: %s Operation: %s")
		, *RelationTypeHandle.ToString(), *PrimaryObservedType->GetName()
		, *LexToString(ObservedOperations));
}

bool UMassRelationObserver::ConfigureRelationObserver(UE::Mass::FTypeHandle InRegisteredTypeHandle, const UE::Mass::FRelationTypeTraits& Traits)
{
	ObservedTypes.Reset();
	ObservedTypes.Add(Traits.RelationFragmentType);
	RelationTypeHandle = InRegisteredTypeHandle;
	return true;
}

//-----------------------------------------------------------------------------
// UMassRelationEntityCreation
//-----------------------------------------------------------------------------
UMassRelationEntityCreation::UMassRelationEntityCreation()
{
	ObservedOperations = EMassObservedOperationFlags::CreateEntity;
	ExecutionPriority = RelationCreationObserverExecutionPriority;
}

void UMassRelationEntityCreation::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	/*
	// here's example code showing how the freshly-created relation entity can be utilized.
	// at the current state of MassRelations implementation we don't need to do anything here.

	struct FRelationInstanceRegistration
	{
		FMassEntityHandle SubjectHandle;
		FMassEntityHandle ObjectHandle;
		FMassEntityHandle RelationEntityHandle;
	};

	TArray<FRelationInstanceRegistration> RelationInstances;
	EntityQuery.ForEachEntityChunk(Context, [&RelationInstances, ObservedType = GetSingleObservedTypeChecked()](FMassExecutionContext& ExecutionContext)
	{
		TConstArrayView<FMassRelationFragment> RelationFragments = ExecutionContext.GetFragmentView<FMassRelationFragment>(ObservedType);
		for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
		{
			RelationInstances.Add({
				RelationFragments[EntityIt].Subject
				, RelationFragments[EntityIt].Object
				, ExecutionContext.GetEntity(EntityIt)
			});
		}
	});
	*/
}

//-----------------------------------------------------------------------------
// UMassRelationEntityGuardDog
//-----------------------------------------------------------------------------
UMassRelationEntityGuardDog::UMassRelationEntityGuardDog()
{
	ObservedOperations = EMassObservedOperationFlags::RemoveElement;
}

void UMassRelationEntityGuardDog::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& InContext)
{
#if WITH_MASSENTITY_DEBUG
	EntityQuery.CacheArchetypes();
	const FMassArchetypeEntityCollection& EntityCollection = InContext.GetEntityCollection();
	ensureMsgf(EntityQuery.GetArchetypes().Contains(EntityCollection.GetArchetype()) == false
		, TEXT("Trying to remove private-implementation-detail fragments from a relation entity is not supported!"));
#endif // WITH_MASSENTITY_DEBUG
}

//-----------------------------------------------------------------------------
// UMassRelationEntityDestruction
//-----------------------------------------------------------------------------
UMassRelationEntityDestruction::UMassRelationEntityDestruction()
{
	ObservedOperations = EMassObservedOperationFlags::DestroyEntity;
}

void UMassRelationEntityDestruction::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// RoleMap is edited in place, so this walk must stay a serial ForEachEntityChunk
	EntityQuery.ForEachEntityChunk(Context
		, [RelationTypeHandle = RelationTypeHandle, ObservedType = GetSingleObservedTypeChecked()](FMassExecutionContext& ExecutionContext)
	{
		UE::Mass::FRelationManager& RelationManager = ExecutionContext.GetEntityManagerChecked().GetRelationManager();
		UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(RelationTypeHandle);
		TConstArrayView<FMassRelationFragment> RelationFragments = ExecutionContext.GetFragmentView<FMassRelationFragment>(ObservedType);

		// Removing the entry frees the participant's role arrays, which FRelationData::ForEachParticipant's reentrancy contract
		// accounts for: FMassEntityManager::DestroyEntity dispatches this observer inline while observers are unlocked.
		for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
		{
			const FMassEntityHandle Subject = RelationFragments[EntityIt].Subject;
			const FMassEntityHandle Object = RelationFragments[EntityIt].Object;
			// a participant pair can be related again before this relation entity's deferred destruction runs,
			// so only the entries naming this relation entity go, not every entry naming the partner
			const auto NamesThisRelationWith = [RelationEntityIndex = ExecutionContext.GetEntity(EntityIt).Index](const FMassEntityHandle RoleEntity)
			{
				return [RelationEntityIndex, RoleEntityIndex = RoleEntity.Index](const FMassRelationRoleInstanceHandle& InstanceHandle)
				{
					return InstanceHandle.GetRoleEntityIndex() == RoleEntityIndex && InstanceHandle.GetRelationEntityIndex() == RelationEntityIndex;
				};
			};
			if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(Subject))
			{
				(*InstanceData)[static_cast<int32>(UE::Mass::ERelationRole::Object)].RemoveAllSwap(
					NamesThisRelationWith(Object), EAllowShrinking::No);
				if (InstanceData->IsEmpty())
				{
					RelationData.RoleMap.Remove(Subject);
				}
			}
			if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(Object))
			{
				(*InstanceData)[static_cast<int32>(UE::Mass::ERelationRole::Subject)].RemoveAllSwap(
					NamesThisRelationWith(Subject), EAllowShrinking::No);
				if (InstanceData->IsEmpty())
				{
					RelationData.RoleMap.Remove(Object);
				}
			}
		}
	});
}

//-----------------------------------------------------------------------------
// UMassRelationRoleDestruction
//-----------------------------------------------------------------------------
UMassRelationRoleDestruction::UMassRelationRoleDestruction()
{
	ObservedOperations = EMassObservedOperationFlags::DestroyEntity;
	bAutoAddRelationFragmentRequirement = false;
	bAutoAddRelationTagRequirement = false;
}

void UMassRelationRoleDestruction::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	EntityQuery.ForEachEntityChunk(Context, ExecuteFunction);
}

void UMassRelationRoleDestruction::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::ConfigureQueries(EntityManager);
	// extend the query with "none" reliance on the relation entity's data fragment
	// @todo missing feature - this would cause the query to always fail to find archetypes. We need a way to
	//		add "external requirements" to queries, that we'd use to calculate dependencies, but not use for binding

	if (ensureMsgf(ExcludedRelationFragmentType
		, TEXT("We don't expect ExcludedRelationFragmentType to be null. Make sure ConfigureRelationObserver has been called first.")))
	{
		EntityQuery.AddRequirement(ExcludedRelationFragmentType, EMassFragmentAccess::None, EMassFragmentPresence::None);
	}
}

bool UMassRelationRoleDestruction::ConfigureRelationObserver(UE::Mass::FTypeHandle InRegisteredTypeHandle, const UE::Mass::FRelationTypeTraits& Traits)
{
	static_assert(static_cast<uint8>(UE::Mass::ERelationRole::MAX) == 2, "Current implementation relies on there being only two roles.");

	const int32 RoleAsIndex = RelationRole != UE::Mass::ERelationRole::MAX ? static_cast<int32>(RelationRole) : 0;
	const int32 OppositeRoleIndex = static_cast<int32>((RelationRole == UE::Mass::ERelationRole::Object) ? UE::Mass::ERelationRole::Subject : UE::Mass::ERelationRole::Object);
	bool bExecutionFunctionAssigned = false;

	// this processor is specifically implemented for handling destruction of regular entities
	// so we're using Traits.RelationFragmentType, which is only added to the relation entities,
	// to filter those out. This will ensure we only get entities that played a Role in the given relationship.
	ExcludedRelationFragmentType = Traits.RelationFragmentType;

	// note there we're deliberately not calling Super::ConfigureRelationObserver, since we're going to observe role-specific elements
	RelationTypeHandle = InRegisteredTypeHandle;
	ObservedTypes.Reset();
	if (Traits.RoleTraits[RoleAsIndex].Element)
	{
		ObservedTypes.Add(Traits.RoleTraits[RoleAsIndex].Element);
	}
	else
	{
		TNotNull<const UScriptStruct*> RelationTypeTag = RelationTypeHandle.GetScriptStruct();
		ObservedTypes.Add(RelationTypeTag);
	}

	const UE::Mass::ERemovalPolicy DestructionPolicy = Traits.RoleTraits[RoleAsIndex].DestructionPolicy;
	if (DestructionPolicy != UE::Mass::ERemovalPolicy::Custom)
	{
		// Every lambda installed below drives destruction off RoleMap, and Relations::Private::HandleRole populates a
		// role's container only while that role declares RequiresExternalMapping == Yes. The single-role CleanUp and
		// Destroy lambdas read the opposite role's container alone; the both-role variants and Splice read both.
		const bool bReadsBothRoleContainers = (RelationRole == UE::Mass::Relations::ERelationRole::MAX)
			|| (DestructionPolicy == UE::Mass::ERemovalPolicy::Splice);
		const bool bOppositeRoleUnmapped = Traits.RoleTraits[OppositeRoleIndex].RequiresExternalMapping != UE::Mass::EExternalMappingRequired::Yes;
		const bool bOwnRoleUnmapped = bReadsBothRoleContainers
			&& Traits.RoleTraits[RoleAsIndex].RequiresExternalMapping != UE::Mass::EExternalMappingRequired::Yes;

		// a refusal changes the type's destruction behavior, so every refused observer is reported, not only the first
		if (!testableEnsureAlwaysMsgf(!bOppositeRoleUnmapped && !bOwnRoleUnmapped
			, "Relation type %ls: the destruction observer for %ls relies on RoleMap containers that %ls RequiresExternalMapping == No never fills."
			  " Declining the observer - destroying a participant will not apply the destruction policy to its relation instances."
			, *Traits.GetFName().ToString()
			, RelationRole == UE::Mass::Relations::ERelationRole::MAX
				? TEXT("both roles") : *UE::Mass::Relations::LexToString(RelationRole)
			, (bOppositeRoleUnmapped && bOwnRoleUnmapped)
				? TEXT("both roles'")
				: *FString::Printf(TEXT("the %s role's"), *UE::Mass::Relations::LexToString(static_cast<UE::Mass::ERelationRole>(
					bOppositeRoleUnmapped ? OppositeRoleIndex : RoleAsIndex)))))
		{
			return false;
		}
	}

	switch (DestructionPolicy)
	{
		case UE::Mass::ERemovalPolicy::CleanUp:
			RelationFragmentAccessType = EMassFragmentAccess::None;
			if (RelationRole != UE::Mass::Relations::ERelationRole::MAX)
			{
				ExecuteFunction = [InRegisteredTypeHandle, OppositeRoleIndex](FMassExecutionContext& ExecutionContext)
					{
						UE::Mass::FRelationManager& RelationManager = ExecutionContext.GetEntityManagerChecked().GetRelationManager();
						UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(InRegisteredTypeHandle);
						TArray<FMassEntityHandle> RelationEntitiesToDestroy;
						for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
						{
							const FMassEntityHandle RoleEntity = ExecutionContext.GetEntity(EntityIt);
							// No RoleMap entry when the entity carries the observed element without ever having had a role,
							// when a peer observer drained it, or when the relation-entity destructor dropped it as the entity's last relation ended.
							if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(RoleEntity))
							{
								TArray<FMassRelationRoleInstanceHandle>& Container = (*InstanceData)[OppositeRoleIndex];
								RelationManager.GetRelationEntities(Container, RelationEntitiesToDestroy);
								Container.Empty();
								if (InstanceData->IsEmpty())
								{
									RelationData.RoleMap.Remove(RoleEntity);
								}
							}
						}

						if (RelationEntitiesToDestroy.Num())
						{
							ExecutionContext.Defer().DestroyEntities(RelationEntitiesToDestroy);
						}
					};
			}
			else
			{
				// this observer will only get called once and needs to handle both sides of the relation
				ExecuteFunction = [InRegisteredTypeHandle](FMassExecutionContext& ExecutionContext)
					{
						UE::Mass::FRelationManager& RelationManager = ExecutionContext.GetEntityManagerChecked().GetRelationManager();
						UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(InRegisteredTypeHandle);
						TArray<FMassEntityHandle> RelationEntitiesToDestroy;
						for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
						{
							const FMassEntityHandle RoleEntity = ExecutionContext.GetEntity(EntityIt);
							// No RoleMap entry when the entity carries the observed element without ever having had a role,
							// or when the relation-entity destructor dropped it as the entity's last relation ended.
							if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(RoleEntity))
							{
								TConstArrayView<FMassRelationRoleInstanceHandle> SubjectsContainer
									= (*InstanceData)[static_cast<uint8>(UE::Mass::ERelationRole::Subject)];
								// this will instigate destruction of relations where Entity is the object
								RelationManager.GetRelationEntities(SubjectsContainer, RelationEntitiesToDestroy);

								TConstArrayView<FMassRelationRoleInstanceHandle> ObjectsContainer
									= (*InstanceData)[static_cast<uint8>(UE::Mass::ERelationRole::Object)];
								// this will instigate destruction of relations where Entity is the subject
								RelationManager.GetRelationEntities(ObjectsContainer, RelationEntitiesToDestroy);

								RelationData.RoleMap.Remove(RoleEntity);
							}
						}

						if (RelationEntitiesToDestroy.Num())
						{
							ExecutionContext.Defer().DestroyEntities(RelationEntitiesToDestroy);
						}
					};
			}
			bExecutionFunctionAssigned = true;
			break;
		case UE::Mass::ERemovalPolicy::Destroy:
			RelationFragmentAccessType = EMassFragmentAccess::ReadOnly;
			// destroy the other side of the relationship, and the relation entity
			if (RelationRole != UE::Mass::Relations::ERelationRole::MAX)
			{
				ExecuteFunction = [InRegisteredTypeHandle, OppositeRoleIndex](FMassExecutionContext& ExecutionContext)
				{
					const FMassEntityManager& EntityManager = ExecutionContext.GetEntityManagerChecked();
					UE::Mass::FRelationManager& RelationManager = ExecutionContext.GetEntityManagerChecked().GetRelationManager();
					UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(InRegisteredTypeHandle);

					TArray<FMassEntityHandle> EntitiesToDestroy;

					for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
					{
						const FMassEntityHandle RoleEntity = ExecutionContext.GetEntity(EntityIt);
						// No RoleMap entry when the entity carries the observed element without ever having had a role,
						// when a peer observer drained it, or when the relation-entity destructor dropped it as the entity's last relation ended.
						// Cascades destroy opposite-role participants in one unspecified-order batch.
						if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(RoleEntity))
						{
							TArray<FMassRelationRoleInstanceHandle>& Container = (*InstanceData)[OppositeRoleIndex];
							UE::Mass::Relations::Private::GatherDestroyPolicyTargets(EntityManager, RoleEntity
								, static_cast<UE::Mass::ERelationRole>(OppositeRoleIndex), Container, EntitiesToDestroy);
							Container.Empty();
							if (InstanceData->IsEmpty())
							{
								RelationData.RoleMap.Remove(RoleEntity);
							}
						}
					}

					if (EntitiesToDestroy.Num())
					{
						ExecutionContext.Defer().DestroyEntities(EntitiesToDestroy);
					}
				};
			}
			else
			{
				// this implementation handles both sides of relations
				ExecuteFunction = [InRegisteredTypeHandle](FMassExecutionContext& ExecutionContext)
				{
					const FMassEntityManager& EntityManager = ExecutionContext.GetEntityManagerChecked();
					UE::Mass::FRelationManager& RelationManager = ExecutionContext.GetEntityManagerChecked().GetRelationManager();
					UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(InRegisteredTypeHandle);

					TArray<FMassEntityHandle> EntitiesToDestroy;

					for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
					{
						const FMassEntityHandle RoleEntity = ExecutionContext.GetEntity(EntityIt);
						// No RoleMap entry when the entity carries the observed element without ever having had a role,
						// or when the relation-entity destructor dropped it as the entity's last relation ended.
						// Cascades destroy the opposite-role participants in one unspecified-order batch.
						if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(RoleEntity))
						{
							TConstArrayView<FMassRelationRoleInstanceHandle> SubjectsContainer
								= (*InstanceData)[static_cast<uint8>(UE::Mass::ERelationRole::Subject)];
							// this will instigate destruction of both the relation entities and the relation subjects
							UE::Mass::Relations::Private::GatherDestroyPolicyTargets(EntityManager, RoleEntity
								, UE::Mass::ERelationRole::Subject, SubjectsContainer, EntitiesToDestroy);

							TConstArrayView<FMassRelationRoleInstanceHandle> ObjectsContainer
								= (*InstanceData)[static_cast<uint8>(UE::Mass::ERelationRole::Object)];
							// this will instigate destruction of both the relation entities and the relation objects
							UE::Mass::Relations::Private::GatherDestroyPolicyTargets(EntityManager, RoleEntity
								, UE::Mass::ERelationRole::Object, ObjectsContainer, EntitiesToDestroy);

							RelationData.RoleMap.Remove(RoleEntity);
						}
					}

					if (EntitiesToDestroy.Num())
					{
						ExecutionContext.Defer().DestroyEntities(EntitiesToDestroy);
					}
				};
			}
			bExecutionFunctionAssigned = true;
			break;
		case UE::Mass::ERemovalPolicy::Splice:
			// use my Object as my Subject's Object, and vice versa
			ExecuteFunction = [InRegisteredTypeHandle](FMassExecutionContext& ExecutionContext)
			{
				UE::Mass::FRelationManager& RelationManager = ExecutionContext.GetEntityManagerChecked().GetRelationManager();
				UE::Mass::FRelationData& RelationData = RelationManager.GetRelationDataChecked(InRegisteredTypeHandle);

				TArray<FMassEntityHandle> RelationEntitiesToDestroy;
				TArray<FMassEntityHandle> SubjectEntities;
				TArray<FMassEntityHandle> ObjectEntities;

				for (FMassExecutionContext::FEntityIterator EntityIt = ExecutionContext.CreateEntityIterator(); EntityIt; ++EntityIt)
				{
					const FMassEntityHandle RoleEntity = ExecutionContext.GetEntity(EntityIt);
					if (UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(RoleEntity))
					{
						// CreateRelationInstances below can add RoleMap entries and invalidate InstanceData, so both containers are read first
						const TArray<FMassRelationRoleInstanceHandle>& SubjectHandles = (*InstanceData)[UE::Mass::ERelationRole::Subject];
						const TArray<FMassRelationRoleInstanceHandle>& ObjectHandles = (*InstanceData)[UE::Mass::ERelationRole::Object];

						RelationEntitiesToDestroy.Reset();
						RelationManager.GetRelationEntities(SubjectHandles, RelationEntitiesToDestroy);
						RelationManager.GetRelationEntities(ObjectHandles, RelationEntitiesToDestroy);
						if (RelationEntitiesToDestroy.Num())
						{
							ExecutionContext.Defer().DestroyEntities(RelationEntitiesToDestroy);
						}

						SubjectEntities.Reset();
						RelationManager.GetRoleEntities(SubjectHandles, SubjectEntities);
						ObjectEntities.Reset();
						RelationManager.GetRoleEntities(ObjectHandles, ObjectEntities);

						if (SubjectEntities.Num() > 0 && ObjectEntities.Num() > 0)
						{
							RelationManager.CreateRelationInstances(InRegisteredTypeHandle, MakeArrayView(SubjectEntities), MakeArrayView(ObjectEntities));
						}
					}
				}
			};
			bExecutionFunctionAssigned = true;
			break;
		case UE::Mass::ERemovalPolicy::Custom: // fall through on purpose
		default: ;
	}

	return bExecutionFunctionAssigned;
}

void UMassRelationRoleDestruction::AddObserverInstances(FMassObserverManager& ObserverManager, UE::Mass::FTypeHandle InRegisteredTypeHandle, const UE::Mass::FRelationTypeTraits& Traits)
{
	static_assert(static_cast<int32>(UE::Mass::ERelationRole::MAX) == 2, "This implementation is tailored to there being only two roles to any relation");

	// if both roles have the same policy and the same element, we can get away with creating only one observer
	// as long as we configure it appropriately.
	// Matching mapping is required too: the combined observer reads both roles' containers and is declined when either is
	// unmapped, while per-role CleanUp and Destroy observers keep the destruction handling of the side whose opposite role
	// is mapped. Per-role Splice reads both containers too, so it is declined on either side either way.
	if (Traits.RoleTraits[1].Element == Traits.RoleTraits[0].Element
		&& Traits.RoleTraits[1].DestructionPolicy == Traits.RoleTraits[0].DestructionPolicy
		&& Traits.RoleTraits[1].RequiresExternalMapping == Traits.RoleTraits[0].RequiresExternalMapping)
	{
		if (Traits.RoleTraits[0].DestructionPolicy != UE::Mass::ERemovalPolicy::Custom)
		{
			UMassRelationRoleDestruction* ObserverProcessor = NewObject<UMassRelationRoleDestruction>();
			ObserverProcessor->RelationRole = UE::Mass::ERelationRole::MAX;
			if (ObserverProcessor->ConfigureRelationObserver(InRegisteredTypeHandle, Traits))
			{
				ObserverManager.AddObserverInstance(ObserverProcessor);
			}
		}
	}
	else
	{
		for (int32 RoleIndex = 0; RoleIndex < static_cast<int32>(UE::Mass::ERelationRole::MAX); ++RoleIndex)
		{
			if (Traits.RoleTraits[RoleIndex].DestructionPolicy != UE::Mass::ERemovalPolicy::Custom)
			{
				UMassRelationRoleDestruction* ObserverProcessor = NewObject<UMassRelationRoleDestruction>();
				ObserverProcessor->RelationRole = static_cast<UE::Mass::ERelationRole>(RoleIndex);
				if (ObserverProcessor->ConfigureRelationObserver(InRegisteredTypeHandle, Traits))
				{
					ObserverManager.AddObserverInstance(ObserverProcessor);
				}
			}
		}
	}
}
