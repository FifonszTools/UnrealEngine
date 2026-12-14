// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Mass/EntityManager.h"
#include "MassArchetypeData.h"
#include "Math/RandomStream.h"

//-----------------------------------------------------------------------------
// Model-based test of entity compaction and of the chunk layout it works on.
// FCompactionModel states, per live entity, its composition, its shared fragment value, and the values of its fragments and sparse fragment.
// FCompactionDriver applies a seeded random sequence of entity creation and destruction, composition changes, value writes
// and compactions to a real entity manager and to the model, and reports the first step after which the two disagree.
// The model does not say which chunk an entity is in, only what has to hold whichever chunk that is.
//
// The rules the model states:
// - with no archetype groups, entities of one composition are in one archetype, each listed in exactly one of its chunks
// - the entities of a chunk have the same shared fragment value, and no chunk holds more entities than the archetype's chunk capacity
// - no operation on one entity, and no compaction, changes the fragment values, the shared fragment value
//   or the sparse elements of another entity, or of an entity it moves
// - the last chunk of an archetype is never empty
// - an archetype's index of its entities places each one in the chunk, and at the position in it, where the chunk lists the entity
// - after a compaction that is given all the time it needs,
//   each shared fragment value of an archetype has at most one partially filled chunk, so its entities take the fewest chunks they can
// - a compaction that is given no time moves nothing
// - a compaction that moves an entity changes the entity order version of the archetype, one that is given no time leaves it as it was
//
// Not covered: compactions that run out of time part-way, which chunk an entity is created in or moved to,
// the order of entities in a chunk, chunk fragments, empty chunks an archetype keeps before its last chunk, the archetype version,
// compaction concurrent with any other access, distinct shared fragment instances whose addresses hash the same.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::CompactionModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 400;
/** The smallest chunk an archetype can have, so that a few hundred entities take many chunks. */
constexpr int32 ChunkMemorySize = 1024;
/** The largest chunk capacity the driver's entity counts are sized for. */
constexpr int32 MaxEntitiesPerChunk = 32;
/**
 * Entity creation stops at this many live entities.
 * A batch started below it can end above it.
 */
constexpr int32 MaxLiveEntities = 400;
constexpr int32 MaxBatchSize = 40;

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant except StepRollEndCreateOne is the end of its band, which starts where the one before it ends;
 * the rest of the range compacts with no time.
 * With no live entity every roll creates, and at MaxLiveEntities or more a roll in the Create band destroys one entity.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreate = 22;
constexpr int32 StepRollEndDestroyOne = 30;
constexpr int32 StepRollEndDestroyBatch = 42;
constexpr int32 StepRollEndToggleFloat = 54;
constexpr int32 StepRollEndWriteInt = 64;
constexpr int32 StepRollEndAddSparseBatch = 78;
constexpr int32 StepRollEndRemoveSparse = 82;
constexpr int32 StepRollEndCompactFull = 94;
/** The part of the Create band, from its start, that creates one entity and not a batch. */
constexpr int32 StepRollEndCreateOne = 8;
constexpr int32 SharedValues[] = { 10, 20, 30 };
constexpr int32 NumSharedValues = UE_ARRAY_COUNT(SharedValues);

/** The two compositions the driver moves entities between. */
enum class EComposition : uint8
{
	IntLarge,
	IntLargeFloat,
	MAX
};
constexpr int32 NumCompositions = static_cast<int32>(EComposition::MAX);

enum class ECompactionModelVariant : uint8
{
	Reference,
	/** Known-bad: a full compaction packs the entities of an archetype whatever their shared fragment values. */
	SharedValuesMerge,
	/** Known-bad: an entity listed in another chunk after a compaction has a default Int fragment. */
	MovedEntitiesLoseValue,
	/** Known-bad: an entity listed in another chunk after a compaction has no sparse fragment. */
	MovedEntitiesLoseSparseFragment,
	/** Known-bad: a full compaction moves nothing. */
	FullCompactionKeepsLayout,
	/** Known-bad: a compaction given no time leaves at most one partially filled chunk per shared fragment value. */
	NoTimeCompactionSettles,
	/** Known-bad: an entity listed in another chunk after a compaction keeps only the first and the last byte of its Large fragment. */
	MovedEntitiesKeepLargeFragmentEnds,
	/** Known-bad: an archetype's index of its entities places every entity first in its chunk. */
	EntitiesNeverShareChunk,
	/** Known-bad: an archetype's index of its entities places every entity but the first of a chunk in the chunk after it. */
	EntitiesIndexedInNextChunk,
	MAX
};

struct FKnownBadVariant
{
	ECompactionModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ECompactionModelVariant::SharedValuesMerge, TEXT("merging the chunks of different shared fragment values")
		, TEXT("after a full compaction, expected") },
	{ ECompactionModelVariant::MovedEntitiesLoseValue, TEXT("resetting the Int fragment of moved entities"), TEXT("expected Int value") },
	{ ECompactionModelVariant::MovedEntitiesLoseSparseFragment, TEXT("dropping the sparse fragment of moved entities")
		, TEXT("expected the entity's chunk to record a sparse fragment") },
	{ ECompactionModelVariant::FullCompactionKeepsLayout, TEXT("whose full compaction moves nothing")
		, TEXT("expected the compaction to leave every entity in its chunk") },
	{ ECompactionModelVariant::NoTimeCompactionSettles, TEXT("whose compaction with no time compacts")
		, TEXT("several partially filled chunks after the compaction") },
	{ ECompactionModelVariant::MovedEntitiesKeepLargeFragmentEnds, TEXT("resetting all but the ends of the Large fragment of moved entities")
		, TEXT("of the Large fragment to be") },
	{ ECompactionModelVariant::EntitiesNeverShareChunk, TEXT("indexing every entity as the first of its chunk")
		, TEXT("of the chunk that lists it") },
	{ ECompactionModelVariant::EntitiesIndexedInNextChunk, TEXT("indexing the entities after a chunk's first in the next chunk")
		, TEXT("of the chunk that lists it") },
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
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(ECompactionModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FCompactionModel
{
	struct FEntity
	{
		EComposition Composition = EComposition::IntLarge;
		int32 SharedValueIndex = 0;
		int32 IntValue = 0;
		/** The value of the Float fragment while the composition has one. */
		int32 FloatValue = 0;
		/** The byte every element of the Large fragment holds, or only the first and the last while bLargeFragmentEndsOnly is set. */
		uint8 LargeFill = 0;
		/** Every element of the Large fragment but the first and the last holds 0. */
		bool bLargeFragmentEndsOnly = false;
		bool bHasSparseFragment = false;
		int32 SparseValue = 0;
	};

	/** What the generated sequence exercised. */
	struct FCoverage
	{
		int32 NumFullCompactionsThatChangedLayout = 0;
		/** Full compactions after which the shared fragment values of an archetype took more chunks than its entities would without them. */
		int32 NumFullCompactionsKeepingSharedValuesApart = 0;
		/** The most partially filled chunks one shared fragment value had before a full compaction. */
		int32 MaxPartialChunksBeforeFullCompaction = 0;
		/** Chunks a compaction emptied that have a chunk with entities after them. */
		int32 NumInnerChunksEmptied = 0;
		/** Entities in another chunk after a compaction than before it. */
		int32 NumMovedEntities = 0;
		int32 NumMovedEntitiesWithSparseFragment = 0;
		/** Compactions given no time while a shared fragment value had several partially filled chunks. */
		int32 NumNoTimeCompactionsOfUnsettledLayout = 0;
		int32 NumCompositionChanges = 0;
		int32 MaxNumChunks = 0;
	};

	TMap<FMassEntityHandle, FEntity> Entities;
	FCoverage Coverage;
	const ECompactionModelVariant Variant = ECompactionModelVariant::Reference;

	explicit FCompactionModel(const ECompactionModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	void OnMovedByCompaction(const FMassEntityHandle Handle)
	{
		FEntity& Entity = Entities.FindChecked(Handle);
		++Coverage.NumMovedEntities;
		Coverage.NumMovedEntitiesWithSparseFragment += Entity.bHasSparseFragment ? 1 : 0;
		if (Variant == ECompactionModelVariant::MovedEntitiesLoseValue)
		{
			Entity.IntValue = 0;
		}
		if (Variant == ECompactionModelVariant::MovedEntitiesLoseSparseFragment)
		{
			Entity.bHasSparseFragment = false;
		}
		if (Variant == ECompactionModelVariant::MovedEntitiesKeepLargeFragmentEnds)
		{
			Entity.bLargeFragmentEndsOnly = true;
		}
	}
};

struct FCompactionRunResult
{
	/** Empty when the entity manager agreed with the model after every step. */
	FString Mismatch;
	FCompactionModel::FCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FCompactionRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("runs full compactions that move entities")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumFullCompactionsThatChangedLayout > 0; } },
	{ TEXT("runs full compactions that cannot merge the chunks of different shared fragment values")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumFullCompactionsKeepingSharedValuesApart > 0; } },
	{ TEXT("runs a full compaction while a shared fragment value has three partially filled chunks")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.MaxPartialChunksBeforeFullCompaction >= 3; } },
	{ TEXT("has a compaction empty a chunk that is not the last one")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumInnerChunksEmptied > 0; } },
	{ TEXT("has compactions move entities")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumMovedEntities > 0; } },
	{ TEXT("has compactions move entities that have a sparse fragment")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumMovedEntitiesWithSparseFragment > 0; } },
	{ TEXT("runs a compaction with no time while there is something to compact")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumNoTimeCompactionsOfUnsettledLayout > 0; } },
	{ TEXT("changes the composition of entities")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.NumCompositionChanges > 0; } },
	{ TEXT("spreads the entities over many chunks")
		, [](const FCompactionRunResult& Result) { return Result.Coverage.MaxNumChunks >= 12; } },
};

/** Applies one seeded operation sequence to an entity manager and to the model. */
struct FCompactionDriver
{
	/** The entities of each chunk of an archetype that has any, in chunk order. */
	using FChunkList = TArray<TArray<FMassEntityHandle>>;

	FCompactionDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const int32 InSeed, const ECompactionModelVariant Variant)
		: EntityManager(InEntityManager)
		, Model(Variant)
		, RandomStream(InSeed)
		, Seed(InSeed)
	{
		FMassArchetypeCreationParams CreationParams;
		CreationParams.ChunkMemorySize = ChunkMemorySize;
		const UScriptStruct* FragmentTypes[] = {
			FTestFragment_Int::StaticStruct(),
			FTestFragment_Large::StaticStruct(),
			FTestFragment_Float::StaticStruct()
		};
		for (int32 ValueIndex = 0; ValueIndex < NumSharedValues; ++ValueIndex)
		{
			SharedFragmentValues[ValueIndex].Add(EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(SharedValues[ValueIndex]));
			SharedFragmentValues[ValueIndex].Sort();
		}

		// created with the shared fragment type, since the archetype that entity creation derives for shared fragment values
		// from one that lacks the type does not take that archetype's chunk size
		for (int32 CompositionIndex = 0; CompositionIndex < NumCompositions; ++CompositionIndex)
		{
			const FMassArchetypeHandle WithoutSharedFragment = EntityManager->CreateArchetype(MakeArrayView(FragmentTypes, 2 + CompositionIndex)
				, CreationParams);
			Archetypes[CompositionIndex] = EntityManager->GetOrCreateSuitableArchetype(WithoutSharedFragment, SharedFragmentValues[0].GetBitSet()
				, CreationParams);
		}
	}

	FCompactionRunResult Run()
	{
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Step();
			Compare();
		}

		// destroys every entity of the run, which has to leave its archetypes without chunks for the next run on the entity manager
		EntityManager->BatchDestroyEntities(LiveHandles);
		Model.Entities.Reset();
		LiveHandles.Reset();
		bCleanedUp = true;
		if (Result.Mismatch.IsEmpty())
		{
			Compare();
		}

		Result.Coverage = Model.Coverage;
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

	/** Never 0, so that a written value differs from a default constructed fragment. */
	int32 MakeValue()
	{
		return ++LastValue;
	}

	void Create(const int32 Count)
	{
		const EComposition Composition = static_cast<EComposition>(RandomStream.RandRange(0, NumCompositions - 1));
		const int32 SharedValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
		const FMassArchetypeHandle& Archetype = Archetypes[static_cast<int32>(Composition)];
		TArray<FMassEntityHandle> NewHandles;
		if (Count == 1)
		{
			NewHandles.Add(EntityManager->CreateEntity(Archetype, SharedFragmentValues[SharedValueIndex]));
		}
		else
		{
			EntityManager->BatchCreateEntities(Archetype, SharedFragmentValues[SharedValueIndex], Count, NewHandles);
		}
		for (const FMassEntityHandle Handle : NewHandles)
		{
			FCompactionModel::FEntity& Entity = Model.Entities.Add(Handle);
			Entity.Composition = Composition;
			Entity.SharedValueIndex = SharedValueIndex;
			Entity.IntValue = MakeValue();
			EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value = Entity.IntValue;
			// never 0, which is what a default constructed Large fragment is filled with
			Entity.LargeFill = static_cast<uint8>(MakeValue() % MAX_uint8 + 1);
			EntityManager->GetFragmentDataChecked<FTestFragment_Large>(Handle) = FTestFragment_Large(Entity.LargeFill);
			if (Composition == EComposition::IntLargeFloat)
			{
				WriteFloat(Handle, Entity);
			}
		}
		LiveHandles.Append(NewHandles);
	}

	void WriteFloat(const FMassEntityHandle Handle, FCompactionModel::FEntity& Entity)
	{
		Entity.FloatValue = MakeValue();
		EntityManager->GetFragmentDataChecked<FTestFragment_Float>(Handle).Value = static_cast<float>(Entity.FloatValue);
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
			Model.Entities.Remove(Handle);
			LiveHandles.RemoveSingleSwap(Handle, EAllowShrinking::No);
		}
	}

	/** @return the chunks of the archetype the entities of Composition are in, or nothing while there is no such entity. */
	FChunkList ListChunks(const EComposition Composition) const
	{
		FChunkList Chunks;
		for (const TPair<FMassEntityHandle, FCompactionModel::FEntity>& Pair : Model.Entities)
		{
			if (Pair.Value.Composition == Composition)
			{
				FMassEntityManager::ForEachArchetypeChunkEntityList(EntityManager->GetArchetypeForEntity(Pair.Key)
					, [&Chunks](const TConstArrayView<FMassEntityHandle> Entities)
					{
						if (Entities.Num() > 0)
						{
							Chunks.Emplace(Entities);
						}
					});
				break;
			}
		}
		return Chunks;
	}

	int32 GetEntitiesPerChunk(const EComposition Composition) const
	{
		for (const TPair<FMassEntityHandle, FCompactionModel::FEntity>& Pair : Model.Entities)
		{
			if (Pair.Value.Composition == Composition)
			{
				return FMassArchetypeHelper::ArchetypeDataFromHandleChecked(EntityManager->GetArchetypeForEntity(Pair.Key)).GetNumEntitiesPerChunk();
			}
		}
		return 0;
	}

	const FMassArchetypeData& GetArchetypeData(const int32 CompositionIndex) const
	{
		return FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetypes[CompositionIndex]);
	}

	/**
	 * @param Handle A model entity that is in the archetype of its composition.
	 * @return the index of the entity's chunk among all the chunks of its archetype, empty ones included.
	 */
	int32 GetChunkIndex(const FMassEntityHandle Handle) const
	{
		const FMassArchetypeData& ArchetypeData = GetArchetypeData(static_cast<int32>(Model.Entities.FindChecked(Handle).Composition));
		return ArchetypeData.GetInternalIndexForEntityChecked(Handle.Index) / ArchetypeData.GetNumEntitiesPerChunk();
	}

	/** @return the largest number of partially filled chunks one shared fragment value has in Chunks. */
	int32 GetMaxPartialChunksPerSharedValue(const FChunkList& Chunks, const int32 EntitiesPerChunk) const
	{
		int32 NumPartialChunks[NumSharedValues] = {};
		int32 MaxPartialChunks = 0;
		for (const TArray<FMassEntityHandle>& Chunk : Chunks)
		{
			if (Chunk.Num() < EntitiesPerChunk)
			{
				// every caller has checked that the entities of a chunk have one shared fragment value
				const int32 NumPartial = ++NumPartialChunks[Model.Entities.FindChecked(Chunk[0]).SharedValueIndex];
				MaxPartialChunks = FMath::Max(MaxPartialChunks, NumPartial);
			}
		}
		return MaxPartialChunks;
	}

	void Compact(const bool bFull)
	{
		FChunkList ChunksBefore[NumCompositions];
		uint32 EntityOrderVersionsBefore[NumCompositions];
		int32 MaxPartialChunksBefore = 0;
		for (int32 CompositionIndex = 0; CompositionIndex < NumCompositions; ++CompositionIndex)
		{
			const EComposition Composition = static_cast<EComposition>(CompositionIndex);
			ChunksBefore[CompositionIndex] = ListChunks(Composition);
			EntityOrderVersionsBefore[CompositionIndex] = GetArchetypeData(CompositionIndex).GetEntityOrderVersion();
			MaxPartialChunksBefore = FMath::Max(MaxPartialChunksBefore
				, GetMaxPartialChunksPerSharedValue(ChunksBefore[CompositionIndex], GetEntitiesPerChunk(Composition)));
		}
		TMap<FMassEntityHandle, int32> ChunkIndicesBefore;
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			ChunkIndicesBefore.Add(Handle, GetChunkIndex(Handle));
		}
		Model.Coverage.NumNoTimeCompactionsOfUnsettledLayout += (!bFull && MaxPartialChunksBefore > 1) ? 1 : 0;
		if (bFull)
		{
			Model.Coverage.MaxPartialChunksBeforeFullCompaction = FMath::Max(Model.Coverage.MaxPartialChunksBeforeFullCompaction
				, MaxPartialChunksBefore);
		}

		EntityManager->DoEntityCompaction(bFull ? TNumericLimits<double>::Max() : 0.0);

		bool bLayoutChanged = false;
		bool bSharedValuesKeptApart = false;
		for (int32 CompositionIndex = 0; CompositionIndex < NumCompositions; ++CompositionIndex)
		{
			const EComposition Composition = static_cast<EComposition>(CompositionIndex);
			const int32 EntitiesPerChunk = GetEntitiesPerChunk(Composition);
			const FChunkList ChunksAfter = ListChunks(Composition);
			bLayoutChanged |= ChunksAfter != ChunksBefore[CompositionIndex];

			TSet<int32> ChunkIndicesUsedBefore;
			for (const TArray<FMassEntityHandle>& Chunk : ChunksBefore[CompositionIndex])
			{
				ChunkIndicesUsedBefore.Add(ChunkIndicesBefore.FindChecked(Chunk[0]));
			}
			TSet<int32> ChunkIndicesUsedAfter;
			int32 LastChunkIndexUsedAfter = INDEX_NONE;
			bool bMovedEntities = false;
			int32 NumEntitiesPerSharedValue[NumSharedValues] = {};
			int32 NumEntities = 0;
			for (const TArray<FMassEntityHandle>& Chunk : ChunksAfter)
			{
				for (const FMassEntityHandle Handle : Chunk)
				{
					const FCompactionModel::FEntity* Entity = Model.Entities.Find(Handle);
					if (Entity == nullptr || Entity->Composition != Composition
						|| EntityManager->GetArchetypeForEntity(Handle) != Archetypes[CompositionIndex])
					{
						Fail(Handle, TEXT("the compaction lists an entity its archetype did not hold"));
						return;
					}
					if (Entity->SharedValueIndex != Model.Entities.FindChecked(Chunk[0]).SharedValueIndex)
					{
						Fail(Handle, TEXT("a chunk lists entities of different shared fragment values after the compaction"));
						return;
					}
					const int32 ChunkIndex = GetChunkIndex(Handle);
					ChunkIndicesUsedAfter.Add(ChunkIndex);
					LastChunkIndexUsedAfter = FMath::Max(LastChunkIndexUsedAfter, ChunkIndex);
					if (ChunkIndicesBefore.FindChecked(Handle) != ChunkIndex)
					{
						bMovedEntities = true;
						Model.OnMovedByCompaction(Handle);
					}
					++NumEntitiesPerSharedValue[Entity->SharedValueIndex];
					++NumEntities;
				}
			}
			for (const int32 ChunkIndex : ChunkIndicesUsedBefore)
			{
				Model.Coverage.NumInnerChunksEmptied += (ChunkIndex < LastChunkIndexUsedAfter && !ChunkIndicesUsedAfter.Contains(ChunkIndex)) ? 1 : 0;
			}

			const bool bEntityOrderVersionChanged = GetArchetypeData(CompositionIndex).GetEntityOrderVersion()
				!= EntityOrderVersionsBefore[CompositionIndex];
			if (bMovedEntities && !bEntityOrderVersionChanged)
			{
				Fail(FMassEntityHandle(), TEXT("the compaction moved entities and left the entity order version of their archetype as it was"));
				return;
			}
			if (!bFull && bEntityOrderVersionChanged)
			{
				Fail(FMassEntityHandle(), TEXT("a compaction given no time changed the entity order version of an archetype"));
				return;
			}

			const bool bExpectSettled = bFull || Model.Variant == ECompactionModelVariant::NoTimeCompactionSettles;
			if (bExpectSettled && GetMaxPartialChunksPerSharedValue(ChunksAfter, EntitiesPerChunk) > 1)
			{
				Fail(FMassEntityHandle(), TEXT("a shared fragment value has several partially filled chunks after the compaction"));
				return;
			}
			if (bFull && EntitiesPerChunk > 0)
			{
				int32 NumChunksPerSharedValue = 0;
				for (const int32 NumOfValue : NumEntitiesPerSharedValue)
				{
					NumChunksPerSharedValue += FMath::DivideAndRoundUp(NumOfValue, EntitiesPerChunk);
				}
				const int32 NumChunksMerged = FMath::DivideAndRoundUp(NumEntities, EntitiesPerChunk);
				bSharedValuesKeptApart |= NumChunksPerSharedValue > NumChunksMerged;
				const int32 ExpectedNumChunks = Model.Variant == ECompactionModelVariant::SharedValuesMerge ? NumChunksMerged
					: NumChunksPerSharedValue;
				if (ChunksAfter.Num() != ExpectedNumChunks)
				{
					Fail(FMassEntityHandle(), FString::Printf(TEXT("%d entities take %d chunks of %d after a full compaction, expected %d")
						, NumEntities, ChunksAfter.Num(), EntitiesPerChunk, ExpectedNumChunks));
					return;
				}
			}
		}

		Model.Coverage.NumFullCompactionsThatChangedLayout += (bFull && bLayoutChanged) ? 1 : 0;
		Model.Coverage.NumFullCompactionsKeepingSharedValuesApart += bSharedValuesKeptApart ? 1 : 0;
		const bool bExpectSameLayout = !bFull || Model.Variant == ECompactionModelVariant::FullCompactionKeepsLayout;
		if (bExpectSameLayout && bLayoutChanged)
		{
			Fail(FMassEntityHandle(), TEXT("expected the compaction to leave every entity in its chunk"));
		}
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
		else if (Roll < StepRollEndToggleFloat)
		{
			const FMassEntityHandle Handle = PickLive();
			FCompactionModel::FEntity& Entity = Model.Entities.FindChecked(Handle);
			if (Entity.Composition == EComposition::IntLarge)
			{
				EntityManager->AddFragmentToEntity(Handle, FTestFragment_Float::StaticStruct());
				Entity.Composition = EComposition::IntLargeFloat;
				WriteFloat(Handle, Entity);
			}
			else
			{
				EntityManager->RemoveFragmentFromEntity(Handle, FTestFragment_Float::StaticStruct());
				Entity.Composition = EComposition::IntLarge;
			}
			++Model.Coverage.NumCompositionChanges;
		}
		else if (Roll < StepRollEndWriteInt)
		{
			const FMassEntityHandle Handle = PickLive();
			const int32 Value = MakeValue();
			EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value = Value;
			Model.Entities.FindChecked(Handle).IntValue = Value;
		}
		else if (Roll < StepRollEndAddSparseBatch)
		{
			for (const FMassEntityHandle Handle : PickLiveSubset(MaxBatchSize))
			{
				const FStructView View = EntityManager->AddSparseElementToEntity(Handle, FTestFragment_SparseInt::StaticStruct());
				if (!View.IsValid())
				{
					Fail(Handle, TEXT("AddSparseElementToEntity returns no fragment"));
					return;
				}
				const int32 Value = MakeValue();
				View.Get<FTestFragment_SparseInt>().Value = Value;
				FCompactionModel::FEntity& Entity = Model.Entities.FindChecked(Handle);
				Entity.bHasSparseFragment = true;
				Entity.SparseValue = Value;
			}
		}
		else if (Roll < StepRollEndRemoveSparse)
		{
			const FMassEntityHandle Handle = PickLive();
			EntityManager->RemoveSparseElementFromEntity(Handle, FTestFragment_SparseInt::StaticStruct());
			Model.Entities.FindChecked(Handle).bHasSparseFragment = false;
		}
		else if (Roll < StepRollEndCompactFull)
		{
			Compact(/*bFull=*/true);
		}
		else
		{
			Compact(/*bFull=*/false);
		}
	}

	void Compare()
	{
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}

		// the walk over the chunk lists below starts from the archetype of a model entity
		for (const TPair<FMassEntityHandle, FCompactionModel::FEntity>& Pair : Model.Entities)
		{
			if (!EntityManager->IsEntityActive(Pair.Key))
			{
				Fail(Pair.Key, TEXT("the entity is not active"));
				return;
			}
			if (EntityManager->GetArchetypeForEntity(Pair.Key) != Archetypes[static_cast<int32>(Pair.Value.Composition)])
			{
				Fail(Pair.Key, TEXT("the entity is not in the archetype of its composition"));
				return;
			}
		}

		// the chunk lists first: the fragment reads below go through the archetype's index of its entities, which this validates
		int32 NumChunks = 0;
		for (int32 CompositionIndex = 0; CompositionIndex < NumCompositions; ++CompositionIndex)
		{
			const EComposition Composition = static_cast<EComposition>(CompositionIndex);
			const int32 EntitiesPerChunk = GetEntitiesPerChunk(Composition);
			if (EntitiesPerChunk > MaxEntitiesPerChunk)
			{
				Fail(FMassEntityHandle(), FString::Printf(TEXT("the archetype holds %d entities per chunk, the test is sized for %d at most")
					, EntitiesPerChunk, MaxEntitiesPerChunk));
				return;
			}
			const FChunkList Chunks = ListChunks(Composition);
			NumChunks += Chunks.Num();
			TSet<FMassEntityHandle> Listed;
			int32 ChunkIndex = INDEX_NONE;
			for (const TArray<FMassEntityHandle>& Chunk : Chunks)
			{
				if (Chunk.Num() > EntitiesPerChunk)
				{
					Fail(Chunk[0], FString::Printf(TEXT("a chunk lists %d entities, more than the %d a chunk holds"), Chunk.Num(), EntitiesPerChunk));
					return;
				}
				const int32 PreviousChunkIndex = ChunkIndex;
				for (int32 Position = 0; Position < Chunk.Num(); ++Position)
				{
					const FMassEntityHandle Handle = Chunk[Position];
					const FCompactionModel::FEntity* Entity = Model.Entities.Find(Handle);
					bool bAlreadyListed = false;
					Listed.Add(Handle, &bAlreadyListed);
					if (Entity == nullptr || Entity->Composition != Composition || bAlreadyListed)
					{
						Fail(Handle, TEXT("a chunk lists an entity that is destroyed, of another composition, or listed already"));
						return;
					}
					if (Entity->SharedValueIndex != Model.Entities.FindChecked(Chunk[0]).SharedValueIndex)
					{
						Fail(Handle, TEXT("a chunk lists entities of different shared fragment values"));
						return;
					}
					// chunks are listed in the order the archetype holds them and the entities of one in the order of their positions
					const int32 IndexInArchetype = GetArchetypeData(CompositionIndex).GetInternalIndexForEntityChecked(Handle.Index);
					const int32 ExpectedPosition = Model.Variant == ECompactionModelVariant::EntitiesNeverShareChunk ? 0 : Position;
					if (Position == 0)
					{
						ChunkIndex = IndexInArchetype / EntitiesPerChunk;
					}
					const bool bExpectNextChunk = Position > 0 && Model.Variant == ECompactionModelVariant::EntitiesIndexedInNextChunk;
					const int32 ExpectedChunkIndex = ChunkIndex + (bExpectNextChunk ? 1 : 0);
					// no known-bad variant reaches the order of the listed chunks
					if (IndexInArchetype % EntitiesPerChunk != ExpectedPosition || IndexInArchetype / EntitiesPerChunk != ExpectedChunkIndex
						|| ChunkIndex <= PreviousChunkIndex)
					{
						Fail(Handle, FString::Printf(TEXT("expected the archetype to index the entity at position %d of the chunk that lists it,")
							TEXT(" chunk %d, after chunk %d, got position %d of chunk %d"), ExpectedPosition, ExpectedChunkIndex, PreviousChunkIndex
							, IndexInArchetype % EntitiesPerChunk, IndexInArchetype / EntitiesPerChunk));
						return;
					}
				}
			}
			int32 NumOfComposition = 0;
			for (const TPair<FMassEntityHandle, FCompactionModel::FEntity>& Pair : Model.Entities)
			{
				NumOfComposition += Pair.Value.Composition == Composition ? 1 : 0;
			}
			if (Listed.Num() != NumOfComposition)
			{
				Fail(FMassEntityHandle(), FString::Printf(TEXT("the chunks list %d entities, expected %d"), Listed.Num(), NumOfComposition));
				return;
			}
		}
		Model.Coverage.MaxNumChunks = FMath::Max(Model.Coverage.MaxNumChunks, NumChunks);

		int32 LastChunkIndicesUsed[NumCompositions];
		for (int32& LastChunkIndexUsed : LastChunkIndicesUsed)
		{
			LastChunkIndexUsed = INDEX_NONE;
		}
		for (const TPair<FMassEntityHandle, FCompactionModel::FEntity>& Pair : Model.Entities)
		{
			const FMassEntityHandle Handle = Pair.Key;
			const FCompactionModel::FEntity& Entity = Pair.Value;
			const int32 CompositionIndex = static_cast<int32>(Entity.Composition);
			LastChunkIndicesUsed[CompositionIndex] = FMath::Max(LastChunkIndicesUsed[CompositionIndex], GetChunkIndex(Handle));
			const FTestFragment_Int* IntFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(Handle);
			if (IntFragment == nullptr || IntFragment->Value != Entity.IntValue)
			{
				Fail(Handle, FString::Printf(TEXT("expected Int value %d, got %d"), Entity.IntValue, IntFragment ? IntFragment->Value : 0));
				return;
			}
			const FTestFragment_Float* FloatFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(Handle);
			const bool bHasFloat = FloatFragment != nullptr;
			if (bHasFloat != (Entity.Composition == EComposition::IntLargeFloat))
			{
				Fail(Handle, FString::Printf(TEXT("expected the entity to have a Float fragment: %d"), !bHasFloat));
				return;
			}
			if (bHasFloat && FloatFragment->Value != static_cast<float>(Entity.FloatValue))
			{
				Fail(Handle, FString::Printf(TEXT("expected Float value %d, got %f"), Entity.FloatValue, FloatFragment->Value));
				return;
			}
			const FTestFragment_Large* LargeFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Large>(Handle);
			if (LargeFragment == nullptr)
			{
				Fail(Handle, TEXT("expected the entity to have a Large fragment"));
				return;
			}
			const int32 NumLargeBytes = UE_ARRAY_COUNT(LargeFragment->Value);
			for (int32 ByteIndex = 0; ByteIndex < NumLargeBytes; ++ByteIndex)
			{
				const bool bIsEnd = ByteIndex == 0 || ByteIndex == NumLargeBytes - 1;
				const uint8 ExpectedByte = (Entity.bLargeFragmentEndsOnly && !bIsEnd) ? 0 : Entity.LargeFill;
				if (LargeFragment->Value[ByteIndex] != ExpectedByte)
				{
					Fail(Handle, FString::Printf(TEXT("expected byte %d of the Large fragment to be %d, got %d"), ByteIndex, ExpectedByte
						, LargeFragment->Value[ByteIndex]));
					return;
				}
			}
			const FTestSharedFragment_Int* SharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(Handle);
			if (SharedFragment == nullptr || SharedFragment->Value != SharedValues[Entity.SharedValueIndex])
			{
				Fail(Handle, FString::Printf(TEXT("expected shared fragment value %d, got %d"), SharedValues[Entity.SharedValueIndex]
					, SharedFragment ? SharedFragment->Value : 0));
				return;
			}
			// the chunk's record of the entity's sparse elements is what a compaction moves, the fragment's storage is keyed by entity
			if (EntityManager->DoesEntityHaveElement(Handle, FTestFragment_SparseInt::StaticStruct()) != Entity.bHasSparseFragment)
			{
				Fail(Handle, FString::Printf(TEXT("expected the entity's chunk to record a sparse fragment for it: %d"), Entity.bHasSparseFragment));
				return;
			}
			// no known-bad variant reaches this one: a model that is wrong about a sparse fragment is reported by the check above
			const FConstStructView SparseView = EntityManager->GetSparseElementDataForEntity(FTestFragment_SparseInt::StaticStruct(), Handle);
			if (SparseView.IsValid() != Entity.bHasSparseFragment)
			{
				Fail(Handle, FString::Printf(TEXT("expected the entity to have a sparse fragment: %d"), Entity.bHasSparseFragment));
				return;
			}
			if (Entity.bHasSparseFragment && SparseView.Get<const FTestFragment_SparseInt>().Value != Entity.SparseValue)
			{
				Fail(Handle, FString::Printf(TEXT("expected sparse fragment value %d, got %d"), Entity.SparseValue
					, SparseView.Get<const FTestFragment_SparseInt>().Value));
				return;
			}
		}
		for (int32 CompositionIndex = 0; CompositionIndex < NumCompositions; ++CompositionIndex)
		{
			const int32 NumChunksOfArchetype = GetArchetypeData(CompositionIndex).GetChunkCount();
			if (NumChunksOfArchetype != LastChunkIndicesUsed[CompositionIndex] + 1)
			{
				Fail(FMassEntityHandle(), FString::Printf(TEXT("an archetype has %d chunks, the last one with entities is at index %d")
					, NumChunksOfArchetype, LastChunkIndicesUsed[CompositionIndex]));
				return;
			}
		}
	}

	void Fail(const FMassEntityHandle Handle, const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			const FString Where = bCleanedUp ? FString(TEXT("after the cleanup")) : FString::Printf(TEXT("step %d"), StepIndex);
			Result.Mismatch = FString::Printf(TEXT("seed %d, %s, entity %s: %s"), Seed, *Where, *Handle.DebugGetDescription(), *Description);
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	/** The archetype of each composition. */
	FMassArchetypeHandle Archetypes[NumCompositions];
	FMassArchetypeSharedFragmentValues SharedFragmentValues[NumSharedValues];
	FCompactionModel Model;
	FRandomStream RandomStream;
	/** The keys of Model.Entities, for picking by index. */
	TArray<FMassEntityHandle> LiveHandles;
	FCompactionRunResult Result;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 LastValue = 0;
	bool bCleanedUp = false;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::CompactionModel
