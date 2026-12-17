// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/LockFreeList.h"
#include "AutoRTFM.h"
#include "HAL/PlatformProcess.h"
#include "HAL/IConsoleManager.h"
#include "Stats/Stats.h"



DEFINE_LOG_CATEGORY(LogLockFreeList);

DECLARE_MEMORY_STAT(TEXT("Lock Free List Links"), STAT_LockFreeListLinks, STATGROUP_Memory);


#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST

void DoTestCriticalStall()
{
	float Test = FMath::FRand();
	if (Test < .001)
	{
		FPlatformProcess::SleepNoStats(0.001f);
	}
	else if (Test < .01f)
	{
		FPlatformProcess::SleepNoStats(0.0f);
	}
}

int32 GTestCriticalStalls = 0;
static FAutoConsoleVariableRef CVarTestCriticalLockFree(
	TEXT("TaskGraph.TestCriticalLockFree"),
	GTestCriticalStalls,
	TEXT("If > 0, then we sleep periodically at critical points in the lock free lists. Threads must not starve...this will encourage them to starve at the right place to find livelocks."),
	ECVF_Cheat
	);

#endif

void LockFreeTagCounterHasOverflowed()
{
	UE_LOGF(LogTemp, Log, "LockFree Tag has overflowed...(not a problem).");
	FPlatformProcess::Sleep(.001f);
}

void LockFreeLinksExhausted(uint32 TotalNum)
{
	UE_LOGF(LogTemp, Fatal, "Consumed %d lock free links; there are no more.", TotalNum);
}

static void ChangeMem(int64 Delta)
{
#if 0   // this is not safe; we cannot change stats in the middle of a lock free operation
	static FThreadSafeCounter LockFreeListMem;
	LockFreeListMem.Add(Delta);
	if (GIsRunning)
	{
		SET_MEMORY_STAT(STAT_LockFreeListLinks, LockFreeListMem.GetValue());
	}
#endif
}

void* LockFreeAllocLinks(SIZE_T AllocSize)
{
	ChangeMem(AllocSize);
	return FMemory::Malloc(AllocSize);
}
void LockFreeFreeLinks(SIZE_T AllocSize, void* Ptr)
{
	ChangeMem(-int32(AllocSize));
	FMemory::Free(Ptr);
}

/**
 * Thread-local free-list cache for FLockFreeLinkPolicy::AllocLockFreeLink. It allocates from one of three places:
 * 
 * 1) The thread-local free pool from previously allocated and freed TLinks
 *     (Hopefully) the most common path
 *     Lockfree and uncontended.
 * 2) The global free pool from previously allocated and freed TLinks
 *     Lockfree, possibly contended. Pulled over into the thread-local pool in batches of size NUM_PER_BUNDLE.
 * 3) Allocating a new TLink from FLockFreeLinkPolicy::LinkAllocator.
 *     Lockfree, possibly contended. Allocated in batches of size NUM_PER_BUNDLE.
 * 
 * AutoRTFM aware: inside a closed transaction, Pop/Push defer their effects via open/on-commit/on-abort handlers so
 * the cache state stays consistent if the transaction aborts.
 */
class LockFreeLinkAllocator_TLSCache : public FNoncopyable
{
	enum
	{
		NUM_PER_BUNDLE = 64,
	};

	typedef FLockFreeLinkPolicy::TLink TLink;
	typedef FLockFreeLinkPolicy::TLinkPtr TLinkPtr;

public:

	/** Allocates the TLS slot used to hold each thread's FThreadLocalCache. Must run on the game thread. */
	LockFreeLinkAllocator_TLSCache()
	{
		checkf(!AutoRTFM::IsClosed() || !AutoRTFM::IsOnCurrentTransactionStack(this), TEXT("Not allowed to construct a stack local within a transaction."));

		UE_AUTORTFM_OPEN
		{
			check(IsInGameThread());
			TlsSlot = FPlatformTLS::AllocTlsSlot();
			check(FPlatformTLS::IsValidTlsSlot(TlsSlot));
		};
		AutoRTFM::PushOnAbortHandler(this, [this]
		{
			FPlatformTLS::FreeTlsSlot(TlsSlot);
			TlsSlot = FPlatformTLS::InvalidTlsSlot;
		});
	}
	
	/**
	 * Destructor, destructs the thread-local free pool and global free pool, but leaks all of the memory that was
	 * allocated from FLockFreeLinkPolicy::LinkAllocator. This class is expected to have process lifetime so these
	 * leaks are not a problem.
	 */
	~LockFreeLinkAllocator_TLSCache()
	{
		AutoRTFM::PopAllOnAbortHandlers(this);
		UE_AUTORTFM_ONCOMMIT(this)
		{
			FPlatformTLS::FreeTlsSlot(TlsSlot);
			TlsSlot = FPlatformTLS::InvalidTlsSlot;
		};
	}

	/** Returns a non-null TLinkPtr, allocating it if necessary. */
	TLinkPtr Pop()
	{
		if (AutoRTFM::IsClosed())
		{
			TLinkPtr Ptr = AutoRTFM::Open([&]
			{
				return Pop();
			});
			AutoRTFM::PushOnAbortHandler(this, [this, Ptr]
			{
				Push(Ptr);
			});
			return Ptr;
		}

		FThreadLocalCache& TLS = GetTLS();

		// Populate the thread-local freepool's PartialBundle if it is currently empty.
		if (!TLS.PartialBundle)
		{
			// The thread-local freepool has two collections of data, to support batched transfers with the global
			// freepool. The PartialBundle is the active collection used for Push and Pop. If it is empty, check
			// whether FullBundle is non-empty and if so move it into the PartialBundle.
			if (TLS.FullBundle)
			{
				TLS.PartialBundle = TLS.FullBundle;
				TLS.FullBundle = 0;
			}
			else
			{
				// The thread-local freepool is completely empty, pull a bundle from the global freepool.
				TLS.PartialBundle = GlobalFreeListBundles.Pop();
				if (!TLS.PartialBundle)
				{
					// The global freepool is empty as well, allocate a new bundle from LinkAllocator.
					TLinkPtr FirstLinkPtr = FLockFreeLinkPolicy::LinkAllocator.Alloc(NUM_PER_BUNDLE);
					for (uint32 IndexWithinBundle = 0; IndexWithinBundle < NUM_PER_BUNDLE; IndexWithinBundle++)
					{
						TLinkPtr AllocatedLinkPtr = FirstLinkPtr + IndexWithinBundle;
						TLink* AllocatedLink = FLockFreeLinkPolicy::DerefLink(AllocatedLinkPtr);
						AllocatedLink->DoubleNext.Init();
						AllocatedLink->SingleNext.store(0, std::memory_order_relaxed);
						AllocatedLink->Payload.store((void*)UPTRINT(TLS.PartialBundle), std::memory_order_relaxed);
						TLS.PartialBundle = AllocatedLinkPtr;
					}
				}
			}
			TLS.NumPartial = NUM_PER_BUNDLE;
		}

		// Pop the front element from the thread-local freepool's PartialBundle and return it.
		TLinkPtr Result = TLS.PartialBundle;
		TLink* ResultP = FLockFreeLinkPolicy::DerefLink(TLS.PartialBundle);
		TLS.PartialBundle = TLinkPtr(UPTRINT(ResultP->Payload.load(std::memory_order_relaxed)));
		TLS.NumPartial--;
		// This assertion fails in rare cases, unknown why.
		//checkLockFreePointerList(TLS.NumPartial >= 0 && ((!!TLS.NumPartial) == (!!TLS.PartialBundle)));
		ResultP->Payload.store(nullptr, std::memory_order_relaxed);
		checkLockFreePointerList(!ResultP->DoubleNext.GetPtr() && !ResultP->SingleNext.load(std::memory_order_relaxed));
		return Result;
	}

	/**
	 * Returns a TLinkPtr previously obtained from Pop() to the thread-local freepool. If this completes a bundle of
	 * TLinkPtr, return that bundle to the global freepool.
	 */
	void Push(TLinkPtr Item)
	{
		if (AutoRTFM::IsClosed())
		{
			UE_AUTORTFM_ONCOMMIT(this, Item)
			{
				return Push(Item);
			};
		}
		else
		{
			FThreadLocalCache& TLS = GetTLS();

			// The thread-local freepool has two collections of data, to support batched transfers with the global
			// freepool. The PartialBundle is the active collection used for Push and Pop. If it is full, move it
			// into FullBundle and create a new empty PartialBundle.
			if (TLS.NumPartial >= NUM_PER_BUNDLE)
			{
				if (TLS.FullBundle)
				{
					// We already have a FullBundle, and we need to add another one. Push the existing FullBundle
					// to the global freepool.
					GlobalFreeListBundles.Push(TLS.FullBundle);
					//TLS.FullBundle = nullptr;
				}
				TLS.FullBundle = TLS.PartialBundle;
				TLS.PartialBundle = 0;
				TLS.NumPartial = 0;
			}

			// Reset the incoming TLink so that when we return it from Push it is in a ready-to-use state.
			// Note that we DO NOT reset the ABA counter on the incoming TLink; we only reset its pointer.
			// Keeping the ABA counter is important to avoid ABA problems in the containers that allocate their
			// TLinks from us.
			TLink* ItemP = FLockFreeLinkPolicy::DerefLink(Item);
			ItemP->DoubleNext.SetPtr(0);
			ItemP->SingleNext.store(0, std::memory_order_relaxed);

			// Add the incoming TLink to the head of the PartialBundle.
			// Repurpose the TLink's Payload to store our freepool next pointer.
			ItemP->Payload.store((void*)UPTRINT(TLS.PartialBundle), std::memory_order_relaxed);
			TLS.PartialBundle = Item;
			TLS.NumPartial++;
		}
	}

private:

	/** Data for the thread-local freepool. */
	struct FThreadLocalCache
	{
		/**
		 * A linked list of TLinks, guaranteed to either be empty or to have NUM_PER_BUNDLE TLinks in it. This bundle
		 * is populated when PartialBundle becomes full, and is sent back to the global freepool when PartialBundle
		 * fills up again and we already have one. We keep this FullBundle in the thread-local freepool rather than
		 * sending it back immediately to prevent contention in the global freepool in cases of hysteresis between
		 * Push and Pop.
		 */
		TLinkPtr FullBundle;
		/**
		 * A linked list of TLinks, the active freelist used by Push and Pop. When this becomes empty during Pop,
		 * we repopulate it from FullBundle or the global freepool. When it becomes full during Push, we move it
		 * into the FullBundle.
		 */
		TLinkPtr PartialBundle;
		/** Number of TLinks present in PartialBundle */
		int32 NumPartial;

		FThreadLocalCache()
			: FullBundle(0)
			, PartialBundle(0)
			, NumPartial(0)
		{
		}
	};

	FThreadLocalCache& GetTLS()
	{
		checkSlow(FPlatformTLS::IsValidTlsSlot(TlsSlot));
		FThreadLocalCache* TLS = (FThreadLocalCache*)FPlatformTLS::GetTlsValue(TlsSlot);
		if (!TLS)
		{
			TLS = new FThreadLocalCache();
			LSAN_IGNORE_OBJECT(TLS);
			FPlatformTLS::SetTlsValue(TlsSlot, TLS);
		}
		return *TLS;
	}

	/** Slot for TLS struct. */
	uint32 TlsSlot;

	/**
	 * Global freepool: a lockless container of FullBundles (each FullBundle is itself a linked list of TLinks with
	 * NUM_PER_BUNDLE TLinks in it). This container is Pushed/Popped from from the thread-local Push/Pop
	 * functions when the thread-local pool is Full/Empty.
	 */
	UE::LockFreeList::Private::FLockFreePointerListLIFORoot<PLATFORM_CACHE_LINE_SIZE> GlobalFreeListBundles;
};

static LockFreeLinkAllocator_TLSCache& GetLockFreeAllocator()
{
	// We want a singleton that is constructed once and then forever available until the operating sytem drops
	// all of our process memory, even during c++ post-main tear-down. A function static variable would be insufficient,
	// because it would be destructed during global c++ post-main tear-down. So we hide the construction of this type
	// from the c++ compiler (which would register it for destruction during c++ post-main tear-down), by declaring a
	// PlainOldData array of bytes of the proper size/alignment and using placement new on it.
	alignas(LockFreeLinkAllocator_TLSCache) static unsigned char Data[sizeof(LockFreeLinkAllocator_TLSCache)];
	static bool bIsInitialized = false;
	if (!bIsInitialized)
	{
		::new((void*)Data)LockFreeLinkAllocator_TLSCache();
		bIsInitialized = true;
	}
	return *(LockFreeLinkAllocator_TLSCache*)Data;
}

void FLockFreeLinkPolicy::FreeLockFreeLink(FLockFreeLinkPolicy::TLinkPtr Item)
{
	GetLockFreeAllocator().Push(Item);
}

FLockFreeLinkPolicy::TLinkPtr FLockFreeLinkPolicy::AllocLockFreeLink()
{
	FLockFreeLinkPolicy::TLinkPtr Result = GetLockFreeAllocator().Pop();
	// Failure of this assertion can only really be due to a mem stomp
	checkLockFreePointerList(Result
		&& !FLockFreeLinkPolicy::DerefLink(Result)->DoubleNext.GetPtr()
		&& !FLockFreeLinkPolicy::DerefLink(Result)->Payload.load(std::memory_order_relaxed)
		&& !FLockFreeLinkPolicy::DerefLink(Result)->SingleNext.load(std::memory_order_relaxed));
	return Result;
}

FLockFreeLinkPolicy::TAllocator FLockFreeLinkPolicy::LinkAllocator;
