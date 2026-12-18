// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Async/UniqueLock.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/MallocBinnedCommon.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformMutex.h"
#include "HAL/UnrealMemory.h"
#include "Math/NumericLimits.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Fork.h"
#include "Templates/Atomic.h"


// A project can define UE_MB4_BLOCK_SIZE, UE_MB4_MAX_SMALL_POOL_SIZE and UE_MB4_SMALL_POOL_COUNT to select the bins layout. Define all three together, globally for the target.
// UE_MB4_BLOCK_SIZE selects the bins table in the cpp file: 32768 (default) or 65536, which follows the FMallocBinned2 layout
// With 65536 blocks UE_MB4_MAX_SMALL_POOL_SIZE is either 21840 (51 bins) or 32768 (52 bins)
#if !defined(UE_MB4_BLOCK_SIZE)
#	define UE_MB4_BLOCK_SIZE				32768		// Size of a block that bins are carved from, 32768 or 65536
#endif

#if !defined(UE_MB4_MAX_SMALL_POOL_SIZE)
#	define UE_MB4_MAX_SMALL_POOL_SIZE		10912		// Maximum bin size in MB4SmallBinSizes in cpp file
#endif

#if !defined(UE_MB4_SMALL_POOL_COUNT)
#	define UE_MB4_SMALL_POOL_COUNT			49			// Number of bins in MB4SmallBinSizes up to UE_MB4_MAX_SMALL_POOL_SIZE
#endif

// If we are emulating forking on a windows server or are a linux server, enable support for avoiding dirtying pages owned by the parent. 
#ifndef BINNED4_FORK_SUPPORT
#	define BINNED4_FORK_SUPPORT (UE_SERVER && (PLATFORM_UNIX || DEFAULT_SERVER_FAKE_FORKS))
#endif

#define UE_MB4_ALLOCATOR_STATS				UE_MBC_ALLOCATOR_STATS

struct FMB4FreeBlock;


//
// Optimized virtual memory allocator.
//
class FMallocBinned4 : public TMallocBinnedCommon<FMallocBinned4, UE_MB4_SMALL_POOL_COUNT, UE_MB4_MAX_SMALL_POOL_SIZE>
{
public:
	FMallocBinned4();
	virtual ~FMallocBinned4();

	// FMalloc interface.
	virtual bool IsInternallyThreadSafe() const override;

	virtual void* Malloc(SIZE_T Size, uint32 Alignment) override;

	void* MallocNoTLS(SIZE_T Size, uint32 Alignment);

	virtual void* Realloc(void* Ptr, SIZE_T NewSize, uint32 Alignment) override;

	virtual void Free(void* Ptr) override;

	void FreeNoTLS(void* Ptr);

	virtual bool GetAllocationSize(void* Ptr, SIZE_T& SizeOut) override;

	virtual SIZE_T QuantizeSize(SIZE_T Count, uint32 Alignment) override;

	virtual bool ValidateHeap() override;
	virtual void Trim(bool bTrimThreadCaches) override;
	virtual const TCHAR* GetDescriptiveName() override;
	virtual void UpdateStats() override;
	virtual void OnPreFork() override;
	virtual void OnPostFork() override;
	virtual void DumpAllocatorStats(class FOutputDevice& Ar) override;
	// End FMalloc interface.

	static FMallocBinned4* MallocBinned4;

private:
	friend struct FMB4FreeBlock;
	friend class TMallocBinnedCommon;
	friend class FMallocBinnedCommonUtils;

	// Canary value used in FMB4FreeBlock
	// A constant value unless we're compiled with fork support in which case there are two values identifying whether the page was allocated pre- or post-fork
	enum class EBlockCanary : uint8
	{
		Zero = 0x0, // Not clear why this is needed by FreeBundles
#if BINNED4_FORK_SUPPORT
		PreFork = 0xb7,
		PostFork = 0xca,
#else
		Value = 0xe3
#endif
	};

	struct FPoolInfo
	{
		enum class ECanary : uint16
		{
			Invalid = 0x3941,
			Allocated = 0xf317
		};

		uint16  Taken;					// Number of allocated elements in this pool [0..MaxBinsPerBlock], when counts down to zero can free the entire pool
		uint16  FirstFreeBlockIndex;	// Index of the first free FMB4FreeBlock in this pool; InvalidFreeBlock when the pool is full
		ECanary Canary;					// See ECanary
		uint32  NextPoolInfoIndex;		// Next pool in this FPoolList, index into PoolInfos (self == sentinel)
		uint32  PrevPoolInfoIndex;		// Previous pool in this FPoolList, index into PoolInfos

		FPoolInfo();

		void CheckCanary(ECanary ShouldBe) const;
		void SetCanary(ECanary ShouldBe, bool bPreexisting, bool bGuaranteedToBeNew);

		FMB4FreeBlock* GetFirstFreeBlock(uint64 BlockBase) const;
		void SetFirstFreeBlock(FMB4FreeBlock* FreeBlock);

		bool HasFreeBin(uint64 BlockBase) const;
		void* AllocateBin(uint64 BlockBase);
	};

	struct FPoolTable;

	struct FPoolList
	{
		FPoolList() = default;

		// InSentinelIndex is a sentinel index that maps to address outside of allocations reservation for all blocks
		void Init(FPoolInfo* InPoolInfos, uint32 InSentinelIndex);

		void Clear();
		bool IsEmpty() const;

		FPoolInfo& GetFrontPool();

		void InsertToFront(FPoolInfo* Pool);
		void RemoveFromList(FPoolInfo* Pool);
		void LinkToFront(FPoolInfo* Pool);		// Move an already-linked pool to the front of this list

		FPoolInfo& PushNewPoolToFront(FMallocBinned4& Allocator, FPoolTable& Table, uint32 InPoolIndex);

		void ValidateActivePools(uint64 BinsBaseAddress) const;
		void ValidateExhaustedPools() const;

	private:
		uint32 IndexOf(const FPoolInfo* Pool) const;

		FPoolInfo* PoolInfos = nullptr;
		uint32     SentinelIndex = 0;
	};

	struct FPoolTable
	{
		// Keep the mutex on a separate cache line to prevent locking threads from trashing next cache line for owner thread
		alignas(PLATFORM_CACHE_LINE_SIZE) UE::FPlatformRecursiveMutex Mutex;

		alignas(PLATFORM_CACHE_LINE_SIZE) FPoolList ActivePools;
		FPoolList ExhaustedPools;

#if UE_MB4_ALLOCATOR_STATS
		uint32 TotalUsedBins = 0;			// Used to calculated load factor, i.e.: 
		uint32 TotalAllocatedBins = 0;		// used bins divided by total bins number in all allocated blocks
		uint32 TotalAllocatedMem = 0;
#endif

		FPoolTable() = default;
	};

	// Pool tables for different pool sizes
	FPoolTable SmallPoolTables[UE_MB4_SMALL_POOL_COUNT];

#if BINNED4_FORK_SUPPORT
	EBlockCanary CurrentCanary = EBlockCanary::PreFork; // The value of the canary for pages we have allocated this side of the fork 
	EBlockCanary OldCanary = EBlockCanary::PreFork;		// If we have forked, the value canary of old pages we should avoid touching 
#else 
	static constexpr EBlockCanary CurrentCanary = EBlockCanary::Value;
#endif

	FPlatformHeap& PlatformHeap;

	// Forward declaration.
	struct Private;
	
	// Mapping of sizes to small table indices
	static uint8 MemSizeToPoolIndex[1 + (UE_MB4_MAX_SMALL_POOL_SIZE >> UE_MBC_BIN_SIZE_SHIFT)];

	// Lookup table for allocations larger than 320b
	static constexpr uint32 LARGE_POOL_INDEX_MIN_SIZE = 321;
	static constexpr int SIZE_TO_POOL_INDEX_LARGE_NUM = ((UE_MB4_MAX_SMALL_POOL_SIZE - LARGE_POOL_INDEX_MIN_SIZE) >> 4) + 1;
	static uint8 MemSizeToPoolIndexLarge[SIZE_TO_POOL_INDEX_LARGE_NUM];

	// BlockFlags entry encoding: bits[6:0] = PoolIndex, bit 7 = pre-fork flag
	static constexpr uint8 PreForkFlag = 0x80;
	static constexpr uint8 PoolIndexMask = 0x7F;
	static constexpr uint8 UnregisteredBlock = 0xFF;

	uint8*     BlockFlags = nullptr;	// Array of block flags that mask pool index and pre fork flag
	FPoolInfo* PoolInfos = nullptr;		// Array of all FPoolInfos + sentinels
	uint64     BinsBaseAddress = 0;		// Base Address for allocation reservation that serves all blocks allocations
	uint64     BinsReservationSize = 0;
	uint32     MaxBlocksNum = 0;		// BinsReservationSize / UE_MB4_BLOCK_SIZE; also the index of the first sentinel

	FPoolInfo* GetBlockPoolInfo(const void* Ptr) const;
	uint64 GetBlockBase(const FPoolInfo* Pool) const;

	FORCEINLINE uint8 LookupBlockPoolEntry(const void* Ptr) const
	{
		const uint64 Offset = uint64(Ptr) - BinsBaseAddress;
		return Offset < BinsReservationSize ? BlockFlags[Offset / UE_MB4_BLOCK_SIZE] : UnregisteredBlock;
	}

	void RegisterBlock(void* BlockBase, uint32 PoolIndex);
	void UnregisterBlock(void* BlockBase);

	inline static uint32 SizeToPoolIndex(SIZE_T Size)
	{
		if (LIKELY(Size <= 320))
		{
			if (LIKELY(Size <= 208))
			{
				return Size <= 8 ? 0 : (uint32(Size + 15) >> 4);
			}
			return 14 + uint32(Size > 256) + uint32(Size > 288);
		}

		return MemSizeToPoolIndexLarge[uint32(Size - LARGE_POOL_INDEX_MIN_SIZE) >> 4];
	}

	inline bool GetSmallAllocationSize(void* Ptr, SIZE_T& SizeOut) const
	{
		const uint8 Entry = LookupBlockPoolEntry(Ptr);
		if (Entry == UnregisteredBlock)
		{
			return false;
		}
		SizeOut = PoolIndexToBinSize(Entry & PoolIndexMask);
		return true;
	}

	static void* AllocateMetaDataMemory(SIZE_T Size);
	static void FreeMetaDataMemory(void* Ptr, SIZE_T Size);

	uint32 PoolIndexToBinSize(uint32 PoolIndex) const;

	void FreeBundles(FBundleNode* Bundles, uint32 PoolIndex);

	void FlushCurrentThreadCacheInternal(bool bNewEpochOnly = false);
};