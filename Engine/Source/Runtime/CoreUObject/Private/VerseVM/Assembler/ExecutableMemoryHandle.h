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

#pragma once

#include "VerseVM/Assembler/JITCommon.h"

#if WITH_VERSE_VM_JIT

namespace Verse
{

class FMetaAllocator;

// Owns an allocated range of executable memory and returns it to its FMetaAllocator on
// destruction. Held via TSharedPtr (e.g. by FCodeRef) to manage compiled code lifetime.
class FExecutableMemoryHandle
{
public:
	~FExecutableMemoryHandle();

	FExecutableMemoryHandle(const FExecutableMemoryHandle&) = delete;
	FExecutableMemoryHandle& operator=(const FExecutableMemoryHandle&) = delete;

	uint8* Start() const { return StartPtr; }
	uint8* End() const { return EndPtr; }

	uintptr_t StartAsInteger() const { return reinterpret_cast<uintptr_t>(StartPtr); }
	uintptr_t EndAsInteger() const { return reinterpret_cast<uintptr_t>(EndPtr); }

	size_t SizeInBytes() const { return EndPtr - StartPtr; }

	bool ContainsIntegerAddress(uintptr_t Address) const
	{
		return Address >= StartAsInteger() && Address < EndAsInteger();
	}

	bool Contains(const void* Address) const
	{
		return ContainsIntegerAddress(reinterpret_cast<uintptr_t>(Address));
	}

	// Gives the tail of the range back to the allocator. Used after linking when the final code is
	// smaller than the buffer that was reserved for it.
	void Shrink(size_t NewSizeInBytes);

	FMetaAllocator& Allocator() const { return OwningAllocator; }

private:
	friend class FMetaAllocator;

	FExecutableMemoryHandle(FMetaAllocator& InAllocator, uint8* InStart, size_t InSizeInBytes);

	FMetaAllocator& OwningAllocator;
	uint8* StartPtr;
	uint8* EndPtr;
};

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
