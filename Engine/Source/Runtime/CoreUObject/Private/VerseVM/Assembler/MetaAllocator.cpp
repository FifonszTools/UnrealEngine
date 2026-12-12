// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2011-2021 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1.  Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 * 2.  Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 * 3.  Neither the name of Apple Inc. ("Apple") nor the names of
 *     its contributors may be used to endorse or promote products derived
 *     from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE AND ITS CONTRIBUTORS "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL APPLE OR ITS CONTRIBUTORS BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "VerseVM/Assembler/MetaAllocator.h"

#if WITH_VERSE_VM_JIT

#include "Async/UniqueLock.h"

namespace Verse
{

FMetaAllocator::FMetaAllocator(UE::FMutex& InMutex, size_t InAllocationGranule, size_t InPageSize)
	: AllocationGranule(InAllocationGranule)
	, PageSize(InPageSize)
	, Mutex(InMutex)
{
	check(FMath::IsPowerOfTwo(PageSize));
	check(FMath::IsPowerOfTwo(AllocationGranule));
	LogPageSize = static_cast<uint32>(FMath::CountTrailingZeros64(PageSize));
	LogAllocationGranule = static_cast<uint32>(FMath::CountTrailingZeros64(AllocationGranule));
}

FMetaAllocator::~FMetaAllocator()
{
	for (TPair<uintptr_t, FFreeSpaceNode*>& Entry : FreeSpaceStartAddressMap)
	{
		delete Entry.Value;
	}
	FreeSpaceStartAddressMap.Empty();
	FreeSpaceEndAddressMap.Empty();
}

void FMetaAllocator::Release(FExecutableMemoryHandle& Handle)
{
	if (Handle.SizeInBytes())
	{
		DecrementPageOccupancy(Handle.Start(), Handle.SizeInBytes());
		AddFreeSpaceFromReleasedHandle(Handle.Start(), Handle.SizeInBytes());
	}
}

TSharedPtr<FExecutableMemoryHandle> FMetaAllocator::Allocate(size_t SizeInBytes)
{
	if (!SizeInBytes)
	{
		return nullptr;
	}

	UE::TUniqueLock Lock(Mutex);
	return AllocateLocked(SizeInBytes);
}

TSharedPtr<FExecutableMemoryHandle> FMetaAllocator::AllocateLocked(size_t SizeInBytes)
{
	if (!SizeInBytes)
	{
		return nullptr;
	}

	SizeInBytes = RoundUp(SizeInBytes);

	uint8* Start = FindAndRemoveFreeSpace(SizeInBytes);
	if (!Start)
	{
		const size_t RequestedNumberOfPages = (SizeInBytes + PageSize - 1) >> LogPageSize;
		size_t NumberOfPages = RequestedNumberOfPages;

		Start = AllocateNewSpace(NumberOfPages);
		if (!Start)
		{
			return nullptr;
		}

		checkSlow(NumberOfPages >= RequestedNumberOfPages);

		const size_t RoundedUpSize = NumberOfPages << LogPageSize;
		checkSlow(RoundedUpSize >= SizeInBytes);

		ReservedBytes.fetch_add(RoundedUpSize, std::memory_order_relaxed);

		if (RoundedUpSize > SizeInBytes)
		{
			AddFreeSpace(Start + SizeInBytes, RoundedUpSize - SizeInBytes);
		}
	}
	IncrementPageOccupancy(Start, SizeInBytes);
	AllocatedBytes.fetch_add(SizeInBytes, std::memory_order_relaxed);

	return MakeShareable(new FExecutableMemoryHandle(*this, Start, SizeInBytes));
}

uint8* FMetaAllocator::FindAndRemoveFreeSpace(size_t SizeInBytes)
{
	FFreeSpaceNode* Node = FreeSpaceSizeMap.FindLeastGreaterThanOrEqual(SizeInBytes);
	if (!Node)
	{
		return nullptr;
	}

	const size_t NodeSizeInBytes = Node->SizeInBytes();
	check(NodeSizeInBytes >= SizeInBytes);

	FreeSpaceSizeMap.Remove(Node);

	uint8* Result;
	if (NodeSizeInBytes == SizeInBytes)
	{
		Result = Node->Start;
		FreeSpaceStartAddressMap.Remove(reinterpret_cast<uintptr_t>(Node->Start));
		FreeSpaceEndAddressMap.Remove(reinterpret_cast<uintptr_t>(Node->End));
		delete Node;
	}
	else
	{
		// Carve from whichever end straddles fewer pages; fragmentation is unaffected either way,
		// and fewer touched pages means fewer committed pages.
		const uintptr_t NodeStartAsInt = reinterpret_cast<uintptr_t>(Node->Start);
		const uintptr_t FirstPage = NodeStartAsInt >> LogPageSize;
		const uintptr_t LastPage = (NodeStartAsInt + NodeSizeInBytes - 1) >> LogPageSize;

		const uintptr_t LastPageForLeftAllocation = (NodeStartAsInt + SizeInBytes - 1) >> LogPageSize;
		const uintptr_t FirstPageForRightAllocation = (NodeStartAsInt + NodeSizeInBytes - SizeInBytes) >> LogPageSize;

		if (LastPageForLeftAllocation - FirstPage + 1 <= LastPage - FirstPageForRightAllocation + 1)
		{
			Result = Node->Start;
			FreeSpaceStartAddressMap.Remove(reinterpret_cast<uintptr_t>(Node->Start));
			Node->Start += SizeInBytes;
			check(Node->Start < Node->End);
			FreeSpaceSizeMap.Insert(Node);
			FreeSpaceStartAddressMap.Add(reinterpret_cast<uintptr_t>(Node->Start), Node);
		}
		else
		{
			Result = Node->End - SizeInBytes;
			FreeSpaceEndAddressMap.Remove(reinterpret_cast<uintptr_t>(Node->End));
			Node->End = Result;
			FreeSpaceSizeMap.Insert(Node);
			FreeSpaceEndAddressMap.Add(reinterpret_cast<uintptr_t>(Result), Node);
		}
	}

	return Result;
}

void FMetaAllocator::AddFreeSpaceFromReleasedHandle(uint8* Start, size_t SizeInBytes)
{
	AllocatedBytes.fetch_sub(SizeInBytes, std::memory_order_relaxed);
	AddFreeSpace(Start, SizeInBytes);
}

void FMetaAllocator::AddFreshFreeSpace(void* Start, size_t SizeInBytes)
{
	UE::TUniqueLock Lock(Mutex);
	AddFreshFreeSpaceLocked(Start, SizeInBytes);
}

void FMetaAllocator::AddFreshFreeSpaceLocked(void* Start, size_t SizeInBytes)
{
	ReservedBytes.fetch_add(SizeInBytes, std::memory_order_relaxed);
	AddFreeSpace(static_cast<uint8*>(Start), SizeInBytes);
}

void FMetaAllocator::AddFreeSpace(uint8* Start, size_t SizeInBytes)
{
	uint8* End = Start + SizeInBytes;

	FFreeSpaceNode** LeftNeighbor = FreeSpaceEndAddressMap.Find(reinterpret_cast<uintptr_t>(Start));
	FFreeSpaceNode** RightNeighbor = FreeSpaceStartAddressMap.Find(reinterpret_cast<uintptr_t>(End));

	if (LeftNeighbor)
	{
		FFreeSpaceNode* LeftNode = *LeftNeighbor;
		checkSlow(LeftNode->End == Start);

		FreeSpaceSizeMap.Remove(LeftNode);
		FreeSpaceEndAddressMap.Remove(reinterpret_cast<uintptr_t>(LeftNode->End));

		if (RightNeighbor)
		{
			FFreeSpaceNode* RightNode = *RightNeighbor;
			uint8* RightEnd = RightNode->End;
			checkSlow(RightNode->Start == End);

			FreeSpaceSizeMap.Remove(RightNode);
			FreeSpaceStartAddressMap.Remove(reinterpret_cast<uintptr_t>(RightNode->Start));
			FreeSpaceEndAddressMap.Remove(reinterpret_cast<uintptr_t>(RightEnd));

			LeftNode->End = RightEnd;
			FreeSpaceSizeMap.Insert(LeftNode);
			FreeSpaceEndAddressMap.Add(reinterpret_cast<uintptr_t>(RightEnd), LeftNode);

			delete RightNode;
		}
		else
		{
			LeftNode->End = End;
			FreeSpaceSizeMap.Insert(LeftNode);
			FreeSpaceEndAddressMap.Add(reinterpret_cast<uintptr_t>(End), LeftNode);
		}
	}
	else if (RightNeighbor)
	{
		FFreeSpaceNode* RightNode = *RightNeighbor;
		checkSlow(RightNode->Start == End);

		FreeSpaceSizeMap.Remove(RightNode);
		FreeSpaceStartAddressMap.Remove(reinterpret_cast<uintptr_t>(RightNode->Start));

		RightNode->Start = Start;
		FreeSpaceSizeMap.Insert(RightNode);
		FreeSpaceStartAddressMap.Add(reinterpret_cast<uintptr_t>(Start), RightNode);
	}
	else
	{
		FFreeSpaceNode* Node = new FFreeSpaceNode(Start, End);
		FreeSpaceSizeMap.Insert(Node);
		FreeSpaceStartAddressMap.Add(reinterpret_cast<uintptr_t>(Start), Node);
		FreeSpaceEndAddressMap.Add(reinterpret_cast<uintptr_t>(End), Node);
	}
}

void FMetaAllocator::IncrementPageOccupancy(void* Address, size_t SizeInBytes)
{
	const uintptr_t FirstPage = reinterpret_cast<uintptr_t>(Address) >> LogPageSize;
	const uintptr_t LastPage = (reinterpret_cast<uintptr_t>(Address) + SizeInBytes - 1) >> LogPageSize;

	uintptr_t CurrentPageStart = 0;
	size_t Count = 0;
	auto FlushNeedPages = [&] {
		if (!CurrentPageStart)
		{
			return;
		}
		NotifyNeedPage(reinterpret_cast<void*>(CurrentPageStart << LogPageSize), Count);
		CurrentPageStart = 0;
		Count = 0;
	};

	for (uintptr_t Page = FirstPage; Page <= LastPage; ++Page)
	{
		if (int32* Occupancy = PageOccupancyMap.Find(Page))
		{
			++*Occupancy;
			FlushNeedPages();
		}
		else
		{
			PageOccupancyMap.Add(Page, 1);
			CommittedBytes.fetch_add(PageSize, std::memory_order_relaxed);
			if (!CurrentPageStart)
			{
				CurrentPageStart = Page;
			}
			++Count;
		}
	}
	FlushNeedPages();
}

void FMetaAllocator::DecrementPageOccupancy(void* Address, size_t SizeInBytes)
{
	const uintptr_t FirstPage = reinterpret_cast<uintptr_t>(Address) >> LogPageSize;
	const uintptr_t LastPage = (reinterpret_cast<uintptr_t>(Address) + SizeInBytes - 1) >> LogPageSize;

	uintptr_t CurrentPageStart = 0;
	size_t Count = 0;
	auto FlushFreePages = [&] {
		if (!CurrentPageStart)
		{
			return;
		}
		NotifyPageIsFree(reinterpret_cast<void*>(CurrentPageStart << LogPageSize), Count);
		CurrentPageStart = 0;
		Count = 0;
	};

	for (uintptr_t Page = FirstPage; Page <= LastPage; ++Page)
	{
		int32* Occupancy = PageOccupancyMap.Find(Page);
		checkSlow(Occupancy);
		if (!--*Occupancy)
		{
			PageOccupancyMap.Remove(Page);
			CommittedBytes.fetch_sub(PageSize, std::memory_order_relaxed);
			if (!CurrentPageStart)
			{
				CurrentPageStart = Page;
			}
			++Count;
		}
		else
		{
			FlushFreePages();
		}
	}
	FlushFreePages();
}

bool FMetaAllocator::IsInAllocatedMemory(const void* Address)
{
	UE::TUniqueLock Lock(Mutex);
	return IsInAllocatedMemoryLocked(Address);
}

bool FMetaAllocator::IsInAllocatedMemoryLocked(const void* Address) const
{
	const uintptr_t Page = reinterpret_cast<uintptr_t>(Address) >> LogPageSize;
	return PageOccupancyMap.Contains(Page);
}

size_t FMetaAllocator::RoundUp(size_t SizeInBytes) const
{
	V_DIE_IF_MSG(SizeInBytes >= std::numeric_limits<size_t>::max() - AllocationGranule, "Executable allocation size overflow");
	return (SizeInBytes + AllocationGranule - 1) & ~(AllocationGranule - 1);
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
