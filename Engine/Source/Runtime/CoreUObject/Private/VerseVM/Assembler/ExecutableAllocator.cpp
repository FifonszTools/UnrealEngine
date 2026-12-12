// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2008-2025 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "VerseVM/Assembler/ExecutableAllocator.h"

#if WITH_VERSE_VM_JIT

#include "Async/UniqueLock.h"
#include "Containers/BitArray.h"
#include "VerseVM/Assembler/MetaAllocator.h"
#include "VerseVM/VVMLog.h"
#include <atomic>

#if PLATFORM_CPU_ARM_FAMILY
#include "VerseVM/Assembler/ARM64Assembler.h"
#endif

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#else
#include <errno.h>
#include <sys/mman.h>
#if PLATFORM_MAC && PLATFORM_CPU_ARM_FAMILY
#include <pthread.h>
#endif
#endif

namespace Verse
{

#if PLATFORM_CPU_ARM_FAMILY
TAutoConsoleVariable<bool> CVarUseRandomizingExecutableIslandAllocation(
	TEXT("verse.JIT.UseRandomizingExecutableIslandAllocation"),
	false,
	TEXT("For the ARM64 ExecutableAllocator, if true, select which region to use randomly. Useful for testing jump islands."),
	ECVF_Default);
#endif

namespace
{

// Address space only; pages are committed as code is allocated. Executable memory is not counted toward the GC
// trigger, so the reservation is generous.
constexpr size_t FixedExecutableMemoryPoolSize = 1024 * 1024 * 1024;

#if PLATFORM_CPU_ARM_FAMILY
constexpr size_t ARM64NearJumpRange = 128 * 1024 * 1024;
constexpr double IslandRegionSizeFraction = 0.125;
constexpr size_t IslandSizeInBytes = 4;
#endif

#if PLATFORM_WINDOWS
// Generated code calls C++ in this module at every slow path. A pool within rel32 of the module turns those into
// direct calls; a pool anywhere else still works, through FExecutableAllocator::IsWithinNearCallRange.
void* ReserveExecutableMemoryNearModule(size_t Size)
{
	MEMORY_BASIC_INFORMATION Info;
	if (!VirtualQuery(&ReserveExecutableMemoryNearModule, &Info, sizeof(Info)))
	{
		return nullptr;
	}
	const uintptr_t Module = reinterpret_cast<uintptr_t>(Info.AllocationBase);
	constexpr uintptr_t Step = 64 * 1024 * 1024;
	// Leaves 256 MB of the rel32 range for the module itself.
	constexpr uintptr_t MaxDistance = (uintptr_t(1) << 31) - 4 * Step;
	for (uintptr_t Distance = Step; Distance + Size <= MaxDistance; Distance += Step)
	{
		if (void* Above = VirtualAlloc(reinterpret_cast<void*>(Module + Distance), Size, MEM_RESERVE, PAGE_NOACCESS))
		{
			return Above;
		}
		if (Module > Distance + Size)
		{
			if (void* Below = VirtualAlloc(reinterpret_cast<void*>(Module - Distance - Size), Size, MEM_RESERVE, PAGE_NOACCESS))
			{
				return Below;
			}
		}
	}
	return nullptr;
}
#endif

void* ReserveExecutableMemory(size_t Size, size_t PageSize)
{
	const size_t TotalSize = Size + 2 * PageSize;
#if PLATFORM_WINDOWS
	void* Base = ReserveExecutableMemoryNearModule(TotalSize);
	if (!Base)
	{
		Base = VirtualAlloc(nullptr, TotalSize, MEM_RESERVE, PAGE_NOACCESS);
	}
	return Base ? static_cast<uint8*>(Base) + PageSize : nullptr;
#elif PLATFORM_MAC
	void* Base = mmap(nullptr, TotalSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
	if (Base == MAP_FAILED)
	{
		return nullptr;
	}
	uint8* Bytes = static_cast<uint8*>(Base);
	// Remap guard pages via mmap rather than mprotect so the code region stays a single VM object for madvise.
	mmap(Bytes, PageSize, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	mmap(Bytes + PageSize + Size, PageSize, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	void* Result = Bytes + PageSize;
	while (madvise(Result, Size, MADV_FREE_REUSABLE) == -1 && errno == EAGAIN)
	{
	}
	return Result;
#else
	void* Base = mmap(nullptr, TotalSize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return Base == MAP_FAILED ? nullptr : static_cast<uint8*>(Base) + PageSize;
#endif
}

bool CommitExecutableMemory(void* Address, size_t Size)
{
#if PLATFORM_WINDOWS
	return VirtualAlloc(Address, Size, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr;
#elif PLATFORM_MAC
	while (madvise(Address, Size, MADV_FREE_REUSE) == -1 && errno == EAGAIN)
	{
	}
	return true;
#else
	return mprotect(Address, Size, PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
#endif
}

void DecommitExecutableMemory(void* Address, size_t Size)
{
#if PLATFORM_WINDOWS
	if (!Size)
	{
		return;
	}
	const BOOL bOk = VirtualFree(Address, Size, MEM_DECOMMIT);
	checkf(bOk, TEXT("Failed to decommit executable memory for the Verse JIT"));
#elif PLATFORM_MAC
	while (madvise(Address, Size, MADV_FREE_REUSABLE) == -1 && errno == EAGAIN)
	{
	}
#else
	mprotect(Address, Size, PROT_NONE);
	while (madvise(Address, Size, MADV_DONTNEED) == -1 && errno == EAGAIN)
	{
	}
#endif
}

} // namespace

#if PLATFORM_CPU_ARM_FAMILY

class FFixedVMPoolExecutableAllocator final
{
public:
	explicit FFixedVMPoolExecutableAllocator(UE::FMutex& InMutex)
		: Mutex(InMutex)
	{
		const size_t PageSize = FPlatformMemory::GetConstants().PageSize;
		PoolSize = Align(FixedExecutableMemoryPoolSize, PageSize);
		Pool = ReserveExecutableMemory(PoolSize, PageSize);
		V_DIE_UNLESS_MSG(Pool, "Failed to reserve %zu bytes of address space for the Verse JIT", PoolSize);
#if PLATFORM_MAC
		if (pthread_jit_write_protect_supported_np())
		{
			pthread_jit_write_protect_np(true);
		}
#endif

		// Partition the pool into regions separated by jump-island bands so chained B/BL jumps can span the entire pool.
		const size_t IslandRegionSize = Align(static_cast<size_t>(ARM64NearJumpRange * IslandRegionSizeFraction), PageSize);
		RegionSize = ARM64NearJumpRange - IslandRegionSize;
		check(IslandRegionSize % PageSize == 0);
		check(RegionSize % PageSize == 0);

		const uint32 NumAllocators = static_cast<uint32>((PoolSize + RegionSize - 1) / RegionSize);
		Allocators.Reserve(NumAllocators);

		uintptr_t Start = reinterpret_cast<uintptr_t>(Pool);
		const uintptr_t ReservationEnd = Start + PoolSize;
		for (uint32 i = 0; i < NumAllocators; ++i)
		{
			uintptr_t End = Start + RegionSize;
			uintptr_t IslandBegin = End - IslandRegionSize;
			if (i == NumAllocators - 1)
			{
				IslandBegin = End = FMath::Min(IslandBegin, ReservationEnd);
			}
			check(End <= ReservationEnd);

			TUniquePtr<FRegionAllocator> Region = MakeUnique<FRegionAllocator>(*this, Mutex, PageSize);
			Region->Configure(Start, IslandBegin, End);
			TotalReservedBytes += Region->AllocatorSize();
			Allocators.Add(MoveTemp(Region));
			Start += RegionSize;
		}
	}

	void* MemoryStart() const { return Pool; }
	void* MemoryEnd() const { return static_cast<uint8*>(Pool) + PoolSize; }

	TSharedPtr<FExecutableMemoryHandle> Allocate(size_t SizeInBytes)
	{
		UE::TUniqueLock Lock(Mutex);

		uint32 StartIndex = 0;
		if (CVarUseRandomizingExecutableIslandAllocation.GetValueOnAnyThread())
		{
			RandState = RandState * 6364136223846793005ull + 1442695040888963407ull;
			StartIndex = static_cast<uint32>((RandState >> 33) % static_cast<uint64>(Allocators.Num()));
		}

		uint32 Index = StartIndex;
		while (true)
		{
			if (TSharedPtr<FExecutableMemoryHandle> Result = Allocators[Index]->AllocateLocked(SizeInBytes))
			{
				return Result;
			}
			Index = (Index + 1) % static_cast<uint32>(Allocators.Num());
			if (Index == StartIndex)
			{
				break;
			}
		}
		return nullptr;
	}

	bool IsInAllocatedMemory(const void* Address)
	{
		UE::TUniqueLock Lock(Mutex);
		if (FRegionAllocator* Region = FindRegion(reinterpret_cast<uintptr_t>(Address)))
		{
			return Region->IsInAllocatedMemoryOrIslandLocked(Address);
		}
		return false;
	}

	size_t BytesAllocated() const
	{
		size_t Result = 0;
		for (const TUniquePtr<FRegionAllocator>& Region : Allocators)
		{
			Result += Region->BytesAllocated();
		}
		return Result;
	}

	size_t BytesReserved() const
	{
		return TotalReservedBytes;
	}

	size_t BytesCommitted() const
	{
		size_t Result = 0;
		for (const TUniquePtr<FRegionAllocator>& Region : Allocators)
		{
			Result += Region->BytesCommitted() + Region->IslandBytesCommitted();
		}
		return Result;
	}

	void* MakeIsland(uintptr_t JumpLocation, uintptr_t NewTarget, bool bConcurrently, bool bUseMemcpy)
	{
		UE::TUniqueLock Lock(Mutex);
		return IslandForJumpLocationLocked(JumpLocation, NewTarget, bConcurrently, bUseMemcpy);
	}

private:
	class FIslands final : public TRedBlackTree<FIslands, void*>::FNode
	{
	public:
		void* Key() const { return JumpSourceLocation; }

		void* JumpSourceLocation = nullptr;
		TArray<void*> JumpIslands;
	};

	class FRegionAllocator final : public FMetaAllocator
	{
	public:
		FRegionAllocator(FFixedVMPoolExecutableAllocator& InOwner, UE::FMutex& InMutex, size_t InPageSize)
			: FMetaAllocator(InMutex, FExecutableAllocator::AllocationGranule, InPageSize)
			, Owner(InOwner)
			, RegionPageSize(InPageSize)
		{
			check(RegionPageSize % IslandSizeInBytes == 0);
		}

		void Configure(uintptr_t InStart, uintptr_t InIslandBegin, uintptr_t InEnd)
		{
			check(InStart < InIslandBegin);
			check(InIslandBegin <= InEnd);
			RegionStart = InStart;
			RegionIslandBegin = InIslandBegin;
			RegionEnd = InEnd;
			check((RegionIslandBegin - RegionStart) % RegionPageSize == 0);
			check((RegionEnd - RegionIslandBegin) % RegionPageSize == 0);
			AddFreshFreeSpace(reinterpret_cast<void*>(RegionStart), AllocatorSize());
		}

		uintptr_t Start() const { return RegionStart; }
		uintptr_t IslandBegin() const { return RegionIslandBegin; }
		uintptr_t End() const { return RegionEnd; }
		size_t AllocatorSize() const { return RegionIslandBegin - RegionStart; }
		size_t MaxIslandsInThisRegion() const { return (RegionEnd - RegionIslandBegin) / IslandSizeInBytes; }
		size_t IslandBytesCommitted() const { return IslandCommittedBytes.load(std::memory_order_relaxed); }

		void* AllocateIsland()
		{
			auto FindResult = [&]() -> void* {
				const int32 Bit = IslandBits.Find(false);
				if (Bit == INDEX_NONE)
				{
					return nullptr;
				}
				IslandBits[Bit] = true;
				const uintptr_t Result = RegionEnd - (static_cast<uintptr_t>(Bit + 1) * IslandSizeInBytes);
				return reinterpret_cast<void*>(Result);
			};

			if (void* Result = FindResult())
			{
				return Result;
			}

			const size_t OldSize = static_cast<size_t>(IslandBits.Num());
			const size_t MaxIslands = MaxIslandsInThisRegion();
			V_DIE_UNLESS_MSG(OldSize < MaxIslands, "Verse JIT ARM64 jump island pool exhausted");

			const size_t IslandsPerPage = RegionPageSize / IslandSizeInBytes;
			const size_t NewSize = FMath::Min(OldSize + IslandsPerPage, MaxIslands);
			IslandBits.Add(false, static_cast<int32>(NewSize - OldSize));

			const uintptr_t IslandsBegin = RegionEnd - (NewSize * IslandSizeInBytes);
			const size_t CommitBytes = (NewSize - OldSize) * IslandSizeInBytes;
			const bool bOk = CommitExecutableMemory(reinterpret_cast<void*>(IslandsBegin), CommitBytes);
			V_DIE_UNLESS_MSG(bOk, "Failed to commit jump island memory for the Verse JIT");
			IslandCommittedBytes.fetch_add(CommitBytes, std::memory_order_relaxed);

			void* Result = FindResult();
			check(Result);
			return Result;
		}

		void FreeIsland(uintptr_t Island)
		{
			check(RegionIslandBegin <= Island && Island < RegionEnd);
			const int32 Bit = static_cast<int32>(((RegionEnd - Island) / IslandSizeInBytes) - 1);
			check(IslandBits.IsValidIndex(Bit) && IslandBits[Bit]);
			IslandBits[Bit] = false;
		}

		bool IsInAllocatedMemoryOrIslandLocked(const void* Address) const
		{
			if (IsInAllocatedMemoryLocked(Address))
			{
				return true;
			}
			const uintptr_t Addr = reinterpret_cast<uintptr_t>(Address);
			if (RegionIslandBegin <= Addr && Addr < RegionEnd)
			{
				const int32 Bit = static_cast<int32>(((RegionEnd - Addr) / IslandSizeInBytes) - 1);
				return IslandBits.IsValidIndex(Bit) && IslandBits[Bit];
			}
			return false;
		}

	protected:
		uint8* AllocateNewSpace(size_t&) override { return nullptr; }

		void NotifyNeedPage(void* Page, size_t Count) override
		{
			const bool bOk = CommitExecutableMemory(Page, RegionPageSize * Count);
			V_DIE_UNLESS_MSG(bOk, "Failed to commit executable memory for the Verse JIT");
		}

		void NotifyPageIsFree(void* Page, size_t Count) override
		{
			DecommitExecutableMemory(Page, RegionPageSize * Count);
		}

		void Release(FExecutableMemoryHandle& Handle) override
		{
			Owner.HandleWillBeReleasedLocked(Handle);
			FMetaAllocator::Release(Handle);
		}

	private:
		FFixedVMPoolExecutableAllocator& Owner;
		size_t RegionPageSize = 0;
		uintptr_t RegionStart = 0;
		uintptr_t RegionIslandBegin = 0;
		uintptr_t RegionEnd = 0;
		TBitArray<> IslandBits;
		std::atomic<size_t> IslandCommittedBytes{0};
	};

	FRegionAllocator* FindRegion(uintptr_t Ptr)
	{
		for (TUniquePtr<FRegionAllocator>& Region : Allocators)
		{
			if (Region->Start() <= Ptr && Ptr < Region->End())
			{
				return Region.Get();
			}
		}
		return nullptr;
	}

	void FreeJumpIslandsLocked(FIslands* Islands)
	{
		for (void* JumpIsland : Islands->JumpIslands)
		{
			const uintptr_t Addr = reinterpret_cast<uintptr_t>(JumpIsland);
			FRegionAllocator* Region = FindRegion(Addr);
			check(Region);
			Region->FreeIsland(Addr);
		}
		Islands->JumpIslands.Reset();
	}

	void FreeIslandsLocked(FIslands* Islands)
	{
		FreeJumpIslandsLocked(Islands);
		IslandsForJumpSourceLocation.Remove(Islands);
		delete Islands;
	}

	void HandleWillBeReleasedLocked(FExecutableMemoryHandle& Handle)
	{
		if (IslandsForJumpSourceLocation.IsEmpty())
		{
			return;
		}

		TArray<FIslands*, TInlineAllocator<16>> ToRemove;
		void* Start = Handle.Start();
		void* End = Handle.End();
		IslandsForJumpSourceLocation.Iterate([&](FIslands& Islands, bool& bVisitLeft, bool& bVisitRight) {
			if (Start <= Islands.Key() && Islands.Key() < End)
			{
				ToRemove.Add(&Islands);
			}
			if (Islands.Key() > Start)
			{
				bVisitLeft = true;
			}
			if (Islands.Key() < End)
			{
				bVisitRight = true;
			}
		});

		for (FIslands* Islands : ToRemove)
		{
			FreeIslandsLocked(Islands);
		}
	}

	void* IslandForJumpLocationLocked(uintptr_t JumpLocation, uintptr_t Target, bool bConcurrently, bool bUseMemcpy)
	{
		FIslands* Islands = IslandsForJumpSourceLocation.FindExact(reinterpret_cast<void*>(JumpLocation));
		if (Islands)
		{
			if (!bConcurrently)
			{
				FreeJumpIslandsLocked(Islands);
			}
		}
		else
		{
			Islands = new FIslands;
			Islands->JumpSourceLocation = reinterpret_cast<void*>(JumpLocation);
			IslandsForJumpSourceLocation.Insert(Islands);
		}

		FRegionAllocator* Allocator = FindRegion(JumpLocation > Target ? JumpLocation - RegionSize : JumpLocation);
		check(Allocator);
		void* Result = Allocator->AllocateIsland();
		void* CurrentIsland = Result;
		JumpLocation = reinterpret_cast<uintptr_t>(CurrentIsland);

		while (true)
		{
			Islands->JumpIslands.Add(CurrentIsland);

			auto EmitJumpTo = [&](void* HopTarget) {
				check(FARM64Assembler::canEmitJump(reinterpret_cast<void*>(JumpLocation), HopTarget));
				if (bUseMemcpy)
				{
					FARM64Assembler::fillNearTailCall<MemcpyRepatchFlush>(CurrentIsland, HopTarget);
				}
				else
				{
					FARM64Assembler::fillNearTailCall<JitMemcpyRepatchFlush>(CurrentIsland, HopTarget);
				}
			};

			if (FARM64Assembler::canEmitJump(reinterpret_cast<void*>(JumpLocation), reinterpret_cast<void*>(Target)))
			{
				EmitJumpTo(reinterpret_cast<void*>(Target));
				break;
			}

			const uintptr_t NextIslandRegion = (JumpLocation > Target) ? (JumpLocation - RegionSize) : (JumpLocation + RegionSize);
			FRegionAllocator* NextAllocator = FindRegion(NextIslandRegion);
			check(NextAllocator);
			void* NextIsland = NextAllocator->AllocateIsland();
			EmitJumpTo(NextIsland);
			JumpLocation = reinterpret_cast<uintptr_t>(NextIsland);
			CurrentIsland = NextIsland;
		}

		return Result;
	}

	UE::FMutex& Mutex;
	void* Pool = nullptr;
	size_t PoolSize = 0;
	size_t RegionSize = 0;
	size_t TotalReservedBytes = 0;
	uint64 RandState = 0x853c49e6748fea9bull;
	TArray<TUniquePtr<FRegionAllocator>> Allocators;
	TRedBlackTree<FIslands, void*> IslandsForJumpSourceLocation;
};

#else // !PLATFORM_CPU_ARM_FAMILY

class FFixedVMPoolExecutableAllocator final : public FMetaAllocator
{
public:
	explicit FFixedVMPoolExecutableAllocator(UE::FMutex& InMutex)
		: FMetaAllocator(InMutex, FExecutableAllocator::AllocationGranule, FPlatformMemory::GetConstants().PageSize)
	{
		const size_t PageSize = FPlatformMemory::GetConstants().PageSize;
		PoolSize = Align(FixedExecutableMemoryPoolSize, PageSize);
		Pool = ReserveExecutableMemory(PoolSize, PageSize);
		V_DIE_UNLESS_MSG(Pool, "Failed to reserve %zu bytes of address space for the Verse JIT", PoolSize);
		AddFreshFreeSpace(Pool, PoolSize);
	}

	void* MemoryStart() const { return Pool; }
	void* MemoryEnd() const { return static_cast<uint8*>(Pool) + PoolSize; }

protected:
	uint8* AllocateNewSpace(size_t&) override
	{
		// Fixed pool: nothing beyond the initial reservation.
		return nullptr;
	}

	void NotifyNeedPage(void* Page, size_t Count) override
	{
		const bool bOk = CommitExecutableMemory(Page, FPlatformMemory::GetConstants().PageSize * Count);
		V_DIE_UNLESS_MSG(bOk, "Failed to commit executable memory for the Verse JIT");
	}

	void NotifyPageIsFree(void* Page, size_t Count) override
	{
		DecommitExecutableMemory(Page, FPlatformMemory::GetConstants().PageSize * Count);
	}

private:
	void* Pool = nullptr;
	size_t PoolSize = 0;
};

#endif // PLATFORM_CPU_ARM_FAMILY

FExecutableAllocator::FExecutableAllocator()
	: Pool(MakeUnique<FFixedVMPoolExecutableAllocator>(Mutex))
{
}

FExecutableAllocator& FExecutableAllocator::Get()
{
	// Leaked on purpose: compiled code may outlive static destruction order.
	static FExecutableAllocator* Instance = new FExecutableAllocator();
	return *Instance;
}

TSharedPtr<FExecutableMemoryHandle> FExecutableAllocator::Allocate(size_t SizeInBytes)
{
	TSharedPtr<FExecutableMemoryHandle> Result = Pool->Allocate(SizeInBytes);
	if (!Result)
	{
		static std::atomic<bool> bLogged = false;
		if (!bLogged.exchange(true))
		{
			UE_LOGF(LogVerseVM, Warning, "Verse JIT executable memory pool exhausted (requested %" SIZE_T_FMT " bytes, %" SIZE_T_FMT " allocated of %" SIZE_T_FMT ").", SizeInBytes, Pool->BytesAllocated(), Pool->BytesReserved());
		}
	}
	return Result;
}

bool FExecutableAllocator::IsValidExecutableMemory(const void* Address)
{
	return Pool->IsInAllocatedMemory(Address);
}

void* FExecutableAllocator::StartOfPool() const
{
	return Pool->MemoryStart();
}

void* FExecutableAllocator::EndOfPool() const
{
	return Pool->MemoryEnd();
}

bool FExecutableAllocator::IsWithinNearCallRange(const void* Target) const
{
	// The call can end up anywhere in the pool.
#if PLATFORM_CPU_ARM_FAMILY
	constexpr int64 Reach = (int64(1) << 27) - 16;
#else
	constexpr int64 Reach = MAX_int32 - 16;
#endif
	const int64 FromStart = static_cast<int64>(reinterpret_cast<intptr_t>(Target) - reinterpret_cast<intptr_t>(StartOfPool()));
	const int64 FromEnd = static_cast<int64>(reinterpret_cast<intptr_t>(Target) - reinterpret_cast<intptr_t>(EndOfPool()));
	return FMath::Abs(FromStart) < Reach && FMath::Abs(FromEnd) < Reach;
}

size_t FExecutableAllocator::CommittedByteCount() const
{
	return Pool->BytesCommitted();
}

#if PLATFORM_CPU_ARM_FAMILY

void* FExecutableAllocator::GetJumpIslandToUsingJITMemcpy(void* From, void* To)
{
	return Pool->MakeIsland(reinterpret_cast<uintptr_t>(From), reinterpret_cast<uintptr_t>(To), false, false);
}

void* FExecutableAllocator::GetJumpIslandToUsingMemcpy(void* From, void* To)
{
	return Pool->MakeIsland(reinterpret_cast<uintptr_t>(From), reinterpret_cast<uintptr_t>(To), false, true);
}

void* FExecutableAllocator::GetJumpIslandToConcurrently(void* From, void* To)
{
	return Pool->MakeIsland(reinterpret_cast<uintptr_t>(From), reinterpret_cast<uintptr_t>(To), true, false);
}

#endif // PLATFORM_CPU_ARM_FAMILY

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
