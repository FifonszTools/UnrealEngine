// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/ProcessingQueue.h"
#include "Algo/BinarySearch.h"
#include "Algo/Compare.h"
#include "Containers/BitArray.h"
#include "HAL/IConsoleManager.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/Processor.h"
#include "Mass/TypeManager.h"
#include "Mass/CommandBuffer.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ProcessingContext.h"
#include "Logging/MessageLog.h"
#include "MassArchetypeData.h"
#include "Misc/ScopeLock.h"
#include "Mass/EntityQuery.h"
#include "MassLogging.h"
#include "Tasks/Task.h"
#include "MassProcessingThreadMark.h"

#define LOCTEXT_NAMESPACE "MassProcessingQueue"

#define MASS_PROCESSING_QUEUE_LOGGING 0
#define REUSE_CHUNK_QUEUE_ENTRIES 1

namespace UE::Mass::Tweakables
{
	// Defined in MassProcessingQueueTypes.cpp; startup-only (ECVF_ReadOnly).
	extern bool bForceInlineProcessorExecution;

	// Defined in ProcessingQueueTypes.cpp
	extern bool bRunnerHelpsWhenStalled;
	extern float StallHelpDelayMs;

	// These change how the async runner treats main thread critical path processors
	bool bCriticalPathHighPriority = true;
	bool bCriticalPathMainThreadOnly = false;

	FAutoConsoleVariableRef ProcessingQueueCVars[] = {
		{TEXT("mass.ProcessingQueue.CriticalPathHighPriority"), bCriticalPathHighPriority,
			TEXT("When true, main-thread critical-path processors that run async are run at high priority.")},
		{TEXT("mass.ProcessingQueue.CriticalPathMainThreadOnly"), bCriticalPathMainThreadOnly,
			TEXT("When true, main-thread critical-path processors only run on the main thread even if they could run async. ")},
	};
}

#if MASS_CONCURRENCY_STATS
#include "ProfilingDebugging/CountersTrace.h"

static std::atomic<int32> GActiveMassProcessorCount{0};
static std::atomic<int32> GGlobalMassConcurrencyHWM{0};

TRACE_DECLARE_ATOMIC_INT_COUNTER(MassProcessing_ActiveProcessors,  TEXT("Mass Active Processors"));
TRACE_DECLARE_ATOMIC_INT_COUNTER(MassProcessing_ExecutionHWM,      TEXT("Mass Execution Concurrency HWM"));
TRACE_DECLARE_ATOMIC_INT_COUNTER(MassProcessing_GlobalHWM,         TEXT("Mass Global Concurrency HWM"));
#endif

namespace UE::Mass
{
	namespace Private
	{
		/** The queue whose Run the current thread is executing, if any. */
		static thread_local const FProcessingQueue* GQueueRunOnThisThread = nullptr;
	}

	//----------------------------------------------------------------------//
	//  FProcessingQueueAsyncCleanup
	//----------------------------------------------------------------------//
	// Deliberately carries no FProcessingThreadScope: this state spans from the dispatching thread to the game-thread
	// cleanup task, while thread marks are strictly stack-scoped to their creating thread. The threads that execute
	// the window's work get marked where that work actually runs instead.
	struct FProcessingQueueAsyncCleanup
	{
		FProcessingQueueAsyncCleanup(FMassExecutionContext&& InExecutionContext,
			FMassEntityManager& InEntityManager,
			TFunction<void()> InOnDoneNotification,
			TFunction<void()> InOnPreCommandFlushNotification)
			: ExecutionContext(MoveTemp(InExecutionContext))
			, OnDoneNotification(MoveTemp(InOnDoneNotification))
			, OnPreCommandFlushNotification(MoveTemp(InOnPreCommandFlushNotification))
			, ProcessingScope(InEntityManager.NewProcessingScope())
		{}

		FMassExecutionContext ExecutionContext;
		TFunction<void()> OnDoneNotification;
		TFunction<void()> OnPreCommandFlushNotification;
		FMassEntityManager::FScopedProcessing ProcessingScope;
	};

	//----------------------------------------------------------------------//
	//  FProcessingQueue
	//----------------------------------------------------------------------//
	void FProcessingQueue::AddProcessor(TNotNull<UMassProcessor*> InProcessor)
	{
		Processors.AppendProcessor(*InProcessor);
		bProcessorListDirty = true;
	}

	void FProcessingQueue::AddProcessors(FMassRuntimePipeline& InPipeline)
	{
		Processors.AppendProcessors(InPipeline.GetMutableProcessors());
		bProcessorListDirty = true;
	}

	void FProcessingQueue::AddProcessors(TConstArrayView<UMassProcessor*> InProcessors)
	{
		for (UMassProcessor* Proc : InProcessors)
		{
			Processors.AppendProcessor(*Proc);
		}
		bProcessorListDirty = true;
	}

	void FProcessingQueue::SetProcessors(TConstArrayView<UMassProcessor*> InProcessors)
	{
		if (!bProcessorListDirty && Algo::Compare(Processors.GetProcessorsView(), InProcessors))
		{
			return;
		}

		Processors.Reset();
		AddProcessors(InProcessors);
		InitQueue();
	}

	void FProcessingQueue::Execute(FProcessingContext&& ProcessingContext, ENamedThreads::Type CurrentThread
		, const TFunction<void()>& OnDoneNotification, const TFunction<void()>& OnPreCommandFlushNotification)
	{
		Execute_GetEventRef(MoveTemp(ProcessingContext), CurrentThread, EBlockMainThread::Yes, OnDoneNotification, OnPreCommandFlushNotification);
	}

	namespace Private
	{
		/**
		 * The event a run-to-completion execution returns: valid, so callers keep the "work requested" path, and already complete,
		 * so anything chained onto it resolves the moment the call returns. A no-op task dispatched to a worker would also be valid,
		 * but it completes only once a worker wakes and runs it - long enough for a same-frame waiter to observe an unresolved event.
		 */
		FGraphEventRef MakeCompletedEvent()
		{
			FGraphEventRef CompletedEvent = FGraphEvent::CreateGraphEvent();
			CompletedEvent->DispatchSubsequents();
			return CompletedEvent;
		}
	}

	FGraphEventRef FProcessingQueue::Execute_GetEventRef(FProcessingContext&& ProcessingContext, ENamedThreads::Type CurrentThread, EBlockMainThread BlockMainThread
		, TFunction<void()> OnDoneNotification, TFunction<void()> OnPreCommandFlushNotification)
	{
		MainThreadBlocking = BlockMainThread;
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("Mass FProcessingQueue::Execute");

		if (bProcessorListDirty)
		{
			InitQueue();
		}

		FMassExecutionContext ExecutionContext = MoveTemp(ProcessingContext).GetExecutionContext();

		MainThreadProcessorCount = 0;
		MainThreadCriticalProcessorCount = 0;
		RemainingProcessorIndices.Reset();
		RemainingMainThreadProcessorIndices.Reset();
		RemainingMainThreadCriticalProcessorIndices.Reset();

		int32 QueueIndex = 0;
#if MASS_DO_PARALLEL
		// the inline runner claims list by list, so only a single list makes it claim in CommandMergeRank order
		const bool bSingleList = MainThreadBlocking == EBlockMainThread::Yes && bRunInline;
#endif

		for (FQueuedProcessor& QueuedProcessor : ProcessorQueue)
		{
			QueuedProcessor.PrepareForExecute();
#if MASS_DO_PARALLEL
			// the counts stay per flag whichever list holds the index: MarkClaimed decrements them per flag
			if (QueuedProcessor.bRequiresGameThread)
			{
				MainThreadProcessorCount++;
				RemainingMainThreadProcessorIndices.Add(QueueIndex++);
			}
			else if (QueuedProcessor.bIsMainThreadCritical)
			{
				MainThreadCriticalProcessorCount++;
				(bSingleList ? RemainingMainThreadProcessorIndices : RemainingMainThreadCriticalProcessorIndices).Add(QueueIndex++);
			}
			else
			{
				(bSingleList ? RemainingMainThreadProcessorIndices : RemainingProcessorIndices).Add(QueueIndex++);
			}
#else
			MainThreadProcessorCount++;
			RemainingMainThreadProcessorIndices.Add(QueueIndex++);
#endif
		}

		PendingMainThreadProcessorCount.store(MainThreadProcessorCount);
		PendingMainThreadCriticalProcessorCount.store(MainThreadCriticalProcessorCount);
		PendingProcessorCount.store(ProcessorQueue.Num());
		CompletedProcessorCount.store(0);
#if MASS_CONCURRENCY_STATS
		ActiveProcessorCount.store(0, std::memory_order_relaxed);
		ExecutionConcurrencyHWM.store(0, std::memory_order_relaxed);
#endif

#if MASS_DO_PARALLEL
		FMassEntityManager& EntityManager = ExecutionContext.GetEntityManagerChecked();
		if (MainThreadBlocking == EBlockMainThread::Yes && bRunInline)
		{
			// The caller is blocked anyway and nothing else executes the queue, so this thread runs every processor.
			RunInline(ExecutionContext);
			FinalizeAsyncCleanup(ExecutionContext, OnDoneNotification, OnPreCommandFlushNotification);
			return Private::MakeCompletedEvent();
		}
		if (MainThreadBlocking == EBlockMainThread::Yes)
		{
			{
				FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager.NewProcessingScope();
				const UE::Mass::FProcessingThreadScope ProcessingThreadMark(EntityManager);

				UE::Tasks::FTask QueueRunner = UE::Tasks::Launch(TEXT("MassProcessingQueue Runner Task"),
					[this, &ExecutionContext]()
					{
						TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("MassProcessingQueue Async Runner Task");
						Run(ExecutionContext);
					},
					LowLevelTasks::ETaskPriority::Normal);

				if (MainThreadProcessorCount > 0)
				{
					UE::Tasks::FTask MainThreadRunner = UE::Tasks::Launch(TEXT("Mass Main Thread Processing Task"),
						[this, &ExecutionContext]()
						{
							TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("MassProcessingQueue Main-Thread Runner Task");
							RunMainThread(ExecutionContext);
						},
						UE::Tasks::ETaskPriority::Normal,
						UE::Tasks::EExtendedTaskPriority::Inline);

					MainThreadRunner.Wait();
				}

				QueueRunner.Wait();

				check(CompletedProcessorCount.load() == ProcessorQueue.Num());
			}

			FinalizeAsyncCleanup(ExecutionContext, OnDoneNotification, OnPreCommandFlushNotification);
			return Private::MakeCompletedEvent();
		}
		else
		{
			TSharedPtr<FProcessingQueueAsyncCleanup> State = MakeShared<FProcessingQueueAsyncCleanup>(
				MoveTemp(ExecutionContext), EntityManager,
				MoveTemp(OnDoneNotification), MoveTemp(OnPreCommandFlushNotification));

			FMassExecutionContext* StateExecutionContextPtr = &State->ExecutionContext;

			UE::Tasks::FTask RunnerTask = UE::Tasks::Launch(UE_SOURCE_LOCATION,
				[this, StateExecutionContextPtr]()
				{
					TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("MassProcessingQueue Async Runner Task");
					Run(*StateExecutionContextPtr);
				});

			if (MainThreadProcessorCount > 0)
			{
				UE::Tasks::FTask MainThreadRunner = UE::Tasks::Launch(TEXT("Mass Main Thread Processing Task"),
					[this, StateExecutionContextPtr]()
					{
						TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("MassProcessingQueue Main-Thread Runner Task");
						RunMainThread(*StateExecutionContextPtr);
					},
					UE::Tasks::ETaskPriority::Normal,
					UE::Tasks::EExtendedTaskPriority::Inline);

				MainThreadRunner.Wait();
			}

			// GT cleanup task, prereq'd on the async runner.
			UE::Tasks::FTask CleanupTask = UE::Tasks::Launch(UE_SOURCE_LOCATION,
				[this, OwnedState = MoveTemp(State)]() mutable
				{
					TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("MassProcessingQueue GT Cleanup");
					// this task is dispatched rather than run inline, so it lands outside whatever scope Execute_GetEventRef's caller held open
					SCOPE_CYCLE_COUNTER(STAT_Mass_Total);

					checkf(CompletedProcessorCount.load() == ProcessorQueue.Num(),
						TEXT("Mass processing queue runners returned with %d of %d processors completed - a processor was lost, never dispatched, or finished without reporting"),
						CompletedProcessorCount.load(), ProcessorQueue.Num());

					FMassExecutionContext LocalExecutionContext = MoveTemp(OwnedState->ExecutionContext);
					TFunction<void()> LocalOnDoneNotification = MoveTemp(OwnedState->OnDoneNotification);
					TFunction<void()> LocalOnPreCommandFlushNotification = MoveTemp(OwnedState->OnPreCommandFlushNotification);

					OwnedState.Reset();

					FinalizeAsyncCleanup(LocalExecutionContext, LocalOnDoneNotification, LocalOnPreCommandFlushNotification);
				},
				UE::Tasks::Prerequisites(RunnerTask),
				UE::Tasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);

			return UE::Tasks::Private::AsGraphEvent(CleanupTask);
		}
#else
		RunInline(ExecutionContext);
		FinalizeAsyncCleanup(ExecutionContext, OnDoneNotification, OnPreCommandFlushNotification);
		return Private::MakeCompletedEvent();
#endif
	}

	void FProcessingQueue::RunInline(FMassExecutionContext& ExecutionContext)
	{
		FMassEntityManager& EntityManager = ExecutionContext.GetEntityManagerChecked();
		FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager.NewProcessingScope();
		const UE::Mass::FProcessingThreadScope ProcessingThreadMark(EntityManager);
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("MassProcessingQueue Inline Runner");
		RunMainThread(ExecutionContext);
		checkf(CompletedProcessorCount.load() == ProcessorQueue.Num(),
			TEXT("Mass processing queue inline runner returned with %d of %d processors completed - a processor was lost, never dispatched, or finished without reporting"),
			CompletedProcessorCount.load(), ProcessorQueue.Num());
	}

	void FProcessingQueue::FinalizeAsyncCleanup(FMassExecutionContext& ExecutionContext,
		const TFunction<void()>& OnDoneNotification,
		const TFunction<void()>& OnPreCommandFlushNotification)
	{
		FMassEntityManager& EntityManager = ExecutionContext.GetEntityManagerChecked();

		// There is a very small chance that the entity manager bookkeeping for the ProcessingScope
		// count hasn't settled by the time we get here.
		while (EntityManager.IsProcessing())
		{
			FPlatformProcess::YieldCycles(1);
		}

		//@todo: Command buffers need to be merged to sort them, but it would probably be faster to
		//	 sort them in place and process the commands directly. This would need a multi-container
		//	 sort method.
		if (&ExecutionContext.Defer() != &EntityManager.Defer())
		{
			ExecutionContext.Defer().MoveAppend(EntityManager.Defer());
		}

		// merges the workers' accumulated commands and recycles the emptied buffers for the next run
		CommandBufferPool.DrainTo(ExecutionContext.Defer());

		// this needs to happen after the ProcessingScope is destroyed:
		if (OnPreCommandFlushNotification)
		{
			// this will unlock observers so they execute when commands are flushed:
			OnPreCommandFlushNotification();
		}

		ExecutionContext.SetFlushDeferredCommands(true);
		ExecutionContext.FlushDeferred();

		if (OnDoneNotification)
		{
			OnDoneNotification();
		}
	}

	void FProcessingQueue::Reserve(int32 RequestorIndex)
	{
		FChangeListener Listener(QueueChangeTracker);

		for (;;)
		{
			if (TryReserve(RequestorIndex))
			{
				return;
			}
			Listener.WaitForChange();
		}
	}

	bool FProcessingQueue::TryReserve(int32 RequestorIndex)
	{
		return ActiveContentionTracker.TryActivate(RequestorIndex);
	}

	bool FProcessingQueue::ReleaseAndTryReserve(int32 IndexToRelease, int32 IndexToReserve)
	{
		// Releasing a contention slot can unblock another worker's TryReserve. WaitForChange has no
		// timeout and may be parked, so a waiter only retries if the release bumps the change tracker.
		FChangeScope ReleaseScope(QueueChangeTracker);
		ActiveContentionTracker.Deactivate(IndexToRelease);
		return TryReserve(IndexToReserve);
	}

	void FProcessingQueue::ReleaseAndReserve(int32 IndexToRelease, int32 IndexToReserve)
	{
		if (ReleaseAndTryReserve(IndexToRelease, IndexToReserve))
		{
			return;
		}
		Reserve(IndexToReserve);
	}

	void FProcessingQueue::Release(int32 RequestorIndex)
	{
		// Bump the change tracker for the same reason as ReleaseAndTryReserve.
		FChangeScope ReleaseScope(QueueChangeTracker);
		ActiveContentionTracker.Deactivate(RequestorIndex);
	}

	bool FProcessingQueue::ContendsWithLaunchedUnacquired(const int32 ContentionIndex)
	{
		checkSlow(Private::GQueueRunOnThisThread == this);

		bool bContends = false;
		for (int32 LaunchedIndex = LaunchedUnacquiredProcessorIndices.Num() - 1; LaunchedIndex >= 0 && !bContends; --LaunchedIndex)
		{
			const FQueuedProcessor& Launched = ProcessorQueue[LaunchedUnacquiredProcessorIndices[LaunchedIndex]];
			if (!Launched.bTaskAwaitsContentionIndex.load(std::memory_order_acquire))
			{
				// its task took the index, which ActiveContentionTracker answers for from here on, or returned the claim
				LaunchedUnacquiredProcessorIndices.RemoveAtSwap(LaunchedIndex, EAllowShrinking::No);
			}
			else
			{
				bContends = ContentionMatrix.Test(ContentionIndex, Launched.ContentionIndex);
			}
		}
		return bContends;
	}

	void FProcessingQueue::WaitForChangeOrHelp(FChangeListener& Listener)
	{
		checkSlow(Private::GQueueRunOnThisThread == this);

		bool bChangedOrHelped = false;
		while (!bChangedOrHelped)
		{
			if (!UE::Mass::Tweakables::bRunnerHelpsWhenStalled || NextLaunchedProcessorTaskToHelp >= LaunchedProcessorTasks.Num())
			{
				Listener.WaitForChange();
				bChangedOrHelped = true;
			}
			else if (Listener.WaitForChange(FMonotonicTimeSpan::FromMilliseconds(UE::Mass::Tweakables::StallHelpDelayMs)))
			{
				bChangedOrHelped = true;
			}
			else
			{
				bChangedOrHelped = HelpUnstartedProcessorTask();
			}
		}
	}

	bool FProcessingQueue::HelpUnstartedProcessorTask()
	{
		checkSlow(Private::GQueueRunOnThisThread == this);

		bool bExecuted = false;
		while (!bExecuted && NextLaunchedProcessorTaskToHelp < LaunchedProcessorTasks.Num())
		{
			UE::Tasks::FTask& Task = LaunchedProcessorTasks[NextLaunchedProcessorTaskToHelp++];
			bExecuted = !Task.IsCompleted() && Task.TryRetractAndExecute();
		}
		return bExecuted;
	}

	void FProcessingQueue::NoteProcessorActive()
	{
#if MASS_CONCURRENCY_STATS
		const int32 QueueActive = ++ActiveProcessorCount;
		const int32 GlobalActive = ++GActiveMassProcessorCount;
		TRACE_COUNTER_SET(MassProcessing_ActiveProcessors, GlobalActive);

		{
			int32 Prev = ExecutionConcurrencyHWM.load(std::memory_order_relaxed);
			while (QueueActive > Prev && !ExecutionConcurrencyHWM.compare_exchange_weak(Prev, QueueActive, std::memory_order_relaxed)) {}
		}
		TRACE_COUNTER_SET(MassProcessing_ExecutionHWM, ExecutionConcurrencyHWM.load(std::memory_order_relaxed));

		{
			int32 Prev = GGlobalMassConcurrencyHWM.load(std::memory_order_relaxed);
			while (QueueActive > Prev && !GGlobalMassConcurrencyHWM.compare_exchange_weak(Prev, QueueActive, std::memory_order_relaxed)) {}
		}
		TRACE_COUNTER_SET(MassProcessing_GlobalHWM, GGlobalMassConcurrencyHWM.load(std::memory_order_relaxed));
#endif
	}

	void FProcessingQueue::MarkClaimed(FQueuedProcessor& QueuedProcessor, TArray<int32>& InOutRemainingIndices, const int32 RemainingIndex)
	{
		FChangeScope QueueChange(QueueChangeTracker);

		// Relaxed: claims from one list are serialized (the main-thread list has a single claimer, the shared lists
		// take SharedIndicesCriticalSection), and the index leaves the list below, so no other runner loads it again
		// unless ReturnTaskClaim puts it back, which takes the same lock.
		QueuedProcessor.State.store(FQueuedProcessor::EState::Running, std::memory_order_relaxed);

		--PendingProcessorCount;
		if (QueuedProcessor.bRequiresGameThread)
		{
			--PendingMainThreadProcessorCount;
		}
		else if (QueuedProcessor.bIsMainThreadCritical)
		{
			--PendingMainThreadCriticalProcessorCount;
		}
		// keeps the list in index order: a runner that holds the whole queue in this list and finishes each processor before its next claim
		// then claims the lowest-index Ready entry, which is the CommandMergeRank order
		InOutRemainingIndices.RemoveAt(RemainingIndex, EAllowShrinking::No);
	}

	FQueuedProcessor* FProcessingQueue::GetNextReadyProcessor(TArray<int32>& InOutRemainingIndices)
	{
		for (int32 RemainingIndex = 0; RemainingIndex < InOutRemainingIndices.Num(); ++RemainingIndex)
		{
			FQueuedProcessor& QueuedProcessor = ProcessorQueue[InOutRemainingIndices[RemainingIndex]];
			// Pairs with the release store of Ready in ProcessorFinished, which can run on any thread.
			if (QueuedProcessor.State.load(std::memory_order_acquire) == FQueuedProcessor::EState::Ready
				&& ActiveContentionTracker.TryActivate(QueuedProcessor.ContentionIndex))
			{
				MarkClaimed(QueuedProcessor, InOutRemainingIndices, RemainingIndex);
				NoteProcessorActive();
				return &QueuedProcessor;
			}
		}
		return nullptr;
	}

	FQueuedProcessor* FProcessingQueue::GetNextReadySharedProcessor(TArray<int32>& InOutRemainingIndices)
	{
		// The critical-path and async lists are claimed from by both runners, so the scan-and-remove has to be
		// serialized. The lock nests outside FActiveContentionTracker's, never the other way around, and nothing
		// under it blocks: TryActivate either succeeds or reports contention immediately.
		FScopeLock Lock(&SharedIndicesCriticalSection);
		return GetNextReadyProcessor(InOutRemainingIndices);
	}

	FQueuedProcessor* FProcessingQueue::GetNextReadySharedProcessorForTask(TArray<int32>& InOutRemainingIndices)
	{
		checkSlow(Private::GQueueRunOnThisThread == this);

		FScopeLock Lock(&SharedIndicesCriticalSection);
		FQueuedProcessor* Claimed = nullptr;
		for (int32 RemainingIndex = 0; Claimed == nullptr && RemainingIndex < InOutRemainingIndices.Num(); ++RemainingIndex)
		{
			FQueuedProcessor& QueuedProcessor = ProcessorQueue[InOutRemainingIndices[RemainingIndex]];
			// the two contention checks in this order: a launched processor that takes its index in between has left the first check's list
			// and is active by the time of the second; none returns its claim in between, which takes the lock held here
			if (QueuedProcessor.State.load(std::memory_order_acquire) == FQueuedProcessor::EState::Ready
				&& !ContendsWithLaunchedUnacquired(QueuedProcessor.ContentionIndex)
				&& !ActiveContentionTracker.HasAnyActiveContention(QueuedProcessor.ContentionIndex))
			{
				MarkClaimed(QueuedProcessor, InOutRemainingIndices, RemainingIndex);
				Claimed = &QueuedProcessor;
			}
		}
		return Claimed;
	}

	void FProcessingQueue::ReturnTaskClaim(FQueuedProcessor& QueuedProcessor)
	{
		// ends after the lock is released: the runners it wakes take the lock to claim
		FChangeScope QueueChange(QueueChangeTracker);
		FScopeLock Lock(&SharedIndicesCriticalSection);

		checkSlow(!QueuedProcessor.bRequiresGameThread);
		TArray<int32>& RemainingIndices = QueuedProcessor.bIsMainThreadCritical
			? RemainingMainThreadCriticalProcessorIndices
			: RemainingProcessorIndices;
		const int32 ProcessorIndex = GetProcessorIndex(QueuedProcessor);
		RemainingIndices.Insert(ProcessorIndex, Algo::LowerBound(RemainingIndices, ProcessorIndex));

		++PendingProcessorCount;
		if (QueuedProcessor.bIsMainThreadCritical)
		{
			++PendingMainThreadCriticalProcessorCount;
		}
#if WITH_MASSENTITY_DEBUG
		DebugNumTaskClaimsReturned.fetch_add(1, std::memory_order_relaxed);
#endif // WITH_MASSENTITY_DEBUG
		QueuedProcessor.bTaskAwaitsContentionIndex.store(false, std::memory_order_release);
		QueuedProcessor.State.store(FQueuedProcessor::EState::Ready, std::memory_order_release);
	}

	void FProcessingQueue::ProcessorFinished(FQueuedProcessor& CompletedProcessor)
	{
		FChangeScope QueueChange(QueueChangeTracker);

		++CompletedProcessorCount;
#if MASS_CONCURRENCY_STATS
		--ActiveProcessorCount;
		const int32 GlobalActive = --GActiveMassProcessorCount;
		TRACE_COUNTER_SET(MassProcessing_ActiveProcessors, GlobalActive);
#endif
		CompletedProcessor.State.store(FQueuedProcessor::EState::Completed, std::memory_order_relaxed);

		if (CompletedProcessor.DependentProcessorIndices.Num() > 0)
		{
			for (int32 DependentProcessorIndex : CompletedProcessor.DependentProcessorIndices)
			{
				FQueuedProcessor& DependentProcessor = ProcessorQueue[DependentProcessorIndex];
				// The acq_rel decrement chains every other dependency's completion into this thread, so the release
				// store below publishes all of them to the runner that claims the dependent.
				if (DependentProcessor.RemainingDependencyCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
				{
					check(DependentProcessor.State.load(std::memory_order_relaxed) == FQueuedProcessor::EState::WaitingForDependencies);
					DependentProcessor.State.store(FQueuedProcessor::EState::Ready, std::memory_order_release);
				}
			}
		}
		ActiveContentionTracker.Deactivate(CompletedProcessor.ContentionIndex);
	}

	void FProcessingQueue::MakeProcessorWorker(FMassExecutionContext& ExecutionContext, FQueuedProcessor* AssignedProcessor, bool bInLine)
	{
		if (bInLine)
		{
			if (AssignedProcessor)
			{
				FProcessorWorker ProcessorWorker(*this, ExecutionContext, true);
				ProcessorWorker.AssignProcessor(AssignedProcessor);
				ProcessorWorker.ExecuteProcessor();
			}
		}
		else
		{
			checkSlow(Private::GQueueRunOnThisThread == this);

			const LowLevelTasks::ETaskPriority Priority = AssignedProcessor && AssignedProcessor->bIsMainThreadCritical
				&& UE::Mass::Tweakables::bCriticalPathHighPriority
				? LowLevelTasks::ETaskPriority::High
				: LowLevelTasks::ETaskPriority::Normal;

			if (AssignedProcessor)
			{
				AssignedProcessor->bTaskAwaitsContentionIndex.store(true, std::memory_order_relaxed);
				LaunchedUnacquiredProcessorIndices.Add(GetProcessorIndex(*AssignedProcessor));
			}

			auto WorkerBody = [this, &ExecutionContext, AssignedProcessor]()
				{
					TRACE_CPUPROFILER_EVENT_SCOPE_TEXT("Mass Processor Worker Task");
					if (AssignedProcessor)
					{
#if WITH_MASSENTITY_DEBUG
						if (DebugOnTaskAboutToReserve)
						{
							DebugOnTaskAboutToReserve(*AssignedProcessor->Processor);
						}
#endif // WITH_MASSENTITY_DEBUG
						// one try: a contender that took its index after the claim would keep a waiting task's thread for as long as it runs.
						// Such a contender is a processor the main-thread runner claimed, one back from its queries,
						// or one that entered a query whose ChunkGlobalContentionIndex excludes this processor
						if (!TryReserve(AssignedProcessor->ContentionIndex))
						{
							ReturnTaskClaim(*AssignedProcessor);
							return;
						}
						// before FProcessorWorker::ExecuteProcessor, whose every path releases the index through ProcessorFinished
						AssignedProcessor->bTaskAwaitsContentionIndex.store(false, std::memory_order_release);
						NoteProcessorActive();

						FProcessorWorker ProcessorWorker(*this, ExecutionContext);
						ProcessorWorker.AssignProcessor(AssignedProcessor);
						ProcessorWorker.ExecuteProcessor();
					}
				};
#if WITH_MASSENTITY_DEBUG
			// before the launch, so that a thread that sees the task run sees it counted
			DebugNumProcessorTasksLaunched.store(LaunchedProcessorTasks.Num() + 1, std::memory_order_relaxed);
#endif // WITH_MASSENTITY_DEBUG
			UE::Tasks::FTask WorkerTask = UE::Tasks::Launch(TEXT("Mass Processor Worker Task"), MoveTemp(WorkerBody), Priority);
			LaunchedProcessorTasks.Add(WorkerTask);

			// Nest the worker under the currently-executing task
			UE::Tasks::AddNested(WorkerTask);
		}
	}

	void FProcessingQueue::MakeChunkWorker(FQueuedChunk* AssignedChunk, bool bInline)
	{
		// ChunkDone releases the chunk's contention colors under its own FChangeScope, and ChunksRemaining is
		// signalled via Task.Wait, so no outer FChangeScope is needed around the dispatch here.
		if (bInline)
		{
			FChunkWorker ChunkWorker(*this, AssignedChunk, bInline);
			if (ChunkWorker.Chunk)
			{
				ChunkWorker.ExecuteChunk(true);
			}
		}
		else
		{
			UE::Tasks::FTask WorkerTask = UE::Tasks::Launch(TEXT("Mass Chunk Worker Task"),
				[this, AssignedChunk]()
				{
					FChunkWorker ChunkWorker(*this, AssignedChunk);
					if (ChunkWorker.Chunk)
					{
						ChunkWorker.ExecuteChunk(false);
					}
				}
				, UE::Tasks::ETaskPriority::Normal);

			// Store the task on the persistent FQueuedProcessor so ProcessChunks can Wait() on it.
			if (AssignedChunk && AssignedChunk->OwningProcessorWorker && AssignedChunk->OwningProcessorWorker->RunningProcessor)
			{
				AssignedChunk->OwningProcessorWorker->RunningProcessor->DispatchedChunkTasks.Add(MoveTemp(WorkerTask));
			}
		}
	}

	TSharedPtr<FMassCommandBuffer> FProcessingQueue::AcquireCommandBuffer()
	{
		// @todo: consider a pool of chunk workers each owning a command buffer, avoiding per-chunk acquisition
		return CommandBufferPool.Acquire();
	}

	void FProcessingQueue::HandOverCommandBuffer(TSharedPtr<FMassCommandBuffer>&& InCommandBuffer, const int32 ProducerSortKey)
	{
		CommandBufferPool.AddToPendingMerge(MoveTemp(InCommandBuffer), ProducerSortKey);
	}

	void FProcessingQueue::RunMainThread(FMassExecutionContext& ExecutionContext)
	{
#if MASS_DO_PARALLEL
		FChangeListener ChangeListener(QueueChangeTracker);
		for (;;)
		{
			// Main-thread processors first: no other runner can take them. In RunInline this list holds the whole queue.
			if (FQueuedProcessor* QueuedProcessor = GetNextReadyProcessor(RemainingMainThreadProcessorIndices))
			{
				MakeProcessorWorker(ExecutionContext, QueuedProcessor, /*bInLine=*/true);
				continue;
			}

			// Nothing main-thread-ready, but whatever is left on the main-thread list is gated on the critical
			// path, so advance that here instead of waiting for a worker to get to it. The critical set is
			// closed under "depends on", so these never wait on a purely-async processor.
			if (FQueuedProcessor* QueuedProcessor = GetNextReadySharedProcessor(RemainingMainThreadCriticalProcessorIndices))
			{
				MakeProcessorWorker(ExecutionContext, QueuedProcessor, /*bInLine=*/true);
				continue;
			}

			// Test the claimed counts, not "nothing came back": both lists can come up empty-handed while their
			// processors are merely contending with something already running elsewhere.
			const bool bMainThreadWorkRemaining = PendingMainThreadProcessorCount.load() > 0
				|| PendingMainThreadCriticalProcessorCount.load() > 0;

			if (!bMainThreadWorkRemaining && MainThreadBlocking == EBlockMainThread::No)
			{
				// Every main-thread processor has run (they're claimed and executed inline right here) and the
				// critical path is exhausted, which is everything the caller waits on. The async runner owns the
				// rest, so return rather than spin.
				return;
			}

			// Either the caller is blocked on the whole queue anyway, or the main thread's own work is
			// contention-stalled. Both cases are better served running an async processor than spinning: the
			// stall clears when the contending processor finishes, and that happens sooner with more throughput.
			if (FQueuedProcessor* QueuedProcessor = GetNextReadySharedProcessor(RemainingProcessorIndices))
			{
				MakeProcessorWorker(ExecutionContext, QueuedProcessor, /*bInLine=*/true);
				continue;
			}

			if (!bMainThreadWorkRemaining && PendingProcessorCount.load() == 0)
			{
				// Blocking, and every processor in the queue is claimed.
				// With the async runner, the ones still executing are waited on by the caller through it,
				// and a task can still return its processor, which the async runner then dispatches.
				// In FProcessingQueue::RunInline nothing is still executing: every claim above runs with bInLine set, so claimed equals completed.
				return;
			}

			// Nothing claimable anywhere - everything left contends with something running. No work to steal,
			// so wait for a completion to change that.
			// FProcessingQueue::RunInline never gets here: nothing else runs there, so no completion would ever end the wait.
			checkf(!(MainThreadBlocking == EBlockMainThread::Yes && bRunInline),
				TEXT("Mass processing queue inline runner found %d unclaimed processors that nothing running can release"),
				PendingProcessorCount.load());
			ChangeListener.WaitForChange();
		}
#else
		// In non-parallel builds every processor is on the main-thread list, so drain it until the queue is empty.
		int32 CountRemaining = 0;
		do
		{
			if (FQueuedProcessor* QueuedProcessor = GetNextReadyProcessor(RemainingMainThreadProcessorIndices))
			{
				MakeProcessorWorker(ExecutionContext, QueuedProcessor, /*bInLine=*/true);
			}
			CountRemaining = PendingProcessorCount.load();
		} while (CountRemaining > 0);
#endif
	}

	void FProcessingQueue::Run(FMassExecutionContext& ExecutionContext)
	{
		// Sampled once so a mid-run toggle can't flip which runner owns the critical path partway through.
		// Leaving the list alone is all it takes: the main-thread runner drains the list itself.
		const bool bClaimCriticalPath = !UE::Mass::Tweakables::bCriticalPathMainThreadOnly;

		// restores the previous queue on exit: task retraction can run this on a thread that is in the middle of another queue's Run
		const TGuardValue<const FProcessingQueue*> RunnerMark(Private::GQueueRunOnThisThread, this);
		LaunchedProcessorTasks.Reset();
		NextLaunchedProcessorTaskToHelp = 0;
		LaunchedUnacquiredProcessorIndices.Reset();
#if WITH_MASSENTITY_DEBUG
		DebugNumProcessorTasksLaunched.store(0, std::memory_order_relaxed);
		DebugNumTaskClaimsReturned.store(0, std::memory_order_relaxed);
#endif // WITH_MASSENTITY_DEBUG

		FChangeListener ChangeListener(QueueChangeTracker);
		for (;;)
		{
			// Dispatch all currently ready processors
			while (PendingProcessorCount.load() > 0)
			{
				// Critical-path processors first: the main thread can't finish until they do, so they gate the
				// whole queue's completion in a way the rest of the async work doesn't.
				FQueuedProcessor* QueuedProcessor = bClaimCriticalPath
					? GetNextReadySharedProcessorForTask(RemainingMainThreadCriticalProcessorIndices)
					: nullptr;
				if (!QueuedProcessor)
				{
					QueuedProcessor = GetNextReadySharedProcessorForTask(RemainingProcessorIndices);
				}
				if (!QueuedProcessor)
				{
					break;
				}
				MakeProcessorWorker(ExecutionContext, QueuedProcessor);
			}

			if (IsComplete())
			{
				break;
			}
			WaitForChangeOrHelp(ChangeListener);
		}

		// releases the task handles, which the queue would otherwise keep until its next Run
		// every processor has finished, so no task is left to help; one can still be returning from its body
		LaunchedProcessorTasks.Reset();
	}

	bool FProcessingQueue::IsComplete() const
	{
		return CompletedProcessorCount.load() == ProcessorQueue.Num();
	}

	int32 FProcessingQueue::ComputeGraphDepthRecursive(int32 ProcessorIndex, TArray<int32>& BestDepth)
	{
		if (BestDepth[ProcessorIndex] != -1)
		{
			return BestDepth[ProcessorIndex];
		}

		int32 MaxChildDepth = 0;

		// Find everyone who depends on THIS processor (ExecuteAfter this)
		for (int32 DependentIndex : ProcessorQueue[ProcessorIndex].DependentProcessorIndices)
		{
			int32 ChildDepth = ComputeGraphDepthRecursive(DependentIndex, BestDepth);
			if (ChildDepth > MaxChildDepth)
			{
				MaxChildDepth = ChildDepth;
			}
		}

		int32 MyDepth = MaxChildDepth + 1; // I am 1 deeper than my deepest dependent
		BestDepth[ProcessorIndex] = MyDepth;
		return MyDepth;
	}

	void FProcessingQueue::InitializeExplicitDependencies()
	{
		// Reset and build base maps
		TMap<FName, TArray<int32>> ClassToIndices; // class name -> processor indices
		TMap<FName, TArray<int32>> GroupToIndices; // group name -> processor indices

		ClassToIndices.Reserve(ProcessorQueue.Num());
		GroupToIndices.Reserve(ProcessorQueue.Num());

		for (int32 ProcessorIndex = 0; ProcessorIndex < ProcessorQueue.Num(); ++ProcessorIndex)
		{
			FQueuedProcessor& QueuedProcessor = ProcessorQueue[ProcessorIndex];
			QueuedProcessor.DependentProcessorIndices.Reset();
			QueuedProcessor.DependencyCount = 0;
			const FName ClassName = QueuedProcessor.Processor->GetClass()->GetFName();
			ClassToIndices.FindOrAdd(ClassName).Add(ProcessorIndex);

			const FName GroupName = QueuedProcessor.Processor->GetExecutionOrder().ExecuteInGroup;
			if (!GroupName.IsNone())
			{
				GroupToIndices.FindOrAdd(GroupName).Add(ProcessorIndex);
			}
		}

		// Helper: add a dependency on From to To meaning "To waits for From"
		auto AddEdge = [this](int32 FromIdx, int32 ToIdx)
			{
				if (FromIdx == INDEX_NONE || ToIdx == INDEX_NONE || FromIdx == ToIdx)
				{
					return;
				}
				FQueuedProcessor& From = ProcessorQueue[FromIdx];
				FQueuedProcessor& To = ProcessorQueue[ToIdx];

				if(!From.DependentProcessorIndices.Contains(ToIdx))
				{
					From.DependentProcessorIndices.Add(ToIdx);
					++To.DependencyCount;
				}
			};

		// Helper: resolve a name to a set of processor indices
		auto GetIndicesForName = [&GroupToIndices, &ClassToIndices](const FName& Name) -> TSet<int32>
			{
				TSet<int32> Indices;

				if (const TArray<int32>* GroupMatches = GroupToIndices.Find(Name))
				{
					for (int32 Idx : *GroupMatches)
					{
						Indices.Add(Idx);
					}
				}
				if (const TArray<int32>* ClassMatches = ClassToIndices.Find(Name))
				{
					for (int32 Idx : *ClassMatches)
					{
						Indices.Add(Idx);
					}
				}
				return Indices;
			};

		for (int32 ProcessorIndex = 0; ProcessorIndex < ProcessorQueue.Num(); ++ProcessorIndex)
		{
			UMassProcessor* const Processor = ProcessorQueue[ProcessorIndex].Processor;

			const FMassProcessorExecutionOrder& Order = Processor->GetExecutionOrder();
			for (const FName& BeforeName : Order.ExecuteBefore)
			{
				const TSet<int32> BeforeIndices = GetIndicesForName(BeforeName);
				for (int32 BeforeIndex : BeforeIndices)
				{
					AddEdge(ProcessorIndex, BeforeIndex);
				}
			}

			for (const FName& AfterName : Order.ExecuteAfter)
			{
				const TSet<int32> AfterIndices = GetIndicesForName(AfterName);
				for (int32 AfterIndex : AfterIndices)
				{
					AddEdge(AfterIndex, ProcessorIndex);
				}
			}
		}
		if (CheckForValidDependencies())
		{
			// @todo: distribute workers favoring higher graph depth
			// Calculate Graph Depth for each processor
			TArray<int32> BestDepth;
			BestDepth.Init(-1, ProcessorQueue.Num());

			for (int32 i = 0; i < ProcessorQueue.Num(); ++i)
			{
				ProcessorQueue[i].GraphDepth = ComputeGraphDepthRecursive(i, BestDepth);
			}
		}
	}

	void FProcessingQueue::IdentifyMainThreadCriticalProcessors()
	{
		// Without MASS_DO_PARALLEL every processor runs on the main thread anyway, so none is singled out as
		// critical and the flag stays false for the whole queue.
		for (FQueuedProcessor& QueuedProcessor : ProcessorQueue)
		{
			QueuedProcessor.bIsMainThreadCritical = false;
		}

#if MASS_DO_PARALLEL
		// A processor that doesn't require the main thread is still on the main thread's critical path when a
		// main-thread processor depends on it, directly or transitively: the main-thread runner can't complete
		// until it does. Walking the dependency edges backwards from every main-thread processor marks exactly
		// that ancestor set, which is closed under "depends on" - an ancestor of a critical processor is an
		// ancestor of the same main-thread processor - so a critical processor never waits on a purely-async
		// one, and the main-thread runner draining this list alone can always make progress.
		const int32 ProcessorCount = ProcessorQueue.Num();

		// DependentProcessorIndices points forwards ("runs after me"), so build the reverse edges once.
		TArray<TArray<int32>> PrerequisiteIndices;
		PrerequisiteIndices.SetNum(ProcessorCount);

		TArray<int32> Stack;
		Stack.Reserve(ProcessorCount);

		int32 ProcessorIndex = 0;
		for (const FQueuedProcessor& QueuedProcessor : ProcessorQueue)
		{
			for (int32 DependentIndex : QueuedProcessor.DependentProcessorIndices)
			{
				PrerequisiteIndices[DependentIndex].Add(ProcessorIndex);
			}

			if (QueuedProcessor.bRequiresGameThread)
			{
				Stack.Add(ProcessorIndex);
			}

			++ProcessorIndex;
		}

		while (Stack.Num() > 0)
		{
			const int32 CurrentIndex = Stack.Pop(EAllowShrinking::No);
			for (int32 PrerequisiteIndex : PrerequisiteIndices[CurrentIndex])
			{
				FQueuedProcessor& Prerequisite = ProcessorQueue[PrerequisiteIndex];
				// Main-thread processors are tracked in their own list and were all seeded above, and an
				// already-marked one has had its own ancestors walked, so neither needs visiting again.
				if (Prerequisite.bRequiresGameThread || Prerequisite.bIsMainThreadCritical)
				{
					continue;
				}
				Prerequisite.bIsMainThreadCritical = true;
				Stack.Add(PrerequisiteIndex);
			}
		}
#endif // MASS_DO_PARALLEL
	}

	bool FProcessingQueue::CheckForValidDependencies()
	{
		const int32 NumProcessors = ProcessorQueue.Num();
		if (NumProcessors == 0)
		{
			return true;
		}

		// a min-heap rather than a FIFO makes the visit order the smallest-index-first topological sort,
		// which matches list order whenever the list already respects the dependency edges
		TArray<int32> ReadyIndices;
		ReadyIndices.Reserve(NumProcessors);
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			ProcessorQueue[ProcessorIndex].PrepareForExecute();
			ProcessorQueue[ProcessorIndex].CommandMergeRank = MAX_int32;
			if (ProcessorQueue[ProcessorIndex].RemainingDependencyCount.load() == 0)
			{
				ReadyIndices.HeapPush(ProcessorIndex);
			}
		}

		int32 Processed = 0;
		while (ReadyIndices.Num() > 0)
		{
			int32 Index = INDEX_NONE;
			ReadyIndices.HeapPop(Index, EAllowShrinking::No);

			FQueuedProcessor& QueuedProcessor = ProcessorQueue[Index];
			QueuedProcessor.CommandMergeRank = Processed++;
			for (int32 DepIndex : QueuedProcessor.DependentProcessorIndices)
			{
				FQueuedProcessor& Dep = ProcessorQueue[DepIndex];
				int32 NewCount = --Dep.RemainingDependencyCount;
				if (NewCount == 0)
				{
					ReadyIndices.HeapPush(DepIndex);
				}
			}
		}

		checkf(Processed == NumProcessors, TEXT("Explicit dependency cycle detected."));
		return Processed == NumProcessors;
	}

	void FProcessingQueue::InitQueue()
	{
		bProcessorListDirty = false;
		const int32 ProcessorCount = Processors.Num();
		// todo: sort processors
		int32 GlobalContendersCount = 0;
		int32 DirectContendersCount = 0;
		ProcessorQueue.Reset(ProcessorCount);
		RemainingProcessorIndices.Reserve(ProcessorCount);
		RemainingMainThreadCriticalProcessorIndices.Reserve(ProcessorCount);

		for (UMassProcessor* Processor : Processors.GetProcessorsView())
		{
			FQueuedProcessor& QueuedProcessor = ProcessorQueue.Emplace_GetRef(Processor);
			QueuedProcessor.ContentionIndex = GlobalContendersCount++;
			for (int32 QueryIndex = 0; QueryIndex < QueuedProcessor.QueryCount; ++QueryIndex)
			{
				QueuedProcessor.QueryInfos[QueryIndex].QueryContentionIndex = GlobalContendersCount++;
				QueuedProcessor.QueryInfos[QueryIndex].ChunkGlobalContentionIndex = GlobalContendersCount++;
				QueuedProcessor.QueryInfos[QueryIndex].ChunkContentionIndex = DirectContendersCount++;
			}
			QueuedProcessor.InitThreadRequirement();
		}

		InitializeExplicitDependencies();

		// Needs the dependency edges from InitializeExplicitDependencies and the thread requirements from
		// InitThreadRequirement above.
		IdentifyMainThreadCriticalProcessors();

		ContentionMatrix.Init(GlobalContendersCount);
		ActiveContentionTracker.Init();

		// ChunkContentionMatrix holds the direct-chunk conflict graph; consumed by AssignContentionColors
		// below to build the per-query color masks.
		ChunkContentionMatrix.Init(DirectContendersCount);

		for (int32 ProcessorIndexA = 0; ProcessorIndexA < ProcessorCount - 1; ++ProcessorIndexA)
		{
			FQueuedProcessor& QueuedProcessorA = ProcessorQueue[ProcessorIndexA];

			for (int32 ProcessorIndexB = ProcessorIndexA + 1; ProcessorIndexB < ProcessorCount; ++ProcessorIndexB)
			{
				FQueuedProcessor& QueuedProcessorB = ProcessorQueue[ProcessorIndexB];

				// init mutual contention for ProcessorA vs ProcessorB
				QueuedProcessorA.InitWriteContention(ContentionMatrix, QueuedProcessorB);

				for (int32 QueryIndexB = 0; QueryIndexB < QueuedProcessorB.QueryCount; ++QueryIndexB)
				{
					// init mutual contention for ProcessorA vs each query owned by ProcessorB
					QueuedProcessorB.InitWriteContention(ContentionMatrix, QueryIndexB, QueuedProcessorA);
				}

				for (int32 QueryIndexA = 0; QueryIndexA < QueuedProcessorA.QueryCount; ++QueryIndexA)
				{
					// init mutual contention for ProcessorB vs each query owned by ProcessorA
					QueuedProcessorA.InitWriteContention(ContentionMatrix, QueryIndexA, QueuedProcessorB);
					for (int32 QueryIndexB = 0; QueryIndexB < QueuedProcessorB.QueryCount; ++QueryIndexB)
					{
						// init mutual cross-chunk contention for each query owned by ProcessorB vs each query owned by ProcessorA
						// "cross-chunk contention" means there's contention even if the chunks are different (indirect access, subsystems, etc)
						QueuedProcessorA.InitCrossChunkWriteContention(ContentionMatrix, QueryIndexA, QueuedProcessorB, QueryIndexB);

						// init mutual chunk contention for each query owned by ProcessorB vs each query owned by ProcessorA
						// "chunk contention" means there's contention only within the access for a given chunk (direct access, composition changes, etc)
						QueuedProcessorA.InitChunkWriteContention(ChunkContentionMatrix, QueryIndexA, QueuedProcessorB, QueryIndexB);
					}
				}
			}
		}

		// Precompute whether each query has any global (cross-chunk) contender. A query with none can skip
		// the ChunkGlobalContentionIndex reservation entirely at execution time (it would never block or be
		// blocked), saving a reserve/release pair per query.
		for (FQueuedProcessor& QueuedProcessor : ProcessorQueue)
		{
			for (FQueryInfo& QueryInfo : QueuedProcessor.QueryInfos)
			{
				QueryInfo.bHasGlobalChunkContenders =
					QueryInfo.ChunkGlobalContentionIndex != INDEX_NONE
					&& !ContentionMatrix.IsRowEmpty(QueryInfo.ChunkGlobalContentionIndex);
			}
		}

		// Turn the direct-chunk contention graph into per-query 64-bit "color" masks for O(1) per-chunk
		// contention resolution at execution time.
		AssignContentionColors();
	}

#if WITH_MASSENTITY_DEBUG
	bool FProcessingQueue::DebugHoldsAnyReservation()
	{
		for (int32 ContentionIndex = 0; ContentionIndex < ContentionMatrix.GetSize(); ++ContentionIndex)
		{
			if (ActiveContentionTracker.GetActiveContentionCount(ContentionIndex) != 0)
			{
				return true;
			}
		}
		return false;
	}

	int32 FProcessingQueue::DebugGetNumProcessorTasksLaunched() const
	{
		return DebugNumProcessorTasksLaunched.load(std::memory_order_relaxed);
	}

	int32 FProcessingQueue::DebugGetNumTaskClaimsReturned() const
	{
		return DebugNumTaskClaimsReturned.load(std::memory_order_relaxed);
	}

	void FProcessingQueue::DebugSetOnTaskAboutToReserve(TFunction<void(const UMassProcessor&)> InFunction)
	{
		DebugOnTaskAboutToReserve = MoveTemp(InFunction);
	}

	bool FProcessingQueue::DebugHasGlobalContention(TNotNull<const UMassProcessor*> ProcessorA, const int32 QueryIndexA
		, TNotNull<const UMassProcessor*> ProcessorB, const int32 QueryIndexB) const
	{
		auto FindContentionIndex = [this](TNotNull<const UMassProcessor*> Processor, const int32 QueryIndex)
			{
				for (const FQueuedProcessor& QueuedProcessor : ProcessorQueue)
				{
					if (QueuedProcessor.Processor == Processor)
					{
						if (QueryIndex == INDEX_NONE)
						{
							return QueuedProcessor.ContentionIndex;
						}
						return QueuedProcessor.QueryInfos.IsValidIndex(QueryIndex)
							? QueuedProcessor.QueryInfos[QueryIndex].ChunkGlobalContentionIndex
							: INDEX_NONE;
					}
				}
				ensureMsgf(false, TEXT("%s is not in the queue, so it names no contender"), *Processor->GetName());
				return static_cast<int32>(INDEX_NONE);
			};

		const int32 ContentionIndexA = FindContentionIndex(ProcessorA, QueryIndexA);
		const int32 ContentionIndexB = FindContentionIndex(ProcessorB, QueryIndexB);
		return ContentionIndexA != INDEX_NONE && ContentionIndexB != INDEX_NONE && ContentionMatrix.Test(ContentionIndexA, ContentionIndexB);
	}
#endif // WITH_MASSENTITY_DEBUG

	void FProcessingQueue::AssignContentionColors()
	{
		// Build per-query color masks such that two queries' masks intersect iff they could concurrently
		// conflict on a shared chunk (so a conflicting query, sharing >=1 bit, can detect another query active
		// on the same chunk and defer). Method: cover the conflict graph's edges with cliques; each clique gets
		// one color bit, OR'd into every member query's mask. Non-adjacent queries never share a clique ->
		// disjoint masks -> no false contention. Computed once per pipeline build.
		//
		// The adjacency is direct-chunk contention (ChunkContentionMatrix) MINUS every pair that provably
		// cannot be in the chunk-processing phase at the same time. Those pairs never need a shared color, and
		// pruning them is what keeps the color count within the 64-bit budget (see Contends below).
		const int32 NumQueries = ChunkContentionMatrix.GetSize();

		// Dense query id -> FQueryInfo* and -> owning processor index; clear any prior masks.
		TArray<FQueryInfo*> Queries;
		Queries.Init(nullptr, NumQueries);
		TArray<int32> QueryProcessorIndex;
		QueryProcessorIndex.Init(INDEX_NONE, NumQueries);
		for (int32 ProcessorIndex = 0; ProcessorIndex < ProcessorQueue.Num(); ++ProcessorIndex)
		{
			for (FQueryInfo& QueryInfo : ProcessorQueue[ProcessorIndex].QueryInfos)
			{
				QueryInfo.ContentionColorMask = 0;
				// InitQueue assigns every query a dense index (DirectContendersCount++), so INDEX_NONE here means
				// a query slipped through unassigned. Mask 0 doubles as the legitimate "contends with nobody"
				// value, so an unassigned index would silently skip all gating (== data race) rather than fail
				// loudly - assert instead. Init-time code, so full check() cost is irrelevant; armed wherever
				// DO_CHECK is on, unlike checkSlow, which additionally needs DO_GUARD_SLOW.
				check(QueryInfo.ChunkContentionIndex != INDEX_NONE);
				if (Queries.IsValidIndex(QueryInfo.ChunkContentionIndex))
				{
					Queries[QueryInfo.ChunkContentionIndex] = &QueryInfo;
					QueryProcessorIndex[QueryInfo.ChunkContentionIndex] = ProcessorIndex;
				}
			}
		}

		if (NumQueries == 0)
		{
			return;
		}

		// Transitive reachability over the explicit processor-ordering DAG (edge: a processor -> each of its
		// DependentProcessorIndices, i.e. processors that must run after it). If one processor is reachable
		// from the other, the two run in separate ordering phases and never overlap.
		const int32 ProcessorCount = ProcessorQueue.Num();
		const int32 ProcWordsPerRow = FMath::Max(1, (ProcessorCount + 63) / 64);
		TArray<uint64> ProcReachable; // ProcReachable[P] = set of processors that must run after P
		ProcReachable.SetNumZeroed(ProcessorCount * ProcWordsPerRow);
		auto MarkReachable = [&](int32 ProcessorIndexA, int32 ProcessorIndexB)
		{
			ProcReachable[ProcessorIndexA * ProcWordsPerRow + (ProcessorIndexB >> 6)] |= (uint64(1) << (ProcessorIndexB & 63));
		};
		auto IsReachable = [&](int32 ProcessorIndexA, int32 ProcessorIndexB) -> bool
		{
			return (ProcReachable[ProcessorIndexA * ProcWordsPerRow + (ProcessorIndexB >> 6)] & (uint64(1) << (ProcessorIndexB & 63))) != 0;
		};
		{
			TArray<int32> Stack;
			for (int32 Root = 0; Root < ProcessorCount; ++Root)
			{
				Stack.Reset();
				Stack.Add(Root);
				while (Stack.Num() > 0)
				{
					const int32 Current = Stack.Pop(EAllowShrinking::No);
					for (int32 Dependent : ProcessorQueue[Current].DependentProcessorIndices)
					{
						if (ProcessorQueue.IsValidIndex(Dependent) && !IsReachable(Root, Dependent))
						{
							MarkReachable(Root, Dependent);
							Stack.Add(Dependent);
						}
					}
				}
			}
		}

		// Two queries need a shared color only if they have direct-chunk contention AND could actually be
		// processing chunks at the same time. Drop the edge when they provably cannot run concurrently:
		//  - same processor (a processor runs its queries sequentially), or
		//  - one processor is ordered before the other in the dependency DAG (at any distance), or
		//  - their chunk-processing reservations (ChunkGlobalContentionIndex) are globally mutually exclusive,
		//    so the scheduler never lets both into the chunk-processing phase at once.
		// Each is a proof that the pair never co-processes a chunk, so dropping the edge cannot cause a race.
		auto Contends = [&](int32 QueryIndexA, int32 QueryIndexB) -> bool
		{
			if (!ChunkContentionMatrix.Test(QueryIndexA, QueryIndexB))
			{
				return false;
			}
			const int32 ProcA = QueryProcessorIndex[QueryIndexA];
			const int32 ProcB = QueryProcessorIndex[QueryIndexB];
			if (ProcA != INDEX_NONE && ProcB != INDEX_NONE)
			{
				// Dropping the edge for a DAG-ordered pair is load-bearing for correctness, and safe only
				// because a prerequisite's chunk work is fully drained before any dependent is unblocked:
				// ProcessChunks does DispatchedChunkTasks.Wait() + Reset(), and ProcessorFinished (the only
				// place a dependent goes Ready) runs after that. If a dependent were ever unblocked before the
				// prerequisite's chunk workers finished, the two could co-process a shared chunk with disjoint
				// masks (missed contention = data race), so keep that ordering intact if you touch it.
				if (ProcA == ProcB || IsReachable(ProcA, ProcB) || IsReachable(ProcB, ProcA))
				{
					return false;
				}
			}
			const FQueryInfo* QueryA = Queries[QueryIndexA];
			const FQueryInfo* QueryB = Queries[QueryIndexB];
			if (QueryA && QueryB
				&& QueryA->ChunkGlobalContentionIndex != INDEX_NONE
				&& QueryB->ChunkGlobalContentionIndex != INDEX_NONE
				&& ContentionMatrix.Test(QueryA->ChunkGlobalContentionIndex, QueryB->ChunkGlobalContentionIndex))
			{
				return false;
			}
			return true;
		};

		// Covered-edge bitset (lower triangle stored symmetrically via helper).
		const int32 WordsPerRow = (NumQueries + 63) / 64;
		TArray<uint64> Covered;
		Covered.SetNumZeroed(NumQueries * WordsPerRow);
		auto IsCovered = [&](int32 IndexA, int32 IndexB) -> bool
		{
			return (Covered[IndexA * WordsPerRow + (IndexB >> 6)] & (uint64(1) << (IndexB & 63))) != 0;
		};
		auto MarkCovered = [&](int32 IndexA, int32 IndexB)
		{
			Covered[IndexA * WordsPerRow + (IndexB >> 6)] |= (uint64(1) << (IndexB & 63));
			Covered[IndexB * WordsPerRow + (IndexA >> 6)] |= (uint64(1) << (IndexA & 63));
		};

		TArray<uint64> ColorMasks;
		ColorMasks.SetNumZeroed(NumQueries);
		TArray<int32> ColorMemberCount; // per color bit: how many queries carry it (overflow load-balancing)
		int32 ColorsRequested = 0;

		auto AssignColorToClique = [&](const TArray<int32>& Clique)
		{
			const int32 Requested = ColorsRequested++;
			int32 Bit;
			if (Requested < 64)
			{
				Bit = Requested;
				ColorMemberCount.Add(0);
			}
			else
			{
				// Out of bits: reuse the least-loaded existing color. Correctness-preserving (only adds
				// conservative false contention between unrelated queries that now share this bit).
				Bit = 0;
				for (int32 Candidate = 1; Candidate < 64; ++Candidate)
				{
					if (ColorMemberCount[Candidate] < ColorMemberCount[Bit])
					{
						Bit = Candidate;
					}
				}
			}
			const uint64 ColorBit = uint64(1) << Bit;
			for (int32 Member : Clique)
			{
				ColorMasks[Member] |= ColorBit;
			}
			ColorMemberCount[Bit] += Clique.Num();
		};

		TArray<int32> Clique;
		for (int32 IndexA = 0; IndexA < NumQueries; ++IndexA)
		{
			// Skip queries with no direct-chunk contender at all: their row is empty, so Contends(A, *) is
			// always false and the inner scan below would do no work. Most queries fall here (the contending
			// subset is small), so this collapses the effective problem size to the queries that actually
			// contend. Output-identical: an isolated query keeps its cleared mask 0 via the final write-back.
			if (ChunkContentionMatrix.IsRowEmpty(IndexA))
			{
				continue;
			}
			for (int32 IndexB = IndexA + 1; IndexB < NumQueries; ++IndexB)
			{
				if (!Contends(IndexA, IndexB) || IsCovered(IndexA, IndexB))
				{
					continue;
				}

				// Greedily grow a maximal clique that contains edge (A,B).
				Clique.Reset();
				Clique.Add(IndexA);
				Clique.Add(IndexB);
				for (int32 IndexV = 0; IndexV < NumQueries; ++IndexV)
				{
					if (IndexV == IndexA || IndexV == IndexB)
					{
						continue;
					}
					bool bAdjacentToAll = true;
					for (int32 Member : Clique)
					{
						if (!Contends(IndexV, Member))
						{
							bAdjacentToAll = false;
							break;
						}
					}
					if (bAdjacentToAll)
					{
						Clique.Add(IndexV);
					}
				}

				AssignColorToClique(Clique);
				for (int32 IndexI = 0; IndexI < Clique.Num(); ++IndexI)
				{
					for (int32 IndexJ = IndexI + 1; IndexJ < Clique.Num(); ++IndexJ)
					{
						MarkCovered(Clique[IndexI], Clique[IndexJ]);
					}
				}
			}
		}

		for (int32 QueryId = 0; QueryId < NumQueries; ++QueryId)
		{
			if (Queries[QueryId])
			{
				Queries[QueryId]->ContentionColorMask = ColorMasks[QueryId];
			}
		}

		if (ColorsRequested > 64)
		{
			// Overflowing the 64-color budget silently degrades scheduling (non-conflicting queries falsely
			// serialize on shared chunks), so report it even in shipping. This runs only on queue build, not
			// per frame, and log-once keeps it from ever becoming spam.
			static bool bLoggedColorOverflow = false;
			if (!bLoggedColorOverflow)
			{
				bLoggedColorOverflow = true;
				UE_LOGF(LogMass, Warning,
					"Mass ProcessingQueue: direct-chunk contention needed %d color groups (> 64 bit budget); merged conservatively, so some non-conflicting queries will falsely serialize on shared chunks.",
					ColorsRequested);
			}
		}
#if !UE_BUILD_SHIPPING
		UE_CLOGF(ColorsRequested <= 64, LogMass, Verbose,
			"Mass ProcessingQueue: %d queries resolved to %d direct-chunk contention color groups.",
			NumQueries, ColorsRequested);
#endif
	}
} // namespace UE::Mass

#undef MASS_PROCESSING_QUEUE_LOGGING
#undef REUSE_CHUNK_QUEUE_ENTRIES
#undef LOCTEXT_NAMESPACE