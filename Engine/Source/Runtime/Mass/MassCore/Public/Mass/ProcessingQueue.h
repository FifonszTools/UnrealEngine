// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "HAL/CriticalSection.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/ProcessingQueueTypes.h"
#include "Mass/CommandBufferPool.h"

class UMassProcessor;
struct FMassExecutionContext;

#define UE_API MASSCORE_API

#define MASS_CONCURRENCY_STATS (!UE_BUILD_SHIPPING) && MASS_DO_PARALLEL

namespace UE::Mass
{
	/** Whether Execute_GetEventRef waits for worker-thread processors and the command flush before returning. */
	enum class EBlockMainThread : uint8
	{
		No,
		Yes
	};

	struct FProcessingQueue
	{
	public:
		/** Add a processor to the queue and resolve dependencies */
		UE_API void AddProcessor(TNotNull<UMassProcessor*> InProcessor);

		/** Add processors from a pipeline to the queue and resolve dependencies */
		UE_API void AddProcessors(FMassRuntimePipeline& InPipeline);

		/** Add processors to the queue and resolve dependencies */
		UE_API void AddProcessors(TConstArrayView<UMassProcessor*> InProcessors);

		/** Clear the processing queue and re-initialize with the provided array */
		UE_API void SetProcessors(TConstArrayView<UMassProcessor*> InProcessors);

		/** Forces the queue to be rebuilt before the next execution, picking up any changes to the processors themselves. */
		void MarkProcessorListDirty() { bProcessorListDirty = true; }

		/**
		 * Makes a blocking execution run every processor on the calling thread, without launching the runner task or a processor worker task.
		 * Parallel chunk queries still dispatch their chunks to worker tasks.
		 * For a queue whose processors mostly require the calling thread, where the runner task only costs a launch, a worker wake-up and a wait.
		 * An execution that does not block the main thread ignores it.
		 * The processors then run outside any task of the queue, so a processor must not call UE::Tasks::AddNested.
		 * The call asserts when the caller is in no task, and otherwise nests under the caller's task, which the queue does not wait on.
		 * A build without MASS_DO_PARALLEL, a dedicated server for one, runs every execution this way whatever this is set to.
		 */
		void SetRunInline(bool bInRunInline)
		{
			bRunInline = bInRunInline;
		}

		/**
		 * Immediately executes the queue's processors, blocking the calling thread until completion.
		 * The optional notification callbacks fire on the calling thread before this returns.
		 */
		UE_API void Execute(FProcessingContext&& ProcessingContext, ENamedThreads::Type CurrentThread
			, const TFunction<void()>& OnDoneNotification = {}, const TFunction<void()>& OnPreCommandFlushNotification = {});

		UE_DEPRECATED(6.0, "Use the Execute overload taking CurrentThread before the notification callbacks.")
		void Execute(FProcessingContext&& ProcessingContext, TFunction<void()> OnDoneNotification, ENamedThreads::Type CurrentThread, TFunction<void()> OnPreCommandFlushNotification)
		{
			Execute(MoveTemp(ProcessingContext), CurrentThread, OnDoneNotification, OnPreCommandFlushNotification);
		}

		/**
		 * Immediately executes the queue's processors and returns a graph event the caller can chain on.
		 * Game-thread processors always complete before this returns; EBlockMainThread::Yes additionally waits for
		 * the worker-thread processors and the command flush, while No leaves those to a deferred cleanup task.
		 * The optional notification callbacks fire once all processors are done: with Yes on the calling thread
		 * before this returns, with No on the game thread from the cleanup task. Builds without MASS_DO_PARALLEL
		 * always fire them on the calling thread.
		 */
		UE_API FGraphEventRef Execute_GetEventRef(FProcessingContext&& ProcessingContext, ENamedThreads::Type CurrentThread, EBlockMainThread BlockMainThread
			, TFunction<void()> OnDoneNotification = {}, TFunction<void()> OnPreCommandFlushNotification = {});

		UE_DEPRECATED(6.0, "Use the Execute_GetEventRef overload taking CurrentThread and EBlockMainThread before the notification callbacks.")
		FGraphEventRef Execute_GetEventRef(FProcessingContext&& ProcessingContext, TFunction<void()> OnDoneNotification, ENamedThreads::Type CurrentThread
			, TFunction<void()> OnPreCommandFlushNotification, bool bBlockMainThread)
		{
			return Execute_GetEventRef(MoveTemp(ProcessingContext), CurrentThread, bBlockMainThread ? EBlockMainThread::Yes : EBlockMainThread::No
				, MoveTemp(OnDoneNotification), MoveTemp(OnPreCommandFlushNotification));
		}

		/**  Resolve dependencies and build the contention matrices for the current processor list */
		UE_API void InitQueue();

#if WITH_MASSENTITY_DEBUG
		/**
		 * Tells whether the contention matrix marks two contenders as mutually exclusive, regardless of the chunks involved.
		 * A contender is either a processor's execute function or the chunk processing of one of the processor's owned queries.
		 * Explicit execution order and the sequencing of a single processor's own contenders are not reflected.
		 * Reflects the state built by the most recent InitQueue call.
		 * @param ProcessorA the processor of the first contender; needs to be in the queue
		 * @param QueryIndexA index into ProcessorA's owned queries, or INDEX_NONE for ProcessorA's execute function
		 * @param ProcessorB the processor of the second contender; needs to be in the queue
		 * @param QueryIndexB index into ProcessorB's owned queries, or INDEX_NONE for ProcessorB's execute function
		 * @return true if the matrix marks the two contenders mutually exclusive, false otherwise or when a query index is out of range
		 */
		UE_API bool DebugHasGlobalContention(TNotNull<const UMassProcessor*> ProcessorA, int32 QueryIndexA
			, TNotNull<const UMassProcessor*> ProcessorB, int32 QueryIndexB) const;

		/**
		 * Tells whether the queue counts an active contender against any contention index.
		 * Between executions it should not: a reservation that excludes another contender leaves a count that is not zero
		 * if it was left behind or released without having been taken. One that excludes nothing is not counted anywhere.
		 * Not const: FActiveContentionTracker reads its counts through std::atomic_ref<int32>, which a const tracker cannot form.
		 * @return true if the count of any contention index is not zero
		 */
		UE_API bool DebugHoldsAnyReservation();

		/** @return the number of processor worker tasks the async runner launched or is about to launch, counted since it last started */
		UE_API int32 DebugGetNumProcessorTasksLaunched() const;

		/**
		 * @return the number of times a worker task returned its processor to the queue because the processor's contention index was excluded,
		 *	counted since the async runner last started
		 */
		UE_API int32 DebugGetNumTaskClaimsReturned() const;

		/**
		 * Sets a function every processor worker task calls right before its one try to take its processor's contention index.
		 * A function that waits there keeps the task between its launch and that try, which no schedule can be relied on to do.
		 * A processor a runner claims and executes inline has no task, so the function is not called for it.
		 * A task the async runner executes itself calls the function on the runner's thread, which launches nothing while the function waits.
		 * To be set while the queue is not executing: tasks read the function with no lock.
		 * @param InFunction called on the thread executing the task, with the task's processor; an unset function removes the call
		 */
		UE_API void DebugSetOnTaskAboutToReserve(TFunction<void(const UMassProcessor&)> InFunction);
#endif // WITH_MASSENTITY_DEBUG

	private:
		friend FProcessorWorker;
		friend FChunkWorker;
		friend FLazyCommandBufferScope;

		/**
		 * Main-thread runner. Prefers processors that require the main thread, falls back to the main thread's
		 * critical path (see FQueuedProcessor::bIsMainThreadCritical) and finally to the async list, rather than
		 * idling while the work it's waiting on runs elsewhere. Returns as soon as every main-thread processor
		 * is done, or, with MainThreadBlocking set to Yes, once the whole queue has been claimed.
		 * In RunInline the main-thread list holds the whole queue, so there is no preference: claims go in FQueuedProcessor::CommandMergeRank order.
		 */
		void RunMainThread(FMassExecutionContext& ExecutionContext);
		void Run(FMassExecutionContext& ExecutionContext);

		/**
		 * Runs the whole queue of a blocking execution to completion on the calling thread through RunMainThread, with no runner task.
		 * Relies on RunMainThread executing every processor it claims inline.
		 */
		void RunInline(FMassExecutionContext& ExecutionContext);

		/**
		 * Post-runner cleanup shared by blocking and non-blocking paths: spin on the entity manager's
		 * processing flag, drain the workers' accumulated command buffers into the execution context, fire
		 * callbacks, and flush deferred commands.
		 * The spin covers the first of the caller's obligations below, not the second. Any FScopedProcessing the
		 * caller owns must be destroyed before this is invoked; the spin assumes the only outstanding scope was
		 * their own. Every worker must also have handed its command buffer back, which the runners' task
		 * ordering provides rather than the spin.
		 * RunInline has no runner task: FProcessorWorker::Cleanup hands the buffer back synchronously, and
		 * FProcessorWorker::ProcessChunks waits on its chunk tasks before the processor finishes.
		 */
		void FinalizeAsyncCleanup(FMassExecutionContext& ExecutionContext,
			const TFunction<void()>& OnDoneNotification,
			const TFunction<void()>& OnPreCommandFlushNotification);

		enum class EThreadFlag : uint8
		{
			MainThread = 1 << 0,
			OffMainThread = 1 << 1,

			Any = MainThread | OffMainThread
		};

		/**
		 * Claims the first ready, uncontended entry: sets its state to running and updates contention tracking and other bookkeeping.
		 * Removal keeps the list's order, so a runner that holds the whole queue in one list and finishes each processor before its next claim
		 * executes in FQueuedProcessor::CommandMergeRank order.
		 * The claim takes the processor's contention index, so the claimer has to execute the processor on its own thread right away.
		 * Caller must own the list: only for RemainingMainThreadProcessorIndices, which no other runner touches.
		 */
		FQueuedProcessor* GetNextReadyProcessor(TArray<int32>& InOutRemainingIndices);

		/** GetNextReadyProcessor for the lists both runners claim from (critical-path and async). */
		FQueuedProcessor* GetNextReadySharedProcessor(TArray<int32>& InOutRemainingIndices);

		/**
		 * Claims, from a list both runners claim from, the first ready entry that nothing active or launched contends with,
		 * for a worker task the caller launches right away.
		 * The claim does not take the processor's contention index: the task takes it once it runs,
		 * so the index is never held on behalf of a task that has no thread.
		 * A task that finds the index excluded by then returns the claim through ReturnTaskClaim.
		 * Only for the thread executing Run: the claim reads and writes LaunchedUnacquiredProcessorIndices.
		 */
		FQueuedProcessor* GetNextReadySharedProcessorForTask(TArray<int32>& InOutRemainingIndices);

		/**
		 * The bookkeeping every claim shares: sets the entry's state to running, updates the pending counts
		 * and removes the entry from the list, keeping the list's order.
		 * @param RemainingIndex Index of the entry in InOutRemainingIndices.
		 */
		void MarkClaimed(FQueuedProcessor& QueuedProcessor, TArray<int32>& InOutRemainingIndices, int32 RemainingIndex);

		/**
		 * Undoes MarkClaimed for a processor whose worker task could not take the processor's contention index:
		 * the processor is ready again, back in the list it was claimed from at its place in index order, and counted as pending.
		 * Either runner can claim it from then on, the async runner alone once the main-thread runner has returned,
		 * so PendingProcessorCount and PendingMainThreadCriticalProcessorCount can go up during an execution.
		 * Called by the task, on any thread.
		 */
		void ReturnTaskClaim(FQueuedProcessor& QueuedProcessor);

		/** @return the index in ProcessorQueue of QueuedProcessor, which has to be one of its elements */
		int32 GetProcessorIndex(const FQueuedProcessor& QueuedProcessor) const
		{
			const int32 ProcessorIndex = static_cast<int32>(&QueuedProcessor - ProcessorQueue.GetData());
			checkSlow(ProcessorQueue.IsValidIndex(ProcessorIndex) && &ProcessorQueue[ProcessorIndex] == &QueuedProcessor);
			return ProcessorIndex;
		}

		/**
		 * Tells whether a processor contends with one Run launched a task for that has not taken its contention index yet.
		 * Drops the processors whose task took the index or returned the claim from LaunchedUnacquiredProcessorIndices;
		 * it stops at the first that contends.
		 * Only for the thread executing Run.
		 */
		bool ContendsWithLaunchedUnacquired(int32 ContentionIndex);

		/**
		 * The wait of the thread executing Run, for a change of the queue.
		 * While LaunchedProcessorTasks holds tasks this thread has not tried to execute, the wait ends after mass.ProcessingQueue.StallHelpDelayMs
		 * with HelpUnstartedProcessorTask.
		 * It does not with mass.ProcessingQueue.RunnerHelpsWhenStalled off: the wait is then for a change alone.
		 * Returns once the queue changed or this thread executed a processor task. While it executes one, Run launches nothing.
		 * Only for Run's own loop: called from inside a processor's execute function it would execute another processor inside that one.
		 */
		void WaitForChangeOrHelp(FChangeListener& Listener);

		/**
		 * Executes, on the calling thread, the first task of LaunchedProcessorTasks that no worker has started.
		 * Only for the thread executing Run.
		 * @return True once a task it tried is complete, whether this thread executed it or a worker finished it meanwhile.
		 *	False if every task left was started by a worker.
		 */
		bool HelpUnstartedProcessorTask();

		/** Counts a processor that holds its contention index into the concurrency stats. */
		void NoteProcessorActive();

		/** Flags every non-main-thread processor a main-thread processor transitively depends on. */
		void IdentifyMainThreadCriticalProcessors();

		bool IsComplete() const;
		std::atomic<int32> PendingMainThreadProcessorCount;
		std::atomic<int32> PendingMainThreadCriticalProcessorCount;
		std::atomic<int32> PendingProcessorCount;
		std::atomic<int32> CompletedProcessorCount;
#if MASS_CONCURRENCY_STATS
		std::atomic<int32> ActiveProcessorCount{0};
		std::atomic<int32> ExecutionConcurrencyHWM{0};
#endif

		/** Removes RequestorIndex from ActiveItems */
		void Release(int32 RequestorIndex);

		/** Checks if bits in Contention collide with bits in ActiveItems, if not, adds RequestorIndex to ActiveItems */
		bool TryReserve(int32 RequestorIndex);
		/** TryReserve then if that fails, wait until contending items are released and try again */
		void Reserve(int32 RequestorIndex);

		/** Release a reservation and immediately attempt TryReserve on a different index */
		bool ReleaseAndTryReserve(int32 IndexToRelease, int32 IndexToReserve);
		/** ReleaseAndReserve, then if that fails immediately Reserve (which will wait) */
		void ReleaseAndReserve(int32 IndexToRelease, int32 IndexToReserve);

		/** Report that a processor is finished, set its internal state and update queue bookkeeping */
		void ProcessorFinished(FQueuedProcessor& CompletedProcessor);

		/**
		 * Make a processor worker and immediately execute the assigned processor
		 * If bInline is true then the processor is executed immediately on this thread and this method won't return until it's complete
		 * Otherwise, a task is created to run the processor worker and execute the processor asynchronously.
		 * The task takes the processor's contention index before it executes it, or returns the claim if something excludes the index by then,
		 * so the processor has to come from GetNextReadySharedProcessorForTask.
		 * Only the thread executing Run may pass false.
		 */
		void MakeProcessorWorker(FMassExecutionContext& ExecutionContext, FQueuedProcessor* AssignedProcessor = nullptr, bool bInLine = false);
		void MakeChunkWorker(FQueuedChunk* AssignedChunk = nullptr, bool bInline = false);
		TSharedPtr<FMassCommandBuffer> AcquireCommandBuffer();
		/**
		 * Parks a filled worker buffer for the finalize drain.
		 * ProducerSortKey orders the merge (see FAccumulatingCommandBufferPool::DrainTo).
		 */
		void HandOverCommandBuffer(TSharedPtr<FMassCommandBuffer>&& InCommandBuffer, int32 ProducerSortKey);
		void InitializeExplicitDependencies();
		/**
		 * Asserts on a dependency cycle where DO_CHECK is enabled, otherwise returns false.
		 * Also assigns FQueuedProcessor::CommandMergeRank to every processor not in or downstream of one.
		 */
		bool CheckForValidDependencies();

		/** Precompute per-query direct-chunk-contention color masks (edge clique cover) for O(1) per-chunk gating. */
		void AssignContentionColors();

		/** Recursively computes dependency depth */
		int32 ComputeGraphDepthRecursive(int32 ProcessorIndex, TArray<int32>& Memo);

		/** Tracks all global contention */
		FContentionMatrix ContentionMatrix;

		/** Tracks active global contention */
		FActiveContentionTracker ActiveContentionTracker{ ContentionMatrix };

		/** Direct-chunk conflict graph, built at InitQueue and consumed by AssignContentionColors. */
		FContentionMatrix ChunkContentionMatrix;

		TArray<FQueuedProcessor> ProcessorQueue;

		/**
		 * array of indices in ProcessorQueue that still need to execute on the main thread. Claimed by the main-thread runner only.
		 * Holds every index when one runner executes the whole queue (RunInline, builds without MASS_DO_PARALLEL).
		 */
		TArray<int32> RemainingMainThreadProcessorIndices;

		/**
		 * array of indices in ProcessorQueue that don't require the main thread but are on its critical path
		 * (see FQueuedProcessor::bIsMainThreadCritical). Both runners claim from it, under SharedIndicesCriticalSection.
		 */
		TArray<int32> RemainingMainThreadCriticalProcessorIndices;

		/**
		 * array of indices in ProcessorQueue that still need to execute, none of them on the main thread's
		 * critical path. Claimed by the async runner, and by the main-thread runner once it has nothing else
		 * to do, so also guarded by SharedIndicesCriticalSection.
		 */
		TArray<int32> RemainingProcessorIndices;

		/** Guards the two remaining-index lists both runners claim from. Never held across a blocking wait. */
		FCriticalSection SharedIndicesCriticalSection;

		/** The processor tasks Run launched in the current execution, in launch order. Touched only by the thread executing Run. */
		TArray<UE::Tasks::FTask> LaunchedProcessorTasks;

		/** Index of the first entry of LaunchedProcessorTasks the thread executing Run has not tried to execute itself. */
		int32 NextLaunchedProcessorTaskToHelp = 0;

		/**
		 * Indices in ProcessorQueue of the processors Run launched a task for and has not seen take their contention index or return the claim.
		 * A processor is on it once per such task.
		 * Touched only by the thread executing Run.
		 */
		TArray<int32> LaunchedUnacquiredProcessorIndices;

#if WITH_MASSENTITY_DEBUG
		/** The number of processor tasks Run has launched or is about to launch, for threads other than the one executing Run. */
		std::atomic<int32> DebugNumProcessorTasksLaunched{ 0 };

		/** The number of claims ReturnTaskClaim has returned since Run last started. */
		std::atomic<int32> DebugNumTaskClaimsReturned{ 0 };

		/** See DebugSetOnTaskAboutToReserve. */
		TFunction<void(const UMassProcessor&)> DebugOnTaskAboutToReserve;
#endif // WITH_MASSENTITY_DEBUG

		bool bProcessorListDirty = false;

		/** See SetRunInline. */
		bool bRunInline = false;

		/** The current execution's blocking mode. Set by Execute_GetEventRef before either runner starts. */
		EBlockMainThread MainThreadBlocking = EBlockMainThread::Yes;

		FMassRuntimePipeline Processors;
		int32 MainThreadProcessorCount = 0;
		int32 MainThreadCriticalProcessorCount = 0;

		FChangeTracker QueueChangeTracker;

		/**
		 * Workers acquire their command buffers here and hand them back still-full via HandOverCommandBuffer;
		 * FinalizeAsyncCleanup drains the accumulated commands into the execution context and recycles the buffers.
		 */
		FAccumulatingCommandBufferPool CommandBufferPool;
	};

} // namespace UE::Mass



#undef UE_API
