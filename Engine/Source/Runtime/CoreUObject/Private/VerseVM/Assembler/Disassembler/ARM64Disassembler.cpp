// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2012-2022 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/Disassembler/Disassembler.h"

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY

#if WITH_VERSE_VM_JIT_DISASSEMBLER
#include "VerseVM/Assembler/AssemblyComments.h"
#include "VerseVM/Assembler/Disassembler/ARM64/A64DOpcode.h"
#endif

namespace Verse
{

#if WITH_VERSE_VM_JIT_DISASSEMBLER

bool TryToDisassemble(const void* Code, size_t Size, const TCHAR* Prefix)
{
	if (!Code || !Size)
	{
		return true;
	}

	const uint32* StartPC = static_cast<const uint32*>(Code);
	const uint32* EndPC = reinterpret_cast<const uint32*>(static_cast<const uint8*>(Code) + (Size & ~size_t(3)));
	FA64DOpcode Disassembler(StartPC, EndPC);
	FAssemblyCommentRegistry& Comments = FAssemblyCommentRegistry::Get();

	const uint32* CurrentPC = StartPC;
	size_t RemainingBytes = Size;
	uint32 PCOffset = 0;
	char PCInfo[32];
	while (RemainingBytes >= sizeof(uint32))
	{
		if (TOptional<FString> Comment = Comments.Comment(CurrentPC))
		{
			TArray<FString> Lines;
			Comment->ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines)
			{
				UE_LOGF(LogVerseVM, Display, "%ls                    ; %ls", Prefix, *Line);
			}
		}

		FCStringAnsi::Snprintf(PCInfo, sizeof(PCInfo), "<%u> 0x%llx", PCOffset, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(CurrentPC)));
		UE_LOGF(LogVerseVM, Display, "%ls%24s: %s", Prefix, PCInfo, Disassembler.Disassemble(CurrentPC));
		PCOffset += sizeof(uint32);
		++CurrentPC;
		RemainingBytes -= sizeof(uint32);
	}

	return true;
}

#else

bool TryToDisassemble(const void*, size_t, const TCHAR*)
{
	return false;
}

#endif // WITH_VERSE_VM_JIT_DISASSEMBLER

} // namespace Verse

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY
