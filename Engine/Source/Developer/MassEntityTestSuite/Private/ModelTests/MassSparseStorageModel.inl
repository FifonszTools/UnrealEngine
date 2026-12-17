// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#pragma once

#include "Containers/BitArray.h"
#include "HAL/IConsoleManager.h"
#include "Mass/Element.h"
#include "Mass/EntityHandle.h"
#include "Mass/SparseElementsStorage.h"
#include "Math/RandomStream.h"
#include "Misc/Optional.h"
#include "Misc/ScopedCVar.h"
#include "StructUtils/StructArrayView.h"

#if WITH_MASSENTITY_DEBUG

//-----------------------------------------------------------------------------
// Model-based test of the bookkeeping of FSparseElementsStorage, driven without an entity manager.
// FSparseStorageModel states, per sparse fragment type, which entity indices have an element and its value, the chunks that hold them,
// the chunks parked for reuse and the number of slots of the chunk array.
// FSparseStorageDriver applies a seeded random sequence of adds, removals, type configurations, pool drops, changes of the spare chunk limit
// and iterations with changes made between two steps to a real storage and to the model, and reports the first step after which they disagree.
//
// The rules the model states:
// - an element's chunk is the one at its entity index divided by the pool's elements per chunk,
//   which a configuration rounds down to a power of two
// - a chunk leaves its pool when it loses its last element: it is parked while the pool has fewer parked chunks than
//   mass.sparse.MaxSpareChunksPerPool and freed otherwise
// - setting the limit below the parked chunks of a pool frees none of them
// - a chunk that needs initializing while the pool has parked chunks is at the address of one of them
// - the chunk array has one slot more than the highest chunk index the pool has hosted
// - a chunk is allocated with the alignment of the element type
// - the element count and the getters report exactly the elements added and not removed
// - adding an element an entity index has keeps its value, adding one it lacks gives the default value, adding an instance overwrites
// - an element is not counted and not returned by the getters while a removal runs its destructor
// - dropping a pool and deinitializing the storage run the destructor of every element once
// - an iterator step goes to the lowest entity index past the iterator's position that has an element, whenever that element was added,
//   and exhausts the iterator when there is none; an exhausted iterator stays exhausted
// - an iterator is valid while it is not exhausted and the pool has a chunk at its position
// - ForEachElement calls once for each element of the type, in the order of the entity indices, with that entity index and the element's address
//
// Pinned as current behaviour, not contract:
// - a configuration raises the elements per chunk to 32
// - an element's address is its chunk's memory plus its index in the chunk times the element size, for as long as the element exists
// - configuring a type whose pool has no chunks frees the pool's parked chunks and resets its chunk array
// - a pool that was dropped comes back with the default elements per chunk
// - RemoveEntity removes the elements of the given types only
// - of several instances given for one entity index in one call the last is kept
//
// Not covered: handles whose serial number differs from the one an element was added with.
// The storage keys elements by entity index alone, so such a handle reads and writes the element of the entity now using the index,
// and the driver gives every handle the same serial number.
// Also not covered: how often an element is constructed, since no sparse fragment type of both suites counts it
// (a default value that zeroed memory does not read as stands in for it), the bytes a pool allocates, which the storage does not expose,
// BatchAddElementToEntities and BatchRemoveElementFromEntities, which MassCore does not export, sparse tags,
// the state a moved payload is left in, the count and the getters during destructors run by a pool drop or a deinitialization,
// calls into the storage from an element's destructor other than the count and the getters, configuring a type whose pool has chunks,
// pool creation, configuration and drops while an iterator exists, element views of an iterator position that has no element,
// calls into the storage from a ForEachElement callable,
// access from several threads,
// a storage that frees a parked chunk and gets the same block back from the allocator, which the address comparison cannot tell from reuse.
//
// Assumes mass.sparse.MaxSpareChunksPerPool can be set: a value set from the console outranks the driver's and fails the run before its first step.
// Assumes a type that is not configured has 128 elements per chunk, which the driver reads from FTypeConfig: another count fails the run there too.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::SparseStorageModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 800;
/** Picked entity indices run from 1 to one less than this, which is four chunks of the default size and sixteen of the smallest. */
constexpr int32 NumEntityIndices = 512;
/** The elements per chunk of a type that is not configured, which the driver compares with FTypeConfig's before its first step. */
constexpr int32 DefaultElementsPerChunk = 128;
/** The smallest element count FTypeConfig::SetElementsPerChunk sets, raising any request below it. */
constexpr int32 MinElementsPerChunk = 32;
constexpr int32 MaxAddRunLength = 48;
constexpr int32 MaxRemoveRunLength = 160;
constexpr int32 MaxSpareLimit = 3;
constexpr const TCHAR* SpareLimitName = TEXT("mass.sparse.MaxSpareChunksPerPool");
/** Names the driver's value of the variable among the temporary values other scopes give it. */
constexpr const TCHAR* SpareLimitTag = TEXT("MassSparseStorageModel");
/** What the driver asks FTypeConfig::SetElementsPerChunk for. */
constexpr int32 RequestedChunkSizes[] = { 1, 32, 33, 48, 64, 100, 127, 128, 200, 256 };

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range iterates a type with changes.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndAddOne = 12;
constexpr int32 StepRollEndAddRun = 22;
constexpr int32 StepRollEndAddInstances = 32;
constexpr int32 StepRollEndRemoveOne = 40;
constexpr int32 StepRollEndRemoveRun = 52;
constexpr int32 StepRollEndRemoveEntityRun = 59;
constexpr int32 StepRollEndWriteValue = 62;
constexpr int32 StepRollEndSetSpareLimit = 69;
constexpr int32 StepRollEndConfigure = 76;
constexpr int32 StepRollEndDropPools = 81;
constexpr int32 StepRollEndDeinitialize = 82;

enum class EElement : uint8
{
	Int,
	/** A fragment whose default constructed value is not what zeroed memory reads as. */
	NonZeroInt,
	/** A fragment aligned past the allocator's default. */
	OverAligned,
	/** A fragment without a value whose destructor reports to the driver. */
	DestructorHook,
	MAX
};
constexpr int32 NumElementTypes = static_cast<int32>(EElement::MAX);
/** The first this many of EElement hold a number. */
constexpr int32 NumValueElementTypes = 3;

static TNotNull<const UScriptStruct*> GetStruct(const EElement Element)
{
	switch (Element)
	{
	case EElement::Int: return FTestFragment_SparseInt::StaticStruct();
	case EElement::NonZeroInt: return FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	case EElement::OverAligned: return FTestFragment_SparseOverAligned::StaticStruct();
	case EElement::DestructorHook: return FTestFragment_SparseDestructorHook::StaticStruct();
	default: checkNoEntry(); return FTestFragment_SparseInt::StaticStruct();
	}
}

static const TCHAR* GetName(const EElement Element)
{
	switch (Element)
	{
	case EElement::Int: return TEXT("SparseInt");
	case EElement::NonZeroInt: return TEXT("SparseIntNonZeroDefault");
	case EElement::OverAligned: return TEXT("SparseOverAligned");
	case EElement::DestructorHook: return TEXT("SparseDestructorHook");
	default: checkNoEntry(); return TEXT("");
	}
}

static bool HasValue(const EElement Element)
{
	return static_cast<int32>(Element) < NumValueElementTypes;
}

/** @return the value a default constructed instance holds, 0 for the type without one. */
static int32 GetDefaultValue(const EElement Element)
{
	switch (Element)
	{
	case EElement::Int: return FTestFragment_SparseInt().Value;
	case EElement::NonZeroInt: return FTestFragment_SparseIntNonZeroDefault().Value;
	case EElement::OverAligned: return FTestFragment_SparseOverAligned().Value;
	default: return 0;
	}
}

static int32 ReadValue(const EElement Element, const FConstStructView View)
{
	switch (Element)
	{
	case EElement::Int: return View.Get<const FTestFragment_SparseInt>().Value;
	case EElement::NonZeroInt: return View.Get<const FTestFragment_SparseIntNonZeroDefault>().Value;
	case EElement::OverAligned: return View.Get<const FTestFragment_SparseOverAligned>().Value;
	default: return 0;
	}
}

static void WriteValue(const EElement Element, const FStructView View, const int32 Value)
{
	switch (Element)
	{
	case EElement::Int: View.Get<FTestFragment_SparseInt>().Value = Value; break;
	case EElement::NonZeroInt: View.Get<FTestFragment_SparseIntNonZeroDefault>().Value = Value; break;
	case EElement::OverAligned: View.Get<FTestFragment_SparseOverAligned>().Value = Value; break;
	default: checkNoEntry(); break;
	}
}

/** The storage reads the index of a handle only. */
static FMassEntityHandle MakeHandle(const int32 EntityIndex)
{
	return FMassEntityHandle(EntityIndex, /*InSerialNumber=*/1);
}

enum class ESparseStorageModelVariant : uint8
{
	Reference,
	/** Known-bad: every emptied chunk is parked. */
	SpareLimitIgnored,
	/** Known-bad: a chunk that needs initializing leaves the parked chunks alone. */
	SparesNeverReused,
	/** Known-bad: lowering the limit frees the parked chunks above it. */
	LoweredLimitFreesSpares,
	/** Known-bad: a chunk that needs initializing takes a parked chunk out of its pool and gets memory of its own. */
	ParkedMemoryNotReused,
	/** Known-bad: the chunk array ends at the highest chunk the pool holds. */
	ChunkSlotsShrink,
	/** Known-bad: a pool gets the elements per chunk a configuration asks for, raised to 32. */
	ChunkSizeNotRounded,
	/** Known-bad: a pool gets the elements per chunk a configuration asks for, rounded down to a power of two. */
	ChunkSizeNotRaised,
	/** Known-bad: every chunk is allocated with an alignment of at most 16. */
	ChunkAlignedToDefault,
	/** Known-bad: configuring a type keeps the parked chunks of its pool. */
	ConfiguredPoolKeepsSpares,
	/** Known-bad: a pool that was dropped comes back with the elements per chunk it had. */
	DroppedPoolKeepsChunkSize,
	/** Known-bad: an element added to an entity index that had one before has the value of that one. */
	ReAddKeepsValue,
	/** Known-bad: adding an instance to an entity index that has an element keeps its value. */
	InstanceAddKeepsExisting,
	/** Known-bad: adding an element to an entity index that has one gives it the default value. */
	AddResetsExistingValue,
	/** Known-bad: RemoveEntity removes the elements of every type. */
	RemoveEntityRemovesAllTypes,
	/** Known-bad: an iterator does not visit an element added since it was created. */
	IteratorSkipsAddedElements,
	/** Known-bad: an iterator that is not exhausted is valid. */
	IteratorValidOverReleasedChunk,
	/** Known-bad: an exhausted iterator steps to an element added to a chunk past the chunk array it walked. */
	ExhaustedIteratorRevives,
	/** Known-bad: an element is counted while a removal runs its destructor. */
	ElementCountedDuringItsDestructor,
	/** Known-bad: the getters return an element while a removal runs its destructor. */
	ElementReturnedDuringItsDestructor,
	/** Known-bad: dropping a pool runs no destructor. */
	PoolDropSkipsDestructors,
	/** Known-bad: deinitializing the storage runs no destructor. */
	DeinitializeSkipsDestructors,
	/** Known-bad: ForEachElement leaves out the element with the lowest entity index of every chunk. */
	BulkVisitSkipsFirstElementOfChunk,
	MAX
};

struct FKnownBadVariant
{
	ESparseStorageModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ESparseStorageModelVariant::SpareLimitIgnored, TEXT("parking every emptied chunk"), TEXT("spare chunks, got") },
	{ ESparseStorageModelVariant::SparesNeverReused, TEXT("whose new chunks leave the parked ones alone"), TEXT("spare chunks, got") },
	{ ESparseStorageModelVariant::LoweredLimitFreesSpares, TEXT("freeing parked chunks when the limit is lowered"), TEXT("spare chunks, got") },
	{ ESparseStorageModelVariant::ParkedMemoryNotReused, TEXT("whose new chunks do not take the memory of a parked chunk")
		, TEXT("expected the chunk to take new memory") },
	{ ESparseStorageModelVariant::ChunkSlotsShrink, TEXT("whose chunk array shrinks"), TEXT("chunk array slots, got") },
	{ ESparseStorageModelVariant::ChunkSizeNotRounded, TEXT("that does not round the configured elements per chunk")
		, TEXT("elements per chunk for a request of") },
	{ ESparseStorageModelVariant::ChunkSizeNotRaised, TEXT("that does not raise the configured elements per chunk")
		, TEXT("elements per chunk for a request of") },
	{ ESparseStorageModelVariant::ChunkAlignedToDefault, TEXT("whose chunks are not aligned past 16")
		, TEXT("expected the chunks to be allocated with alignment") },
	{ ESparseStorageModelVariant::ConfiguredPoolKeepsSpares, TEXT("whose configured pool keeps its parked chunks"), TEXT("spare chunks, got") },
	{ ESparseStorageModelVariant::DroppedPoolKeepsChunkSize, TEXT("whose dropped pool keeps its elements per chunk")
		, TEXT("chunk array slots, got") },
	{ ESparseStorageModelVariant::ReAddKeepsValue, TEXT("whose added element has the value of the one removed before"), TEXT("expected value") },
	{ ESparseStorageModelVariant::InstanceAddKeepsExisting, TEXT("whose added instance does not overwrite"), TEXT("expected value") },
	{ ESparseStorageModelVariant::AddResetsExistingValue, TEXT("whose add resets an element that exists"), TEXT("expected value") },
	{ ESparseStorageModelVariant::RemoveEntityRemovesAllTypes, TEXT("whose RemoveEntity removes every type"), TEXT("elements of the type, got") },
	{ ESparseStorageModelVariant::IteratorSkipsAddedElements, TEXT("whose iterator skips elements added since its creation")
		, TEXT("expected the iterator to step to entity index") },
	{ ESparseStorageModelVariant::IteratorValidOverReleasedChunk, TEXT("whose iterator stays valid when its chunk is released")
		, TEXT("expected the iterator to be valid: 1") },
	{ ESparseStorageModelVariant::ExhaustedIteratorRevives, TEXT("whose exhausted iterator steps to an added element")
		, TEXT("expected the exhausted iterator to be valid after another step: 1") },
	{ ESparseStorageModelVariant::ElementCountedDuringItsDestructor, TEXT("counting an element whose destructor runs")
		, TEXT("elements of the type while its destructor runs") },
	{ ESparseStorageModelVariant::ElementReturnedDuringItsDestructor, TEXT("returning an element whose destructor runs")
		, TEXT("expected the getters to return the element while its destructor runs: 1") },
	{ ESparseStorageModelVariant::PoolDropSkipsDestructors, TEXT("whose pool drop runs no destructor"), TEXT("destructor calls, got") },
	{ ESparseStorageModelVariant::DeinitializeSkipsDestructors, TEXT("whose deinitialization runs no destructor")
		, TEXT("destructor calls, got") },
	{ ESparseStorageModelVariant::BulkVisitSkipsFirstElementOfChunk, TEXT("whose ForEachElement skips the first element of every chunk")
		, TEXT("ForEachElement to call next for entity index") },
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
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(ESparseStorageModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FSparseStorageModel
{
	struct FChunk
	{
		/** Address of the chunk's element memory, 0 until the driver has seen the address of one of its elements. */
		UPTRINT Base = 0;
		int32 NumElements = 0;
		/** The chunk took a parked chunk, and the driver has not seen which one yet. */
		bool bExpectsParkedMemory = false;
	};

	struct FPool
	{
		int32 ElementsPerChunk = DefaultElementsPerChunk;
		/** By entity index. */
		TBitArray<> Present;
		/** By entity index: the value of the element, or the one the entity index's last element had when it was removed. */
		TArray<int32> Values;
		/** By chunk index. */
		TMap<int32, FChunk> Chunks;
		/** The memory of the parked chunks, and of those taken by chunks whose memory the driver has not seen yet. */
		TArray<UPTRINT> SpareBases;
		/** How many of SpareBases are taken. */
		int32 NumSparesTaken = 0;
		int32 NumSlots = 0;
		int32 NumElements = 0;
		/** The elements per chunk the pool had when it was last dropped, 0 once the type is configured again. */
		int32 ElementsPerChunkWhenDropped = 0;

		int32 GetNumSpares() const
		{
			return SpareBases.Num() - NumSparesTaken;
		}
	};

	/** What the generated sequence exercised. */
	struct FCoverage
	{
		/** Chunks emptied while their pool had fewer parked chunks than the limit. */
		int32 NumChunksParked = 0;
		/** Chunks emptied while their pool had as many parked chunks as the limit, or more. */
		int32 NumChunksFreed = 0;
		/** Chunks initialized while their pool had a parked chunk. */
		int32 NumChunksCreatedFromSpare = 0;
		/** Parked chunks above the limit at the time it was set. */
		int32 NumSparesAboveNewLimit = 0;
		/** Comparisons of a pool's chunk array made while the pool holds no chunk in the array's last slot. */
		int32 NumComparisonsWithFreeLastSlot = 0;
		/** Configurations asking for an element count of at least 32 that is not a power of two. */
		int32 NumChunkSizeRequestsRounded = 0;
		/** Configurations asking for an element count below 32. */
		int32 NumChunkSizeRequestsRaised = 0;
		/** Configurations of a type whose pool has parked chunks. */
		int32 NumConfigurationsOfPoolWithSpares = 0;
		/** Elements added, after a drop, to a chunk index other than the one the pool's elements per chunk before the drop give. */
		int32 NumAddsShowingDefaultChunkSizeAfterDrop = 0;
		/** Elements added where the last one was removed with another value than the default, and compared before any write. */
		int32 NumReAddsOverOtherValue = 0;
		/** Elements added to an entity index whose element has another value than the default, and compared before any write. */
		int32 NumAddsOverOtherValue = 0;
		/** Instances added to an entity index whose element has another value. */
		int32 NumInstancesAddedOverOtherValue = 0;
		/** RemoveEntity calls on an entity index that has an element of a type the call does not name. */
		int32 NumEntityRemovalsKeepingOtherTypes = 0;
		/** Iterator steps to an element added since the iterator was created. */
		int32 NumIteratorStepsToAddedElement = 0;
		/** Iterator steps to an element from a position whose chunk has left the pool. */
		int32 NumIteratorStepsFromReleasedChunk = 0;
		/** Validity checks of an iterator that is not exhausted while the pool has no chunk at its position. */
		int32 NumIteratorValidityChecksOverReleasedChunk = 0;
		/** Exhausted iterators of a pool stepped again after an element was added to a chunk past the chunk array they walked. */
		int32 NumExhaustedIteratorsSteppedAfterAdd = 0;
		/** Element destructors during which the storage was asked for the count and for the element. */
		int32 NumDestructionsChecked = 0;
		/** Elements with a reporting destructor that a pool drop destroyed. */
		int32 NumElementsDestroyedWithPool = 0;
		/** Elements with a reporting destructor that a deinitialization destroyed. */
		int32 NumElementsDestroyedByDeinitialize = 0;
		/** Chunks of the over-aligned type whose memory did not come from a parked chunk. */
		int32 NumOverAlignedChunksAllocated = 0;
		/** Comparisons of the alignment chunks were allocated with made while the over-aligned type has chunks. */
		int32 NumAlignmentComparisonsOfOverAlignedChunks = 0;
		/** ForEachElement calls compared for a type whose elements are in more than one chunk. */
		int32 NumBulkVisitsOfSeveralChunksCompared = 0;
		int32 MaxAllocatedChunksOfPool = 0;
	};

	struct FAddOutcome
	{
		bool bAdded = false;
		/** The entity index's element, or the last one it had, has another value than the default. */
		bool bHadOtherValue = false;
	};

	FPool Pools[NumElementTypes];
	int32 SpareLimit = 0;
	int32 NumHookDestructions = 0;
	FCoverage Coverage;
	const ESparseStorageModelVariant Variant = ESparseStorageModelVariant::Reference;

	explicit FSparseStorageModel(const ESparseStorageModelVariant InVariant)
		: Variant(InVariant)
	{
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			Pools[ElementIndex].Present.Init(false, NumEntityIndices);
			Pools[ElementIndex].Values.Init(GetDefaultValue(static_cast<EElement>(ElementIndex)), NumEntityIndices);
		}
	}

	FPool& GetPool(const EElement Element)
	{
		return Pools[static_cast<int32>(Element)];
	}

	const FPool& GetPool(const EElement Element) const
	{
		return Pools[static_cast<int32>(Element)];
	}

	bool Has(const EElement Element, const int32 EntityIndex) const
	{
		return GetPool(Element).Present[EntityIndex];
	}

	bool HasChunkAt(const EElement Element, const int32 EntityIndex) const
	{
		const FPool& Pool = GetPool(Element);
		return Pool.Chunks.Contains(EntityIndex / Pool.ElementsPerChunk);
	}

	/** @return the lowest entity index past AfterEntityIndex that has an element, INDEX_NONE if there is none. */
	int32 FindNext(const EElement Element, const int32 AfterEntityIndex) const
	{
		return AfterEntityIndex + 1 < NumEntityIndices ? GetPool(Element).Present.FindFrom(true, AfterEntityIndex + 1) : INDEX_NONE;
	}

	/** @return the alignment the chunks of the type are allocated with. */
	int32 GetChunkAlignment(const EElement Element) const
	{
		const int32 Alignment = GetStruct(Element)->GetMinAlignment();
		return Variant == ESparseStorageModelVariant::ChunkAlignedToDefault ? FMath::Min(Alignment, 16) : Alignment;
	}

	int32 GetNumSlots(const EElement Element) const
	{
		const FPool& Pool = GetPool(Element);
		if (Variant != ESparseStorageModelVariant::ChunkSlotsShrink)
		{
			return Pool.NumSlots;
		}
		int32 NumSlotsInUse = 0;
		for (const TPair<int32, FChunk>& Pair : Pool.Chunks)
		{
			NumSlotsInUse = FMath::Max(NumSlotsInUse, Pair.Key + 1);
		}
		return NumSlotsInUse;
	}

	/** @return the elements per chunk a pool gets when a configuration asks for Requested. */
	int32 GetElementsPerChunkFor(const int32 Requested) const
	{
		const int32 Raised = Variant == ESparseStorageModelVariant::ChunkSizeNotRaised ? Requested : FMath::Max(Requested, MinElementsPerChunk);
		return Variant == ESparseStorageModelVariant::ChunkSizeNotRounded ? Raised : 1 << FMath::FloorLog2(Raised);
	}

	FAddOutcome Add(const EElement Element, const int32 EntityIndex)
	{
		FPool& Pool = GetPool(Element);
		FAddOutcome Outcome;
		Outcome.bHadOtherValue = Pool.Values[EntityIndex] != GetDefaultValue(Element);
		if (Pool.Present[EntityIndex])
		{
			if (Variant == ESparseStorageModelVariant::AddResetsExistingValue)
			{
				Pool.Values[EntityIndex] = GetDefaultValue(Element);
			}
			return Outcome;
		}

		const int32 ChunkIndex = EntityIndex / Pool.ElementsPerChunk;
		FChunk* Chunk = Pool.Chunks.Find(ChunkIndex);
		if (Chunk == nullptr)
		{
			Chunk = &Pool.Chunks.Add(ChunkIndex);
			if (Pool.GetNumSpares() > 0)
			{
				++Coverage.NumChunksCreatedFromSpare;
				if (Variant != ESparseStorageModelVariant::SparesNeverReused)
				{
					// which of the parked chunks is taken is not stated: the driver finds out from the first element address it sees
					Chunk->bExpectsParkedMemory = true;
					++Pool.NumSparesTaken;
				}
			}
			Pool.NumSlots = FMath::Max(Pool.NumSlots, ChunkIndex + 1);
		}
		const bool bDroppedSizeGivesOtherChunk = Pool.ElementsPerChunkWhenDropped != 0
			&& EntityIndex / Pool.ElementsPerChunkWhenDropped != EntityIndex / DefaultElementsPerChunk;
		Coverage.NumAddsShowingDefaultChunkSizeAfterDrop += bDroppedSizeGivesOtherChunk ? 1 : 0;

		++Chunk->NumElements;
		++Pool.NumElements;
		Pool.Present[EntityIndex] = true;
		Outcome.bAdded = true;
		if (Variant != ESparseStorageModelVariant::ReAddKeepsValue)
		{
			Pool.Values[EntityIndex] = GetDefaultValue(Element);
		}
		return Outcome;
	}

	void AddInstance(const EElement Element, const int32 EntityIndex, const int32 Value)
	{
		FPool& Pool = GetPool(Element);
		const bool bHadElement = Pool.Present[EntityIndex];
		Coverage.NumInstancesAddedOverOtherValue += (bHadElement && Pool.Values[EntityIndex] != Value) ? 1 : 0;
		Add(Element, EntityIndex);
		if (!bHadElement || Variant != ESparseStorageModelVariant::InstanceAddKeepsExisting)
		{
			Pool.Values[EntityIndex] = Value;
		}
	}

	/** @return whether the entity index had an element. */
	bool Remove(const EElement Element, const int32 EntityIndex)
	{
		FPool& Pool = GetPool(Element);
		if (!Pool.Present[EntityIndex])
		{
			return false;
		}
		Pool.Present[EntityIndex] = false;
		--Pool.NumElements;
		NumHookDestructions += Element == EElement::DestructorHook ? 1 : 0;

		const int32 ChunkIndex = EntityIndex / Pool.ElementsPerChunk;
		FChunk& Chunk = Pool.Chunks.FindChecked(ChunkIndex);
		if (--Chunk.NumElements == 0)
		{
			const bool bBelowLimit = Pool.GetNumSpares() < SpareLimit;
			Coverage.NumChunksParked += bBelowLimit ? 1 : 0;
			Coverage.NumChunksFreed += bBelowLimit ? 0 : 1;
			if (bBelowLimit || Variant == ESparseStorageModelVariant::SpareLimitIgnored)
			{
				Pool.SpareBases.Add(Chunk.Base);
			}
			Pool.Chunks.Remove(ChunkIndex);
		}
		return true;
	}

	/** @param ElementMask a bit per EElement the call names */
	void RemoveEntity(const int32 EntityIndex, const uint32 ElementMask)
	{
		bool bKeepsOtherType = false;
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			const EElement Element = static_cast<EElement>(ElementIndex);
			const bool bNamed = (ElementMask & (1u << ElementIndex)) != 0;
			bKeepsOtherType |= !bNamed && Has(Element, EntityIndex);
			if (bNamed || Variant == ESparseStorageModelVariant::RemoveEntityRemovesAllTypes)
			{
				Remove(Element, EntityIndex);
			}
		}
		Coverage.NumEntityRemovalsKeepingOtherTypes += bKeepsOtherType ? 1 : 0;
	}

	void SetSpareLimit(const int32 Limit)
	{
		for (FPool& Pool : Pools)
		{
			const int32 NumAboveLimit = FMath::Max(Pool.GetNumSpares() - Limit, 0);
			Coverage.NumSparesAboveNewLimit += NumAboveLimit;
			if (Variant == ESparseStorageModelVariant::LoweredLimitFreesSpares)
			{
				Pool.SpareBases.SetNum(Pool.SpareBases.Num() - NumAboveLimit);
			}
		}
		SpareLimit = Limit;
	}

	/** Configures a type whose pool has no chunks. */
	void Configure(const EElement Element, const int32 ElementsPerChunk)
	{
		FPool& Pool = GetPool(Element);
		check(Pool.Chunks.Num() == 0);
		Coverage.NumConfigurationsOfPoolWithSpares += Pool.GetNumSpares() > 0 ? 1 : 0;
		if (Variant != ESparseStorageModelVariant::ConfiguredPoolKeepsSpares)
		{
			Pool.SpareBases.Reset();
		}
		Pool.NumSparesTaken = 0;
		Pool.NumSlots = 0;
		Pool.ElementsPerChunk = ElementsPerChunk;
		Pool.ElementsPerChunkWhenDropped = 0;
	}

	/** @param bByDeinitialize whether the storage is deinitialized, and not the pool of the type dropped */
	void Drop(const EElement Element, const bool bByDeinitialize)
	{
		FPool& Pool = GetPool(Element);
		if (Element == EElement::DestructorHook)
		{
			(bByDeinitialize ? Coverage.NumElementsDestroyedByDeinitialize : Coverage.NumElementsDestroyedWithPool) += Pool.NumElements;
			const bool bSkipsDestructors = Variant == (bByDeinitialize ? ESparseStorageModelVariant::DeinitializeSkipsDestructors
				: ESparseStorageModelVariant::PoolDropSkipsDestructors);
			NumHookDestructions += bSkipsDestructors ? 0 : Pool.NumElements;
		}
		Pool.Present.Init(false, NumEntityIndices);
		Pool.Chunks.Reset();
		Pool.SpareBases.Reset();
		Pool.NumSparesTaken = 0;
		Pool.NumSlots = 0;
		Pool.NumElements = 0;
		Pool.ElementsPerChunkWhenDropped = Pool.ElementsPerChunk;
		if (Variant != ESparseStorageModelVariant::DroppedPoolKeepsChunkSize)
		{
			Pool.ElementsPerChunk = DefaultElementsPerChunk;
		}
	}
};

struct FSparseStorageRunResult
{
	/** Empty when the storage agreed with the model after every step. */
	FString Mismatch;
	FSparseStorageModel::FCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FSparseStorageRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("empties chunks of a pool that parks them")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumChunksParked > 0; } },
	{ TEXT("empties chunks of a pool that is at its limit of parked chunks")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumChunksFreed > 0; } },
	{ TEXT("initializes chunks of a pool that has a parked chunk")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumChunksCreatedFromSpare > 0; } },
	{ TEXT("sets the limit below the parked chunks of a pool")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumSparesAboveNewLimit > 0; } },
	{ TEXT("compares the chunk array of a pool that has released its last chunk")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumComparisonsWithFreeLastSlot > 0; } },
	{ TEXT("configures an element count per chunk that has to be rounded")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumChunkSizeRequestsRounded > 0; } },
	{ TEXT("configures an element count per chunk that has to be raised")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumChunkSizeRequestsRaised > 0; } },
	{ TEXT("configures a type whose pool has parked chunks")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumConfigurationsOfPoolWithSpares > 0; } },
	{ TEXT("adds elements that show the chunk size of a pool that was dropped")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumAddsShowingDefaultChunkSizeAfterDrop > 0; } },
	{ TEXT("adds elements where one with another value was removed")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumReAddsOverOtherValue > 0; } },
	{ TEXT("adds elements over elements with another value than the default")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumAddsOverOtherValue > 0; } },
	{ TEXT("adds instances over elements with another value")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumInstancesAddedOverOtherValue > 0; } },
	{ TEXT("removes some of the element types of an entity index")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumEntityRemovalsKeepingOtherTypes > 0; } },
	{ TEXT("steps an iterator to an element added since it was created")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumIteratorStepsToAddedElement > 0; } },
	{ TEXT("steps an iterator on from a chunk that was released")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumIteratorStepsFromReleasedChunk > 0; } },
	{ TEXT("asks an iterator whose chunk was released whether it is valid")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumIteratorValidityChecksOverReleasedChunk > 0; } },
	{ TEXT("steps an exhausted iterator after an element was added past the chunks it walked")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumExhaustedIteratorsSteppedAfterAdd > 0; } },
	{ TEXT("asks the storage for an element whose destructor runs")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumDestructionsChecked > 0; } },
	{ TEXT("drops a pool whose elements report their destruction")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumElementsDestroyedWithPool > 0; } },
	{ TEXT("deinitializes a storage whose elements report their destruction")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumElementsDestroyedByDeinitialize > 0; } },
	{ TEXT("allocates chunks of the over-aligned type")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumOverAlignedChunksAllocated > 0; } },
	{ TEXT("compares the alignment the chunks of the over-aligned type were allocated with")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumAlignmentComparisonsOfOverAlignedChunks > 0; } },
	{ TEXT("compares the ForEachElement calls of a type whose elements are in several chunks")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.NumBulkVisitsOfSeveralChunksCompared > 0; } },
	{ TEXT("spreads the elements of a type over more chunks than the default chunk size gives")
		, [](const FSparseStorageRunResult& Result) { return Result.Coverage.MaxAllocatedChunksOfPool >= 6; } },
};

/** Applies one seeded operation sequence to a storage and to the model. */
struct FSparseStorageDriver
{
	FSparseStorageDriver(const int32 InSeed, const ESparseStorageModelVariant Variant)
		: Model(Variant)
		, RandomStream(InSeed)
		, Seed(InSeed)
	{
	}

	~FSparseStorageDriver()
	{
		// the elements go while their destructor can still report to this driver
		Storage.Deinitialize();
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	}

	FSparseStorageDriver(const FSparseStorageDriver&) = delete;
	FSparseStorageDriver& operator=(const FSparseStorageDriver&) = delete;

	FSparseStorageRunResult Run()
	{
		InstallDestructorHook();
		const int32 DefaultSize = static_cast<int32>(FSparseElementsStorage::FTypeConfig(GetStruct(EElement::Int)).GetElementsPerChunk());
		if (DefaultSize != DefaultElementsPerChunk)
		{
			Fail(FString::Printf(TEXT("a type that is not configured has %d elements per chunk, the model assumes %d"), DefaultSize
				, DefaultElementsPerChunk));
		}
		// every limit the driver sets, so that a value set from the console fails the run here whichever it is
		for (int32 Limit = MaxSpareLimit; Limit >= 0; --Limit)
		{
			SetSpareLimit(Limit);
		}
		SetSpareLimit(1);

		bStarted = true;
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Step();
			Compare();
		}

		if (Result.Mismatch.IsEmpty())
		{
			Deinitialize();
			bCleanedUp = true;
			Compare();
		}

		Result.Coverage = Model.Coverage;
		return Result;
	}

private:
	/** FTestFragment_SparseDestructorHook clears its hook before it runs it, so the hook puts itself back. */
	void InstallDestructorHook()
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = [this]()
		{
			OnHookElementDestroyed();
			InstallDestructorHook();
		};
	}

	void OnHookElementDestroyed()
	{
		++NumHookDestructions;
		if (HookEntityIndexBeingRemoved == INDEX_NONE)
		{
			return;
		}

		// the model still has the element, it is removed there once the storage's call has returned
		++Model.Coverage.NumDestructionsChecked;
		const TNotNull<const UScriptStruct*> Struct = GetStruct(EElement::DestructorHook);
		const FMassEntityHandle Handle = MakeHandle(HookEntityIndexBeingRemoved);
		const int32 NumCounted = static_cast<int32>(Storage.GetNumElementsOfType(Struct));
		const bool bExpectCounted = Model.Variant == ESparseStorageModelVariant::ElementCountedDuringItsDestructor;
		const int32 ExpectedNumCounted = Model.GetPool(EElement::DestructorHook).NumElements - (bExpectCounted ? 0 : 1);
		if (NumCounted != ExpectedNumCounted)
		{
			Fail(EElement::DestructorHook, HookEntityIndexBeingRemoved, FString::Printf(
				TEXT("expected %d elements of the type while its destructor runs, got %d"), ExpectedNumCounted, NumCounted));
			return;
		}
		const bool bExpectReturned = Model.Variant == ESparseStorageModelVariant::ElementReturnedDuringItsDestructor;
		if (Storage.GetMutableElementDataForEntity(Handle, Struct).IsValid() != bExpectReturned
			|| GetConstStorage().GetElementDataForEntity(Handle, Struct).IsValid() != bExpectReturned)
		{
			Fail(EElement::DestructorHook, HookEntityIndexBeingRemoved, FString::Printf(
				TEXT("expected the getters to return the element while its destructor runs: %d"), bExpectReturned));
		}
	}

	const FSparseElementsStorage& GetConstStorage() const
	{
		return Storage;
	}

	EElement PickElement()
	{
		return static_cast<EElement>(RandomStream.RandRange(0, NumElementTypes - 1));
	}

	EElement PickValueElement()
	{
		return static_cast<EElement>(RandomStream.RandRange(0, NumValueElementTypes - 1));
	}

	/** @return an entity index, one in four times the last of a smallest chunk or the first of the next. */
	int32 PickEntityIndex()
	{
		if (RandomStream.RandRange(0, 3) == 0)
		{
			const int32 FirstOfChunk = MinElementsPerChunk * RandomStream.RandRange(1, NumEntityIndices / MinElementsPerChunk - 1);
			return FirstOfChunk - RandomStream.RandRange(0, 1);
		}
		return RandomStream.RandRange(1, NumEntityIndices - 1);
	}

	/** @return an entity index in [First, Last] that has an element, INDEX_NONE if there is none. */
	int32 PickPresentEntityIndex(const EElement Element, const int32 First, const int32 Last)
	{
		TArray<int32, TInlineAllocator<NumEntityIndices>> Candidates;
		for (int32 EntityIndex = Model.FindNext(Element, First - 1); EntityIndex != INDEX_NONE && EntityIndex <= Last
			; EntityIndex = Model.FindNext(Element, EntityIndex))
		{
			Candidates.Add(EntityIndex);
		}
		return Candidates.Num() > 0 ? Candidates[RandomStream.RandRange(0, Candidates.Num() - 1)] : INDEX_NONE;
	}

	/** @return consecutive entity indices from a picked one on, as many as the picked length or as there are. */
	TArray<int32> PickRun(const int32 MinLength, const int32 MaxLength)
	{
		const int32 First = PickEntityIndex();
		const int32 Length = FMath::Min(RandomStream.RandRange(MinLength, MaxLength), NumEntityIndices - First);
		TArray<int32> Run;
		for (int32 Offset = 0; Offset < Length; ++Offset)
		{
			Run.Add(First + Offset);
		}
		return Run;
	}

	void Shuffle(TArray<int32>& Values)
	{
		for (int32 Index = 0; Index < Values.Num() - 1; ++Index)
		{
			Values.Swap(Index, RandomStream.RandRange(Index, Values.Num() - 1));
		}
	}

	/** Never 0 or negative, so that a written value differs from the default of every type. */
	int32 MakeValue()
	{
		return ++LastValue;
	}

	/**
	 * Compares the address of an element the model has with the memory of its chunk, or records that memory when it is not known yet.
	 * Memory first seen while the pool has parked chunks has to be that of one of them, which the model then no longer has as parked.
	 * The first disagreement is kept for Compare, which reports it after the chunk bookkeeping.
	 */
	void ObserveAddress(const EElement Element, const int32 EntityIndex, const void* const Address)
	{
		FSparseStorageModel::FPool& Pool = Model.GetPool(Element);
		FSparseStorageModel::FChunk& Chunk = Pool.Chunks.FindChecked(EntityIndex / Pool.ElementsPerChunk);
		const int32 IndexInChunk = EntityIndex % Pool.ElementsPerChunk;
		const UPTRINT Base = reinterpret_cast<UPTRINT>(Address) - static_cast<UPTRINT>(IndexInChunk) * GetStruct(Element)->GetStructureSize();
		if (Chunk.Base == 0)
		{
			Chunk.Base = Base;
			if (Chunk.bExpectsParkedMemory)
			{
				const int32 SpareIndex = Pool.SpareBases.Find(Base);
				const bool bExpectParkedMemory = Model.Variant != ESparseStorageModelVariant::ParkedMemoryNotReused;
				if ((SpareIndex != INDEX_NONE) != bExpectParkedMemory)
				{
					DeferAddressMismatch(Element, EntityIndex, bExpectParkedMemory
						? TEXT("expected the chunk to take the memory of a parked chunk")
						: TEXT("expected the chunk to take new memory, got that of a parked chunk"));
				}
				// one fewer either way, so that the model goes on with as many parked chunks as the storage
				if (Pool.SpareBases.Num() > 0)
				{
					Pool.SpareBases.RemoveAt(SpareIndex != INDEX_NONE ? SpareIndex : 0);
				}
				--Pool.NumSparesTaken;
			}
			else
			{
				Model.Coverage.NumOverAlignedChunksAllocated += Element == EElement::OverAligned ? 1 : 0;
				const int32 Alignment = GetStruct(Element)->GetMinAlignment();
				if (Base % Alignment != 0)
				{
					DeferAddressMismatch(Element, EntityIndex, FString::Printf(TEXT("expected the memory of the chunk to be aligned to %d")
						, Alignment));
				}
			}
		}
		else if (Chunk.Base != Base)
		{
			DeferAddressMismatch(Element, EntityIndex, FString::Printf(TEXT("expected the element at index %d of its chunk's memory")
				, IndexInChunk));
		}
		Chunk.bExpectsParkedMemory = false;
	}

	void DeferAddressMismatch(const EElement Element, const int32 EntityIndex, const FString& Description)
	{
		if (AddressMismatch.IsEmpty())
		{
			AddressMismatch = Description;
			AddressMismatchElement = Element;
			AddressMismatchEntityIndex = EntityIndex;
		}
	}

	/** @return whether the storage has as many elements of the type as the model. */
	bool CompareCount(const EElement Element)
	{
		const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
		const int32 ExpectedNumElements = Model.GetPool(Element).NumElements;
		const int32 NumElements = static_cast<int32>(Storage.GetNumElementsOfType(Struct));
		if (NumElements != ExpectedNumElements || Storage.HasAnyElementsOfType(Struct) != (ExpectedNumElements > 0))
		{
			Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected %d elements of the type, got %d, any: %d"), ExpectedNumElements, NumElements
				, Storage.HasAnyElementsOfType(Struct)));
			return false;
		}
		return true;
	}

	/**
	 * Compares the element count and the chunk bookkeeping of a type.
	 * Run after add and removal calls for the types they name, and after a change of the limit and a configuration,
	 * so that a model that is wrong about a chunk is reported where it goes wrong,
	 * before a later change in the same step can bring the two back together.
	 * Pool drops and deinitialization are left to Compare.
	 * @return whether the storage agrees with the model, and has done so before
	 */
	bool CompareBookkeeping(const EElement Element)
	{
		if (!Result.Mismatch.IsEmpty() || !CompareCount(Element))
		{
			return false;
		}
		const FSparseStorageModel::FPool& Pool = Model.GetPool(Element);
		const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(GetStruct(Element));
		if (Layout.NumChunks != Model.GetNumSlots(Element))
		{
			Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected %d chunk array slots, got %d"), Model.GetNumSlots(Element)
				, Layout.NumChunks));
			return false;
		}
		if (Layout.NumAllocatedChunks != Pool.Chunks.Num())
		{
			Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected %d allocated chunks, got %d"), Pool.Chunks.Num()
				, Layout.NumAllocatedChunks));
			return false;
		}
		if (Layout.NumSpareChunks != Pool.GetNumSpares())
		{
			Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected %d spare chunks, got %d"), Pool.GetNumSpares(), Layout.NumSpareChunks));
			return false;
		}
		return true;
	}

	/** @return whether the storage returned an element. */
	bool AddOne(const EElement Element, const int32 EntityIndex, const bool bWrite)
	{
		const FStructView View = Storage.AddElementToEntity(MakeHandle(EntityIndex), GetStruct(Element));
		if (!View.IsValid())
		{
			Fail(Element, EntityIndex, TEXT("AddElementToEntity returns no element"));
			return false;
		}
		const FSparseStorageModel::FAddOutcome Outcome = Model.Add(Element, EntityIndex);
		if (!CompareBookkeeping(Element))
		{
			return false;
		}
		ObserveAddress(Element, EntityIndex, View.GetMemory());
		if (bWrite && HasValue(Element))
		{
			const int32 Value = MakeValue();
			WriteValue(Element, View, Value);
			Model.GetPool(Element).Values[EntityIndex] = Value;
		}
		else
		{
			Model.Coverage.NumReAddsOverOtherValue += (Outcome.bAdded && Outcome.bHadOtherValue) ? 1 : 0;
			Model.Coverage.NumAddsOverOtherValue += (!Outcome.bAdded && Outcome.bHadOtherValue) ? 1 : 0;
		}
		return true;
	}

	template<typename TFragment>
	void AddInstances(const EElement Element, const TConstArrayView<int32> EntityIndices)
	{
		TArray<FMassEntityHandle> Handles;
		TArray<TFragment> Payload;
		TArray<int32> Values;
		for (const int32 EntityIndex : EntityIndices)
		{
			Handles.Add(MakeHandle(EntityIndex));
			Values.Add(MakeValue());
			Payload.AddDefaulted_GetRef().Value = Values.Last();
		}

		const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
		switch (RandomStream.RandRange(0, 3))
		{
		case 0:
			for (int32 Index = 0; Index < Handles.Num(); ++Index)
			{
				const FStructView Added = Storage.AddElementInstanceToEntity(Handles[Index], FConstStructView::Make(Payload[Index]));
				if (!Added.IsValid() || Added.GetMemory() != Storage.GetMutableElementDataForEntity(Handles[Index], Struct).GetMemory())
				{
					Fail(Element, EntityIndices[Index], TEXT("AddElementInstanceToEntity does not return the element of the entity"));
					return;
				}
			}
			break;
		case 1:
		{
			const FStructArrayView PayloadView(Payload);
			Storage.BatchAddElementInstancesToEntities(Handles, PayloadView);
			break;
		}
		case 2:
			Storage.BatchAddElementInstancesToEntities(Handles, FStructArrayView(Payload));
			break;
		default:
			// one instance for all of them
			for (int32& Value : Values)
			{
				Value = Values[0];
			}
			Storage.BatchAddElementInstancesToEntities(Handles, FConstStructView::Make(Payload[0]));
			break;
		}

		for (int32 Index = 0; Index < Handles.Num(); ++Index)
		{
			Model.AddInstance(Element, EntityIndices[Index], Values[Index]);
		}
		if (!CompareBookkeeping(Element))
		{
			return;
		}
		for (const int32 EntityIndex : EntityIndices)
		{
			const FStructView View = Storage.GetMutableElementDataForEntity(MakeHandle(EntityIndex), Struct);
			if (!View.IsValid())
			{
				Fail(Element, EntityIndex, TEXT("the entity has no element after an instance was added to it"));
				return;
			}
			ObserveAddress(Element, EntityIndex, View.GetMemory());
		}
	}

	void AddInstances()
	{
		// a run of entity indices, or picked ones, of which some can come up twice
		TArray<int32> EntityIndices;
		if (RandomStream.RandRange(0, 1) == 0)
		{
			EntityIndices = PickRun(1, MaxAddRunLength);
		}
		else
		{
			const int32 Count = RandomStream.RandRange(1, MaxAddRunLength);
			for (int32 Index = 0; Index < Count; ++Index)
			{
				EntityIndices.Add(PickEntityIndex());
			}
		}

		const EElement Element = PickValueElement();
		switch (Element)
		{
		case EElement::Int: AddInstances<FTestFragment_SparseInt>(Element, EntityIndices); break;
		case EElement::NonZeroInt: AddInstances<FTestFragment_SparseIntNonZeroDefault>(Element, EntityIndices); break;
		case EElement::OverAligned: AddInstances<FTestFragment_SparseOverAligned>(Element, EntityIndices); break;
		default: checkNoEntry(); break;
		}
	}

	void RemoveOne(const EElement Element, const int32 EntityIndex)
	{
		HookEntityIndexBeingRemoved = (Element == EElement::DestructorHook && Model.Has(Element, EntityIndex)) ? EntityIndex : INDEX_NONE;
		const bool bRemoved = Storage.RemoveElementFromEntity(MakeHandle(EntityIndex), GetStruct(Element));
		HookEntityIndexBeingRemoved = INDEX_NONE;
		const bool bExpectRemoved = Model.Remove(Element, EntityIndex);
		if (bRemoved != bExpectRemoved)
		{
			Fail(Element, EntityIndex, FString::Printf(TEXT("expected RemoveElementFromEntity to return %d"), bExpectRemoved));
		}
		CompareBookkeeping(Element);
	}

	void RemoveEntityRun()
	{
		const uint32 ElementMask = RandomStream.RandRange(1, (1 << NumElementTypes) - 1);
		FMassElementBitSet ElementTypes;
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			if ((ElementMask & (1u << ElementIndex)) != 0)
			{
				ElementTypes.Add(GetStruct(static_cast<EElement>(ElementIndex)));
			}
		}
		const bool bNamesHook = (ElementMask & (1u << static_cast<int32>(EElement::DestructorHook))) != 0;
		for (const int32 EntityIndex : PickRun(8, MaxRemoveRunLength / 2))
		{
			HookEntityIndexBeingRemoved = (bNamesHook && Model.Has(EElement::DestructorHook, EntityIndex)) ? EntityIndex : INDEX_NONE;
			Storage.RemoveEntity(MakeHandle(EntityIndex), ElementTypes);
			HookEntityIndexBeingRemoved = INDEX_NONE;
			Model.RemoveEntity(EntityIndex, ElementMask);
			// the types the call names only: what a model does to the others is for the comparison of the element counts after the step
			for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
			{
				if ((ElementMask & (1u << ElementIndex)) != 0 && !CompareBookkeeping(static_cast<EElement>(ElementIndex)))
				{
					return;
				}
			}
		}
	}

	void SetSpareLimit(const int32 Limit)
	{
		SpareLimit.Reset();
		SpareLimit.Emplace(SpareLimitName, Limit, SpareLimitTag);
		// a value set from the console outranks the one set here
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(SpareLimitName, /*bTrackFrequentCalls=*/false);
		if (!Variable || Variable->GetInt() != Limit)
		{
			Fail(FString::Printf(TEXT("the console variable %s could not be set to the value the model assumes"), SpareLimitName));
		}
		Model.SetSpareLimit(Limit);
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			CompareBookkeeping(static_cast<EElement>(ElementIndex));
		}
	}

	void Configure(const EElement Element)
	{
		// configuring a type whose pool has chunks is not supported, so the pool is emptied first
		for (int32 EntityIndex = Model.FindNext(Element, INDEX_NONE); EntityIndex != INDEX_NONE; EntityIndex = Model.FindNext(Element, EntityIndex))
		{
			RemoveOne(Element, EntityIndex);
		}
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}

		const int32 Requested = RequestedChunkSizes[RandomStream.RandRange(0, UE_ARRAY_COUNT(RequestedChunkSizes) - 1)];
		Model.Coverage.NumChunkSizeRequestsRounded += (Requested >= MinElementsPerChunk && !FMath::IsPowerOfTwo(Requested)) ? 1 : 0;
		Model.Coverage.NumChunkSizeRequestsRaised += Requested < MinElementsPerChunk ? 1 : 0;
		const int32 ExpectedElementsPerChunk = Model.GetElementsPerChunkFor(Requested);
		FSparseElementsStorage::FTypeConfig Config(GetStruct(Element));
		const int32 ElementsPerChunk = static_cast<int32>(Config.SetElementsPerChunk(Requested));
		if (ElementsPerChunk != ExpectedElementsPerChunk || static_cast<int32>(Config.GetElementsPerChunk()) != ElementsPerChunk)
		{
			Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected %d elements per chunk for a request of %d, got %d and %d")
				, ExpectedElementsPerChunk, Requested, ElementsPerChunk, Config.GetElementsPerChunk()));
			return;
		}
		Storage.ConfigureType(GetStruct(Element), Config);
		Model.Configure(Element, ExpectedElementsPerChunk);
		CompareBookkeeping(Element);
	}

	void DropPools()
	{
		const uint32 ElementMask = RandomStream.RandRange(1, (1 << NumElementTypes) - 1);
		FMassElementBitSet ElementTypes;
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			if ((ElementMask & (1u << ElementIndex)) != 0)
			{
				ElementTypes.Add(GetStruct(static_cast<EElement>(ElementIndex)));
			}
		}
		Storage.DropTypePools(ElementTypes);
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			if ((ElementMask & (1u << ElementIndex)) != 0)
			{
				Model.Drop(static_cast<EElement>(ElementIndex), /*bByDeinitialize=*/false);
			}
		}
	}

	void Deinitialize()
	{
		Storage.Deinitialize();
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			Model.Drop(static_cast<EElement>(ElementIndex), /*bByDeinitialize=*/true);
		}
	}

	/** Changes the elements of the type an iterator at Position walks, between two of its steps. */
	void ChangeDuringIteration(const EElement Element, const int32 Position, TBitArray<>& AddedSinceCreation)
	{
		auto AddDuringIteration = [this, Element, &AddedSinceCreation](const int32 EntityIndex)
		{
			const bool bHadElement = Model.Has(Element, EntityIndex);
			if (AddOne(Element, EntityIndex, /*bWrite=*/true) && !bHadElement)
			{
				AddedSinceCreation[EntityIndex] = true;
			}
		};

		const int32 NumChanges = RandomStream.RandRange(1, 3);
		for (int32 ChangeIndex = 0; ChangeIndex < NumChanges && Result.Mismatch.IsEmpty(); ++ChangeIndex)
		{
			switch (RandomStream.RandRange(0, 5))
			{
			case 0:
				RemoveOne(Element, Position);
				break;
			case 1:
			{
				// every element of the iterator's chunk, which releases the chunk
				const int32 ElementsPerChunk = Model.GetPool(Element).ElementsPerChunk;
				const int32 FirstOfChunk = Position / ElementsPerChunk * ElementsPerChunk;
				for (int32 EntityIndex = FirstOfChunk; EntityIndex < FMath::Min(FirstOfChunk + ElementsPerChunk, NumEntityIndices); ++EntityIndex)
				{
					RemoveOne(Element, EntityIndex);
				}
				break;
			}
			case 2:
				if (const int32 Ahead = PickPresentEntityIndex(Element, Position + 1, NumEntityIndices - 1); Ahead != INDEX_NONE)
				{
					RemoveOne(Element, Ahead);
				}
				break;
			case 3:
				if (const int32 Behind = PickPresentEntityIndex(Element, 1, Position - 1); Behind != INDEX_NONE)
				{
					RemoveOne(Element, Behind);
				}
				break;
			case 4:
				if (Position + 1 < NumEntityIndices)
				{
					AddDuringIteration(RandomStream.RandRange(Position + 1, NumEntityIndices - 1));
				}
				break;
			default:
				// at the iterator's position or before it
				AddDuringIteration(RandomStream.RandRange(1, Position));
				break;
			}
		}
	}

	/** @return whether an iterator the model has at Position, not exhausted, is valid exactly if the pool has a chunk there. */
	bool CheckIteratorValidity(const EElement Element, const FSparseElementIterator& Iterator, const int32 Position)
	{
		const bool bHasChunk = Model.HasChunkAt(Element, Position);
		Model.Coverage.NumIteratorValidityChecksOverReleasedChunk += bHasChunk ? 0 : 1;
		const bool bExpectValid = bHasChunk || Model.Variant == ESparseStorageModelVariant::IteratorValidOverReleasedChunk;
		if (Iterator.IsValid() != bExpectValid)
		{
			Fail(Element, Position, FString::Printf(TEXT("expected the iterator to be valid: %d"), bExpectValid));
			return false;
		}
		return true;
	}

	/**
	 * @param ExpectedEntityIndex the entity index the model has the iterator on, INDEX_NONE if it has it exhausted
	 * @return whether the iterator is where the model has it.
	 */
	bool CheckIteratorStep(const EElement Element, const FSparseElementIterator& Iterator, const int32 ExpectedEntityIndex)
	{
		const int32 EntityIndex = Iterator.IsValid() ? Iterator.GetEntityIndex() : INDEX_NONE;
		if (EntityIndex != ExpectedEntityIndex)
		{
			Fail(Element, ExpectedEntityIndex, FString::Printf(TEXT("expected the iterator to step to entity index %d, got %d, -1 is exhausted")
				, ExpectedEntityIndex, EntityIndex));
			return false;
		}
		return true;
	}

	/** Walks the elements of a type with an iterator, changing them between two of its steps. */
	void IterateWithChanges(const EElement Element)
	{
		const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
		TBitArray<> AddedSinceCreation(false, NumEntityIndices);
		// what the model expects the iterator to stand on
		int32 Position = INDEX_NONE;
		bool bExhausted = false;
		auto StepModel = [this, Element, &AddedSinceCreation, &Position, &bExhausted]()
		{
			int32 Next = Model.FindNext(Element, Position);
			while (Model.Variant == ESparseStorageModelVariant::IteratorSkipsAddedElements && Next != INDEX_NONE && AddedSinceCreation[Next])
			{
				Next = Model.FindNext(Element, Next);
			}
			if (Next == INDEX_NONE)
			{
				bExhausted = true;
				return;
			}
			Model.Coverage.NumIteratorStepsToAddedElement += AddedSinceCreation[Next] ? 1 : 0;
			Model.Coverage.NumIteratorStepsFromReleasedChunk += (Position != INDEX_NONE && !Model.HasChunkAt(Element, Position)) ? 1 : 0;
			Position = Next;
		};

		// a pool that has had a chunk exists
		const bool bHadChunkArray = Model.GetPool(Element).NumSlots > 0;
		// the constructor steps to the first element
		FSparseElementIterator Iterator = Storage.CreateElementIterator(Struct);
		StepModel();
		while (CheckIteratorStep(Element, Iterator, bExhausted ? INDEX_NONE : Position) && !bExhausted)
		{
			const FStructView View = Iterator.GetElementView();
			if (!View.IsValid() || View.GetMemory() != Storage.GetMutableElementDataForEntity(MakeHandle(Position), Struct).GetMemory())
			{
				Fail(Element, Position, TEXT("the iterator's view is not the element of the entity index it stands on"));
				return;
			}

			if (RandomStream.RandRange(0, 2) == 0)
			{
				ChangeDuringIteration(Element, Position, AddedSinceCreation);
				if (!Result.Mismatch.IsEmpty() || !CheckIteratorValidity(Element, Iterator, Position))
				{
					return;
				}
			}
			++Iterator;
			StepModel();
		}

		// an iterator over a pool that has hosted no chunk is not checked
		if (Result.Mismatch.IsEmpty() && bHadChunkArray)
		{
			// the first entity index of the chunk past the chunk array, which is where the iterator stopped
			const FSparseStorageModel::FPool& Pool = Model.GetPool(Element);
			const int32 FirstPastChunkArray = Pool.NumSlots * Pool.ElementsPerChunk;
			if (FirstPastChunkArray < NumEntityIndices
				&& AddOne(Element, RandomStream.RandRange(FirstPastChunkArray, NumEntityIndices - 1), /*bWrite=*/true))
			{
				++Model.Coverage.NumExhaustedIteratorsSteppedAfterAdd;
				++Iterator;
				const bool bExpectValid = Model.Variant == ESparseStorageModelVariant::ExhaustedIteratorRevives;
				if (Iterator.IsValid() != bExpectValid)
				{
					Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected the exhausted iterator to be valid after another step: %d")
						, bExpectValid));
				}
			}
		}
	}

	void Step()
	{
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (Roll < StepRollEndAddOne)
		{
			const EElement Element = PickElement();
			const int32 EntityIndex = PickEntityIndex();
			AddOne(Element, EntityIndex, /*bWrite=*/RandomStream.RandRange(0, 2) != 0);
		}
		else if (Roll < StepRollEndAddRun)
		{
			const EElement Element = PickElement();
			TArray<int32> Run = PickRun(2, MaxAddRunLength);
			if (RandomStream.RandRange(0, 1) == 0)
			{
				Shuffle(Run);
			}
			for (const int32 EntityIndex : Run)
			{
				if (!AddOne(Element, EntityIndex, /*bWrite=*/RandomStream.RandRange(0, 2) != 0))
				{
					break;
				}
			}
		}
		else if (Roll < StepRollEndAddInstances)
		{
			AddInstances();
		}
		else if (Roll < StepRollEndRemoveOne)
		{
			const EElement Element = PickElement();
			const int32 Present = PickPresentEntityIndex(Element, 1, NumEntityIndices - 1);
			RemoveOne(Element, (Present != INDEX_NONE && RandomStream.RandRange(0, 4) != 0) ? Present : PickEntityIndex());
		}
		else if (Roll < StepRollEndRemoveRun)
		{
			const EElement Element = PickElement();
			for (const int32 EntityIndex : PickRun(8, MaxRemoveRunLength))
			{
				RemoveOne(Element, EntityIndex);
			}
		}
		else if (Roll < StepRollEndRemoveEntityRun)
		{
			RemoveEntityRun();
		}
		else if (Roll < StepRollEndWriteValue)
		{
			const EElement Element = PickValueElement();
			if (const int32 EntityIndex = PickPresentEntityIndex(Element, 1, NumEntityIndices - 1); EntityIndex != INDEX_NONE)
			{
				const FStructView View = Storage.GetMutableElementDataForEntity(MakeHandle(EntityIndex), GetStruct(Element));
				if (!View.IsValid())
				{
					Fail(Element, EntityIndex, TEXT("the mutable getter returns no element"));
					return;
				}
				const int32 Value = MakeValue();
				WriteValue(Element, View, Value);
				Model.GetPool(Element).Values[EntityIndex] = Value;
			}
		}
		else if (Roll < StepRollEndSetSpareLimit)
		{
			SetSpareLimit(RandomStream.RandRange(0, MaxSpareLimit));
		}
		else if (Roll < StepRollEndConfigure)
		{
			Configure(PickElement());
		}
		else if (Roll < StepRollEndDropPools)
		{
			DropPools();
		}
		else if (Roll < StepRollEndDeinitialize)
		{
			Deinitialize();
		}
		else
		{
			IterateWithChanges(PickElement());
		}
	}

	void Compare()
	{
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}

		// what is keyed by entity index first, so that a model that is wrong about an element is reported here whatever it does to the chunks
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			const EElement Element = static_cast<EElement>(ElementIndex);
			const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
			const FSparseStorageModel::FPool& Pool = Model.GetPool(Element);
			if (!CompareCount(Element))
			{
				return;
			}
			for (int32 EntityIndex = 0; EntityIndex < NumEntityIndices; ++EntityIndex)
			{
				const bool bExpectElement = Pool.Present[EntityIndex];
				const FStructView View = Storage.GetMutableElementDataForEntity(MakeHandle(EntityIndex), Struct);
				if (View.IsValid() != bExpectElement)
				{
					Fail(Element, EntityIndex, FString::Printf(TEXT("expected the mutable getter to return an element: %d"), bExpectElement));
					return;
				}
				const FConstStructView ConstView = GetConstStorage().GetElementDataForEntity(MakeHandle(EntityIndex), Struct);
				if (ConstView.IsValid() != bExpectElement || ConstView.GetMemory() != View.GetMemory())
				{
					Fail(Element, EntityIndex, TEXT("the const getter does not return the element the mutable getter returns"));
					return;
				}
				if (!bExpectElement)
				{
					continue;
				}
				if (HasValue(Element) && ReadValue(Element, ConstView) != Pool.Values[EntityIndex])
				{
					Fail(Element, EntityIndex, FString::Printf(TEXT("expected value %d, got %d"), Pool.Values[EntityIndex]
						, ReadValue(Element, ConstView)));
					return;
				}
			}
		}

		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			const EElement Element = static_cast<EElement>(ElementIndex);
			const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
			const FSparseStorageModel::FPool& Pool = Model.GetPool(Element);
			int32 NumSlotsInUse = 0;
			for (const TPair<int32, FSparseStorageModel::FChunk>& Pair : Pool.Chunks)
			{
				NumSlotsInUse = FMath::Max(NumSlotsInUse, Pair.Key + 1);
			}
			Model.Coverage.NumComparisonsWithFreeLastSlot += Pool.NumSlots > NumSlotsInUse ? 1 : 0;
			Model.Coverage.MaxAllocatedChunksOfPool = FMath::Max(Model.Coverage.MaxAllocatedChunksOfPool, Pool.Chunks.Num());
			if (!CompareBookkeeping(Element))
			{
				return;
			}
			const bool bHasChunks = Pool.Chunks.Num() > 0;
			Model.Coverage.NumAlignmentComparisonsOfOverAlignedChunks += (bHasChunks && Element == EElement::OverAligned) ? 1 : 0;
			const int32 ExpectedAlignment = bHasChunks ? Model.GetChunkAlignment(Element) : INDEX_NONE;
			const int32 Alignment = Storage.DebugGetPoolLayout(Struct).ChunkMallocAlignment;
			if (Alignment != ExpectedAlignment)
			{
				Fail(Element, INDEX_NONE, FString::Printf(TEXT("expected the chunks to be allocated with alignment %d, got %d"), ExpectedAlignment
					, Alignment));
				return;
			}
		}

		if (!AddressMismatch.IsEmpty())
		{
			Fail(AddressMismatchElement, AddressMismatchEntityIndex, AddressMismatch);
			return;
		}
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			const EElement Element = static_cast<EElement>(ElementIndex);
			const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
			// the iterator has to visit the elements the model has, in the order of their entity indices, and nothing else
			FSparseElementIterator Iterator = Storage.CreateElementIterator(Struct);
			for (int32 EntityIndex = Model.FindNext(Element, INDEX_NONE); EntityIndex != INDEX_NONE
				; EntityIndex = Model.FindNext(Element, EntityIndex))
			{
				const void* const Address = GetConstStorage().GetElementDataForEntity(MakeHandle(EntityIndex), Struct).GetMemory();
				ObserveAddress(Element, EntityIndex, Address);
				if (!AddressMismatch.IsEmpty())
				{
					Fail(AddressMismatchElement, AddressMismatchEntityIndex, AddressMismatch);
					return;
				}
				if (!Iterator.IsValid() || Iterator.GetEntityIndex() != EntityIndex || Iterator.GetElementView().GetMemory() != Address)
				{
					Fail(Element, EntityIndex, FString::Printf(TEXT("an iterator over the type does not visit the element next, it is valid: %d")
						, Iterator.IsValid()));
					return;
				}
				++Iterator;
			}
			if (Iterator.IsValid())
			{
				Fail(Element, Iterator.GetEntityIndex(), TEXT("an iterator over the type visits an entity index that has no element"));
				return;
			}
		}

		// returns at the first type that fails: Fail keeps only the first mismatch, so comparing the other types would report nothing
		for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
		{
			if (!CompareBulkVisits(static_cast<EElement>(ElementIndex)))
			{
				return;
			}
		}

		if (NumHookDestructions != Model.NumHookDestructions)
		{
			Fail(EElement::DestructorHook, INDEX_NONE, FString::Printf(TEXT("expected %d destructor calls, got %d"), Model.NumHookDestructions
				, NumHookDestructions));
		}
	}

	/** One call ForEachElement made. */
	struct FBulkVisitCall
	{
		int32 EntityIndex = INDEX_NONE;
		const void* Address = nullptr;
	};

	template<typename TFragment>
	void CollectTypedBulkVisitCalls(TArray<FBulkVisitCall>& OutMutableCalls, TArray<FBulkVisitCall>& OutConstCalls)
	{
		Storage.ForEachElement<TFragment>([&OutMutableCalls](TFragment& Fragment, const int32 EntityIndex)
		{
			OutMutableCalls.Add({ EntityIndex, &Fragment });
		});
		GetConstStorage().ForEachElement<TFragment>([&OutConstCalls](const TFragment& Fragment, const int32 EntityIndex)
		{
			OutConstCalls.Add({ EntityIndex, &Fragment });
		});
	}

	/**
	 * Made between two steps only: the model has no rule for a ForEachElement call that overlaps a change of the storage.
	 * @return whether every flavor of ForEachElement calls for the elements the model has, in the order of their entity indices, and no others.
	 */
	bool CompareBulkVisits(const EElement Element)
	{
		const TNotNull<const UScriptStruct*> Struct = GetStruct(Element);
		const FSparseStorageModel::FPool& Pool = Model.GetPool(Element);
		if (Pool.Chunks.Num() > 1)
		{
			++Model.Coverage.NumBulkVisitsOfSeveralChunksCompared;
		}

		TArray<int32> ExpectedEntityIndices;
		int32 PreviousChunkIndex = INDEX_NONE;
		for (int32 EntityIndex = Model.FindNext(Element, INDEX_NONE); EntityIndex != INDEX_NONE; EntityIndex = Model.FindNext(Element, EntityIndex))
		{
			const int32 ChunkIndex = EntityIndex / Pool.ElementsPerChunk;
			const bool bFirstOfChunk = ChunkIndex != PreviousChunkIndex;
			PreviousChunkIndex = ChunkIndex;
			if (!bFirstOfChunk || Model.Variant != ESparseStorageModelVariant::BulkVisitSkipsFirstElementOfChunk)
			{
				ExpectedEntityIndices.Add(EntityIndex);
			}
		}

		// the ForEachElement overloads, with the two typed ones first so that a type they do not take starts past them
		constexpr int32 TypedFlavor = 0;
		constexpr int32 ConstFlavor = 1;
		constexpr int32 RuntimeTypedFlavor = 2;
		constexpr int32 NumFlavors = 3;
		const TCHAR* FlavorNames[NumFlavors] = {};
		FlavorNames[TypedFlavor] = TEXT("typed");
		FlavorNames[ConstFlavor] = TEXT("const");
		FlavorNames[RuntimeTypedFlavor] = TEXT("runtime-typed");
		TArray<FBulkVisitCall> CallsOfFlavor[NumFlavors];
		TArray<FBulkVisitCall>& TypedCalls = CallsOfFlavor[TypedFlavor];
		TArray<FBulkVisitCall>& ConstCalls = CallsOfFlavor[ConstFlavor];
		switch (Element)
		{
		case EElement::Int: CollectTypedBulkVisitCalls<FTestFragment_SparseInt>(TypedCalls, ConstCalls); break;
		case EElement::NonZeroInt: CollectTypedBulkVisitCalls<FTestFragment_SparseIntNonZeroDefault>(TypedCalls, ConstCalls); break;
		case EElement::OverAligned: CollectTypedBulkVisitCalls<FTestFragment_SparseOverAligned>(TypedCalls, ConstCalls); break;
		// its destructor keeps the type out of CFragment, which the typed overloads require
		case EElement::DestructorHook: break;
		default: checkNoEntry(); break;
		}
		const int32 FirstFlavorIndex = Element == EElement::DestructorHook ? RuntimeTypedFlavor : TypedFlavor;
		int32 NumViewsOfOtherType = 0;
		Storage.ForEachElement(Struct, [&RuntimeTypedCalls = CallsOfFlavor[RuntimeTypedFlavor], &NumViewsOfOtherType, Struct]
			(const FStructView View, const int32 EntityIndex)
		{
			RuntimeTypedCalls.Add({ EntityIndex, View.GetMemory() });
			NumViewsOfOtherType += View.GetScriptStruct() == Struct ? 0 : 1;
		});
		if (NumViewsOfOtherType != 0)
		{
			Fail(Element, INDEX_NONE, FString::Printf(TEXT("the runtime-typed ForEachElement handed out %d views of another type")
				, NumViewsOfOtherType));
			return false;
		}

		// returns at the first mismatch: Fail keeps only the first one, and the address check needs a call that matched its entity index
		for (int32 FlavorIndex = FirstFlavorIndex; FlavorIndex < NumFlavors; ++FlavorIndex)
		{
			const TArray<FBulkVisitCall>& Calls = CallsOfFlavor[FlavorIndex];
			for (int32 CallIndex = 0; CallIndex < FMath::Max(Calls.Num(), ExpectedEntityIndices.Num()); ++CallIndex)
			{
				const int32 ExpectedEntityIndex = ExpectedEntityIndices.IsValidIndex(CallIndex) ? ExpectedEntityIndices[CallIndex] : INDEX_NONE;
				const int32 EntityIndex = Calls.IsValidIndex(CallIndex) ? Calls[CallIndex].EntityIndex : INDEX_NONE;
				// a call that reports INDEX_NONE is told from no call by the number of calls
				if (EntityIndex != ExpectedEntityIndex || Calls.IsValidIndex(CallIndex) != ExpectedEntityIndices.IsValidIndex(CallIndex))
				{
					Fail(Element, ExpectedEntityIndex, FString::Printf(
						TEXT("expected the %s ForEachElement to call next for entity index %d, got %d, -1 is no further call; %d calls, %d elements")
						, FlavorNames[FlavorIndex], ExpectedEntityIndex, EntityIndex, Calls.Num(), ExpectedEntityIndices.Num()));
					return false;
				}
				if (Calls[CallIndex].Address != GetConstStorage().GetElementDataForEntity(MakeHandle(EntityIndex), Struct).GetMemory())
				{
					Fail(Element, EntityIndex, FString::Printf(TEXT("the %s ForEachElement does not hand out the element of the entity index")
						, FlavorNames[FlavorIndex]));
					return false;
				}
			}
		}
		return true;
	}

	void Fail(const EElement Element, const int32 EntityIndex, const FString& Description)
	{
		Fail(FString::Printf(TEXT("type %s, entity index %d: %s"), GetName(Element), EntityIndex, *Description));
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			const FString Where = !bStarted ? FString(TEXT("before the first step"))
				: bCleanedUp ? FString(TEXT("after the cleanup")) : FString::Printf(TEXT("step %d"), StepIndex);
			Result.Mismatch = FString::Printf(TEXT("seed %d, %s, %s"), Seed, *Where, *Description);
		}
	}

	FSparseElementsStorage Storage;
	FSparseStorageModel Model;
	FRandomStream RandomStream;
	FSparseStorageRunResult Result;
	/** Holds mass.sparse.MaxSpareChunksPerPool at the limit the model has, and gives it back its value when the driver goes. */
	TOptional<FScopedCVar<int32>> SpareLimit;
	/** The first element address that was not where the model has it, reported by Compare. */
	FString AddressMismatch;
	EElement AddressMismatchElement = EElement::Int;
	int32 AddressMismatchEntityIndex = INDEX_NONE;
	/** The entity index whose DestructorHook element a removal in progress has to destroy, INDEX_NONE outside such a removal. */
	int32 HookEntityIndexBeingRemoved = INDEX_NONE;
	/** How often the destructor of a DestructorHook element has run. */
	int32 NumHookDestructions = 0;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 LastValue = 0;
	bool bStarted = false;
	bool bCleanedUp = false;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::SparseStorageModel

#endif // WITH_MASSENTITY_DEBUG
