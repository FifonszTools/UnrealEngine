// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/TaskGraphInterfaces.h"
#include "D3D12BindlessDescriptors.h"
#include "D3D12Query.h"
#include "D3D12Queue.h"
#include "D3D12RHICommon.h"
#include "Templates/Function.h"
#include "Templates/RefCounting.h"
#include "RHIBreadcrumbs.h"
#include "RHIResources.h"
#include "GPUProfiler.h"
#include "Tasks/TaskTiming.h"

enum class ED3D12QueueType;

class FD3D12CommandAllocator;
class FD3D12CommandList;
class FD3D12DynamicRHI;
class FD3D12QueryHeap;
class FD3D12Queue;
class FD3D12Timing;
class FD3D12Buffer;
class FD3D12Resource;
class FD3D12Viewport;

class FD3D12SyncPoint;
using FD3D12SyncPointRef = TRefCountPtr<FD3D12SyncPoint>;

// Helper macro to create a static FName from a string literal, avoiding repeated FName construction.
#define UE_D3D12_STATIC_FNAME(String) (([]() -> const FName& { static const FName Name(TEXT(String)); return Name; })())

enum class ED3D12SyncPointType
{
	// Sync points of this type do not include an FGraphEvent, so cannot
	// report completion to the CPU (via either IsComplete() or Wait())
	GPUOnly,

	// Sync points of this type include an FGraphEvent. The IsComplete() and Wait() functions
	// can be used to poll for completion from the CPU, or block the CPU, respectively.
	GPUAndCPU,
};

// Fence type used by the device queues to manage GPU completion
struct FD3D12Fence
{
	FD3D12Queue* const OwnerQueue;
	TRefCountPtr<ID3D12Fence> D3DFence;
	uint64 NextCompletionValue = 1;
	std::atomic<uint64> LastSignaledValue = 0;
	bool bInterruptAwaited = false;

	FD3D12Fence(FD3D12Queue* OwnerQueue)
		: OwnerQueue(OwnerQueue)
	{}
};

#if UE_TASK_TIMING_ENABLE
// A GPU node that a wait on its queue's fence at Value depends on. QueueIndex is that queue's GlobalQueueIndex.
struct FD3D12AwaitedNode
{
	int32 QueueIndex = INDEX_NONE;
	uint64 Value = 0;
	UE::Tasks::Timing::FNodeHandle Node;
};

// Cross-queue waits a queue has issued but not yet hung on a GPU node of its own.
// D3D12 issues a payload's waits before its signal, so whatever awaits the signal depends on them too.
using FD3D12HeldAwaits = TArray<FD3D12AwaitedNode, TInlineAllocator<2>>;
#endif

// Used by FD3D12SyncPoint and the submission thread to fix up signaled fence values at the end-of-pipe
struct FD3D12ResolvedFence
{
	FD3D12Fence& Fence;
	uint64 Value = 0;
#if UE_TASK_TIMING_ENABLE
	UE::Tasks::Timing::FNodeHandle Node;
	FD3D12HeldAwaits HeldAwaits;
#endif

	FD3D12ResolvedFence(FD3D12Fence& Fence, uint64 Value
#if UE_TASK_TIMING_ENABLE
		, UE::Tasks::Timing::FNodeHandle Node
		, FD3D12HeldAwaits HeldAwaits
#endif
	)
		: Fence(Fence)
		, Value(Value)
#if UE_TASK_TIMING_ENABLE
		, Node (Node)
		, HeldAwaits(MoveTemp(HeldAwaits))
#endif
	{}
};

//
// A sync point is a logical point on a GPU queue's timeline that can be awaited by other queues, or the CPU.
// These are used throughout the RHI as a way to abstract the underlying D3D12 fences. The submission thread 
// manages the underlying fences and signaled values, and reports completion to the relevant sync points via 
// an FGraphEvent.
//
// Sync points are one-shot, meaning they represent a single timeline point, and are released after use, via ref-counting.
// Use FD3D12SyncPoint::Create() to make a new sync point and hold a reference to it via a FD3D12SyncPointRef object.
//
class FD3D12SyncPoint final : public FRefCountedObject
{
	friend FD3D12DynamicRHI;
	friend FD3D12Queue;

	static TLockFreePointerListUnordered<void, PLATFORM_CACHE_LINE_SIZE> MemoryPool;

	// No copying or moving
	FD3D12SyncPoint(FD3D12SyncPoint const&) = delete;
	FD3D12SyncPoint(FD3D12SyncPoint&&) = delete;

	TOptional<FD3D12ResolvedFence> ResolvedFence;
	FGraphEventRef GraphEvent;

	FD3D12SyncPoint(ED3D12SyncPointType Type, FName InDebugName)
#if RHI_USE_SYNC_POINT_DEBUG_NAME
		:DebugName(InDebugName)
#endif
	{
		if (Type == ED3D12SyncPointType::GPUAndCPU)
		{
			GraphEvent = FGraphEvent::CreateGraphEvent();
		}
	}

public:
	static FD3D12SyncPointRef Create(ED3D12SyncPointType Type, FName InDebugName)
	{
		LLM_SCOPE_BYNAME(TEXT("RHIMisc/CreateSyncPoint"));
		return new FD3D12SyncPoint(Type, InDebugName);
	}

	bool IsComplete() const
	{
		checkf(GraphEvent, TEXT("This sync point was not created with a CPU event. Cannot check completion on the CPU."));
		return GraphEvent->IsComplete();
	}

	void Wait() const;

	FGraphEvent* GetGraphEvent() const
	{
		checkf(GraphEvent, TEXT("This sync point was not created with a CPU event."));
		return GraphEvent;
	}

	ED3D12SyncPointType GetType() const
	{
		return GraphEvent != nullptr
			? ED3D12SyncPointType::GPUAndCPU
			: ED3D12SyncPointType::GPUOnly;
	}

	void* operator new(size_t Size)
	{
		check(Size == sizeof(FD3D12SyncPoint));

		void* Memory = MemoryPool.Pop();
		if (!Memory)
		{
			Memory = FMemory::Malloc(sizeof(FD3D12SyncPoint), alignof(FD3D12SyncPoint));
		}
		return Memory;
	}

	void operator delete(void* Pointer)
	{
		MemoryPool.Push(Pointer);
	}
	 
	inline FName GetDebugName() const
	{
#if RHI_USE_SYNC_POINT_DEBUG_NAME
		return DebugName;
#else
		return UE_D3D12_STATIC_FNAME("SyncPointBusyWait");
#endif
	}

private:

#if RHI_USE_SYNC_POINT_DEBUG_NAME
	FName DebugName;
#endif

};

struct FD3D12CommitReservedResourceDesc
{
	FD3D12Resource* Resource = nullptr;
	uint64 CommitSizeInBytes = 0;
};

// Hacky base class to avoid 8 bytes of padding after the vtable
struct FD3D12PayloadBaseFixLayout
{
	virtual ~FD3D12PayloadBaseFixLayout() = default;
};

#if UE_TASK_TIMING_ENABLE
class FD3D12ViewportFlipState;

// A present on a flip-tracked viewport. The frame timing thread matches it to the flip that displays it and builds the swapchain node.
struct FD3D12FlipRequest
{
	const TSharedRef<FD3D12ViewportFlipState> FlipState;
	const TOptional<FRHIPresentArgsWithStats> Stats;

	const uint64 RefreshPeriodCycles;

	// The last GPU node on the presenting queue before the present, i.e. when the GPU finished the image. Written by the submission thread.
	UE::Tasks::Timing::FNodeHandle GPUCompleteHandle;
	uint64 GPUCompleteTimestamp = 0;

	// Cross-queue waits issued ahead of the present that no GPU node covers yet. Written by the submission thread.
	FD3D12HeldAwaits HeldAwaits;

	uint64 FlipCount = 0;

	FD3D12FlipRequest(TSharedRef<FD3D12ViewportFlipState> FlipState, TOptional<FRHIPresentArgsWithStats> Stats, uint64 RefreshPeriodCycles)
		: FlipState(MoveTemp(FlipState))
		, Stats(MoveTemp(Stats))
		, RefreshPeriodCycles(RefreshPeriodCycles)
	{}

	// Without vsync, a paced present's flip is timed from its deadline rather than observed on the display.
	bool IsTimedFromDeadline() const
	{
		return RefreshPeriodCycles == 0 && Stats.IsSet() && Stats->DeadlineCycles.IsSet();
	}
};
#endif

// A single unit of work (specific to a single GPU node and queue type) to be processed by the submission thread.
// Payloads are recycled through FD3D12Queue::AcquirePayload / ReleasePayload, so every member added here
// (or in a platform's derived FD3D12Payload) must also be reset in ResetForReuse().
struct FD3D12PayloadBase : public FD3D12PayloadBaseFixLayout
{
	// Used to signal FD3D12ManualFence instances on the submission thread.
	struct FManualFence
	{
		// The D3D fence to signal
		TRefCountPtr<ID3D12Fence> Fence;

		// The value to signal the fence with.
		uint64 Value;

		// Optional bool pointer to check whether this fence has been signalled
		TSharedPtr<std::atomic<bool>> bHasSignalled;

		FManualFence() = default;
		FManualFence(TRefCountPtr<ID3D12Fence>&& Fence, uint64 Value, const TSharedPtr<std::atomic<bool>>& bHasSignalled)
			: Fence(MoveTemp(Fence))
			, Value(Value)
			, bHasSignalled(bHasSignalled)
		{}
	};

	// Constants
	FD3D12Queue& Queue;

	// Wait
	struct : public TArray<FD3D12SyncPointRef>
	{
		// Used to pause / resume iteration of the sync point array on the
		// submission thread when we find a sync point that is unresolved.
		int32 Index = 0;

	} SyncPointsToWait;

	struct FQueueFence
	{
		FD3D12Fence& Fence;
		uint64 Value;
	#if UE_TASK_TIMING_ENABLE
		UE::Tasks::Timing::FNodeHandle Node;
		FD3D12HeldAwaits HeldAwaits;
	#endif
	};
	TArray<FQueueFence, TInlineAllocator<GD3D12MaxNumQueues>> QueueFencesToWait;
	struct : TArray<FManualFence>
	{
		int32 Index = 0;

	} ManualFencesToWait;

	void AddQueueFenceWait(FD3D12ResolvedFence const& ResolvedFence);

	// UpdateReservedResources
	TArray<FD3D12CommitReservedResourceDesc> ReservedResourcesToCommit;

	// Flags.
	bool bAlwaysSignal = false;
	std::atomic<bool> bSubmitted { false };

	// Used by RHIRunOnQueue
	TFunction<void(ID3D12CommandQueue*)> PreExecuteCallback;

	// Execute
	TArray<FD3D12CommandList*> CommandListsToExecute;

	// Signal
	TArray<FManualFence> ManualFencesToSignal;
	TArray<FD3D12SyncPointRef> SyncPointsToSignal;
	uint64 CompletionFenceValue = 0;

#if UE_TASK_TIMING_ENABLE
	TArray<UE::Tasks::Timing::FNodeHandle, TInlineAllocator<2>> GPUNodes;
	UE::Tasks::Timing::FNodeHandle SubmissionNode;

	// The queue's newest GPU node when this payload was finalized, i.e. the work its fence value covers.
	UE::Tasks::Timing::FNodeHandle CompletionNode;

	// Cross-queue waits issued ahead of this payload's signal that no GPU node covers yet; its fence value covers them too.
	FD3D12HeldAwaits HeldAwaits;

	TSharedPtr<FD3D12FlipRequest> FlipRequest;

	// When the ExecuteCommandLists batch carrying this payload's lists had been issued, and which batch it was on its queue.
	uint64 SubmitCycles = 0;
	uint64 ExecuteBatch = 0;

	// A manual fence wait (such as the present hold) or an opaque queue operation was issued ahead of this payload's lists, so the queue
	// may have stalled before them on something no node or retired fence times. Waits on other queues' fences are timed instead.
	bool bIssuedOpaqueQueueWork = false;

	// The queue's close token for a timing frame: every GPU node time for that frame must be written by the time it retires.
	bool bClosesTimingFrame = false;
#endif

	FGraphEventRef SubmissionEvent;
	TOptional<uint64> SubmissionTime;

	TOptional<FD3D12Timing*> Timing;

	// Cleanup
	TArray<FD3D12CommandAllocator*> AllocatorsToRelease;

	TArray<FD3D12QueryHeapSegment> QuerySegments;

#if WITH_RHI_BREADCRUMBS
	FRHIBreadcrumbRange BreadcrumbRange {};
	TSharedPtr<FRHIBreadcrumbAllocatorArray> BreadcrumbAllocators {};
#endif

	UE::RHI::GPUProfiler::FEventStream EventStream;
	TOptional<UE::RHI::GPUProfiler::FEvent::FFrameBoundary> EndFrameEvent;

	virtual ~FD3D12PayloadBase();

	// Releases everything the payload references and returns it to its default state,
	// keeping array allocations so the payload can be reused without reallocating.
	virtual void ResetForReuse();

	virtual void PreExecute();

	virtual bool HasPreExecuteWork() const
	{
		return PreExecuteCallback != nullptr;
	}

	virtual bool RequiresQueueFenceSignal() const
	{
		return bAlwaysSignal || SyncPointsToSignal.Num() > 0 || HasPreExecuteWork();
	}

	virtual bool HasWaitWork() const
	{
		return ManualFencesToWait.Num() > 0 || QueueFencesToWait.Num() > 0;
	}

	virtual bool HasUpdateReservedResourcesWork() const
	{
		return ReservedResourcesToCommit.Num() > 0;
	}

	virtual bool HasSignalWork() const
	{
		return RequiresQueueFenceSignal()
			|| ManualFencesToSignal.Num() > 0
			|| SubmissionEvent != nullptr
			|| EndFrameEvent.IsSet();
	}

protected:
	FD3D12PayloadBase(FD3D12Queue& Queue);
};

#include COMPILED_PLATFORM_HEADER(D3D12Submission.h)
