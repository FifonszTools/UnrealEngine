// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2020 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/AssemblerBuffer.h"

#if WITH_VERSE_VM_JIT

namespace Verse
{

void FAssemblerData::Grow(uint32 ExtraCapacity)
{
	uint64 NewCapacity = static_cast<uint64>(StoredCapacity) + StoredCapacity / 2 + ExtraCapacity;
	V_DIE_IF(NewCapacity > std::numeric_limits<uint32>::max());
	StoredCapacity = static_cast<uint32>(NewCapacity);
	if (IsInlineBuffer())
	{
		StoredBuffer = static_cast<uint8*>(FMemory::Malloc(StoredCapacity));
		FMemory::Memcpy(StoredBuffer, InlineBuffer, InlineCapacity);
	}
	else
	{
		StoredBuffer = static_cast<uint8*>(FMemory::Realloc(StoredBuffer, StoredCapacity));
	}
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
