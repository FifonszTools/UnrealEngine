// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "VerseVM/VVMHeap.h"
#include "Async/UniqueLock.h"
#include "AutoRTFM.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Thread.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Fork.h"
#include "Misc/Parse.h"
#include "UObject/GarbageCollection.h"
#include "VerseVM/Inline/VVMCellInline.h"
#include "VerseVM/VVMAbstractVisitor.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMCollectionCycleRequest.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMGlobalHeapCensusRoot.h"
#include "VerseVM/VVMGlobalHeapRoot.h"
#include "VerseVM/VVMHeapIterationSet.h"
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMMarkStackVisitor.h"
#include "VerseVM/VVMNeverDestroyed.h"
#include "VerseVM/VVMSamplingProfiler.h"
#include "VerseVM/VVMSubspace.h"
#include "pas_all_heaps_ue.h"
#include "pas_heap_summary_ue.h"
#include "pas_lock_ue.h"
#include "pas_scavenger_ue.h"
#include "pas_utils_ue.h"
#include "verse_heap_mark_bits_page_commit_controller_ue.h"
#include "verse_heap_ue.h"

#include <stdarg.h>

LLM_DEFINE_TAG(Libpas);

namespace Verse
{
namespace
{
FORCEINLINE size_t LoadVerseHeapSize(const size_t& Value)
{
#if USING_THREAD_SANITISER
	return __atomic_load_n(&Value, __ATOMIC_RELAXED);
#else
	return Value;
#endif
}

FORCEINLINE void StoreVerseHeapSize(size_t& Target, size_t Value)
{
#if USING_THREAD_SANITISER
	__atomic_store_n(&Target, Value, __ATOMIC_RELAXED);
#else
	Target = Value;
#endif
}
} // namespace

FSubspace* FHeap::FastSpace;
FSubspace* FHeap::AuxSpace;
FSubspace* FHeap::DestructorSpace;
FSubspace* FHeap::CensusSpace;
FSubspace* FHeap::DestructorAndCensusSpace;
FSubspace* FHeap::ExternalDestructorSpace;
FSubspace* FHeap::EmergentSpace;
FHeapIterationSet* FHeap::DestructorIterationSet;
FHeapIterationSet* FHeap::CensusIterationSet;
FHeapIterationSet* FHeap::ExternalDestructorIterationSet;
std::byte* FHeap::EmergentTypeBase;
bool FHeap::bWithoutThreading;
FThread* FHeap::CollectorThread;
FDelegateHandle FHeap::OnLLMTickHandle;
UE::FMutex FHeap::GlobalRootMutex;
TNeverDestroyed<TArray<FGlobalHeapRoot*>> FHeap::GlobalRoots;
UE::FMutex FHeap::GlobalCensusRootMutex;
TNeverDestroyed<TArray<FGlobalHeapCensusRoot*>> FHeap::GlobalCensusRoots;
UE::FMutex FHeap::WeakKeyMapsMutex;
TNeverDestroyed<TArray<FHeapPageHeader*>> FHeap::WeakKeyMapsByHeader;
UE::FMutex FHeap::Mutex;
UE::FConditionVariable FHeap::ConditionVariable;
uint64 FHeap::RequestedCycleVersion;
uint64 FHeap::CompletedMarkingCycleVersion;
uint64 FHeap::CompletedCycleVersion;
uint64 FHeap::CompletedExternalDestructorCycleVersion;
TSAN_ATOMIC(FHeap::EState) FHeap::State;
TSAN_ATOMIC(EWeakBarrierState) FHeap::WeakBarrierState = EWeakBarrierState::Inactive;
size_t FHeap::LiveCellBytesAtStart;
size_t FHeap::LiveBytesAtLastQuiescence;
std::atomic<size_t> FHeap::LiveNativeBytes;
std::atomic<size_t> FHeap::MarkedNativeBytes;
TNeverDestroyed<FMarkStack> FHeap::MarkStack;
unsigned FHeap::NumThreadsToScanStackManually;
bool FHeap::bIsExternallyControlled;
TSAN_ATOMIC(bool) FHeap::bIsGCReadyForExternalMarking;
bool FHeap::bIsGCMarkingExternallySignaled;
TSAN_ATOMIC(bool) FHeap::bIsGCTerminationWaitingForExternalSignal;
bool FHeap::bIsGCTerminatingExternally;
TSAN_ATOMIC(bool) FHeap::bIsTerminated = true;
bool FHeap::bIsInitialized;

static void HandlePASAssertionFailure(const char* Filename, int Line, const char* Function, const char* Expression, const uint64_t* MaybeExtra)
{
	if (MaybeExtra)
	{
		UE_LOGF(LogVerseGC, Fatal, "Assertion failed: %s [File:%s] [Line: %i] \nlibpas assert in %s failed with extra detail %" PRIu64 "\n", Expression, Filename, Line, Function, *MaybeExtra);
	}
	else
	{
		UE_LOGF(LogVerseGC, Fatal, "Assertion failed: %s [File:%s] [Line: %i] \nlibpas assert in %s failed\n", Expression, Filename, Line, Function);
	}
}

static void HandlePASPanic(const char* Format, va_list ArgList)
{
	TAnsiStringBuilder<256> Builder;
	Builder.AppendV(Format, ArgList);
	UE_LOGF(LogVerseGC, Fatal, "libpas panic: %s", *Builder);
}

static void HandlePASOOM()
{
	// pas doesn't tell us the size/alignment that failed allocation, so just use some generic values.
	FPlatformMemory::OnOutOfMemory(0, 0);
}

void FHeap::Initialize()
{
	if (!bIsInitialized)
	{
		// First, register our libpas panic/assertion failure handlers.
		pas_set_assertion_failure_callback(HandlePASAssertionFailure);
		pas_set_panic_callback(HandlePASPanic);
		pas_set_oom_callback(HandlePASOOM);

		FastSpace = FSubspace::Create();
		AuxSpace = FSubspace::Create();
		DestructorSpace = FSubspace::Create();
		CensusSpace = FSubspace::Create();
		DestructorAndCensusSpace = FSubspace::Create();
		ExternalDestructorSpace = FSubspace::Create();
		EmergentSpace = FSubspace::Create(EmergentTypeAlignment, EmergentTypeReservationSize);

		DestructorIterationSet = FHeapIterationSet::Create();
		CensusIterationSet = FHeapIterationSet::Create();
		ExternalDestructorIterationSet = FHeapIterationSet::Create();

		DestructorIterationSet->Add(DestructorSpace);
		DestructorIterationSet->Add(DestructorAndCensusSpace);
		ExternalDestructorIterationSet->Add(ExternalDestructorSpace);
		CensusIterationSet->Add(CensusSpace);
		CensusIterationSet->Add(DestructorAndCensusSpace);
		EmergentTypeBase = EmergentSpace->GetBase();

		StoreVerseHeapSize(verse_heap_live_bytes_trigger_threshold, static_cast<size_t>(CVarHeapMinimumTrigger.GetValueOnAnyThread()));
		verse_heap_live_bytes_trigger_callback = LiveBytesTriggerCallback;

		LiveNativeBytes = 0;
		MarkedNativeBytes = 0;

		verse_heap_did_become_ready_for_allocation();
		bIsInitialized = true;

		OnLLMTickHandle = FCoreDelegates::OnLowLevelMemTrackerTick.AddStatic(&FHeap::OnLowLevelMemTrackerTick);

		if (!FPlatformProcess::SupportsMultithreading())
		{
			bWithoutThreading = true;

			// If we don't have threads then we don't want the scavenger thread starting. Note that this is safe to do even if we somehow started the thread
			// already. This function will return after the scavenger thread is on a path of no return to exiting and after it no longer it holds any locks.
			// So, if UE does the forking hacks after this point, we're good to go.
			pas_scavenger_suspend();
		}

		CollectorThread = new FThread(TEXT("Verse GC Thread"), CollectorThreadMain, 0, TPri_Normal, FThreadAffinity(), FThread::Forkable);

		// Create the main thread context, regardless of whether we are about to enable or disable FrankenGC.
		FIOContext Context = FIOContext::CreateForManualStackScanning();
		Context.AcquireAccessForManualStackScanning();

		// Fetch the FrankenGC mode directly
		check(GConfig);
		bool bEnableFrankenGC = true;
		GConfig->GetBool(TEXT("/Script/Engine.GarbageCollectionSettings"), TEXT("gc.EnableFrankenGC"), bEnableFrankenGC, GEngineIni);

		// Check for some quick command line options
		if (FParse::Param(FCommandLine::Get(), TEXT("DisableFrankenGC")))
		{
			bEnableFrankenGC = false;
		}
		else if (FParse::Param(FCommandLine::Get(), TEXT("EnableFrankenGC")))
		{
			bEnableFrankenGC = true;
		}

		// Enable/Disable franken GC before cells are created.
		UE::GC::EnableFrankenGCMode(bEnableFrankenGC);
	}
}

void FHeap::Deinitialize()
{
	if (bIsInitialized)
	{
		FRunningContext RunningContext = FRunningContextPromise{};
		FIOContext Context = RunningContext.RelinquishAccessForManualStackScanning();
		Context.ReleaseForManualStackScanning();
		FCoreDelegates::OnLowLevelMemTrackerTick.Remove(OnLLMTickHandle);
	}
}

void FHeap::OnLowLevelMemTrackerTick()
{
#if ENABLE_LOW_LEVEL_MEM_TRACKER
	pas_heap_summary HeapSummary = pas_all_heaps_lock_and_compute_total_non_utility_summary(pas_lock_is_not_held);

	FLowLevelMemTracker::Get().SetTagAmountForTracker(ELLMTracker::Platform, LLM_TAG_NAME(Libpas), ELLMTagSet::None, HeapSummary.committed, /*bAddToTotal*/ false);
	FLowLevelMemTracker::Get().SetTagAmountForTracker(ELLMTracker::Default, LLM_TAG_NAME(Libpas), ELLMTagSet::None, HeapSummary.allocated, /*bAddToTotal*/ false);
#endif
}

bool FHeap::IsWithoutThreadingDuringCollection()
{
	if (bWithoutThreading)
	{
		// We shouldn't have forked during a collection cycle. So, there's no chance that bWithoutThreading is still set and we have become a forked multithread
		// instance.
		V_DIE_IF(FForkProcessHelper::IsForkedMultithreadInstance());
		return true;
	}
	else
	{
		return false;
	}
}

bool FHeap::NormalizeWithoutThreadingAtCollectionStart()
{
	using namespace UE;

	if (bWithoutThreading)
	{
		V_DIE_UNLESS(State == EState::Idle);

		// It's possible that we've forked but the GC thread hasn't actually started running yet (it has been started, but its body hasn't had a chance to execute).
		// In that case, we need to ensure that we *don't* go into the GC cycle thinking that we are unthreaded. This logic forces the GC to realize that it's now
		// threaded even if the GC thread hasn't started.
		if (FForkProcessHelper::IsForkedMultithreadInstance())
		{
			TUniqueLock Lock(Mutex);
			V_DIE_UNLESS(State == EState::Idle);
			if (bWithoutThreading)
			{
				pas_scavenger_resume();
				bWithoutThreading = false;
			}
			return false;
		}
		else
		{
			return true;
		}
	}
	else
	{
		return false;
	}
}

void FHeap::CollectorThreadMain()
{
	FIOContext::Create(CollectorThreadBody, EContextHeapRole::Collector);
}

void FHeap::CollectorThreadBody(FIOContext Context)
{
	V_DIE_UNLESS(State == EState::Idle);

	NormalizeWithoutThreadingAtCollectionStart();

	UE_LOGF(LogVerseGC, Verbose, "GC thread starting!");
	for (;;)
	{
		WaitForTrigger(Context);
		RunCollectionCycle(Context);
	}
}

void FHeap::WaitForTrigger(FIOContext Context)
{
	using namespace UE;
	TUniqueLock Lock(Mutex);
	V_DIE_UNLESS(RequestedCycleVersion >= CompletedCycleVersion);
	V_DIE_UNLESS(State == EState::Idle);
	V_DIE_IF(bIsGCReadyForExternalMarking);
	V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);
	while (RequestedCycleVersion == CompletedCycleVersion)
	{
		ConditionVariable.Wait(Mutex);
	}
}

void FHeap::RunCollectionCycle(FIOContext Context)
{
	V_DIE_UNLESS(State == EState::Idle);

	RunPreMarking(Context);

	do
	{
		V_DIE_UNLESS(State == EState::Marking);

		Mark(Context);
	}
	while (!AttemptToTerminate(Context));

	V_DIE_UNLESS(State == EState::PostMarking);

	RunPostMarking(Context);

	V_DIE_UNLESS(State == EState::Idle);
}

void FHeap::RunPreMarking(FIOContext Context)
{
	V_DIE_UNLESS(State == EState::Idle);

	BeginCollection(Context);

	V_DIE_UNLESS(State == EState::Marking);

	MarkRoots(Context);
}

void FHeap::RunPostMarking(FIOContext Context)
{
	UE_LOGF(LogVerseGC, Verbose, "GC marking terminated!");

	V_DIE_UNLESS(State == EState::PostMarking);

	{
		// Under external control, the external controller runs the external destructors.
		// Only one heap iteration can run at a time, so let the controller finish before census and destructors.
		UE::TUniqueLock Lock(Mutex);
		while (bIsExternallyControlled && CompletedExternalDestructorCycleVersion != CompletedMarkingCycleVersion)
		{
			ConditionVariable.Wait(Mutex);
		}
	}

	State = EState::Census;
	ConductCensus(Context);

	State = EState::Destroying;
	RunDestructors(Context);

	State = EState::Sweeping;
	Sweep(Context);

	State = EState::Finishing;
	EndCollection(Context);

	V_DIE_UNLESS(State == EState::Idle);
}

void FHeap::BeginCollection(FIOContext Context)
{
	using namespace UE;

	UE_LOGF(LogVerseGC, Verbose, "GC received trigger for GC %llu", CompletedCycleVersion + 1);

	V_DIE_UNLESS(RequestedCycleVersion > CompletedCycleVersion);
	V_DIE_UNLESS(State == EState::Idle);
	V_DIE_IF(bIsGCReadyForExternalMarking);
	V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::Inactive);

	{
		TUniqueLock Lock(Mutex);
		if (!IsWithoutThreadingDuringCollection())
		{
			while (bIsExternallyControlled && !bIsGCMarkingExternallySignaled)
			{
				ConditionVariable.Wait(Mutex);
			}
		}

		// We have either decided to run a cycle without external control, or received an external signal.
		// Any outstanding calls to EnableExternalControl must now wait until after termination.
		bIsTerminated = false;
	}

	// Make sure mark bits are locked (i.e. committed and prevented from being decommitted by the libpas scavenger) before we tell folks to start using them.
	verse_heap_mark_bits_page_commit_controller_lock();

	{
		TUniqueLock Lock(Mutex);
		State = EState::Marking;
	}

	Context.SoftHandshake([](FHandshakeContext) {});

	{
		TUniqueLock Lock(Mutex);
		if (bIsExternallyControlled)
		{
			V_DIE_UNLESS(bIsGCMarkingExternallySignaled);
			bIsGCReadyForExternalMarking = true;
			ConditionVariable.NotifyAll();
		}
	}

	verse_heap_start_allocating_black_before_handshake();
	Context.SoftHandshake([](FHandshakeContext TargetContext) {
		TargetContext.StopAllocators();
	});

	// Safe to read unlocked: the handshake above stopped all allocators, making accounting up to
	// that point visible to this thread, and anything allocated from here on is black and won't be
	// swept this cycle, so this cycle's swept bytes can never exceed this starting value.
	LiveCellBytesAtStart = LoadVerseHeapSize(verse_heap_live_bytes);
	MarkedNativeBytes = 0;

	size_t CurrentLiveNativeBytes = LiveNativeBytes;

	UE_LOGF(LogVerseGC, Verbose, "Starting with live cell bytes %zu, native bytes %zu, total bytes %zu", LiveCellBytesAtStart, CurrentLiveNativeBytes, LiveCellBytesAtStart + CurrentLiveNativeBytes);
}

void FHeap::MarkRoots(FIOContext Context)
{
	using namespace UE;
	V_DIE_UNLESS(State == EState::Marking);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::Inactive);
	V_DIE_IF(bIsTerminated);
	FMarkStack MyMarkStack;
	{
		// Take a snapshot of the global heap roots so that we don't hold GlobalRootMutex while marking them.
		// Holding the mutex while marking the roots would risk a deadlock if any marking visitor locks a mutex
		// that might be held while locking GlobalRootMutex (e.g. to add a root).
		// Taking a snapshot is sound under the assumption that no code does a CheckForHandshake between
		// initializing a FGlobalHeapRoot object's outgoing references and adding it to the GlobalRoots array.
		// Any FGlobalHeapRoot object added to the array during marking must then have initialized its outgoing
		// references at a point where the write barrier was active.
		TArray<FGlobalHeapRoot*> RootsSnapshot;
		{
			TUniqueLock Lock(GlobalRootMutex);
			RootsSnapshot = *GlobalRoots;
		}

		FMarkStackVisitor Visitor(MyMarkStack);
		for (FGlobalHeapRoot* Root : RootsSnapshot)
		{
			Root->Visit(Visitor);
		}
	}
	{
		TUniqueLock Lock(Mutex);
		MarkStack->Append(MoveTemp(MyMarkStack));
	}
}

void FHeap::Mark(FIOContext Context)
{
	using namespace UE;
	V_DIE_UNLESS(State == EState::Marking);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::Inactive);
	V_DIE_IF(bIsTerminated);
	V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);
	for (;;)
	{
		FMarkStack MyMarkStack;
		{
			TUniqueLock Lock(Mutex);
			MyMarkStack.Append(MoveTemp(*MarkStack));
		}
		if (MyMarkStack.IsEmpty())
		{
			break;
		}
		FMarkStackVisitor Visitor(MyMarkStack);
		while (VCell* Cell = MyMarkStack.Pop())
		{
			Cell->VisitReferences(Visitor);
		}
	}
}

void FHeap::Terminate()
{
	V_DIE_IF(bIsTerminated);
	V_DIE_UNLESS(Mutex.IsLocked());
	V_DIE_UNLESS(MarkStack->IsEmpty());
#if DO_CHECK
	{
		UE::TUniqueLock Lock(FContextImpl::LiveAndFreeContextsMutex);
		for (FContextImpl* Context : *FContextImpl::LiveContexts)
		{
			V_DIE_UNLESS(Context->MarkStack.IsEmpty());
		}
	}
#endif

	// There's no way for more threads to decide to block termination, since that's only something we could have initiated.
	V_DIE_IF(NumThreadsToScanStackManually);
	V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);
	V_DIE_IF(bIsGCReadyForExternalMarking);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::AttemptingToTerminate);
	// NOTE: It's possible that bIsGCMarkingExternallySignalled is already set.

	// TODO(SOL-8993): Concurrent GC incorrectly garbage collects memory that is
	// in the AutoRTFM write log. Until this is fixed, we depend on the
	// "FrankenGC" being enabled, which guarantees that GC only happens when
	// there are no transactions in-flight.
	AUTORTFM_SANITIZER_ONLY(V_DIE_IF(AutoRTFM::Sanitizer::AnyTransactionsInFlight()));

	State = EState::PostMarking;
	bIsGCTerminatingExternally = false;
	WeakBarrierState = EWeakBarrierState::CheckMarkedOnRead;

	CheckCycleTriggerInvariants();
	V_DIE_UNLESS(CompletedMarkingCycleVersion == CompletedCycleVersion);
	CompletedMarkingCycleVersion++;
	CheckCycleTriggerInvariants();
	V_DIE_UNLESS(CompletedMarkingCycleVersion == CompletedCycleVersion + 1);

	bIsTerminated = true;
	ConditionVariable.NotifyAll();
}

void FHeap::CancelTermination()
{
	bIsGCTerminationWaitingForExternalSignal = false;
	WeakBarrierState = EWeakBarrierState::Inactive;
}

bool FHeap::AttemptToTerminate(FIOContext Context)
{
	using namespace UE;
	V_DIE_IF(bIsTerminated);
	V_DIE_UNLESS(State == EState::Marking);
	V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);

	{
		TUniqueLock Lock(Mutex);
		V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::Inactive);
		WeakBarrierState = EWeakBarrierState::AttemptingToTerminate;
	}

	Context.SoftHandshake([](FHandshakeContext TargetContext) {
		if (TargetContext.UsesManualStackScanning())
		{
			if (IsWithoutThreadingDuringCollection())
			{
				// If UE is in -nothreading mode before fork, then we assume that:
				//
				// - There is only one context.
				// - That context uses manual stack scanning (since it's the UE context and that one always uses manual stack scanning).
				// - The GC is only triggered at points where there is no stack.
				// - We aren't in a transaction.
				V_DIE_IF(TargetContext.CurrentTransaction());
			}
			else
			{
				// FIXME: Really, what we want, is that this thread isn't even part of the soft handshake. We just tell the thread to do this
				// using normal locking protocol. But this is good enough for now!
				TUniqueLock Lock(Mutex);
				FContextImpl* Impl = TargetContext.GetImpl();
				V_DIE_UNLESS(Impl->StateMutex.IsLocked());
				V_DIE_IF(Impl->bManualStackScanRequested && Impl->bIsInManuallyEmptyStack);
				if (!Impl->bManualStackScanRequested && !Impl->bIsInManuallyEmptyStack)
				{
					NumThreadsToScanStackManually++;
					Impl->bManualStackScanRequested = true;
				}
			}
		}
		else
		{
			TargetContext.MarkConservativeStack();
		}

		TargetContext.MarkReferencedCells();

		// FIXME: Need a test for this in the UsesManualStackScanning() case (i.e. barrier execution).
		TUniqueLock Lock(Mutex);
		MarkStack->Append(MoveTemp(TargetContext.GetMarkStack()));
		ConditionVariable.NotifyAll();
	});

	if (FSamplingProfiler* SamplingProfiler = GetSamplingProfiler())
	{
		FMarkStack TempMarkStack;
		SamplingProfiler->MarkReferencedCells(TempMarkStack);
		{
			TUniqueLock Lock(Mutex);
			MarkStack->Append(MoveTemp(TempMarkStack));
		}
	}

	TUniqueLock Lock(Mutex);
	if (MarkStack->IsEmpty() && WeakBarrierState == EWeakBarrierState::AttemptingToTerminate)
	{
		// If the mark stack is empty, we need to check if there are any threads that are going to scan their stack manually. This is
		// quite powerful. It means that those threads get to block us from terminating, which is useful if there is a foreign GC (like
		// the UE GC) running, and that GC might still find more pointers. It also allows us to block termination until we have a chance
		// to reach end-of-tick (which is great for threads that don't want to have their stack scanned at all, but have end-of-tick
		// points where there is no stack).
		//
		// Note that "threads scanning stack manually" and "threads blocking termination" are the same thing. We will use the terms
		// interchangeably.
		//
		// We want to wait until either there is more work to do in the mark stack, or no threads are blocking termination. Let's double
		// check the conditions here:
		// - Mark stack not empty and there are threads blocking termination.
		//       => We should not wait, since there is work to do on the mark stack, so we wouldn't terminate anyway.
		// - Mark stack not empty and there are no threads blocking termination.
		//       => We should not wait.
		// - Mark stack empty and there are threads blocking termination.
		//       => *We should wait*, since we have no work to do (mark stack is empty) but some threads want us to hold off on terminating.
		// - Mark stack empty and there are no threads blocking termination.
		//       => We should not wait, since there is no more work to do, so we should just terminate.
		if (IsWithoutThreadingDuringCollection())
		{
			V_DIE_IF(NumThreadsToScanStackManually);

			if (bIsExternallyControlled)
			{
				bIsGCTerminationWaitingForExternalSignal = true;
				return false;
			}
		}
		else
		{
			if (bIsExternallyControlled)
			{
				bIsGCTerminationWaitingForExternalSignal = true;
				V_DIE_IF(bIsGCTerminatingExternally);
			}

			// This loop will break early as soon as there is anything on the mark stack. This is OK.
			//
			// This is OK in the case that there are still threads that need to scan stack manually. We're fine with threads being "stuck"
			// in that situation from one AttemptToTerminate to another. Part of the mechanism that makes this fine is that each thread
			// has a bManualStackScanRequested bit that tells it if it is stuck in this way. AttemptToTerminate won't ask a thread for a
			// second manual stack scan if that bit is already set. Also, NumThreadsToScanStackManually will stay nonzero, so
			// AttemptToTerminate will know that it cannot really terminate even if the mark stack ever becomes empty.
			//
			// This is OK in the case that bIsGCTerminationWaitingForExternalSignal is true. This is subtle. The external GC controller will only
			// be led to believe that the Verse GC is ready to terminate if IsGCTerminationPendingExternalSignal() returns true. But that will
			// return false if the MarkStack is not empty, even if bIsGCTerminationWaitingForExternalSignal is true. So,
			// bIsGCTerminationWaitingForExternalSignal being true just means that it's *possible* for IsGCTerminationPendingExternalSignal() to return
			// true if it *also* sees an empty MarkStack. So, the moment that the mark stack becomes nonempty, the external controller will
			// know that we're not terminating. Also, if we fall out of this loop because of a nonempty MarkStack, we will clear
			// bIsGCTerminationWaitingForExternalSignal. That ensures that if the mark stack becomes nonempty, and we return from AttemptToTerminate,
			// then even if the MarkStack becomes empty again as part of normal GC workflow, then the external GC controller will not think
			// that we are terminating (since bIsGCTerminationWaitingForExternalSignal will be false).
			while (!bIsTerminated && MarkStack->IsEmpty() && (NumThreadsToScanStackManually || bIsGCTerminationWaitingForExternalSignal) && WeakBarrierState == EWeakBarrierState::AttemptingToTerminate)
			{
				ConditionVariable.Wait(Mutex);
			}
		}
	}
	if (bIsTerminated)
	{
		// External control does termination from the main thread so that there's no chance of a concurrent mutator undoing termination once
		// the external controller has made up their minds. That's mostly for the benefit of weak barrier state.
		return true;
	}
	else if (MarkStack->IsEmpty() && WeakBarrierState == EWeakBarrierState::AttemptingToTerminate)
	{
		Terminate();
		return true;
	}
	else
	{
		CancelTermination();
		return false;
	}
}

void FHeap::ConductCensus(FIOContext Context)
{
	using namespace UE;

	V_DIE_UNLESS(State == EState::Census);
	V_DIE_UNLESS(bIsTerminated);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::CheckMarkedOnRead);

	// This part could have been factored out into a global census root, except I anticipate we're likely to do special
	// crazy optimizations for weak keys (like parallelizing this loop).
	//
	// We need to do this at some point after marking but before sweeping, ideally before destructors, so that means
	// doing it at some point during census. It's OK for this loop to happen after the rest of census though. In common
	// cases, we should expect this loop to be very fast because there aren't that many things in it.
	{
		TArray<FHeapPageHeader*> MyWeakKeyMapsByHeader;
		{
			TUniqueLock Lock(WeakKeyMapsMutex);
			MyWeakKeyMapsByHeader.Append(MoveTemp(*WeakKeyMapsByHeader));
		}
		MyWeakKeyMapsByHeader.RemoveAll([](FHeapPageHeader* Header) -> bool {
			FWeakKeyMapGuard Guard(Header);
			return Guard.ConductCensus();
		});
		if (!MyWeakKeyMapsByHeader.IsEmpty())
		{
			TUniqueLock Lock(WeakKeyMapsMutex);
			MyWeakKeyMapsByHeader.Append(*WeakKeyMapsByHeader);
			*WeakKeyMapsByHeader = MoveTemp(MyWeakKeyMapsByHeader);
		}
	}

	{
		TUniqueLock Lock(GlobalCensusRootMutex);
		for (FGlobalHeapCensusRoot* Root : *GlobalCensusRoots)
		{
			Root->ConductCensus();
		}
	}

	CensusIterationSet->StartIterateBeforeHandshake();
	Context.SoftHandshake([](FHandshakeContext TargetContext) {
		TargetContext.StopAllocators();
	});
	size_t IterationSize = CensusIterationSet->StartIterateAfterHandshake();
	// FIXME: This should be parallel. It's easy to make this hella parallel because the only requirement is
	// that we IterateRange for all indices, using however many calls to IterateRange we want. It would be
	// efficient even if each IterateRange call was for a range of size 1 and we used a global counter to hand
	// out work. It would also be efficient to shard. It's like, whatever.
	CensusIterationSet->IterateRange(0, IterationSize, verse_heap_iterate_marked, CensusCallback, nullptr);
	CensusIterationSet->EndIterate();
}

void FHeap::RunDestructors(FIOContext Context)
{
	V_DIE_UNLESS(State == EState::Destroying);
	V_DIE_UNLESS(bIsTerminated);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::CheckMarkedOnRead);
	DestructorIterationSet->StartIterateBeforeHandshake();
	Context.SoftHandshake([](FHandshakeContext TargetContext) {
		TargetContext.StopAllocators();
	});
	size_t IterationSize = DestructorIterationSet->StartIterateAfterHandshake();
	// FIXME: This should be parallel.
	DestructorIterationSet->IterateRange(
		0, IterationSize, verse_heap_iterate_unmarked, DestructorCallback, nullptr);
	DestructorIterationSet->EndIterate();

	// The external controller has already run them if it terminated this cycle.
	bool bNeedsExternalDestructors;
	{
		UE::TUniqueLock Lock(Mutex);
		bNeedsExternalDestructors = CompletedExternalDestructorCycleVersion != CompletedMarkingCycleVersion;
	}
	if (bNeedsExternalDestructors)
	{
		RunExternalDestructors(Context);
	}
}

void FHeap::RunExternalDestructors(FIOContext Context)
{
	V_DIE_UNLESS(bIsTerminated);
	V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::CheckMarkedOnRead);

	ExternalDestructorIterationSet->StartIterateBeforeHandshake();
	Context.SoftHandshake([](FHandshakeContext TargetContext) {
		TargetContext.StopAllocators();
	});
	size_t IterationSize = ExternalDestructorIterationSet->StartIterateAfterHandshake();
	// FIXME: This should be parallel.
	ExternalDestructorIterationSet->IterateRange(
		0, IterationSize, verse_heap_iterate_unmarked, DestructorCallback, nullptr);
	ExternalDestructorIterationSet->EndIterate();

	UE::TUniqueLock Lock(Mutex);
	V_DIE_UNLESS(CompletedExternalDestructorCycleVersion + 1 == CompletedMarkingCycleVersion);
	CompletedExternalDestructorCycleVersion = CompletedMarkingCycleVersion;
	CheckCycleTriggerInvariants();
	ConditionVariable.NotifyAll();
}

void FHeap::Sweep(FIOContext Context)
{
	using namespace UE;
	V_DIE_UNLESS(State == EState::Sweeping);
	V_DIE_UNLESS(bIsTerminated);
	{
		TUniqueLock Lock(Mutex);
		V_DIE_UNLESS(WeakBarrierState == EWeakBarrierState::CheckMarkedOnRead);
		WeakBarrierState = EWeakBarrierState::Inactive;
	}
	verse_heap_start_sweep_before_handshake();
	Context.SoftHandshake([](FHandshakeContext TargetContext) {
		TargetContext.StopAllocators();
	});
	size_t SweepSize = verse_heap_start_sweep_after_handshake();

	// FIXME: This should be parallel.
	verse_heap_sweep_range(0, SweepSize);
	verse_heap_end_sweep();
}

void FHeap::EndCollection(FIOContext Context)
{
	using namespace UE;
	V_DIE_UNLESS(State == EState::Finishing);
	V_DIE_UNLESS(bIsTerminated);

	// Make it possible for the libpas scavenger to decommit the mark bits.
	verse_heap_mark_bits_page_commit_controller_unlock();

	TUniqueLock Lock(Mutex);
	V_DIE_UNLESS(RequestedCycleVersion > CompletedCycleVersion);
	V_DIE_UNLESS(LoadVerseHeapSize(verse_heap_live_bytes_trigger_threshold) == SIZE_MAX);
	CompletedCycleVersion++;

	// NOTE: It's super tempting to try to debug MarkedNativeBytes by adding some kind of assertion here. But it's not possible to assert
	// anything about it.
	//
	// For example, you might think that MarkedNativeBytes <= LiveNativeBytesAtStart, but you'd be wrong, since it's possible for native data
	// structures to grow in size between the start of collection and when they are marked.
	//
	// Native data structures can also shrink, so that rules out a bunch of other assertions you might think of.

	size_t SweptBytes = LoadVerseHeapSize(verse_heap_swept_bytes);
	size_t SurvivingCellBytes = LiveCellBytesAtStart - SweptBytes;
	size_t SurvivingBytes = SurvivingCellBytes + MarkedNativeBytes;
	size_t LiveCellBytes = LoadVerseHeapSize(verse_heap_live_bytes);
	size_t CurrentLiveNativeBytes = LiveNativeBytes.load();
	size_t LiveBytes = LiveCellBytes + CurrentLiveNativeBytes;

	V_DIE_UNLESS((intptr_t)SurvivingCellBytes >= 0);
	V_DIE_UNLESS((intptr_t)SurvivingBytes >= 0);

	if (CompletedCycleVersion == RequestedCycleVersion)
	{
		size_t NewTrigger = static_cast<size_t>(static_cast<double>(SurvivingBytes) * 1.5);
		V_DIE_UNLESS(NewTrigger >= SurvivingBytes);
		NewTrigger = std::max(NewTrigger, static_cast<size_t>(CVarHeapMinimumTrigger.GetValueOnAnyThread()));
		if (LiveBytes >= NewTrigger)
		{
			RequestedCycleVersion++;
			UE_LOGF(
				LogVerseGC, Log,
				"Swept bytes %zu, kept native %zu, survived %zu, new live %zu (cells %zu, native %zu), beginning another GC immediately (due to new trigger %zu)",
				SweptBytes, MarkedNativeBytes.load(), SurvivingBytes, LiveBytes, LiveCellBytes, CurrentLiveNativeBytes, NewTrigger);
		}
		else
		{
			LiveBytesAtLastQuiescence = LiveBytes;
			StoreVerseHeapSize(verse_heap_live_bytes_trigger_threshold, NewTrigger);
			UE_LOGF(
				LogVerseGC, Log,
				"Swept bytes %zu, kept native %zu, survived %zu, new live %zu (cells %zu, native %zu), new trigger %zu",
				SweptBytes, MarkedNativeBytes.load(), SurvivingBytes, LiveBytes, LiveCellBytes, CurrentLiveNativeBytes, NewTrigger);
		}
	}
	else
	{
		UE_LOGF(
			LogVerseGC, Log,
			"Swept bytes %zu, kept native %zu, survived %zu, new live %zu (cells %zu, native %zu), beginning another GC immediately (per pending request)",
			SweptBytes, MarkedNativeBytes.load(), SurvivingBytes, LiveBytes, LiveCellBytes, CurrentLiveNativeBytes);
	}
	CheckCycleTriggerInvariants();
	State = EState::Idle;
	ConditionVariable.NotifyAll();
}

void FHeap::CheckCycleTriggerInvariants()
{
	V_DIE_UNLESS(RequestedCycleVersion >= CompletedCycleVersion);
	V_DIE_UNLESS(RequestedCycleVersion >= CompletedMarkingCycleVersion);
	V_DIE_UNLESS(CompletedMarkingCycleVersion == CompletedCycleVersion || CompletedMarkingCycleVersion == CompletedCycleVersion + 1);
	V_DIE_UNLESS(CompletedCycleVersion <= CompletedExternalDestructorCycleVersion);
	V_DIE_UNLESS(CompletedExternalDestructorCycleVersion <= CompletedMarkingCycleVersion);
	if (RequestedCycleVersion > CompletedCycleVersion)
	{
		// This needs to be set to SIZE_MAX anytime we start the GC, because otherwise, libpas would be firing the
		// LiveBytesTriggerCallback during a GC, which would be pointless.
		V_DIE_UNLESS(LoadVerseHeapSize(verse_heap_live_bytes_trigger_threshold) == SIZE_MAX);
	}
	else
	{
		// If we're not currently collecting, then we better have a trigger set so we collect if we use more
		// memory.
		const size_t CurrentTrigger = LoadVerseHeapSize(verse_heap_live_bytes_trigger_threshold);
		V_DIE_UNLESS(CurrentTrigger < SIZE_MAX);
		// The GC only quiesces when the live bytes it observed are below the trigger it publishes, and the
		// pair is written together, so a quiesced GC must always satisfy that decision. Before the first
		// cycle completes, the trigger is just the configured minimum and no pair has been recorded.
		V_DIE_UNLESS(CompletedCycleVersion == 0 || LiveBytesAtLastQuiescence < CurrentTrigger);
	}
}

FCollectionCycleRequest FHeap::StartCollectingIfNotCollecting()
{
	return RequestCollectionCycle(1);
}

FCollectionCycleRequest FHeap::RequestFreshCollectionCycle()
{
	return RequestCollectionCycle(2);
}

FCollectionCycleRequest FHeap::RequestCollectionCycle(uint64 DesiredRequestCompleteDelta)
{
	using namespace UE;
	TUniqueLock Lock(Mutex);
	CheckCycleTriggerInvariants();
	if (RequestedCycleVersion < CompletedCycleVersion + DesiredRequestCompleteDelta)
	{
		RequestedCycleVersion++;
		StoreVerseHeapSize(verse_heap_live_bytes_trigger_threshold, SIZE_MAX);
		ConditionVariable.NotifyAll();
	}
	CheckCycleTriggerInvariants();
	UE_LOGF(LogVerseGC, Verbose, "Requested cycle %llu", RequestedCycleVersion);
	return FCollectionCycleRequest(RequestedCycleVersion);
}

FHeap::FSnapshot FHeap::GetSnapshot()
{
	UE::TUniqueLock Lock(Mutex);
	CheckCycleTriggerInvariants();
	FSnapshot Snapshot;
	Snapshot.LiveBytesAtLastQuiescence = LiveBytesAtLastQuiescence;
	Snapshot.LiveBytesTriggerThreshold = LoadVerseHeapSize(verse_heap_live_bytes_trigger_threshold);
	Snapshot.RequestedCycleVersion = RequestedCycleVersion;
	Snapshot.CompletedCycleVersion = CompletedCycleVersion;
	return Snapshot;
}

void FHeap::LiveBytesTriggerCallback()
{
	UE_LOGF(LogVerseGC, Verbose, "Trigger callback called with live bytes %zu, trigger %zu",
		LoadVerseHeapSize(verse_heap_live_bytes),
		LoadVerseHeapSize(verse_heap_live_bytes_trigger_threshold));
	StartCollectingIfNotCollecting();
}

void FHeap::CensusCallback(void* Object, void* Arg)
{
	VCell* Cell = static_cast<VCell*>(Object);
	Cell->ConductCensus();
}

void FHeap::DestructorCallback(void* Object, void* Arg)
{
	VCell* Cell = static_cast<VCell*>(Object);
	Cell->RunDestructor();
}

void FHeap::EnableExternalControl(FIOContext Context)
{
	// We are about to wait on the GC thread, but it may request a stack scan at the same time.
	// Under manual stack scanning, we are unable to respond to such a request while waiting,
	// which would cause a deadlock. A manually empty stack lets the GC thread handle the request
	// on its own, and proceed to wake us up.
	V_DIE_UNLESS(!Context.UsesManualStackScanning() || Context.IsInManuallyEmptyStack());

	using namespace UE;
	TUniqueLock Lock(Mutex);
	V_DIE_IF(bIsExternallyControlled);
	NormalizeWithoutThreadingAtCollectionStart();
	while (!bIsTerminated || RequestedCycleVersion > CompletedCycleVersion)
	{
		ConditionVariable.Wait(Mutex);
	}
	bIsExternallyControlled = true;
	V_DIE_IF(bIsGCReadyForExternalMarking);
	V_DIE_IF(bIsGCMarkingExternallySignaled);
	V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);
	V_DIE_IF(State == EState::Marking);
}

void FHeap::DisableExternalControl()
{
	using namespace UE;
	TUniqueLock Lock(Mutex);
	V_DIE_UNLESS(bIsExternallyControlled);
	NormalizeWithoutThreadingAtCollectionStart();
	bIsExternallyControlled = false;
	bIsGCReadyForExternalMarking = false;
	bIsGCMarkingExternallySignaled = false;
	bIsGCTerminationWaitingForExternalSignal = false;
	bIsGCTerminatingExternally = false;
	ConditionVariable.NotifyAll();
}

void FHeap::MarkForExternalControlWithoutThreading(FIOContext Context)
{
	V_DIE_UNLESS(bIsExternallyControlled);
	V_DIE_UNLESS(IsWithoutThreadingDuringCollection());
	V_DIE_UNLESS(State == EState::Marking);

	// We only get here when termination is not pending, but that may be because the weak barrier has cancelled it.
	// Without threading, that means the weak barrier is stuck in the MarkOnRead state, waiting to become Inactive.
	CancelTermination();

	do
	{
		Mark(Context);

		// This cannot terminate if we're under external control. It will fail to terminate for one of two reasons:
		//
		// - It marked more stuff.
		// - It didn't mark anything and realized that GC termination is now waiting for an external signal until it can terminate.
		//
		// We want to reloop if it marked more stuff.
		bool bDidTerminate = AttemptToTerminate(Context);
		V_DIE_IF(bDidTerminate);
		V_DIE_UNLESS(MarkStack->IsEmpty() == bIsGCTerminationWaitingForExternalSignal);
	}
	while (!bIsGCTerminationWaitingForExternalSignal);

	V_DIE_UNLESS(bIsExternallyControlled);
	V_DIE_UNLESS(IsWithoutThreadingDuringCollection());
	V_DIE_UNLESS(State == EState::Marking);
}

bool FHeap::IsGCStartPendingExternalSignal()
{
	V_DIE_UNLESS(bIsExternallyControlled);
	// Reports a cycle whose marking hasn't been done yet. A cycle in post-marking doesn't need the external controller,
	// but a request newer than it does (EndCollection's re-request, RequestFreshCollectionCycle).
	return !bIsGCMarkingExternallySignaled && RequestedCycleVersion > CompletedMarkingCycleVersion;
}

void FHeap::ExternallySynchronouslyStartGC(FIOContext Context)
{
	using namespace UE;

	NormalizeWithoutThreadingAtCollectionStart();

	{
		TUniqueLock Lock(Mutex);
		V_DIE_UNLESS(bIsExternallyControlled);
		V_DIE_IF(bIsGCMarkingExternallySignaled);
		V_DIE_IF(bIsGCTerminationWaitingForExternalSignal);

		if (IsWithoutThreadingDuringCollection())
		{
			V_DIE_IF(bIsGCTerminatingExternally);
		}
		else
		{
			// Protect against a rare race where we signal GC start while the GC thread still hasn't acknowledged that we permitted it to terminate the
			// last time.
			while (bIsGCTerminatingExternally)
			{
				ConditionVariable.Wait(Mutex);
			}
		}

		bIsGCMarkingExternallySignaled = true;

		CheckCycleTriggerInvariants();
		if (RequestedCycleVersion == CompletedMarkingCycleVersion)
		{
			UE_LOGF(LogVerseGC, Verbose, "RequestedCycleVersion = %llu, CompletedMarkingCycleVersion = %llu, CompletedCycleVersion = %llu, incrementing RequestedCycleVersion", RequestedCycleVersion, CompletedMarkingCycleVersion, CompletedCycleVersion);
			RequestedCycleVersion++;
			StoreVerseHeapSize(verse_heap_live_bytes_trigger_threshold, SIZE_MAX);
		}
		else
		{
			UE_LOGF(LogVerseGC, Verbose, "RequestedCycleVersion = %llu, CompletedMarkingCycleVersion = %llu, CompletedCycleVersion = %llu, not incrementing anything", RequestedCycleVersion, CompletedMarkingCycleVersion, CompletedCycleVersion);
		}
		CheckCycleTriggerInvariants();

		ConditionVariable.NotifyAll();

		if (!IsWithoutThreadingDuringCollection())
		{
			while (!bIsGCReadyForExternalMarking)
			{
				ConditionVariable.Wait(Mutex);
			}
		}
	}

	if (IsWithoutThreadingDuringCollection())
	{
		RunPreMarking(Context);
		MarkForExternalControlWithoutThreading(Context);
	}
}

bool FHeap::IsGCTerminationPendingExternalSignalImpl()
{
	V_DIE_UNLESS(Mutex.IsLocked());
	V_DIE_UNLESS(bIsExternallyControlled);
	return bIsGCTerminationWaitingForExternalSignal && MarkStack->IsEmpty() && !NumThreadsToScanStackManually && WeakBarrierState == EWeakBarrierState::AttemptingToTerminate;
}

bool FHeap::IsGCTerminationPendingExternalSignal(FIOContext Context)
{
	using namespace UE;

	V_DIE_UNLESS(bIsExternallyControlled);

	auto IsTerminationPending = []() {
		TUniqueLock Lock(Mutex);
		return IsGCTerminationPendingExternalSignalImpl();
	};

	// We need to attempt an increment of marking here, since the external GC might have added stuff to our MarkStack since the last time we ran.
	// But we do not want to attempt an increment if the GC is in the terminating state. That would be just too weird.
	if (IsWithoutThreadingDuringCollection() && !IsTerminationPending())
	{
		MarkForExternalControlWithoutThreading(Context);
	}

	return IsTerminationPending();
}

bool FHeap::TryToExternallySynchronouslyTerminateGC(FIOContext Context)
{
	using namespace UE;

	{
		TUniqueLock Lock(Mutex);
		if (!IsGCTerminationPendingExternalSignalImpl())
		{
			return false;
		}
		V_DIE_UNLESS(bIsExternallyControlled);
		V_DIE_UNLESS(bIsGCReadyForExternalMarking);
		V_DIE_UNLESS(bIsGCTerminationWaitingForExternalSignal);
		V_DIE_UNLESS(bIsGCMarkingExternallySignaled);
		V_DIE_UNLESS(MarkStack->IsEmpty());
		V_DIE_IF(NumThreadsToScanStackManually);
		bIsGCTerminationWaitingForExternalSignal = false;
		bIsGCReadyForExternalMarking = false;
		bIsGCMarkingExternallySignaled = false;
		bIsGCTerminatingExternally = true;
		ConditionVariable.NotifyAll();

		Terminate();
	}

	// The mark bits are final, and nothing has been swept or destroyed yet, so the UScriptStructs that the external
	// destructors call into are intact. Do this before the external controller does anything else, such as destroying
	// UObjects.
	RunExternalDestructors(Context);

	if (IsWithoutThreadingDuringCollection())
	{
		RunPostMarking(Context);
	}

	return true;
}

void FHeap::ExternallySynchronouslyTerminateGC(FIOContext Context)
{
	V_DIE_UNLESS(TryToExternallySynchronouslyTerminateGC(Context));
}

void FHeap::AddExternalMarkStack(FMarkStack&& InMarkStack)
{
	using namespace UE;

	if (InMarkStack.IsEmpty())
	{
		return;
	}

	TUniqueLock Lock(Mutex);
	V_DIE_UNLESS(State == EState::Marking);
	V_DIE_UNLESS(bIsExternallyControlled);

	MarkStack->Append(MoveTemp(InMarkStack));
	V_DIE_IF(MarkStack->IsEmpty());
	CancelTermination();
	ConditionVariable.NotifyAll();
}

void FHeap::ResumeIncrementalExternalMarking()
{
	using namespace UE;

	TUniqueLock Lock(Mutex);
	V_DIE_UNLESS(State == EState::Marking);
	V_DIE_UNLESS(bIsExternallyControlled);

	// This looks a lot like the weak read barrier, because VCell pointers in an external heap
	// look a lot like weak pointers to the Verse GC.
	if (WeakBarrierState == EWeakBarrierState::AttemptingToTerminate)
	{
		WeakBarrierState = EWeakBarrierState::MarkOnRead;
		ConditionVariable.NotifyAll();
	}
}

bool FHeap::OwnsAddress(void* Ptr)
{
	return verse_heap_owns_address(BitCast<uintptr_t>(Ptr));
}

} // namespace Verse
#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
