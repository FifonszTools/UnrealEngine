// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
D3D12Stats.cpp:RHI Stats and timing implementation.
=============================================================================*/

#include "D3D12Stats.h"
#include "D3D12RHIPrivate.h"
#include "ProfilingDebugging/MemoryTrace.h"
#include "RHICoreStats.h"

static TStatId GetD3D12BufferStat(const FRHIBufferDesc& BufferDesc)
{
	if (EnumHasAnyFlags(BufferDesc.Usage, EBufferUsageFlags::UnorderedAccess))
	{
		return GET_STATID(STAT_D3D12UAVBuffers);
	}
	
	if (EnumHasAnyFlags(BufferDesc.Usage, EBufferUsageFlags::AccelerationStructure))
	{
		return GET_STATID(STAT_D3D12RTBuffers);
	}

	return GET_STATID(STAT_D3D12Buffer);
}

void D3D12BufferStats::UpdateBufferStats(FD3D12Buffer& Buffer, bool bAllocating)
{
	const FRHIBufferDesc& BufferDesc = Buffer.GetDesc();
	const FD3D12ResourceLocation& Location = Buffer.ResourceLocation;

	const int64 BufferSize = Location.GetSize();
	const int64 RequestedSize = bAllocating ? BufferSize : -BufferSize;

	UE::RHICore::UpdateGlobalBufferStats(BufferDesc, RequestedSize);

	INC_MEMORY_STAT_BY_FName(GetD3D12BufferStat(BufferDesc).GetName(), RequestedSize);
	INC_MEMORY_STAT_BY(STAT_D3D12MemoryCurrentTotal, RequestedSize);

#if PLATFORM_WINDOWS && ENABLE_LOW_LEVEL_MEM_TRACKER
	// On Windows there is no way to hook into the low level d3d allocations and frees, and the D3D12 allocators only track
	// their unused memory (see FD3D12PoolAllocator and FD3D12BuddyAllocator), so buffers are tracked in LLM here, by their
	// resource location, as textures are (see FD3D12TextureStats).
	// Transient buffers are not passed to this function (the Platform tracker tracks their heaps, see FD3D12TransientHeap).
	// Reserved buffers are skipped because their size is virtual: FD3D12Resource::CommitReservedResource tracks their backing heaps.
	if (LLM_IS_ENABLED())
	{
		if (bAllocating)
		{
			const FD3D12Resource* Resource = Location.GetResource();
			if (Resource && !Resource->IsReservedResource())
			{
				FLowLevelMemTracker::Get().OnLowLevelAlloc(ELLMTracker::Platform, Location.GetAddressForLLMTracking(), BufferSize, ELLMTag::GraphicsPlatform);
				FLowLevelMemTracker::Get().OnLowLevelAlloc(ELLMTracker::Default, Location.GetAddressForLLMTracking(), BufferSize);
			}
		}
		else
		{
			FLowLevelMemTracker::Get().OnLowLevelFree(ELLMTracker::Platform, Location.GetAddressForLLMTracking());
			FLowLevelMemTracker::Get().OnLowLevelFree(ELLMTracker::Default, Location.GetAddressForLLMTracking());
		}
	}
#endif // PLATFORM_WINDOWS && ENABLE_LOW_LEVEL_MEM_TRACKER

    // With D3D12RHI_PLATFORM_LOW_LEVEL_RES_TRACK=1, MemoryTrace_Alloc is called during resource allocation
#if UE_MEMORY_TRACE_ENABLED  && (D3D12RHI_PLATFORM_LOW_LEVEL_RES_TRACK == 0)
	const D3D12_GPU_VIRTUAL_ADDRESS GPUAddress = Location.GetGPUVirtualAddress();

	if (bAllocating)
	{
		// Skip if it's created as a
		// 1) standalone resource, because MemoryTrace_Alloc has been called in FD3D12Adapter::CreateCommittedResource
		// 2) placed resource from a pool allocator, because MemoryTrace_Alloc has been called in FD3D12Adapter::CreatePlacedResource
		if (!Location.IsStandaloneOrPooledPlacedResource())
		{
			MemoryTrace_Alloc(GPUAddress, BufferSize, Buffer.BufferAlignment, EMemoryTraceRootHeap::VideoMemory);
		}
	}
	else
	{
		MemoryTrace_Free(GPUAddress, EMemoryTraceRootHeap::VideoMemory);
	}
#endif
}
