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

#pragma once

#include "VerseVM/Assembler/JITCommon.h"

#if WITH_VERSE_VM_JIT

#include "Async/Mutex.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"

namespace Verse
{

// When disassembly dumping is enabled, the JIT attaches comments to code addresses at link time
// and the disassembler prints them next to the instructions. Comments are dropped when the
// executable memory that holds them is released.
class FAssemblyCommentRegistry
{
public:
	using FCommentMap = TMap<uintptr_t, FString>;

	static FAssemblyCommentRegistry& Get();

	void RegisterCodeRange(const void* Start, const void* End, FCommentMap&& Map);
	void UnregisterCodeRange(const void* Start, const void* End);

	TOptional<FString> Comment(const void* Address);

private:
	struct FRange
	{
		uintptr_t Start;
		uintptr_t End;
		FCommentMap Comments;
	};

	int32 FindRangeIndex(uintptr_t Address) const;

	UE::FMutex Mutex;
	// Sorted by Start; ranges never overlap because they are backed by distinct allocations.
	TArray<FRange> Ranges;
};

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
