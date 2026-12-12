// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2013-2025 Apple Inc. All rights reserved.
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

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY

#if WITH_VERSE_VM_JIT_DISASSEMBLER
#include "VerseVM/Assembler/AssemblyComments.h"
#include "VerseVM/Assembler/Disassembler/zydis/Zydis.h"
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

	ZydisDecoder Decoder;
	VerseZydisDecoderInit(&Decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

	ZydisFormatter Formatter;
	VerseZydisFormatterInit(&Formatter, ZYDIS_FORMATTER_STYLE_ATT);
	VerseZydisFormatterSetProperty(&Formatter, ZYDIS_FORMATTER_PROP_FORCE_SIZE, ZYAN_TRUE);
	VerseZydisFormatterSetProperty(&Formatter, ZYDIS_FORMATTER_PROP_HEX_UPPERCASE, ZYAN_FALSE);
	VerseZydisFormatterSetProperty(&Formatter, ZYDIS_FORMATTER_PROP_ADDR_PADDING_ABSOLUTE, ZYDIS_PADDING_DISABLED);
	VerseZydisFormatterSetProperty(&Formatter, ZYDIS_FORMATTER_PROP_ADDR_PADDING_RELATIVE, ZYDIS_PADDING_DISABLED);
	VerseZydisFormatterSetProperty(&Formatter, ZYDIS_FORMATTER_PROP_DISP_PADDING, ZYDIS_PADDING_DISABLED);
	VerseZydisFormatterSetProperty(&Formatter, ZYDIS_FORMATTER_PROP_IMM_PADDING, ZYDIS_PADDING_DISABLED);

	FAssemblyCommentRegistry& Comments = FAssemblyCommentRegistry::Get();

	const uint8* Data = static_cast<const uint8*>(Code);
	ZyanUSize Offset = 0;
	ZydisDecodedInstruction Instruction;
	ZydisDecodedOperand Operands[ZYDIS_MAX_OPERAND_COUNT];
	char Formatted[1024];

	while (Offset < Size)
	{
		const uint8* Address = Data + Offset;
		if (TOptional<FString> Comment = Comments.Comment(Address))
		{
			TArray<FString> Lines;
			Comment->ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines)
			{
				UE_LOGF(LogVerseVM, Display, "%ls                    ; %ls", Prefix, *Line);
			}
		}

		if (!ZYAN_SUCCESS(VerseZydisDecoderDecodeFull(&Decoder, Address, Size - Offset, &Instruction, Operands)))
		{
			UE_LOGF(LogVerseVM, Display, "%ls0x%016llx: .byte 0x%02x", Prefix, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(Address)), *Address);
			Offset += 1;
			continue;
		}

		if (ZYAN_SUCCESS(VerseZydisFormatterFormatInstruction(&Formatter, &Instruction, Operands, Instruction.operand_count_visible, Formatted, sizeof(Formatted), static_cast<ZyanU64>(reinterpret_cast<uintptr_t>(Address)), nullptr)))
		{
			UE_LOGF(LogVerseVM, Display, "%ls0x%016llx: %s", Prefix, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(Address)), Formatted);
		}
		else
		{
			UE_LOGF(LogVerseVM, Display, "%ls0x%016llx: <format failed>", Prefix, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(Address)));
		}
		Offset += Instruction.length;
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

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY
