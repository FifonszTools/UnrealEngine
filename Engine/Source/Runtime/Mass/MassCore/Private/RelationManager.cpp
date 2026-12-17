// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/RelationManager.h"
#include "Mass/EntityBuilder.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityManager.h"
#include "Mass/RelationObservers.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Commands.h"
#include "Mass/ArchetypeGroupCommands.h"
#include "Algo/RemoveIf.h"

DECLARE_CYCLE_STAT(TEXT("Mass Relation IsSubject"), STAT_Mass_IsSubject, STATGROUP_Mass);
DECLARE_CYCLE_STAT(TEXT("Mass Relation IsSubject Recursive"), STAT_Mass_IsSubjectRecursive, STATGROUP_Mass);

namespace UE::Mass
{
	namespace Relations::Private
	{
		inline void HandleRole(const FMassEntityManager& EntityManager, FRelationData& RelationData, const FMassEntityHandle& OperatorEntity, UE::Mass::ERelationRole Role
			, const FMassEntityHandle& RoleEntity, const FMassEntityHandle& RelationEntity
			, TArray<FMassEntityHandle>& InOutRelationEntitiesToDestroy)
		{
			const int32 RoleIndex = static_cast<int32>(Role);
			if (RelationData.Traits.RoleTraits[RoleIndex].RequiresExternalMapping == EExternalMappingRequired::Yes)
			{
				TArray<FMassRelationRoleInstanceHandle>& RoleData = RelationData.RoleMap.FindOrAdd(OperatorEntity)[RoleIndex];

				const FMassRelationRoleInstanceHandle NewInstanceHandle = FMassRelationRoleInstanceHandle::Create(Role, RoleEntity, RelationEntity);

				// if objects are exclusive we need to destroy the previous instance
				if (RelationData.Traits.RoleTraits[RoleIndex].bExclusive
					&& RoleData.Num()
					&& RoleData[0] != NewInstanceHandle)
				{
					FMassRelationRoleInstanceHandle PreviousInstance = RoleData.Pop(EAllowShrinking::No);
					const FMassEntityHandle PreviousRelationEntity = PreviousInstance.GetRelationEntityHandle(EntityManager);
					InOutRelationEntitiesToDestroy.Add(PreviousRelationEntity);
				}

#if WITH_MASSENTITY_DEBUG
				const int32 ExistingIndex = RoleData.Find(NewInstanceHandle);
				ensureMsgf(ExistingIndex == INDEX_NONE, TEXT("Given relation instance handle is already present in role mapping"));
#endif // WITH_MASSENTITY_DEBUG

				RoleData.Add(NewInstanceHandle);
			}
		}

		/**
		 * Tells whether any entity of Operators takes part in more than one of the first NumOfPairs pairs.
		 * @param Operators the side being tested, either pair-indexed and at least NumOfPairs long, or a single entity broadcast across every pair
		 * @param NumOfPairs how many pairs the batch is down to, which can be fewer than Operators holds
		 *        once invalid pairs have compacted to the back
		 * @return true if at least one entity appears in two or more of those pairs
		 */
		bool HasRepeatedOperator(TConstArrayView<FMassEntityHandle> Operators, const int32 NumOfPairs)
		{
			if (Operators.Num() == 1)
			{
				return NumOfPairs > 1;
			}

			// the Splice observer runs this once per spliced entity over that entity's children, so the small case must not
			// allocate; the quadratic scan is cheaper than TSet's allocation well past any batch size we see in practice
			constexpr int32 LinearScanLimit = 16;
			if (NumOfPairs <= LinearScanLimit)
			{
				for (int32 PairIndex = 1; PairIndex < NumOfPairs; ++PairIndex)
				{
					if (Operators.Left(PairIndex).Contains(Operators[PairIndex]))
					{
						return true;
					}
				}
				return false;
			}

			TSet<FMassEntityHandle> SeenOperators;
			SeenOperators.Reserve(NumOfPairs);
			for (int32 PairIndex = 0; PairIndex < NumOfPairs; ++PairIndex)
			{
				bool bAlreadySeen = false;
				SeenOperators.Add(Operators[PairIndex], &bAlreadySeen);
				if (bAlreadySeen)
				{
					return true;
				}
			}
			return false;
		}

		/**
		 * Tells whether any (Subject, Object) pair occurs more than once among the first NumOfPairs pairs.
		 * @param Subjects the Subject side, either pair-indexed and at least NumOfPairs long, or a single entity broadcast across every pair
		 * @param Objects the Object side, under the same terms as Subjects
		 * @param NumOfPairs how many pairs the batch is down to, which can be fewer than a pair-indexed side holds
		 *        once invalid pairs have compacted to the back
		 * @return true if at least two of those pairs have both the same Subject and the same Object
		 */
		bool HasRepeatedPair(TConstArrayView<FMassEntityHandle> Subjects, TConstArrayView<FMassEntityHandle> Objects, const int32 NumOfPairs)
		{
			// with one side broadcast two pairs are the same exactly when they match on the other side
			if (Subjects.Num() == 1)
			{
				return HasRepeatedOperator(Objects, NumOfPairs);
			}
			if (Objects.Num() == 1)
			{
				return HasRepeatedOperator(Subjects, NumOfPairs);
			}

			// same reasoning as in HasRepeatedOperator
			constexpr int32 LinearScanLimit = 16;
			if (NumOfPairs <= LinearScanLimit)
			{
				for (int32 PairIndex = 1; PairIndex < NumOfPairs; ++PairIndex)
				{
					for (int32 EarlierPairIndex = 0; EarlierPairIndex < PairIndex; ++EarlierPairIndex)
					{
						if (Subjects[PairIndex] == Subjects[EarlierPairIndex] && Objects[PairIndex] == Objects[EarlierPairIndex])
						{
							return true;
						}
					}
				}
				return false;
			}

			TSet<TPair<FMassEntityHandle, FMassEntityHandle>> SeenPairs;
			SeenPairs.Reserve(NumOfPairs);
			for (int32 PairIndex = 0; PairIndex < NumOfPairs; ++PairIndex)
			{
				bool bAlreadySeen = false;
				SeenPairs.Add({ Subjects[PairIndex], Objects[PairIndex] }, &bAlreadySeen);
				if (bAlreadySeen)
				{
					return true;
				}
			}
			return false;
		}

		void AddRoleInstance(const FMassEntityManager& EntityManager, FRelationData& RelationData, const FMassEntityHandle Subject, const FMassEntityHandle Object, const FMassEntityHandle RelationEntityHandle
			, TArray<FMassEntityHandle>& InOutRelationEntitiesToDestroy)
		{
			HandleRole(EntityManager, RelationData, Subject, ERelationRole::Object, Object, RelationEntityHandle, InOutRelationEntitiesToDestroy);
			HandleRole(EntityManager, RelationData, Object, ERelationRole::Subject, Subject, RelationEntityHandle, InOutRelationEntitiesToDestroy);
		}
	}

	struct FScopedRecursiveLimit
	{
		FScopedRecursiveLimit(int32& Limit)
			: LimitRef(Limit)
		{
			++LimitRef;
			check(LimitRef < 10);
		}
		~FScopedRecursiveLimit()
		{
			--LimitRef;
		}
		int32& LimitRef;
	};

	//-----------------------------------------------------------------------------
	// FRelationData
	//-----------------------------------------------------------------------------
	FRelationData::FRelationData(const FRelationTypeTraits& InTraits)
		: Traits(InTraits)
	{
	}

	TArray<FMassEntityHandle> FRelationData::GetParticipants(const FMassEntityManager& EntityManager, const FMassEntityHandle RoleEntity, const ERelationRole QueriedRole) const
	{
		TArray<FMassEntityHandle> ReturnSubjects;
		if (const FRelationInstanceData* InstanceData = RoleMap.Find(RoleEntity))
		{
			ReturnSubjects.Reserve((*InstanceData)[QueriedRole].Num());
		}
		ForEachParticipant(EntityManager, RoleEntity, QueriedRole, [&ReturnSubjects](FMassEntityHandle Handle)
		{
			ReturnSubjects.Add(Handle);
		});
		return ReturnSubjects;
	}

	void FRelationData::ForEachParticipant(const FMassEntityManager& EntityManager, const FMassEntityHandle RoleEntity,
		const ERelationRole QueriedRole, TFunctionRef<void(FMassEntityHandle)> Callback) const
	{
		const int32 QueriedRoleIndex = static_cast<int32>(QueriedRole);

		ensureMsgf(Traits.RoleTraits[QueriedRoleIndex].RequiresExternalMapping == EExternalMappingRequired::Yes,
			TEXT("Fetching relation participants for role %s, while role traits explicitly prevent generic mapping"),
			*LexToString(QueriedRole));

		if (const FRelationInstanceData* InstanceData = RoleMap.Find(RoleEntity))
		{
			for (const FMassRelationRoleInstanceHandle RelationInstanceHandle : (*InstanceData)[QueriedRoleIndex])
			{
				const FMassEntityHandle RoleEntityHandle = RelationInstanceHandle.GetRoleEntityHandle(EntityManager);
				if (RoleEntityHandle.IsValid())
				{
					Callback(RoleEntityHandle);
				}
			}
		}
	}

	bool FRelationData::HasParticipants(const FMassEntityManager& EntityManager, const FMassEntityHandle RoleEntity,
		const ERelationRole QueriedRole) const
	{
		const int32 QueriedRoleIndex = static_cast<int32>(QueriedRole);
		if (const FRelationInstanceData* InstanceData = RoleMap.Find(RoleEntity))
		{
			for (const FMassRelationRoleInstanceHandle RelationInstanceHandle : (*InstanceData)[QueriedRoleIndex])
			{
				if (RelationInstanceHandle.GetRoleEntityHandle(EntityManager).IsValid())
				{
					return true;
				}
			}
		}
		return false;
	}

	//-----------------------------------------------------------------------------
	// FRelationManager::FHierarchyEntitiesContainer
	//-----------------------------------------------------------------------------
	void FRelationManager::FHierarchyEntitiesContainer::StoreUnique(const uint32 Depth, TArray<FMassEntityHandle>& InOutArray)
	{
		for (int32 HandleIndex = InOutArray.Num() - 1; HandleIndex >= 0; --HandleIndex)
		{
			bool bIsAlreadyInSet = false;
			ExistingElements.FindOrAdd(InOutArray[HandleIndex], &bIsAlreadyInSet);
			if (bIsAlreadyInSet)
			{
				InOutArray.RemoveAtSwap(HandleIndex);
			}
		}

		if (InOutArray.Num())
		{
			if (static_cast<uint32>(ContainerPerLevel.Num()) <= Depth)
			{
				ContainerPerLevel.AddDefaulted(Depth - ContainerPerLevel.Num() + 1);
			}
			ContainerPerLevel[Depth].Append(InOutArray);
		}
	}

	void FRelationManager::FHierarchyEntitiesContainer::StoreUnique(const uint32 Depth, const FMassEntityHandle Handle)
	{
		bool bIsAlreadyInSet = false;
		ExistingElements.FindOrAdd(Handle, &bIsAlreadyInSet);
		if (bIsAlreadyInSet == false)
		{
			if (static_cast<uint32>(ContainerPerLevel.Num()) <= Depth)
			{
				ContainerPerLevel.AddDefaulted(Depth - ContainerPerLevel.Num() + 1);
			}
			ContainerPerLevel[Depth].Add(Handle);
		}
	}

	//-----------------------------------------------------------------------------
	// FRelationManager
	//-----------------------------------------------------------------------------
	FRelationManager::FRelationManager(FMassEntityManager& InEntityManager)
		: EntityManager(InEntityManager)
		, TypeManager(InEntityManager.GetTypeManager())
	{
	}

	TArray<FMassEntityHandle> FRelationManager::CreateRelationInstances(const FTypeHandle RelationTypeHandle, TArrayView<FMassEntityHandle> Subjects, TArrayView<FMassEntityHandle> Objects)
	{
		if (!ensureMsgf(RelationTypeHandle.IsValid(), TEXT("Invalid RelationTypeHandle passed to %hs"), __FUNCTION__))
		{
			return {};
		}
		if (!ensureMsgf(Subjects.Num(), TEXT("Relation needs a valid Subjects entity"))
			|| !ensureMsgf(Objects.Num(), TEXT("Relation needs a valid Objects entity"))
			// we allow number mismatch if there's a single object or subject, then we create 1-to-many relation
			|| !testableEnsureMsgf(Objects.Num() == Subjects.Num() || Objects.Num() == 1 || Subjects.Num() == 1
				, "Relation Objects count needs to match Subjects, or one of the two needs to be a single entity to broadcast across the pairs"))
		{
			return {};
		}

		FRelationData& RelationData = GetRelationDataChecked(RelationTypeHandle);

		int32 NumOfRelations = FMath::Max(Subjects.Num(), Objects.Num());
		// the broadcast side is only ever read at [0], so the compaction and every narrowing below skip it: re-viewing one
		// entity at NumOfRelations is out of bounds. The accessors capture by reference because the other side does get narrowed
		const bool bBroadcastObjects = Objects.Num() < NumOfRelations;
		const bool bBroadcastSubjects = Subjects.Num() < NumOfRelations;
		auto ObjectAt = [&Objects, bBroadcastObjects](const int32 PairIndex) 
		{
				return Objects[bBroadcastObjects ? 0 : PairIndex]; 
		};
		auto SubjectAt = [&Subjects, bBroadcastSubjects](const int32 PairIndex)
		{
				return Subjects[bBroadcastSubjects ? 0 : PairIndex]; 
		};

		for (int32 PairIndex = 0; PairIndex < NumOfRelations; )
		{
			const FMassEntityHandle Object = ObjectAt(PairIndex);
			const FMassEntityHandle Subject = SubjectAt(PairIndex);
			bool bPairValid = true;

			if (!testableEnsureMsgf(Subject.IsValid(), "Relation needs a valid Subject entity")
				|| !testableEnsureMsgf(Object.IsValid(), "Relation needs a valid Object entity"))
			{
				bPairValid = false;
			}
			if (!testableEnsureMsgf(RelationData.Traits.bHierarchical == false || Subject != Object
				, "Hierarchical relation requires the subject and object to be different"))
			{
				bPairValid = false;
			}
			if (!testableEnsureMsgf(IsSubjectOfRelation(RelationData, Subject, Object) == false
				, "Relation between the two entities already exists"))
			{
				bPairValid = false;
			}

			if (bPairValid)
			{
				++PairIndex;
			}
			else
			{
				if (PairIndex + 1 < NumOfRelations)
				{
					if (bBroadcastObjects == false)
					{
						Swap(Objects[PairIndex], Objects[NumOfRelations - 1]);
					}
					if (bBroadcastSubjects == false)
					{
						Swap(Subjects[PairIndex], Subjects[NumOfRelations - 1]);
					}
				}
				--NumOfRelations;
			}
		}

		if (NumOfRelations == 0)
		{
			return {};
		}

		// an entity in several pairs is the operator of each, collecting one role instance per pair in the opposite role's slot.
		// run after compaction, so a repeat carried only by pairs that turned out invalid is not held against the batch
		if (NumOfRelations > 1)
		{
			// deliberately coarser than the eviction: HandleRole only maintains the RoleMap for roles with
			// RequiresExternalMapping == Yes, while bExclusive is the declared cardinality regardless
			const bool bSubjectRoleExclusive = RelationData.Traits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].bExclusive;
			const bool bObjectRoleExclusive = RelationData.Traits.RoleTraits[static_cast<int32>(ERelationRole::Object)].bExclusive;

			if (bSubjectRoleExclusive
				&& !testableEnsureMsgf(Relations::Private::HasRepeatedOperator(Objects, NumOfRelations) == false
					, "The same Object cannot take part in several pairs of one batch while the Subject role is exclusive"
						": each pair would destroy the relation created for the one before it"))
			{
				return {};
			}

			// a repeated Subject with distinct Objects is refused by an exclusive Object role and by the depth grouping only
			const bool bRejectRepeatedSubject = RelationData.Traits.ShouldGroupParticipantsByDepth();
			// rejecting every repeated Subject covers the repeated pair as well
			const bool bRejectRepeatedPair = RelationData.Traits.bHierarchical && bRejectRepeatedSubject == false;

			if (bObjectRoleExclusive || bRejectRepeatedSubject || bRejectRepeatedPair)
			{
				const bool bRepeatedSubject = Relations::Private::HasRepeatedOperator(Subjects, NumOfRelations);
				if (bObjectRoleExclusive
					&& !testableEnsureMsgf(bRepeatedSubject == false
						, "The same Subject cannot take part in several pairs of one batch while the Object role is exclusive"
							": each pair would destroy the relation created for the one before it"))
				{
					return {};
				}
				// batch-local only: sequential calls regroup the Subject instead of keeping the first depth
				if (bRejectRepeatedSubject
					&& !testableEnsureMsgf(bRepeatedSubject == false
						, "The same Subject cannot take part in several pairs of one depth-grouped hierarchical relation batch"
							": the grouping keeps the first depth it is given per entity"))
				{
					return {};
				}
				// the per-pair check above sees only relations recorded by earlier calls, not the first occurrence within the batch
				if (bRejectRepeatedPair && bRepeatedSubject
					&& !testableEnsureMsgf(Relations::Private::HasRepeatedPair(Subjects, Objects, NumOfRelations) == false
						, "The same Subject and Object pair cannot be listed twice in one batch of a hierarchical relation"
							": every occurrence would become a relation instance of its own"))
				{
					return {};
				}
			}
		}

		// some pairs have been removed, we need to update the views and pretend the invalid pairs were never there
		if (bBroadcastObjects == false && NumOfRelations != Objects.Num())
		{
			Objects = MakeArrayView(&Objects[0], NumOfRelations);
		}
		if (bBroadcastSubjects == false && NumOfRelations != Subjects.Num())
		{
			Subjects = MakeArrayView(&Subjects[0], NumOfRelations);
		}

		FEntityBuilder EntityBuilder(EntityManager);
		FMassRelationFragment& RelationFragment = EntityBuilder.Add_GetRef<FMassRelationFragment>();
		TNotNull<const UScriptStruct*> RelationTypeTag = RelationTypeHandle.GetScriptStruct();
		EntityBuilder.Add(RelationTypeTag);

		TSharedRef<UE::Mass::ObserverManager::FObserverLock> ObserversLock = EntityManager.GetOrMakeObserversLock();

		TArray<FMassEntityHandle> CreatedRelationEntities;
		TArray<FMassEntityHandle> RelationEntitiesToDestroy;

		for (int32 PairIndex = 0; PairIndex < NumOfRelations; ++PairIndex)
		{
			const FMassEntityHandle Object = ObjectAt(PairIndex);
			const FMassEntityHandle Subject = SubjectAt(PairIndex);

			RelationFragment.Subject = Subject;
			RelationFragment.Object = Object;

			const FMassEntityHandle RelationEntityHandle = EntityBuilder.CommitAndReprepare();
			if (!testableEnsureMsgf(RelationEntityHandle.IsValid()
				, "EntityBuilder failed to create a valid entity handle and is now latched in the Invalid state, "
					"so no subsequent relation pair can succeed either"))
			{
				break;
			}
			CreatedRelationEntities.Add(RelationEntityHandle);

			Relations::Private::AddRoleInstance(EntityManager, RelationData, Subject, Object, RelationEntityHandle, RelationEntitiesToDestroy);
		}

		if (RelationEntitiesToDestroy.Num())
		{
			EntityManager.Defer().DestroyEntities(MoveTemp(RelationEntitiesToDestroy));
		}

		if (CreatedRelationEntities.Num() == 0)
		{
			return {};
		}
		// commits succeed in pair order, so on an early break we narrow to the pairs that did get a
		// relation entity, keeping the element-adding and grouping below in sync
		if (CreatedRelationEntities.Num() != NumOfRelations)
		{
			NumOfRelations = CreatedRelationEntities.Num();
			if (bBroadcastObjects == false)
			{
				Objects = MakeArrayView(&Objects[0], NumOfRelations);
			}
			if (bBroadcastSubjects == false)
			{
				Subjects = MakeArrayView(&Subjects[0], NumOfRelations);
			}
		}

		TNotNull<const UScriptStruct*> SubjectElement = RelationData.Traits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].Element
			? TNotNull<const UScriptStruct*>(RelationData.Traits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].Element)
			: RelationTypeTag;
		TNotNull<const UScriptStruct*> ObjectElement = RelationData.Traits.RoleTraits[static_cast<int32>(ERelationRole::Object)].Element
			? TNotNull<const UScriptStruct*>(RelationData.Traits.RoleTraits[static_cast<int32>(ERelationRole::Object)].Element)
			: RelationTypeTag;

		if (EntityManager.RequiresDeferredCommands())
		{
			TUniquePtr<FMassCommandAddElement> ElementAddingCommand = MakeUnique<FMassCommandAddElement>(SubjectElement);

			ElementAddingCommand->Add(Subjects);

			if (ObjectElement != SubjectElement)
			{
				EntityManager.Defer().PushUniqueCommand(MoveTemp(ElementAddingCommand));
				ElementAddingCommand = MakeUnique<FMassCommandAddElement>(ObjectElement);
			}

			ElementAddingCommand->Add(Objects);

			EntityManager.Defer().PushUniqueCommand(MoveTemp(ElementAddingCommand));
		}
		else
		{
			EntityManager.BatchAddElementToEntities(Objects, ObjectElement);
			EntityManager.BatchAddElementToEntities(Subjects, SubjectElement);
		}

		if (RelationData.Traits.ShouldGroupParticipantsByDepth())
		{
			FHierarchyEntitiesContainer SubSubjects;
			uint32 MinDepth = static_cast<uint32>(-1);

			for (int32 PairIndex = 0; PairIndex < NumOfRelations; ++PairIndex)
			{
				const FMassEntityHandle Object = ObjectAt(PairIndex);
				const FMassEntityHandle Subject = SubjectAt(PairIndex);

				FArchetypeGroupHandle ObjectsGroup = EntityManager.GetGroupForEntity(Object, RelationData.Traits.RegisteredGroupType);
				if (ObjectsGroup.IsValid() == false)
				{
					ObjectsGroup = FArchetypeGroupHandle(RelationData.Traits.RegisteredGroupType, 0);
				}

				const uint32 StartingDepth = ObjectsGroup.GetGroupID();
				MinDepth = FMath::Min(StartingDepth, MinDepth);

				SubSubjects.StoreUnique(StartingDepth, Object);
				SubSubjects.StoreUnique(StartingDepth + 1, Subject);

				GatherHierarchy(RelationData, Subject, SubSubjects, StartingDepth + 2);
			}

			if (EntityManager.RequiresDeferredCommands())
			{
				// StartingDepth above comes from GetGroupForEntity, which cannot see groupings still pending in a command buffer,
				// so relating C under B right after B was related under A in this window files C one level too shallow.
				for (uint32 Depth = MinDepth; Depth < SubSubjects.Num(); ++Depth)
				{
					FArchetypeGroupHandle GroupHandle(RelationData.Traits.RegisteredGroupType, Depth);

					EntityManager.Defer().PushCommand<UE::Mass::Command::FGroupEntities>(GroupHandle, MoveTemp(SubSubjects[Depth]));
				}
			}
			else
			{
				for (uint32 Depth = MinDepth; Depth < SubSubjects.Num(); ++Depth)
				{
					FArchetypeGroupHandle GroupHandle(RelationData.Traits.RegisteredGroupType, Depth);

					TArray<FMassArchetypeEntityCollection> CollectionsAtLevel;
					UE::Mass::Utils::CreateEntityCollections(EntityManager, SubSubjects[Depth]
						, FMassArchetypeEntityCollection::EDuplicatesHandling::FoldDuplicates
						, CollectionsAtLevel);

					EntityManager.BatchGroupEntities(GroupHandle, CollectionsAtLevel);
				}
			}
		}

		return CreatedRelationEntities;
	}

	bool FRelationManager::DestroyRelationInstance(const FTypeHandle RelationTypeHandle, const FMassEntityHandle Subject, const FMassEntityHandle Object)
	{
		const FRelationData& RelationData = GetRelationDataChecked(RelationTypeHandle);
		ensure(RelationData.Traits.RoleTraits[0].RequiresExternalMapping != EExternalMappingRequired::No
			|| RelationData.Traits.RoleTraits[1].RequiresExternalMapping != EExternalMappingRequired::No);

		if (const FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(Subject))
		{
			for (const FMassRelationRoleInstanceHandle RelationInstanceHandle : (*InstanceData)[static_cast<uint32>(ERelationRole::Object)])
			{
				if (RelationInstanceHandle.GetRoleEntityIndex() == Object.Index)
				{
					const FMassEntityHandle RelationEntityHandle = RelationInstanceHandle.GetRelationEntityHandle(EntityManager);
					if (RelationEntityHandle.IsValid())
					{
						EntityManager.DestroyEntity(RelationEntityHandle);
						return true;
					}
				}
			}
		}
		return false;
	}

	bool FRelationManager::DestroyRelationInstance(const FMassRelationRoleInstanceHandle RelationHandle) const
	{
		const FMassEntityHandle RelationEntityHandle = RelationHandle.GetRelationEntityHandle(EntityManager);
		if (RelationEntityHandle.IsValid())
		{
			EntityManager.DestroyEntity(RelationEntityHandle);
			return true;
		}
		return false;
	}

	TArray<FMassEntityHandle> FRelationManager::GetRelationSubjects(const FRelationData& RelationData, const FMassEntityHandle ObjectEntity) const
	{
		return RelationData.GetParticipants(EntityManager, ObjectEntity, ERelationRole::Subject);
	}

	TArray<FMassEntityHandle> FRelationManager::GetRelationObjects(const FRelationData& RelationData, const FMassEntityHandle SubjectEntity) const
	{
		return RelationData.GetParticipants(EntityManager, SubjectEntity, ERelationRole::Object);
	}

	void FRelationManager::ForEachRelationSubject(const FTypeHandle RelationTypeHandle, const FMassEntityHandle ObjectEntity,
		TFunctionRef<void(FMassEntityHandle)> Callback) const
	{
		const FRelationData& RelationData = GetRelationDataChecked(RelationTypeHandle);
		RelationData.ForEachParticipant(EntityManager, ObjectEntity, ERelationRole::Subject, Callback);
	}

	void FRelationManager::ForEachRelationObject(const FTypeHandle RelationTypeHandle, const FMassEntityHandle SubjectEntity,
		TFunctionRef<void(FMassEntityHandle)> Callback) const
	{
		const FRelationData& RelationData = GetRelationDataChecked(RelationTypeHandle);
		RelationData.ForEachParticipant(EntityManager, SubjectEntity, ERelationRole::Object, Callback);
	}

	bool FRelationManager::HasRelationSubjects(const FTypeHandle RelationTypeHandle, const FMassEntityHandle ObjectEntity) const
	{
		const FRelationData& RelationData = GetRelationDataChecked(RelationTypeHandle);
		return RelationData.HasParticipants(EntityManager, ObjectEntity, ERelationRole::Subject);
	}

	bool FRelationManager::HasRelationObjects(const FTypeHandle RelationTypeHandle, const FMassEntityHandle SubjectEntity) const
	{
		const FRelationData& RelationData = GetRelationDataChecked(RelationTypeHandle);
		return RelationData.HasParticipants(EntityManager, SubjectEntity, ERelationRole::Object);
	}

	void FRelationManager::GatherHierarchy(const FRelationData& RelationData, const FMassEntityHandle SubjectHandle, FHierarchyEntitiesContainer& SubSubjects, const uint32 Depth) const
	{
		// getting subject's subjects
		TArray<FMassEntityHandle> LocalSubjects = GetRelationSubjects(RelationData, SubjectHandle);

		if (LocalSubjects.Num() > 0)
		{
			// this call will store the handles in LocalSubjects, but only the ones that have not been
			// stored earlier. This prevents the function getting stuck due to cycles.
			SubSubjects.StoreUnique(Depth, LocalSubjects);
			for (const FMassEntityHandle& SubSubjectHandle : LocalSubjects)
			{
				GatherHierarchy(RelationData, SubSubjectHandle, SubSubjects, Depth + 1);
			}
		}
	}

	void FRelationManager::GetRelationEntities(TConstArrayView<FMassRelationRoleInstanceHandle> RelationEntitiesContainer, TArray<FMassEntityHandle>& InOutEntityHandles) const
	{
		// with slack, since callers append to or reuse one array across a loop
		InOutEntityHandles.ReserveWithSlack(RelationEntitiesContainer.Num() + InOutEntityHandles.Num());
		for (const FMassRelationRoleInstanceHandle& Handle : RelationEntitiesContainer)
		{
			InOutEntityHandles.Add(Handle.GetRelationEntityHandle(EntityManager));
		}
	}

	TArray<FMassEntityHandle> FRelationManager::GetRelationEntities(TConstArrayView<FMassRelationRoleInstanceHandle> RelationEntitiesContainer) const
	{
		TArray<FMassEntityHandle> EntityHandles;
		EntityHandles.Reserve(RelationEntitiesContainer.Num());
		GetRelationEntities(RelationEntitiesContainer, EntityHandles);
		return EntityHandles;
	}

	void FRelationManager::GetRoleEntities(TConstArrayView<FMassRelationRoleInstanceHandle> RelationEntitiesContainer, TArray<FMassEntityHandle>& InOutEntityHandles) const
	{
		// with slack, since callers reuse one array across a loop
		InOutEntityHandles.ReserveWithSlack(RelationEntitiesContainer.Num() + InOutEntityHandles.Num());
		for (const FMassRelationRoleInstanceHandle& Handle : RelationEntitiesContainer)
		{
			InOutEntityHandles.Add(Handle.GetRoleEntityHandle(EntityManager));
		}
	}

	TArray<FMassEntityHandle> FRelationManager::GetRoleEntities(TConstArrayView<FMassRelationRoleInstanceHandle> RelationEntitiesContainer) const
	{
		TArray<FMassEntityHandle> EntityHandles;
		EntityHandles.Reserve(RelationEntitiesContainer.Num());
		GetRoleEntities(RelationEntitiesContainer, EntityHandles);
		return EntityHandles;
	}

	FRelationData& FRelationManager::CreateRelationData(const FTypeHandle RelationTypeHandle)
	{
		FRelationData* RelationData = RelationsDataMap.Find(RelationTypeHandle);
		if (ensureMsgf(RelationData == nullptr
			, TEXT("%hs: relation of type %s already registered"), __FUNCTION__, *RelationTypeHandle.GetFName().ToString()))
		{
			FRelationTypeTraits Traits = TypeManager.GetRelationTypeChecked(RelationTypeHandle);

			// @todo we should check every role's traits and see if RequiresExternalMapping == EExternalMappingRequired::No,
			// and if so, make sure all the other required bits are provided (like "other role getter").

			RelationData = &RelationsDataMap.Add(RelationTypeHandle, Traits);
		}

		return *RelationData;
	}

	bool FRelationManager::IsSubjectOfRelation(const FTypeHandle RelationTypeHandle, const FMassEntityHandle Subject, const FMassEntityHandle Object) const
	{
		check(RelationTypeHandle.IsValid());
		if (const FRelationData* RelationData = GetRelationData(RelationTypeHandle))
		{
			return IsSubjectOfRelation(*RelationData, Subject, Object);
		}
		return false;
	}

	bool FRelationManager::IsSubjectOfRelation(const FRelationData& RelationData, const FMassEntityHandle Subject, const FMassEntityHandle Object) const
	{
		SCOPE_CYCLE_COUNTER(STAT_Mass_IsSubject);

		if (Subject != Object
			&& Subject.IsValid()
			&& Object.IsValid())
		{
			if (const FRelationData::FRelationInstanceData* SubjectData = RelationData.RoleMap.Find(Subject))
			{
				for (const FMassRelationRoleInstanceHandle& RelationInstanceHandle : (*SubjectData)[static_cast<int32>(ERelationRole::Object)])
				{
					if (RelationInstanceHandle.GetRoleEntityHandle(EntityManager) == Object)
					{
						return true;
					}
				}
			}
		}

		return false;
	}

	bool FRelationManager::IsSubjectOfRelationRecursive(const FTypeHandle RelationTypeHandle, const FMassEntityHandle Subject, const FMassEntityHandle Object) const
	{
		check(RelationTypeHandle.IsValid());
		if (const FRelationData* RelationData = GetRelationData(RelationTypeHandle))
		{
			return IsSubjectOfRelationRecursive(*RelationData, Subject, Object);
		}
		return false;
	}

	bool FRelationManager::IsSubjectOfRelationRecursive(const FRelationData& RelationData, const FMassEntityHandle Subject, const FMassEntityHandle Object) const
	{
		// @todo the function can be optimized based on information whether Subject or Object is exclusive. If both are, it can be optimized even further.
		// for now naive implementation
		SCOPE_CYCLE_COUNTER(STAT_Mass_IsSubjectRecursive);

		if (Subject != Object
			&& Subject.IsValid()
			&& Object.IsValid())
		{
			TArray<FMassEntityHandle> Subjects;
			TArray<FMassEntityHandle> Objects;
			Subjects.Add(Subject);

			constexpr int32 IterationsLimit = 64;
			for (int32 SubjectIndex = 0; SubjectIndex < Subjects.Num() && ensure(SubjectIndex < IterationsLimit); ++SubjectIndex)
			{
				if (const FRelationData::FRelationInstanceData* SubjectData = RelationData.RoleMap.Find(Subjects[SubjectIndex]))
				{
					GetRoleEntities((*SubjectData)[static_cast<int32>(ERelationRole::Object)], Objects);

					if (Objects.Find(Object) != INDEX_NONE)
					{
						return true;
					}

					for (const FMassEntityHandle& ObjectHandle : Objects)
					{
						Subjects.AddUnique(ObjectHandle);
					}
					Objects.Reset();
				}
			}
		}

		return false;
	}

	void FRelationManager::OnRelationTypeRegistered(const FTypeHandle InRegisteredTypeHandle, const FRelationTypeTraits& RelationTypeTraits)
	{
		FRelationData& RelationData = CreateRelationData(InRegisteredTypeHandle);
		ensureMsgf(RelationData.Traits.ShouldGroupParticipantsByDepth() == false || RelationData.Traits.RegisteredGroupType.IsValid()
			, TEXT("Relationships grouping their participants by hierarchy depth need a valid registered group type. Failed by relationship %s")
			, *RelationData.Traits.GetFName().ToString());

		TArray<TSubclassOf<UMassRelationObserver>> ObserversToCreate =
		{
			RelationTypeTraits.RelationEntityCreationObserverClass.Get()
			, RelationTypeTraits.RelationEntityDestructionObserverClass.Get()
			, UMassRelationEntityGuardDog::StaticClass()
		};

		if (RelationTypeTraits.SubjectEntityDestructionObserverClass.Get() == UMassRelationRoleDestruction::StaticClass()
			&& RelationTypeTraits.ObjectEntityDestructionObserverClass.Get() == UMassRelationRoleDestruction::StaticClass())
		{
			UMassRelationRoleDestruction::AddObserverInstances(EntityManager.GetObserverManager(), InRegisteredTypeHandle, RelationData.Traits);
		}
		else
		{
			ObserversToCreate.Add(RelationTypeTraits.SubjectEntityDestructionObserverClass.Get());
			ObserversToCreate.Add(RelationTypeTraits.ObjectEntityDestructionObserverClass.Get());
		}

		for (const TSubclassOf<UMassRelationObserver>& ObserverClass : ObserversToCreate)
		{
			if (ObserverClass)
			{
				UMassRelationObserver* ObserverProcessor = NewObject<UMassRelationObserver>(EntityManager.GetOwner(), ObserverClass);
				if (ObserverProcessor->ConfigureRelationObserver(InRegisteredTypeHandle, RelationData.Traits))
				{
					EntityManager.GetObserverManager().AddObserverInstance(ObserverProcessor);
				}
			}
		}
	}
} // namespace UE::Mass

#undef WITH_RELATIONSHIP_VALIDATION
