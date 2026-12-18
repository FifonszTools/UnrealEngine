// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/MallocBinned4.h"
#include "AutoRTFM.h"
#include "HAL/LargePageHeap.h"
#include "HAL/SimplePageHeap.h"
#include "Templates/Function.h"
#include "GenericPlatform/GenericPlatformProcess.h"
#include "Stats/Stats.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "HAL/MallocTimer.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "HAL/MallocBinnedCommonUtils.h"


CSV_DECLARE_CATEGORY_MODULE_EXTERN(CORE_API, FMemory);

static constexpr uint32 MaxBinsPerBlock = UE_MB4_BLOCK_SIZE / UE_MBC_MIN_BIN_SIZE;
static constexpr uint16 InvalidFreeBlock = uint16(MaxBinsPerBlock);
static constexpr uint32 NumSentinelPoolInfos = 2 * UE_MB4_SMALL_POOL_COUNT;		// Active + Exhausted sentinel per pool table

// Bin sizes are based around getting the maximum amount of allocations per pool, with as little alignment waste as possible.
// Bin sizes should be close to even divisors of the system page size, and well distributed.
// All bins, but 8, must be 16-byte aligned.
// NOTE! If you are changing bins layout, make sure it is aligned with logic in SizeToPoolIndex!!!
constexpr uint16 MB4SmallBinSizes[] =
{
	8,
	16, 32, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192, 208, // +16
#if UE_MB4_BLOCK_SIZE == 32768
//	Bin		|	Divider (32KB) | Slack leftover per 32KB block
	256,		// /128
	288,		// /113	224b
	320,		// /102	128b
	384,		// /85	128b
	448,		// /73	64b
	512,		// /64
	576,		// /56	512b
	640,		// /51	128b
	720,		// /45	368b
	816,		// /40	128b
	928,		// /35	288b
	1024,		// /32
	1168,		// /28	64b
	1296,		// /25	368b
	1360,		// /24	128b
	1488,		// /22	32b
	1552,		// /21	176b
	1632,		// /20	128b
	1696,		// /19	544b
	1808,		// /18	224b
	1920,		// /17	128b
	2048,		// /16
	2176,		// /15	128b
	2336,		// /14	64b
	2512,		// /13	112b
	2720,		// /12	128b
	2976,		// /11	32b
	3264,		// /10	128b
	3632,		// /9	80b
	4096,		// /8
	4672,		// /7	64b
	5456,		// /6	32b
	6544,		// /5	48b
	8192,		// /4
	10912		// /3	32b
#elif UE_MB4_BLOCK_SIZE == 65536
//	Bin		|	Divider (64KB) | Slack leftover per 64KB block
	256,		// /256
	288,		// /227	160b
	320,		// /204	256b
	384,		// /170	256b
	448,		// /146	128b
	512,		// /128
	560,		// /117	16b
	624,		// /105	16b
	720,		// /91	16b
	816,		// /80	256b
	912,		// /71	784b
	1024,		// /64
	1168,		// /56	128b
	1392,		// /47	112b
	1520,		// /43	176b
	1680,		// /39	16b
	1872,		// /35	16b
	2048,		// /32
	2256,		// /29	112b
	2608,		// /25	336b
	2976,		// /22	64b
	3264,		// /20	256b
	3632,		// /18	160b
	4096,		// /16
	4368,		// /15	16b
	4672,		// /14	128b
	5040,		// /13	16b
	5456,		// /12	64b
	5952,		// /11	64b
	6544,		// /10	96b
	7280,		// /9	16b
	8192,		// /8
	9360,		// /7	16b
	10912,		// /6	64b
	13104,		// /5	16b
	16384,		// /4
	21840,		// /3	16b
#	if UE_MB4_MAX_SMALL_POOL_SIZE > 21840
		32768	// /2
#	endif
#else
#	error "UE_MB4_BLOCK_SIZE must be 32768 or 65536"
#endif
};

FMallocBinned4* FMallocBinned4::MallocBinned4 = nullptr;
// Mapping of sizes to small table indices
uint8 FMallocBinned4::MemSizeToPoolIndex[SIZE_TO_POOL_INDEX_NUM] = { 0 };
uint8 FMallocBinned4::MemSizeToPoolIndexLarge[SIZE_TO_POOL_INDEX_LARGE_NUM] = { 0 };

template <>
thread_local FMallocBinned4::FPerThreadFreeBlockLists* FMallocBinned4::FPerThreadFreeBlockLists::ThreadSingleton = nullptr;

// Information about a piece of free memory - either a single bin or a whole block
struct FMB4FreeBlock
{
	inline FMB4FreeBlock(uint32 InPageSize, uint16 InBinSize, FMallocBinned4::EBlockCanary InCanary)
		: BinSize(InBinSize)
		, CanaryAndForkState(InCanary)
		, NextFreeBlockIndex(InvalidFreeBlock)
	{
		NumFreeBins = uint16(InPageSize / InBinSize);
	}

	inline void* AllocateBin()
	{
		--NumFreeBins;
		// allocate high-to-low: offset 0 (the header location) is returned last
		return (uint8*)this + NumFreeBins * BinSize;
	}

	// Used by ValidateActivePools only
	FORCEINLINE FMB4FreeBlock* GetNextFreeBlock() const
	{
		if (NextFreeBlockIndex == InvalidFreeBlock)
		{
			return nullptr;
		}
		uint8* BlockBase = (uint8*)AlignDown(this, UE_MB4_BLOCK_SIZE);
		return (FMB4FreeBlock*)(BlockBase + NextFreeBlockIndex * sizeof(FMB4FreeBlock));
	}

	FORCEINLINE uint64 GetBaseAddress() const
	{
		return AlignDown(uint64(this), uint64(UE_MB4_BLOCK_SIZE));
	}

	//constexpr static uint32 MaxBitsForBinSize	 = 32 - FMath::CountLeadingZeros(UE_MB4_MAX_SMALL_POOL_SIZE));
	//constexpr static uint32 MaxBitsForFreeBins = 32 - FMath::CountLeadingZeros(UE_MB4_BLOCK_SIZE / UE_MBC_MIN_BIN_SIZE);
	//constexpr static uint32 InvalidNextFreeBlock = 1u << MaxBitsForFreeBins;
	static_assert(MaxBinsPerBlock <= UINT16_MAX, "NextFreeBlockIndex should fit in 16 bits");

	uint16 BinSize;						// Size of the bins
	FMallocBinned4::EBlockCanary CanaryAndForkState;	// Canary value; two valid values when fork support is active
	uint16 NumFreeBins;					// Number of consecutive free bins here, at least 1
	uint16 NextFreeBlockIndex;			// Bin index within UE_MB4_BLOCK_SIZE block of next recycled FMB4FreeBlock, or InvalidFreeBlock
};

FMallocBinned4::FPoolInfo::FPoolInfo()
	: Taken(0)
	, FirstFreeBlockIndex(InvalidFreeBlock)
	, Canary(ECanary::Invalid)
	, NextPoolInfoIndex(0)
	, PrevPoolInfoIndex(0)
{
}

void FMallocBinned4::FPoolInfo::CheckCanary(ECanary ShouldBe) const
{
	if (UNLIKELY(Canary != ShouldBe))
	{
		UE_LOGF(LogMemory, Fatal, "MallocBinned4 Corruption Canary was 0x%x, should be 0x%x", int32(Canary), int32(ShouldBe));
	}
}

void FMallocBinned4::FPoolInfo::SetCanary(ECanary ShouldBe, bool bPreexisting, bool bGuaranteedToBeNew)
{
	if (bPreexisting)
	{
		if (UNLIKELY(bGuaranteedToBeNew))
		{
			UE_LOGF(LogMemory, Fatal, "MallocBinned4 Corruption Canary was 0x%x, should be 0x%x. This block is both preexisting and guaranteed to be new; which makes no sense.", int32(Canary), int32(ShouldBe));
		}
		if (ShouldBe == ECanary::Invalid)
		{
			if (UNLIKELY(Canary != ECanary::Allocated))
			{
				UE_LOGF(LogMemory, Fatal, "MallocBinned4 Corruption Canary was 0x%x, will be 0x%x because this block should be preexisting and in use.", int32(Canary), int32(ShouldBe));
			}
		}
		else if (UNLIKELY(Canary != ShouldBe))
		{
			UE_LOGF(LogMemory, Fatal, "MallocBinned4 Corruption Canary was 0x%x, should be 0x%x because this block should be preexisting.", int32(Canary), int32(ShouldBe));
		}
	}
	else
	{
		if (bGuaranteedToBeNew)
		{
			if (UNLIKELY(Canary != ECanary::Invalid))
			{
				UE_LOGF(LogMemory, Fatal, "MallocBinned4 Corruption Canary was 0x%x, will be 0x%x. This block is guaranteed to be new yet is it already assigned.", int32(Canary), int32(ShouldBe));
			}
		}
		else if (UNLIKELY(Canary != ShouldBe && Canary != ECanary::Invalid))
		{
			UE_LOGF(LogMemory, Fatal, "MallocBinned4 Corruption Canary was 0x%x, will be 0x%x does not have an expected value.", int32(Canary), int32(ShouldBe));
		}
	}
	Canary = ShouldBe;
}

FMB4FreeBlock* FMallocBinned4::FPoolInfo::GetFirstFreeBlock(uint64 BlockBase) const
{
	return (FMB4FreeBlock*)(BlockBase + uint64(FirstFreeBlockIndex) * sizeof(FMB4FreeBlock));
}

void FMallocBinned4::FPoolInfo::SetFirstFreeBlock(FMB4FreeBlock* FreeBlock)
{
	FirstFreeBlockIndex = uint16(((uint8*)FreeBlock - (uint8*)FreeBlock->GetBaseAddress()) / sizeof(FMB4FreeBlock));
}

bool FMallocBinned4::FPoolInfo::HasFreeBin(uint64 BlockBase) const
{
	CheckCanary(ECanary::Allocated);
	return (FirstFreeBlockIndex != InvalidFreeBlock) && GetFirstFreeBlock(BlockBase)->NumFreeBins != 0;
}

void* FMallocBinned4::FPoolInfo::AllocateBin(uint64 BlockBase)
{
	check(HasFreeBin(BlockBase));
	++Taken;
	FMB4FreeBlock* First = GetFirstFreeBlock(BlockBase);
	void* Result = First->AllocateBin();
	if (First->NumFreeBins == 0)
	{
		FirstFreeBlockIndex = First->NextFreeBlockIndex;
		check(FirstFreeBlockIndex == InvalidFreeBlock || GetFirstFreeBlock(BlockBase)->NumFreeBins != 0);
	}
	return Result;
}

struct FMallocBinned4::Private
{
	static MallocBinnedPrivate::TGlobalRecycler<UE_MB4_SMALL_POOL_COUNT> GGlobalRecycler;

	static void FreeBundles(FMallocBinned4& Allocator, FBundleNode* BundlesToRecycle, uint32 InPoolIndex)
	{
		FPoolTable& Table = Allocator.SmallPoolTables[InPoolIndex];
		const uint16 BinSize = MB4SmallBinSizes[InPoolIndex];

		UE::TUniqueLock Lock(Table.Mutex);

		FBundleNode* Node = BundlesToRecycle;
		do
		{
			FBundleNode* NextNode = Node->GetNextNodeInCurrentBundle();
			FPoolInfo* NodePool = Allocator.GetBlockPoolInfo(Node);
			NodePool->CheckCanary(FPoolInfo::ECanary::Allocated);

			FMB4FreeBlock* Free = (FMB4FreeBlock*)Node;
			const uint64 BlockBase = Free->GetBaseAddress();

			// If this pool was exhausted, move to available list.
			if (NodePool->FirstFreeBlockIndex == InvalidFreeBlock)
			{
				Table.ActivePools.LinkToFront(NodePool);
			}
			else
			{
				// If we are freeing memory in this pool it must have the current canary and not the pre-fork one. All caches should have been cleared when forking.
				check(NodePool->GetFirstFreeBlock(BlockBase)->CanaryAndForkState == EBlockCanary::Zero || NodePool->GetFirstFreeBlock(BlockBase)->CanaryAndForkState == Allocator.CurrentCanary);
			}

			// Free a pooled allocation.
			Free->NumFreeBins = 1;
			Free->NextFreeBlockIndex = NodePool->FirstFreeBlockIndex;
			Free->BinSize = BinSize;
			Free->CanaryAndForkState = Allocator.CurrentCanary;
			NodePool->SetFirstFreeBlock(Free);

			UE_MBC_UPDATE_STATS(--Table.TotalUsedBins);

			// Free this pool.
			check(NodePool->Taken >= 1);
			if (--NodePool->Taken == 0)
			{
				NodePool->SetCanary(FPoolInfo::ECanary::Invalid, true, false);
				void* BasePtrOfNode = (void*)BlockBase;

				// Remove this pool from ActiveLoops as it no longer has any allocations in it
				Table.ActivePools.RemoveFromList(NodePool);
				check(Allocator.PlatformHeap.Contains(BasePtrOfNode));
				{
					//UE::TUniqueLock InnerLock(Allocator.ExternalAllocMutex);
					//this does not need to be protected by a lock as long as it is unregistered before it is freed, so no one else will allocate and use this block
					Allocator.UnregisterBlock(BasePtrOfNode);
				}
				Allocator.PlatformHeap.Free(BasePtrOfNode);

#if UE_MB4_ALLOCATOR_STATS
				const int NumBinsInBlock = UE_MB4_BLOCK_SIZE / BinSize;
				Table.TotalAllocatedBins -= NumBinsInBlock;
				Table.TotalAllocatedMem -= UE_MB4_BLOCK_SIZE;
				AllocatedOSSmallPoolMemory.fetch_sub((int64)UE_MB4_BLOCK_SIZE, std::memory_order_relaxed);
#endif
			}

			Node = NextNode;
		} while (Node);
	}

#if BINNED4_FORK_SUPPORT
	static void CheckThreadFreeBlockListsForFork()
	{
		if(GMallocBinnedPerThreadCaches)
		{
			UE::TUniqueLock Lock(GetFreeBlockListsRegistrationMutex());
			TArray<FPerThreadFreeBlockLists*>& List = GetRegisteredFreeBlockLists();
			UE_CLOGF(List.Num() == 1 && List[0] != FPerThreadFreeBlockLists::Get(), LogMemory, Fatal, "There was a thread-local free list at fork time which did not belong to the main forking thread. No other threads should be alive at fork time. If threads are spawned before forking, they must be killed and FMallocBinned4::ClearAndDisableTLSCachesOnCurrentThread() must be called.");
			UE_CLOGF(List.Num() > 1, LogMemory, Fatal, "There were multiple thread-local free lists at fork time. No other threads should be alive at fork time. If threads are spawned before forking, they must be killed and FMallocBinned4::ClearAndDisableTLSCachesOnCurrentThread() must be called.");
		}
	}
#endif
};

MallocBinnedPrivate::TGlobalRecycler<UE_MB4_SMALL_POOL_COUNT> FMallocBinned4::Private::GGlobalRecycler;

void FMallocBinned4::FPoolList::Init(FPoolInfo* InPoolInfos, uint32 InSentinelIndex)
{
	PoolInfos = InPoolInfos;
	SentinelIndex = InSentinelIndex;
	Clear();
}

FORCEINLINE void FMallocBinned4::FPoolList::Clear()
{
	// Create a circular list - the sentinel points to itself
	PoolInfos[SentinelIndex].NextPoolInfoIndex = SentinelIndex;
	PoolInfos[SentinelIndex].PrevPoolInfoIndex = SentinelIndex;
}

FORCEINLINE bool FMallocBinned4::FPoolList::IsEmpty() const
{
	return PoolInfos[SentinelIndex].NextPoolInfoIndex == SentinelIndex;
}

FORCEINLINE FMallocBinned4::FPoolInfo& FMallocBinned4::FPoolList::GetFrontPool()
{
	check(!IsEmpty());
	return PoolInfos[PoolInfos[SentinelIndex].NextPoolInfoIndex];
}

void FMallocBinned4::FPoolList::InsertToFront(FPoolInfo* Pool)
{
	const uint32 PoolIndex = IndexOf(Pool);
	const uint32 OldFront = PoolInfos[SentinelIndex].NextPoolInfoIndex;
	Pool->PrevPoolInfoIndex = SentinelIndex;
	Pool->NextPoolInfoIndex = OldFront;
	PoolInfos[OldFront].PrevPoolInfoIndex = PoolIndex;
	PoolInfos[SentinelIndex].NextPoolInfoIndex = PoolIndex;
}

void FMallocBinned4::FPoolList::RemoveFromList(FPoolInfo* Pool)
{
	const uint32 Prev = Pool->PrevPoolInfoIndex;
	const uint32 Next = Pool->NextPoolInfoIndex;
	PoolInfos[Prev].NextPoolInfoIndex = Next;
	PoolInfos[Next].PrevPoolInfoIndex = Prev;
}

void FMallocBinned4::FPoolList::LinkToFront(FPoolInfo* Pool)
{
	RemoveFromList(Pool);
	InsertToFront(Pool);
}

FMallocBinned4::FPoolInfo& FMallocBinned4::FPoolList::PushNewPoolToFront(FMallocBinned4& Allocator, FPoolTable& Table, uint32 InPoolIndex)
{
	LLM_PLATFORM_SCOPE(ELLMTag::FMalloc);

	void* FreePtr = Allocator.PlatformHeap.Malloc(UE_MB4_BLOCK_SIZE, UE_MB4_BLOCK_SIZE);

	FMB4FreeBlock* Free = new (FreePtr) FMB4FreeBlock(UE_MB4_BLOCK_SIZE, MB4SmallBinSizes[InPoolIndex], Allocator.CurrentCanary);
	check(IsAligned(Free, UE_MB4_BLOCK_SIZE));

#if UE_MB4_ALLOCATOR_STATS
	Table.TotalAllocatedBins += Free->NumFreeBins;
	Table.TotalAllocatedMem += UE_MB4_BLOCK_SIZE;
	AllocatedOSSmallPoolMemory.fetch_add((int64)UE_MB4_BLOCK_SIZE, std::memory_order_relaxed);
#endif

	// no need to protect it by a lock
	//UE::TUniqueLock Lock(Allocator.ExternalAllocMutex);
	Allocator.RegisterBlock(FreePtr, InPoolIndex);
	FPoolInfo* BlockInfo = Allocator.GetBlockPoolInfo(Free);
	BlockInfo->CheckCanary(FPoolInfo::ECanary::Invalid);
	BlockInfo->SetCanary(FPoolInfo::ECanary::Allocated, false, false);
	InsertToFront(BlockInfo);
	BlockInfo->Taken = 0;
	BlockInfo->SetFirstFreeBlock(Free);

	return *BlockInfo;
}

FORCEINLINE uint32 FMallocBinned4::FPoolList::IndexOf(const FPoolInfo* Pool) const
{
	return uint32(Pool - PoolInfos);
}

FMallocBinned4::FMallocBinned4()
	: PlatformHeap(*FPlatformMemory::GetPlatformHeapAllocator())	//-V522 MB4 should be used only on platforms that implement the platform heap
{
	check(&PlatformHeap);

	static bool bOnce = false;
	check(!bOnce); // this is now a singleton-like thing and you cannot make multiple copies
	bOnce = true;
	
	static_assert(sizeof(FMB4FreeBlock) <= MB4SmallBinSizes[0], "sizeof(FMB4FreeBlock)  must be fit in smallest allocation size handled by FMallocBinned4.");
	static_assert(sizeof(FBundleNode) <= MB4SmallBinSizes[0], "sizeof(FBundleNode) must fit in smallest allocation size handled by FMallocBinned4.");
	static_assert(sizeof(FMallocBinned4::FPoolInfo) == 16, "FPoolInfo must remain 16 bytes");
	static_assert(UE_MB4_SMALL_POOL_COUNT <= FMallocBinned4::PoolIndexMask, "PoolIndex must fit in PoolEntry bits[6:0]");
	//TODO: static assert on poolinfo ranges in the FSlotAllocator

	const FGenericPlatformMemoryConstants Constants = FPlatformMemory::GetConstants();
	OsAllocationGranularity = Constants.BinnedAllocationGranularity ? (uint32)Constants.BinnedAllocationGranularity : UE_MB4_BLOCK_SIZE;

	static_assert(FMath::IsPowerOfTwo(UE_MB4_BLOCK_SIZE), "OS page size must be a power of two");
	checkf(Constants.AddressLimit > UE_MB4_BLOCK_SIZE, TEXT("OS address limit must be greater than the page size")); // Check to catch 32 bit overflow in AddressLimit

	static_assert(MB4SmallBinSizes[UE_MB4_SMALL_POOL_COUNT - 1] == UE_MB4_MAX_SMALL_POOL_SIZE, "UE_MB4_MAX_SMALL_POOL_SIZE must equal the largest bin size");
	static_assert(UE_ARRAY_COUNT(MB4SmallBinSizes) == UE_MB4_SMALL_POOL_COUNT, "Number of bins in MB4SmallBinSizes must match UE_MB4_SMALL_POOL_COUNT");
	static_assert(UE_ARRAY_COUNT(MB4SmallBinSizes) <= 256, "Number of bins in MB4SmallBinSizes fit in one byte");

	// Init pool tables.
	for (uint32 Index = 0; Index != UE_MB4_SMALL_POOL_COUNT; ++Index)
	{
		checkf(Index == 0 || MB4SmallBinSizes[Index - 1] < MB4SmallBinSizes[Index], TEXT("Small bin sizes must be strictly increasing"));
		checkf(MB4SmallBinSizes[Index] <= UE_MB4_BLOCK_SIZE, TEXT("Small bin size must be small enough to fit into a page"));
		checkf(MB4SmallBinSizes[Index] % UE_MBC_MIN_SMALL_POOL_ALIGNMENT == 0, TEXT("Small bin size must be a multiple of UE_MBC_MINIMUM_ALIGNMENT"));
	}

	// Set up pool mappings
	uint8* IndexEntry = MemSizeToPoolIndex;
	uint32 PoolIndex  = 0;
	for (uint32 Index = 0; Index != SIZE_TO_POOL_INDEX_NUM; ++Index)
	{
		const uint32 BinSize = Index << UE_MBC_BIN_SIZE_SHIFT; // inverse of int32 Index = int32((Size >> UE_MBC_BIN_SIZE_SHIFT));
		while (MB4SmallBinSizes[PoolIndex] < BinSize)
		{
			++PoolIndex;
			check(PoolIndex != UE_MB4_SMALL_POOL_COUNT);
		}
		check(PoolIndex < 256);
		*IndexEntry++ = uint8(PoolIndex);
	}

	// 16-byte granular pool-index table for sizes > 320 (compute path handles smaller sizes).
	{
		uint8* LargeIndexEntry = MemSizeToPoolIndexLarge;
		uint32 LargePoolIndex = 0;
		for (uint32 Index = 0; Index != SIZE_TO_POOL_INDEX_LARGE_NUM; ++Index)
		{
			const uint32 LargestSizeInSlot = (LARGE_POOL_INDEX_MIN_SIZE + 15) + (Index << 4);
			while (MB4SmallBinSizes[LargePoolIndex] < LargestSizeInSlot)
			{
				++LargePoolIndex;
				check(LargePoolIndex != UE_MB4_SMALL_POOL_COUNT);
			}
			check(LargePoolIndex < 256);
			*LargeIndexEntry++ = uint8(LargePoolIndex);
		}
	}

	BinsBaseAddress = PlatformHeap.GetSlotHeapBaseAddress();
	BinsReservationSize = FSlotHeap::PlatformSlotHeapReservationSize;
	MaxBlocksNum = uint32(BinsReservationSize / UE_MB4_BLOCK_SIZE);
	const uint32 NumPoolInfoEntries = MaxBlocksNum + NumSentinelPoolInfos;
	const SIZE_T MetadataBytes = MaxBlocksNum + NumPoolInfoEntries * sizeof(FPoolInfo);

	BlockFlags = (uint8*)AllocateMetaDataMemory(MetadataBytes);
	checkf(BlockFlags, TEXT("FMallocBinned4 failed to reserve %" SIZE_T_FMT " metadata bytes"), MetadataBytes);
	UE_MBC_UPDATE_STATS(PoolInfoMemory += int64(MetadataBytes));
	FMemory::Memset(BlockFlags, UnregisteredBlock, MaxBlocksNum);

	PoolInfos = (FPoolInfo*)(BlockFlags + MaxBlocksNum);
	DefaultConstructItems<FPoolInfo>(PoolInfos, NumPoolInfoEntries);

	for (uint32 TableIndex = 0; TableIndex < UE_MB4_SMALL_POOL_COUNT; ++TableIndex)
	{
		SmallPoolTables[TableIndex].ActivePools.Init(PoolInfos, MaxBlocksNum + 2 * TableIndex);
		SmallPoolTables[TableIndex].ExhaustedPools.Init(PoolInfos, MaxBlocksNum + 2 * TableIndex + 1);
	}

	MallocBinned4 = this;
	GFixedMallocLocationPtr = (FMalloc**)(&MallocBinned4);
}

FMallocBinned4::~FMallocBinned4()
{
	if (BlockFlags)
	{
		const SIZE_T MetadataBytes = MaxBlocksNum + (MaxBlocksNum + NumSentinelPoolInfos) * sizeof(FPoolInfo);
		FreeMetaDataMemory(BlockFlags, MetadataBytes);
		UE_MBC_UPDATE_STATS(PoolInfoMemory -= int64(MetadataBytes));
	}
}

uint32 FMallocBinned4::PoolIndexToBinSize(uint32 PoolIndex) const
{
	return MB4SmallBinSizes[PoolIndex];
}

void FMallocBinned4::OnPreFork()
{
#if BINNED4_FORK_SUPPORT
	// Trim caches so we don't use them in the child process and cause pages to be copied
	if (GMallocBinnedPerThreadCaches)
	{
		FMallocBinnedCommonUtils::FlushCurrentThreadCache(*this);
		FMallocBinned4::Private::CheckThreadFreeBlockListsForFork();
	}

	for (int32 PoolIndex = 0; PoolIndex < UE_ARRAY_COUNT(SmallPoolTables); ++PoolIndex)
	{
		while (FBundleNode* Node = FMallocBinned4::Private::GGlobalRecycler.PopBundle(PoolIndex))
		{
			FMallocBinned4::Private::FreeBundles(*this, Node, PoolIndex);
		}
	}
#endif // BINNED4_FORK_SUPPORT
}

void FMallocBinned4::OnPostFork()
{
#if BINNED4_FORK_SUPPORT
	if (GMallocBinnedPerThreadCaches)
	{
		FMallocBinnedCommonUtils::FlushCurrentThreadCache(*this);
		FMallocBinned4::Private::CheckThreadFreeBlockListsForFork();
	}

	UE_CLOGF(CurrentCanary != EBlockCanary::PreFork, LogMemory, Fatal, "FMallocBinned4 only supports forking once!");

	OldCanary = CurrentCanary;
	CurrentCanary = EBlockCanary::PostFork;

	// Mark all currently registered small-pool blocks as pre-fork (bit 7) in the side table
	{
		UE::TUniqueLock Lock(ExternalAllocMutex);
		for (uint32 i = 0; i < MaxBlocksNum; ++i)
		{
			if (BlockFlags[i] != UnregisteredBlock)
			{
				BlockFlags[i] |= PreForkFlag;
			}
		}
	}

	for (FPoolTable& Table : SmallPoolTables)
	{
		UE::TUniqueLock Lock(Table.Mutex);
		// Clear our list of partially used pages so we don't dirty them and cause them to become unshared with the parent process
		Table.ActivePools.Clear();
		Table.ExhaustedPools.Clear();
	}
#endif
}

bool FMallocBinned4::IsInternallyThreadSafe() const
{ 
	return true;
}

FORCEINLINE static bool MB4UseSmallAlloc(SIZE_T Size, uint32 Alignment)
{
	return ((Size <= UE_MB4_MAX_SMALL_POOL_SIZE) & (Alignment <= UE_MBC_STANDARD_ALIGNMENT)); // one branch, not two
}

SIZE_T FMallocBinned4::QuantizeSize(SIZE_T Count, uint32 Alignment)
{
	Alignment = FMath::Max<uint32>(Alignment, UE_MBC_MIN_SMALL_POOL_ALIGNMENT);

	bool bUseSmallPool = MB4UseSmallAlloc(Count, Alignment);
	if (!bUseSmallPool)
	{
		bUseSmallPool = PromoteToLargerBin(Count, Alignment, *this);
	}

	if (bUseSmallPool)
	{
		return MB4SmallBinSizes[SizeToPoolIndex(Count)];
	}

	return PlatformHeap.QuantizeSize(Count, Alignment);
}

void* FMallocBinned4::Malloc(SIZE_T Size, uint32 Alignment)
{
	AutoRTFM::UnreachableIfClosed();

	Alignment = FMath::Max<uint32>(Alignment, UE_MBC_MIN_SMALL_POOL_ALIGNMENT);

	// Only allocate from the small pools if the size is small enough and the alignment isn't crazy large.
	// With large alignments, we'll waste a lot of memory allocating an entire page, but such alignments are highly unlikely in practice.
	bool bUseSmallPool = MB4UseSmallAlloc(Size, Alignment);
	if (!bUseSmallPool)
	{
		bUseSmallPool = PromoteToLargerBin(Size, Alignment, *this);
	}

	if (bUseSmallPool)
	{
		const uint32 PoolIndex = SizeToPoolIndex(Size);
		FPerThreadFreeBlockLists* TLSCache = FPerThreadFreeBlockLists::Get();
		if (TLSCache)
		{
			if (void* Result = TLSCache->TryMalloc(PoolIndex, Private::GGlobalRecycler))
			{
#if UE_MB4_ALLOCATOR_STATS
				const uint32 BinSize = MB4SmallBinSizes[PoolIndex];
				TLSCache->AllocatedMemory += BinSize;
#endif
				IncrementFrameAllocationCount();
				return Result;
			}
		}

		FPoolTable& Table = SmallPoolTables[PoolIndex];

		UE::TUniqueLock Lock(Table.Mutex);

		FPoolInfo* Pool;
		if (!Table.ActivePools.IsEmpty())
		{
			Pool = &Table.ActivePools.GetFrontPool();
		}
		else
		{
			Pool = &Table.ActivePools.PushNewPoolToFront(*this, Table, PoolIndex);
		}

		const uint64 BlockBase = GetBlockBase(Pool);
		void* Result = Pool->AllocateBin(BlockBase);
#if UE_MB4_ALLOCATOR_STATS
		++Table.TotalUsedBins;
		AllocatedSmallPoolMemory.fetch_add(MB4SmallBinSizes[PoolIndex], std::memory_order_relaxed);
#endif

#if UE_MBC_LIGHTWEIGHT_BIN_CALLSTACK_TRACKER
		TrackBinAllocation(MB4SmallBinSizes[PoolIndex], Table.TotalAllocatedMem);
#endif

		if (GMallocBinnedAllocExtra)
		{
			if (TLSCache)
			{
				// prefill the free list with some allocations so we are less likely to hit this slow path with the mutex
				for (int32 Index = 0; Index < GMallocBinnedAllocExtra && Pool->HasFreeBin(BlockBase); Index++)
				{
					if (!TLSCache->Free(Result, PoolIndex, MB4SmallBinSizes[PoolIndex]))
					{
						break;
					}
					Result = Pool->AllocateBin(BlockBase);
					UE_MBC_UPDATE_STATS(++Table.TotalUsedBins);
				}
			}
		}
		if (!Pool->HasFreeBin(BlockBase))
		{
			Table.ExhaustedPools.LinkToFront(Pool);
		}

		IncrementFrameAllocationCount();
		return Result;
	}

	checkf(Alignment <= (uint32)FPlatformProperties::GetMaxSupportedVirtualMemoryAlignment(), TEXT("Invalid Malloc alignment: '%u' is greater than the page size '%u'"), Alignment, FPlatformProperties::GetMaxSupportedVirtualMemoryAlignment());

	LLM_PLATFORM_SCOPE(ELLMTag::FMalloc);
	// TODO: handle OOM internally
	void* Result = PlatformHeap.Malloc(Size, Alignment);

#if UE_MB4_ALLOCATOR_STATS
	if (Result)
	{
		const int64 HeapSize = (int64)PlatformHeap.GetAllocationSize(Result);
		AllocatedLargePoolMemory.fetch_add(HeapSize, std::memory_order_relaxed); // The heap does not keep the requested size, so the requested counter gets the total allocated size too
		AllocatedLargePoolMemoryWAlignment.fetch_add(HeapSize, std::memory_order_relaxed);
	}
#endif

	IncrementFrameAllocationCount();
	return Result;
}

void* FMallocBinned4::MallocNoTLS(SIZE_T Size, uint32 Alignment)
{
	Alignment = FMath::Max<uint32>(Alignment, UE_MBC_MIN_SMALL_POOL_ALIGNMENT);

	// Only allocate from the small pools if the size is small enough and the alignment isn't crazy large.
	// With large alignments, we'll waste a lot of memory allocating an entire page, but such alignments are highly unlikely in practice.
	bool bUseSmallPool = MB4UseSmallAlloc(Size, Alignment);
	if (!bUseSmallPool)
	{
		bUseSmallPool = PromoteToLargerBin(Size, Alignment, *this);
	}

	if (bUseSmallPool)
	{
		const uint32 PoolIndex = SizeToPoolIndex(Size);
		FPoolTable& Table = SmallPoolTables[PoolIndex];

		UE::TUniqueLock Lock(Table.Mutex);

		FPoolInfo* Pool;
		if (!Table.ActivePools.IsEmpty())
		{
			Pool = &Table.ActivePools.GetFrontPool();
		}
		else
		{
			Pool = &Table.ActivePools.PushNewPoolToFront(*this, Table, PoolIndex);
		}

		const uint64 BlockBase = GetBlockBase(Pool);
		void* Result = Pool->AllocateBin(BlockBase);
#if UE_MB4_ALLOCATOR_STATS
		++Table.TotalUsedBins;
		AllocatedSmallPoolMemory.fetch_add(MB4SmallBinSizes[PoolIndex], std::memory_order_relaxed);
#endif

		if (!Pool->HasFreeBin(BlockBase))
		{
			Table.ExhaustedPools.LinkToFront(Pool);
		}

		IncrementFrameAllocationCount();
		return Result;
	}
	return Malloc(Size, Alignment);
}

void* FMallocBinned4::Realloc(void* Ptr, SIZE_T NewSize, uint32 Alignment)
{
	AutoRTFM::UnreachableIfClosed();

	if (NewSize == 0)
	{
		FMallocBinned4::Free(Ptr);
		return nullptr;
	}

	checkf(FMath::IsPowerOfTwo(Alignment), TEXT("Invalid Realloc alignment: '%u' is not a power of two"), Alignment);

	const uint8 ReallocEntry = LookupBlockPoolEntry(Ptr);
	if (ReallocEntry != UnregisteredBlock)
	{
		// Reallocate to a smaller/bigger pool if necessary
		const uint32 PoolIndex = ReallocEntry & PoolIndexMask;
		CA_ASSUME(PoolIndex < UE_MB4_SMALL_POOL_COUNT);
		const uint32 BinSize = MB4SmallBinSizes[PoolIndex];
		Alignment = FMath::Max<uint32>(Alignment, UE_MBC_MIN_SMALL_POOL_ALIGNMENT);

#if BINNED4_FORK_SUPPORT
		// If this is a pre-fork page, we should not allow this allocation to grow in-place to avoid copying a page from the parent process.
		if (!(ReallocEntry & PreForkFlag) &&
#else
		if(
#endif
			((NewSize <= BinSize) & (IsAligned(BinSize, Alignment))) && // one branch, not two
			(PoolIndex == 0 || NewSize > PoolIndexToBinSize(PoolIndex - 1)))
		{
			IncrementFrameAllocationCount();
			return Ptr;
		}

		// Reallocate and copy the data across
		void* Result = FMallocBinned4::Malloc(NewSize, Alignment);
		CA_ASSUME(Ptr);
		FMemory::Memcpy(Result, Ptr, FMath::Min<SIZE_T>(NewSize, BinSize));
		FMallocBinned4::Free(Ptr);
		return Result;
	}
	else if (!Ptr)
	{
		void* Result = FMallocBinned4::Malloc(NewSize, Alignment);
		return Result;
	}

	check(PlatformHeap.Contains(Ptr));

	// A block that shrinks into the small pool range moves here, because the platform heap would keep more memory for it
	{
		SIZE_T SmallSize = NewSize;
		uint32 SmallAlignment = FMath::Max<uint32>(Alignment, UE_MBC_MIN_SMALL_POOL_ALIGNMENT);
		if (MB4UseSmallAlloc(SmallSize, SmallAlignment) || PromoteToLargerBin(SmallSize, SmallAlignment, *this))
		{
			const SIZE_T OldHeapSize = PlatformHeap.GetAllocationSize(Ptr);
			void* Result = FMallocBinned4::Malloc(NewSize, Alignment);
			FMemory::Memcpy(Result, Ptr, FMath::Min<SIZE_T>(NewSize, OldHeapSize));
			PlatformHeap.Free(Ptr);
			UE_MBC_UPDATE_STATS(AllocatedLargePoolMemory.fetch_sub(OldHeapSize, std::memory_order_relaxed));
			UE_MBC_UPDATE_STATS(AllocatedLargePoolMemoryWAlignment.fetch_sub(OldHeapSize, std::memory_order_relaxed));
			
			return Result;
		}
	}

#if UE_MB4_ALLOCATOR_STATS
	const int64 OldSize = (int64)PlatformHeap.GetAllocationSize(Ptr);
#endif

	void* Result = PlatformHeap.Realloc(Ptr, NewSize, Alignment);

#if UE_MB4_ALLOCATOR_STATS
	if (Result)
	{
		const int64 SizeDelta = (int64)PlatformHeap.GetAllocationSize(Result) - OldSize;
		AllocatedLargePoolMemory.fetch_add(SizeDelta, std::memory_order_relaxed);
		AllocatedLargePoolMemoryWAlignment.fetch_add(SizeDelta, std::memory_order_relaxed);
	}
#endif

	IncrementFrameAllocationCount();
	return Result;
}

void FMallocBinned4::Free(void* Ptr)
{
	AutoRTFM::UnreachableIfClosed();

	const uint8 Entry = LookupBlockPoolEntry(Ptr);
	if (Entry != UnregisteredBlock)
	{
#if BINNED4_FORK_SUPPORT
		if (Entry & PreForkFlag)
		{
			// This page was allocated before we forked so we want to avoid dirtying it by writing a linked list into it
			return;
		}
#endif
		const uint32 PoolIndex = Entry & PoolIndexMask;
		CA_ASSUME(PoolIndex < UE_MB4_SMALL_POOL_COUNT);
		const uint32 BinSize = MB4SmallBinSizes[PoolIndex];

		FBundleNode* BundlesToRecycle = nullptr;
		FPerThreadFreeBlockLists* TLSCache = FPerThreadFreeBlockLists::Get();
		if (TLSCache)
		{
			BundlesToRecycle = TLSCache->TryFree(Ptr, Private::GGlobalRecycler, PoolIndex, BinSize);
			UE_MBC_UPDATE_STATS(TLSCache->AllocatedMemory -= BinSize);
		}
		else
		{
			BundlesToRecycle = (FBundleNode*)Ptr;
			BundlesToRecycle->SetNextNodeInCurrentBundle(nullptr);
		}

		if (BundlesToRecycle)
		{
			Private::FreeBundles(*this, BundlesToRecycle, PoolIndex);
#if UE_MB4_ALLOCATOR_STATS
			if (!TLSCache)
			{
				// lists track their own stat track them instead in the global stat if we don't have lists
				AllocatedSmallPoolMemory.fetch_sub((int64)BinSize, std::memory_order_relaxed);
			}
#endif
		}

		return;
	}
	else if (Ptr)
	{
		check(PlatformHeap.Contains(Ptr));
#if UE_MB4_ALLOCATOR_STATS
		const int64 HeapSize = (int64)PlatformHeap.GetAllocationSize(Ptr);
		AllocatedLargePoolMemory.fetch_sub(HeapSize, std::memory_order_relaxed);
		AllocatedLargePoolMemoryWAlignment.fetch_sub(HeapSize, std::memory_order_relaxed);
#endif

		PlatformHeap.Free(Ptr);
	}
}

void FMallocBinned4::FreeNoTLS(void* Ptr)
{
	const uint8 Entry = LookupBlockPoolEntry(Ptr);
	if (Entry != UnregisteredBlock)
	{
#if BINNED4_FORK_SUPPORT
		if (Entry & PreForkFlag)
		{
			// This page was allocated before we forked so we want to avoid dirtying it by writing a linked list into it
			return;
		}
#endif
		const uint32 PoolIndex = Entry & PoolIndexMask;
		CA_ASSUME(PoolIndex < UE_MB4_SMALL_POOL_COUNT);

		FBundleNode* BundlesToRecycle = (FBundleNode*)Ptr;
		BundlesToRecycle->SetNextNodeInCurrentBundle(nullptr);

		Private::FreeBundles(*this, BundlesToRecycle, PoolIndex);

		UE_MBC_UPDATE_STATS(AllocatedSmallPoolMemory.fetch_sub((int64)MB4SmallBinSizes[PoolIndex], std::memory_order_relaxed));
	}
	else if (Ptr)
	{
		Free(Ptr);
	}
}

bool FMallocBinned4::GetAllocationSize(void* Ptr, SIZE_T& SizeOut)
{
	if (!GetSmallAllocationSize(Ptr, SizeOut))
	{
		SizeOut = PlatformHeap.GetAllocationSize(Ptr);
		return SizeOut != 0;
	}

	return true;
}

void FMallocBinned4::FPoolList::ValidateActivePools(uint64 InBinsBaseAddress) const
{
	for (uint32 Index = PoolInfos[SentinelIndex].NextPoolInfoIndex; Index != SentinelIndex; Index = PoolInfos[Index].NextPoolInfoIndex)
	{
		const FPoolInfo* Pool = &PoolInfos[Index];
		Pool->CheckCanary(FPoolInfo::ECanary::Allocated);
		check(PoolInfos[Pool->PrevPoolInfoIndex].NextPoolInfoIndex == Index);
		check(PoolInfos[Pool->NextPoolInfoIndex].PrevPoolInfoIndex == Index);
		check(Pool->FirstFreeBlockIndex != InvalidFreeBlock);

		const uint64 BlockBase = InBinsBaseAddress + (uint64(IndexOf(Pool)) * UE_MB4_BLOCK_SIZE);
		if (Pool->FirstFreeBlockIndex != InvalidFreeBlock)
		{
			for (const FMB4FreeBlock* Free = Pool->GetFirstFreeBlock(BlockBase); Free; Free = Free->GetNextFreeBlock())
			{
				check(Free->NumFreeBins > 0);
			}
		}
	}
}

void FMallocBinned4::FPoolList::ValidateExhaustedPools() const
{
	for (uint32 Index = PoolInfos[SentinelIndex].NextPoolInfoIndex; Index != SentinelIndex; Index = PoolInfos[Index].NextPoolInfoIndex)
	{
		const FPoolInfo* Pool = &PoolInfos[Index];
		Pool->CheckCanary(FPoolInfo::ECanary::Allocated);
		check(PoolInfos[Pool->PrevPoolInfoIndex].NextPoolInfoIndex == Index);
		check(PoolInfos[Pool->NextPoolInfoIndex].PrevPoolInfoIndex == Index);
		check(Pool->FirstFreeBlockIndex == InvalidFreeBlock);
	}
}

bool FMallocBinned4::ValidateHeap()
{
	for (FPoolTable& Table : SmallPoolTables)
	{
		UE::TUniqueLock Lock(Table.Mutex);
		Table.ActivePools.ValidateActivePools(BinsBaseAddress);
		Table.ExhaustedPools.ValidateExhaustedPools();
	}

#if UE_PLATFORM_HEAP_VALIDATION
	PlatformHeap.Validate();
#endif

	return true;
}

const TCHAR* FMallocBinned4::GetDescriptiveName()
{
	return TEXT("Binned4");
}

void FMallocBinned4::FreeBundles(FBundleNode* Bundles, uint32 PoolIndex)
{
	Private::FreeBundles(*this, Bundles, PoolIndex);
}

void FMallocBinned4::Trim(bool bTrimThreadCaches)
{
	if (GMallocBinnedPerThreadCaches && bTrimThreadCaches)
	{
		FMallocBinnedCommonUtils::Trim(*this);
	}
}

void FMallocBinned4::FlushCurrentThreadCacheInternal(bool bNewEpochOnly)
{
	FMallocBinnedCommonUtils::FlushCurrentThreadCache(*this, bNewEpochOnly);
}

FORCEINLINE uint64 FMallocBinned4::GetBlockBase(const FMallocBinned4::FPoolInfo* Pool) const
{
	return BinsBaseAddress + (uint64(Pool - PoolInfos) * UE_MB4_BLOCK_SIZE);
}

FORCEINLINE FMallocBinned4::FPoolInfo* FMallocBinned4::GetBlockPoolInfo(const void* Ptr) const
{
	const uint64 Offset = uint64(Ptr) - BinsBaseAddress;
	checkSlow(Offset < BinsReservationSize);
	return &PoolInfos[Offset / UE_MB4_BLOCK_SIZE];
}

void FMallocBinned4::RegisterBlock(void* Block, uint32 PoolIndex)
{
	const uint64 Offset = uint64(Block) - BinsBaseAddress;
	checkSlow(Offset < BinsReservationSize);
	BlockFlags[Offset / UE_MB4_BLOCK_SIZE] = uint8(PoolIndex);
}

void FMallocBinned4::UnregisterBlock(void* Block)
{
	RegisterBlock(Block, UnregisteredBlock);
}

void FMallocBinned4::DumpAllocatorStats(class FOutputDevice& Ar)
{
#if UE_MB4_ALLOCATOR_STATS

	const int64  TotalAllocatedSmallPoolMemory           = GetTotalAllocatedSmallPoolMemory();
	const int64  LocalAllocatedLargePoolMemoryWAlignment = AllocatedLargePoolMemoryWAlignment.load(std::memory_order_relaxed);
	const uint64 OSPageAllocatorCachedFreeSize           = PlatformHeap.GetCachedFreeBytes();

	Ar.Logf(TEXT("FMallocBinned4 Mem report"));
	Ar.Logf(TEXT("Constants.AllocationGranularity = %d"), int32(OsAllocationGranularity));
	Ar.Logf(TEXT("Small Pool Allocations: %fmb  (including bin size padding)"), ((double)TotalAllocatedSmallPoolMemory) / (1024.0f * 1024.0f));
	Ar.Logf(TEXT("Small Pool OS Allocated: %fmb"), ((double)AllocatedOSSmallPoolMemory.load(std::memory_order_relaxed)) / (1024.0f * 1024.0f));
	Ar.Logf(TEXT("OS Allocated: %fmb"), ((double)LocalAllocatedLargePoolMemoryWAlignment) / (1024.0f * 1024.0f));
	Ar.Logf(TEXT("PoolInfo and block flags: %fmb"), ((double)PoolInfoMemory) / (1024.0f * 1024.0f));
	Ar.Logf(TEXT("TLS: %fmb"), ((double)TLSMemory.load(std::memory_order_relaxed)) / (1024.0f * 1024.0f));
	Ar.Logf(TEXT("Total allocated from OS: %fmb"),
		(double)(AllocatedOSSmallPoolMemory + AllocatedLargePoolMemoryWAlignment + PoolInfoMemory + TLSMemory.load(std::memory_order_relaxed)) / (1024.0f * 1024.0f));
	Ar.Logf(TEXT("Cached free OS pages: %fmb"), ((double)OSPageAllocatorCachedFreeSize) / (1024.0f * 1024.0f));

	for (int32 i = 0; i < UE_MB4_SMALL_POOL_COUNT; i++)
	{
		const float Fragmentation = (SmallPoolTables[i].TotalAllocatedBins > 0) ? 1.0f - (float)SmallPoolTables[i].TotalUsedBins / (float)SmallPoolTables[i].TotalAllocatedBins : 0;
		const float TotalMem = (float)SmallPoolTables[i].TotalAllocatedMem / 1024.0f / 1024.0f;
		Ar.Logf(TEXT("Bin %6d Fragmentation %d %%, Wasted Mem %.2f MB, Total Allocated Mem %.2f MB"),
				PoolIndexToBinSize(i), int(Fragmentation * 100.0f), TotalMem * Fragmentation, TotalMem);
	}
#else
	Ar.Logf(TEXT("Allocator Stats for Binned4 are not in this build. Define UE_MBC_ALLOCATOR_STATS for your project"));
#endif
}

void FMallocBinned4::UpdateStats()
{
#if CSV_PROFILER && UE_PLATFORM_HEAP_STATS
	if (FCsvProfiler::IsCapturing())
	{
		FPlatformHeapMemStats M;
		PlatformHeap.GetMemStats(M);

		constexpr float InvMB = 1.0f / (1024.0f * 1024.0f);
		const uint64 HeapWaste = M.HeapCommitted - M.HeapCached - M.HeapAllocated;
		const uint64 SlotWaste = M.SlotCommitted - M.SlotCached - M.SlotAllocated;

		CSV_CUSTOM_STAT(FMemory, HeapCommittedMB, float(M.HeapCommitted) * InvMB, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(FMemory, HeapAllocatedMB, float(M.HeapAllocated) * InvMB, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(FMemory, HeapCachedMB,    float(M.HeapCached)    * InvMB, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(FMemory, HeapWasteMB,     float(HeapWaste)       * InvMB, ECsvCustomStatOp::Set);

		CSV_CUSTOM_STAT(FMemory, SlotCommittedMB, float(M.SlotCommitted) * InvMB, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(FMemory, SlotAllocatedMB, float(M.SlotAllocated) * InvMB, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(FMemory, SlotCachedMB,    float(M.SlotCached)    * InvMB, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(FMemory, SlotWasteMB,     float(SlotWaste)       * InvMB, ECsvCustomStatOp::Set);

		CSV_CUSTOM_STAT(FMemory, HeapNumFreeAreas, int32(M.NumFreeAreas)        , ECsvCustomStatOp::Set);
	}
#endif // CSV_PROFILER

	FMallocBinnedCommonUtils::UpdateStatsCommon(*this);
	FScopedVirtualMallocTimer::UpdateStats();
}

void* FMallocBinned4::AllocateMetaDataMemory(SIZE_T Size)
{
	LLM_PLATFORM_SCOPE(ELLMTag::FMalloc);
	Size = Align(Size, OsAllocationGranularity);
	return FPlatformMemory::BinnedAllocFromOS(Size);
}

void FMallocBinned4::FreeMetaDataMemory(void* Ptr, SIZE_T Size)
{
	if (Ptr)
	{
		Size = Align(Size, FMallocBinned4::OsAllocationGranularity);
		FPlatformMemory::BinnedFreeToOS(Ptr, Size);
	}
}