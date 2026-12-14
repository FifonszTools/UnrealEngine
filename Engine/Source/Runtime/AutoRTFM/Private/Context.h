// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if UE_AUTORTFM

#include "AutoRTFM/Defines.h"
#include "AutoRTFM/Task.h"
#include "AutoRTFM/Metrics.h"
#include "BuildMacros.h"
#include "CallNest.h"
#include "IntrusivePool.h"
#include "Pool.h"
#include "StackRange.h"
#include "TaskArray.h"
#include "Transaction.h"
#include "Utils.h"

#include <atomic>

namespace AutoRTFM
{

// Each thread owns a transaction nest: a base context, child contexts and pools.
// Callers must prevent transactions on different threads from accessing the same
// memory if either transaction writes to it.
//
// The main thread's nest is created by Initialize() and destroyed by Shutdown().
// Other threads create a nest on their first Transact() and destroy it on exit.
class AUTORTFM_INTERNAL FContext final
{
public:
	using FContextPool = TPool<FContext, 2>;
	using FTaskPool = typename TTaskArray<TTask<void()>>::FEntryPool;
	using FTransactionPool = TIntrusivePool<FTransaction, 16>;

	// Initializes the FContext global state and the calling thread's nest.
	// Must be called once for the lifetime of the application, before making
	// any other FContext calls.
	static void Initialize();

	// Shuts down the calling thread's nest and the FContext global state.
	// Must be called once for the lifetime of the application, after
	// Initialize(). Once called, no other FContext calls can be made.
	static void Shutdown();

	// Returns true between Initialize() and Shutdown().
	static bool IsInitialized();

	// Returns the calling thread's nest ID, or 0 if it has no nest.
	static uint32_t GetCurrentThreadNestId();

	// Counts transactions run uninstrumented after their thread's nest was destroyed.
	static uint32_t GetNumTransactionsAfterThreadNestDestroyed();
	static void ResetNumTransactionsAfterThreadNestDestroyed();

	// Returns the calling thread's active context, or nullptr if it has no nest.
	static FContext* Get();

	// Returns the calling thread's active context, creating its nest if needed.
	// Returns nullptr after nest teardown.
	static FContext* GetOrCreate();

	// Destroys the calling thread's nest at thread exit, if it still exists.
	static void DestroyThreadStateOnThreadExit();

	// This is public API
	ETransactionResult Transact(void (*UninstrumentedFunction)(void*), void (*InstrumentedFunction)(void*), void* Arg);

	ETransactionStatus CallClosedNest(void (*ClosedFunction)(void* Arg), void* Arg);

	// Set the stack start to be used for new unscoped transactions, and return
	// the previous boundary. See AutoRTFM::ForTheRuntime::WithScopedTransactionStack.
	void* PushStackStart(void* TransactionStackStart);

	// Restores the stack start returned by the matching PushStackStart().
	void PopStackStart(void* Previous);

	// Begins an unscoped transaction.
	// It is common for a transaction to be started and then immediately aborted
	// without actually being used. As a performance optimization,
	// StartTransaction() increments NumDeferredTransactions, which represents
	// the number of "deferred" transactions at the top of the transaction
	// stack. Deferred transactions will be lazily backed by an FTransaction on
	// the first call to MaterializeDeferredTransactions() or
	// GetCurrentTransaction().
	void StartTransaction();

	// Ends a scoped or unscoped transaction, undoing all writes recorded by the
	// transaction and calling all registered on-abort handlers.
	// If the current transaction is materialized, then the FTransaction is
	// popped from the transaction stack, otherwise NumDeferredTransactions is
	// decremented.
	void AbortTransaction(ETransactionStatus Reason);

	// Convenience function for calling AbortTransaction() followed by Throw().
	void AbortTransactionAndThrow(ETransactionStatus Reason);

	// Ends a scoped or unscoped transaction, calling all registered on-commit
	// handlers.
	// If the current transaction is materialized, then the FTransaction is
	// popped from the transaction stack, otherwise NumDeferredTransactions is
	// decremented.
	void CommitTransaction();

	// Throws if the current (most-nested) FCallNest has a status that is not
	// ETransactionStatus::Executing.
	void MaybeThrow();

	// Record that a write is about to occur at the given LogicalAddress of Size bytes.
	void RecordWrite(void* LogicalAddress, size_t Size);
	template <unsigned SIZE>
	void RecordWrite(void* LogicalAddress);
	template <unsigned SIZE>
	void RecordWriteSlow(void* LogicalAddress);

	void DidAllocate(void* LogicalAddress, size_t Size);
	void DidFree(void* LogicalAddress);

	inline void DeferUntilComplete(TTask<void()>&& Callback);
	inline void DeferUntilRetry(TTask<void()>&& Callback);

	// The number of deferred transactions that have yet to be materialized into
	// a FTransaction.
	inline uint64_t GetNumDeferredTransactions() const
	{
		return NumDeferredTransactions;
	}

	// Returns true if the current (most-nested) transaction is deferred.
	// For more information about deferred transactions, see StartTransaction()
	// and AbortTransaction().
	inline bool MustMaterializeDeferredTransactions() const
	{
		return (AUTORTFM_UNLIKELY(0 < GetNumDeferredTransactions()));
	}

	// Returns the current (most-nested) transaction, materializing the
	// transaction stack if one or more transactions are deferred.
	// For more information about deferred transactions, see StartTransaction()
	// and AbortTransaction().
	inline FTransaction* GetCurrentTransaction()
	{
		if (MustMaterializeDeferredTransactions())
		{
			MaterializeDeferredTransactions();
		}
		return CurrentMaterializedTransaction;
	}

	// Returns the most-nested materialized transaction.
	// For more information about deferred transactions, see StartTransaction()
	// and AbortTransaction().
	inline FTransaction* GetMaterializedTransaction()
	{
		return CurrentMaterializedTransaction;
	}

	AUTORTFM_ENABLE inline EContextStatus GetStatus() const
	{
		return Status;
	}

	AUTORTFM_ENABLE inline bool IsTransactional() const
	{
		return GetStatus() == EContextStatus::OnTrack;
	}

	// Returns true if this thread can safely fall back from a scoped Transact() in its
	// outermost context and the runtime can be disabled. Side-effect-free; the fallback
	// drain barrier is published in FContext::Transact() after unwinding completes.
	bool CanFallback() const;

	// Overrides the fallback quiescence wait timeout in milliseconds (0 restores the default).
	// Returns the previous override value. Used in testing.
	static uint32_t SetFallbackQuiescenceTimeoutMs(uint32_t TimeoutMs);

	inline void EnteringStaticLocalInitializer()
	{
		if (AUTORTFM_LIKELY(GetStatus() == EContextStatus::Idle))
		{
			return;
		}

		if (Status == EContextStatus::OnTrack)
		{
			AUTORTFM_ASSERT(0 == StackLocalInitializerDepth);
			Status = EContextStatus::NonTransactionalScope;
			StackLocalInitializerDepth++;
		}
		else if (Status == EContextStatus::NonTransactionalScope)
		{
			StackLocalInitializerDepth++;
		}
	}

	inline void LeavingStaticLocalInitializer()
	{
		if (AUTORTFM_LIKELY(GetStatus() == EContextStatus::Idle))
		{
			return;
		}

		AUTORTFM_ASSERT(Status != EContextStatus::OnTrack);

		if (Status == EContextStatus::NonTransactionalScope)
		{
			StackLocalInitializerDepth--;

			if (0 == StackLocalInitializerDepth)
			{
				Status = EContextStatus::OnTrack;
			}
		}
	}

	inline FTaskPool& GetTaskPool();

	inline FTransactionPool& GetTransactionPool();

	// Returns this thread's metrics. The reference is cached at nest creation so that
	// updating metrics does not need to access thread-local storage.
	inline FAutoRTFMMetrics& GetMetrics()
	{
		return Metrics;
	}

private:
	struct FAutoCommitOnException;
	struct FPools;
	struct FThreadState;

	// The calling thread's active context. Only accessible within the AutoRTFM
	// module because thread-local variables cannot be exported from a DLL.
	// constinit lets the compiler skip the on-demand TLS initialization guard that each instrumented write reaches through Get().
	static constinit thread_local FContext* Active;

	// The calling thread's nest, or nullptr if it has none.
	static constinit thread_local FThreadState* ThreadState;

	// Returns the stack address limits for the calling thread.
	// This can be expensive, so the result is cached in FThreadState.
	static FStackRange QueryThreadStackRange();

	// Creates the calling thread's nest. Returns nullptr if the thread has
	// already destroyed its nest.
	static FContext* CreateThreadState();

	// Destroys the calling thread's nest, if it has one.
	static void DestroyThreadState();

	friend FContextPool;  // So the pool can call the private ctor / dtor

	FContext();
	FContext(const FContext&) = delete;
	~FContext();

	// Creates a new FContext making it active.
	static FContext& PushContext();

	// Destructs the current context, making the parent context active.
	static void PopContext();

	// Runs Fn with a temporary, new FContext.
	template <typename F>
	static auto WithNewContext(F&& Fn)
	{
		FContext& Context = PushContext();
		auto Result = Fn(Context);
		PopContext();
		return Result;
	}

	void MaterializeDeferredTransactions();

	ETransactionResult TransactImpl(
		void (*UninstrumentedFunction)(void*), void (*InstrumentedFunction)(void*), void* Arg, bool* bOutFallback = nullptr);

	// Pushes / pops a call nest that lives in the stack frame of its caller.
	void PushCallNest(FCallNest& Nest);
	void PopCallNest(FCallNest& Expected);

	FTransaction* PushTransaction(FStackRange);
	void PopTransaction();

	[[noreturn]] void Throw();

	void EndScopedTransaction();
	void CallCompletionTasks();

	// Set the status of all the call nests with the given transaction status.
	void SetCallNestTransactionCascadingStatus(ETransactionStatus Status);

	// Set the status of all the call nests associated with the transaction with
	// the given transaction status.
	void SetCallNestTransactionNonCascadingStatus(ETransactionStatus Status);

	void Reset();

	FContext* const Parent;
	FPools& Pools;
	FAutoRTFMMetrics& Metrics;
	const FStackRange ThreadStackRange;

	// The stack start used for new unscoped transactions.
	// Set by WithScopedTransactionStack for all calls to StartTransaction within its scope.
	void* CurrentStackStart = nullptr;

	// We defer allocating FTransactions at the top of the transaction stack.
	// This allows us to make starting a transaction in the open a load, some math, and a store.
	uint64_t NumDeferredTransactions{0};
	FTransaction* CurrentMaterializedTransaction{nullptr};
	FCallNest* CurrentNest{nullptr};

	FStackRange Stack;
	EContextStatus Status{EContextStatus::Idle};
	uint32_t StackLocalInitializerDepth = 0;

	TTaskArray<TTask<void()>> CompletionTasks;
	TTaskArray<TTask<void()>> RetryTasks;
};

struct FContext::FPools
{
	FContextPool Context;
	FTaskPool Task;
	FTransactionPool Transaction;
};

}  // namespace AutoRTFM

#endif  // UE_AUTORTFM
