// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "D3D12Submission.h"
#include "D3D12RHIPrivate.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "IRenderCaptureProvider.h"
#include "Stats/ThreadIdleStats.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "D3D12Tracing.h"

#ifndef D3D12_PLATFORM_SUPPORTS_BLOCKING_FENCES
#define D3D12_PLATFORM_SUPPORTS_BLOCKING_FENCES 1
#endif

// These defines control which threads are enabled in the GPU submission pipeline.
#define D3D12_USE_SUBMISSION_THREAD (1)
#define D3D12_USE_INTERRUPT_THREAD  (1 && D3D12_PLATFORM_SUPPORTS_BLOCKING_FENCES)

static TAutoConsoleVariable<int32> CVarRHIUseSubmissionThread(
	TEXT("rhi.UseSubmissionThread"),
	2,
	TEXT("Whether to enable the RHI submission thread.\n")
	TEXT("  0: No\n")
	TEXT("  1: Yes, but not when running with multi-gpu.\n")
	TEXT("  2: Yes, always\n"),
	ECVF_ReadOnly);

DECLARE_CYCLE_STAT(TEXT("Submit"), STAT_D3D12Submit, STATGROUP_D3D12RHI);

#if D3D12RHI_ENABLE_PIPELINE_STATISTICS
	DECLARE_STATS_GROUP(TEXT("D3D12RHIPipeline"), STATGROUP_D3D12RHIPipeline, STATCAT_Advanced);

	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU IA Vertices"   ), STAT_D3D12RHI_IAVertices   , STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU IA Primitives" ), STAT_D3D12RHI_IAPrimitives , STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU VS Invocations"), STAT_D3D12RHI_VSInvocations, STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU GS Invocations"), STAT_D3D12RHI_GSInvocations, STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU GS Primitives" ), STAT_D3D12RHI_GSPrimitives , STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU C Invocations" ), STAT_D3D12RHI_CInvocations , STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU C Primitives"  ), STAT_D3D12RHI_CPrimitives  , STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU PS Invocations"), STAT_D3D12RHI_PSInvocations, STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU HS Invocations"), STAT_D3D12RHI_HSInvocations, STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU DS Invocations"), STAT_D3D12RHI_DSInvocations, STATGROUP_D3D12RHIPipeline);
	DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("GPU CS Invocations"), STAT_D3D12RHI_CSInvocations, STATGROUP_D3D12RHIPipeline);
#endif

static float GD3D12SubmissionTimeout = 5.0;
static FAutoConsoleVariableRef CVarD3D12SubmissionTimeout(
	TEXT("r.D3D12.SubmissionTimeout"),
	GD3D12SubmissionTimeout,
	TEXT("The maximum time, in seconds, that a submitted GPU command list is allowed to take before the RHI reports a GPU hang"),
	ECVF_RenderThreadSafe);

static int32 GD3D12SubmissionMaxExecuteBatchSizeDirect = std::numeric_limits<int32>::max();
static FAutoConsoleVariableRef CVarD3D12SubmissionMaxExecuteBatchSizeDirect(
	TEXT("r.D3D12.Submission.MaxExecuteBatchSize.Direct"),
	GD3D12SubmissionMaxExecuteBatchSizeDirect,
	TEXT("The maximum number of command lists to pass to a single ExecuteCommandLists invocation for direct queues\n")
	TEXT("The valid range is 1 to INT_MAX inclusive. Values less than 1 will be clamped to 1"),
	ECVF_RenderThreadSafe);

static int32 GD3D12SubmissionMaxExecuteBatchSizeCopy = std::numeric_limits<int32>::max();
static FAutoConsoleVariableRef CVarD3D12SubmissionMaxExecuteBatchSizeCopy(
	TEXT("r.D3D12.Submission.MaxExecuteBatchSize.Copy"),
	GD3D12SubmissionMaxExecuteBatchSizeCopy,
	TEXT("The maximum number of command lists to pass to a single ExecuteCommandLists invocation for copy queues\n")
	TEXT("The valid range is 1 to INT_MAX inclusive. Values less than 1 will be clamped to 1"),
	ECVF_RenderThreadSafe);

static int32 GD3D12SubmissionMaxExecuteBatchSizeAsync = std::numeric_limits<int32>::max();
static FAutoConsoleVariableRef CVarD3D12SubmissionMaxExecuteBatchSizeAsync(
	TEXT("r.D3D12.Submission.MaxExecuteBatchSize.Async"),
	GD3D12SubmissionMaxExecuteBatchSizeAsync,
	TEXT("The maximum number of command lists to pass to a single ExecuteCommandLists invocation for async queues\n")
	TEXT("The valid range is 1 to INT_MAX inclusive. Values less than 1 will be clamped to 1"),
	ECVF_RenderThreadSafe);

static int32 GD3D12SubmissionPoolPayloads = 1;
static FAutoConsoleVariableRef CVarD3D12SubmissionPoolPayloads(
	TEXT("r.D3D12.Submission.PoolPayloads"),
	GD3D12SubmissionPoolPayloads,
	TEXT("When enabled, completed submission payloads are reset and recycled per queue instead of being deleted, ")
	TEXT("which avoids reallocating the payload and its arrays for every batch of command lists."),
	ECVF_RenderThreadSafe);

static HRESULT GGPUD3DResult{};
static std::atomic<int> GGPUCrashDetected = false;

class FD3D12Thread final : private FRunnable
{
public:
	typedef FD3D12DynamicRHI::FProcessResult(FD3D12DynamicRHI::*FQueueFunc)();

	FD3D12Thread(TCHAR const* Name, EThreadPriority Priority, FD3D12DynamicRHI* RHI, FQueueFunc QueueFunc)
		: RHI(RHI)
		, QueueFunc(QueueFunc)
		, Name(Name)
		, Event(CreateEvent(nullptr, false, false, nullptr))
		, Thread(FRunnableThread::Create(this, Name, 0, Priority))
	{}

	virtual ~FD3D12Thread()
	{
		bExit = true;
		SetEvent(Event);

		Thread->WaitForCompletion();
		delete Thread;

		CloseHandle(Event);
	}

	void Kick() const
	{
		SetEvent(Event);
	}

	void Join() const
	{
		Thread->WaitForCompletion();
	}

	uint32 GetThreadID() const
	{
		return Thread->GetThreadID();
	}

private:
	virtual uint32 Run() override
	{
	#if UE_TASK_TIMING_ENABLE
		UE::Tasks::Timing::DeclareThreadStage(UE::Tasks::Timing::EStageKind::CpuThread, Name);
	#endif

		while (!bExit)
		{
			// Process the queue until no more progress is made
			FD3D12DynamicRHI::FProcessResult Result;
			do { Result = (RHI->*QueueFunc)(); }
			while (EnumHasAllFlags(Result.Status, FD3D12DynamicRHI::EQueueStatus::Processed));

			WaitForSingleObject(Event, Result.WaitTimeout);
		}

		// Drain any remaining work in the queue
		while (EnumHasAllFlags((RHI->*QueueFunc)().Status, FD3D12DynamicRHI::EQueueStatus::Pending)) {}

		return 0;
	}

	FD3D12DynamicRHI* RHI;
	FQueueFunc QueueFunc;

	TCHAR const* const Name;

	bool bExit = false;

public:
	// Can't use FEvent here since we need to be able to get the underlying HANDLE
	// for the ID3D12Fences to signal via ID3D12Fence::SetEventOnCompletion().
	HANDLE const Event;

private:
	FRunnableThread* Thread = nullptr;
};

void FD3D12DynamicRHI::InitializeSubmissionPipe()
{
#if UE_TASK_TIMING_ENABLE
	if (ShouldTrackFlips())
	{
		ScheduledFenceThread = new FD3D12ScheduledFenceThread;
		FrameTimingThread = new FD3D12FrameTimingThread;
	}
#endif

	if (FPlatformProcess::SupportsMultithreading())
	{
#if D3D12_USE_INTERRUPT_THREAD
		InterruptThread = new FD3D12Thread(TEXT("RHIInterruptThread"), TPri_Highest, this, &FD3D12DynamicRHI::ProcessInterruptQueue);
#endif

#if D3D12_USE_SUBMISSION_THREAD
		bool bUseSubmissionThread = false;
		switch (CVarRHIUseSubmissionThread.GetValueOnAnyThread())
		{
		case 1: bUseSubmissionThread = FRHIGPUMask::All().HasSingleIndex(); break;
		case 2: bUseSubmissionThread = true; break;
		}

		// Currently RenderDoc can't make programmatic captures when we use a submission thread.
		bUseSubmissionThread &= !IRenderCaptureProvider::IsAvailable() || IRenderCaptureProvider::Get().CanSupportSubmissionThread();

		if (bUseSubmissionThread)
		{
			SubmissionThread = new FD3D12Thread(TEXT("RHISubmissionThread"), TPri_Highest, this, &FD3D12DynamicRHI::ProcessSubmissionQueue);
		}
#endif
	}

	// Initialize the timing structs in each queue, and the engine GPU profilers
	{
		TArray<FD3D12Payload*> Payloads;
		TArray<UE::RHI::GPUProfiler::FQueue> ProfilerQueues;

		ForEachQueue([&](FD3D12Queue& Queue)
		{
			FD3D12Payload* Payload = Payloads.Emplace_GetRef(Queue.AcquirePayload());
			Payload->Timing = CurrentTimingPerQueue.CreateNew(Queue);

			ProfilerQueues.Add(Queue.GetProfilerQueue());
		});

		UE::RHI::GPUProfiler::InitializeQueues(ProfilerQueues);
		SubmitPayloads(MoveTemp(Payloads));
	}
}

void FD3D12DynamicRHI::ShutdownSubmissionPipe()
{
	delete SubmissionThread;
	SubmissionThread = nullptr;

	delete InterruptThread;
	InterruptThread = nullptr;

	if (EopTask)
	{
		ProcessInterruptQueueUntil(EopTask);
		EopTask = nullptr;
	}

#if UE_TASK_TIMING_ENABLE
	delete FrameTimingThread;
	FrameTimingThread = nullptr;

	delete ScheduledFenceThread;
	ScheduledFenceThread = nullptr;
#endif
}

// A finalized set of command payloads. This type is used to implement the RHI command list submission API.
struct FD3D12FinalizedCommands : public IRHIPlatformCommandList, public TArray<FD3D12Payload*>
{};

FDynamicRHI::FRHIFinalizeContextsResult FD3D12DynamicRHI::RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args)
{
	checkf(Args.UploadContext == nullptr, TEXT("D3D12 RHI does not implement upload contexts."));

	auto FinalizeContext = [](FD3D12CommandContext* CmdContext, FD3D12FinalizedCommands& Result)
	{
		CmdContext->Finalize(Result);

		if (!CmdContext->IsDefaultContext())
		{
			CmdContext->ClearState();
			CmdContext->GetParentDevice()->ReleaseContext(CmdContext);
		}
	};

	FDynamicRHI::FRHIFinalizeContextsResult Result;
	for (ERHIPipeline Pipeline : MakeFlagsRange(ERHIPipeline::All))
	{
		if (FD3D12CommandContextBase* ContextBase = static_cast<FD3D12CommandContextBase*>(Args.Contexts[Pipeline]))
		{
			FD3D12FinalizedCommands FinalizedCommands;
			if (FD3D12CommandContextRedirector* Redirector = ContextBase->AsRedirector())
			{
				for (uint32 GPUIndex : Redirector->GetPhysicalGPUMask())
				{
					FinalizeContext(Redirector->GetSingleDeviceContext(GPUIndex), FinalizedCommands);
				}

				if (!Redirector->bIsDefaultContext)
				{
					delete Redirector;
				}
			}
			else
			{
				FinalizeContext(static_cast<FD3D12CommandContext*>(ContextBase), FinalizedCommands);
			}

			if (FinalizedCommands.Num())
			{
				Result.CommandLists[Pipeline] = new FD3D12FinalizedCommands(MoveTemp(FinalizedCommands));
			}
		}
	}

	return Result;
}

void FD3D12DynamicRHI::RHISubmitCommandLists(FRHISubmitCommandListsArgs&& Args)
{
	SubmitCommands(MakeArrayView(reinterpret_cast<FD3D12FinalizedCommands**>(Args.CommandLists.GetData()), Args.CommandLists.Num()));
}

void FD3D12DynamicRHI::SubmitCommands(TConstArrayView<FD3D12FinalizedCommands*> Commands)
{
	SCOPED_NAMED_EVENT_TEXT("CommandList_Submit", FColor::Magenta);

	TArray<FD3D12Payload*> AllPayloads;
	for (FD3D12FinalizedCommands* Payloads : Commands)
	{
	#if WITH_RHI_BREADCRUMBS
		TSharedPtr<FRHIBreadcrumbAllocatorArray> BreadcrumbAllocators {};
		if (Payloads->BreadcrumbAllocators.Num())
		{
			BreadcrumbAllocators = MakeShared<FRHIBreadcrumbAllocatorArray>(MoveTemp(Payloads->BreadcrumbAllocators));
		}

		for (FD3D12Payload* Payload : *Payloads)
		{
			Payload->BreadcrumbRange = Payloads->BreadcrumbRange;
			if (BreadcrumbAllocators.IsValid())
			{
				check(!Payload->BreadcrumbAllocators.IsValid());
				Payload->BreadcrumbAllocators = BreadcrumbAllocators;
			}
		}
	#endif

		AllPayloads.Append(MoveTemp(*Payloads));
		delete Payloads;
	}

	SubmitPayloads(MoveTemp(AllPayloads));
}

void FD3D12DynamicRHI::SubmitPayloads(TArray<FD3D12Payload*>&& Payloads)
{
	bool bHasSubmissions = false;
	TStaticArray<FD3D12PayloadGroup*, GD3D12MaxNumQueues> QueueGroups { InPlace, nullptr };

	for (FD3D12Payload* Payload : Payloads)
	{
	#if UE_TASK_TIMING_ENABLE
		if (TSharedPtr<FD3D12FlipRequest>& FlipRequest = Payload->FlipRequest)
		{
			FlipRequest->FlipCount = FlipRequest->FlipState->NextFlipCount++;
			FlipRequestsThisTimingFrame.Add(FlipRequest.ToSharedRef());
		}
	#endif

		FD3D12PayloadGroup*& Group = QueueGroups[Payload->Queue.GlobalQueueIndex];
		if (!Group)
		{
			Group = new FD3D12PayloadGroup(Payload->Queue);
		}

		Group->Add(Payload);
		bHasSubmissions = true;
	}

	if (bHasSubmissions)
	{
		for (FD3D12PayloadGroup* Group : QueueGroups)
		{
			if (Group)
			{
			#if UE_TASK_TIMING_ENABLE
				UE::Tasks::Timing::LaunchTask(Group->SubmissionHandle);
			#endif
				Group->Queue.PendingSubmission.Enqueue(Group);
			}
		}
	}

	if (SubmissionThread)
	{
		SubmissionThread->Kick();
	}
	else
	{
		// Since we're processing directly on the calling thread, we need to take a scope lock.
		// Multiple engine threads might be calling Submit().
		{
			FScopeLock Lock(&SubmissionCS);

			// Process the submission queue until no further progress is being made.
			while (EnumHasAnyFlags(ProcessSubmissionQueue().Status, EQueueStatus::Processed)) {}
		}
	}

	// Use this opportunity to pump the interrupt queue
	ProcessInterruptQueueUntil(nullptr);
}

static int32 GetMaxExecuteBatchSize(ED3D12QueueType QueueType)
{
	switch (QueueType)
	{
		case ED3D12QueueType::Direct:
			return std::max(1, GD3D12SubmissionMaxExecuteBatchSizeDirect);
		case ED3D12QueueType::Copy:
			return std::max(1, GD3D12SubmissionMaxExecuteBatchSizeCopy);
		case ED3D12QueueType::Async:
			return std::max(1, GD3D12SubmissionMaxExecuteBatchSizeAsync);
		default:
			// Need to add new queue type and CVar
			checkNoEntry();
			return std::numeric_limits<int32>::max();
	}
}

FD3D12DynamicRHI::FProcessResult FD3D12DynamicRHI::ProcessSubmissionQueue()
{
	SCOPED_NAMED_EVENT_TEXT("SubmissionQueue_Process", FColor::Turquoise);
	SCOPE_CYCLE_COUNTER(STAT_D3D12Submit);
	LLM_SCOPE_BYNAME(TEXT("RHIMisc/ProcessSubmissionQueue"));
	
	IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::ProcessSubmissionQueueEnter());

	FD3D12Queue::FPayloadArray PayloadsToHandDown;

	FProcessResult Result;

	auto FlushPayloads = [&PayloadsToHandDown, &Result, DynamicRHI = this](FD3D12PayloadGroup& Group, int32 MinPayloadsToFlush = 1)
	{
		if (PayloadsToHandDown.Num() >= MinPayloadsToFlush)
		{
			Result.Status |= EQueueStatus::Processed;
			DynamicRHI->FlushBatchedPayloads(PayloadsToHandDown, Group);
		}
	};

	bool bProgress;

	do
	{
		bProgress = false;
		EnumRemoveFlags(Result.Status, EQueueStatus::Pending);

		//
		// Fence values for FD3D12SyncPoint are determined on the submission thread,
		// where each queue has a monotonically incrementing fence value.
		//
		// We might receive work that waits on a sync point which has not yet been submitted
		// to the queue that will signal it, so we need to delay processing of those
		// payloads until the fence value is known.
		//

		// Process all queues (across all devices and adapters) to flush work.
		// Any sync point waits where the fence value is unknown will be left in the 
		// appropriate queue, to be processed the next time commands are submitted.
		ForEachQueue([&](FD3D12Queue& CurrentQueue)
		{
			while (FD3D12PayloadGroup** GroupPtr = CurrentQueue.PendingSubmission.Peek())
			{
				FD3D12PayloadGroup* Group = *GroupPtr;
				check(&Group->Queue == &CurrentQueue);

			#if UE_TASK_TIMING_ENABLE
				UE::Tasks::Timing::StartTask(Group->SubmissionHandle);
			#endif

				while (Group->Index < Group->Num())
				{
					FD3D12Payload* Payload = (*Group)[Group->Index];

					// Accumulate the list of fences to await, and their maximum values
					while (Payload->SyncPointsToWait.Index < Payload->SyncPointsToWait.Num())
					{
						FD3D12SyncPointRef& SyncPoint = Payload->SyncPointsToWait[Payload->SyncPointsToWait.Index];
						if (!SyncPoint->ResolvedFence.IsSet())
						{
							// Need to wait on a sync point, but the fence value has not been resolved yet
							// (no other payloads have signaled the sync point yet).
						
							// Skip processing this queue, and move on to the next. We will retry later when
							// further work is submitted, which may contain the sync point we need.
							Result.Status |= EQueueStatus::Pending;
							IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitYieldOnUnresolvedSyncPoint(CurrentQueue, Payload, SyncPoint));

							FlushPayloads(*Group);

						#if UE_TASK_TIMING_ENABLE
							UE::Tasks::Timing::PauseTask(Group->SubmissionHandle);
						#endif
							return;
						}

						Payload->AddQueueFenceWait(*SyncPoint->ResolvedFence);

						Payload->SyncPointsToWait.Index++;
						bProgress = true;
					}

					while (Payload->ManualFencesToWait.Index < Payload->ManualFencesToWait.Num())
					{
						FD3D12PayloadBase::FManualFence& ManualFence = Payload->ManualFencesToWait[Payload->ManualFencesToWait.Index];
						if (ManualFence.bHasSignalled != nullptr && !(*ManualFence.bHasSignalled))
						{
							// The CPU-side submit action for a manual fence has not happened yet.
							// Don't process this payload until that has, otherwise we can deadlock due to inversion of submission order.
							// Skip processing this queue, and move on to the next. We will retry later when
							// further work is submitted, which may contain the fence we need.
							Result.Status |= EQueueStatus::Pending;
							IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitYieldOnUnresolvedManualFence(CurrentQueue, Payload, ManualFence.Fence, ManualFence.Value));

							FlushPayloads(*Group);

						#if UE_TASK_TIMING_ENABLE
							UE::Tasks::Timing::PauseTask(Group->SubmissionHandle);
						#endif
							return;
						}

						Payload->ManualFencesToWait.Index++;
						bProgress = true;
					}

					// All necessary sync points have been resolved.
					Payload->SyncPointsToWait = {};
					Group->Index++;
					bProgress = true;

					check(!CurrentQueue.PayloadToSubmit);
					CurrentQueue.PayloadToSubmit = Payload;
					Result.Status |= EQueueStatus::Processed;

					CurrentQueue.FinalizePayload(false, *Group, PayloadsToHandDown);
					FlushPayloads(*Group, FD3D12Queue::MaxBatchedPayloads);
				}

				FlushPayloads(*Group);

			#if UE_TASK_TIMING_ENABLE
				UE::Tasks::Timing::EndTask(Group->SubmissionHandle);
			#endif

				CurrentQueue.PendingSubmission.Dequeue();
				delete Group;
			}
		});
	} while (bProgress);

#if PLATFORM_SUPPORTS_BINDLESS_RENDERING
	// Every queue, so updates left over by a queue that stops submitting still reach the heap.
	ForEachQueue([&](FD3D12Queue& CurrentQueue)
	{
		FD3D12BindlessResourceManager* BindlessResourceManager = CurrentQueue.Device->GetBindlessDescriptorManager().GetResourceManager();
		if (BindlessResourceManager && BindlessResourceManager->UsesLazyUpdates())
		{
			BindlessResourceManager->RetireCpuDescriptorUpdates(CurrentQueue);
		}
	});
#endif

#if ENABLE_RESIDENCY_MANAGEMENT
	if (D3D12UseResidencyTracker())
	{
		// After the kick, so a trim doesn't delay completion processing.
		for (uint32 GPUIndex : FRHIGPUMask::All())
		{
			GetAdapter().GetDevice(GPUIndex)->GetResidencyTracker().Tick();
		}
		// Wake up without submissions too, so residency can still trim and idle-evict.
		Result.WaitTimeout = FMath::Min(Result.WaitTimeout, FD3D12ResidencyTracker::TickIntervalMs);
	}
#endif // ENABLE_RESIDENCY_MANAGEMENT

	IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::ProcessSubmissionQueueExit(static_cast<uint8>(Result.Status)));
	return Result;
}

uint64 FD3D12Queue::FinalizePayload(bool bRequiresSignal, FD3D12PayloadGroup& Group, FPayloadArray& PayloadsToHandDown)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ExecuteCommandList);
	LLM_SCOPE_BYNAME(TEXT("RHIMisc/ExecuteCommandLists"));

	check(PayloadToSubmit && this == &PayloadToSubmit->Queue);
	check(PayloadToSubmit->SyncPointsToWait.Num() == 0);

	// Keep the latest fence value in the submitted payload.
	// The interrupt thread uses this to determine when work has completed.
	uint64 NextCompletionValue = Fence.NextCompletionValue;

#if UE_TASK_TIMING_ENABLE
	// Zero for an untracked group, which belongs to no frame and so finds no node.
	const uint64 FrameSerial = Group.SubmissionHandle.GetFrameSerial();

	if (StageId != UE::Tasks::Timing::NoStage)
	{
		auto CreateNode = [&]()
		{
			UE::Tasks::Timing::FNodeHandle Node = UE::Tasks::Timing::CreateNode(Group.SubmissionHandle, StageId);
			UE::Tasks::Timing::AddPrerequisite(Node, GetLastFinalizedNode(FrameSerial));

			PayloadToSubmit->GPUNodes.Add(Node);
			SetLastFinalizedNode(Node);
		};

		// Hold the incoming edge for each queue we must wait on until this queue's next GPU node,
		// along with the waits that queue had itself issued ahead of the signal, and no GPU node of its own covers yet.
		for (FD3D12Payload::FQueueFence& QueueFence : PayloadToSubmit->QueueFencesToWait)
		{
			HoldAwait({ QueueFence.Fence.OwnerQueue->GlobalQueueIndex, QueueFence.Value, QueueFence.Node });

			for (FD3D12AwaitedNode const& Held : QueueFence.HeldAwaits)
			{
				HoldAwait(Held);
			}
		}

		// Only command lists carry timestamps and only tracked groups belong to a frame, so any other payload mints no node.
		// Its waits stay held for the next payload that does.
		if (Group.SubmissionHandle && PayloadToSubmit->CommandListsToExecute.Num())
		{
			CreateNode();

			for (FD3D12AwaitedNode& Pending : PendingAwaits)
			{
				UE::Tasks::Timing::AddPrerequisite(PayloadToSubmit->GPUNodes[0], Pending.Node);
				Pending = {};
			}

			for (FD3D12CommandList* CommandList : PayloadToSubmit->CommandListsToExecute)
			{
				// Idle timestamps come in pairs (begin/end).
				check((CommandList->State.NumIdleTimestamps & 1) == 0);
				int32 NumIdleRegions = CommandList->State.NumIdleTimestamps / 2;

				for (int32 Index = 0; Index < NumIdleRegions; ++Index)
				{
					CreateNode();
				}
			}
		}

		PayloadToSubmit->CompletionNode = GetLastFinalizedNode(FrameSerial);

		// Waits still held were issued ahead of this payload's signal but hang on no GPU node yet. Empty whenever the payload minted nodes.
		for (FD3D12AwaitedNode const& Pending : PendingAwaits)
		{
			if (Pending.Node)
			{
				PayloadToSubmit->HeldAwaits.Add(Pending);
			}
		}

		if (PayloadToSubmit->FlipRequest)
		{
			PayloadToSubmit->FlipRequest->GPUCompleteHandle = GetLastFinalizedNode(FrameSerial);
			PayloadToSubmit->FlipRequest->HeldAwaits = PayloadToSubmit->HeldAwaits;
		}
	}
#endif

	// Set the fence/value pair into any sync points we need to signal.
	for (FD3D12SyncPointRef& SyncPoint : PayloadToSubmit->SyncPointsToSignal)
	{
		check(!SyncPoint->ResolvedFence.IsSet());
		IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitResolveSyncPoint(*this, PayloadToSubmit, SyncPoint, Fence.NextCompletionValue));
		SyncPoint->ResolvedFence.Emplace(Fence, NextCompletionValue
	#if UE_TASK_TIMING_ENABLE
			, GetLastFinalizedNode(FrameSerial)
			, PayloadToSubmit->HeldAwaits
	#endif
		);
	}

	PayloadToSubmit->CompletionFenceValue = NextCompletionValue;
	PayloadToSubmit->bAlwaysSignal |= bRequiresSignal;

#if PLATFORM_SUPPORTS_BINDLESS_RENDERING
	if (FD3D12BindlessResourceManager* BindlessResourceManager = Device->GetBindlessDescriptorManager().GetResourceManager())
	{
		BindlessResourceManager->FinalizePayload(*PayloadToSubmit);
	}
#endif

	if (PayloadToSubmit->RequiresQueueFenceSignal())
	{
		++Fence.NextCompletionValue;
	}

	PayloadsToHandDown.Add(PayloadToSubmit);
	PayloadToSubmit = nullptr;

	return NextCompletionValue;
}

void FD3D12DynamicRHI::UpdateReservedResources(FD3D12Payload* Payload)
{
	FD3D12Queue& Queue = Payload->Queue;

	// On some devices, some queues cannot perform tile remapping operations.
	// We can work around this limitation by running the remapping in lockstep on another queue:
	// - tile mapping queue waits for commands on this queue to finish
	// - tile mapping queue performs the commit/decommit operations
	// - this queue waits for tile mapping queue to finish
	// The extra sync is not required when the current queue is capable of the remapping operations.

	ID3D12CommandQueue* TileMappingQueue = (Queue.bSupportsTileMapping ? Queue.D3DCommandQueue : Queue.Device->TileMappingQueue).GetReference();
	FD3D12Fence& TileMappingFence = Queue.Device->TileMappingFence;

	const bool bCrossQueueSyncRequired = TileMappingQueue != Queue.D3DCommandQueue.GetReference();

	if (bCrossQueueSyncRequired)
	{
		// tile mapping queue waits for commands on this queue to finish
		Queue.D3DCommandQueue->Signal(TileMappingFence.D3DFence, ++TileMappingFence.LastSignaledValue);
		TileMappingQueue->Wait(TileMappingFence.D3DFence, TileMappingFence.LastSignaledValue);
	}

	for (const FD3D12CommitReservedResourceDesc& CommitDesc : Payload->ReservedResourcesToCommit)
	{
		checkf(CommitDesc.Resource, TEXT("FD3D12CommitReservedResourceDesc::Resource must be set"));
		CommitDesc.Resource->CommitReservedResource(TileMappingQueue, CommitDesc.CommitSizeInBytes);
	}

	if (bCrossQueueSyncRequired)
	{
		// this queue waits for tile mapping operations to finish
		TileMappingQueue->Signal(TileMappingFence.D3DFence, ++TileMappingFence.LastSignaledValue);
		Queue.D3DCommandQueue->Wait(TileMappingFence.D3DFence, TileMappingFence.LastSignaledValue);
	}
}

void FD3D12DynamicRHI::FlushBatchedPayloads(FD3D12Queue::FPayloadArray& PayloadsToSubmit, FD3D12PayloadGroup& Group)
{
	uint32 FirstPayload = 0, LastPayload = 0;

	auto Wait = [this](FD3D12Payload* Payload)
	{
		FD3D12Queue& Queue = Payload->Queue;

		// Wait for queue fences
		for (FD3D12PayloadBase::FQueueFence const& QueueFence : Payload->QueueFencesToWait)
		{
			Payload->EventStream.Emplace<UE::RHI::GPUProfiler::FEvent::FWaitFence>(
				  FPlatformTime::Cycles64()
				, QueueFence.Value
				, QueueFence.Fence.OwnerQueue->GetProfilerQueue()
			);

			IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitWaitQueueFence(Payload, Queue, *QueueFence.Fence.OwnerQueue, QueueFence.Value));
			VERIFYD3D12RESULT(Queue.D3DCommandQueue->Wait(QueueFence.Fence.D3DFence, QueueFence.Value));
		}

		// Wait for manual fences
		for (auto& [LocalFence, Value, bFenceSignalled] : Payload->ManualFencesToWait)
		{
			checkf(!bFenceSignalled.IsValid() || *bFenceSignalled, TEXT("The signal operation for a provided manual D3D12 fence has not yet happened."));
			IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitWaitManualFence(Payload, Queue, LocalFence, Value));
			VERIFYD3D12RESULT(Queue.D3DCommandQueue->Wait(LocalFence, Value));
		}
	};

	auto Flush = [&]()
	{
		if (FirstPayload == LastPayload)
			return;

		FD3D12Queue& Queue = PayloadsToSubmit[FirstPayload]->Queue;

		// Build SOA layout needed to call ExecuteCommandLists().
		TArray<FD3D12CommandList*, TInlineAllocator<128>> CommandLists;
		TArray<ID3D12CommandList*, TInlineAllocator<128>> D3DCommandLists;
#if ENABLE_RESIDENCY_MANAGEMENT
		TArray<FD3D12ResidencySet*, TInlineAllocator<128>> ResidencySets;
#endif

		uint64 Time = FPlatformTime::Cycles64();

		// Accumulate the command lists from the payload
		for (uint32 Index = FirstPayload; Index < LastPayload; ++Index)
		{
			FD3D12Payload* Payload = PayloadsToSubmit[Index];
			check(&Payload->Queue == &Queue);

			for (FD3D12CommandList* CommandList : Payload->CommandListsToExecute)
			{
				check(CommandList->IsClosed());
				CommandList->FlushProfilerEvents(Payload->EventStream, Time);

				D3DCommandLists.Add(CommandList->Interfaces.CommandList);

#if ENABLE_RESIDENCY_MANAGEMENT
				ResidencySets.Add(CommandList->FinalizeResidencySet());
#endif
			}
			CommandLists.Append(MoveTemp(Payload->CommandListsToExecute));
		}

		IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitPlatformCommandLists(
			Queue,
			MakeConstArrayView<FD3D12Payload*>(&PayloadsToSubmit[FirstPayload], LastPayload - FirstPayload),
			D3DCommandLists
		));

		const int32 MaxBatchSize = GetMaxExecuteBatchSize(Queue.QueueType);
		const int32 NumCommandLists = D3DCommandLists.Num();

	#if UE_TASK_TIMING_ENABLE
		// The GPU work in this batch hangs off the half of the group's node that ends here: one split per batch.
		UE::Tasks::Timing::FNodeHandle const SubmissionNode = Group.SubmissionHandle;
		UE::Tasks::Timing::SplitTask(Group.SubmissionHandle);

		for (uint32 Index = FirstPayload; Index < LastPayload; ++Index)
		{
			FD3D12Payload& Payload = *PayloadsToSubmit[Index];

			Payload.SubmissionNode = SubmissionNode;
			if (!Payload.GPUNodes.IsEmpty())
			{
				UE::Tasks::Timing::AddPrerequisite(Payload.GPUNodes[0], SubmissionNode);
			}
		}
	#endif

		for (int32 DispatchNum, Offset = 0; Offset < NumCommandLists; Offset += DispatchNum)
		{
			DispatchNum = FMath::Min(NumCommandLists - Offset, MaxBatchSize);

			extern int32 GD3D12MaxCommandsPerCommandList;
			if (GD3D12MaxCommandsPerCommandList > 0)
			{
				// Limit the dispatch group based on the total number of commands each command list contains, so that we
				// don't submit more than approx "GD3D12MaxCommandsPerCommandList" commands per call to ExecuteCommandLists().
				int32 Index = 0;
				for (int32 NumCommands = 0; Index < DispatchNum && NumCommands < GD3D12MaxCommandsPerCommandList; ++Index)
				{
					NumCommands += CommandLists[Offset + Index]->State.NumCommands;
				}

				DispatchNum = Index;
			}

			INC_DWORD_STAT(STAT_D3D12ExecutedCommandListBatches);
			INC_DWORD_STAT_BY(STAT_D3D12ExecutedCommandLists, DispatchNum);

#if ENABLE_RESIDENCY_MANAGEMENT
			if (D3D12UseResidencyTracker())
			{
				Queue.Device->GetResidencyTracker().PrepareExecute(Queue, MakeArrayView(&CommandLists[Offset], DispatchNum), PayloadsToSubmit[LastPayload - 1]->CompletionFenceValue);
			}
#endif // ENABLE_RESIDENCY_MANAGEMENT

			Queue.ExecuteCommandLists(
				MakeArrayView<ID3D12CommandList*>(&D3DCommandLists[Offset], DispatchNum)
#if ENABLE_RESIDENCY_MANAGEMENT
				, MakeArrayView<FD3D12ResidencySet*>(&ResidencySets[Offset], DispatchNum)
#endif
			);

#if LOG_EXECUTE_COMMAND_LISTS
			LogExecuteCommandLists(DispatchNum, &D3DCommandLists[Offset]);
#endif
		}

	#if UE_TASK_TIMING_ENABLE
		// Taken once the lists are on the queue, so a payload stamped earlier than its predecessor's BOP was waiting there, not still being submitted.
		const uint64 SubmitCycles = FPlatformTime::Cycles64();
		const uint64 ExecuteBatch = ++Queue.ExecuteBatchCounter;

		for (uint32 Index = FirstPayload; Index < LastPayload; ++Index)
		{
			PayloadsToSubmit[Index]->SubmitCycles = SubmitCycles;
			PayloadsToSubmit[Index]->ExecuteBatch = ExecuteBatch;
		}
	#endif

		// Release the FD3D12CommandList instances back to the parent device object pool.
		for (FD3D12CommandList* CommandList : CommandLists)
		{
			CommandList->Device->ReleaseCommandList(CommandList);
		}

		FirstPayload = LastPayload;
	};

	auto Signal = [this](FD3D12Payload* Payload)
	{
		FD3D12Queue& Queue = Payload->Queue;

		// Signal any manual fences
		for (auto& [ManualFence, Value, bFenceSignalled] : Payload->ManualFencesToSignal)
		{
			IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitSignalManualFence(Payload, Queue, ManualFence, Value));

			VERIFYD3D12RESULT(Queue.D3DCommandQueue->Signal(ManualFence, Value));
			if (bFenceSignalled)
			{
				*bFenceSignalled = true;
			}
		}

		// Signal the queue fence
		if (Payload->RequiresQueueFenceSignal())
		{
			check(Queue.Fence.LastSignaledValue < Payload->CompletionFenceValue);

			Payload->EventStream.Emplace<UE::RHI::GPUProfiler::FEvent::FSignalFence>(
				  FPlatformTime::Cycles64()
				, Payload->CompletionFenceValue
			);

			IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::SubmitSignalQueueFence(Payload, Queue, Payload->CompletionFenceValue));

			VERIFYD3D12RESULT(Queue.D3DCommandQueue->Signal(Queue.Fence.D3DFence, Payload->CompletionFenceValue));
			Queue.Fence.LastSignaledValue.store(Payload->CompletionFenceValue, std::memory_order_release);
		}

		if (Payload->EndFrameEvent.IsSet())
		{
			Payload->EndFrameEvent->CPUTimestamp = FPlatformTime::Cycles64();
			Payload->EventStream.Emplace<UE::RHI::GPUProfiler::FEvent::FFrameBoundary>(*Payload->EndFrameEvent);
		}

		// Submission of this payload is completed. Signal the submission event if one was provided.
		if (Payload->SubmissionEvent)
		{
			Payload->SubmissionEvent->DispatchSubsequents();
		}
	};

	FD3D12Queue* PrevQueue = nullptr;
	for (FD3D12Payload* Payload : PayloadsToSubmit)
	{
		if (PrevQueue != &Payload->Queue)
		{
			Flush();
			PrevQueue = &Payload->Queue;
		}

		Payload->Queue.PendingInterrupt.Enqueue(Payload);

		if (Payload->Timing.IsSet())
		{
			Flush();

			if (FD3D12Timing* LocalTiming = *Payload->Timing)
			{
				// Calibrate the GPU timestamp / clock, if the queue type supports calibration.
				if (TOptional<uint64> TimestampFrequency = Payload->Queue.GetTimestampFrequency())
				{
					LocalTiming->GPUFrequency = *TimestampFrequency;
					LocalTiming->GPUMicrosecondsScale = 1000000.0 / *TimestampFrequency;

					SCOPED_NAMED_EVENT(CalibrateClocks, FColor::Red);
					VERIFYD3D12RESULT(Payload->Queue.D3DCommandQueue->GetClockCalibration(&LocalTiming->GPUTimestamp, &LocalTiming->CPUTimestamp));
					QueryPerformanceFrequency(reinterpret_cast<LARGE_INTEGER*>(&LocalTiming->CPUFrequency));
				}
			}
		}

	#if UE_TASK_TIMING_ENABLE
		// The queue may stall on any of these ahead of the payload's lists, with nothing to time the stall, so the GPU node before them must not be closed across them.
		Payload->bIssuedOpaqueQueueWork = Payload->ManualFencesToWait.Num() > 0 || Payload->HasUpdateReservedResourcesWork() || Payload->HasPreExecuteWork();
	#endif

		if (Payload->HasWaitWork())
		{
			Flush();
			Wait(Payload);
		}

		if (Payload->HasUpdateReservedResourcesWork())
		{
			Flush();
			UpdateReservedResources(Payload);
		}

		if (Payload->HasPreExecuteWork())
		{
			Flush();
			Payload->PreExecute();
		}

		LastPayload++;

		if (Payload->HasSignalWork())
		{
			Flush();
			Signal(Payload);
		}
	}

	Flush();

	for (FD3D12Payload* Payload : PayloadsToSubmit)
	{
		// Only set this bool to true once we'll never touch the payload again on this thread.
		// This is because the bool hands ownership to the interrupt thread, which might delete the payload.
		Payload->bSubmitted = true;
	}

	PayloadsToSubmit.Reset();	

	if (InterruptThread)
	{
		InterruptThread->Kick();
	}
}

void FD3D12PayloadBase::AddQueueFenceWait(FD3D12ResolvedFence const& ResolvedFence)
{
	for (FQueueFence& QueueFence : QueueFencesToWait)
	{
		if (&QueueFence.Fence == &ResolvedFence.Fence)
		{
			if (ResolvedFence.Value > QueueFence.Value)
			{
				QueueFence.Value = ResolvedFence.Value;
			#if UE_TASK_TIMING_ENABLE
				QueueFence.Node = ResolvedFence.Node;
				QueueFence.HeldAwaits = ResolvedFence.HeldAwaits;
			#endif
			}
			return;
		}
	}

	QueueFencesToWait.Add({ ResolvedFence.Fence, ResolvedFence.Value
	#if UE_TASK_TIMING_ENABLE
		, ResolvedFence.Node
		, ResolvedFence.HeldAwaits
	#endif
	});
}

UE_TRACE_EVENT_BEGIN(Cpu, SyncPoint_Wait, NoSync)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, WaitingForName )
UE_TRACE_EVENT_END()

void FD3D12SyncPoint::Wait() const
{
	checkf(GraphEvent, TEXT("This sync point was not created with a CPU event. Cannot wait for completion on the CPU."));

	if (!GraphEvent->IsComplete())
	{
		// Block the calling thread until the graph event is signaled by the interrupt thread.
#if CPUPROFILERTRACE_ENABLED
		UE_TRACE_LOG_SCOPED_T(Cpu, SyncPoint_Wait, CpuChannel)
			<< SyncPoint_Wait.WaitingForName(*GetDebugName().ToString());
#endif // CPUPROFILERTRACE_ENABLED

		FD3D12DynamicRHI::GetD3DRHI()->ProcessInterruptQueueUntil(GraphEvent);
	}

	check(GraphEvent->IsComplete());
}

void FD3D12DynamicRHI::ProcessInterruptQueueUntil(FGraphEvent* GraphEvent)
{
	if (InterruptThread)
	{
		if (GraphEvent && !GraphEvent->IsComplete())
		{
			GraphEvent->Wait();
		}
	}
	else
	{
		// Use the current thread to process the interrupt queue until the sync point we're waiting for is signaled.
		// If GraphEvent is nullptr, process the queue until no further progress is made (assuming we can acquire the lock), then return.
		if (!GraphEvent || !GraphEvent->IsComplete())
		{
			// If we're waiting for a sync point, accumulate the idle time
			UE::Stats::FThreadIdleStats::FScopeIdle IdleScope(/* bIgnore = */GraphEvent == nullptr);

		Retry:
			if (InterruptCS.TryLock())
			{
				TGuardValue<uint32> Guard(InterruptThreadID, FPlatformTLS::GetCurrentThreadId());
				
				FProcessResult Result;
				do { Result = ProcessInterruptQueue(); }
				// If we have a sync point, keep processing until the sync point is signaled.
				// Otherwise, process until no more progress is being made.
				while (GraphEvent
					? !GraphEvent->IsComplete()
					: EnumHasAllFlags(Result.Status, EQueueStatus::Processed)
				);

				InterruptCS.Unlock();
			}
			else if (GraphEvent && !GraphEvent->IsComplete())
			{
				// Failed to get the lock. Another thread is processing the interrupt queue. Try again...
				FPlatformProcess::SleepNoStats(0);
				goto Retry;
			}
		}
	}
}

void FD3D12DynamicRHI::ProcessInterruptQueueOnGPUCrash(HRESULT D3DResult)
{
	// This function will not return.

	// We know this function was called due to a GPU crash, so let the thread know.
	GGPUD3DResult = D3DResult;
	GGPUCrashDetected.store(true);

	if (InterruptThread)
	{
		// Since we have an interrupt thread, allow it to process the GPU crash.
		// This is necessary so it can retrieve all the active payloads for resolving breadcrumbs.
		InterruptThread->Kick();

		// Wait for the interrupt thread to exit (which will never happen).
		InterruptThread->Join();
	}
	else
	{
		// If we have no interrupt thread, assume ownership on the current thread
		// (or block forever on the scope lock if multiple threads enter this function).
		FScopeLock Lock(&InterruptCS);
		TGuardValue<uint32> Guard(InterruptThreadID, FPlatformTLS::GetCurrentThreadId());

		while (true)
		{
			ProcessInterruptQueue();
		}
	}
}

bool FD3D12DynamicRHI::IsInInterruptThread() const
{
	uint32 ThisThreadID = FPlatformTLS::GetCurrentThreadId();

	// If we don't have a dedicated interrupt thread, the thread currently acting
	// as the interrupt thread is tracked via the InterruptThreadID field.

	if (InterruptThread)
	{
		return ThisThreadID == InterruptThread->GetThreadID();
	}
	else
	{
		return ThisThreadID == InterruptThreadID;
	}
}

D3D12_QUERY_DATA_PIPELINE_STATISTICS& operator += (D3D12_QUERY_DATA_PIPELINE_STATISTICS& LHS, D3D12_QUERY_DATA_PIPELINE_STATISTICS const& RHS)
{
	LHS.IAVertices	  += RHS.IAVertices;
	LHS.IAPrimitives  += RHS.IAPrimitives;
	LHS.VSInvocations += RHS.VSInvocations;
	LHS.GSInvocations += RHS.GSInvocations;
	LHS.GSPrimitives  += RHS.GSPrimitives;
	LHS.CInvocations  += RHS.CInvocations;
	LHS.CPrimitives	  += RHS.CPrimitives;
	LHS.PSInvocations += RHS.PSInvocations;
	LHS.HSInvocations += RHS.HSInvocations;
	LHS.DSInvocations += RHS.DSInvocations;
	LHS.CSInvocations += RHS.CSInvocations;
	return LHS;
}

FD3D12DynamicRHI::FProcessResult FD3D12DynamicRHI::ProcessInterruptQueue()
{
	SCOPED_NAMED_EVENT_TEXT("InterruptQueue_Process", FColor::Yellow);
	LLM_SCOPE_BYNAME(TEXT("RHIMisc/ProcessInterruptQueue"));

	IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::ProcessInterruptQueueEnter());

	// Timer that clamps each tick to prevent false positive GPU timeouts
	// when a debugger is attached and the process is broken.
	struct FTimer
	{
		uint64 Elapsed;
		uint64 Last;

		FTimer()
			: Elapsed(0)
			, Last(FPlatformTime::Cycles64())
		{}

		void Tick()
		{
			static const uint64 MaxDeltaCycles = uint64(1.0 / FPlatformTime::GetSecondsPerCycle64()); // 1 second
			uint64 Current = FPlatformTime::Cycles64();
			Elapsed += FMath::Min(MaxDeltaCycles, Current - Last);
			Last = Current;
		}
	} static Timer;

	Timer.Tick();

	auto CheckForDeviceRemoved = [this](FD3D12Queue& Queue)
	{
		// If we get an error code here, we can't pass it directly to VERIFYD3D12RESULT, because that expects DXGI_ERROR_DEVICE_REMOVED,
		// DXGI_ERROR_DEVICE_RESET etc. and wants to obtain the reason code itself by calling GetDeviceRemovedReason (again).
		HRESULT DeviceRemovedReason = Queue.Device->GetDevice()->GetDeviceRemovedReason();
		if (DeviceRemovedReason != S_OK)
		{
			TerminateOnGPUCrash(NullOpt);
		}
	};

	FProcessResult Result;
	ForEachQueue([&](FD3D12Queue& CurrentQueue)
	{
		while (FD3D12Payload** PayloadPtr = CurrentQueue.PendingInterrupt.Peek())
		{
			FD3D12Payload* Payload = *PayloadPtr;

			if (!Payload->bSubmitted)
				break;

			// Check for GPU completion
			uint64 CompletedFenceValue = CurrentQueue.Fence.D3DFence->GetCompletedValue();
			uint64 LastSignaledFenceValue = CurrentQueue.Fence.LastSignaledValue.load(std::memory_order_acquire);

			// If the GPU crashes or hangs, the driver will signal all fences to UINT64_MAX.
			if (CompletedFenceValue == UINT64_MAX)
			{
				CheckForDeviceRemoved(CurrentQueue);
			}

			if (CompletedFenceValue < Payload->CompletionFenceValue)
			{
				// Command list batch has not yet completed on this queue.
				// Ask the driver to wake this thread again when the required value is reached.
				if (InterruptThread && !CurrentQueue.Fence.bInterruptAwaited)
				{
					SCOPED_NAMED_EVENT_TEXT("SetEventOnCompletion", FColor::Red);
					VERIFYD3D12RESULT(CurrentQueue.Fence.D3DFence->SetEventOnCompletion(Payload->CompletionFenceValue, InterruptThread->Event));
					CurrentQueue.Fence.bInterruptAwaited = true;
				}

				// Skip processing this queue and move on to the next.
				Result.Status |= EQueueStatus::Pending;

				// Detect a hung GPU
				if (!Payload->SubmissionTime.IsSet() && LastSignaledFenceValue >= Payload->CompletionFenceValue)
				{
					//
					// Keep track of the first time we've checked for completion on the interrupt thread.
					// We set this here to avoid false positives when a debugger is attached. If we'd set this on the submission thread, it
					// is possible for the title to be paused by the debugger after the time is set but before the payload has reached the GPU.
					//
					Payload->SubmissionTime = Timer.Elapsed;
				}

				if (Payload->SubmissionTime.IsSet() && Payload->SubmissionTime != TNumericLimits<uint64>::Max())
				{
					static const double CyclesPerSecond = 1.0 / FPlatformTime::GetSecondsPerCycle64();
					const uint64 TimeoutCycles = FMath::TruncToInt64(GD3D12SubmissionTimeout * CyclesPerSecond);

					uint64 ElapsedCycles = Timer.Elapsed - Payload->SubmissionTime.GetValue();

					if (ElapsedCycles > TimeoutCycles)
					{
						// The last submission on this pipe did not complete within the timeout period. Assume the GPU has hung.
						HandleGpuTimeout(Payload, ElapsedCycles * FPlatformTime::GetSecondsPerCycle64());

						// Set to int max to indicate we've already reported the timeout for this payload.
						Payload->SubmissionTime = TNumericLimits<uint64>::Max();
					}
					else
					{
						// Adjust the event wait timeout to cause the interrupt thread to wake automatically when
						// the timeout for this payload is reached, assuming it hasn't been woken by the GPU already.
						uint64 RemainingCycles = TimeoutCycles - ElapsedCycles;
						uint32 RemainingMilliseconds = FMath::TruncToInt(RemainingCycles * FPlatformTime::GetSecondsPerCycle64() * 1000.0);
						Result.WaitTimeout = FMath::Min(Result.WaitTimeout, RemainingMilliseconds);
					}
				}
				break;
			}

			// At this point, the current command list has completed on the GPU.
			CurrentQueue.Fence.bInterruptAwaited = false;
			CurrentQueue.PendingInterrupt.Dequeue();
			Result.Status |= EQueueStatus::Processed;

			IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::InterruptQueueFenceSignaled(CurrentQueue, Payload, CompletedFenceValue, LastSignaledFenceValue));

		#if UE_TASK_TIMING_ENABLE
			UE::Tasks::Timing::FNodeHandle InterruptNode = UE::Tasks::Timing::CreateNode(Payload->SubmissionNode);
			UE::Tasks::Timing::StartTask(InterruptNode);

			// The completion node also links a payload without GPU work of its own (e.g. an end-of-pipe signal) to the GPU work its fence waited for.
			UE::Tasks::Timing::AddPrerequisite(InterruptNode, Payload->SubmissionNode);
			UE::Tasks::Timing::AddPrerequisite(InterruptNode, Payload->CompletionNode);

			for (FD3D12AwaitedNode const& Held : Payload->HeldAwaits)
			{
				UE::Tasks::Timing::AddPrerequisite(InterruptNode, Held.Node);
			}

			ON_SCOPE_EXIT
			{
				UE::Tasks::Timing::EndTask(InterruptNode);
			};

			bool bFirst = true;
			TOptional<uint64> LastTime;
			int32 NodeIndex = 0;

			// A node still open on this queue ends at its own BOP if the queue may have stalled after it on something untimed (a manual fence
			// wait such as the present hold, an opaque queue operation, or a present), if work outside the DAG ran after it, or if its timing frame is closing.
			if (Payload->bIssuedOpaqueQueueWork || Payload->FlipRequest || Payload->bClosesTimingFrame
				|| (Payload->GPUNodes.IsEmpty() && !Payload->QuerySegments.IsEmpty()))
			{
				CurrentQueue.FlushPendingClose();
			}
			else if (CurrentQueue.PendingClose.Node)
			{
				// Waits on other queues are timed by when the awaited work finished, so the next node can tell waiting from latency.
				for (FD3D12PayloadBase::FQueueFence const& QueueFence : Payload->QueueFencesToWait)
				{
					FD3D12Queue* const Owner = QueueFence.Fence.OwnerQueue;
					if (Owner == &CurrentQueue)
					{
						continue;
					}

					const TOptional<uint64> Finished = Owner->FindRetiredFence(QueueFence.Value);
					if (!Finished)
					{
						// Untimed (no timestamps there, or not retired yet on this thread): the gap stays slack.
						CurrentQueue.FlushPendingClose();
						break;
					}

					CurrentQueue.PendingClose.AwaitedCycles = FMath::Max(CurrentQueue.PendingClose.AwaitedCycles, *Finished);
				}
			}
		#endif

			for (FD3D12QueryHeapSegment& Segment : Payload->QuerySegments)
			{
				uint32        IndexBase  = 0;
				uint32 const  ResultSize = Segment.Heap->GetResultSize();
				uint8  const* ResultPtr  = Segment.Heap->GetResultPtr();

			#if D3D12RHI_PLATFORM_HAS_CPU_QUERY_RESOLVE
				if (!ResultPtr)
				{
					// No Results buffer - Resolve on CPU

					static TArray<uint8> Memory;

					ID3D12Device15* Device15 = CurrentQueue.Device->GetParentAdapter()->GetD3DDevice15();
					check(Device15);
					
					uint32 NumQueries = Segment.Range.End - Segment.Range.Start;
					Memory.SetNumUninitialized(NumQueries * ResultSize, EAllowShrinking::No);

					VERIFYD3D12RESULT(Device15->ResolveQueryData(
						Segment.Heap->GetD3DQueryHeap(),
						Segment.Heap->QueryType,
						Segment.Range.Start,
						NumQueries,
						Memory.GetData()
					));

					IndexBase = Segment.Range.Start;
					ResultPtr = Memory.GetData();
				}
			#endif

				for (FD3D12QueryLocation& Query : Segment.Locations)
				{
					void const* const Source = ResultPtr + (Query.Index - IndexBase) * ResultSize;
					void      * const Target = Query.GetTarget();

					if (Target)
					{
						FMemory::Memcpy(Target, Source, ResultSize);
					}

					switch (Query.Type)
					{
				#if D3D12RHI_ENABLE_PIPELINE_STATISTICS
					case ED3D12QueryType::PipelineStats:
						if (!Target)
						{
							// Pipeline stats queries without targets are the ones that surround whole command lists.
							CurrentQueue.Timing->PipelineStats += *static_cast<D3D12_QUERY_DATA_PIPELINE_STATISTICS const*>(Source);
						}
						break;
				#endif

					case ED3D12QueryType::TimestampMicroseconds:
					case ED3D12QueryType::TimestampRaw:
						check(Target);
						if (Query.Type == ED3D12QueryType::TimestampMicroseconds)
						{
							// Convert to microseconds
							*static_cast<uint64*>(Target) = FPlatformMath::TruncToInt(double(*static_cast<uint64*>(Target)) * CurrentQueue.Timing->GPUMicrosecondsScale);
						}
						break;

					case ED3D12QueryType::ProfilerTimestampTOP:
					case ED3D12QueryType::ProfilerTimestampTOP_Idle:
					case ED3D12QueryType::ProfilerTimestampBOP:
					case ED3D12QueryType::ProfilerTimestampBOP_Idle:
						{
							// Convert from GPU timestamp to CPU timestamp (relative to FPlatformTime::Cycles64())
							check(Target);
							uint64& Value = *static_cast<uint64*>(Target);

							if (Value < CurrentQueue.Timing->GPUTimestamp)
							{
								// A result behind the calibration point would underflow the unsigned conversion below.
								Value = CurrentQueue.Timing->GPUTimestamp;
							}

							uint64 GPUDelta = Value - CurrentQueue.Timing->GPUTimestamp;
							uint64 CPUDelta = (GPUDelta * CurrentQueue.Timing->CPUFrequency) / CurrentQueue.Timing->GPUFrequency;

							Value = CPUDelta + CurrentQueue.Timing->CPUTimestamp;

						#if UE_TASK_TIMING_ENABLE
							if (!Payload->GPUNodes.IsEmpty())
							{
								check(NodeIndex < Payload->GPUNodes.Num());

								switch (Query.Type)
								{
								case ED3D12QueryType::ProfilerTimestampTOP:
									if (bFirst)
									{
										const uint64 Start = CurrentQueue.ClampTimestamp(Value);
										uint64 NodeStart = Start;

										// This payload's lists were already queued when the open node finished, so the queue went straight on to them,
										// unless it waited for another queue's work. Either way the time between is work, apart from any such wait.
										FD3D12Queue::FPendingClose& Pending = CurrentQueue.PendingClose;
										if (Pending.Node
											&& UE::Tasks::Timing::FNodeHandle::SameFrame(Pending.Node, Payload->GPUNodes[0])
											&& (Payload->ExecuteBatch == Pending.Batch || Payload->SubmitCycles <= Pending.End))
										{
											if (Pending.AwaitedCycles <= Pending.End)
											{
												// Nothing left to wait for: the open node ends where this one starts.
												Pending.End = Start;
											}
											else
											{
												// The wait for the other queue stays slack; the latency after its work finished is this node's.
												NodeStart = FMath::Clamp(Pending.AwaitedCycles, Pending.End, Start);
											}
										}
										CurrentQueue.FlushPendingClose();

										UE::Tasks::Timing::SetStartTime(Payload->GPUNodes[NodeIndex], NodeStart);
										bFirst = false;
									}
									break;

								case ED3D12QueryType::ProfilerTimestampBOP_Idle:
									UE::Tasks::Timing::SetEndTime(Payload->GPUNodes[NodeIndex++], CurrentQueue.ClampTimestamp(Value));
									break;

								case ED3D12QueryType::ProfilerTimestampTOP_Idle:
									UE::Tasks::Timing::SetStartTime(Payload->GPUNodes[NodeIndex], CurrentQueue.ClampTimestamp(Value));
									break;

								case ED3D12QueryType::ProfilerTimestampBOP:
									LastTime = Value;
									break;
								}
							}
						#endif
						}
						break;
					}
				}
			}

		#if UE_TASK_TIMING_ENABLE
			if (!Payload->GPUNodes.IsEmpty())
			{
				// Every command list opens with a TOP, closes with a BOP, and resolves both into its own payload. A node left untimed would read as an enormous gap in the slack.
				check(!bFirst && LastTime.IsSet());
				check(NodeIndex == Payload->GPUNodes.Num() - 1);
				check(!CurrentQueue.PendingClose.Node);

				// Left open for the next node on this queue to close; see FD3D12Queue::PendingClose.
				CurrentQueue.PendingClose = { Payload->GPUNodes.Last(), CurrentQueue.ClampTimestamp(*LastTime), Payload->ExecuteBatch };
			}

			if (Payload->FlipRequest)
			{
				Payload->FlipRequest->GPUCompleteTimestamp = CurrentQueue.PreviousTimestamp;
			}

			CurrentQueue.RecordRetiredFence(Payload->CompletionFenceValue, CurrentQueue.PreviousTimestamp);
		#endif

			if (!Payload->EventStream.IsEmpty())
			{
				check(CurrentQueue.Timing);
				CurrentQueue.Timing->EventStream.Append(MoveTemp(Payload->EventStream));
			}

			if (Payload->Timing.IsSet())
			{
				// Switch the new timing struct into the queue. This redirects timestamp results to separate each frame's work.
				CurrentQueue.Timing = Payload->Timing.GetValue();
			}

			// Signal the CPU events of all sync points associated with this batch.
			for (FD3D12SyncPointRef& SyncPoint : Payload->SyncPointsToSignal)
			{
				if (SyncPoint->GraphEvent)
				{
					SyncPoint->GraphEvent->DispatchSubsequents();
				}
			}

			// We're done with this payload now.

			// GPU resources the payload is holding a reference to will be cleaned up here.
			// E.g. command list allocators, which get recycled on the parent device.
			CurrentQueue.ReleasePayload(Payload);
		}

		CheckForDeviceRemoved(CurrentQueue);
	});

	if (GGPUCrashDetected.load())
	{
		// If this was set by ProcessInterruptQueueOnGPUCrash, we know a crash was detected, so process it immediately. We can't always rely on
		// queue processing to catch it, as GetDeviceRemovedReason sometimes returns S_OK despite an earlier API call having reported a lost device.
		TerminateOnGPUCrash(GGPUD3DResult);
	}

	IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::ProcessInterruptQueueExit(static_cast<uint8>(Result.Status)));
	return Result;
}

FD3D12PayloadBase::FD3D12PayloadBase(FD3D12Queue& Queue)
	: Queue(Queue)
	, EventStream(Queue.GetProfilerQueue())
{
}

FD3D12PayloadBase::~FD3D12PayloadBase()
{
	for (FD3D12CommandAllocator* Allocator : AllocatorsToRelease)
	{
		Queue.Device->ReleaseCommandAllocator(Allocator);
	}
}

void FD3D12PayloadBase::ResetForReuse()
{
	for (FD3D12CommandAllocator* Allocator : AllocatorsToRelease)
	{
		Queue.Device->ReleaseCommandAllocator(Allocator);
	}
	AllocatorsToRelease.Reset();

	SyncPointsToWait.Reset();
	SyncPointsToWait.Index = 0;
	QueueFencesToWait.Reset();
	ManualFencesToWait.Reset();
	ManualFencesToWait.Index = 0;

	ReservedResourcesToCommit.Reset();

	bAlwaysSignal = false;
	bSubmitted = false;

	PreExecuteCallback = nullptr;

	CommandListsToExecute.Reset();

	ManualFencesToSignal.Reset();
	SyncPointsToSignal.Reset();
	CompletionFenceValue = 0;

#if UE_TASK_TIMING_ENABLE
	GPUNodes.Reset();
	SubmissionNode = nullptr;
	CompletionNode = nullptr;
	HeldAwaits.Reset();
	FlipRequest.Reset();
	SubmitCycles = 0;
	ExecuteBatch = 0;
	bIssuedOpaqueQueueWork = false;
	bClosesTimingFrame = false;
#endif

	SubmissionEvent = nullptr;
	SubmissionTime.Reset();
	Timing.Reset();

	QuerySegments.Reset();

#if WITH_RHI_BREADCRUMBS
	BreadcrumbRange = {};
	BreadcrumbAllocators.Reset();
#endif

	// The interrupt thread normally moves the events out. Destroy any that remain so they are not replayed on reuse.
	if (!EventStream.IsEmpty())
	{
		UE::RHI::GPUProfiler::FEventStream Discard(MoveTemp(EventStream));
	}
	EndFrameEvent.Reset();
}

FD3D12Payload* FD3D12Queue::AcquirePayload()
{
	if (FD3D12Payload* Payload = ObjectPool.Payloads.Pop())
	{
		// Recycled payloads are reported as newly created so render tracing sees a fresh payload.
		IF_RENDER_TRACING_ENABLED(RenderTracing::D3D12::PayloadCreated(Payload, *this));
		return Payload;
	}

	return new FD3D12Payload(*this);
}

void FD3D12Queue::ReleasePayload(FD3D12Payload* Payload)
{
	check(&Payload->Queue == this);

	if (GD3D12SubmissionPoolPayloads)
	{
		Payload->ResetForReuse();
		ObjectPool.Payloads.Push(Payload);
	}
	else
	{
		delete Payload;
	}
}

void FD3D12PayloadBase::PreExecute()
{
	if (PreExecuteCallback)
	{
		PreExecuteCallback(Queue.D3DCommandQueue);
	}
}

void FD3D12DynamicRHI::ProcessTimestamps(FD3D12TimingArray const& TimingPerQueue)
{
	{
		TArray<UE::RHI::GPUProfiler::FEventStream, TInlineAllocator<GD3D12MaxNumQueues>> Streams;
		for (auto const& Timing : TimingPerQueue)
		{
			Streams.Add(MoveTemp(Timing->EventStream));
		}
		UE::RHI::GPUProfiler::ProcessEvents(Streams);
	}

#if D3D12RHI_ENABLE_PIPELINE_STATISTICS
	D3D12_QUERY_DATA_PIPELINE_STATISTICS PipelineStats{};
	for (auto const& Current : TimingPerQueue)
	{
		PipelineStats += Current->PipelineStats;
	}

	SET_DWORD_STAT(STAT_D3D12RHI_IAVertices   , PipelineStats.IAVertices   );
	SET_DWORD_STAT(STAT_D3D12RHI_IAPrimitives , PipelineStats.IAPrimitives );
	SET_DWORD_STAT(STAT_D3D12RHI_VSInvocations, PipelineStats.VSInvocations);
	SET_DWORD_STAT(STAT_D3D12RHI_GSInvocations, PipelineStats.GSInvocations);
	SET_DWORD_STAT(STAT_D3D12RHI_GSPrimitives , PipelineStats.GSPrimitives );
	SET_DWORD_STAT(STAT_D3D12RHI_CInvocations , PipelineStats.CInvocations );
	SET_DWORD_STAT(STAT_D3D12RHI_CPrimitives  , PipelineStats.CPrimitives  );
	SET_DWORD_STAT(STAT_D3D12RHI_PSInvocations, PipelineStats.PSInvocations);
	SET_DWORD_STAT(STAT_D3D12RHI_HSInvocations, PipelineStats.HSInvocations);
	SET_DWORD_STAT(STAT_D3D12RHI_DSInvocations, PipelineStats.DSInvocations);
	SET_DWORD_STAT(STAT_D3D12RHI_CSInvocations, PipelineStats.CSInvocations);
#endif
}
