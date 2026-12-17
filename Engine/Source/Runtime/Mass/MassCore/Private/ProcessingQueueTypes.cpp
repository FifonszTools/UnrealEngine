// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/ProcessingQueueTypes.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/ProcessingQueue.h"
#include "Mass/Processor.h"
#include "Mass/TypeManager.h"
#include "Mass/CommandBuffer.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ProcessingContext.h"
#include "Logging/MessageLog.h"
#include "MassArchetypeData.h"
#include "Containers/BitArray.h"
#include "Mass/EntityQuery.h"
#include "MassProcessingThreadMark.h"

#define LOCTEXT_NAMESPACE "MassProcessingQueueTypes"

#define MASS_PROCESSING_QUEUE_LOGGING 0

namespace UE::Mass::Tweakables
{
	bool bFullLogging = false;
	bool bLockLogging = false;

	// Do not modify after FProcessingQueue::Init has been called.
	// Default false: the per-chunk color-mask contention path (fine-grained, O(1)) supersedes the
	// aggregate-requirements force-inline path. Set true only to fall back to the legacy behavior.
	bool bForceInlineProcessorExecution = false;

	int32 WaitSpinCount = -1;

	bool bRunnerHelpsWhenStalled = true;
	float StallHelpDelayMs = 8.f;

	FAutoConsoleVariableRef ProcessingQueueTypesCVars[] = {
		{TEXT("mass.ProcessingQueue.WaitSpinCount"), WaitSpinCount,
			TEXT("Number of yields before a processing queue waiter blocks until the queue changes. -1 never blocks.")},
		{TEXT("mass.ProcessingQueue.RunnerHelpsWhenStalled"), bRunnerHelpsWhenStalled,
			TEXT("When true, the thread running the async runner executes processor tasks no worker has started once the queue stops changing. ")
			TEXT("When false, a queue executed from inside another queue's processor can stall once the task workers run out.")},
		{TEXT("mass.ProcessingQueue.StallHelpDelayMs"), StallHelpDelayMs,
			TEXT("How long the async runner waits for the queue to change before it executes an unstarted processor task itself.")},
		{TEXT("mass.ProcessingQueue.FullLogging"), bFullLogging, TEXT("Log Everything...")},
		{TEXT("mass.ProcessingQueue.LockLogging"), bLockLogging, TEXT("Log All lock operations...")},
		{TEXT("mass.ForceInlineProcessorExecution"), bForceInlineProcessorExecution,
			TEXT("When true, fall back to the legacy aggregate-requirements path (process chunks inline, ")
			TEXT("promoting direct-chunk contention to global). When false (default) use the per-chunk color-mask ")
			TEXT("path. Read-only (startup-only): the contention matrix is built once at FProcessingQueue::InitQueue ")
			TEXT("from the value live then, so a runtime toggle would desync it from the dispatch path."),
			ECVF_ReadOnly},
	};
} // namespace UE::Mass::Tweakables

static inline const TCHAR* MassThreadTag(bool bMain)
{
	return bMain ? TEXT("Main") : TEXT("Async");
}

static inline const TCHAR* MassInlineTag(bool bInline)
{
	return bInline ? TEXT("Inline") : TEXT("Async");
}

#if MASS_PROCESSING_QUEUE_LOGGING
#define LOG_PROC_WORKER(Fmt, ...) \
	UE_CLOGF(UE::Mass::Tweakables::bFullLogging, LogMass, VeryVerbose, "[Mass][FProcessorWorker][%ls][TID=%u][%p][L%u] " Fmt, \
		MassThreadTag(bInlineExecution), FPlatformTLS::GetCurrentThreadId(), this, __LINE__, ##__VA_ARGS__) \

#define LOG_PROC_WORKER_CHUNK(ChunkPtr, Fmt, ...) \
	UE_CLOGF(UE::Mass::Tweakables::bFullLogging, LogMass, VeryVerbose, "[Mass][FProcessorWorker][%ls][TID=%u][%p][Chunk=%p][SourceQuery=%p][L%u] " Fmt, \
		MassThreadTag(bInlineExecution), FPlatformTLS::GetCurrentThreadId(), this, ChunkPtr, ChunkPtr->Params.SourceQuery, __LINE__, ##__VA_ARGS__)

#define LOG_CHUNK_WORKER(Fmt, ...) \
	UE_CLOGF(UE::Mass::Tweakables::bFullLogging, LogMass, VeryVerbose, "[Mass][ChunkWorker][TID=%u][%p][L%u] " Fmt, \
		FPlatformTLS::GetCurrentThreadId(), this, __LINE__, ##__VA_ARGS__)

#define LOG_CHUNK_WORKER_CHUNK(ChunkPtr, Fmt, ...) \
	UE_CLOGF(UE::Mass::Tweakables::bFullLogging, LogMass, VeryVerbose, "[Mass][ChunkWorker][TID=%u][%p][Chunk=%p][SourceQuery=%p][L%u] " Fmt, \
		FPlatformTLS::GetCurrentThreadId(), this, ChunkPtr, ChunkPtr->Params.SourceQuery, __LINE__, ##__VA_ARGS__)

#else //MASS_PROCESSING_QUEUE_LOGGING
#define LOG_PROC_WORKER(...) \
	do {} while (0)
#define LOG_PROC_WORKER_CHUNK(...) \
	do {} while (0)
#define LOG_CHUNK_WORKER(...) \
	do {} while (0)
#define LOG_CHUNK_WORKER_CHUNK(...) \
	do {} while (0)

#endif //MASS_PROCESSING_QUEUE_LOGGING

#define CHECK_THREAD_CONSISTENCY(bRequireGameThread) \
	checkfSlow( \
		!(bRequireGameThread && !IsInGameThread()), \
		TEXT("Thread consistency error: GameThread is required, but current thread is not the game thread!") \
	)

namespace UE::Mass
{
	bool FChangeListener::ConsumeChange()
	{
		const uint32 CurrentValue = Tracker.Value.load(std::memory_order_acquire);
		if (CurrentValue == InitialValue)
		{
			return false;
		}
		// caller might wait for changes again
		InitialValue = CurrentValue;
		return true;
	}

	bool FChangeListener::WaitForChange(const FMonotonicTimeSpan MaxWait)
	{
		return WaitForChangeUntil(FMonotonicTimePoint::Now() + MaxWait);
	}

	void FChangeListener::WaitForChange()
	{
		WaitForChangeUntil(FMonotonicTimePoint::Infinity());
	}

	bool FChangeListener::WaitForChangeUntil(const FMonotonicTimePoint Deadline)
	{
		// keeps the clock out of a wait that has no deadline
		const bool bHasDeadline = !Deadline.IsInfinity();
		bool bChanged = false;
		bool bTimedOut = false;

		{
			// Can run inside a UE::Tasks worker (the queue runner, a processor worker, or ProcessChunks). Mark the
			// worker as stalled so the scheduler can wake or spawn a standby worker to run the other queued Mass tasks
			// that will advance the queue and release us. No-op when not on a task worker (e.g. the game thread).
			LowLevelTasks::FOversubscriptionScope OversubscriptionScope(Tweakables::WaitSpinCount != 0);
			for (int32 SpinIndex = 0; !bChanged && !bTimedOut && (Tweakables::WaitSpinCount < 0 || SpinIndex < Tweakables::WaitSpinCount)
				; ++SpinIndex)
			{
				bChanged = ConsumeChange();
				if (!bChanged)
				{
					bTimedOut = bHasDeadline && FMonotonicTimePoint::Now() >= Deadline;
					if (!bTimedOut)
					{
						FPlatformProcess::YieldThread();
					}
				}
			}
		}

		// FEventCount::WaitUntil marks itself oversubscribed while parked.
		while (!bChanged && !bTimedOut)
		{
			// The token must be taken before the re-check, otherwise a change landing in between is missed.
			const UE::FEventCountToken Token = Tracker.Event.PrepareWait();
			if (Tracker.Value.load(std::memory_order_acquire) == InitialValue)
			{
				bTimedOut = !Tracker.Event.WaitUntil(Token, Deadline);
			}
			// also after a timeout: a change can land between the wait giving up and here
			bChanged = ConsumeChange();
		}
		return bChanged;
	}

	// Enum -> text helpers
	static inline const TCHAR* LexToString(UE::Mass::FQueuedProcessor::EState S)
	{
		using E = UE::Mass::FQueuedProcessor::EState;
		switch (S)
		{
		case E::WaitingForDependencies:
			return TEXT("WaitingForDependencies");
		case E::Ready:
			return TEXT("Ready");
		case E::Running:
			return TEXT("Active");
		case E::Completed:
			return TEXT("Complete");
		case E::MAX:
			return TEXT("MAX");
		default:
			return TEXT("<Unknown>");
		}
	}

	static inline const TCHAR* LexToString(UE::Mass::FQueuedChunk::EState S)
	{
		using E = UE::Mass::FQueuedChunk::EState;
		switch (S)
		{
		case E::Pending:
			return TEXT("Pending");
		case E::Running:
			return TEXT("Running");
		case E::Complete:
			return TEXT("Complete");
		case E::MAX:
			return TEXT("MAX");
		default:
			return TEXT("<Unknown>");
		}
	}

	//----------------------------------------------------------------------//
	//  FQueuedProcessor
	//----------------------------------------------------------------------//
	FQueuedProcessor::FQueuedProcessor(TNotNull<UMassProcessor*> InProcessor)
		: Processor(InProcessor)
	{
		bAggregateRequirements = Processor->bAggregateRequirements;
		QueryCount = Processor->OwnedQueries.Num();

		for (const FElementBitSet& Composition : Processor->GetProcessorEntityCreationRequirements().GetCompositions())
		{
			DataAccess.IndirectWritesElements += Composition;
		}

		DataAccess.WritesSubsystems = Processor->GetProcessorRequirements().GetRequiredMutableSystems();
		DataAccess.ReadsSubsystems = Processor->GetProcessorRequirements().GetRequiredConstSystems() + DataAccess.WritesSubsystems;

		QueryInfos.SetNum(QueryCount);

		for (int32 QueryIndex = 0; QueryIndex < QueryCount; ++QueryIndex)
		{
			QueryInfos[QueryIndex].SourceQuery = Processor->OwnedQueries[QueryIndex];
			QueryInfos[QueryIndex].DataAccess.SetFragmentWriteRequirements(*Processor->OwnedQueries[QueryIndex]);
			QueryInfos[QueryIndex].DataAccess.IndirectWritesElements = Processor->OwnedQueries[QueryIndex]->GetIndirectReadWriteFragments();
			QueryInfos[QueryIndex].DataAccess.IndirectReadsElements = Processor->OwnedQueries[QueryIndex]->GetIndirectReadOnlyFragments() + QueryInfos[QueryIndex].DataAccess.IndirectWritesElements;
			QueryInfos[QueryIndex].DataAccess.WritesSubsystems = Processor->OwnedQueries[QueryIndex]->GetRequiredMutableSystems();
			QueryInfos[QueryIndex].DataAccess.ReadsSubsystems = Processor->OwnedQueries[QueryIndex]->GetRequiredConstSystems() + QueryInfos[QueryIndex].DataAccess.WritesSubsystems;

			// the processor's own execute function can touch the shared fragment values its queries declare, outside of any query
			DataAccess.SharedReadsElements += QueryInfos[QueryIndex].DataAccess.SharedReadsElements;
			DataAccess.SharedWritesElements += QueryInfos[QueryIndex].DataAccess.SharedWritesElements;

			if (bAggregateRequirements)
			{
				DataAccess.Add(QueryInfos[QueryIndex].DataAccess);
			}
		}

		if (bAggregateRequirements)
		{
			for (FQueryInfo& Info : QueryInfos)
			{
				Info.DataAccess.Add(DataAccess);
			}
		}
	}

	void FQueuedProcessor::PrepareForExecute()
	{
		RemainingDependencyCount.store(DependencyCount);
		State.store(DependencyCount == 0 ? EState::Ready : EState::WaitingForDependencies, std::memory_order_relaxed);
		bTaskAwaitsContentionIndex.store(false, std::memory_order_relaxed);
		CurrentQueryIndex = QueryCount > 0 ? 0 : INDEX_NONE;
	}

	const FQueryInfo& FQueuedProcessor::GetCurrentQueryInfo() const
	{
		return QueryInfos[CurrentQueryIndex];
	}

	void FQueuedProcessor::InitThreadRequirement()
	{
		bRequiresGameThread = Processor->DoesRequireGameThreadExecution() || Processor->ProcessorRequirements.DoesRequireGameThreadExecution();

		for (int QueryIndex = 0; QueryIndex < Processor->OwnedQueries.Num(); ++QueryIndex)
		{
			FQueryInfo& Info = QueryInfos[QueryIndex];
			FMassEntityQuery& Query = *(Processor->OwnedQueries[QueryIndex]);

			Info.bChunksRequireGameThread = Query.DoesRequireGameThreadExecution();
			if (bAggregateThreadRequirements)
			{
				bRequiresGameThread |= Info.bChunksRequireGameThread;
			}
		}
		if (bAggregateThreadRequirements)
		{
			for (FQueryInfo& Info : QueryInfos)
			{
				Info.bChunksRequireGameThread = bRequiresGameThread;
			}
		}

	}

	void FQueuedProcessor::InitWriteContention(FContentionMatrix& ContentionMatrix, FQueuedProcessor& Other)
	{
		if (Processor == Other.Processor)
		{
			return;
		}

		if (DataAccess.SubsystemsCollide(Other.DataAccess) || DataAccess.SharedElementsCollide(Other.DataAccess))
		{
			ContentionMatrix.SetMutual(ContentionIndex, Other.ContentionIndex);
			return;
		}

		// find created entity collisions:
		if (Processor->GetProcessorEntityCreationRequirements().HasAny(Other.Processor->GetProcessorEntityCreationRequirements()))
		{
			ContentionMatrix.SetMutual(ContentionIndex, Other.ContentionIndex);
			return;
		}
	}

	void FQueuedProcessor::InitWriteContention(FContentionMatrix& ContentionMatrix, int32 MyQueryIndex, FQueuedProcessor& Other)
	{
		FMassEntityQuery* Query = Processor->OwnedQueries[MyQueryIndex];

		// Do the processor and query have a write collision on any subsystems?
		if (QueryInfos[MyQueryIndex].DataAccess.SubsystemsCollide(Other.DataAccess))
		{
			// Subsystem access collision applies to processing all chunks, but not running the query.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.ContentionIndex);
			return;
		}

		// Do the query's chunks and the processor collide on a mutable shared fragment?
		if (QueryInfos[MyQueryIndex].DataAccess.SharedElementsCollide(Other.DataAccess))
		{
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.ContentionIndex);
			return;
		}

		// Can the processor create entities the query would find?
		for (const FMassElementBitSet& Composition : Other.Processor->GetProcessorEntityCreationRequirements().GetCompositions())
		{
			if (Query->DoesArchetypeMatchRequirements(Composition))
			{
				// This means the query can not run, and its chunks can not process while that processor is active.
				ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.ContentionIndex);
				return;
			}
		}

		// Do the query and processor both specify an identical creation requirement?:
		if (Other.Processor->GetProcessorEntityCreationRequirements().HasAny(Query->GetEntityCreationRequirements()))
		{
			// If they both create entities of the exact same archetype then they contend on that FMassArchetypeData.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.ContentionIndex);
			return;
		}
	}

	void FQueuedProcessor::InitCrossChunkWriteContention(FContentionMatrix& ContentionMatrix, int32 MyQueryIndex, FQueuedProcessor& Other, int32 OtherQueryIndex)
	{
		FMassEntityQuery* QueryA = Processor->OwnedQueries[MyQueryIndex];
		FMassEntityQuery* QueryB = Other.Processor->OwnedQueries[OtherQueryIndex];
		const FDataAccess& DataA = QueryInfos[MyQueryIndex].DataAccess;
		const FDataAccess& DataB = Other.QueryInfos[OtherQueryIndex].DataAccess;

		// Do the processor and query have a write collision on any subsystems?
		if (DataA.SubsystemsCollide(DataB))
		{
			// Subsystem write collisions are global (cross-chunk), but do not block running the query.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
			return;
		}

		// mutable shared fragment access collision:
		if (DataA.SharedElementsCollide(DataB))
		{
			// A shared fragment value is referenced by many chunks, of any number of archetypes, so the contention is cross-chunk.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex
				, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
			return;
		}

		// Can QueryA create entities QueryB would find?
		for (const FMassElementBitSet& Composition : QueryA->GetEntityCreationRequirements().GetCompositions())
		{
			if (QueryB->DoesArchetypeMatchRequirements(Composition))
			{
				// Entity creation and composition changes are global (cross-chunk) contention.
				ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
				return;
			}
		}

		// Can QueryB create entities QueryA would find?
		for (const FMassElementBitSet& Composition : QueryB->GetEntityCreationRequirements().GetCompositions())
		{
			if (QueryA->DoesArchetypeMatchRequirements(Composition))
			{
				// Entity creation and composition changes are global (cross-chunk) contention.
				ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
				return;
			}
		}

		// Do QueryA and QueryB specify an identical entity creation requirement?:
		if (QueryA->GetEntityCreationRequirements().HasAny(QueryB->GetEntityCreationRequirements()))
		{
			// They both create entities of an identical archetype which is cross-chunk contention.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
			return;
		}

		// indirect vs indirect fragment access collision:
		if (DataA.IndirectWritesElements.HasAny(DataB.IndirectWritesElements)
			|| DataA.IndirectWritesElements.HasAny(DataB.IndirectReadsElements)
			|| DataB.IndirectWritesElements.HasAny(DataA.IndirectReadsElements))
		{
			// Indirect contention is cross-chunk.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
			return;
		}

		// indirect writes vs direct reads or writes collision:
		if (DataA.IndirectWritesElements.HasAny(DataB.DirectReadsElements)
			|| DataB.IndirectWritesElements.HasAny(DataA.DirectReadsElements)
			|| DataA.IndirectWritesElements.HasAny(DataB.DirectWritesElements)
			|| DataB.IndirectWritesElements.HasAny(DataA.DirectWritesElements))
		{
			// Any indirect contention is cross-chunk.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
			return;
		}

		// direct writes vs indirect reads collision:
		if (DataA.DirectWritesElements.HasAny(DataB.IndirectReadsElements)
			|| DataB.DirectWritesElements.HasAny(DataA.IndirectReadsElements))
		{
			// Any indirect contention is cross-chunk.
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
			return;
		}

		// direct vs direct fragment access is promoted to global contention if we're executing in-line
		if (UE::Mass::Tweakables::bForceInlineProcessorExecution)
		{
			if (DataA.DirectWritesElements.HasAny(DataB.DirectReadsElements)
				|| DataB.DirectWritesElements.HasAny(DataA.DirectReadsElements))
			{
				ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkGlobalContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkGlobalContentionIndex);
				return;
			}
		}

		// note: We don't otherwise test direct vs direct fragment access because those can only collide within a single chunk.
		//       See InitChunkWriteContention.
	}

	void FQueuedProcessor::InitChunkWriteContention(FContentionMatrix& ContentionMatrix, int32 MyQueryIndex, FQueuedProcessor& Other, int32 OtherQueryIndex)
	{
		// note: we don't care about archetype collisions here because we're only testing possible collisions within the same chunk so we know the archetypes match

		const FDataAccess& DataA = QueryInfos[MyQueryIndex].DataAccess;
		const FDataAccess& DataB = Other.QueryInfos[OtherQueryIndex].DataAccess;

		if (DataA.DirectWritesElements.HasAny(DataB.DirectReadsElements)
			|| DataB.DirectWritesElements.HasAny(DataA.DirectReadsElements))
		{
			ContentionMatrix.SetMutual(QueryInfos[MyQueryIndex].ChunkContentionIndex, Other.QueryInfos[OtherQueryIndex].ChunkContentionIndex);
			return;
		}

		// all other contention should be caught by the cross-chunk contention check
	}

	//----------------------------------------------------------------------//
	//   FDataAccess
	//----------------------------------------------------------------------//
	void FDataAccess::Add(const FDataAccess& Other)
	{
		DirectReadsElements += Other.DirectReadsElements;
		DirectWritesElements += Other.DirectWritesElements;
		IndirectReadsElements += Other.IndirectReadsElements;
		IndirectWritesElements += Other.IndirectWritesElements;
		SharedReadsElements += Other.SharedReadsElements;
		SharedWritesElements += Other.SharedWritesElements;
		ReadsSubsystems += Other.ReadsSubsystems;
		WritesSubsystems += Other.WritesSubsystems;
	}

	bool FDataAccess::SubsystemsCollide(const FDataAccess& Other) const
	{
		// find mutable subsystem collisions:
		return WritesSubsystems.HasAny(Other.WritesSubsystems)
			|| WritesSubsystems.HasAny(Other.ReadsSubsystems)
			|| Other.WritesSubsystems.HasAny(ReadsSubsystems);
	}

	bool FDataAccess::SharedElementsCollide(const FDataAccess& Other) const
	{
		return SharedWritesElements.HasAny(Other.SharedWritesElements)
			|| SharedWritesElements.HasAny(Other.SharedReadsElements)
			|| Other.SharedWritesElements.HasAny(SharedReadsElements);
	}

	bool FDataAccess::CollidesWithIndirect(const FDataAccess& Other) const
	{
		// indirect vs indirect fragment access collision:
		const bool bIvI = IndirectWritesElements.HasAny(Other.IndirectWritesElements)
			|| IndirectWritesElements.HasAny(Other.IndirectReadsElements)
			|| Other.IndirectWritesElements.HasAny(IndirectReadsElements);

		// indirect writes vs direct reads or writes collision:
		const bool bIvD = IndirectWritesElements.HasAny(Other.DirectReadsElements)
			|| Other.IndirectWritesElements.HasAny(DirectReadsElements)
			|| IndirectWritesElements.HasAny(Other.DirectWritesElements)
			|| Other.IndirectWritesElements.HasAny(DirectWritesElements);

		// direct writes vs indirect reads collision:
		const bool bDvI = DirectWritesElements.HasAny(Other.IndirectReadsElements)
			|| Other.DirectWritesElements.HasAny(IndirectReadsElements);

		return bIvI || bIvD || bDvI;
	}

	bool FDataAccess::CollidesWithDirect(const FDataAccess& Other) const
	{
		const bool bDvD = DirectWritesElements.HasAny(Other.DirectReadsElements)
			|| DirectWritesElements.HasAny(Other.DirectWritesElements)
			|| Other.DirectWritesElements.HasAny(DirectReadsElements);
		return bDvD;
	}

	void FDataAccess::SetFragmentWriteRequirements(const FMassFragmentRequirements& FragmentRequirements)
	{
		auto ProcessFragmentRequirements = [](TConstArrayView<FMassFragmentRequirementDescription> Descriptions
			, FElementBitSet& OutReadsElements, FElementBitSet& OutWritesElements)
			{
				for (const FMassFragmentRequirementDescription& Description : Descriptions)
				{
					if (Description.StructType && Description.Presence != EMassFragmentPresence::None)
					{
						switch (Description.AccessMode)
						{
						case EMassFragmentAccess::ReadWrite:
							OutWritesElements.Add(Description.StructType);
							OutReadsElements.Add(Description.StructType);
							break;
						case EMassFragmentAccess::ReadOnly:
							OutReadsElements.Add(Description.StructType);
							break;
						default:
							break;
						}
					}
				}
			};

		ProcessFragmentRequirements(FragmentRequirements.GetFragmentRequirements(), DirectReadsElements, DirectWritesElements);
		ProcessFragmentRequirements(FragmentRequirements.GetChunkFragmentRequirements(), DirectReadsElements, DirectWritesElements);
		ProcessFragmentRequirements(FragmentRequirements.GetConstSharedFragmentRequirements(), DirectReadsElements, DirectWritesElements);
		ProcessFragmentRequirements(FragmentRequirements.GetSharedFragmentRequirements(), SharedReadsElements, SharedWritesElements);
	}

	FProcessorWorker::FProcessorWorker(FProcessingQueue& InQueue, const FMassExecutionContext& InExecutionContext, bool bInMainThread)
		: OwningQueue(InQueue)
		, GlobalExecutionContext(InExecutionContext)
		, bInlineExecution(bInMainThread)
	{
		CHECK_THREAD_CONSISTENCY(bInlineExecution);
		LOG_PROC_WORKER("Creating FProcessorWorker (%p): bInlineExecution: %s", this, bInlineExecution ? "true" : "false");
	}

	FProcessorWorker::~FProcessorWorker()
	{
		LOG_PROC_WORKER("Destroying FProcessorWorker");
		Cleanup();
	}

	TSharedPtr<FMassCommandBuffer> FProcessorWorker::GetOrCreateDeferredCommandBuffer()
	{
		if (CommandBuffer.IsValid() == false)
		{
			CommandBuffer = OwningQueue.AcquireCommandBuffer();
		}
		return CommandBuffer;
	}

	FLazyCommandBufferScope::~FLazyCommandBufferScope()
	{
		if (CommandBuffer.IsValid())
		{
			OwningQueue.HandOverCommandBuffer(MoveTemp(CommandBuffer), ProducerSortKey);
		}
	}

	TSharedPtr<FMassCommandBuffer> FLazyCommandBufferScope::GetOrCreateDeferredCommandBuffer()
	{
		if (CommandBuffer.IsValid() == false)
		{
			CommandBuffer = OwningQueue.AcquireCommandBuffer();
		}
		return CommandBuffer;
	}

	void FProcessorWorker::Cleanup()
	{
		if (CommandBuffer.IsValid())
		{
			OwningQueue.HandOverCommandBuffer(MoveTemp(CommandBuffer), CommandBufferProducerKey);
		}
	}

	FChunkWorker::FChunkWorker(FProcessingQueue& InQueue, FQueuedChunk* InChunk, bool bInUseContextCommandBuffer)
		: OwningQueue(InQueue)
		, Chunk(InChunk)
		, bUseContextCommandBuffer(bInUseContextCommandBuffer)
		, ProducerSortKey(GetProducerSortKey(InChunk))
	{
		LOG_CHUNK_WORKER("Creating FChunkWorker");
	}

	int32 FChunkWorker::GetProducerSortKey(const FQueuedChunk* InChunk)
	{
		return InChunk && InChunk->OwningProcessorWorker && InChunk->OwningProcessorWorker->RunningProcessor
			? InChunk->OwningProcessorWorker->RunningProcessor->CommandMergeRank
			: MAX_int32;
	}

	FChunkWorker::~FChunkWorker()
	{
		Cleanup();
	}

	void FChunkWorker::Cleanup()
	{
		if (CommandBuffer.IsValid())
		{
			OwningQueue.HandOverCommandBuffer(MoveTemp(CommandBuffer), ProducerSortKey);
		}
	}

	TSharedPtr<FMassCommandBuffer>& FChunkWorker::GetOrCreateCommandBuffer()
	{
		if (!CommandBuffer.IsValid())
		{
			CommandBuffer = OwningQueue.AcquireCommandBuffer();
		}
		CommandBuffer->ForceUpdateCurrentThreadID();
		return CommandBuffer;
	}

	void FChunkWorker::ExecuteChunk(bool bInlineExecution)
	{
		LOG_CHUNK_WORKER_CHUNK(Chunk, "ExecuteChunk");
		check(Chunk);
		CHECK_THREAD_CONSISTENCY(Chunk->QueryInfo->bChunksRequireGameThread);

		static const FMassQueryRequirementIndicesMapping EmptyMapping;

		FMassExecutionContext& SourceContext = *Chunk->Params.SourceContext;

		if (bUseContextCommandBuffer && !Chunk->Params.bParallelExecution)
		{
			// sharing SourceContext means sharing the processor worker's provider, so this has to be the thread
			// that owns it. MakeChunkWorker is where the two bools that get us here are set together.
			checkf(bInlineExecution, TEXT("A chunk sharing the processor's execution context must run inline."));
			LOG_CHUNK_WORKER_CHUNK(Chunk, "Executing chunk serially");
			Chunk->Params.Archetype->ExecutionFunctionForChunk(
				SourceContext,
				*Chunk->Params.ExecuteFunction,
				Chunk->Params.RequirementMapping ? *Chunk->Params.RequirementMapping : EmptyMapping,
				Chunk->Params.EntityRange,
				Chunk->Params.Filter ? *Chunk->Params.Filter : FMassQueryExecutionFilter{});
		}
		else
		{
			LOG_CHUNK_WORKER_CHUNK(Chunk, "Executing chunk in parallel");

			// need to create a local execution context for parallel execution
			FMassExecutionContext LocalExecutionContext(SourceContext, *this);
			LocalExecutionContext.PushQuery(*Chunk->Params.SourceQuery);
			Chunk->Params.Archetype->ExecutionFunctionForChunk(
				LocalExecutionContext,
				*Chunk->Params.ExecuteFunction,
				Chunk->Params.RequirementMapping ? *Chunk->Params.RequirementMapping : EmptyMapping,
				Chunk->Params.EntityRange,
				Chunk->Params.Filter ? *Chunk->Params.Filter : FMassQueryExecutionFilter{});

			// @todo: this is pointless and just prevents an ensure in the context destructor...
			// there's nothing inherently unsafe about a context being destroyed while it had a query on the stack
			// all the state that cares about that is local to the context
			LocalExecutionContext.PopQuery(*Chunk->Params.SourceQuery);
		}

		LOG_CHUNK_WORKER_CHUNK(Chunk, "ExecuteChunk Complete, Reporting to OwningQueue");
		Chunk->OwningProcessorWorker->ChunkDone(Chunk);
	}

	void FQueuedProcessor::SetCurrentQuery(const FMassEntityQuery* SourceQuery)
	{
		// processors could execute queries in any order
		for (int Index = 0; Index < QueryInfos.Num(); ++Index)
		{
			if (QueryInfos[Index].SourceQuery == SourceQuery)
			{
				CurrentQueryIndex = Index;
				return;
			}
		}
		checkf(false, TEXT("Query not found! Processor attempting to run a query it doesn't own."));
	}

	void FProcessorWorker::ExecuteProcessor()
	{
		CHECK_THREAD_CONSISTENCY(bInlineExecution);
		check(RunningProcessor);

		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*FString::Printf(TEXT("UE::Mass::FProcessorWorker::ExecuteProcessor: %s"), *RunningProcessor->Processor->GetProcessorName()));

		LOG_PROC_WORKER("ExecuteProcessor: Processor=%ls", *RunningProcessor->Processor->GetProcessorName());
		LOG_PROC_WORKER("ExecuteProcessor: QueuedProcessor=%p", RunningProcessor);

		if (!RunningProcessor->Processor->IsActive())
		{
			FQueuedProcessor* CompletedProcessor = RunningProcessor;
			RunningProcessor = nullptr;
			OwningQueue.ProcessorFinished(*CompletedProcessor);
			return;
		}

		FMassExecutionContext ProcessorExecutionContext(GlobalExecutionContext);
#if WITH_MASSENTITY_DEBUG
		DebugCurrentExecutionContext = &ProcessorExecutionContext;
#endif
		// once anything defers, this context holds a second reference until the function returns, so the buffer
		// is still aliased when Cleanup() hands it over. It only has to be unaliased by the time the drain
		// recycles it, which task-completion order provides - not the finalize's IsProcessing wait, since
		// ProcessingScope is destroyed before this context drops its reference.
		ProcessorExecutionContext.SetDeferredCommandBufferProvider(*this);

		if (UE::Mass::Tweakables::bForceInlineProcessorExecution)
		{
			ProcessorExecutionContext.SetPreQueryCallback([this](const FMassEntityQuery* SourceQuery)
				{
					RunningProcessor->SetCurrentQuery(SourceQuery);
					WaitForQueryResources();
				});

			ProcessorExecutionContext.SetPostQueryCallback([this](const FMassEntityQuery* SourceQuery)
				{
					RunningProcessor->SetCurrentQuery(SourceQuery);
					ProcessChunks();
				});

			ProcessorExecutionContext.SetChunkQueueFunc([this](FMassChunkProcessingQueueParams&& Params)
				{
					if (Params.bParallelExecution)
					{
						UE::Tasks::FTask WorkerTask = UE::Tasks::Launch(TEXT("Mass Force-Inline Parallel Chunk"),
							[this, LocalParams = MoveTemp(Params)]() mutable
							{
								static const FMassQueryRequirementIndicesMapping EmptyMapping;
								FMassExecutionContext& SourceContext = *LocalParams.SourceContext;

								{
									// outlives the context, so the hand-over precedes the work below
									FLazyCommandBufferScope ChunkBufferScope(OwningQueue, CommandBufferProducerKey);
									FMassExecutionContext LocalExecutionContext(SourceContext, ChunkBufferScope);
									LocalExecutionContext.PushQuery(*LocalParams.SourceQuery);

									LocalParams.Archetype->ExecutionFunctionForChunk(
										LocalExecutionContext,
										*LocalParams.ExecuteFunction,
										LocalParams.RequirementMapping ? *LocalParams.RequirementMapping : EmptyMapping,
										LocalParams.EntityRange,
										LocalParams.Filter ? *LocalParams.Filter : FMassQueryExecutionFilter{});

									LocalExecutionContext.PopQuery(*LocalParams.SourceQuery);
								}
							},
							UE::Tasks::ETaskPriority::Normal);

						RunningProcessor->DispatchedChunkTasks.Add(MoveTemp(WorkerTask));
					}
					else
					{
						ExecuteChunkInline(MoveTemp(Params));
					}
				});
		}
		else
		{
			ProcessorExecutionContext.SetPreQueryCallback([this, &ProcessorExecutionContext](const FMassEntityQuery* SourceQuery)
				{
					RunningProcessor->SetCurrentQuery(SourceQuery);
					// A serial query with no direct-chunk contention against any concurrently-runnable query
					// (ContentionColorMask == 0) has nothing for the per-chunk gating to do, so let
					// ForEachEntityChunk execute all its chunks directly and skip the queue callback entirely.
					ProcessorExecutionContext.SetCanBypassChunkQueue(RunningProcessor->GetCurrentQueryInfo().ContentionColorMask == 0);
					WaitForQueryResources();
				});

			ProcessorExecutionContext.SetPostQueryCallback([this](const FMassEntityQuery* SourceQuery)
				{
					RunningProcessor->SetCurrentQuery(SourceQuery);
					ProcessChunks();
				});

			ProcessorExecutionContext.SetChunkQueueFunc([this](FMassChunkProcessingQueueParams&& Params)
				{
					QueueChunk(MoveTemp(Params));
				});
		}

		FMassEntityManager& EntityManager = ProcessorExecutionContext.GetEntityManagerChecked();
		FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager.NewProcessingScope();
		const UE::Mass::FProcessingThreadScope ProcessingThreadMark(EntityManager);

		RunningProcessor->Processor->CallExecute(EntityManager, ProcessorExecutionContext);

		LOG_PROC_WORKER("ExecuteProcessor: Processor CallExecute complete. Proc=%p", RunningProcessor);
		check(ChunksRemaining.load() == 0);

		FQueuedProcessor* CompletedProcessor = RunningProcessor;
#if WITH_MASSENTITY_DEBUG
		DebugCurrentExecutionContext = nullptr;
#endif
		RunningProcessor = nullptr;

		// handed over here rather than left to the destructor, to keep it visible at the site reporting
		// completion. The buffer stays parked until the finalize drains it either way, and a path returning
		// before this point - the inactive processor above - hands over from ~FProcessorWorker instead.
		Cleanup();

		OwningQueue.ProcessorFinished(*CompletedProcessor);
	}

	void FProcessorWorker::WaitForQueryResources()
	{
		// PreQueryCallback: the processor is about to run a query (gather chunks). Acquire both the
		// query and global-chunk contention indices up front so chunk dispatch logic doesn't have to

		LOG_PROC_WORKER("WaitForQueryResources: Proc=%p", RunningProcessor);

		const FQueryInfo& QueryInfo = RunningProcessor->GetCurrentQueryInfo();
		// Release processor contention and acquire query contention.
		OwningQueue.ReleaseAndReserve(RunningProcessor->ContentionIndex, QueryInfo.QueryContentionIndex);
		// Acquire the global (cross-chunk) chunk reservation only when something actually contends with it;
		// otherwise it is a no-op and we leave GlobalChunkContentionIndex unset (re-acquired below as a plain
		// processor reservation in ProcessChunks).
		if (QueryInfo.bHasGlobalChunkContenders)
		{
			OwningQueue.Reserve(QueryInfo.ChunkGlobalContentionIndex);
			GlobalChunkContentionIndex = QueryInfo.ChunkGlobalContentionIndex;
		}
		else
		{
			GlobalChunkContentionIndex = INDEX_NONE;
		}
		LOG_PROC_WORKER("WaitForQueryResources: Resources locked! Proc=%p", RunningProcessor);
	}

	void FProcessorWorker::ProcessChunks()
	{
		LOG_PROC_WORKER("ProcessChunks: Proc=%p", RunningProcessor);
		UE_MT_SCOPED_WRITE_ACCESS(RunningProcessor->ChunkQueueAccessDetector);

		// Query body is done; release the query contention index. Global chunk contention stays
		// held (acquired in WaitForQueryResources) through the chunk dispatch phase below.
		checkSlow(GlobalChunkContentionIndex == INDEX_NONE || GlobalChunkContentionIndex == RunningProcessor->GetCurrentQueryInfo().ChunkGlobalContentionIndex);
		OwningQueue.Release(RunningProcessor->GetCurrentQueryInfo().QueryContentionIndex);

		TArray<int32>& Pending = RunningProcessor->PendingChunkIndices;
		TArray<FQueuedChunk>& Queue = RunningProcessor->ChunkQueue;

		if (!Pending.IsEmpty())
		{
			// Inline-vs-async dispatch follows the chunk's parallel flag. Serial chunks
			// (ForEachEntityChunk) run synchronously on whatever thread ProcessChunks is on;
			// parallel chunks (ParallelForEachEntityChunk) dispatch to worker tasks, even when
			// this processor itself is pinned to the game thread.
			const bool bRunInline = !Queue[0].Params.bParallelExecution;

			// Create listener before the dispatch loop so we don't miss completions that occur during dispatch
			FChangeListener ChangeListener(OwningQueue.QueueChangeTracker);
#if !UE_BUILD_SHIPPING
			int32 StallCount = 0;
#endif
			// first entry of DispatchedChunkTasks this thread has not tried to execute itself
			int32 NextChunkTaskToRetract = 0;

			while (!Pending.IsEmpty())
			{
				bool bAnyDispatched = false;
				for (int32 PendingIndex = Pending.Num() - 1; PendingIndex >= 0; --PendingIndex)
				{
					int32 ChunkIndex = Pending[PendingIndex];
					FQueuedChunk& QueuedChunk = Queue[ChunkIndex];

					if (QueuedChunk.Params.Archetype->TryAcquireChunkContention(QueuedChunk.Params.EntityRange.ChunkIndex, QueuedChunk.QueryInfo->ContentionColorMask))
					{
						Pending.RemoveAtSwap(PendingIndex, EAllowShrinking::No);
						QueuedChunk.State = FQueuedChunk::EState::Running;
						OwningQueue.MakeChunkWorker(&QueuedChunk, bRunInline);
						bAnyDispatched = true;
					}
				}

				// If a full pass activated nothing, all remaining chunks contended
				// so wait for a chunk to complete (which might free contention) before retrying
				if (!Pending.IsEmpty() && !bAnyDispatched)
				{
#if !UE_BUILD_SHIPPING
					constexpr int32 StallWarningInterval = 1000;
					UE_CLOGF(++StallCount % StallWarningInterval == 0, LogMass, Warning,
						"ProcessChunks waiting on contention for %d consecutive iterations with %d chunks still pending - possible deadlock. Proc=%p",
						StallCount, Pending.Num(), RunningProcessor);
#endif
					// a dispatched chunk task that no worker has started holds its chunk colors,
					// and the workers that could start it can all be waiting on the queue
					bool bExecutedChunkTask = false;
					TArray<UE::Tasks::FTask>& DispatchedChunkTasks = RunningProcessor->DispatchedChunkTasks;
					for (; NextChunkTaskToRetract < DispatchedChunkTasks.Num() && !bExecutedChunkTask; ++NextChunkTaskToRetract)
					{
						UE::Tasks::FTask& ChunkTask = DispatchedChunkTasks[NextChunkTaskToRetract];
						bExecutedChunkTask = !ChunkTask.IsCompleted() && ChunkTask.TryRetractAndExecute();
					}
					if (bExecutedChunkTask)
					{
						continue;
					}
					ChangeListener.WaitForChange();
				}
			}
		}

		// Wait on all async chunk tasks (populated by parallel-chunk dispatch above; empty otherwise).
		for (UE::Tasks::FTask& Task : RunningProcessor->DispatchedChunkTasks)
		{
			Task.Wait();
		}
		RunningProcessor->DispatchedChunkTasks.Reset();
		RunningProcessor->ChunkQueue.Reset();

		LOG_PROC_WORKER("ProcessChunks: Chunks complete, waiting for main processor resource lock. Proc=%p", RunningProcessor);

		// Re-acquire processor contention, releasing the global chunk reservation if we took one.
		if (GlobalChunkContentionIndex != INDEX_NONE)
		{
			OwningQueue.ReleaseAndReserve(GlobalChunkContentionIndex, RunningProcessor->ContentionIndex);
			GlobalChunkContentionIndex = INDEX_NONE;
		}
		else
		{
			OwningQueue.Reserve(RunningProcessor->ContentionIndex);
		}

		// the buffer exists only if something on the processor's own context deferred; parallel chunks get their
		// own. No dispatch path currently leaves it bound elsewhere, which is what the assert is here to catch.
		if (!bInlineExecution && CommandBuffer.IsValid())
		{
			checkf(CommandBuffer->IsInOwnerThread()
				, TEXT("The processor's command buffer was last bound to another thread, so something other than ")
					TEXT("this worker deferred into it."));
			CommandBuffer->ForceUpdateCurrentThreadID();
		}
	}

	void FProcessorWorker::QueueChunk(FMassChunkProcessingQueueParams&& Params)
	{
		UE_MT_SCOPED_WRITE_ACCESS(RunningProcessor->ChunkQueueAccessDetector);

		const FQueryInfo& QueryInfo = RunningProcessor->GetCurrentQueryInfo();
		const uint64 ColorMask = QueryInfo.ContentionColorMask;
		FMassArchetypeData* const Archetype = Params.Archetype;
		const int32 ChunkIndex = Params.EntityRange.ChunkIndex;

		// Dispatch the chunk immediately when it isn't contended right now, bypassing the chunk queue. The
		// queue is only needed to defer a chunk that is currently contended (ProcessChunks retries it once a
		// conflicting worker releases the chunk). ColorMask == 0 (no possible concurrent direct conflict)
		// always acquires for free.
		if (Archetype->TryAcquireChunkContention(ChunkIndex, ColorMask))
		{
			if (Params.bParallelExecution)
			{
				// Parallel query: launch a self-contained worker task now instead of waiting for
				// ProcessChunks. It owns its params by value, so a later QueueChunk that grows ChunkQueue
				// can't invalidate it, and it releases the chunk's colors when it completes.
				UE::Tasks::FTask WorkerTask = UE::Tasks::Launch(TEXT("Mass Chunk Worker Task"),
					[this, LocalParams = MoveTemp(Params), Archetype, ChunkIndex, ColorMask]() mutable
					{
						static const FMassQueryRequirementIndicesMapping EmptyMapping;
						FMassExecutionContext& SourceContext = *LocalParams.SourceContext;
						{
							// outlives the context, so the hand-over precedes the contention release below
							FLazyCommandBufferScope ChunkBufferScope(OwningQueue, CommandBufferProducerKey);
							FMassExecutionContext LocalExecutionContext(SourceContext, ChunkBufferScope);
							LocalExecutionContext.PushQuery(*LocalParams.SourceQuery);
							LocalParams.Archetype->ExecutionFunctionForChunk(
								LocalExecutionContext,
								*LocalParams.ExecuteFunction,
								LocalParams.RequirementMapping ? *LocalParams.RequirementMapping : EmptyMapping,
								LocalParams.EntityRange,
								LocalParams.Filter ? *LocalParams.Filter : FMassQueryExecutionFilter{});
							LocalExecutionContext.PopQuery(*LocalParams.SourceQuery);
						}

						if (ColorMask != 0)
						{
							// Release and announce so a worker that deferred a conflicting chunk wakes and retries.
							FChangeScope ReleaseScope(OwningQueue.QueueChangeTracker);
							Archetype->ReleaseChunkContention(ChunkIndex, ColorMask);
						}
					},
					UE::Tasks::ETaskPriority::Normal);

				// ProcessChunks waits on these before the processor completes.
				RunningProcessor->DispatchedChunkTasks.Add(MoveTemp(WorkerTask));
			}
			else
			{
				// Serial query: run it inline on this thread right now, with no queue/worker/completion
				// bookkeeping. ColorMask == 0 means nothing can be waiting on this chunk, so skip the release.
				ExecuteChunkInline(MoveTemp(Params));
				if (ColorMask != 0)
				{
					FChangeScope ReleaseScope(OwningQueue.QueueChangeTracker);
					Archetype->ReleaseChunkContention(ChunkIndex, ColorMask);
				}
			}
			return;
		}

		// Contended right now: queue it for deferred retry in ProcessChunks.
		TArray<FQueuedChunk>& Queue = RunningProcessor->ChunkQueue;
		FQueuedChunk& QueuedChunk = Queue.Emplace_GetRef(FQueuedChunk(this, MoveTemp(Params)));
		QueuedChunk.QueryInfo = &QueryInfo;
		QueuedChunk.OwningProcessorWorker = this;
		// chunk queueing is serial, but chunk completion can happen concurrently so we track completion atomically
		++ChunksRemaining;
		RunningProcessor->PendingChunkIndices.Add(Queue.Num() - 1);

		LOG_PROC_WORKER_CHUNK(&QueuedChunk, "QueueChunk: Chunk queued. ChunksRemaining=%d Proc=%p", ChunksRemaining.load(), RunningProcessor);
	}

	void FProcessorWorker::ExecuteChunkInline(FMassChunkProcessingQueueParams&& Params)
	{
		// Mirror of FChunkWorker::ExecuteChunk's serial (non-parallel) branch, minus all of the
		// queue/contention/ChunksRemaining bookkeeping. The processor owns the SourceContext we
		// invoke against, including its command buffer, and we are on the processor's worker
		// thread so no thread-id swap is needed.
		static const FMassQueryRequirementIndicesMapping EmptyMapping;
		FMassExecutionContext& SourceContext = *Params.SourceContext;

		Params.Archetype->ExecutionFunctionForChunk(
			SourceContext,
			*Params.ExecuteFunction,
			Params.RequirementMapping ? *Params.RequirementMapping : EmptyMapping,
			Params.EntityRange,
			Params.Filter ? *Params.Filter : FMassQueryExecutionFilter{});
	}

	void FProcessorWorker::ChunkDone(FQueuedChunk* InChunk)
	{
		InChunk->State = FQueuedChunk::EState::Complete;
		// Release this chunk's direct-contention colors, then announce the change (FChangeScope bumps
		// QueueChangeTracker on scope exit, after the release is visible) so any processor deferring a
		// conflicting chunk wakes and retries.
		FChangeScope ReleaseScope(OwningQueue.QueueChangeTracker);
		InChunk->Params.Archetype->ReleaseChunkContention(InChunk->Params.EntityRange.ChunkIndex, InChunk->QueryInfo->ContentionColorMask);
		const int32 ChunksRemainingValue = --ChunksRemaining;

		LOG_PROC_WORKER_CHUNK(InChunk,
			"ChunkDone: ChunksRemaining=%d%s",
			ChunksRemainingValue,
			ChunksRemainingValue <= 0 ? " (Triggering ChunksDone)" : "");
	}

	FQueuedChunk::FQueuedChunk(FProcessorWorker* InOwningProcessorWorker, FMassChunkProcessingQueueParams&& InParams)
		: OwningProcessorWorker(InOwningProcessorWorker)
		, Params(MoveTemp(InParams))
	{
	}

	FQueuedChunk::FQueuedChunk(FQueuedChunk&& Other) noexcept
		: State(Other.State)
		, OwningProcessorWorker(Other.OwningProcessorWorker)
		, QueryInfo(Other.QueryInfo)
		, Params(MoveTemp(Other.Params))
	{
		// reset the state of Other
		Other.State = EState::MAX;
		Other.QueryInfo = nullptr;
		Other.OwningProcessorWorker = nullptr;
	}

	void FProcessorWorker::AssignProcessor(FQueuedProcessor* QueuedProcessor)
	{
		LOG_PROC_WORKER("Processor Assigned: Processor=%ls", *QueuedProcessor->Processor->GetProcessorName());
		RunningProcessor = QueuedProcessor;
		CommandBufferProducerKey = QueuedProcessor->CommandMergeRank;

		bInlineExecution |= RunningProcessor->bRequiresGameThread;

#if WITH_MASSENTITY_DEBUG
		QueuedProcessor->DebugCurrentProcessorWorker = this;
#endif
	}
} // namespace UE::Mass

#undef CHECK_THREAD_CONSISTENCY
#undef LOG_PROC_WORKER
#undef LOG_PROC_WORKER_CHUNK
#undef LOG_CHUNK_WORKER
#undef LOG_CHUNK_WORKER_CHUNK
#undef MASS_PROCESSING_QUEUE_LOGGING
#undef LOCTEXT_NAMESPACE