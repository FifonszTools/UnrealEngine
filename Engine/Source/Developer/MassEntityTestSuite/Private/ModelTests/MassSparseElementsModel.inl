// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Mass/EntityManager.h"
#include "Mass/EntityUtils.h"
#include "Mass/SparseElementsStorage.h"
#include "Math/RandomStream.h"
#include "Misc/Optional.h"

//-----------------------------------------------------------------------------
// Model-based test of sparse elements as the entity manager presents them.
// FSparseElementsModel states, per live entity, which sparse elements it has and what value each sparse fragment holds.
// FSparseElementsDriver applies a seeded random sequence of entity creation and destruction, sparse element adds and removes,
// and archetype changes to a real entity manager and to the model, and reports the first step after which they disagree.
//
// The rules the model states:
// - a new entity has no sparse elements, whatever a destroyed entity that used its index had
// - adding a sparse fragment an entity lacks gives it a default constructed instance, adding one it has keeps the instance
// - adding sparse fragment instances overwrites the instances the entities have
// - an entity keeps its sparse elements and their values when it changes archetype
// - a sparse fragment iterator visits exactly the instances of the live entities, in ascending entity index order
// - the mutable getter of a sparse fragment returns data exactly for the fragments the entity has
// - an archetype change gives the entity the regular composition asked for, and a destroyed entity's handle is invalid
//
// Not covered: deferred commands, observers, queries over sparse elements and the per-chunk and per-archetype presence data they read,
// sparse elements added or removed through the generic element, fragment list and composition functions, entity builders,
// moves inside an archetype (shared fragment value changes, chunk compaction), chunk bookkeeping inside the storage,
// sparse element destructors that call back into the storage, type configuration and pool dropping,
// sparse element lookups (DoesEntityHaveElement, the data getters) and IsEntityActive through the handle of a destroyed entity.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::SparseElementsModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * A seed run alone gets other entity indices than it gets after the seeds before it, so a mismatch that depends on them may not show.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 700;
/**
 * Entity creation stops at this many live entities.
 * A batch started below it can end above it.
 */
constexpr int32 MaxLiveEntities = 384;
constexpr int32 MaxBatchSize = 48;

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant except StepRollEndCreateOne is the end of its band, which starts where the one before it ends;
 * the rest of the range writes to a sparse fragment of an entity, if the entity has it.
 * With no live entity every roll creates, and at MaxLiveEntities or more a roll in the Create band destroys one entity.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreate = 18;
constexpr int32 StepRollEndDestroyOne = 24;
constexpr int32 StepRollEndDestroyBatch = 29;
constexpr int32 StepRollEndAddOne = 45;
constexpr int32 StepRollEndRemoveOne = 53;
constexpr int32 StepRollEndAddSeveral = 59;
constexpr int32 StepRollEndBatchAdd = 67;
constexpr int32 StepRollEndBatchRemove = 73;
constexpr int32 StepRollEndBatchAddInstances = 80;
constexpr int32 StepRollEndChangeComposition = 90;
constexpr int32 StepRollEndBatchChangeTags = 95;
/** The part of the Create band, from its start, that creates one entity and not a batch. */
constexpr int32 StepRollEndCreateOne = 10;
/** The storage's default: entities whose indices differ above this shift keep a sparse fragment in different pool chunks. */
constexpr int32 PoolChunkIndexShift = 7;

enum class ESparseElement : uint8
{
	TagA,
	TagB,
	Int,
	/** A fragment whose default constructed value is not 0. */
	NonZeroInt,
	MAX
};
constexpr int32 NumSparseElements = static_cast<int32>(ESparseElement::MAX);
constexpr ESparseElement SparseFragments[] = { ESparseElement::Int, ESparseElement::NonZeroInt };

static bool IsFragment(const ESparseElement Element)
{
	return Element == ESparseElement::Int || Element == ESparseElement::NonZeroInt;
}

static TNotNull<const UScriptStruct*> GetStruct(const ESparseElement Element)
{
	switch (Element)
	{
	case ESparseElement::TagA: return FTestTag_SparseA::StaticStruct();
	case ESparseElement::TagB: return FTestTag_SparseB::StaticStruct();
	case ESparseElement::Int: return FTestFragment_SparseInt::StaticStruct();
	case ESparseElement::NonZeroInt: return FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	default: checkNoEntry(); return FTestTag_SparseA::StaticStruct();
	}
}

static const TCHAR* GetName(const ESparseElement Element)
{
	switch (Element)
	{
	case ESparseElement::TagA: return TEXT("SparseTagA");
	case ESparseElement::TagB: return TEXT("SparseTagB");
	case ESparseElement::Int: return TEXT("SparseInt");
	case ESparseElement::NonZeroInt: return TEXT("SparseIntNonZeroDefault");
	default: checkNoEntry(); return TEXT("");
	}
}

/** @return the value a default constructed instance of the sparse fragment holds. */
static int32 GetDefaultValue(const ESparseElement Fragment)
{
	switch (Fragment)
	{
	case ESparseElement::Int: return FTestFragment_SparseInt().Value;
	case ESparseElement::NonZeroInt: return FTestFragment_SparseIntNonZeroDefault().Value;
	default: checkNoEntry(); return 0;
	}
}

/** Both sparse fragment types hold one number. */
static int32 ReadValue(const ESparseElement Fragment, const FConstStructView View)
{
	switch (Fragment)
	{
	case ESparseElement::Int: return View.Get<const FTestFragment_SparseInt>().Value;
	case ESparseElement::NonZeroInt: return View.Get<const FTestFragment_SparseIntNonZeroDefault>().Value;
	default: checkNoEntry(); return 0;
	}
}

static void WriteValue(const ESparseElement Fragment, const FStructView View, const int32 Value)
{
	switch (Fragment)
	{
	case ESparseElement::Int:
		View.Get<FTestFragment_SparseInt>().Value = Value;
		break;
	case ESparseElement::NonZeroInt:
		View.Get<FTestFragment_SparseIntNonZeroDefault>().Value = Value;
		break;
	default:
		checkNoEntry();
		break;
	}
}

enum class ESparseElementsModelVariant : uint8
{
	Reference,
	/** Known-bad: adding a sparse fragment an entity already has resets it to the default value. */
	ReAddResetsValue,
	/** Known-bad: an entity loses its sparse elements when it changes archetype. */
	ArchetypeChangeDropsSparseElements,
	/** Known-bad: adding sparse fragment instances leaves the instances an entity already has untouched. */
	AddInstancesKeepsExisting,
	/** Known-bad: a sparse fragment iterator visits the instances in descending entity index order. */
	IterationInDescendingIndexOrder,
	MAX
};

struct FKnownBadVariant
{
	ESparseElementsModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ESparseElementsModelVariant::ReAddResetsValue, TEXT("resetting a sparse fragment that is added again"), TEXT(", got ") },
	{ ESparseElementsModelVariant::ArchetypeChangeDropsSparseElements, TEXT("dropping sparse elements on an archetype change")
		, TEXT("expected DoesEntityHaveElement") },
	{ ESparseElementsModelVariant::AddInstancesKeepsExisting, TEXT("keeping existing instances when instances are added"), TEXT(", got ") },
	{ ESparseElementsModelVariant::IterationInDescendingIndexOrder, TEXT("iterating in descending entity index order")
		, TEXT("iteration visits entity index") },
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
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(ESparseElementsModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FSparseElementsModel
{
	struct FEntity
	{
		bool bHasElement[NumSparseElements] = {};
		/** Meaningful for the sparse fragments the entity has. */
		int32 Values[NumSparseElements] = {};
		/** Regular composition on top of the int fragment every entity has. */
		bool bHasFloatFragment = false;
		bool bHasTag = false;

		bool HasAnySparseElement() const
		{
			for (const bool bHas : bHasElement)
			{
				if (bHas)
				{
					return true;
				}
			}
			return false;
		}
	};

	/** What the generated sequence exercised. */
	struct FCoverage
	{
		int32 NumArchetypeChangesWithSparseElements = 0;
		/** Adds of a sparse fragment to an entity that had it with a value other than the default, with no value written after the add. */
		int32 NumReAddsOfSetFragments = 0;
		/** Instance adds to an entity that had the fragment with a different value. */
		int32 NumInstanceOverwrites = 0;
		int32 NumDestroyedWithSparseElements = 0;
		/** Sparse fragments added to an entity whose index a destroyed entity with that fragment had used. */
		int32 NumFragmentAddsOnReusedIndex = 0;
		int32 NumRemovals = 0;
		/** Entities in different pool chunks had the same sparse fragment at the same time. */
		bool bFragmentSpansPoolChunks = false;
	};

	TMap<FMassEntityHandle, FEntity> Entities;
	/** Per sparse element, the entity indices at which a destroyed entity had it. */
	TSet<int32> RetiredIndicesWithElement[NumSparseElements];
	FCoverage Coverage;
	const ESparseElementsModelVariant Variant = ESparseElementsModelVariant::Reference;

	explicit FSparseElementsModel(const ESparseElementsModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	void Create(const FMassEntityHandle Handle, const bool bHasFloatFragment)
	{
		FEntity& Entity = Entities.Add(Handle);
		Entity.bHasFloatFragment = bHasFloatFragment;
	}

	void Destroy(const FMassEntityHandle Handle)
	{
		const FEntity Entity = Entities.FindAndRemoveChecked(Handle);
		Coverage.NumDestroyedWithSparseElements += Entity.HasAnySparseElement() ? 1 : 0;
		for (int32 ElementIndex = 0; ElementIndex < NumSparseElements; ++ElementIndex)
		{
			if (Entity.bHasElement[ElementIndex])
			{
				RetiredIndicesWithElement[ElementIndex].Add(Handle.Index);
			}
		}
	}

	/** @param NewValue written to the fragment after the add, unset to leave whatever the add produced. */
	void Add(const FMassEntityHandle Handle, const ESparseElement Element, const TOptional<int32> NewValue = {})
	{
		FEntity& Entity = Entities.FindChecked(Handle);
		const int32 ElementIndex = static_cast<int32>(Element);
		if (Entity.bHasElement[ElementIndex])
		{
			const bool bHoldsWrittenValue = IsFragment(Element) && Entity.Values[ElementIndex] != GetDefaultValue(Element);
			Coverage.NumReAddsOfSetFragments += (bHoldsWrittenValue && !NewValue.IsSet()) ? 1 : 0;
			if (IsFragment(Element) && Variant == ESparseElementsModelVariant::ReAddResetsValue)
			{
				Entity.Values[ElementIndex] = GetDefaultValue(Element);
			}
		}
		else
		{
			Entity.bHasElement[ElementIndex] = true;
			Entity.Values[ElementIndex] = IsFragment(Element) ? GetDefaultValue(Element) : 0;
			const bool bIndexHadFragment = IsFragment(Element) && RetiredIndicesWithElement[ElementIndex].Contains(Handle.Index);
			Coverage.NumFragmentAddsOnReusedIndex += bIndexHadFragment ? 1 : 0;
		}
		if (NewValue.IsSet())
		{
			Entity.Values[ElementIndex] = NewValue.GetValue();
		}
	}

	void AddInstance(const FMassEntityHandle Handle, const ESparseElement Fragment, const int32 Value)
	{
		FEntity& Entity = Entities.FindChecked(Handle);
		const int32 ElementIndex = static_cast<int32>(Fragment);
		if (Entity.bHasElement[ElementIndex])
		{
			Coverage.NumInstanceOverwrites += Entity.Values[ElementIndex] != Value ? 1 : 0;
			if (Variant == ESparseElementsModelVariant::AddInstancesKeepsExisting)
			{
				return;
			}
		}
		Add(Handle, Fragment, Value);
	}

	void Remove(const FMassEntityHandle Handle, const ESparseElement Element)
	{
		FEntity& Entity = Entities.FindChecked(Handle);
		Coverage.NumRemovals += Entity.bHasElement[static_cast<int32>(Element)] ? 1 : 0;
		Entity.bHasElement[static_cast<int32>(Element)] = false;
	}

	void SetValue(const FMassEntityHandle Handle, const ESparseElement Fragment, const int32 Value)
	{
		Entities.FindChecked(Handle).Values[static_cast<int32>(Fragment)] = Value;
	}

	/** Called for an entity whose regular composition has just changed. */
	void OnArchetypeChanged(FEntity& Entity)
	{
		if (Entity.HasAnySparseElement())
		{
			++Coverage.NumArchetypeChangesWithSparseElements;
			if (Variant == ESparseElementsModelVariant::ArchetypeChangeDropsSparseElements)
			{
				for (bool& bHas : Entity.bHasElement)
				{
					bHas = false;
				}
			}
		}
	}

	void UpdateCoverage()
	{
		for (const ESparseElement Fragment : SparseFragments)
		{
			int32 MinPoolChunk = MAX_int32;
			int32 MaxPoolChunk = -1;
			for (const TPair<FMassEntityHandle, FEntity>& Pair : Entities)
			{
				if (Pair.Value.bHasElement[static_cast<int32>(Fragment)])
				{
					const int32 PoolChunk = Pair.Key.Index >> PoolChunkIndexShift;
					MinPoolChunk = FMath::Min(MinPoolChunk, PoolChunk);
					MaxPoolChunk = FMath::Max(MaxPoolChunk, PoolChunk);
				}
			}
			Coverage.bFragmentSpansPoolChunks |= MaxPoolChunk > MinPoolChunk;
		}
	}
};

struct FSparseElementsRunResult
{
	/** Empty when the entity manager agreed with the model after every step. */
	FString Mismatch;
	FSparseElementsModel::FCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FSparseElementsRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("changes the archetype of entities that have sparse elements")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.NumArchetypeChangesWithSparseElements > 0; } },
	{ TEXT("adds a sparse fragment an entity has with a written value, writing nothing after")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.NumReAddsOfSetFragments > 0; } },
	{ TEXT("adds sparse fragment instances over existing ones")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.NumInstanceOverwrites > 0; } },
	{ TEXT("destroys entities that have sparse elements")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.NumDestroyedWithSparseElements > 0; } },
	{ TEXT("adds a sparse fragment at an entity index a destroyed entity had it at")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.NumFragmentAddsOnReusedIndex > 0; } },
	{ TEXT("removes sparse elements")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.NumRemovals > 0; } },
	{ TEXT("has entities in different pool chunks hold the same sparse fragment")
		, [](const FSparseElementsRunResult& Result) { return Result.Coverage.bFragmentSpansPoolChunks; } },
};

/** Applies one seeded operation sequence to an entity manager and to the model. */
struct FSparseElementsDriver
{
	FSparseElementsDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const FMassArchetypeHandle& InIntsArchetype
		, const FMassArchetypeHandle& InFloatsIntsArchetype, const int32 InSeed, const ESparseElementsModelVariant Variant)
		: EntityManager(InEntityManager)
		, IntsArchetype(InIntsArchetype)
		, FloatsIntsArchetype(InFloatsIntsArchetype)
		, Model(Variant)
		, RandomStream(InSeed)
		, Seed(InSeed)
	{
	}

	FSparseElementsRunResult Run()
	{
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Step();
			Compare();
			Model.UpdateCoverage();
		}

		// counted before the cleanup, whose destructions say nothing about the generated sequence
		Result.Coverage = Model.Coverage;

		// destroys the entities of the run, the next run on the entity manager still gets its entity indices in another order
		EntityManager->BatchDestroyEntities(LiveHandles);
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			Model.Destroy(Handle);
		}
		LiveHandles.Reset();
		if (Result.Mismatch.IsEmpty())
		{
			Compare();
		}
		return Result;
	}

private:
	FMassEntityHandle PickLive()
	{
		return LiveHandles[RandomStream.RandRange(0, LiveHandles.Num() - 1)];
	}

	/** @return up to MaxCount distinct live entities, in random order. */
	TArray<FMassEntityHandle> PickLiveSubset(const int32 MaxCount)
	{
		TArray<FMassEntityHandle> Subset = LiveHandles;
		const int32 Count = FMath::Min(Subset.Num(), RandomStream.RandRange(1, MaxCount));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Subset.Swap(Index, RandomStream.RandRange(Index, Subset.Num() - 1));
		}
		Subset.SetNum(Count);
		return Subset;
	}

	ESparseElement PickElement()
	{
		return static_cast<ESparseElement>(RandomStream.RandRange(0, NumSparseElements - 1));
	}

	ESparseElement PickFragment()
	{
		return SparseFragments[RandomStream.RandRange(0, UE_ARRAY_COUNT(SparseFragments) - 1)];
	}

	/** Positive, so that a written value differs from what a default constructed fragment of either type holds. */
	int32 MakeValue()
	{
		return ++LastValue;
	}

	TArray<FMassArchetypeEntityCollection> MakeCollections(const TConstArrayView<FMassEntityHandle> Handles) const
	{
		TArray<FMassArchetypeEntityCollection> Collections;
		UE::Mass::Utils::CreateEntityCollections(*EntityManager, Handles, FMassArchetypeEntityCollection::NoDuplicates, Collections);
		return Collections;
	}

	void Create(const int32 Count)
	{
		const bool bWithFloat = RandomStream.RandRange(0, 1) == 1;
		const FMassArchetypeHandle& Archetype = bWithFloat ? FloatsIntsArchetype : IntsArchetype;
		TArray<FMassEntityHandle> NewHandles;
		if (Count == 1)
		{
			NewHandles.Add(EntityManager->CreateEntity(Archetype));
		}
		else
		{
			EntityManager->BatchCreateEntities(Archetype, Count, NewHandles);
		}
		for (const FMassEntityHandle Handle : NewHandles)
		{
			Model.Create(Handle, bWithFloat);
		}
		LiveHandles.Append(NewHandles);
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
		for (const FMassEntityHandle Handle : Handles)
		{
			if (EntityManager->IsEntityValid(Handle))
			{
				Fail(Handle, TEXT("the entity is valid after its destruction"));
			}
			Model.Destroy(Handle);
			LiveHandles.RemoveSingleSwap(Handle, EAllowShrinking::No);
		}
	}

	template<typename TFragment>
	void AddInstances(const ESparseElement Fragment, const TConstArrayView<FMassEntityHandle> Handles)
	{
		TArray<TFragment> Instances;
		for (const FMassEntityHandle Handle : Handles)
		{
			const int32 Value = MakeValue();
			Instances.Emplace(static_cast<decltype(TFragment::Value)>(Value));
			Model.AddInstance(Handle, Fragment, Value);
		}
		EntityManager->BatchAddSparseElementInstancesToEntities(Handles, MoveTemp(Instances));
	}

	void Step()
	{
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (LiveHandles.Num() == 0 || (Roll < StepRollEndCreate && LiveHandles.Num() < MaxLiveEntities))
		{
			Create(Roll < StepRollEndCreateOne ? 1 : RandomStream.RandRange(2, MaxBatchSize));
		}
		else if (Roll < StepRollEndDestroyOne)
		{
			Destroy(MakeArrayView({ PickLive() }));
		}
		else if (Roll < StepRollEndDestroyBatch)
		{
			Destroy(PickLiveSubset(MaxBatchSize));
		}
		else if (Roll < StepRollEndAddOne)
		{
			const FMassEntityHandle Handle = PickLive();
			const ESparseElement Element = PickElement();
			const FStructView View = EntityManager->AddSparseElementToEntity(Handle, GetStruct(Element));
			if (IsFragment(Element) && !View.IsValid())
			{
				Fail(Handle, FString::Printf(TEXT("AddSparseElementToEntity returns no instance of %s"), GetName(Element)));
				return;
			}
			TOptional<int32> NewValue;
			if (IsFragment(Element) && RandomStream.RandRange(0, 1) == 1)
			{
				NewValue = MakeValue();
				WriteValue(Element, View, NewValue.GetValue());
			}
			Model.Add(Handle, Element, NewValue);
		}
		else if (Roll < StepRollEndRemoveOne)
		{
			const FMassEntityHandle Handle = PickLive();
			const ESparseElement Element = PickElement();
			EntityManager->RemoveSparseElementFromEntity(Handle, GetStruct(Element));
			Model.Remove(Handle, Element);
		}
		else if (Roll < StepRollEndAddSeveral)
		{
			const FMassEntityHandle Handle = PickLive();
			FMassElementBitSet Elements;
			for (int32 ElementIndex = 0; ElementIndex < NumSparseElements; ++ElementIndex)
			{
				if (RandomStream.RandRange(0, 1) == 1)
				{
					Elements.Add(GetStruct(static_cast<ESparseElement>(ElementIndex)));
					Model.Add(Handle, static_cast<ESparseElement>(ElementIndex));
				}
			}
			EntityManager->AddSparseElementsToEntity(Handle, Elements);
		}
		else if (Roll < StepRollEndBatchAdd)
		{
			const TArray<FMassEntityHandle> Handles = PickLiveSubset(MaxBatchSize);
			const ESparseElement Element = PickElement();
			EntityManager->BatchAddSparseElementToEntities(MakeCollections(Handles), GetStruct(Element));
			for (const FMassEntityHandle Handle : Handles)
			{
				Model.Add(Handle, Element);
			}
		}
		else if (Roll < StepRollEndBatchRemove)
		{
			const TArray<FMassEntityHandle> Handles = PickLiveSubset(MaxBatchSize);
			const ESparseElement Element = PickElement();
			EntityManager->BatchRemoveSparseElementFromEntities(MakeCollections(Handles), GetStruct(Element));
			for (const FMassEntityHandle Handle : Handles)
			{
				Model.Remove(Handle, Element);
			}
		}
		else if (Roll < StepRollEndBatchAddInstances)
		{
			const TArray<FMassEntityHandle> Handles = PickLiveSubset(MaxBatchSize);
			if (RandomStream.RandRange(0, 1) == 1)
			{
				AddInstances<FTestFragment_SparseInt>(ESparseElement::Int, Handles);
			}
			else
			{
				AddInstances<FTestFragment_SparseIntNonZeroDefault>(ESparseElement::NonZeroInt, Handles);
			}
		}
		else if (Roll < StepRollEndChangeComposition)
		{
			const FMassEntityHandle Handle = PickLive();
			FSparseElementsModel::FEntity& Entity = Model.Entities.FindChecked(Handle);
			if (RandomStream.RandRange(0, 1) == 1)
			{
				if (Entity.bHasFloatFragment)
				{
					EntityManager->RemoveFragmentFromEntity(Handle, FTestFragment_Float::StaticStruct());
				}
				else
				{
					EntityManager->AddFragmentToEntity(Handle, FTestFragment_Float::StaticStruct());
				}
				Entity.bHasFloatFragment = !Entity.bHasFloatFragment;
			}
			else
			{
				if (Entity.bHasTag)
				{
					EntityManager->RemoveTagFromEntity(Handle, FTestTag_A::StaticStruct());
				}
				else
				{
					EntityManager->AddTagToEntity(Handle, FTestTag_A::StaticStruct());
				}
				Entity.bHasTag = !Entity.bHasTag;
			}
			Model.OnArchetypeChanged(Entity);
		}
		else if (Roll < StepRollEndBatchChangeTags)
		{
			// only entities that change archetype, so that the model does not have to say what a change to the same archetype does
			TArray<FMassEntityHandle> Handles = PickLiveSubset(MaxBatchSize);
			const bool bAddTag = RandomStream.RandRange(0, 1) == 1;
			Handles.RemoveAllSwap([this, bAddTag](const FMassEntityHandle Handle)
				{
					return Model.Entities.FindChecked(Handle).bHasTag == bAddTag;
				});
			const FMassTagBitSet Tag(FTestTag_A::StaticStruct());
			EntityManager->BatchChangeTagsForEntities(MakeCollections(Handles), bAddTag ? Tag : FMassTagBitSet(), bAddTag ? FMassTagBitSet() : Tag);
			for (const FMassEntityHandle Handle : Handles)
			{
				FSparseElementsModel::FEntity& Entity = Model.Entities.FindChecked(Handle);
				Entity.bHasTag = bAddTag;
				Model.OnArchetypeChanged(Entity);
			}
		}
		else
		{
			const FMassEntityHandle Handle = PickLive();
			const ESparseElement Fragment = PickFragment();
			const FStructView View = EntityManager->GetMutableSparseElementDataForEntity(GetStruct(Fragment), Handle);
			const bool bHasFragment = Model.Entities.FindChecked(Handle).bHasElement[static_cast<int32>(Fragment)];
			if (View.IsValid() != bHasFragment)
			{
				Fail(Handle, FString::Printf(TEXT("expected the mutable %s data view to be %s"), GetName(Fragment)
					, bHasFragment ? TEXT("valid") : TEXT("invalid")));
			}
			else if (bHasFragment)
			{
				const int32 Value = MakeValue();
				WriteValue(Fragment, View, Value);
				Model.SetValue(Handle, Fragment, Value);
			}
		}
	}

	void Compare()
	{
		for (const TPair<FMassEntityHandle, FSparseElementsModel::FEntity>& Pair : Model.Entities)
		{
			const FMassEntityHandle Handle = Pair.Key;
			if (!EntityManager->IsEntityActive(Handle))
			{
				Fail(Handle, TEXT("the entity is not active"));
				return;
			}
			if (EntityManager->DoesEntityHaveElement(Handle, FTestFragment_Float::StaticStruct()) != Pair.Value.bHasFloatFragment
				|| EntityManager->DoesEntityHaveElement(Handle, FTestTag_A::StaticStruct()) != Pair.Value.bHasTag)
			{
				Fail(Handle, FString::Printf(TEXT("expected the Float fragment: %d and FTestTag_A: %d, observed %d and %d")
					, Pair.Value.bHasFloatFragment, Pair.Value.bHasTag
					, EntityManager->DoesEntityHaveElement(Handle, FTestFragment_Float::StaticStruct())
					, EntityManager->DoesEntityHaveElement(Handle, FTestTag_A::StaticStruct())));
				return;
			}
			for (int32 ElementIndex = 0; ElementIndex < NumSparseElements; ++ElementIndex)
			{
				const ESparseElement Element = static_cast<ESparseElement>(ElementIndex);
				const bool bExpected = Pair.Value.bHasElement[ElementIndex];
				if (EntityManager->DoesEntityHaveElement(Handle, GetStruct(Element)) != bExpected)
				{
					Fail(Handle, FString::Printf(TEXT("expected DoesEntityHaveElement(%s) to be %d"), GetName(Element), bExpected));
					return;
				}
				if (IsFragment(Element))
				{
					const FConstStructView View = EntityManager->GetSparseElementDataForEntity(GetStruct(Element), Handle);
					if (View.IsValid() != bExpected)
					{
						Fail(Handle, FString::Printf(TEXT("expected the %s data view to be %s"), GetName(Element)
							, bExpected ? TEXT("valid") : TEXT("invalid")));
						return;
					}
					if (bExpected && ReadValue(Element, View) != Pair.Value.Values[ElementIndex])
					{
						Fail(Handle, FString::Printf(TEXT("expected %s value %d, got %d"), GetName(Element), Pair.Value.Values[ElementIndex]
							, ReadValue(Element, View)));
						return;
					}
				}
			}
		}

		for (const ESparseElement Fragment : SparseFragments)
		{
			if (!CompareIteration(Fragment))
			{
				return;
			}
		}
	}

	bool CompareIteration(const ESparseElement Fragment)
	{
		TArray<FMassEntityHandle> Expected;
		for (const TPair<FMassEntityHandle, FSparseElementsModel::FEntity>& Pair : Model.Entities)
		{
			if (Pair.Value.bHasElement[static_cast<int32>(Fragment)])
			{
				Expected.Add(Pair.Key);
			}
		}
		const bool bDescending = Model.Variant == ESparseElementsModelVariant::IterationInDescendingIndexOrder;
		Expected.Sort([bDescending](const FMassEntityHandle A, const FMassEntityHandle B)
			{
				return bDescending ? A.Index > B.Index : A.Index < B.Index;
			});

		int32 NumVisited = 0;
		for (UE::Mass::FSparseElementIterator It = EntityManager->CreateSparseElementsIterator(GetStruct(Fragment)); It; ++It, ++NumVisited)
		{
			const FMassEntityHandle Handle = It.GetEntityHandle(*EntityManager);
			if (!Expected.IsValidIndex(NumVisited) || Expected[NumVisited] != Handle)
			{
				Fail(Handle, FString::Printf(TEXT("%s iteration visits entity index %d at position %d, expected %s"), GetName(Fragment)
					, It.GetEntityIndex(), NumVisited
					, Expected.IsValidIndex(NumVisited) ? *Expected[NumVisited].DebugGetDescription() : TEXT("the end")));
				return false;
			}
			const int32 ExpectedValue = Model.Entities.FindChecked(Handle).Values[static_cast<int32>(Fragment)];
			const FStructView View = *It;
			if (!View.IsValid() || ReadValue(Fragment, View) != ExpectedValue)
			{
				Fail(Handle, FString::Printf(TEXT("%s iteration: expected value %d"), GetName(Fragment), ExpectedValue));
				return false;
			}
		}
		if (NumVisited != Expected.Num())
		{
			Fail(FMassEntityHandle(), FString::Printf(TEXT("%s iteration visits %d instances, expected %d"), GetName(Fragment), NumVisited
				, Expected.Num()));
			return false;
		}
		return true;
	}

	void Fail(const FMassEntityHandle Handle, const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d, entity %s: %s"), Seed, StepIndex, *Handle.DebugGetDescription(), *Description);
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	const FMassArchetypeHandle IntsArchetype;
	const FMassArchetypeHandle FloatsIntsArchetype;
	FSparseElementsModel Model;
	FRandomStream RandomStream;
	/** The keys of Model.Entities, for picking by index. */
	TArray<FMassEntityHandle> LiveHandles;
	FSparseElementsRunResult Result;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 LastValue = 0;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::SparseElementsModel
