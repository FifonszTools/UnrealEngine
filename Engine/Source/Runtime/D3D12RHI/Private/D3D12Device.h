// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
D3D12Device.h: D3D12 Device Interfaces
=============================================================================*/

#pragma once

#include "RHIBreadcrumbs.h"
#include "RHIDiagnosticBuffer.h"

#include "D3D12BindlessDescriptors.h"
#include "D3D12CommandContext.h"
#include "D3D12Descriptors.h"
#include "D3D12Query.h"
#include "D3D12Queue.h"
#include "D3D12Resources.h"
#include "D3D12Submission.h"

#include "Containers/LruCache.h"
#include "Containers/SpscQueue.h"
#include "Containers/MpscQueue.h"

class FD3D12Device;
class FD3D12DynamicRHI;
class FD3D12Buffer;
class FD3D12Queue;
class FD3D12ExplicitDescriptorHeapCache;
class FD3D12RayTracingPipelineCache;
struct FD3D12RayTracingPipelineInfo;

//
// Diagnostic buffer, backed by a virtual heap. Stays accessible after a GPU crash to allow readback of diagnostic messages.
// Also used to track the progress of the GPU via breadcrumb markers.
//
class FD3D12DiagnosticBuffer : public FRHIDiagnosticBuffer
{
private:

	TRefCountPtr<FD3D12Heap> Heap;
	TRefCountPtr<FD3D12Resource> Resource;

	D3D12_GPU_VIRTUAL_ADDRESS GpuAddress = 0;
	D3D12_GPU_VIRTUAL_ADDRESS ToGPUAddress(void* Ptr) const
	{
		return GpuAddress + (uintptr_t(Ptr) - uintptr_t(Data));
	}

public:
	FD3D12DiagnosticBuffer(FD3D12Queue& Queue);
	~FD3D12DiagnosticBuffer();

	D3D12_GPU_VIRTUAL_ADDRESS GetGPUQueueData     () const { return ToGPUAddress(Data); }

#if WITH_RHI_BREADCRUMBS
	D3D12_GPU_VIRTUAL_ADDRESS GetGPUQueueMarkerIn () const { return ToGPUAddress(&Data->MarkerIn ); }
	D3D12_GPU_VIRTUAL_ADDRESS GetGPUQueueMarkerOut() const { return ToGPUAddress(&Data->MarkerOut); }

	uint32 ReadMarkerIn () const { return Data->MarkerIn;  }
	uint32 ReadMarkerOut() const { return Data->MarkerOut; }
#endif

	bool IsValid() const { return Resource.IsValid(); }
};

// Encapsulates the state required for tracking GPU queue performance across a frame.
class FD3D12Timing
{
public:
	FD3D12Queue& Queue;

#if D3D12RHI_ENABLE_PIPELINE_STATISTICS
	D3D12_QUERY_DATA_PIPELINE_STATISTICS PipelineStats {};
#endif

	// Timer calibration data
	uint64 GPUFrequency = 0, GPUTimestamp = 0;
	uint64 CPUFrequency = 0, CPUTimestamp = 0;

	// 1000000.0 / GPUFrequency, for timestamp query conversion
	double GPUMicrosecondsScale = 0.0;

	UE::RHI::GPUProfiler::FEventStream EventStream;

	FD3D12Timing(FD3D12Queue& Queue);
};

// The payloads for one queue from a single SubmitPayloads call.
struct FD3D12PayloadGroup : public TArray<FD3D12Payload*>
{
	FD3D12Queue& Queue;
	int32 Index = 0;
#if UE_TASK_TIMING_ENABLE
	UE::Tasks::Timing::FNodeHandle SubmissionHandle;
#endif

	FD3D12PayloadGroup(FD3D12Queue& Queue)
		: Queue(Queue)
	{}
};

// Encapsulates a single D3D command queue, and maintains the 
// state required by the submission thread for managing the queue.
class FD3D12Queue final
{
public:
	void CleanupResources();

	FD3D12Device* const Device;
	ED3D12QueueType const QueueType;
	int32 const GlobalQueueIndex; // Unique ID across all queues and devices

	// The underlying D3D queue object
	TRefCountPtr<ID3D12CommandQueue> D3DCommandQueue;

	// A single D3D fence to manage completion of work on this queue
	FD3D12Fence Fence;

	TMpscQueue<FD3D12PayloadGroup*> PendingSubmission; // Mpsc because FD3D12CopyScope submits directly from threads other than the RHI thread
	TSpscQueue<FD3D12Payload*> PendingInterrupt;

	FD3D12Payload* PayloadToSubmit  = nullptr;

	// A pool of reusable command list/allocator/context/payload objects
	struct
	{
		TD3D12ObjectPool<FD3D12ContextCommon   > Contexts;
		TD3D12ObjectPool<FD3D12CommandAllocator> Allocators;
		TD3D12ObjectPool<FD3D12CommandList     > Lists;
		TD3D12ObjectPool<FD3D12Payload         > Payloads;
	} ObjectPool;

	// Returns an empty payload for this queue, recycled from the pool when possible. Callable from any thread.
	FD3D12Payload* AcquirePayload();

	// Resets a completed payload and returns it to the pool, or deletes it when pooling is disabled (r.D3D12.Submission.PoolPayloads).
	void ReleasePayload(FD3D12Payload* Payload);

	// The active timing struct on this queue. Updated / accessed by the interrupt thread.
	FD3D12Timing* Timing = nullptr;

	TUniquePtr<FD3D12DiagnosticBuffer> DiagnosticBuffer;

#if D3D12_RHI_RAYTRACING
	FD3D12Buffer* RayTracingDispatchRaysDescBuffer = nullptr;
#endif

	// On some hardware, some auxiliary queue types may not support tile mapping and a separate queue must be used
	bool bSupportsTileMapping = true;

	static constexpr uint32 MaxBatchedPayloads = 128;
	using FPayloadArray = TArray<FD3D12Payload*, TInlineAllocator<MaxBatchedPayloads>>;

	// Batches the current payload's command lists, returning the latest fence value signaled for this queue.
	uint64 FinalizePayload(bool bRequiresSignal, FD3D12PayloadGroup& Group, FPayloadArray& PayloadsToHandDown);

#if UE_TASK_TIMING_ENABLE
	const UE::Tasks::Timing::FStageId StageId;

	// Newest GPU node per frame. Cross-frame edges are dropped, so one chain per frame
	// keeps a node from another frame, interleaved into the queue, from breaking it.
	TStaticArray<UE::Tasks::Timing::FNodeHandle, UE::Tasks::Timing::FrameRingDepth> LastFinalizedNodes { InPlace };

	UE::Tasks::Timing::FNodeHandle GetLastFinalizedNode(uint64 FrameSerial) const
	{
		UE::Tasks::Timing::FNodeHandle Node = LastFinalizedNodes[uint32(FrameSerial % UE::Tasks::Timing::FrameRingDepth)];
		return Node.GetFrameSerial() == FrameSerial ? Node : UE::Tasks::Timing::FNodeHandle();
	}

	void SetLastFinalizedNode(UE::Tasks::Timing::FNodeHandle Node)
	{
		if (Node)
		{
			// A node older than the slot's own (a frame that has left the ring) must not evict it.
			UE::Tasks::Timing::FNodeHandle& Slot = LastFinalizedNodes[uint32(Node.GetFrameSerial() % UE::Tasks::Timing::FrameRingDepth)];
			if (Node.GetFrameSerial() >= Slot.GetFrameSerial())
			{
				Slot = Node;
			}
		}
	}

	// Cross-queue waits not yet attached to a GPU node, indexed by the awaited queue's GlobalQueueIndex.
	// Only tracked payloads with command lists mint nodes, so waits in any other payload are held for the next one that does.
	TStaticArray<FD3D12AwaitedNode, GD3D12MaxNumQueues> PendingAwaits { InPlace };

	// The highest awaited value per queue implies the rest. A wait on this queue's own fence is implied by the chain.
	void HoldAwait(FD3D12AwaitedNode const& Awaited)
	{
		if (Awaited.Node && Awaited.QueueIndex != GlobalQueueIndex)
		{
			FD3D12AwaitedNode& Pending = PendingAwaits[Awaited.QueueIndex];
			if (!Pending.Node || Awaited.Value > Pending.Value)
			{
				Pending = Awaited;
			}
		}
	}

	// Monotonic floor for every timestamp this queue writes to a node.
	uint64 PreviousTimestamp = 0;

	uint64 ClampTimestamp(uint64 Cycles)
	{
		PreviousTimestamp = FMath::Max(Cycles, PreviousTimestamp);
		return PreviousTimestamp;
	}

	// Numbers FlushBatchedPayloads' ExecuteCommandLists batches. Submission thread only.
	uint64 ExecuteBatchCounter = 0;

	// The newest GPU node whose end is not yet written. On a busy queue a node ends where the next one starts, so the drain and restart
	// between payloads counts as the first node's work rather than as slack. A wait, a present, or the end of the timing frame closes it
	// at its own BOP instead. Interrupt thread only, like PreviousTimestamp.
	struct FPendingClose
	{
		UE::Tasks::Timing::FNodeHandle Node;
		uint64 End   = 0;
		uint64 Batch = 0;

		// When the latest work on other queues that this queue has since been told to wait for had finished.
		uint64 AwaitedCycles = 0;
	};
	FPendingClose PendingClose;

	// When this queue had finished the work up to each recently retired fence value (its newest timestamp as the value retired), oldest first.
	// Lets another queue's wait on this one be split into time spent waiting for that work and latency after it. Interrupt thread only.
	struct FRetiredFence
	{
		uint64 Value  = 0;
		uint64 Cycles = 0;
	};
	static constexpr uint32 NumRetiredFences = 64;
	TStaticArray<FRetiredFence, NumRetiredFences> RetiredFences { InPlace };
	uint32 RetiredFenceCount = 0;

	void RecordRetiredFence(uint64 Value, uint64 Cycles)
	{
		if (RetiredFenceCount > 0)
		{
			FRetiredFence& Newest = RetiredFences[(RetiredFenceCount - 1) % NumRetiredFences];
			if (Newest.Value == Value)
			{
				// Payloads that don't signal retire with the next one that does, which finished the work last.
				Newest.Cycles = Cycles;
				return;
			}
		}

		RetiredFences[RetiredFenceCount++ % NumRetiredFences] = { Value, Cycles };
	}

	// When the work up to Value had finished, if this queue writes timestamps and has retired it.
	TOptional<uint64> FindRetiredFence(uint64 Value) const
	{
		if (StageId == UE::Tasks::Timing::NoStage || RetiredFenceCount == 0
			|| RetiredFences[(RetiredFenceCount - 1) % NumRetiredFences].Value < Value)
		{
			return {};
		}

		// The oldest retained value at or beyond Value; for a value older than the ring, an upper bound.
		const uint32 Oldest = RetiredFenceCount > NumRetiredFences ? RetiredFenceCount - NumRetiredFences : 0;
		uint32 At = RetiredFenceCount - 1;
		while (At > Oldest && RetiredFences[(At - 1) % NumRetiredFences].Value >= Value)
		{
			--At;
		}
		return RetiredFences[At % NumRetiredFences].Cycles;
	}

	void FlushPendingClose()
	{
		if (PendingClose.Node)
		{
			UE::Tasks::Timing::SetEndTime(PendingClose.Node, PendingClose.End);
			PendingClose = FPendingClose();
		}
	}

#endif

	// Call the underlying ID3D12Queue::ExecuteCommandLists function
	void ExecuteCommandLists(TArrayView<ID3D12CommandList*> D3DCommandLists
#if ENABLE_RESIDENCY_MANAGEMENT
		, TArrayView<FD3D12ResidencySet*> ResidencySets
#endif
	);

	FD3D12Queue(FD3D12Device* Device, ED3D12QueueType QueueType, int32 GlobalQueueIndex);
	~FD3D12Queue();

	UE::RHI::GPUProfiler::FQueue GetProfilerQueue() const;

	// Returns NullOpt if timestamp queries are not supported on this queue.
	TOptional<uint64> GetTimestampFrequency() const;

private:
	// Internal fence which may be used before calling ExecuteCommandLists
	FD3D12Fence ExecuteCommandListsFence;

};

class FD3D12Device final : public FD3D12SingleNodeGPUObject, public FNoncopyable, public FD3D12AdapterChild
{
public:
	FD3D12Device(FRHIGPUMask InGPUMask, FD3D12Adapter* InAdapter);
	~FD3D12Device();

	ID3D12Device* GetDevice();

	// Misc
	void BlockUntilIdle();
	D3D12_RESOURCE_ALLOCATION_INFO GetResourceAllocationInfoUncached(const FD3D12ResourceDesc& InDesc);
	D3D12_RESOURCE_ALLOCATION_INFO GetResourceAllocationInfo(const FD3D12ResourceDesc& InDesc);

	// Specialized wrapper of ID3D12Device::CopyDescriptors for a common case of a single descriptor range. Similar to CopyDescriptorsSimple(), except source is provided as an array.
	static void CopyDescriptors(ID3D12Device* D3DDevice, D3D12_CPU_DESCRIPTOR_HANDLE Destination, const D3D12_CPU_DESCRIPTOR_HANDLE* Source, uint32 NumSourceDescriptors, D3D12_DESCRIPTOR_HEAP_TYPE Type);
	void CopyDescriptors(D3D12_CPU_DESCRIPTOR_HANDLE Destination, const D3D12_CPU_DESCRIPTOR_HANDLE* Source, uint32 NumSourceDescriptors, D3D12_DESCRIPTOR_HEAP_TYPE Type)
	{
		CopyDescriptors(GetDevice(), Destination, Source, NumSourceDescriptors, Type);
	}

	void									  InitExplicitDescriptorHeap();
	FD3D12ExplicitDescriptorHeapCache*		  GetExplicitDescriptorHeapCache() { return ExplicitDescriptorHeapCache; }

	// Ray Tracing
#if D3D12_RHI_RAYTRACING
	void									  InitRayTracing();
	void									  CleanupRayTracing();

	FD3D12RayTracingPipelineCache*			  GetRayTracingPipelineCache           () { return RayTracingPipelineCache;            }
	FD3D12Buffer*							  GetRayTracingDispatchRaysDescBuffer  (ED3D12QueueType QueueType) { return Queues[(uint32)QueueType].RayTracingDispatchRaysDescBuffer; }

	TRefCountPtr<ID3D12StateObject>			  DeserializeRayTracingStateObject(D3D12_SHADER_BYTECODE Bytecode, ID3D12RootSignature* RootSignature);

	void GetRaytracingAccelerationStructurePrebuildInfo(
		const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* pDesc,
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* pInfo);

	// Queries ray tracing pipeline state object metrics such as VGPR usage (if available/supported). Returns true if query succeeded.
	bool GetRayTracingPipelineInfo(ID3D12StateObject* Pipeline, FD3D12RayTracingPipelineInfo* OutInfo);
#endif // D3D12_RHI_RAYTRACING

	// Heaps
	inline FD3D12GlobalOnlineSamplerHeap& GetGlobalSamplerHeap() { return GlobalSamplerHeap; }

	inline const D3D12_HEAP_PROPERTIES& GetConstantBufferPageProperties() { return ConstantBufferPageProperties; }

	// Descriptor Managers
	inline FD3D12DescriptorHeapManager&     GetDescriptorHeapManager    () { return DescriptorHeapManager;     }
#if PLATFORM_SUPPORTS_BINDLESS_RENDERING
	FD3D12BindlessDescriptorAllocator& GetBindlessDescriptorAllocator() { return BindlessDescriptorAllocator; }
	FD3D12BindlessDescriptorManager& GetBindlessDescriptorManager() { return BindlessDescriptorManager; }
#endif
	inline FD3D12OnlineDescriptorManager&   GetOnlineDescriptorManager  () { return OnlineDescriptorManager;   }
	inline FD3D12OfflineDescriptorManager&  GetOfflineDescriptorManager (ERHIDescriptorHeapType InType)
	{
		check(InType < ERHIDescriptorHeapType::Count);
		return OfflineDescriptorManagers[static_cast<int>(InType)];
	}

	const FD3D12DefaultViews& GetDefaultViews() const { return DefaultViews; }

	// Memory Allocators
	inline FD3D12DefaultBufferAllocator& GetDefaultBufferAllocator() { return DefaultBufferAllocator; }
	inline FD3D12FastAllocator&          GetDefaultFastAllocator  () { return DefaultFastAllocator;   }
	inline FD3D12TextureAllocatorPool&   GetTextureAllocator      () { return TextureAllocator;       }

	// Residency
	inline FD3D12ResidencyManager& GetResidencyManager() { return ResidencyManager; }
#if ENABLE_RESIDENCY_MANAGEMENT
	inline FD3D12ResidencyTracker& GetResidencyTracker() { return ResidencyTracker; }
#endif // ENABLE_RESIDENCY_MANAGEMENT

	// Samplers
	FD3D12SamplerState* CreateSampler(const FSamplerStateInitializerRHI& Initializer, FD3D12SamplerState* FirstLinkedObject);
	void CreateSamplerInternal(const D3D12_SAMPLER_DESC& Desc, D3D12_CPU_DESCRIPTOR_HANDLE Descriptor);

	// Command Allocators
	FD3D12CommandAllocator* ObtainCommandAllocator (ED3D12QueueType QueueType);
	void                    ReleaseCommandAllocator(FD3D12CommandAllocator* Allocator);

	// Contexts
	FD3D12CommandContext&   GetDefaultCommandContext() { return *ImmediateCommandContext; }
	FD3D12ContextCommon*    ObtainContext           (ED3D12QueueType QueueType);
	FD3D12ContextCopy*      ObtainContextCopy       () { return static_cast<FD3D12ContextCopy*   >(ObtainContext(ED3D12QueueType::Copy  )); }
	FD3D12CommandContext*   ObtainContextCompute    () { return static_cast<FD3D12CommandContext*>(ObtainContext(ED3D12QueueType::Async )); }
	FD3D12CommandContext*   ObtainContextGraphics   () { return static_cast<FD3D12CommandContext*>(ObtainContext(ED3D12QueueType::Direct)); }
	void                    ReleaseContext          (FD3D12ContextCommon* Context);

	// Queries
	TRefCountPtr<FD3D12QueryHeap> ObtainQueryHeap (ED3D12QueueType QueueType, D3D12_QUERY_TYPE QueryType);
	void                          ReleaseQueryHeap(FD3D12QueryHeap* QueryHeap);
	
	// Command Lists
	FD3D12CommandList* ObtainCommandList (FD3D12CommandAllocator* CommandAllocator, FD3D12QueryAllocator* QueryAllocator);
	void               ReleaseCommandList(FD3D12CommandList* CommandList);

	// Queues
	FD3D12Queue& GetQueue(ED3D12QueueType QueueType) { return Queues[(uint32)QueueType]; }
	TArrayView<FD3D12Queue> GetQueues() { return Queues; }

	// shared code for different D3D12  devices (e.g. PC DirectX12 and XboxOne) called
	// after device creation and GRHISupportsAsyncTextureCreation was set and before resource init
	void SetupAfterDeviceCreation();
	void CleanupResources();

	// Wrapper of ID3D12Device::CreateCommandList
	HRESULT CreateCommandList(
		UINT                    nodeMask,
		D3D12_COMMAND_LIST_TYPE type,
		ID3D12CommandAllocator* pCommandAllocator,
		ID3D12PipelineState*    pInitialState,
		REFIID                  riid,
		void**                  ppCommandList
	);

#if !D3D12RHI_SUPPORTS_UNCOMPRESSED_UAV
	void CreateUnorderedAccessViewAlias(
		ID3D12Resource* InResource,
		ID3D12Resource* InCounterResource,
		const D3D12_RESOURCE_DESC& InAliasResourceDesc,
		const D3D12_UNORDERED_ACCESS_VIEW_DESC& InAliasViewDesc,
		D3D12_CPU_DESCRIPTOR_HANDLE InOfflineCpuHandle);
#endif

	TRefCountPtr<ID3D12CommandQueue> TileMappingQueue;
	FD3D12Fence TileMappingFence;

private:
	// called by SetupAfterDeviceCreation() when the device gets initialized
	void CreateDefaultViews();
	void UpdateMSAASettings();
	void UpdateConstantBufferPageProperties();

	struct FResidencyManager : public FD3D12ResidencyManager
	{
		FResidencyManager(FD3D12Device& Parent);
		~FResidencyManager();
	} ResidencyManager;
#if ENABLE_RESIDENCY_MANAGEMENT
	FD3D12ResidencyTracker ResidencyTracker;
#endif // ENABLE_RESIDENCY_MANAGEMENT

	FD3D12DescriptorHeapManager     DescriptorHeapManager;
#if PLATFORM_SUPPORTS_BINDLESS_RENDERING
	FD3D12BindlessDescriptorAllocator& BindlessDescriptorAllocator;
	FD3D12BindlessDescriptorManager BindlessDescriptorManager;
#endif
	TArray<FD3D12OfflineDescriptorManager, TFixedAllocator<(uint32)ERHIDescriptorHeapType::Count>> OfflineDescriptorManagers;

	FD3D12GlobalOnlineSamplerHeap GlobalSamplerHeap;
	FD3D12OnlineDescriptorManager OnlineDescriptorManager;

	FD3D12DefaultViews DefaultViews;

	TStaticArray<TD3D12ObjectPool<FD3D12QueryHeap>, 4> QueryHeapPool { InPlace };
	
	FD3D12CommandContext* ImmediateCommandContext = nullptr;

	TArray<FD3D12Queue, TFixedAllocator<(uint32)ED3D12QueueType::Count>> Queues;

	TLruCache<D3D12_SAMPLER_DESC, TRefCountPtr<FD3D12SamplerState>> SamplerCache;
	uint32 SamplerID = 0;

	/** Hashmap used to cache resource allocation size information */
	FRWLock ResourceAllocationInfoMapMutex;
	TMap<uint64, D3D12_RESOURCE_ALLOCATION_INFO> ResourceAllocationInfoMap;

	// set by UpdateMSAASettings(), get by GetMSAAQuality()
	// [SampleCount] = Quality, 0xffffffff if not supported
	uint32 AvailableMSAAQualities[DX_MAX_MSAA_COUNT + 1];

	// set by UpdateConstantBufferPageProperties, get by GetConstantBufferPageProperties
	D3D12_HEAP_PROPERTIES ConstantBufferPageProperties;

	FD3D12DefaultBufferAllocator DefaultBufferAllocator;
	FD3D12FastAllocator          DefaultFastAllocator;
	FD3D12TextureAllocatorPool   TextureAllocator;

#if D3D12_RHI_RAYTRACING
	FD3D12RayTracingPipelineCache* RayTracingPipelineCache = nullptr;
// #dxr_todo UE-72158: unify RT descriptor cache with main FD3D12DescriptorCache
#endif

	FD3D12ExplicitDescriptorHeapCache* ExplicitDescriptorHeapCache = nullptr;
	void DestroyExplicitDescriptorCache();
};
