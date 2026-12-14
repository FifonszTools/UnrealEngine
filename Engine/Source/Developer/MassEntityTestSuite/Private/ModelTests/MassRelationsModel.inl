// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Mass/EntityManager.h"
#include "Mass/EntityRelations.h"
#include "Mass/RelationManager.h"
#include "Math/RandomStream.h"

//-----------------------------------------------------------------------------
// Model-based test of relations as the relation manager presents them right after each flush of deferred commands.
// FRelationsModel states, per relation type, which subject is related to which object.
// FRelationsDriver applies a seeded random sequence of entity creation and destruction, relation creation and relation removal
// to a real entity manager and to the model, flushes the deferred commands after every operation,
// and reports the first step after which the two disagree.
//
// The rules the model states:
// - a relation instance binds one subject to one object, and lasts until it is destroyed, evicted, or one of the two is destroyed
// - where a role is exclusive, creating a relation evicts the relation the other participant had with an entity in that role
// - destroying a participant ends its relations, and destroys the participants on the other side where its role's policy is Destroy
// - every way of ending a relation destroys its relation entity, and nothing else destroys or keeps one
// - the participant queries answer from the relations that exist, the recursive one from chains of them,
//   and never for an entity and itself
// - the role map holds an entry per participant of a relation that exists, and nothing else
// - a participant of a relation has the relation's tag, an entity that has never been one lacks it
//
// Not covered: what a reader sees between an operation and the flush that follows it, operations issued while processing
// or through deferred commands, observer locks, an entity in more than one pair of a batch, broadcast batches, invalid pairs,
// relating a pair that is related already, a subject related to itself, cycles in a hierarchical relation,
// hierarchies deeper than the flush iteration budget lets one destruction cascade through, the Splice and Custom policies,
// role elements, roles without external mapping, archetype groups of hierarchical relations, removal of the relation tag,
// the relation tag of an entity whose relations have all ended,
// lookups through the handle of a destroyed entity, a role map entry left for an entity index that has been reused since.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::RelationsModel
{

using namespace UE::Mass;
using namespace UE::Mass::Relations;

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 500;
/** The driver keeps one bit per live entity in a 32 bit mask. */
constexpr int32 MaxLiveEntities = 32;
constexpr int32 MaxBatchSize = 4;
/**
 * The longest chain of hierarchical relations the driver builds, in relations.
 * FMassEntityManager::FlushCommands runs at most 5 iterations, and destroying the root of a chain takes one per relation.
 * One more runs the commands the last subject's destruction leaves: its relation entities of the other types,
 * and its hierarchical one again where its CleanUp observer ran before that relation entity was destroyed.
 * 3 keeps one iteration spare.
 */
constexpr int32 MaxHierarchyDepth = 3;

enum class ERelationKind : uint8
{
	/** Any number of subjects per object and objects per subject. */
	Links,
	/** One object per subject, destroying the object destroys its subjects, hierarchical. */
	ChildOf,
	/** One object per subject and one subject per object. */
	Pairing,
	MAX
};
constexpr int32 NumRelationKinds = static_cast<int32>(ERelationKind::MAX);

/** The ways the driver destroys a relation it knows to exist. */
enum class EDestroyRelationWay : uint8
{
	ByPair,
	ByRoleInstanceHandle,
	ByRelationEntity,
	MAX
};

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range destroys the relation of any pair.
 * With fewer than two live entities every roll creates, and at MaxLiveEntities a roll in the Create band destroys one entity.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreate = 14;
constexpr int32 StepRollEndDestroyOne = 19;
constexpr int32 StepRollEndDestroyBatch = 23;
constexpr int32 StepRollEndRelateOne = 55;
constexpr int32 StepRollEndRelateBatch = 70;
constexpr int32 StepRollEndDestroyRelation = 90;

struct FRelationKindTraits
{
	const TCHAR* Name;
	bool bOneObjectPerSubject;
	bool bOneSubjectPerObject;
	bool bDestroyingObjectDestroysSubjects;
	bool bHierarchical;
};
constexpr FRelationKindTraits RelationKindTraits[NumRelationKinds] = {
	{ TEXT("Links"), false, false, false, false },
	{ TEXT("ChildOf"), true, false, true, true },
	{ TEXT("Pairing"), true, true, false, false },
};

static const FRelationKindTraits& GetTraits(const ERelationKind Kind)
{
	return RelationKindTraits[static_cast<int32>(Kind)];
}

/** The relation types outlive every entity manager they are registered with, since a registered type has to survive garbage collection. */
static TNotNull<UScriptStruct*> GetRelationTagType(const ERelationKind Kind)
{
	static UScriptStruct* Types[NumRelationKinds] = {};
	UScriptStruct*& Type = Types[static_cast<int32>(Kind)];
	if (Type == nullptr)
	{
		Type = NewObject<UScriptStruct>(GetTransientPackageAsObject(), FName(*FString::Printf(TEXT("MassRelationsModel_%s"), GetTraits(Kind).Name))
			, RF_Public);
		Type->SetSuperStruct(FMassRelation::StaticStruct());
		Type->StaticLink(/*bRelinkExistingProperties=*/true);
		Type->AddToRoot();
	}
	return Type;
}

struct FRelationTypeHandles
{
	FTypeHandle Handles[NumRelationKinds];

	FTypeHandle operator[](const ERelationKind Kind) const
	{
		return Handles[static_cast<int32>(Kind)];
	}
};

/** To be called once per entity manager. */
static FRelationTypeHandles RegisterRelationTypes(FMassEntityManager& EntityManager)
{
	FRelationTypeHandles TypeHandles;
	for (int32 KindIndex = 0; KindIndex < NumRelationKinds; ++KindIndex)
	{
		const FRelationKindTraits& KindTraits = RelationKindTraits[KindIndex];
		FRelationTypeTraits Traits(GetRelationTagType(static_cast<ERelationKind>(KindIndex)));
		FRoleTraits& SubjectTraits = Traits.RoleTraits[static_cast<int32>(ERelationRole::Subject)];
		FRoleTraits& ObjectTraits = Traits.RoleTraits[static_cast<int32>(ERelationRole::Object)];
		SubjectTraits.bExclusive = KindTraits.bOneSubjectPerObject;
		SubjectTraits.DestructionPolicy = ERemovalPolicy::CleanUp;
		ObjectTraits.bExclusive = KindTraits.bOneObjectPerSubject;
		ObjectTraits.DestructionPolicy = KindTraits.bDestroyingObjectDestroysSubjects ? ERemovalPolicy::Destroy : ERemovalPolicy::CleanUp;
		Traits.bHierarchical = KindTraits.bHierarchical;
		TypeHandles.Handles[KindIndex] = EntityManager.GetTypeManager().RegisterType(MoveTemp(Traits));
	}
	return TypeHandles;
}

enum class ERelationsModelVariant : uint8
{
	Reference,
	/** Known-bad: creating a relation evicts nothing. */
	ExclusiveRoleKeepsPrevious,
	/** Known-bad: a subject of a Links relation has one object. */
	LinksEvict,
	/** Known-bad: destroying an object never destroys its subjects. */
	NoDestroyCascade,
	/** Known-bad: destroying a ChildOf subject destroys its object. */
	DestroyCascadesFromSubject,
	/** Known-bad: the relations of a destroyed participant stay. */
	ParticipantDestructionKeepsRelations,
	/** Known-bad: the recursive query answers for directly related entities only. */
	RecursiveIsDirectOnly,
	MAX
};

struct FKnownBadVariant
{
	ERelationsModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ERelationsModelVariant::ExclusiveRoleKeepsPrevious, TEXT("evicting nothing"), TEXT("GetRelation") },
	{ ERelationsModelVariant::LinksEvict, TEXT("evicting Links relations"), TEXT("of an ended relation is still valid") },
	{ ERelationsModelVariant::NoDestroyCascade, TEXT("without the Destroy policy"), TEXT("live entity") },
	{ ERelationsModelVariant::DestroyCascadesFromSubject, TEXT("destroying the object of a destroyed subject")
		, TEXT("expected it to be destroyed") },
	{ ERelationsModelVariant::ParticipantDestructionKeepsRelations, TEXT("keeping the relations of a destroyed participant")
		, TEXT("is not active or names other participants") },
	{ ERelationsModelVariant::RecursiveIsDirectOnly, TEXT("answering the recursive query for direct relations only")
		, TEXT("expected IsSubjectOfRelationRecursive") },
};
constexpr bool AreKnownBadVariantsInEnumOrder()
{
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(KnownBadVariants); ++Index)
	{
		if (static_cast<int32>(KnownBadVariants[Index].Variant) != Index + 1)
		{
			return false;
		}
	}
	return true;
}
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(ERelationsModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FRelationsModel
{
	struct FRelation
	{
		FMassEntityHandle Subject;
		FMassEntityHandle Object;
		FMassEntityHandle RelationEntity;
	};

	/** What the generated sequence exercised. */
	struct FCoverage
	{
		/** Relations evicted because their subject got another object. */
		int32 NumRelationsEvictedBySubject = 0;
		/** Relations evicted because their object got another subject. */
		int32 NumRelationsEvictedByObject = 0;
		/** Links relations created for a subject that had an object. */
		int32 NumLinksAddedToSubjectWithObject = 0;
		/** Entities destroyed because an entity they were a subject of was. */
		int32 NumCascadeDestroyedEntities = 0;
		/** Destroyed ChildOf subjects whose object the same request did not destroy. */
		int32 NumChildOfSubjectsDestroyedAlone = 0;
		int32 NumRelationsEndedByParticipantDestruction = 0;
		int32 NumRelationsDestroyedByPair = 0;
		int32 NumRelationsDestroyedByRoleInstanceHandle = 0;
		int32 NumRelationsDestroyedByRelationEntity = 0;
		/** Relations created by CreateRelationInstances calls that were given two pairs or more. */
		int32 NumRelationsCreatedInBatchesOfSeveral = 0;
		/** Relations whose two participants one destroy request named. */
		int32 NumRelationsWithBothParticipantsDestroyedTogether = 0;
		/** Steps after which some entity reached another through a chain of relations without being directly related to it. */
		int32 NumStepsWithIndirectlyRelatedEntities = 0;
	};

	TSet<FMassEntityHandle> Entities;
	TArray<FRelation> Relations[NumRelationKinds];
	/** The entities that have been a participant of a relation of each kind, destroyed ones included. */
	TSet<FMassEntityHandle> EverRelated[NumRelationKinds];
	/** The relation entities of the relations the last operation ended. */
	TArray<FMassEntityHandle> EndedRelationEntities;
	/** The entities the last operation destroyed. */
	TArray<FMassEntityHandle> DestroyedEntities;
	FCoverage Coverage;
	const ERelationsModelVariant Variant = ERelationsModelVariant::Reference;

	explicit FRelationsModel(const ERelationsModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	void BeginOperation()
	{
		EndedRelationEntities.Reset();
		DestroyedEntities.Reset();
	}

	int32 NumRelations() const
	{
		int32 Num = 0;
		for (const TArray<FRelation>& KindRelations : Relations)
		{
			Num += KindRelations.Num();
		}
		return Num;
	}

	int32 FindRelation(const ERelationKind Kind, const FMassEntityHandle Subject, const FMassEntityHandle Object) const
	{
		return Relations[static_cast<int32>(Kind)].IndexOfByPredicate([Subject, Object](const FRelation& Relation)
			{
				return Relation.Subject == Subject && Relation.Object == Object;
			});
	}

	/** @return the number of relations between Entity and the top of the chain of objects above it. */
	int32 GetDepth(const ERelationKind Kind, FMassEntityHandle Entity) const
	{
		int32 Depth = 0;
		for (int32 RelationIndex = 0; RelationIndex < Relations[static_cast<int32>(Kind)].Num(); ++RelationIndex)
		{
			const FRelation& Relation = Relations[static_cast<int32>(Kind)][RelationIndex];
			if (Relation.Subject == Entity)
			{
				++Depth;
				check(Depth <= MaxLiveEntities);
				Entity = Relation.Object;
				// restarts the search for the new entity's object
				RelationIndex = -1;
			}
		}
		return Depth;
	}

	/** @return the number of relations in the longest chain of subjects below Entity. */
	int32 GetHeight(const ERelationKind Kind, const FMassEntityHandle Entity) const
	{
		int32 Height = 0;
		for (const FRelation& Relation : Relations[static_cast<int32>(Kind)])
		{
			if (Relation.Object == Entity)
			{
				Height = FMath::Max(Height, 1 + GetHeight(Kind, Relation.Subject));
			}
		}
		return Height;
	}

	/** @return whether the driver may ask for this relation: the model does not say what the relation manager does with the rest. */
	bool CanRelate(const ERelationKind Kind, const FMassEntityHandle Subject, const FMassEntityHandle Object) const
	{
		if (Subject == Object || FindRelation(Kind, Subject, Object) != INDEX_NONE)
		{
			return false;
		}
		if (GetTraits(Kind).bHierarchical)
		{
			// one object per subject, so Object is below Subject exactly when the chain above Object passes through Subject
			FMassEntityHandle Ancestor = Object;
			int32 NumAncestors = 0;
			for (int32 RelationIndex = 0; RelationIndex < Relations[static_cast<int32>(Kind)].Num(); ++RelationIndex)
			{
				const FRelation& Relation = Relations[static_cast<int32>(Kind)][RelationIndex];
				if (Relation.Subject == Ancestor)
				{
					if (Relation.Object == Subject)
					{
						return false;
					}
					Ancestor = Relation.Object;
					++NumAncestors;
					check(NumAncestors <= MaxLiveEntities);
					RelationIndex = -1;
				}
			}
			return GetDepth(Kind, Object) + 1 + GetHeight(Kind, Subject) <= MaxHierarchyDepth;
		}
		return true;
	}

	void Relate(const ERelationKind Kind, const FMassEntityHandle Subject, const FMassEntityHandle Object)
	{
		TArray<FRelation>& KindRelations = Relations[static_cast<int32>(Kind)];
		const bool bSubjectHasObject = KindRelations.ContainsByPredicate([Subject](const FRelation& Relation)
			{
				return Relation.Subject == Subject;
			});
		Coverage.NumLinksAddedToSubjectWithObject += (Kind == ERelationKind::Links && bSubjectHasObject) ? 1 : 0;

		const bool bOneObjectPerSubject = GetTraits(Kind).bOneObjectPerSubject
			|| (Variant == ERelationsModelVariant::LinksEvict && Kind == ERelationKind::Links);
		const bool bOneSubjectPerObject = GetTraits(Kind).bOneSubjectPerObject;
		for (int32 RelationIndex = KindRelations.Num() - 1; RelationIndex >= 0; --RelationIndex)
		{
			const FRelation& Relation = KindRelations[RelationIndex];
			const bool bSameSubject = Relation.Subject == Subject;
			const bool bSameObject = Relation.Object == Object;
			if ((bOneObjectPerSubject && bSameSubject) || (bOneSubjectPerObject && bSameObject))
			{
				Coverage.NumRelationsEvictedBySubject += (GetTraits(Kind).bOneObjectPerSubject && bSameSubject) ? 1 : 0;
				Coverage.NumRelationsEvictedByObject += (bOneSubjectPerObject && bSameObject) ? 1 : 0;
				if (Variant != ERelationsModelVariant::ExclusiveRoleKeepsPrevious)
				{
					EndedRelationEntities.Add(Relation.RelationEntity);
					KindRelations.RemoveAt(RelationIndex);
				}
			}
		}
		KindRelations.Add({ Subject, Object, FMassEntityHandle() });
		EverRelated[static_cast<int32>(Kind)].Add(Subject);
		EverRelated[static_cast<int32>(Kind)].Add(Object);
	}

	void SetRelationEntity(const ERelationKind Kind, const FMassEntityHandle Subject, const FMassEntityHandle Object
		, const FMassEntityHandle RelationEntity)
	{
		Relations[static_cast<int32>(Kind)][FindRelation(Kind, Subject, Object)].RelationEntity = RelationEntity;
	}

	void DestroyRelation(const ERelationKind Kind, const int32 RelationIndex)
	{
		EndedRelationEntities.Add(Relations[static_cast<int32>(Kind)][RelationIndex].RelationEntity);
		Relations[static_cast<int32>(Kind)].RemoveAt(RelationIndex);
	}

	void DestroyEntities(const TConstArrayView<FMassEntityHandle> Requested)
	{
		for (const TArray<FRelation>& KindRelations : Relations)
		{
			for (const FRelation& Relation : KindRelations)
			{
				Coverage.NumRelationsWithBothParticipantsDestroyedTogether
					+= (Requested.Contains(Relation.Subject) && Requested.Contains(Relation.Object)) ? 1 : 0;
			}
		}

		// the objects of destroyed ChildOf subjects that nothing had asked to destroy by the time the subject was
		TArray<FMassEntityHandle> ObjectsOfDestroyedSubjects;
		TArray<FMassEntityHandle> Pending(Requested);
		while (Pending.Num() > 0)
		{
			const FMassEntityHandle Entity = Pending.Pop(EAllowShrinking::No);
			if (Entities.Remove(Entity) == 0)
			{
				continue;
			}
			DestroyedEntities.Add(Entity);
			Coverage.NumCascadeDestroyedEntities += Requested.Contains(Entity) ? 0 : 1;

			for (int32 KindIndex = 0; KindIndex < NumRelationKinds; ++KindIndex)
			{
				TArray<FRelation>& KindRelations = Relations[KindIndex];
				for (int32 RelationIndex = KindRelations.Num() - 1; RelationIndex >= 0; --RelationIndex)
				{
					const FRelation Relation = KindRelations[RelationIndex];
					if (Relation.Subject != Entity && Relation.Object != Entity)
					{
						continue;
					}
					if (Relation.Object == Entity)
					{
						if (RelationKindTraits[KindIndex].bDestroyingObjectDestroysSubjects && Variant != ERelationsModelVariant::NoDestroyCascade)
						{
							Pending.Add(Relation.Subject);
						}
					}
					else if (KindIndex == static_cast<int32>(ERelationKind::ChildOf) && Entities.Contains(Relation.Object)
						&& !Pending.Contains(Relation.Object))
					{
						ObjectsOfDestroyedSubjects.Add(Relation.Object);
						if (Variant == ERelationsModelVariant::DestroyCascadesFromSubject)
						{
							Pending.Add(Relation.Object);
						}
					}
					++Coverage.NumRelationsEndedByParticipantDestruction;
					if (Variant != ERelationsModelVariant::ParticipantDestructionKeepsRelations)
					{
						EndedRelationEntities.Add(Relation.RelationEntity);
						KindRelations.RemoveAt(RelationIndex);
					}
				}
			}
		}

		for (const FMassEntityHandle Object : ObjectsOfDestroyedSubjects)
		{
			// an object destroyed later in this request is no object the request left alone
			Coverage.NumChildOfSubjectsDestroyedAlone += Entities.Contains(Object) ? 1 : 0;
		}
	}
};

struct FRelationsRunResult
{
	/** Empty when the entity manager agreed with the model after every step. */
	FString Mismatch;
	FRelationsModel::FCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FRelationsRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("evicts the relation of a subject that gets another object")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsEvictedBySubject > 0; } },
	{ TEXT("evicts the relation of an object that gets another subject")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsEvictedByObject > 0; } },
	{ TEXT("adds a Links relation to a subject that has an object")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumLinksAddedToSubjectWithObject > 0; } },
	{ TEXT("destroys entities through the Destroy policy")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumCascadeDestroyedEntities > 0; } },
	{ TEXT("destroys a ChildOf subject and not its object")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumChildOfSubjectsDestroyedAlone > 0; } },
	{ TEXT("ends relations by destroying a participant")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsEndedByParticipantDestruction > 0; } },
	{ TEXT("destroys relations by naming their pair")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsDestroyedByPair > 0; } },
	{ TEXT("destroys relations by their role instance handle")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsDestroyedByRoleInstanceHandle > 0; } },
	{ TEXT("destroys relations by destroying their relation entity")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsDestroyedByRelationEntity > 0; } },
	{ TEXT("creates relations in batches of two pairs or more")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsCreatedInBatchesOfSeveral > 0; } },
	{ TEXT("destroys both participants of a relation in one request")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumRelationsWithBothParticipantsDestroyedTogether > 0; } },
	{ TEXT("has entities related through a chain only")
		, [](const FRelationsRunResult& Result) { return Result.Coverage.NumStepsWithIndirectlyRelatedEntities > 0; } },
};

/** Applies one seeded operation sequence to an entity manager and to the model. */
struct FRelationsDriver
{
	FRelationsDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const FMassArchetypeHandle& InArchetype
		, const FRelationTypeHandles& InTypeHandles, const int32 InSeed, const ERelationsModelVariant Variant)
		: EntityManager(InEntityManager)
		, RelationManager(InEntityManager->GetRelationManager())
		, Archetype(InArchetype)
		, TypeHandles(InTypeHandles)
		, Model(Variant)
		, RandomStream(InSeed)
		, Seed(InSeed)
	{
	}

	FRelationsRunResult Run()
	{
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Model.BeginOperation();
			Step();
			EntityManager->FlushCommands();
			Compare();
		}

		// before the cleanup, whose destructions would count toward the coverage
		Result.Coverage = Model.Coverage;

		// destroys the entities the model has, which after a mismatch need not be all this run created
		const bool bCompareCleanup = Result.Mismatch.IsEmpty();
		Model.BeginOperation();
		EntityManager->BatchDestroyEntities(LiveHandles);
		Model.DestroyEntities(LiveHandles);
		LiveHandles.Reset();
		constexpr int32 MaxCleanupFlushes = 4;
		for (int32 FlushIndex = 0; FlushIndex < MaxCleanupFlushes && EntityManager->Defer().HasPendingCommands(); ++FlushIndex)
		{
			EntityManager->FlushCommands();
		}
		if (bCompareCleanup)
		{
			Compare();
		}

		// after a mismatch the model may have given up entities the entity manager still has
		// only participants are destroyed here: relation entities and role map entries a faulty relation manager leaked carry into the next run
		CreatedHandles.RemoveAll([this](const FMassEntityHandle Handle)
			{
				return !EntityManager->IsEntityValid(Handle);
			});
		if (CreatedHandles.Num() > 0)
		{
			EntityManager->BatchDestroyEntities(CreatedHandles);
			for (int32 FlushIndex = 0; FlushIndex < MaxCleanupFlushes && EntityManager->Defer().HasPendingCommands(); ++FlushIndex)
			{
				EntityManager->FlushCommands();
			}
		}
		return Result;
	}

private:
	FMassEntityHandle PickLive()
	{
		return LiveHandles[RandomStream.RandRange(0, LiveHandles.Num() - 1)];
	}

	/** @return Count distinct live entities, in random order. */
	TArray<FMassEntityHandle> PickLiveSubset(const int32 Count)
	{
		TArray<FMassEntityHandle> Subset = LiveHandles;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Subset.Swap(Index, RandomStream.RandRange(Index, Subset.Num() - 1));
		}
		Subset.SetNum(Count);
		return Subset;
	}

	ERelationKind PickKind()
	{
		return static_cast<ERelationKind>(RandomStream.RandRange(0, NumRelationKinds - 1));
	}

	void Create(const int32 Count)
	{
		TArray<FMassEntityHandle> NewHandles;
		if (Count == 1)
		{
			NewHandles.Add(EntityManager->CreateEntity(Archetype));
		}
		else
		{
			EntityManager->BatchCreateEntities(Archetype, Count, NewHandles);
		}
		Model.Entities.Append(NewHandles);
		LiveHandles.Append(NewHandles);
		CreatedHandles.Append(NewHandles);
	}

	void Destroy(const TConstArrayView<FMassEntityHandle> Handles)
	{
		if (Handles.Num() == 1)
		{
			EntityManager->DestroyEntity(Handles[0]);
		}
		else
		{
			EntityManager->BatchDestroyEntities(Handles);
		}
		Model.DestroyEntities(Handles);
		LiveHandles.RemoveAll([this](const FMassEntityHandle Handle)
			{
				return !Model.Entities.Contains(Handle);
			});
	}

	void RelateOne()
	{
		const ERelationKind Kind = PickKind();
		const FMassEntityHandle Subject = PickLive();
		const FMassEntityHandle Object = PickLive();
		if (!Model.CanRelate(Kind, Subject, Object))
		{
			return;
		}
		const FMassEntityHandle RelationEntity = RelationManager.CreateRelationInstance(TypeHandles[Kind], Subject, Object);
		if (!RelationEntity.IsValid())
		{
			Fail(FString::Printf(TEXT("CreateRelationInstance(%s) returns no relation entity"), GetTraits(Kind).Name));
			return;
		}
		Model.Relate(Kind, Subject, Object);
		Model.SetRelationEntity(Kind, Subject, Object, RelationEntity);
	}

	void RelateBatch()
	{
		const ERelationKind Kind = PickKind();
		const int32 MaxCount = FMath::Min(MaxBatchSize, LiveHandles.Num() / 2);
		const int32 Count = RandomStream.RandRange(FMath::Min(2, MaxCount), MaxCount);
		// no entity is named twice, so that no pair of the batch decides what another one does
		const TArray<FMassEntityHandle> Participants = PickLiveSubset(2 * Count);
		TArray<FMassEntityHandle> Subjects;
		TArray<FMassEntityHandle> Objects;
		for (int32 PairIndex = 0; PairIndex < Count; ++PairIndex)
		{
			const FMassEntityHandle Subject = Participants[PairIndex];
			const FMassEntityHandle Object = Participants[Count + PairIndex];
			// the hierarchy limits are checked against the pairs before this one as well
			if (Model.CanRelate(Kind, Subject, Object))
			{
				Model.Relate(Kind, Subject, Object);
				Subjects.Add(Subject);
				Objects.Add(Object);
			}
		}
		if (Subjects.Num() == 0)
		{
			return;
		}

		const TArray<FMassEntityHandle> RelationEntities = RelationManager.CreateRelationInstances(TypeHandles[Kind], Subjects, Objects);
		if (RelationEntities.Num() != Subjects.Num())
		{
			Fail(FString::Printf(TEXT("CreateRelationInstances(%s) returns %d relation entities for %d pairs"), GetTraits(Kind).Name
				, RelationEntities.Num(), Subjects.Num()));
			return;
		}
		for (int32 PairIndex = 0; PairIndex < Subjects.Num(); ++PairIndex)
		{
			Model.SetRelationEntity(Kind, Subjects[PairIndex], Objects[PairIndex], RelationEntities[PairIndex]);
		}
		Model.Coverage.NumRelationsCreatedInBatchesOfSeveral += Subjects.Num() > 1 ? Subjects.Num() : 0;
	}

	void DestroyRelation()
	{
		const ERelationKind Kind = PickKind();
		const TArray<FRelationsModel::FRelation>& KindRelations = Model.Relations[static_cast<int32>(Kind)];
		if (KindRelations.Num() == 0)
		{
			return;
		}
		const int32 RelationIndex = RandomStream.RandRange(0, KindRelations.Num() - 1);
		const FRelationsModel::FRelation Relation = KindRelations[RelationIndex];
		bool bDestroyed = true;
		int32* NumDestroyed = nullptr;
		switch (static_cast<EDestroyRelationWay>(RandomStream.RandRange(0, static_cast<int32>(EDestroyRelationWay::MAX) - 1)))
		{
		case EDestroyRelationWay::ByPair:
			bDestroyed = RelationManager.DestroyRelationInstance(TypeHandles[Kind], Relation.Subject, Relation.Object);
			NumDestroyed = &Model.Coverage.NumRelationsDestroyedByPair;
			break;
		case EDestroyRelationWay::ByRoleInstanceHandle:
			bDestroyed = RelationManager.DestroyRelationInstance(
				FMassRelationRoleInstanceHandle::Create(ERelationRole::Object, Relation.Object, Relation.RelationEntity));
			NumDestroyed = &Model.Coverage.NumRelationsDestroyedByRoleInstanceHandle;
			break;
		case EDestroyRelationWay::ByRelationEntity:
			EntityManager->DestroyEntity(Relation.RelationEntity);
			NumDestroyed = &Model.Coverage.NumRelationsDestroyedByRelationEntity;
			break;
		default:
			checkNoEntry();
			return;
		}
		if (!bDestroyed)
		{
			Fail(FString::Printf(TEXT("DestroyRelationInstance(%s) returns false for a relation that exists"), GetTraits(Kind).Name));
			return;
		}
		Model.DestroyRelation(Kind, RelationIndex);
		++*NumDestroyed;
	}

	void DestroyRelationOfAnyPair()
	{
		const ERelationKind Kind = PickKind();
		const FMassEntityHandle Subject = PickLive();
		const FMassEntityHandle Object = PickLive();
		const int32 RelationIndex = Model.FindRelation(Kind, Subject, Object);
		const bool bDestroyed = RelationManager.DestroyRelationInstance(TypeHandles[Kind], Subject, Object);
		if (bDestroyed != (RelationIndex != INDEX_NONE))
		{
			Fail(FString::Printf(TEXT("expected DestroyRelationInstance(%s) to return %d"), GetTraits(Kind).Name, RelationIndex != INDEX_NONE));
			return;
		}
		if (RelationIndex != INDEX_NONE)
		{
			Model.DestroyRelation(Kind, RelationIndex);
			++Model.Coverage.NumRelationsDestroyedByPair;
		}
	}

	void Step()
	{
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (LiveHandles.Num() < 2 || (Roll < StepRollEndCreate && LiveHandles.Num() < MaxLiveEntities))
		{
			Create(FMath::Min(RandomStream.RandRange(1, MaxBatchSize), MaxLiveEntities - LiveHandles.Num()));
		}
		else if (Roll < StepRollEndDestroyOne)
		{
			Destroy(MakeArrayView({ PickLive() }));
		}
		else if (Roll < StepRollEndDestroyBatch)
		{
			Destroy(PickLiveSubset(FMath::Min(RandomStream.RandRange(2, MaxBatchSize), LiveHandles.Num())));
		}
		else if (Roll < StepRollEndRelateOne)
		{
			RelateOne();
		}
		else if (Roll < StepRollEndRelateBatch)
		{
			RelateBatch();
		}
		else if (Roll < StepRollEndDestroyRelation)
		{
			DestroyRelation();
		}
		else
		{
			DestroyRelationOfAnyPair();
		}
	}

	static void SortHandles(TArray<FMassEntityHandle>& Handles)
	{
		Handles.Sort([](const FMassEntityHandle A, const FMassEntityHandle B)
			{
				return A.Index < B.Index;
			});
	}

	/** @return whether Actual holds exactly the live entities whose bit ExpectedMask has, each once. */
	bool HoldsExactly(TArray<FMassEntityHandle> Actual, const uint32 ExpectedMask) const
	{
		TArray<FMassEntityHandle> Expected;
		for (int32 EntityIndex = 0; EntityIndex < LiveHandles.Num(); ++EntityIndex)
		{
			if ((ExpectedMask & (1u << EntityIndex)) != 0)
			{
				Expected.Add(LiveHandles[EntityIndex]);
			}
		}
		SortHandles(Expected);
		SortHandles(Actual);
		return Actual == Expected;
	}

	void Compare()
	{
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			if (!EntityManager->IsEntityActive(Handle))
			{
				Fail(FString::Printf(TEXT("live entity %s is not active"), *Handle.DebugGetDescription()));
				return;
			}
		}
		for (const FMassEntityHandle Handle : Model.DestroyedEntities)
		{
			if (EntityManager->IsEntityValid(Handle))
			{
				Fail(FString::Printf(TEXT("entity %s is still valid, expected it to be destroyed"), *Handle.DebugGetDescription()));
				return;
			}
		}
		for (const FMassEntityHandle Handle : Model.EndedRelationEntities)
		{
			if (EntityManager->IsEntityValid(Handle))
			{
				Fail(FString::Printf(TEXT("relation entity %s of an ended relation is still valid"), *Handle.DebugGetDescription()));
				return;
			}
		}
		if (EntityManager->Defer().HasPendingCommands())
		{
			Fail(TEXT("commands are pending after FlushCommands"));
			return;
		}
#if WITH_MASSENTITY_DEBUG
		if (StepIndex == 0)
		{
			// the first step only creates entities, and what the count holds on top of them is not this run's
			NumEntitiesNotOfRun = EntityManager->DebugGetEntityCount() - LiveHandles.Num();
		}
		const int32 NumEntities = EntityManager->DebugGetEntityCount() - NumEntitiesNotOfRun;
		if (Model.Variant == ERelationsModelVariant::Reference && NumEntities != LiveHandles.Num() + Model.NumRelations())
		{
			Fail(FString::Printf(TEXT("the entity manager holds %d entities, expected %d participants and %d relation entities"), NumEntities
				, LiveHandles.Num(), Model.NumRelations()));
			return;
		}
#endif // WITH_MASSENTITY_DEBUG

		TMap<FMassEntityHandle, int32> LiveIndices;
		for (int32 EntityIndex = 0; EntityIndex < LiveHandles.Num(); ++EntityIndex)
		{
			LiveIndices.Add(LiveHandles[EntityIndex], EntityIndex);
		}

		bool bAnyIndirectlyRelated = false;
		for (int32 KindIndex = 0; KindIndex < NumRelationKinds; ++KindIndex)
		{
			if (!CompareQueries(static_cast<ERelationKind>(KindIndex), LiveIndices, bAnyIndirectlyRelated))
			{
				return;
			}
		}
		Model.Coverage.NumStepsWithIndirectlyRelatedEntities += bAnyIndirectlyRelated ? 1 : 0;

		for (int32 KindIndex = 0; KindIndex < NumRelationKinds; ++KindIndex)
		{
			const ERelationKind Kind = static_cast<ERelationKind>(KindIndex);
			for (const FRelationsModel::FRelation& Relation : Model.Relations[KindIndex])
			{
				const FMassRelationFragment* Fragment = EntityManager->IsEntityActive(Relation.RelationEntity)
					? EntityManager->GetFragmentDataPtr<FMassRelationFragment>(Relation.RelationEntity)
					: nullptr;
				if (Fragment == nullptr || Fragment->Subject != Relation.Subject || Fragment->Object != Relation.Object)
				{
					Fail(FString::Printf(TEXT("the relation entity %s of %s relation %s -> %s is not active or names other participants")
						, *Relation.RelationEntity.DebugGetDescription(), GetTraits(Kind).Name, *Relation.Subject.DebugGetDescription()
						, *Relation.Object.DebugGetDescription()));
					return;
				}
				for (const FMassEntityHandle Participant : { Relation.Subject, Relation.Object })
				{
					if (!EntityManager->DoesEntityHaveElement(Participant, GetRelationTagType(Kind)))
					{
						Fail(FString::Printf(TEXT("participant %s of a %s relation lacks the relation tag"), *Participant.DebugGetDescription()
							, GetTraits(Kind).Name));
						return;
					}
				}
			}
			for (const FMassEntityHandle Handle : LiveHandles)
			{
				if (!Model.EverRelated[static_cast<int32>(Kind)].Contains(Handle)
					&& EntityManager->DoesEntityHaveElement(Handle, GetRelationTagType(Kind)))
				{
					Fail(FString::Printf(TEXT("entity %s has the tag of %s relations and has been in none"), *Handle.DebugGetDescription()
						, GetTraits(Kind).Name));
					return;
				}
			}
			if (!CompareRoleMap(Kind))
			{
				return;
			}
		}
	}

	/** The queries skip a role map entry whose entity is not active, so what the role map holds is compared on its own. */
	bool CompareRoleMap(const ERelationKind Kind)
	{
		/** The entity index of a partner and of the relation entity that binds it. */
		using FRoleInstance = TPair<int32, int32>;
		struct FExpectedEntry
		{
			TArray<FRoleInstance> Instances[static_cast<int32>(ERelationRole::MAX)];
		};
		TMap<FMassEntityHandle, FExpectedEntry> ExpectedEntries;
		for (const FRelationsModel::FRelation& Relation : Model.Relations[static_cast<int32>(Kind)])
		{
			ExpectedEntries.FindOrAdd(Relation.Subject).Instances[static_cast<int32>(ERelationRole::Object)].Emplace(
				Relation.Object.Index, Relation.RelationEntity.Index);
			ExpectedEntries.FindOrAdd(Relation.Object).Instances[static_cast<int32>(ERelationRole::Subject)].Emplace(
				Relation.Subject.Index, Relation.RelationEntity.Index);
		}

		const FRelationData& RelationData = RelationManager.GetRelationDataChecked(TypeHandles[Kind]);
		if (RelationData.RoleMap.Num() != ExpectedEntries.Num())
		{
			Fail(FString::Printf(TEXT("the %s role map holds %d entries, expected one for each of %d participants"), GetTraits(Kind).Name
				, RelationData.RoleMap.Num(), ExpectedEntries.Num()));
			return false;
		}
		for (TPair<FMassEntityHandle, FExpectedEntry>& Expected : ExpectedEntries)
		{
			const FRelationData::FRelationInstanceData* InstanceData = RelationData.RoleMap.Find(Expected.Key);
			for (int32 RoleIndex = 0; RoleIndex < static_cast<int32>(ERelationRole::MAX); ++RoleIndex)
			{
				TArray<FRoleInstance> Instances;
				if (InstanceData != nullptr)
				{
					for (const FMassRelationRoleInstanceHandle InstanceHandle : (*InstanceData)[RoleIndex])
					{
						Instances.Emplace(InstanceHandle.GetRoleEntityIndex(), InstanceHandle.GetRelationEntityIndex());
					}
				}
				Instances.Sort();
				Expected.Value.Instances[RoleIndex].Sort();
				if (Instances != Expected.Value.Instances[RoleIndex])
				{
					Fail(FString::Printf(TEXT("the %s role map entry of %s holds other %s instances than the relations of the entity")
						, GetTraits(Kind).Name, *Expected.Key.DebugGetDescription(), *LexToString(static_cast<ERelationRole>(RoleIndex))));
					return false;
				}
			}
		}
		return true;
	}

	bool CompareQueries(const ERelationKind Kind, const TMap<FMassEntityHandle, int32>& LiveIndices, bool& bInOutAnyIndirectlyRelated)
	{
		const FTypeHandle TypeHandle = TypeHandles[Kind];
		const TCHAR* KindName = GetTraits(Kind).Name;
		const int32 NumLive = LiveHandles.Num();

		// bit O of ObjectsOf[S]: S is a subject of O, the same for SubjectsOf the other way round
		uint32 ObjectsOf[MaxLiveEntities] = {};
		uint32 SubjectsOf[MaxLiveEntities] = {};
		for (const FRelationsModel::FRelation& Relation : Model.Relations[static_cast<int32>(Kind)])
		{
			const int32* SubjectIndex = LiveIndices.Find(Relation.Subject);
			const int32* ObjectIndex = LiveIndices.Find(Relation.Object);
			if (SubjectIndex != nullptr && ObjectIndex != nullptr)
			{
				ObjectsOf[*SubjectIndex] |= 1u << *ObjectIndex;
				SubjectsOf[*ObjectIndex] |= 1u << *SubjectIndex;
			}
		}

		// bit O of ReachableFrom[S]: a chain of one or more relations leads from S to O
		uint32 ReachableFrom[MaxLiveEntities];
		FMemory::Memcpy(ReachableFrom, ObjectsOf, sizeof(ReachableFrom));
		if (Model.Variant != ERelationsModelVariant::RecursiveIsDirectOnly)
		{
			for (int32 ViaIndex = 0; ViaIndex < NumLive; ++ViaIndex)
			{
				for (int32 FromIndex = 0; FromIndex < NumLive; ++FromIndex)
				{
					if ((ReachableFrom[FromIndex] & (1u << ViaIndex)) != 0)
					{
						ReachableFrom[FromIndex] |= ReachableFrom[ViaIndex];
					}
				}
			}
		}

		for (int32 EntityIndex = 0; EntityIndex < NumLive; ++EntityIndex)
		{
			const FMassEntityHandle Entity = LiveHandles[EntityIndex];
			if (!HoldsExactly(RelationManager.GetRelationSubjects(TypeHandle, Entity), SubjectsOf[EntityIndex]))
			{
				Fail(FString::Printf(TEXT("GetRelationSubjects(%s, %s) differs from the %d subjects expected"), KindName
					, *Entity.DebugGetDescription(), FMath::CountBits(SubjectsOf[EntityIndex])));
				return false;
			}
			if (!HoldsExactly(RelationManager.GetRelationObjects(TypeHandle, Entity), ObjectsOf[EntityIndex]))
			{
				Fail(FString::Printf(TEXT("GetRelationObjects(%s, %s) differs from the %d objects expected"), KindName
					, *Entity.DebugGetDescription(), FMath::CountBits(ObjectsOf[EntityIndex])));
				return false;
			}
			if (RelationManager.HasRelationSubjects(TypeHandle, Entity) != (SubjectsOf[EntityIndex] != 0)
				|| RelationManager.HasRelationObjects(TypeHandle, Entity) != (ObjectsOf[EntityIndex] != 0))
			{
				Fail(FString::Printf(TEXT("HasRelationSubjects or HasRelationObjects(%s, %s) differs from the participant lists"), KindName
					, *Entity.DebugGetDescription()));
				return false;
			}
			TArray<FMassEntityHandle> Visited;
			RelationManager.ForEachRelationSubject(TypeHandle, Entity, [&Visited](const FMassEntityHandle Subject)
				{
					Visited.Add(Subject);
				});
			if (!HoldsExactly(Visited, SubjectsOf[EntityIndex]))
			{
				Fail(FString::Printf(TEXT("ForEachRelationSubject(%s, %s) differs from the subjects expected"), KindName
					, *Entity.DebugGetDescription()));
				return false;
			}
			Visited.Reset();
			RelationManager.ForEachRelationObject(TypeHandle, Entity, [&Visited](const FMassEntityHandle Object)
				{
					Visited.Add(Object);
				});
			if (!HoldsExactly(Visited, ObjectsOf[EntityIndex]))
			{
				Fail(FString::Printf(TEXT("ForEachRelationObject(%s, %s) differs from the objects expected"), KindName
					, *Entity.DebugGetDescription()));
				return false;
			}
		}

		// after the participant lists of every entity,
		// so that a relation the model has and the relation manager lacks, or the other way round, is reported through a list
		for (int32 EntityIndex = 0; EntityIndex < NumLive; ++EntityIndex)
		{
			const FMassEntityHandle Entity = LiveHandles[EntityIndex];
			for (int32 OtherIndex = 0; OtherIndex < NumLive; ++OtherIndex)
			{
				const FMassEntityHandle Other = LiveHandles[OtherIndex];
				const bool bDirect = (ObjectsOf[EntityIndex] & (1u << OtherIndex)) != 0;
				if (RelationManager.IsSubjectOfRelation(TypeHandle, Entity, Other) != bDirect)
				{
					Fail(FString::Printf(TEXT("expected IsSubjectOfRelation(%s, %s, %s) to be %d"), KindName, *Entity.DebugGetDescription()
						, *Other.DebugGetDescription(), bDirect));
					return false;
				}
				// the relation manager answers false for an entity and itself, whatever chain leads back to it
				const bool bReachable = OtherIndex != EntityIndex && (ReachableFrom[EntityIndex] & (1u << OtherIndex)) != 0;
				if (RelationManager.IsSubjectOfRelationRecursive(TypeHandle, Entity, Other) != bReachable)
				{
					Fail(FString::Printf(TEXT("expected IsSubjectOfRelationRecursive(%s, %s, %s) to be %d"), KindName
						, *Entity.DebugGetDescription(), *Other.DebugGetDescription(), bReachable));
					return false;
				}
				bInOutAnyIndirectlyRelated |= bReachable && !bDirect;
			}
		}
		return true;
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d: %s"), Seed, StepIndex, *Description);
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	FRelationManager& RelationManager;
	const FMassArchetypeHandle Archetype;
	const FRelationTypeHandles TypeHandles;
	FRelationsModel Model;
	FRandomStream RandomStream;
	/** The entities of Model.Entities, in creation order. */
	TArray<FMassEntityHandle> LiveHandles;
	/** Every entity the run created, other than relation entities. */
	TArray<FMassEntityHandle> CreatedHandles;
	FRelationsRunResult Result;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 NumEntitiesNotOfRun = 0;
};

/** IsSubjectOfRelationRecursive gives up, with an ensure, once it has walked 64 entities. */
static_assert(MaxLiveEntities < 64);
static_assert(MaxLiveEntities <= 32);

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::RelationsModel
