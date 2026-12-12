// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2009-2022 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/ExecutableMemoryHandle.h"

namespace Verse
{

// A pointer into machine code. Distinct from void* so that code addresses are not mixed up with
// data pointers by accident.
class FCodePtr
{
public:
	FCodePtr() = default;

	FCodePtr(std::nullptr_t)
	{
	}

	explicit FCodePtr(void* InValue)
		: Value(InValue)
	{
	}

	explicit FCodePtr(const void* InValue)
		: Value(const_cast<void*>(InValue))
	{
	}

	template <typename ReturnType, typename... ArgumentTypes>
	FCodePtr(ReturnType (*Function)(ArgumentTypes...))
		: Value(reinterpret_cast<void*>(Function))
	{
	}

#if PLATFORM_WINDOWS && PLATFORM_COMPILER_CLANG && PLATFORM_CPU_X86_FAMILY
	// Slow paths are declared sysv_abi on Windows so JIT code uses one calling convention everywhere.
	template <typename ReturnType, typename... ArgumentTypes>
	FCodePtr(ReturnType(__attribute__((sysv_abi)) * Function)(ArgumentTypes...))
		: Value(reinterpret_cast<void*>(Function))
	{
	}
#endif

	void* Get() const { return Value; }

	template <typename T = void*>
	T DataLocation() const
	{
		return std::bit_cast<T>(Value);
	}

	explicit operator bool() const { return Value != nullptr; }
	bool operator!() const { return !Value; }

	bool operator==(const FCodePtr& Other) const { return Value == Other.Value; }
	bool operator!=(const FCodePtr& Other) const { return Value != Other.Value; }

	FCodePtr operator+(size_t SizeInBytes) const
	{
		return FCodePtr(static_cast<uint8*>(Value) + SizeInBytes);
	}

	FCodePtr operator-(size_t SizeInBytes) const
	{
		return FCodePtr(static_cast<uint8*>(Value) - SizeInBytes);
	}

	FCodePtr& operator+=(size_t SizeInBytes) { return *this = *this + SizeInBytes; }
	FCodePtr& operator-=(size_t SizeInBytes) { return *this = *this - SizeInBytes; }

private:
	void* Value = nullptr;
};

// A reference to a block of JIT generated code: the entry point plus shared ownership of the
// executable memory it lives in.
class FCodeRef
{
public:
	FCodeRef() = default;

	explicit FCodeRef(const TSharedRef<FExecutableMemoryHandle>& InExecutableMemory)
		: StoredCodePtr(InExecutableMemory->Start())
		, StoredExecutableMemory(InExecutableMemory)
	{
		checkSlow(StoredCodePtr);
	}

	// For code that is kept alive by other means, such as code linked in place into an existing block.
	static FCodeRef CreateSelfManagedCodeRef(FCodePtr InCodePtr)
	{
		FCodeRef Result;
		Result.StoredCodePtr = InCodePtr;
		return Result;
	}

	FExecutableMemoryHandle* GetExecutableMemory() const
	{
		return StoredExecutableMemory.Get();
	}

	FCodePtr Code() const
	{
		return StoredCodePtr;
	}

	size_t Size() const
	{
		return StoredExecutableMemory ? StoredExecutableMemory->SizeInBytes() : 0;
	}

	explicit operator bool() const { return !!StoredCodePtr; }

	// Logs the disassembly through LogVerseVM. Returns false when no disassembler is compiled in.
	bool TryToDisassemble(const TCHAR* Prefix = TEXT("")) const;

private:
	FCodePtr StoredCodePtr;
	TSharedPtr<FExecutableMemoryHandle> StoredExecutableMemory;
};

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
