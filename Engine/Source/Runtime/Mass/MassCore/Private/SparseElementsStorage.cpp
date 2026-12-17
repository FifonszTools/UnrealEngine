// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/SparseElementsStorage.h"
#include "HAL/IConsoleManager.h"
#include "Mass/EntityManager.h"
#include "Mass/TestableEnsures.h"

namespace UE::Mass
{
namespace Private
{
	int32 MaxSpareChunksPerSparsePool = 1;
	FAutoConsoleVariableRef CVarMaxSpareChunksPerSparsePool(TEXT("mass.sparse.MaxSpareChunksPerPool"), MaxSpareChunksPerSparsePool
		, TEXT("How many emptied chunks a sparse element pool keeps allocated for reuse; the rest are freed as they empty. ")
		TEXT("Raise it for element types that are added to and removed from many entities every frame. ")
		TEXT("Lowering it frees nothing right away: a pool holding more gives them up as it reuses them."));

	// tracked outside Shipping builds, wherever testableEnsureMsgf can report: where DO_ENSURE is enabled, and outside Test builds,
	// where it logs under a test scope whatever DO_ENSURE is
#if !UE_BUILD_SHIPPING && (DO_ENSURE || !UE_BUILD_TEST)
	// number of sparse element destructors on this thread's stack
	static thread_local int32 SparseElementDestructionDepth = 0;

	struct FScopedSparseElementDestruction
	{
		FScopedSparseElementDestruction()
		{
			++SparseElementDestructionDepth;
		}

		~FScopedSparseElementDestruction()
		{
			--SparseElementDestructionDepth;
		}
	};

	static bool IsDestroyingSparseElement()
	{
		return SparseElementDestructionDepth > 0;
	}
#else
	// the constructor and destructor are user-provided so that declaring one does not count as an unreferenced local
	struct FScopedSparseElementDestruction
	{
		FScopedSparseElementDestruction() {}
		~FScopedSparseElementDestruction() {}
	};

	constexpr bool IsDestroyingSparseElement()
	{
		return false;
	}
#endif // !UE_BUILD_SHIPPING && (DO_ENSURE || !UE_BUILD_TEST)
} // namespace Private

#if DO_CHECK && !UE_BUILD_SHIPPING
	/**
	 * Fatal when the calling FSparseElementsStorage method was reached from the destructor of an element that storage is destroying.
	 * @param ReturnExpression the return statement to run instead when a test scope has made the failure recoverable
	 */
	#define UE_MASS_SPARSE_STORAGE_CHECK_NOT_DESTROYING_ELEMENTS(ReturnExpression) \
		if (UNLIKELY(bDestroyingElements)) \
		{ \
			testableCheckfReturn(false, ReturnExpression \
				, "%hs: called from the destructor of a sparse element this storage is destroying", __FUNCTION__) \
		}

	/**
	 * Fatal when the calling FSparseElementsStorage method was reached while a ForEachElement call on that storage is in progress.
	 * The visit count is read relaxed: a call made from a visit's callable is ordered after the visit's increment by being on its thread,
	 * and a call racing with a visit on another thread is caught only if it reads the count after that increment.
	 * @param ReturnExpression the return statement to run instead when a test scope has made the failure recoverable
	 */
	#define UE_MASS_SPARSE_STORAGE_CHECK_NOT_VISITING(ReturnExpression) \
		if (UNLIKELY(NumActiveVisits.load(std::memory_order_relaxed) != 0)) \
		{ \
			testableCheckfReturn(false, ReturnExpression \
				, "%hs: called while a ForEachElement visit of this storage is in progress", __FUNCTION__) \
		}

	/** Both of the checks above, for the methods that make them before looking at what they were given. */
	#define UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(ReturnExpression) \
		UE_MASS_SPARSE_STORAGE_CHECK_NOT_DESTROYING_ELEMENTS(ReturnExpression) \
		UE_MASS_SPARSE_STORAGE_CHECK_NOT_VISITING(ReturnExpression)

	/** Marks the calling FSparseElementsStorage method's storage as running element destructors until the end of the enclosing scope. */
	#define UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION() \
		TGuardValue<bool> ElementDestructionGuard(bDestroyingElements, true)
#else
	#define UE_MASS_SPARSE_STORAGE_CHECK_NOT_DESTROYING_ELEMENTS(ReturnExpression)
	#define UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(ReturnExpression)
	#define UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION()
#endif // DO_CHECK && !UE_BUILD_SHIPPING

inline void SanitizeEntityHandleArray(TArray<FMassEntityHandle>& InOutEntityHandles)
{
	// sorting because data is stored in ascending Index order - EntityHandle.Index is used as the index to TypePool's elements
	InOutEntityHandles.Sort();
	if (InOutEntityHandles.IsEmpty() == false && InOutEntityHandles[0].IsSet() == false)
	{
		InOutEntityHandles.RemoveAll([](const FMassEntityHandle& Handle)
			{
				return Handle.IsSet() == false;
			});
	}
}

//-----------------------------------------------------------------------------
// FSparseElementsStorage::FTypeConfig
//-----------------------------------------------------------------------------
FSparseElementsStorage::FTypeConfig::FTypeConfig()
	: ElementType(FMassElement::StaticStruct())
{
	// this is a dummy constructor, used by FTypePool::DummyPool
}

//-----------------------------------------------------------------------------
// FSparseElementsStorage::FTypePool
//-----------------------------------------------------------------------------
FSparseElementsStorage::FTypePool::~FTypePool()
{
	testableEnsureMsgf(NumElements == 0 || UE::Mass::Private::IsDestroyingSparseElement() == false
		, "%hs: populated pool destroyed from a sparse element's destructor, which must not add or remove sparse elements", __FUNCTION__);

	UE::Mass::Private::FScopedSparseElementDestruction DestructionScope;
	for (FPackedStructDataChunk& PackedData : Chunks)
	{
		if (PackedData.RawMemory && PackedData.NumElements > 0 && PackedData.OccupationMask.IsEmpty() == false)
		{
			for (TBitArray<>::FIterator It(PackedData.OccupationMask); It; ++It)
			{
				if (It.GetValue())
				{
					// taken out of lookups, iteration and the pool's count before its destructor runs, as in Remove
					It.GetValue() = false;
					--NumElements;
					Config.GetType()->DestroyStruct(PackedData.GetElementUnsafe(It.GetIndex(), Config.GetElementSize()));
				}
			}
		}
	}
}

TNotNull<uint8*> FSparseElementsStorage::FTypePool::Add(const uint32 EntityIndex)
{
	testableEnsureMsgf(UE::Mass::Private::IsDestroyingSparseElement() == false
		, "%hs: called from a sparse element's destructor, which must not add or remove sparse elements", __FUNCTION__);

	const uint32 ChunkIndex = GetChunkIndex(EntityIndex);
	const uint32 ElementIndex = GetElementIndex(EntityIndex);

	FPackedStructDataChunk& PackedData = GetOrCreatePackedData(ChunkIndex);
	if (PackedData.HasElement(ElementIndex) == false)
	{
		uint8* Memory = PackedData.Add(ElementIndex, Config.GetElementSize());
		Config.GetType()->InitializeDefaultValue(Memory);
		++NumElements;
		return Memory;
	}

	return PackedData.GetElementUnsafe(ElementIndex, Config.GetElementSize());
}

TNotNull<uint8*> FSparseElementsStorage::FTypePool::Add(const uint32 EntityIndex, TNotNull<const uint8*> SourceData)
{
	TNotNull<uint8*> ElementPtr = Add(EntityIndex);
	Config.GetType()->CopyScriptStruct(ElementPtr, SourceData);
	return ElementPtr;
}

TNotNull<uint8*> FSparseElementsStorage::FTypePool::AddMove(const uint32 EntityIndex, TNotNull<uint8*> SourceData)
{
	TNotNull<uint8*> ElementPtr = Add(EntityIndex);
	// MoveAssignScriptStruct uses C++ move assignment for types that opt in via WithMoveAssign,
	// falling back to CopyScriptStruct for types without the trait.
	Config.GetType()->MoveAssignScriptStruct(ElementPtr, SourceData);
	return ElementPtr;
}

FStructView FSparseElementsStorage::FTypePool::Add_GetView(const uint32 EntityIndex)
{
	return { Config.GetType(), Add(EntityIndex) };
}

bool FSparseElementsStorage::FTypePool::Remove(const uint32 EntityIndex)
{
	testableEnsureMsgf(UE::Mass::Private::IsDestroyingSparseElement() == false
		, "%hs: called from a sparse element's destructor, which must not add or remove sparse elements", __FUNCTION__);

	const uint32 ChunkIndex = GetChunkIndex(EntityIndex);
	const uint32 ElementIndex = GetElementIndex(EntityIndex);

	FPackedStructDataChunk* PackedData = GetPackedData(ChunkIndex);
	uint8* Memory = PackedData ? PackedData->GetElement(ElementIndex, Config.GetElementSize()) : nullptr;
	if (Memory == nullptr)
	{
		return false;
	}

	// taken out of lookups, iteration and the pool's count before its destructor runs
	// the chunk's own count keeps the element until the destructor has returned, so a removal made from the destructor cannot release this chunk
	PackedData->OccupationMask[ElementIndex] = false;
	--NumElements;
	{
		UE::Mass::Private::FScopedSparseElementDestruction DestructionScope;
		Config.GetType()->DestroyStruct(Memory);
	}

	// fetched again, since a destructor that adds elements can have relocated Chunks' storage
	PackedData = GetPackedData(ChunkIndex);
	FMemory::Memzero(Memory, Config.GetElementSize());
	--PackedData->NumElements;

	if (PackedData->NumElements == 0)
	{
		ReleaseEmptyChunk(ChunkIndex);
	}
	return true;
}

FConstStructView FSparseElementsStorage::FTypePool::Get(const uint32 EntityIndex) const
{
	return FConstStructView(const_cast<FTypePool*>(this)->GetMutable(EntityIndex));
}

FStructView FSparseElementsStorage::FTypePool::GetMutable(const uint32 EntityIndex)
{
	const uint32 ChunkIndex = GetChunkIndex(EntityIndex);
	const uint32 ElementIndex = GetElementIndex(EntityIndex);

	if (FPackedStructDataChunk* PackedData = GetPackedData(ChunkIndex))
	{
		uint8* Memory = PackedData->GetElement(ElementIndex, Config.GetElementSize());
		return { Config.GetType(), Memory };
	}
	return {};
}

FStructView FSparseElementsStorage::FTypePool::GetOrCreateMutable(const uint32 EntityIndex)
{
	const uint32 ChunkIndex = GetChunkIndex(EntityIndex);
	const uint32 ElementIndex = GetElementIndex(EntityIndex);

	FPackedStructDataChunk& PackedData = GetOrCreatePackedData(ChunkIndex);
	// note that it's fine for Memory to be nullptr. The return value should always be checked for validity.
	uint8* Memory = PackedData.GetElement(ElementIndex, Config.GetElementSize());
	return {Config.GetType(), Memory};
}

FSparseElementsStorage::FPackedStructDataChunk* FSparseElementsStorage::FTypePool::GetPackedData(const uint32 ChunkIndex)
{
	return Chunks.IsValidIndex(ChunkIndex) ? &Chunks[ChunkIndex] : nullptr;
}

const FSparseElementsStorage::FPackedStructDataChunk* FSparseElementsStorage::FTypePool::GetPackedData(const uint32 ChunkIndex) const
{
	return Chunks.IsValidIndex(ChunkIndex) ? &Chunks[ChunkIndex] : nullptr;
}

FSparseElementsStorage::FPackedStructDataChunk& FSparseElementsStorage::FTypePool::GetOrCreatePackedData(const uint32 ChunkIndex)
{
	if (Chunks.IsValidIndex(ChunkIndex))
	{
		return Chunks[ChunkIndex];
	}

	++ChunkLayoutSerial;

	if (SpareChunks.Num() > 0)
	{
		return Chunks[Chunks.EmplaceAt(ChunkIndex, SpareChunks.Pop(EAllowShrinking::No))];
	}

	FPackedStructDataChunk& PackedData = Chunks[Chunks.EmplaceAt(ChunkIndex)];
	PackedData.Init(Config.ElementsPerChunk, Config.GetElementSize(), Config.GetElementAlignment());
	return PackedData;
}

void FSparseElementsStorage::FTypePool::ReleaseEmptyChunk(const uint32 EmptiedChunkIndex)
{
	if (SpareChunks.Num() < UE::Mass::Private::MaxSpareChunksPerSparsePool)
	{
		SpareChunks.Add(MoveTemp(Chunks[EmptiedChunkIndex]));
	}
	// destroys the chunk, which frees its memory unless the chunk was moved from above
	Chunks.RemoveAt(EmptiedChunkIndex);
	++ChunkLayoutSerial;
}

FSparseElementsStorage::FTypePool& FSparseElementsStorage::FTypePool::GetDummyPool()
{
	static FTypePool DummyPool;
	return DummyPool;
}

//-----------------------------------------------------------------------------
// FSparseElementsStorage::FSparseElementIterator
//-----------------------------------------------------------------------------
FMassEntityHandle FSparseElementIterator::GetEntityHandle(const FMassEntityManager& EntityManager) const
{
	return EntityManager.CreateEntityIndexHandle(GetEntityIndex());
}

FSparseElementIterator::FPosition FSparseElementIterator::StepFrom(const FSparseElementsStorage::FTypePool& InPool
	, const uint32 InElementsPerChunk, FPosition From)
{
	if (From.LayoutSerial != InPool.ChunkLayoutSerial)
	{
		// the cached chunk size does not describe the chunks of a rebuilt pool, so there is no position to step from
		if (UNLIKELY(InElementsPerChunk != InPool.Config.GetElementsPerChunk()))
		{
			From.Chunk = nullptr;
			From.ElementIndex = INDEX_NONE;
			From.bExhausted = true;
			return From;
		}
		From.LayoutSerial = InPool.ChunkLayoutSerial;
		From.Chunk = InPool.Chunks.IsValidIndex(From.ChunkIndex) ? &InPool.Chunks[From.ChunkIndex] : nullptr;
	}
	constexpr uint32 WordMask = NumBitsPerDWORD - 1;
	// a non-null Chunk sits at a valid index, so the chunk array's size is read only while the iterator stands on a position without a chunk
	while (From.Chunk != nullptr || From.ChunkIndex < InPool.Chunks.GetMaxIndex())
	{
		// null when the pool holds no chunk at ChunkIndex
		if (From.Chunk)
		{
			checkfSlow(static_cast<uint32>(From.Chunk->OccupationMask.Num()) == InElementsPerChunk
				, TEXT("OccupationMask does not hold exactly the pool's elements per chunk."));
			// InElementsPerChunk is a power of two no smaller than a word, so the mask is whole words
			// this scan is repeated in operator++, and the two change together
			const uint32* Words = From.Chunk->OccupationMask.GetData();
			for (uint32 NextIndex = From.ElementIndex + 1; NextIndex < InElementsPerChunk; NextIndex = (NextIndex | WordMask) + 1)
			{
				const uint32 Word = Words[NextIndex >> NumBitsPerDWORDLogTwo] & (~0u << (NextIndex & WordMask));
				if (Word != 0)
				{
					From.ElementIndex = (NextIndex & ~WordMask) + FMath::CountTrailingZeros(Word);
					return From;
				}
			}
		}
		// move to next chunk
		++From.ChunkIndex;
		From.ElementIndex = INDEX_NONE;
		From.LayoutSerial = InPool.ChunkLayoutSerial;
		From.Chunk = InPool.Chunks.IsValidIndex(From.ChunkIndex) ? &InPool.Chunks[From.ChunkIndex] : nullptr;
	}
	// the loop does not run when ChunkIndex is at or past the chunk array's end, which leaves ElementIndex as it was
	From.ElementIndex = INDEX_NONE;
	From.bExhausted = true;
	return From;
}

FStructView FSparseElementIterator::GetElementViewSlow(const FSparseElementsStorage::FTypePool& InPool, const uint32 InElementsPerChunk
	, const SIZE_T InElementSize, const UScriptStruct* InElementType, const int32 InChunkIndex, const uint32 InElementIndex)
{
	// a default-constructed or exhausted iterator, or one whose chunk a removal has released since the last increment
	if (InElementIndex >= InElementsPerChunk || InPool.Chunks.IsValidIndex(InChunkIndex) == false)
	{
		ReportStalePosition(/*bChunkInPool=*/false);
		return FStructView();
	}
	// a pool rebuilt with another chunk size leaves the cached bound and the chunk's mask apart, and no increment has run since
	if (InElementsPerChunk != InPool.Config.GetElementsPerChunk())
	{
		ReportStalePosition(/*bChunkInPool=*/true);
		return FStructView();
	}
	const FSparseElementsStorage::FPackedStructDataChunk& CurrentChunk = InPool.Chunks[InChunkIndex];
	checkSlow(static_cast<uint32>(CurrentChunk.OccupationMask.Num()) == InElementsPerChunk);
	// the bit test is repeated in GetElementView, and the two change together
	if (CurrentChunk.OccupationMask.GetData()[InElementIndex >> NumBitsPerDWORDLogTwo] & (1u << (InElementIndex & (NumBitsPerDWORD - 1))))
	{
		return FStructView(InElementType, &CurrentChunk.RawMemory[InElementIndex * InElementSize]);
	}
	// the element can have been removed since the last increment while the chunk stayed, or the chunk was released and created again
	ReportStalePosition(/*bChunkInPool=*/true);
	return FStructView();
}

void FSparseElementIterator::ReportStalePosition(const bool bChunkInPool)
{
	if (bChunkInPool)
	{
		testableEnsureMsgf(false, "UE::Mass::FSparseElementIterator::GetElementView: no element at the iterator's position");
	}
	else
	{
		testableEnsureMsgf(false
			, "UE::Mass::FSparseElementIterator::GetElementView: the iterator has no element position, or the iterator's chunk is not in the pool");
	}
}

//-----------------------------------------------------------------------------
// FSparseElementsStorage
//-----------------------------------------------------------------------------
void FSparseElementsStorage::Deinitialize()
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	testableEnsureMsgf(UE::Mass::Private::IsDestroyingSparseElement() == false
		, "%hs: called from a sparse element's destructor, which must not destroy sparse element pools", __FUNCTION__);

	UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION();
	TypePools.Reset();
}

void FSparseElementsStorage::DropTypePools(const FMassElementBitSet& ElementTypes)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	testableEnsureMsgf(UE::Mass::Private::IsDestroyingSparseElement() == false
		, "%hs: called from a sparse element's destructor, which must not destroy sparse element pools", __FUNCTION__);

	UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION();
	for (FMassElementBitSet::FIndexIterator It = ElementTypes.GetIndexIterator(); It; ++It)
	{
		if (TypePools.IsValidIndex(*It))
		{
			TypePools.RemoveAt(*It);
		}
	}
}

FSparseElementsStorage::FTypePool* FSparseElementsStorage::GetOrCreateTypePool(TNotNull<const UScriptStruct*> ElementType, const int32 InTypeIndex)
{
	const int32 TypeIndex = InTypeIndex == INDEX_NONE ? FMassElementBitSet::GetTypeIndex(ElementType) : InTypeIndex;

	if (!testableEnsureMsgf(TypeIndex != INDEX_NONE
		, "%hs: %ls has no element type index (rejected by or unavailable to the element struct tracker) and cannot host sparse elements"
		, __FUNCTION__, *ElementType->GetName()))
	{
		return nullptr;
	}

	if (TypePools.IsValidIndex(TypeIndex) == false)
	{
		TypePools.EmplaceAt(TypeIndex, FTypeConfig(ElementType));
	}

	return &TypePools[TypeIndex];
}

const FSparseElementsStorage::FTypePool* FSparseElementsStorage::GetTypePool(TNotNull<const UScriptStruct*> ElementType) const
{
	// FindStructTypeIndex rather than GetTypeIndex: a lookup must not mint a global element type index for a never-registered type
	const int32 TypeIndex = FMassElementBitSet::FStructTrackerWrapper::StructTracker.FindStructTypeIndex(ElementType);
	return TypePools.IsValidIndex(TypeIndex) ? &TypePools[TypeIndex] : nullptr;
}

FSparseElementsStorage::FTypePool* FSparseElementsStorage::GetTypePool(TNotNull<const UScriptStruct*> ElementType)
{
	// FindStructTypeIndex rather than GetTypeIndex: a lookup must not mint a global element type index for a never-registered type
	const int32 TypeIndex = FMassElementBitSet::FStructTrackerWrapper::StructTracker.FindStructTypeIndex(ElementType);
	return TypePools.IsValidIndex(TypeIndex) ? &TypePools[TypeIndex] : nullptr;
}

void FSparseElementsStorage::ForEachElement(TNotNull<const UScriptStruct*> ElementType
	, TFunctionRef<void(FStructView /*Element*/, int32 /*EntityIndex*/)> Callable)
{
	const FTypePool* TypePool = GetTypePool(ElementType);
	if (TypePool == nullptr || TypePool->GetNumElements() == 0)
	{
		return;
	}

	const FScopedElementVisit VisitScope(*this);
	const UScriptStruct* PoolElementType = TypePool->Config.GetType();
	const SIZE_T ElementSize = TypePool->Config.GetElementSize();
	ScanPool(*TypePool, [&Callable, PoolElementType, ElementSize](uint8* const ChunkMemory, const uint32 ElementIndex, const int32 EntityIndex)
		{
			Callable(FStructView(PoolElementType, &ChunkMemory[ElementIndex * ElementSize]), EntityIndex);
		});
}

FStructView FSparseElementsStorage::AddElementToEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return FStructView());
	checkSlow(!UE::Mass::IsA<FMassTag>(ElementType));
	const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);
	FTypePool* TypePool = GetOrCreateTypePool(ElementType, TypeIndex);
	return TypePool ? TypePool->Add_GetView(EntityHandle.Index) : FStructView();
}

bool FSparseElementsStorage::RemoveElementFromEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return false);
	FTypePool* TypePool = GetTypePool(ElementType);
	UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION();
	return TypePool && TypePool->Remove(EntityHandle.Index);
}

template<typename TContainer>
void FSparseElementsStorage::BatchAddElementToEntities(TContainer InEntityHandles, TNotNull<const UScriptStruct*> ElementType, TArray<FStructView>* OutAddedElements)
{
	const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);

	FTypePool* TypePool = GetOrCreateTypePool(ElementType, TypeIndex);
	if (TypePool == nullptr)
	{
		return;
	}
	// @todo TypePool.Add can be optimized by checking for index continuity and whether the following index is in the same chunk.
	if (OutAddedElements)
	{
		for (const FMassEntityHandle& EntityHandle : InEntityHandles)
		{
			OutAddedElements->Add(TypePool->Add_GetView(EntityHandle.Index));
		}
	}
	else
	{
		for (const FMassEntityHandle& EntityHandle : InEntityHandles)
		{
			TypePool->Add(EntityHandle.Index);
		}
	}
}

void FSparseElementsStorage::BatchAddElementToEntities(TArray<FMassEntityHandle>& InOutEntityHandles, TNotNull<const UScriptStruct*> ElementType, TArray<FStructView>* OutAddedElements)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	if (!ensureMsgf(UE::Mass::IsA<FMassElement>(ElementType) && !UE::Mass::IsA<FMassTag>(ElementType)
		, TEXT("%hs: %s is not an element type"), __FUNCTION__, *ElementType->GetName()))
	{
		return;
	}
	if (InOutEntityHandles.IsEmpty())
	{
		return;
	}

	SanitizeEntityHandleArray(InOutEntityHandles);
	BatchAddElementToEntities<TArray<FMassEntityHandle>&>(InOutEntityHandles, ElementType, OutAddedElements);
}

void FSparseElementsStorage::BatchAddElementToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, TNotNull<const UScriptStruct*> ElementType, TArray<FStructView>* OutAddedElements)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	if (!ensureMsgf(UE::Mass::IsA<FMassElement>(ElementType) && !UE::Mass::IsA<FMassTag>(ElementType)
		, TEXT("%hs: %s is not an element type"), __FUNCTION__, *ElementType->GetName()))
	{
		return;
	}
	if (InEntityHandles.IsEmpty())
	{
		return;
	}

	BatchAddElementToEntities<TArrayView<const FMassEntityHandle>>(InEntityHandles, ElementType, OutAddedElements);
}

void FSparseElementsStorage::BatchAddElementInstancesToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, const FStructArrayView& FragmentPayload)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	checkf(InEntityHandles.Num() == FragmentPayload.Num(), TEXT("%hs: Payload size is expected to match number of entity handles"), __FUNCTION__);
	const UScriptStruct* ElementType = FragmentPayload.GetScriptStruct();
	CA_ASSUME(ElementType);
	if (!testableEnsureMsgf(UE::Mass::IsA<FMassFragment>(ElementType) && UE::Mass::IsSparse(ElementType)
		, "%hs: %ls is not a sparse fragment type", __FUNCTION__, *ElementType->GetName()))
	{
		return;
	}
	const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);

	FTypePool* TypePool = GetOrCreateTypePool(ElementType, TypeIndex);
	if (TypePool == nullptr)
	{
		return;
	}
	for (int32 Index = 0; Index < InEntityHandles.Num(); ++Index)
	{
		TypePool->Add(InEntityHandles[Index].Index, static_cast<uint8*>(FragmentPayload.GetDataAt(Index)));
	}
}

void FSparseElementsStorage::BatchAddElementInstancesToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, FStructArrayView&& FragmentPayload)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	checkf(InEntityHandles.Num() == FragmentPayload.Num(), TEXT("%hs: Payload size is expected to match number of entity handles"), __FUNCTION__);
	const UScriptStruct* ElementType = FragmentPayload.GetScriptStruct();
	CA_ASSUME(ElementType);
	if (!testableEnsureMsgf(UE::Mass::IsA<FMassFragment>(ElementType) && UE::Mass::IsSparse(ElementType)
		, "%hs: %ls is not a sparse fragment type", __FUNCTION__, *ElementType->GetName()))
	{
		return;
	}
	const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);

	FTypePool* TypePool = GetOrCreateTypePool(ElementType, TypeIndex);
	if (TypePool == nullptr)
	{
		return;
	}
	for (int32 Index = 0; Index < InEntityHandles.Num(); ++Index)
	{
		TypePool->AddMove(InEntityHandles[Index].Index, static_cast<uint8*>(FragmentPayload.GetDataAt(Index)));
	}
}

void FSparseElementsStorage::BatchAddElementInstancesToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, const FConstStructView FragmentInstance)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	check(FragmentInstance.IsValid());
	const UScriptStruct* ElementType = FragmentInstance.GetScriptStruct();
	CA_ASSUME(ElementType);
	if (!testableEnsureMsgf(UE::Mass::IsA<FMassFragment>(ElementType) && UE::Mass::IsSparse(ElementType)
		, "%hs: %ls is not a sparse fragment type", __FUNCTION__, *ElementType->GetName()))
	{
		return;
	}
	const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);

	FTypePool* TypePool = GetOrCreateTypePool(ElementType, TypeIndex);
	if (TypePool == nullptr)
	{
		return;
	}
	for (int32 Index = 0; Index < InEntityHandles.Num(); ++Index)
	{
		TypePool->Add(InEntityHandles[Index].Index, FragmentInstance.GetMemory());
	}
}

int32 FSparseElementsStorage::BatchRemoveElementFromEntities(TArray<FMassEntityHandle>& InOutEntityHandles, TNotNull<const UScriptStruct*> ElementType)
{
	// tested here as well as in the overload below, so that a refused call leaves the caller's array unsorted
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return 0);
	SanitizeEntityHandleArray(InOutEntityHandles);
	return BatchRemoveElementFromEntities(MakeArrayView(InOutEntityHandles), ElementType);
}

int32 FSparseElementsStorage::BatchRemoveElementFromEntities(TArrayView<const FMassEntityHandle> InEntityHandles, TNotNull<const UScriptStruct*> ElementType)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return 0);
	if (InEntityHandles.IsEmpty())
	{
		return 0;
	}

	int32 TotalRemoved = 0;

	if (FTypePool* TypePool = GetTypePool(ElementType))
	{
		UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION();
		// @todo TypePool.Remove can be optimized by checking for index continuity and whether the following index is in the same chunk.
		for (const FMassEntityHandle& EntityHandle : InEntityHandles)
		{
			TotalRemoved += static_cast<int32>(TypePool->Remove(EntityHandle.Index));
		}
	}
	return TotalRemoved;
}

FStructView FSparseElementsStorage::GetMutableElementDataForEntity(const FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	checkSlow(!UE::Mass::IsA<FMassTag>(ElementType));
	if (FTypePool* TypePool = GetTypePool(ElementType))
	{
		return TypePool->GetMutable(EntityHandle.Index);
	}
	return {};
}

FConstStructView FSparseElementsStorage::GetElementDataForEntity(const FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType) const
{
	checkSlow(!UE::Mass::IsA<FMassTag>(ElementType));
	if (const FTypePool* TypePool = GetTypePool(ElementType))
	{
		return TypePool->Get(EntityHandle.Index);
	}
	return {};
}

void FSparseElementsStorage::RemoveEntity(FMassEntityHandle EntityHandle, const FMassElementBitSet& Elements)
{
	UE_MASS_SPARSE_STORAGE_CHECK_NOT_DESTROYING_ELEMENTS(return);
#if DO_CHECK && !UE_BUILD_SHIPPING
	// entity destruction makes this call for entities that hold no element, so a visit refuses only a call that has one to remove
	if (UNLIKELY(NumActiveVisits.load(std::memory_order_relaxed) != 0))
	{
		bool bHoldsElement = false;
		for (FMassElementBitSet::FIndexIterator It = Elements.GetIndexIterator(); It && !bHoldsElement; ++It)
		{
			bHoldsElement = TypePools.IsValidIndex(*It) && TypePools[*It].Get(EntityHandle.Index).IsValid();
		}
		if (bHoldsElement)
		{
			UE_MASS_SPARSE_STORAGE_CHECK_NOT_VISITING(return);
		}
	}
#endif // DO_CHECK && !UE_BUILD_SHIPPING
	UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION();
	for (FMassElementBitSet::FIndexIterator It = Elements.GetIndexIterator(); It; ++It)
	{
		if (TypePools.IsValidIndex(*It))
		{
			TypePools[*It].Remove(EntityHandle.Index);
		}
	}
}

void FSparseElementsStorage::ConfigureType(TNotNull<const UScriptStruct*> ElementType, FTypeConfig& Config)
{
	UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED(return);
	testableEnsureMsgf(UE::Mass::Private::IsDestroyingSparseElement() == false
		, "%hs: called from a sparse element's destructor, which must not configure sparse element types", __FUNCTION__);

	const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);

	if (!testableEnsureMsgf(TypeIndex != INDEX_NONE
		, "%hs: %ls has no element type index (rejected by or unavailable to the element struct tracker) and cannot host sparse elements"
		, __FUNCTION__, *ElementType->GetName()))
	{
		return;
	}

	// tested on the pool's chunks rather than its element count, which already leaves out an element whose destructor is running
	if (ensureMsgf(TypePools.IsValidIndex(TypeIndex) == false || TypePools[TypeIndex].Chunks.Num() == 0
		, TEXT("%hs: Configuring types after elements have been instantiated is not supported."), __FUNCTION__))
	{
		// iterators of the pool replaced below are invalid, and one used regardless must not trust its chunk pointer
		const uint32 NextLayoutSerial = TypePools.IsValidIndex(TypeIndex) ? TypePools[TypeIndex].ChunkLayoutSerial + 1 : 0;
		TypePools[TypePools.EmplaceAt(TypeIndex, Config)].ChunkLayoutSerial = NextLayoutSerial;
	}
}

#if WITH_MASSENTITY_DEBUG
FSparseElementsStorage::FDebugPoolLayout FSparseElementsStorage::DebugGetPoolLayout(TNotNull<const UScriptStruct*> ElementType) const
{
	FDebugPoolLayout Layout;
	if (const FTypePool* TypePool = GetTypePool(ElementType))
	{
		Layout.NumChunks = TypePool->Chunks.GetMaxIndex();
		bool bAlignmentsAgree = true;
		for (const FPackedStructDataChunk& Chunk : TypePool->Chunks)
		{
			bAlignmentsAgree = bAlignmentsAgree && (Layout.NumAllocatedChunks == 0 || Chunk.DebugMallocAlignment == Layout.ChunkMallocAlignment);
			Layout.ChunkMallocAlignment = Chunk.DebugMallocAlignment;
			++Layout.NumAllocatedChunks;
		}
		if (!bAlignmentsAgree)
		{
			Layout.ChunkMallocAlignment = INDEX_NONE;
		}
		Layout.NumSpareChunks = TypePool->SpareChunks.Num();
	}
	return Layout;
}
#endif // WITH_MASSENTITY_DEBUG

#undef UE_MASS_SPARSE_STORAGE_CHECK_NOT_DESTROYING_ELEMENTS
#undef UE_MASS_SPARSE_STORAGE_CHECK_NOT_VISITING
#undef UE_MASS_SPARSE_STORAGE_CHECK_MUTATION_ALLOWED
#undef UE_MASS_SPARSE_STORAGE_SCOPED_ELEMENT_DESTRUCTION

} // namespace UE::Mass
