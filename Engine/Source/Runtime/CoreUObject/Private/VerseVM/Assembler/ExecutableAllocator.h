// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2008-2023 Apple Inc. All rights reserved.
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
#include "HAL/IConsoleManager.h"
#include "Templates/UniquePtr.h"
#include "VerseVM/Assembler/ExecutableMemoryHandle.h"

namespace Verse
{

#if PLATFORM_CPU_ARM_FAMILY
extern COREUOBJECT_API TAutoConsoleVariable<bool> CVarUseRandomizingExecutableIslandAllocation;
#endif

class FFixedVMPoolExecutableAllocator;

// Owns the process-wide executable memory pool: one address range reserved up front, committed
// read-write-execute page by page as code is allocated, and handed out through FMetaAllocator.
class FExecutableAllocator
{
public:
	static constexpr size_t AllocationGranule = 32;

	// Lazily creates the pool on first use. Safe to call from any thread.
	static COREUOBJECT_API FExecutableAllocator& Get();

	FExecutableAllocator(const FExecutableAllocator&) = delete;
	FExecutableAllocator& operator=(const FExecutableAllocator&) = delete;

	// Null when the pool is exhausted. The first failure is logged once.
	TSharedPtr<FExecutableMemoryHandle> Allocate(size_t SizeInBytes);

	bool IsValidExecutableMemory(const void* Address);

	void* StartOfPool() const;
	void* EndOfPool() const;

	bool IsJITPC(const void* PC) const
	{
		return StartOfPool() <= PC && PC < EndOfPool();
	}

	// True when a rel32 call from any address in the pool reaches Target.
	bool IsWithinNearCallRange(const void* Target) const;

	size_t CommittedByteCount() const;

#if PLATFORM_CPU_ARM_FAMILY
	COREUOBJECT_API void* GetJumpIslandToUsingJITMemcpy(void* From, void* To);
	COREUOBJECT_API void* GetJumpIslandToUsingMemcpy(void* From, void* To);
	COREUOBJECT_API void* GetJumpIslandToConcurrently(void* From, void* To);
#endif

private:
	FExecutableAllocator();
	~FExecutableAllocator() = default;

	UE::FMutex Mutex;
	TUniquePtr<FFixedVMPoolExecutableAllocator> Pool;
};

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
