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

namespace Verse
{

class FLinkBuffer;

struct FAssemblerLabel
{
	FAssemblerLabel() = default;
	explicit FAssemblerLabel(uint32 InOffset)
		: StoredOffset(InOffset)
	{
	}

	bool IsSet() const { return StoredOffset != InvalidOffset; }

	FAssemblerLabel LabelAtOffset(int32 Delta) const
	{
		return FAssemblerLabel(StoredOffset + Delta);
	}

	uint32 Offset() const { return StoredOffset; }

	bool operator==(const FAssemblerLabel& Other) const { return StoredOffset == Other.StoredOffset; }

private:
	static constexpr uint32 InvalidOffset = std::numeric_limits<uint32>::max();

	uint32 StoredOffset = InvalidOffset;
};

// Growable byte storage with a small inline buffer so short thunks never hit the heap.
class FAssemblerData
{
public:
	FAssemblerData()
		: StoredBuffer(InlineBuffer)
		, StoredCapacity(InlineCapacity)
	{
	}

	FAssemblerData(FAssemblerData&& Other)
	{
		TakeFrom(Other);
	}

	FAssemblerData& operator=(FAssemblerData&& Other)
	{
		if (this != &Other)
		{
			Clear();
			TakeFrom(Other);
		}
		return *this;
	}

	FAssemblerData(const FAssemblerData&) = delete;
	FAssemblerData& operator=(const FAssemblerData&) = delete;

	~FAssemblerData()
	{
		Clear();
	}

	void Clear()
	{
		if (!IsInlineBuffer())
		{
			FMemory::Free(StoredBuffer);
		}
		StoredBuffer = InlineBuffer;
		StoredCapacity = InlineCapacity;
	}

	uint8* Buffer() const { return StoredBuffer; }
	uint32 Capacity() const { return StoredCapacity; }

	void Grow(uint32 ExtraCapacity = 0);

private:
	void TakeFrom(FAssemblerData& Other)
	{
		if (Other.IsInlineBuffer())
		{
			FMemory::Memcpy(InlineBuffer, Other.InlineBuffer, InlineCapacity);
			StoredBuffer = InlineBuffer;
		}
		else
		{
			StoredBuffer = Other.StoredBuffer;
		}
		StoredCapacity = Other.StoredCapacity;
		Other.StoredBuffer = Other.InlineBuffer;
		Other.StoredCapacity = InlineCapacity;
	}

	bool IsInlineBuffer() const { return StoredBuffer == InlineBuffer; }

	static constexpr uint32 InlineCapacity = 128;

	uint8* StoredBuffer;
	uint8 InlineBuffer[InlineCapacity];
	uint32 StoredCapacity;
};

class FAssemblerBuffer
{
public:
	FAssemblerBuffer() = default;
	FAssemblerBuffer(const FAssemblerBuffer&) = delete;
	FAssemblerBuffer& operator=(const FAssemblerBuffer&) = delete;
	FAssemblerBuffer(FAssemblerBuffer&&) = delete;
	FAssemblerBuffer& operator=(FAssemblerBuffer&&) = delete;

	bool IsAvailable(uint32 Space) const
	{
		return static_cast<uint64>(Index) + Space <= Storage.Capacity();
	}

	void EnsureSpace(uint32 Space)
	{
		while (!IsAvailable(Space))
		{
			OutOfLineGrow();
		}
	}

	bool IsAligned(int32 Alignment) const
	{
		return !(Index & (Alignment - 1));
	}

	void PutByteUnchecked(int8 Value) { PutIntegralUnchecked(Value); }
	void PutByte(int8 Value) { PutIntegral(Value); }
	void PutShortUnchecked(int16 Value) { PutIntegralUnchecked(Value); }
	void PutShort(int16 Value) { PutIntegral(Value); }
	void PutIntUnchecked(int32 Value) { PutIntegralUnchecked(Value); }
	void PutInt(int32 Value) { PutIntegral(Value); }
	void PutInt64Unchecked(int64 Value) { PutIntegralUnchecked(Value); }
	void PutInt64(int64 Value) { PutIntegral(Value); }

	size_t CodeSize() const
	{
		return Index;
	}

	// Only for callers that have already written the bytes, e.g. nop padding emitted directly into Data().
	void SetCodeSize(size_t InIndex)
	{
		Index = static_cast<uint32>(InIndex);
		checkSlow(Index <= Storage.Capacity());
	}

	FAssemblerLabel Label() const
	{
		return FAssemblerLabel(Index);
	}

	uint32 DebugOffset() const { return Index; }

	FAssemblerData ReleaseAssemblerData()
	{
		return MoveTemp(Storage);
	}

	void* Data() const { return Storage.Buffer(); }

	// FLocalWriter keeps the storage pointer and index in locals while a single instruction is
	// emitted. The buffer must not be touched through any other path while a writer is live.
	class FLocalWriter
	{
	public:
		FLocalWriter(FAssemblerBuffer& InBuffer, uint32 InRequiredSpace)
			: StoredBuffer(InBuffer)
		{
			StoredBuffer.EnsureSpace(InRequiredSpace);
			StorageBuffer = StoredBuffer.Storage.Buffer();
			Index = StoredBuffer.Index;
#if DO_GUARD_SLOW
			InitialIndex = Index;
			StoredRequiredSpace = InRequiredSpace;
#endif
		}

		~FLocalWriter()
		{
#if DO_GUARD_SLOW
			checkSlow(Index - InitialIndex <= StoredRequiredSpace);
			checkSlow(StoredBuffer.Index == InitialIndex);
			checkSlow(StorageBuffer == StoredBuffer.Storage.Buffer());
#endif
			StoredBuffer.Index = Index;
		}

		void PutByteUnchecked(int8 Value) { PutIntegralUnchecked(Value); }
		void PutShortUnchecked(int16 Value) { PutIntegralUnchecked(Value); }
		void PutIntUnchecked(int32 Value) { PutIntegralUnchecked(Value); }
		void PutInt64Unchecked(int64 Value) { PutIntegralUnchecked(Value); }

	private:
		template <typename IntegralType>
		void PutIntegralUnchecked(IntegralType Value)
		{
			checkSlow(static_cast<uint64>(Index) + sizeof(IntegralType) <= StoredBuffer.Storage.Capacity());
			FPlatformMemory::WriteUnaligned<IntegralType>(StorageBuffer + Index, Value);
			Index += sizeof(IntegralType);
		}

		FAssemblerBuffer& StoredBuffer;
		uint8* StorageBuffer;
		uint32 Index;
#if DO_GUARD_SLOW
		uint32 InitialIndex;
		uint32 StoredRequiredSpace;
#endif
	};

protected:
	template <typename IntegralType>
	void PutIntegral(IntegralType Value)
	{
		uint64 NextIndex = static_cast<uint64>(Index) + sizeof(IntegralType);
		check(NextIndex <= std::numeric_limits<uint32>::max());
		if (NextIndex > Storage.Capacity())
		{
			OutOfLineGrow();
		}
		PutIntegralUnchecked<IntegralType>(Value);
	}

	template <typename IntegralType>
	void PutIntegralUnchecked(IntegralType Value)
	{
		checkSlow(IsAvailable(sizeof(IntegralType)));
		FPlatformMemory::WriteUnaligned<IntegralType>(Storage.Buffer() + Index, Value);
		Index += sizeof(IntegralType);
	}

private:
	FORCENOINLINE void OutOfLineGrow()
	{
		Storage.Grow();
	}

	friend class FLocalWriter;
	friend class FLinkBuffer;

	FAssemblerData Storage;
	uint32 Index = 0;
};

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
