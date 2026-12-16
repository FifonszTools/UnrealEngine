// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "HAL/MemoryBase.h"
#include "HAL/PlatformAtomics.h"
#include "Math/NumericLimits.h"

#if !PLATFORM_USES_FIXED_GMalloc_CLASS

namespace UE::Online::Trace::TestUtils
{

/**
 * Wraps GMalloc and counts the arming threads' allocations, each its own count: a reallocation counts as one, a free
 * never. Installed once and never removed, since another thread may hold it by then.
 */
class FCountingMalloc final : public FMalloc
{
public:
	/** The proxy, installed in front of GMalloc the first time. FMalloc allocates itself with the system allocator. */
	static FCountingMalloc& Get()
	{
		static FCountingMalloc* const Installed = Install();
		return *Installed;
	}

	/** Starts counting the calling thread's allocations from zero. */
	static void Arm()
	{
		Get();
		NumAllocations = 0;
		bArmed = true;
	}

	/** Stops counting on the calling thread, and returns its count since Arm. */
	static uint64 Disarm()
	{
		bArmed = false;
		return NumAllocations;
	}

	static uint64 GetNumAllocations()
	{
		return NumAllocations;
	}

	/** Rounds the calling thread's QuantizeSize up to InQuantum, as a binned allocator does; 0 rounds nothing. */
	static void SetQuantum(const SIZE_T InQuantum)
	{
		Get();
		Quantum = InQuantum;
	}

	/** Sums what the calling thread's allocations reserve, as QuantizeSize rounds them, the quantum included. */
	static void ArmReserved()
	{
		Get();
		ReservedBytes = 0;
		NumReleasedWhileReserving = 0;
		bReserving = true;
	}

	/**
	 * OutNumReleased counts blocks freed or reallocated meanwhile, which the sum cannot take back: 0 for an exact sum.
	 */
	static SIZE_T DisarmReserved(int32& OutNumReleased)
	{
		bReserving = false;
		OutNumReleased = NumReleasedWhileReserving;
		return ReservedBytes;
	}

	/**
	 * Scans each block the calling thread frees for InNeedle, which must outlive the scan: freed memory holds no value.
	 */
	static void ArmFreedScan(const ANSICHAR* const InNeedle, const int32 InNeedleLen)
	{
		Get();
		NeedleData = InNeedle;
		NeedleLen = InNeedleLen;
		NumNeedleHits = 0;
		NumFreedScanned = 0;
		NumFreedUnscanned = 0;
		bScanning = true;
	}

	static void DisarmFreedScan()
	{
		bScanning = false;
	}

	/**
	 * Whether the wrapped allocator gives a block's size, which the freed-block scan needs: probed on a fresh block.
	 */
	static bool CanSizeBlocks()
	{
		FCountingMalloc& Proxy = Get();
		void* const Probe = Proxy.Inner->Malloc(64, DEFAULT_ALIGNMENT);
		SIZE_T Size = 0;
		const bool bSized = Probe && Proxy.Inner->GetAllocationSize(Probe, Size);
		Proxy.Inner->Free(Probe);
		return bSized;
	}

	/** Freed blocks that held the needle, freed blocks scanned, and freed blocks the allocator gave no size for. */
	static int32 GetNumNeedleHits() { return NumNeedleHits; }
	static int32 GetNumFreedScanned() { return NumFreedScanned; }
	static int32 GetNumFreedUnscanned() { return NumFreedUnscanned; }

	// Under a quantum each request is the rounded size, so the block is as large as QuantizeSize said it would be.
	virtual void* Malloc(SIZE_T Count, uint32 Alignment) override { Note(); return NoteReserved(Inner->Malloc(Rounded(Count), Alignment), Count, Alignment); }
	virtual void* TryMalloc(SIZE_T Count, uint32 Alignment) override { Note(); return NoteReserved(Inner->TryMalloc(Rounded(Count), Alignment), Count, Alignment); }
	virtual void* MallocZeroed(SIZE_T Count, uint32 Alignment) override { Note(); return NoteReserved(Inner->MallocZeroed(Rounded(Count), Alignment), Count, Alignment); }
	virtual void* TryMallocZeroed(SIZE_T Count, uint32 Alignment) override { Note(); return NoteReserved(Inner->TryMallocZeroed(Rounded(Count), Alignment), Count, Alignment); }
	virtual void* Realloc(void* Original, SIZE_T Count, uint32 Alignment) override { return ReallocCounted(Original, Count, Alignment, /*bTry*/ false); }
	virtual void* TryRealloc(void* Original, SIZE_T Count, uint32 Alignment) override { return ReallocCounted(Original, Count, Alignment, /*bTry*/ true); }
	virtual void Free(void* Original) override { ScanFreed(Original); NoteReleased(Original); Inner->Free(Original); }
	/**
	 * Under a quantum, the size rounded up to it alone; a size that cannot round without overflow is given back as it
	 * is, never to the wrapped allocator, whose rounding could wrap it.
	 */
	virtual SIZE_T QuantizeSize(SIZE_T Count, uint32 Alignment) override
	{
		if (Quantum > 0)
		{
			return CanRound(Count) ? Align(Count, Quantum) : Count;
		}
		return Inner->QuantizeSize(Count, Alignment);
	}
	virtual bool GetAllocationSize(void* Original, SIZE_T& SizeOut) override { return Inner->GetAllocationSize(Original, SizeOut); }
	virtual void Trim(bool bTrimThreadCaches) override { Inner->Trim(bTrimThreadCaches); }
	virtual void SetupTLSCachesOnCurrentThread() override { Inner->SetupTLSCachesOnCurrentThread(); }
	virtual void MarkTLSCachesAsUsedOnCurrentThread() override { Inner->MarkTLSCachesAsUsedOnCurrentThread(); }
	virtual void MarkTLSCachesAsUnusedOnCurrentThread() override { Inner->MarkTLSCachesAsUnusedOnCurrentThread(); }
	virtual void ClearAndDisableTLSCachesOnCurrentThread() override { Inner->ClearAndDisableTLSCachesOnCurrentThread(); }
	virtual void InitializeStatsMetadata() override { Inner->InitializeStatsMetadata(); }
#if UE_ALLOW_EXEC_COMMANDS
	virtual bool Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override { return Inner->Exec(InWorld, Cmd, Ar); }
#endif
	virtual void UpdateStats() override { Inner->UpdateStats(); }
	virtual void GetAllocatorStats(FGenericMemoryStats& OutStats) override { Inner->GetAllocatorStats(OutStats); }
	virtual void DumpAllocatorStats(FOutputDevice& Ar) override { Inner->DumpAllocatorStats(Ar); }
	virtual bool IsInternallyThreadSafe() const override { return Inner->IsInternallyThreadSafe(); }
	virtual bool ValidateHeap() override { return Inner->ValidateHeap(); }
	// The inner allocator's name, as the engine's proxies give it: crash handling decides by that name.
	virtual const TCHAR* GetDescriptiveName() override { return Inner->GetDescriptiveName(); }
	virtual void OnPreFork() override { Inner->OnPreFork(); }
	virtual void OnPostFork() override { Inner->OnPostFork(); }
	virtual uint64 GetImmediatelyFreeableCachedMemorySize() const override { return Inner->GetImmediatelyFreeableCachedMemorySize(); }
	virtual uint64 GetTotalFreeCachedMemorySize() const override { return Inner->GetTotalFreeCachedMemorySize(); }

private:
	explicit FCountingMalloc(FMalloc* const InInner)
		: Inner(InInner)
	{
	}

	/**
	 * Publishes the proxy with an interlocked compare and exchange, a full barrier, so another thread sees it whole
	 * even on weakly ordered hardware; a proxy installed meanwhile is wrapped again, never dropped.
	 */
	static FCountingMalloc* Install()
	{
		for (;;)
		{
			FMalloc* const Current = UE::Private::GMalloc;
			FCountingMalloc* const Made = new FCountingMalloc(Current);
			if (FPlatformAtomics::InterlockedCompareExchangePointer(reinterpret_cast<void**>(&UE::Private::GMalloc), Made, Current) == Current)
			{
				return Made;
			}
			delete Made;
		}
	}

	static void Note()
	{
		if (bArmed)
		{
			++NumAllocations;
		}
	}

	/** A larger request is allocated unrounded, as without the proxy, never at a wrapped size. */
	static bool CanRound(const SIZE_T Count)
	{
		return Quantum > 0 && Count <= TNumericLimits<SIZE_T>::Max() - (Quantum - 1);
	}

	/** Count rounded up to the calling thread's quantum where it can be; Count otherwise, and for 0. */
	static SIZE_T Rounded(const SIZE_T Count)
	{
		return Count > 0 && CanRound(Count) ? Align(Count, Quantum) : Count;
	}

	/** Counted as one allocation. While a scan is armed it moves the block here, so the block it frees is scanned. */
	void* ReallocCounted(void* const Original, const SIZE_T Count, const uint32 Alignment, const bool bTry)
	{
		NoteRealloc(Count);
		if (Count == 0)
		{
			// A reallocation to zero frees the block.
			ScanFreed(Original);
			NoteReleased(Original);
		}
		else if (Original && bScanning)
		{
			SIZE_T OldSize = 0;
			if (Inner->GetAllocationSize(Original, OldSize))
			{
				void* const Moved = bTry ? Inner->TryMalloc(Rounded(Count), Alignment) : Inner->Malloc(Rounded(Count), Alignment);
				if (!Moved)
				{
					// As a failed reallocation does, the original block stays.
					return nullptr;
				}
				FMemory::Memcpy(Moved, Original, FMath::Min(OldSize, Count));
				ScanFreed(Original);
				NoteReleased(Original);
				Inner->Free(Original);
				return NoteReserved(Moved, Count, Alignment);
			}
			++NumFreedUnscanned;
		}
		void* const Block = bTry ? Inner->TryRealloc(Original, Rounded(Count), Alignment) : Inner->Realloc(Original, Rounded(Count), Alignment);
		// The original is released only once the reallocation succeeded; a failed one keeps it.
		if (Block && Count > 0)
		{
			NoteReleased(Original);
		}
		return NoteReserved(Block, Count, Alignment);
	}

	/** Adds what Block reserves to the sum while it is armed; Block is returned. */
	void* NoteReserved(void* const Block, const SIZE_T Count, const uint32 Alignment)
	{
		if (bReserving && Block && Count > 0)
		{
			ReservedBytes += QuantizeSize(Count, Alignment);
		}
		return Block;
	}

	/** While a scan is armed, counts Block, about to be freed, and whether it holds the needle. */
	void ScanFreed(void* const Block)
	{
		if (!bScanning || !Block || NeedleLen <= 0)
		{
			return;
		}
		SIZE_T Size = 0;
		if (!Inner->GetAllocationSize(Block, Size))
		{
			++NumFreedUnscanned;
			return;
		}
		++NumFreedScanned;
		const uint8* const Bytes = static_cast<const uint8*>(Block);
		for (SIZE_T Start = 0; Start + NeedleLen <= Size; ++Start)
		{
			if (FMemory::Memcmp(Bytes + Start, NeedleData, NeedleLen) == 0)
			{
				++NumNeedleHits;
				return;
			}
		}
	}

	static void NoteReleased(const void* const Block)
	{
		if (bReserving && Block)
		{
			++NumReleasedWhileReserving;
		}
	}

	/** A reallocation to zero bytes frees. */
	static void NoteRealloc(const SIZE_T Count)
	{
		if (Count > 0)
		{
			Note();
		}
	}

	FMalloc* const Inner;
	static inline thread_local bool bArmed = false;
	static inline thread_local uint64 NumAllocations = 0;
	static inline thread_local SIZE_T Quantum = 0;
	static inline thread_local bool bReserving = false;
	static inline thread_local SIZE_T ReservedBytes = 0;
	static inline thread_local int32 NumReleasedWhileReserving = 0;
	static inline thread_local bool bScanning = false;
	static inline thread_local const ANSICHAR* NeedleData = nullptr;
	static inline thread_local int32 NeedleLen = 0;
	static inline thread_local int32 NumNeedleHits = 0;
	static inline thread_local int32 NumFreedScanned = 0;
	static inline thread_local int32 NumFreedUnscanned = 0;
};

} // UE::Online::Trace::TestUtils

#endif // !PLATFORM_USES_FIXED_GMalloc_CLASS
