// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2022-2023 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "VerseVM/Assembler/AssemblyComments.h"

#if WITH_VERSE_VM_JIT

#include "Algo/BinarySearch.h"
#include "Async/UniqueLock.h"

namespace Verse
{

FAssemblyCommentRegistry& FAssemblyCommentRegistry::Get()
{
	static FAssemblyCommentRegistry* Instance = new FAssemblyCommentRegistry();
	return *Instance;
}

int32 FAssemblyCommentRegistry::FindRangeIndex(uintptr_t Address) const
{
	// Index of the last range starting at or before Address, or INDEX_NONE.
	const int32 Index = Algo::UpperBoundBy(Ranges, Address, [](const FRange& Range) { return Range.Start; });
	return Index - 1;
}

void FAssemblyCommentRegistry::RegisterCodeRange(const void* Start, const void* End, FCommentMap&& Map)
{
	if (Map.IsEmpty())
	{
		return;
	}

	const uintptr_t NewStart = reinterpret_cast<uintptr_t>(Start);
	const uintptr_t NewEnd = reinterpret_cast<uintptr_t>(End);
	check(NewStart < NewEnd);

	UE::TUniqueLock Lock(Mutex);
	const int32 InsertIndex = Algo::LowerBoundBy(Ranges, NewStart, [](const FRange& Range) { return Range.Start; });
	checkSlow(InsertIndex == 0 || Ranges[InsertIndex - 1].End <= NewStart);
	checkSlow(InsertIndex == Ranges.Num() || Ranges[InsertIndex].Start >= NewEnd);
	Ranges.Insert(FRange{NewStart, NewEnd, MoveTemp(Map)}, InsertIndex);
}

void FAssemblyCommentRegistry::UnregisterCodeRange(const void* Start, const void* End)
{
	UE::TUniqueLock Lock(Mutex);
	if (Ranges.IsEmpty())
	{
		return;
	}

	const uintptr_t OldStart = reinterpret_cast<uintptr_t>(Start);
	const int32 Index = FindRangeIndex(OldStart);
	if (Index < 0 || Ranges[Index].Start != OldStart)
	{
		return;
	}
	check(Ranges[Index].End == reinterpret_cast<uintptr_t>(End));
	Ranges.RemoveAt(Index);
}

TOptional<FString> FAssemblyCommentRegistry::Comment(const void* Address)
{
	UE::TUniqueLock Lock(Mutex);
	if (Ranges.IsEmpty())
	{
		return {};
	}

	const uintptr_t Key = reinterpret_cast<uintptr_t>(Address);
	const int32 Index = FindRangeIndex(Key);
	if (Index < 0 || Key >= Ranges[Index].End)
	{
		return {};
	}

	if (const FString* Found = Ranges[Index].Comments.Find(Key))
	{
		return *Found;
	}
	return {};
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
