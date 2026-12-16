// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	VulkanPoolAllocator.cpp: RHICore pool allocator backend for Vulkan.
=============================================================================*/

#include "VulkanRHIPrivate.h"
#include "VulkanPoolAllocator.h"
#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanLLM.h"
#include "Async/UniqueLock.h"
#include "Misc/OutputDevice.h"

int32 GVulkanUsePoolAllocator = 1;
static FAutoConsoleVariableRef CVarVulkanUsePoolAllocator(
	TEXT("r.Vulkan.UsePoolAllocator"),
	GVulkanUsePoolAllocator,
	TEXT("Serve buffer and image allocations from the shared RHICore memory pools rather than the legacy Vulkan resource heaps (default: 0)."),
	ECVF_ReadOnly
);

static int32 GVulkanPoolDefragMode = (int32)EVulkanPoolDefragMode::All;
static FAutoConsoleVariableRef CVarVulkanPoolDefragMode(
	TEXT("r.Vulkan.PoolAllocator.Defrag"),
	GVulkanPoolDefragMode,
	TEXT("Relocate pooled allocations to compact device local memory pools.\n")
	TEXT("  0: off (default)\n")
	TEXT("  1: images and buffers\n")
	TEXT("  2: images only\n")
	TEXT("  3: buffers only\n")
	TEXT("Sampled every frame, so it can be changed at runtime. Only device local pools are ever ")
	TEXT("eligible, buffer pools additionally have to be sub-allocated and not host visible, and ")
	TEXT("buffers referenced by inline ray tracing shader table records never move.")
);

EVulkanPoolDefragMode GetVulkanPoolDefragMode()
{
	return (EVulkanPoolDefragMode)FMath::Clamp(GVulkanPoolDefragMode,
		(int32)EVulkanPoolDefragMode::Off, (int32)EVulkanPoolDefragMode::BuffersOnly);
}

int32 GVulkanPoolDefragMaxCopySizePerFrame = 32 * 1024 * 1024;
static FAutoConsoleVariableRef CVarVulkanPoolDefragMaxCopySizePerFrame(
	TEXT("r.Vulkan.PoolAllocator.Defrag.MaxCopySizePerFrame"),
	GVulkanPoolDefragMaxCopySizePerFrame,
	TEXT("Byte budget for defrag copies per frame (default: 32MB), matching D3D12's.")
);

int32 GVulkanPoolDefragRenderTargets = 0;
static FAutoConsoleVariableRef CVarVulkanPoolDefragRenderTargets(
	TEXT("r.Vulkan.PoolAllocator.Defrag.RenderTargets"),
	GVulkanPoolDefragRenderTargets,
	TEXT("Allow defrag to relocate render targets and depth stencil surfaces (default: 0). Gated ")
	TEXT("per resource rather than per pool because one image pool advertises both texture categories.")
);


//////////////////////////////////////////////////////////////////////////
// FVulkanMemoryPool
//////////////////////////////////////////////////////////////////////////

FVulkanMemoryPool::FVulkanMemoryPool(FVulkanDevice& InDevice, const FVulkanPoolConfig& InConfig, int16 InPoolIndex, uint64 InPoolSize, uint32 InPoolAlignment, EFreeListOrder InFreeListOrder)
	: FRHIMemoryPool(InPoolIndex, InPoolSize, InPoolAlignment, InConfig.ResourceTypes, InFreeListOrder)
	, Device(InDevice)
	, Config(InConfig)
	, MemoryTypeIndex(InConfig.MemoryTypeIndex)
{
}

FVulkanMemoryPool::~FVulkanMemoryPool()
{
	// Deliberately not Destroy(): ~FRHIMemoryPool runs Validate() over the block list after this body
	ReleaseNativeResources();
}

void FVulkanMemoryPool::Init()
{
	VulkanRHI::FDeviceMemoryManager& DeviceMemoryManager = Device.GetDeviceMemoryManager();

	const bool bManualSubAllocation = (Config.Strategy == ERHIResourceAllocationStrategy::ManualSubAllocation);
	float Priority = VULKAN_MEMORY_HIGHEST_PRIORITY;
	VkDeviceSize AllocationSize = PoolSize;

	if (bManualSubAllocation)
	{
		Buffer = Device.CreateBuffer(PoolSize, Config.BufferUsageFlags);
		if (Buffer == VK_NULL_HANDLE)
		{
			return;
		}

		VkMemoryRequirements MemoryRequirements;
		VulkanRHI::vkGetBufferMemoryRequirements(Device.GetHandle(), Buffer, &MemoryRequirements);

		// The shared buffer is what picks the memory type, so unlike a placed pool this one cannot
		// be told its type index up front. Its memory alignment needs no check: the buffer is bound at
		// offset 0, and offsets within it only need PoolAlignment (PowerVR asks 4096 against a 256 pool).
		if (DeviceMemoryManager.GetMemoryTypeFromProperties(MemoryRequirements.memoryTypeBits, Config.MemoryPropertyFlags, &MemoryTypeIndex) != VK_SUCCESS)
		{
			VulkanRHI::vkDestroyBuffer(Device.GetHandle(), Buffer, VULKAN_CPU_ALLOCATOR);
			Buffer = VK_NULL_HANDLE;
			return;
		}

		Priority = VulkanRHI::FMemoryManager::CalculateBufferPriority(Config.BufferUsageFlags);
		// The driver can require more memory than the buffer size, e.g. rounded up to its alignment.
		AllocationSize = FMath::Max<VkDeviceSize>(PoolSize, MemoryRequirements.size);
	}

	MemoryAllocation = DeviceMemoryManager.Alloc(true /*bCanFail*/, AllocationSize, MemoryTypeIndex, nullptr, Priority, false /*bExternal*/, __FILE__, __LINE__);
	if (MemoryAllocation == nullptr)
	{
		if (Buffer != VK_NULL_HANDLE)
		{
			VulkanRHI::vkDestroyBuffer(Device.GetHandle(), Buffer, VULKAN_CPU_ALLOCATOR);
			Buffer = VK_NULL_HANDLE;
		}
		return;
	}

	if (Buffer != VK_NULL_HANDLE)
	{
		VERIFYVULKANRESULT(VulkanRHI::vkBindBufferMemory(Device.GetHandle(), Buffer, MemoryAllocation->GetHandle(), 0));
	}

	if (MemoryAllocation->CanBeMapped())
	{
		MemoryAllocation->Map(AllocationSize, 0);
	}

	if (UseVulkanDescriptorCache())
	{
		BufferId = (uint32)++GVulkanBufferHandleIdCounter;
	}

	// Left for last: a pool that gets here without free blocks is one whose memory could not be
	// acquired, and every TryAllocate against it fails so the caller falls back to the legacy heaps.
	FRHIMemoryPool::Init();
}

void FVulkanMemoryPool::Destroy()
{
	FRHIMemoryPool::Destroy();
	ReleaseNativeResources();
}

void FVulkanMemoryPool::ReleaseNativeResources()
{
	if (Buffer != VK_NULL_HANDLE)
	{
		VulkanRHI::vkDestroyBuffer(Device.GetHandle(), Buffer, VULKAN_CPU_ALLOCATOR);
		Buffer = VK_NULL_HANDLE;
	}

	if (MemoryAllocation != nullptr)
	{
		Device.GetDeviceMemoryManager().Free(MemoryAllocation);
		check(MemoryAllocation == nullptr);
	}
}

void* FVulkanMemoryPool::GetMappedPointer() const
{
	check(MemoryAllocation);
	return MemoryAllocation->GetMappedPointer();
}

void FVulkanMemoryPool::FlushMappedMemory(VkDeviceSize InOffset, VkDeviceSize InSize) const
{
	check(MemoryAllocation);
	FlushMappedMemoryRange(Device, *MemoryAllocation, InOffset, InSize);
}

void FVulkanMemoryPool::InvalidateMappedMemory(VkDeviceSize InOffset, VkDeviceSize InSize) const
{
	check(MemoryAllocation);
	InvalidateMappedMemoryRange(Device, *MemoryAllocation, InOffset, InSize);
}


//////////////////////////////////////////////////////////////////////////
// FVulkanPoolAllocator
//////////////////////////////////////////////////////////////////////////

FVulkanPoolAllocator::FVulkanPoolAllocator(FVulkanDevice& InDevice, const FVulkanPoolConfig& InConfig, uint32 InAllocatorIndex)
	// Sizes come straight from the config, which FinalizeVulkanPoolSizes has already resolved, so the
	// base class and Config can never disagree about them.
	: FRHIPoolAllocator(
		InConfig.PoolSize,
		InConfig.PoolAlignment,
		InConfig.MaxAllocationSize,
		FRHIMemoryPool::EFreeListOrder::SortBySize,
		InConfig.bDeviceLocal /*InDefragEnabled*/,
		ERHIPoolAllocationStrategy::Immediate,
		1 /*InOverFlowPoolsCount*/)
	, Device(InDevice)
	, Config(InConfig)
	, AllocatorIndex(InAllocatorIndex)
{
	checkf(InConfig.MaxAllocationSize <= InConfig.PoolSize,
		TEXT("Vulkan pool max allocation %u exceeds its pool size %llu."), InConfig.MaxAllocationSize, InConfig.PoolSize);

	checkf(InConfig.Strategy == ERHIResourceAllocationStrategy::PlacedResource || InConfig.GetResourceType() == EVulkanResourceType::Buffer,
		TEXT("Images cannot be byte ranges of a shared VkBuffer, so an image pool must be PlacedResource."));

	Initialize(InConfig.ResourceTypes);
}

FVulkanPoolAllocator::~FVulkanPoolAllocator()
{
	{
		UE::TUniqueLock ScopedLock(BlocksLock);
		for (FBlock& Block : Blocks)
		{
			delete Block.Data;
		}
		Blocks.Empty();
	}

	Destroy();
}

bool FVulkanPoolAllocator::SupportsAllocation(const FVulkanPoolConfig& InConfig) const
{
	if (Config.Strategy != InConfig.Strategy || Config.ResourceTypes != InConfig.ResourceTypes)
	{
		return false;
	}

	if (Config.Strategy == ERHIResourceAllocationStrategy::ManualSubAllocation)
	{
		// Mirrors the page matching in FMemoryManager::AllocateBufferPooled: a pool serves a request
		// when its shared buffer already carries every usage bit and memory property asked for.
		return VKHasAllFlags(Config.BufferUsageFlags, InConfig.BufferUsageFlags)
			&& VKHasAllFlags(Config.MemoryPropertyFlags, InConfig.MemoryPropertyFlags);
	}

	return Config.MemoryTypeIndex == InConfig.MemoryTypeIndex;
}

bool FVulkanPoolAllocator::TryAllocate(VulkanRHI::FVulkanAllocation& OutAllocation, uint32 InSize, uint32 InAlignment, VulkanRHI::EVulkanAllocationType InType, VulkanRHI::EVulkanAllocationMetaType InMetaType)
{
	check(OutAllocation.Type == VulkanRHI::EVulkanAllocationEmpty);

	// FRHIMemoryPool::GetAlignedSize asserts on an allocation aligned more strictly than its pool.
	// Image alignment is only known per resource on Vulkan, so decline rather than trip that.
	if (InSize > MaxAllocationSize || InAlignment > PoolAlignment)
	{
		return false;
	}

	TUniquePtr<FRHIPoolAllocationData> AllocationData = MakeUnique<FRHIPoolAllocationData>();
	AllocationData->Reset();

	if (!TryAllocateInternal(InSize, InAlignment, Config.ResourceTypes, *AllocationData))
	{
		return false;
	}

	// Past the last failure point, so ownership moves to Blocks.
	FRHIPoolAllocationData* Block = AllocationData.Release();

	uint32 BufferIdForAllocation = 0;
	VkBuffer BufferForAllocation = VK_NULL_HANDLE;
	{
		FScopeLock PoolLock(&CS);

		const FVulkanMemoryPool& Pool = *static_cast<const FVulkanMemoryPool*>(Pools[Block->GetPoolIndex()]);
		BufferIdForAllocation = Pool.GetBufferId();
		BufferForAllocation = Pool.GetBufferHandle();

		// Unlocked here, but deliberately left with no owner: the caller has not bound its resource yet,
		// and TryClear only offers blocks that have an owner. SetAllocationOwner opens that door once the
		// resource is built. Locked keeps its own meaning - the GPU may be copying into this range.
		// Under CS because Locked shares a word with Type and PoolIndex, which coalescing frees read
		// off this block while walking its neighbours.
		Block->Unlock();
	}

	int32 BlockIndex = INDEX_NONE;
	{
		FBlock NewBlock;
		NewBlock.Data = Block;

		UE::TUniqueLock ScopedLock(BlocksLock);
		BlockIndex = Blocks.Add(NewBlock);
		LLM_TRACK_VULKAN_HIGH_LEVEL_ALLOC(Blocks[BlockIndex], InSize);
	}

	OutAllocation.Init(InType, InMetaType, (uint64)BufferForAllocation, InSize, Block->GetOffset(), AllocatorIndex, (uint32)BlockIndex, BufferIdForAllocation);
	OutAllocation.bPoolAllocated = 1;

	LLM_TRACK_VULKAN_SPARE_MEMORY_GPU(-(int64)InSize);
	return true;
}

void FVulkanPoolAllocator::Free(VulkanRHI::FVulkanAllocation& InAllocation)
{
	FreeBatch(MakeArrayView(&InAllocation, 1));
}

void FVulkanPoolAllocator::FreeBatch(TArrayView<VulkanRHI::FVulkanAllocation> InAllocations)
{
	TArray<FRHIPoolAllocationData*, TInlineAllocator<64>> Nodes;
	Nodes.Reserve(InAllocations.Num());

	{
		UE::TUniqueLock ScopedLock(BlocksLock);

		for (const VulkanRHI::FVulkanAllocation& Allocation : InAllocations)
		{
			check(Allocation.bPoolAllocated);
			check(Allocation.AllocatorIndex == AllocatorIndex);

			FBlock& Block = Blocks[Allocation.AllocationIndex];
			LLM_TRACK_VULKAN_HIGH_LEVEL_FREE(Block);
			LLM_TRACK_VULKAN_SPARE_MEMORY_GPU((int64)Allocation.Size);
			check(Block.Data);
			Nodes.Add(Block.Data);

			Blocks.RemoveAt(Allocation.AllocationIndex);
		}
	}

	{
		FScopeLock PoolLock(&CS);

		for (FRHIPoolAllocationData*& Node : Nodes)
		{
			check(Node);

			// A block still locked here is the destination of a defrag copy the GPU has not finished. Handing
			// its range back now would recycle memory that is still being written, so let the copy's fence
			// release it instead - which also takes over deleting the node.
			if (Node->IsLocked() && ConvertPendingMoveToDeallocate(Node))
			{
				Node = nullptr;
				continue;
			}

			const int16 PoolIndex = Node->GetPoolIndex();
			FRHIPoolAllocationData ReleasedData;
			ReleasedData.MoveFrom(*Node, true /*InLocked*/);
			DeallocateInternal(ReleasedData);

			if (Pools[PoolIndex]->IsEmpty())
			{
				bHasEmptyPools.store(true, std::memory_order_relaxed);
			}
		}
	}

	for (FRHIPoolAllocationData* Node : Nodes)
	{
		delete Node;
	}
}

bool FVulkanPoolAllocator::ConvertPendingMoveToDeallocate(const FRHIPoolAllocationData* InBlock)
{
	FScopeLock PoolLock(&CS);

	for (FPendingMove& Move : PendingMoves)
	{
		if (Move.MovedBlock == InBlock)
		{
			Move.bDeallocateMovedBlock = true;
			return true;
		}
	}

	return false;
}

void FVulkanPoolAllocator::SetAllocationOwner(const VulkanRHI::FVulkanAllocation& InAllocation, FRHIPoolResource* InOwner)
{
	check(InAllocation.bPoolAllocated);
	check(InAllocation.AllocatorIndex == AllocatorIndex);
	check(InOwner != nullptr);

	UE::TUniqueLock ScopedLock(BlocksLock);
	Blocks[InAllocation.AllocationIndex].Data->SetOwner(InOwner);
}

void FVulkanPoolAllocator::TransferAllocationOwner(const VulkanRHI::FVulkanAllocation& InAllocation, FRHIPoolResource* InNewOwner)
{
	check(InAllocation.bPoolAllocated);
	check(InAllocation.AllocatorIndex == AllocatorIndex);
	check(InNewOwner != nullptr);

	UE::TUniqueLock ScopedLock(BlocksLock);
	FRHIPoolAllocationData* AllocationData = Blocks[InAllocation.AllocationIndex].Data;
	if (AllocationData->GetOwner() != nullptr)
	{
		AllocationData->TransferOwner(InNewOwner);
	}
	else
	{
		AllocationData->SetOwner(InNewOwner);
	}
}

void FVulkanPoolAllocator::ClearAllocationOwner(const VulkanRHI::FVulkanAllocation& InAllocation)
{
	check(InAllocation.bPoolAllocated);
	check(InAllocation.AllocatorIndex == AllocatorIndex);

	UE::TUniqueLock ScopedLock(BlocksLock);

	FRHIPoolAllocationData* AllocationData = Blocks[InAllocation.AllocationIndex].Data;
	if (AllocationData->GetOwner() != nullptr)
	{
		AllocationData->ClearOwner();
	}
}

FVulkanMemoryPool& FVulkanPoolAllocator::GetPool(const VulkanRHI::FVulkanAllocation& InAllocation)
{
	check(InAllocation.bPoolAllocated);
	check(InAllocation.AllocatorIndex == AllocatorIndex);

	int16 PoolIndex = FRHIMemoryPool::InvalidPoolIndex;
	{
		UE::TUniqueLock ScopedLock(BlocksLock);
		PoolIndex = Blocks[InAllocation.AllocationIndex].Data->GetPoolIndex();
	}

	FScopeLock ScopedLock(&CS);
	FVulkanMemoryPool* Pool = static_cast<FVulkanMemoryPool*>(Pools[PoolIndex]);
	check(Pool);
	return *Pool;
}

FVulkanMemoryPool& FVulkanPoolAllocator::GetPoolForBlock(const FRHIPoolAllocationData& InBlock)
{
	FScopeLock PoolLock(&CS);
	FVulkanMemoryPool* Pool = static_cast<FVulkanMemoryPool*>(Pools[InBlock.GetPoolIndex()]);
	check(Pool);
	return *Pool;
}

FRHIMemoryPool* FVulkanPoolAllocator::CreateNewPool(int16 InPoolIndex, uint32 InMinimumAllocationSize, ERHIPoolResourceTypes InAllocationResourceType)
{
	// Round a request larger than the default up to a power of two, capped so a single pool can
	// still never exceed what MaxAllocationSize promised the caller.
	uint64 NewPoolSize = DefaultPoolSize;
	if (InMinimumAllocationSize > NewPoolSize)
	{
		check(InMinimumAllocationSize <= MaxAllocationSize);
		NewPoolSize = FMath::Min<uint64>(FMath::RoundUpToPowerOfTwo(InMinimumAllocationSize), MaxAllocationSize);
	}

	FVulkanMemoryPool* NewPool = new FVulkanMemoryPool(Device, Config, InPoolIndex, NewPoolSize, PoolAlignment, FreeListOrder);
	NewPool->Init();

	if (!NewPool->IsValid())
	{
		UE_LOGF(LogVulkanRHI, Warning, "Failed to create a %llu byte Vulkan memory pool for memory type %u; falling back to the legacy resource heaps.",
			NewPoolSize, Config.MemoryTypeIndex);
	}

	// A new pool starts empty, and one without memory is only ever retired by ReleaseEmptyPools, so it has
	// to be looked at either way.
	bHasEmptyPools.store(true, std::memory_order_relaxed);

	return NewPool;
}

bool FVulkanPoolAllocator::IsDefragEnabled()
{
	const bool bIsImages = Config.GetResourceType() == EVulkanResourceType::Image;

	// A placed buffer owns the VkBuffer bound to its range, which Vulkan cannot rebind, and the render
	// thread writes host visible ranges through persistent mappings without the RHI thread knowing when.
	if (!bIsImages
		&& (Config.Strategy != ERHIResourceAllocationStrategy::ManualSubAllocation
			|| VKHasAnyFlags(Config.MemoryPropertyFlags, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)))
	{
		return false;
	}

	switch (GetVulkanPoolDefragMode())
	{
	case EVulkanPoolDefragMode::All:         return true;
	case EVulkanPoolDefragMode::ImagesOnly:  return bIsImages;
	case EVulkanPoolDefragMode::BuffersOnly: return !bIsImages;
	default:                                 return false;
	}
}

bool FVulkanPoolAllocator::HandleDefragRequest(FRHIContextArray const& Contexts, FRHIPoolAllocationData* InSourceBlock, FRHIPoolAllocationData& InTmpTargetBlock)
{
	FRHIPoolResource* Owner = InSourceBlock->GetOwner();
	check(Owner != nullptr);

	if (!IsDefragEnabled())
	{
		// TryClear hands the reserved target range over whatever the answer is, so declining means giving
		// it back rather than leaking it.
		FRHIPoolAllocationData TargetToRelease;
		TargetToRelease.MoveFrom(InTmpTargetBlock, true /*InLocked*/);
		DeallocateInternal(TargetToRelease);
		return false;
	}

	// The vacated range has to outlive this call, so it moves to a heap node. The source node itself is
	// reused to describe the destination, which is what keeps every live FVulkanAllocation's
	// AllocationIndex resolving to the right block across the move - no rekeying needed.
	FRHIPoolAllocationData* OldRange = new FRHIPoolAllocationData();
	OldRange->Reset();
	OldRange->MoveFrom(*InSourceBlock, true /*InLocked*/);

	InSourceBlock->MoveFrom(InTmpTargetBlock, true /*InLocked*/);
	InSourceBlock->SetOwner(Owner);

	const FRHIPoolMoveRequest MoveRequest{ Contexts, InSourceBlock };

	bool bMoved = false;
	if (IsImagePool())
	{
		FVulkanTexture* TextureOwner = static_cast<FVulkanTexture*>(Owner);
		bMoved = TextureOwner->OnAllocationMoved(MoveRequest);
	}
	else
	{
		FVulkanBuffer* BufferOwner = static_cast<FVulkanBuffer*>(Owner);
		bMoved = BufferOwner->OnAllocationMoved(MoveRequest);
	}

	if (!bMoved)
	{
		{
			FRHIPoolAllocationData TargetToRelease;
			TargetToRelease.MoveFrom(*InSourceBlock, true /*InLocked*/);
			DeallocateInternal(TargetToRelease);
		}

		// TryClear only ever offers unlocked blocks, so put it back unlocked.
		InSourceBlock->MoveFrom(*OldRange, false /*InLocked*/);
		InSourceBlock->SetOwner(Owner);

		delete OldRange;
		return false;
	}

	// The copy is already recorded into this frame's command buffer. The vacated range only has to
	// survive until the GPU passes it, and the destination has to stay locked for exactly as long.
	// TickDefrag enqueues that fence once the pool lock is released.
	FPendingMove& Move = PendingMoves.Emplace_GetRef();
	Move.OldRange = OldRange;
	Move.MovedBlock = InSourceBlock;

	return true;
}

void FVulkanPoolAllocator::TickDefrag(FRHIContextArray const& Contexts, uint32 InMaxCopySize, uint32& InOutCopySize)
{
	if (!Config.bDeviceLocal || !IsDefragEnabled())
	{
		return;
	}

	Defrag(Contexts, InMaxCopySize, InOutCopySize);

	TArray<FPendingMove> Moves;
	{
		FScopeLock PoolLock(&CS);
		Moves = MoveTemp(PendingMoves);
		PendingMoves.Reset();
	}

	if (Moves.IsEmpty())
	{
		return;
	}

	// Enqueued with CS released: the deletion queue takes its own lock, and its immediate shutdown
	// path holds that lock while freeing pool allocations, so acquiring the two in this order while
	// holding CS would invert against it.
	Device.GetDeferredDeletionQueue().EnqueueFunc(
		[this, Moves = MoveTemp(Moves)](FVulkanDevice&)
		{
			FScopeLock PoolLock(&CS);

			for (const FPendingMove& Move : Moves)
			{
				DeallocateInternal(*Move.OldRange);
				delete Move.OldRange;

				if (Move.bDeallocateMovedBlock)
				{
					// Free handed the destination over instead of recycling memory the GPU was still
					// writing, so it retires here along with its node.
					DeallocateInternal(*Move.MovedBlock);
					delete Move.MovedBlock;
				}
				else if (Move.MovedBlock->IsLocked())
				{
					Move.MovedBlock->Unlock();
				}
			}

			bHasEmptyPools.store(true, std::memory_order_relaxed);
		});
}

void FVulkanPoolAllocator::ReleaseEmptyPools(uint32 InFrameLag, bool bForceFree)
{
	// Nothing can have become releasable unless a pool was created or a free emptied one, so most frames
	// skip the walk - and the lock - entirely.
	if (!bForceFree && !bHasEmptyPools.load(std::memory_order_relaxed))
	{
		return;
	}

	TArray<FVulkanMemoryPool*, TInlineAllocator<4>> PoolsToRelease;
	{
		FScopeLock ScopedLock(&CS);
		bool bEmptyPoolsRemain = false;

		for (int32 PoolIndex = 0; PoolIndex < Pools.Num(); ++PoolIndex)
		{
			FVulkanMemoryPool* Pool = static_cast<FVulkanMemoryPool*>(Pools[PoolIndex]);
			if (Pool == nullptr)
			{
				continue;
			}

			// A pool whose device memory could not be acquired can never serve a request, so it goes
			// immediately rather than ageing out.
			bool bRelease = bForceFree || !Pool->IsValid();

			if (!bRelease && !Pool->IsEmpty())
			{
				Pool->SetFrameEmptied(MAX_uint32);
			}
			else if (!bRelease)
			{
				if (Pool->GetFrameEmptied() == MAX_uint32)
				{
					Pool->SetFrameEmptied(GVulkanRHIDeletionFrameNumber);
				}
				else
				{
					bRelease = (Pool->GetFrameEmptied() + InFrameLag < GVulkanRHIDeletionFrameNumber);
				}

				// Still ageing, so it needs another look next frame.
				bEmptyPoolsRemain |= !bRelease;
			}

			if (bRelease)
			{
				PoolsToRelease.Add(Pool);

				// The slot stays so pool indices held by live blocks keep resolving, and so
				// PoolAllocationOrder stays the same length as Pools as TryAllocateInternal asserts.
				Pools[PoolIndex] = nullptr;
			}
		}

		bHasEmptyPools.store(bEmptyPoolsRemain, std::memory_order_relaxed);
	}

	for (FVulkanMemoryPool* Pool : PoolsToRelease)
	{
		// A pool that never acquired its memory never got FRHIMemoryPool::Init, so it has no linked
		// list for ~FRHIMemoryPool's Validate to walk. InvalidPoolIndex is the sentinel Validate
		// already uses to skip a pool whose free blocks were never built. Safe here because the pool
		// is unreachable, its slot having been nulled above.
		if (!Pool->IsValid())
		{
			Pool->SetPoolIndex(FRHIMemoryPool::InvalidPoolIndex);
		}

		// No explicit Destroy(): ~FRHIMemoryPool validates the list before releasing it, so it has to
		// still be intact when the destructor runs.
		delete Pool;
	}
}

uint32 FVulkanPoolAllocator::GetEffectiveMemoryTypeIndex()
{
	if (Config.Strategy == ERHIResourceAllocationStrategy::PlacedResource)
	{
		return Config.MemoryTypeIndex;
	}

	FScopeLock ScopedLock(&CS);
	for (const FRHIMemoryPool* BasePool : Pools)
	{
		const FVulkanMemoryPool* Pool = static_cast<const FVulkanMemoryPool*>(BasePool);
		if (Pool != nullptr && Pool->IsValid())
		{
			return Pool->GetMemoryTypeIndex();
		}
	}

	return MAX_uint32;
}

void FVulkanPoolAllocator::GetMemoryDump(VulkanRHI::FResourceHeapStats& OutStats)
{
	uint32 MemoryAllocated = 0;
	uint32 MemoryUsed = 0;
	uint32 MemoryFree = 0;
	uint32 MemoryEndFree = 0;
	uint32 AlignmentWaste = 0;
	uint32 AllocatedPageCount = 0;
	uint32 FullPageCount = 0;
	UpdateMemoryStats(MemoryAllocated, MemoryUsed, MemoryFree, MemoryEndFree, AlignmentWaste, AllocatedPageCount, FullPageCount);

	OutStats.TotalMemory += MemoryAllocated;
	OutStats.Pages += AllocatedPageCount;

	int32 LiveBlockCount = 0;
	{
		UE::TUniqueLock ScopedLock(BlocksLock);
		LiveBlockCount = Blocks.Num();
	}

	if (Config.GetResourceType() == EVulkanResourceType::Image)
	{
		OutStats.UsedImageMemory += MemoryUsed;
		OutStats.ImagePages += AllocatedPageCount;
		OutStats.ImageAllocations += LiveBlockCount;
	}
	else
	{
		OutStats.UsedBufferMemory += MemoryUsed;
		OutStats.BufferPages += AllocatedPageCount;
		OutStats.BufferAllocations += LiveBlockCount;
	}
}

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST

void FVulkanPoolAllocator::DumpPools(FOutputDevice& Ar)
{
	FScopeLock ScopedLock(&CS);

	Ar.Logf(TEXT("  memory type %u / %s / %s: %d pool(s)"),
		Config.MemoryTypeIndex,
		Config.GetResourceType() == EVulkanResourceType::Image ? TEXT("Images") : TEXT("Buffers"),
		Config.Strategy == ERHIResourceAllocationStrategy::PlacedResource ? TEXT("Placed") : TEXT("ManualSubAlloc"),
		Pools.Num());

	for (const FRHIMemoryPool* BasePool : Pools)
	{
		if (BasePool == nullptr)
		{
			continue;
		}

		const FVulkanMemoryPool* Pool = static_cast<const FVulkanMemoryPool*>(BasePool);
		Ar.Logf(TEXT("    pool %d: %llu KB total, %llu KB used, %llu KB free, %u KB align waste, %u blocks%s%s"),
			Pool->GetPoolIndex(), Pool->GetPoolSize() / 1024, Pool->GetUsedSize() / 1024,
			Pool->GetFreeSize() / 1024, Pool->GetAlignmentWaste() / 1024, Pool->GetAllocatedBlocks(),
			Pool->IsFull() ? TEXT(" (FULL)") : TEXT(""),
			Pool->IsValid() ? TEXT("") : TEXT(" (NO MEMORY)"));
	}
}

static void DumpVulkanPoolAllocators(const TArray<FString>& Args, UWorld*, FOutputDevice& Ar)
{
	if (!GVulkanUsePoolAllocator)
	{
		Ar.Logf(TEXT("The Vulkan pool allocator is disabled - r.Vulkan.UsePoolAllocator is 0."));
		return;
	}

	if (GVulkanRHI == nullptr || GVulkanRHI->GetDevice() == nullptr)
	{
		Ar.Logf(TEXT("No Vulkan device."));
		return;
	}

	GVulkanRHI->GetDevice()->GetMemoryManager().DumpPoolAllocators(Ar);
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GVulkanPoolAllocatorDumpCmd(
	TEXT("r.Vulkan.PoolAllocator.Dump"),
	TEXT("Print per-pool occupancy, alignment waste and block count for every Vulkan pool allocator."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&DumpVulkanPoolAllocators));

#endif // !UE_BUILD_SHIPPING && !UE_BUILD_TEST
