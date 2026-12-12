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

#include "VerseVM/Assembler/ExecutableMemoryHandle.h"

#if WITH_VERSE_VM_JIT

#include "Async/UniqueLock.h"
#include "VerseVM/Assembler/AssemblyComments.h"
#include "VerseVM/Assembler/MetaAllocator.h"

namespace Verse
{

FExecutableMemoryHandle::FExecutableMemoryHandle(FMetaAllocator& InAllocator, uint8* InStart, size_t InSizeInBytes)
	: OwningAllocator(InAllocator)
	, StartPtr(InStart)
	, EndPtr(InStart + InSizeInBytes)
{
	checkSlow(InStart);
	checkSlow(InSizeInBytes);
}

FExecutableMemoryHandle::~FExecutableMemoryHandle()
{
	FAssemblyCommentRegistry::Get().UnregisterCodeRange(StartPtr, EndPtr);
	UE::TUniqueLock Lock(OwningAllocator.GetMutex());
	OwningAllocator.Release(*this);
}

void FExecutableMemoryHandle::Shrink(size_t NewSizeInBytes)
{
	const size_t OldSizeInBytes = SizeInBytes();
	V_DIE_IF(NewSizeInBytes > OldSizeInBytes);

	UE::TUniqueLock Lock(OwningAllocator.GetMutex());

	NewSizeInBytes = OwningAllocator.RoundUp(NewSizeInBytes);
	V_DIE_IF(NewSizeInBytes > OldSizeInBytes);
	if (NewSizeInBytes == OldSizeInBytes)
	{
		return;
	}

	uint8* FreeStart = StartPtr + NewSizeInBytes;
	const size_t FreeSize = OldSizeInBytes - NewSizeInBytes;
	const uintptr_t FreeStartValue = reinterpret_cast<uintptr_t>(FreeStart);
	const uintptr_t FreeEnd = FreeStartValue + FreeSize;

	// Pages that are still partially used by this handle stay committed.
	const uintptr_t FirstCompletelyFreePage = Align(FreeStartValue, OwningAllocator.PageSize);
	if (FirstCompletelyFreePage < FreeEnd)
	{
		OwningAllocator.DecrementPageOccupancy(reinterpret_cast<void*>(FirstCompletelyFreePage), FreeSize - (FirstCompletelyFreePage - FreeStartValue));
	}

	OwningAllocator.AddFreeSpaceFromReleasedHandle(FreeStart, FreeSize);

	EndPtr = FreeStart;
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
