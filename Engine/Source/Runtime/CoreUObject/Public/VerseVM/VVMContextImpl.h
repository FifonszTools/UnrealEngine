// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "Async/EventCount.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "AutoRTFM/Defines.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/StringFwd.h"
#include "Experimental/Async/ConditionVariable.h"
#include "HAL/Platform.h"
#include "HAL/Thread.h"
#include "Misc/AssertionMacros.h"
#include "Templates/AlignmentTemplates.h"
#include "Templates/Function.h"
#include "Templates/TypeCompatibleBytes.h"
#include "UObject/TopLevelAssetPath.h"
#include "VerseVM/VVMLocalAllocator.h"
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMMarkStack.h"
#include "VerseVM/VVMStackAllocator.h"
#include "VerseVM/VVMSubspace.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMVerse.h"
#include "pas_thread_local_cache_node_ue.h"
#include "verse_heap_config_ue.h"
#include "verse_heap_ue.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <thread> // for when UE is set to SingleThreaded

namespace Verse
{
enum class ERuntimeDiagnostic : uint16_t;
class FInterpreter;
struct FConservativeStackEntryFrame;
struct FConservativeStackExitFrame;
struct FHandshakeContext;
struct FHardHandshakeContext;
struct FIOContext;
struct FOp;
struct FRunningContext;
struct FStoppedWorld;
struct FThreadLocalContextHolder;
struct FTrail;
struct FTransaction;
struct VBatchedRefs;
struct VCell;
struct VFailureContext;
struct VFrame;
struct VNativeProcedure;
struct VPackage;
struct VProcedure;
struct VTask;
struct VTaskGroup;

template <typename T>
struct TWriteBarrier;

// The size of this must be matched to what is going on in FContextImpl::FContextImpl().
typedef std::array<FLocalAllocator, (416 >> VERSE_HEAP_MIN_ALIGN_SHIFT) + 1> FastAllocatorArray;

enum class EContextHeapRole
{
	Mutator,
	Collector
};

enum class EContextLifecycleState : uint8
{
	// The context is in FreeContexts and is not associated with any thread.
	Free,

	// The context is in LiveContexts, is associated with a thread, but that thread is not beneath either
	// FIOContext::Create() or FRunningContext::Create() - so from the user's perspective, this context
	// doesn't exist. We maintain the context-thread mapping to make libpas happy and because it's likely
	// to make other aspects of handshakes easier to implement.
	LiveButUnused,

	// The context is in LiveContexts, is associated with a thread, and that thread is beneath either
	// FIOContext::Create() or FRunningContext::Create() - so from the user's perspective, this context
	// really is live.
	LiveAndInUse
};

enum class EEnterVMMode
{
	Auto,
	NewTransaction // ensures a new transaction is made
};

// A segment of the Verse call stack running native code.
// While Verse is running, there is always at least one at the top level.
struct AUTORTFM_DISABLE FNativeFrame
{
	// Code that runs Verse under this frame must take the context from GetFailureContextForVMEntry instead.
	VFailureContext* FailureContext = nullptr;
	VTask* Task = nullptr;
	VBatchedRefs* BatchedRefs = nullptr;

	VValue EffectToken;

	VNativeProcedure* Callee = nullptr;
	FOp* CallerPC = nullptr;
	VFrame* CallerFrame = nullptr;
	FNativeFrame* PreviousNativeFrame = nullptr;

	COREUOBJECT_API void Start(FRunningContext Context) const;
	COREUOBJECT_API bool IsCurrent(FAccessContext Context) const;
	COREUOBJECT_API void CommitIfNoAbort(FRunningContext Context) const;

	// Chases VFailureContext::Parent pointers from FailureContext until
	// reaching and returning the root VFailureContext.
	COREUOBJECT_API VFailureContext* RootFailureContext() const;

	// Returns FailureContext for Verse code about to run under this native frame (EnterVM and the FInterpreter entry points).
	// Marks it so the CallNativeFunction that passed it to the native escapes it on return instead of reusing it.
	COREUOBJECT_API VFailureContext* GetFailureContextForVMEntry() const;
};

// One must have a FContext to talk to Verse VM objects on some thread. Each thread should only have one
// FContext.
struct AUTORTFM_DISABLE FContextImpl
{
	typedef uint8 TState;

	COREUOBJECT_API void EnterConservativeStack(AUTORTFM_IMPLICIT_DISABLE TFunctionRef<void()>);
	COREUOBJECT_API void ExitConservativeStack(AUTORTFM_IMPLICIT_DISABLE TFunctionRef<void()>);

	bool InConservativeStack() const
	{
		if (TopEntryFrame)
		{
			if (TopExitFrame)
			{
				return reinterpret_cast<void*>(TopEntryFrame) < reinterpret_cast<void*>(TopExitFrame);
			}
			else
			{
				return true;
			}
		}
		else
		{
			check(!TopExitFrame);
			return false;
		}
	}

	void AcquireAccess()
	{
		// Changing whether or not you have access can only happen while not in conservative stack.
		// That's to ensure that changes to the conservative stack data structures can only happen
		// when you do have access, and changes to access can only happen when you don't have
		// conservative stack.
		check(!InConservativeStack());
		TState Expected = 0;
		if (!State.compare_exchange_weak(Expected, HasAccessBit, std::memory_order_acquire))
		{
			AcquireAccessSlow();
		}
	}

	void RelinquishAccess()
	{
		check(!InConservativeStack());
		TState Expected = HasAccessBit;
		if (!State.compare_exchange_weak(Expected, 0, std::memory_order_release))
		{
			RelinquishAccessSlow();
		}
	}

	bool NeedsHandshake() const
	{
		std::atomic_signal_fence(std::memory_order_seq_cst);
		return State.load(std::memory_order_relaxed) != HasAccessBit;
	}

	template <typename IfDebuggerOrProfilerCallback>
	void CheckForHandshake(IfDebuggerOrProfilerCallback Callback)
	{
		if (NeedsHandshake())
		{
			CheckForHandshakeSlow();
			Callback();
		}
	}

	COREUOBJECT_API void RequestStop();
	COREUOBJECT_API void WaitForStop();
	COREUOBJECT_API void CancelStop();

	// Asks the mutator thread to raise `Diagnostic` at its next handshake. For use by non-mutator threads.
	COREUOBJECT_API void RequestRuntimeError(ERuntimeDiagnostic Diagnostic);
	COREUOBJECT_API void ClearRuntimeErrorRequest();

	// The diagnostic most recently requested. Lives here rather than on the interpreter because
	// `ThrowRuntimeErrorSentry` is a global op, so the instance that raises it need not be the one diverted to it.
	COREUOBJECT_API ERuntimeDiagnostic GetRequestedRuntimeError();

	COREUOBJECT_API void PairHandshake(FContextImpl* TargetContext, TFunctionRef<void(FHandshakeContext)> HandshakeAction);
	COREUOBJECT_API void SoftHandshake(TFunctionRef<void(FHandshakeContext)> HandshakeAction);
	COREUOBJECT_API void HardHandshake(TFunctionRef<void(FHardHandshakeContext)> HandshakeAction);

	COREUOBJECT_API FStoppedWorld StopTheWorld();

	AUTORTFM_ENABLE bool IsLive() const
	{
		return LifecycleState != EContextLifecycleState::Free;
	}

	// Whether the thread is beneath FIOContext::Create() or FRunningContext::Create(), or holds a context for
	// manual stack scanning.
	bool IsInUse() const
	{
		return LifecycleState == EContextLifecycleState::LiveAndInUse;
	}

	AUTORTFM_ENABLE bool HasAccess() const
	{
		return State.load(std::memory_order_relaxed) & HasAccessBit;
	}
	bool IsHandshakeRequested() const
	{
		return State.load(std::memory_order_relaxed) & HandshakeRequestedBit;
	}
	bool IsStopRequested() const
	{
		return State.load(std::memory_order_relaxed) & StopRequestedBit;
	}
	bool HasDebugger() const
	{
		return State.load(std::memory_order_relaxed) & HasDebuggerBit;
	}
	bool IsRuntimeErrorRequested()
	{
		return State.load(std::memory_order_relaxed) & RuntimeErrorRequestedBit;
	}

	void RunWriteBarrier(VCell* Cell)
	{
		if (Cell)
		{
			RunWriteBarrierNonNull(Cell);
		}
	}

	void RunWriteBarrierNonNull(VCell* Cell)
	{
		if (FHeap::IsMarking())
		{
			RunWriteBarrierNonNullDuringMarking(Cell);
		}
	}

	void RunWriteBarrierNonNullDuringMarking(VCell* Cell)
	{
		// We can't just assert IsMarking, because the GC may have terminated since we last checked.
		checkSlow(FHeap::IsMarking() || FHeap::IsMarked(Cell));
		MarkStack.MarkNonNull(Cell);
	}

	VCell* RunWeakReadBarrier(VCell* Cell)
	{
		if (!Cell || FHeap::GetWeakBarrierState() == EWeakBarrierState::Inactive)
		{
			return Cell;
		}
		else
		{
			return RunWeakReadBarrierNonNullSlow(Cell);
		}
	}

	COREUOBJECT_API VCell* RunWeakReadBarrierUnmarkedWhenActive(VCell* Cell);

	void RunAuxWriteBarrier(void* Aux)
	{
		if (Aux)
		{
			RunAuxWriteBarrierNonNull(Aux);
		}
	}

	void RunAuxWriteBarrierNonNull(void* Aux)
	{
		if (FHeap::IsMarking())
		{
			RunAuxWriteBarrierNonNullDuringMarking(Aux);
		}
	}

	void RunAuxWriteBarrierNonNullDuringMarking(void* Aux)
	{
		// We can't just assert IsMarking, because the GC may have terminated since we last checked.
		checkSlow(FHeap::IsMarking() || FHeap::IsMarked(Aux));
		MarkStack.MarkAuxNonNull(Aux);
	}

	void* RunAuxWeakReadBarrier(void* Aux)
	{
		if (!Aux || FHeap::GetWeakBarrierState() == EWeakBarrierState::Inactive)
		{
			return Aux;
		}
		else
		{
			return RunAuxWeakReadBarrierNonNullSlow(Aux);
		}
	}

	COREUOBJECT_API void* RunAuxWeakReadBarrierUnmarkedWhenActive(void* Aux);

	std::byte* AllocateFastCell(size_t NumBytes)
	{
		return AllocateFastCell_Internal(NumBytes, FastSpaceAllocators, FHeap::FastSpace);
	}

	std::byte* TryAllocateFastCell(size_t NumBytes)
	{
		return TryAllocateFastCell_Internal(NumBytes, FastSpaceAllocators, FHeap::FastSpace);
	}

	std::byte* AllocateAuxCell(size_t NumBytes)
	{
		return AllocateFastCell_Internal(NumBytes, AuxSpaceAllocators, FHeap::AuxSpace);
	}

	std::byte* TryAllocateAuxCell(size_t NumBytes)
	{
		return TryAllocateFastCell_Internal(NumBytes, AuxSpaceAllocators, FHeap::AuxSpace);
	}

	V_FORCEINLINE FStackAllocator& GetStackAllocator() { return StackAllocator; }
	V_FORCEINLINE const FStackAllocator& GetStackAllocator() const { return StackAllocator; }

	COREUOBJECT_API void StopAllocators();

	// If we enable manual stack scan, it stays enabled until we destroy the context.
	void EnableManualStackScanning()
	{
		bUsesManualStackScanning = true;
	}

	bool UsesManualStackScanning() const
	{
		return bUsesManualStackScanning;
	}

	bool ManualStackScanRequested() const
	{
		return bManualStackScanRequested;
	}

	bool IsInManuallyEmptyStack() const
	{
		return bIsInManuallyEmptyStack;
	}

	COREUOBJECT_API void SetIsInManuallyEmptyStack(bool bInIsInManuallyEmptyStack);

	COREUOBJECT_API void MarkConservativeStack();

	COREUOBJECT_API void MarkReferencedCells();

	COREUOBJECT_API void ClearManualStackScanRequest();

	FMarkStack MarkStack;

	EContextHeapRole GetHeapRole() const
	{
		return HeapRole;
	}

	FTransaction* CurrentTransaction() const
	{
		return _CurrentTransaction;
	}

	void SetCurrentTransaction(FTransaction* Transaction)
	{
		_CurrentTransaction = Transaction;
	}

	VTaskGroup* CurrentTaskGroup() const
	{
		return _CurrentTaskGroup;
	}

	void SetCurrentTaskGroup(VTaskGroup* TaskGroup)
	{
		_CurrentTaskGroup = TaskGroup;
	}

	AUTORTFM_ENABLE FNativeFrame* NativeFrame() const
	{
		return _NativeFrame;
	}

	template <typename FrameCallback>
	AUTORTFM_INFER void WalkCallstack(const FrameCallback& OnFrame);

	AUTORTFM_ENABLE COREUOBJECT_API void GetCurrentPC(FOp*& OutPC, VFrame*& OutFrame, VTask*& OutTask);

	VProcedure* ResolveCaller(int32 CallerDepth, bool& bOutIsNativeCaller);

	// Run the functor in the same transaction with the given native context stashed in this context
	// TFunctor is ()->void
	template <typename TFunctor>
	auto PushNativeFrame(
		VFailureContext* FailureContext,
		VTask* Task,
		VBatchedRefs* BatchedRefs,
		VValue& EffectToken,
		VNativeProcedure* Callee,
		FOp* CallerPC,
		VFrame* CallerFrame,
		const TFunctor&);

	COREUOBJECT_API void StartComputationWatchdog();
	void AddOverheadTime(double Duration);
	void PauseComputationWatchdog() { bVerseIsRunning.store(false, std::memory_order_seq_cst); }
	void StopComputationWatchdog();
	COREUOBJECT_API static void AttachedDebugger();
	COREUOBJECT_API static void DetachedDebugger();

	COREUOBJECT_API VPackage* SetCurrentPackage(VPackage* Package);
	VPackage* GetCurrentPackage()
	{
#if WITH_EDITOR
		return CurrentPackage;
#else
		return nullptr;
#endif
	}
#if WITH_EDITOR
	FORCENOINLINE void RecordCell(VCell* Cell);

	// Creates the map of cells to their packages. Without it no cell is recorded and PackageForCell returns null.
	static void CreateCellToPackage(FRunningContext Context);
#endif
	VPackage* PackageForCell(VCell* Cell);

	void PushImport(FTopLevelAssetPath Path)
	{
		V_DIE_UNLESS(ImportQueue.IsNull() && !Path.IsNull());
		ImportQueue = Path;
	}

	FTopLevelAssetPath PopImport()
	{
		V_DIE_UNLESS(ImportQueue.IsValid());
		FTopLevelAssetPath Result = ImportQueue;
		ImportQueue.Reset();
		return Result;
	}

private:
	friend struct FContext;
	friend struct FAccessContext;
	friend struct FAllocationContext;
	friend struct FIOContext;
	friend class FHeap;
	friend struct FRunningContext;
	friend struct FStoppedWorld;
	friend struct FThreadLocalContextHolder;
	friend struct TWriteBarrier<VValue>;
	friend struct FSamplingProfiler;

	std::byte* AllocateFastCell_Internal(size_t NumBytes, FastAllocatorArray& Allocators, FSubspace* Subspace)
	{
		// What's the point?
		//
		// This allows us to fold away two parts of an allocation that are expensive:
		//
		// 1) The size class lookup. The common case is that we're allocating something that has a compile-time known size. In that case,
		//    this computation happens at compile-time and we just directly access the right allocator (or call the slow path). Even if the
		//    size is not known at compile-time, this reduces the size class lookup to a shift.
		//
		// 2) The TLC lookup. Normally when allocating with libpas there's a TLC lookup using some OS TLS mechanism. This eliminates that
		//    lookup entirely because we're using FContextImpl as the TLC.
		//
		// In microbenchmarks, this gives a 2x speed-up on allocation throughput!

		size_t Index = (NumBytes + VERSE_HEAP_MIN_ALIGN - 1) >> VERSE_HEAP_MIN_ALIGN_SHIFT;
		std::byte* Result;
		if (Index >= Allocators.size())
		{
			Result = Subspace->Allocate(NumBytes);
		}
		else
		{
			Result = Allocators[Index].Allocate();
		}
		return Result;
	}

	std::byte* TryAllocateFastCell_Internal(size_t NumBytes, FastAllocatorArray& Allocators, FSubspace* Subspace)
	{
		size_t Index = (NumBytes + VERSE_HEAP_MIN_ALIGN - 1) >> VERSE_HEAP_MIN_ALIGN_SHIFT;
		std::byte* Result;
		if (Index >= Allocators.size())
		{
			Result = Subspace->TryAllocate(NumBytes);
		}
		else
		{
			Result = Allocators[Index].TryAllocate();
		}
		return Result;
	}

	COREUOBJECT_API static FContextImpl* ClaimOrAllocateContext(EContextHeapRole);
	COREUOBJECT_API void ReleaseContext();
	COREUOBJECT_API void FreeContextDueToThreadDeath();

	void ValidateUnclaimedContext();
	void ValidateContextHasEmptyStack();

	COREUOBJECT_API FContextImpl();
	COREUOBJECT_API ~FContextImpl();

	AUTORTFM_ENABLE COREUOBJECT_API static FContextImpl* GetCurrentImpl();

	COREUOBJECT_API void AcquireAccessSlow();
	COREUOBJECT_API void RelinquishAccessSlow();
	V_PGO_COLD COREUOBJECT_API void CheckForHandshakeSlow();

	COREUOBJECT_API VCell* RunWeakReadBarrierNonNullSlow(VCell* Cell);
	COREUOBJECT_API void* RunAuxWeakReadBarrierNonNullSlow(void* Aux);
	template <typename T, typename MarkFunction>
	static T* RunWeakReadBarrierUnmarkedWhenActive(T* Cell, MarkFunction&& MarkFunc);

	COREUOBJECT_API void RequestHandshake(TUniqueFunction<void(FHandshakeContext)>&& HandshakeAction);
	COREUOBJECT_API bool AttemptHandshakeAcknowledgement();
	COREUOBJECT_API void WaitForHandshakeAcknowledgement();
	COREUOBJECT_API void AcknowledgeHandshakeRequest();
	COREUOBJECT_API void AcknowledgeHandshakeRequestWhileHoldingLock();

	COREUOBJECT_API void ClearManualStackScanRequestWhileHoldingLock();

	template <typename Function>
	static void AttachedOrDetachedDebuggerOrProfilerImpl(Function F);

	EContextLifecycleState LifecycleState = EContextLifecycleState::Free;

	static constexpr TState HasAccessBit = 1;
	static constexpr TState HandshakeRequestedBit = 2;
	static constexpr TState StopRequestedBit = 4;
	static constexpr TState HasDebuggerBit = 8;
	static constexpr TState RuntimeErrorRequestedBit = 16;

	// This variable has a very particular synchronization story:
	// - The thread that this context belongs to may CAS this without holding the StateMutex.
	// - Any other thread may CAS this only while holding the StateMutex.
	std::atomic<TState> State = 0;

	size_t StopRequestCount = 0;

	// Threads can request to use manual stack scan. Stack scan is special to the GC; it's when the GC determines
	// termination. Therefore, a thread that uses manual stack scan can block GC termination. This is great for
	// binding the GC to another GC (like the UE GC).
	bool bUsesManualStackScanning = false;

	// This being set indicates that a manual stack scan has been requested.
	bool bManualStackScanRequested = false;

	// If this is true and we're doing manual stack scans then it means that there's no need to scan the stack.
	// This is intended to be set to true by the engine at the end of a tick.
	bool bIsInManuallyEmptyStack = false;

	// This mutex protects the State, but only partly, since the thread that owns the context may CAS the
	// State directly.
	//
	// The idea is that if a handshake is requested then the thread will end up processing the handshake while
	// holding this lock. So, if you hold this lock, then you're running exclusively to the thread's handling of
	// handshakes.
	UE::FMutex StateMutex;

	// This condition variable achieves two things:
	// - If we want a thread to stop, like if we're doing a hard handshake, then we have it wait on this
	//   condition variable.
	// - If we want to wait for a thread to acknowledge that we asked it for something, then we can wait on this
	//   condition variable.
	// We should always use NotifyAll() and never NotifyOne() on this condition variable!
	UE::FConditionVariable StateConditionVariable;

	// This mutex protects the act of handshaking with this thread. If any thread wants to do a handshake, then
	// it must hold its own handshake lock (if it has one) and the handshake lock of any thread it is handshaking
	// with. When acquiring multiple handshake locks, acquire them in address order.
	UE::FMutex HandshakeMutex;

	// When a handshake is requested, the thread acquires the StateMutex, clears the handshake request, runs
	// this callback, and then does a broadcast.
	TUniqueFunction<void(FHandshakeContext)> RequestedHandshakeAction;

	// The libpas TLC node for this thread. Useful for stopping allocators, even from a different thread, so long
	// as we're handshaking. TLC nodes are immortal and point to the actual TLC, which may resize (and move) at any
	// time.
	pas_thread_local_cache_node* ThreadLocalCacheNode = nullptr;

	// We could be in this weird state where libpas has already destroyed its TLC node, and the node could
	// even be associated with a different thread, but we still have it because we haven't destroyed our
	// context. For this reason, libpas requires us to refer to the TLC node using both the node and its
	// version. The version is guaranteed to increment when the TLC node is reclaimed.
	uint64_t ThreadLocalCacheNodeVersion = 0;

	FConservativeStackEntryFrame* TopEntryFrame = nullptr;
	FConservativeStackExitFrame* TopExitFrame = nullptr;

	FTrail* _CurrentTrail = nullptr;
	FTransaction* _CurrentTransaction = nullptr;
	VTaskGroup* _CurrentTaskGroup = nullptr;
	FNativeFrame* _NativeFrame = nullptr;
	FInterpreter* _CurrentInterpreter = nullptr;

	// Incremented by native writes. Used to detect when a nested VNativeRef may have been invalidated.
	uint64 CurrentWriteEpoch = 0;

	EContextHeapRole HeapRole;

	FastAllocatorArray FastSpaceAllocators;
	FastAllocatorArray AuxSpaceAllocators;

	FStackAllocator StackAllocator;

	// The context for the current thread. Even if the thread stops passing around a context and forgets
	// it has one, we must remember that it had one, because of the affinity between our notion of
	// context and other notions of context in the system (libpas's TLC, AutoRTFM's context, etc).
	static thread_local FThreadLocalContextHolder CurrentThreadContext;

	// We need to be able to enumerate over all of the currently live contexts. This is a set so that it's easy
	// for us to remove ourselves from it (but obviously that could be accomplished with an array if we were even
	// a bit smart, FIXME).
	COREUOBJECT_API static TNeverDestroyed<TSet<FContextImpl*>> LiveContexts;

	// Contexts must be pooled to avoid nasty races in handshakes. Basically, if we request a handshake and the
	// thread decides to die, then we should be able to handshake it anyway. Worst case, we'll either:
	// - Handshake a newly created thread (who cares).
	// - Realize that we're handshaking a dead context (we have to defend against this explicitly, and we do).
	COREUOBJECT_API static TNeverDestroyed<TArray<FContextImpl*>> FreeContexts;

	// This mutex protects the LiveContexts/FreeContexts data structures.
	COREUOBJECT_API static UE::FMutex LiveAndFreeContextsMutex;

	// This mutex protects context creation. Should be held before LiveAndFreeContextsMutex. Holding this mutex
	// ensures that no new contexts can be created. By "created" we mean both:
	// - Allocating a new FContextImpl.
	// - Pulling a FContextImpl from FreeContexts.
	COREUOBJECT_API static UE::FMutex ContextCreationMutex;

	// Mutex to hold when stopping the world so that only one component is stopping the world at any time. It
	// should be held before LiveAndFreeContextsMutex/ContextCreationMutex. Note that context creation holds this
	// mutex also, so if you hold this one, no new contexts can be created.
	//
	// NOTE: This is separate from ContextCreationMutex because we want to be able to perform soft handshakes
	// while the world is stopped, and soft handshakes need to lock out context creation right at the beginning of
	// the soft handshake.
	COREUOBJECT_API static UE::FMutex StoppedWorldMutex;

	// A thread which is kicked off to check the computation time limit of executing Verse (mutator threads only)
	FThread ComputationWatchdog;
	std::atomic<double> StartTime = 0.0;
	std::atomic<double> TotalOverheadTime = 0.0;
	// Captured on the executing thread, because the watchdog has its own thread-local state.
	// One atomic keeps the threshold and the debugging flag consistent.
	struct FComputationHangOverride
	{
		// Negative means no override.
		float ThresholdSeconds = -1.0f;
		bool bDetectDuringDebugging = false;
	};
	std::atomic<FComputationHangOverride> ComputationHangOverride{};
	std::atomic<bool> bPausedForOverhead = false;
	std::atomic<bool> bStopRequested = false;
	std::atomic<bool> bVerseIsRunning = true;
	UE::FEventCount WaitForVerseEvent;
	UE::FEventCount StopWatchdogEvent;

	// When the RuntimeErrorRequestedBit in State is set, this specifies the runtime error code to raise.
	ERuntimeDiagnostic RequestedRuntimeError{};

#if WITH_EDITOR
	VPackage* CurrentPackage = nullptr;
#endif

	// Single-element "queue" of @import_as paths requested by the compiler.
	FTopLevelAssetPath ImportQueue;
};

} // namespace Verse
#endif // WITH_VERSE_VM
