// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2012-2025 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/Disassembler/ARM64/A64DOpcode.h"

#if WITH_VERSE_VM_JIT_DISASSEMBLER && PLATFORM_CPU_ARM_FAMILY

#include "VerseVM/Assembler/Disassembler/ARM64/Binja.h"
#include "VerseVM/Assembler/ExecutableAllocator.h"
#include <cstdarg>
#include <cstdio>

namespace Verse
{

const char* FA64DOpcode::Disassemble(const uint32* InCurrentPC)
{
	CurrentPC = InCurrentPC;
	BufferOffset = 0;
	FormatBuffer[0] = '\0';

	{
		char Buffer[256];
		VerseARM64Disassemble(CurrentPC, Buffer, sizeof(Buffer));
		BufferPrintf("%s", Buffer);
	}

	FVerseARM64InstructionInfo Info;
	if (!VerseARM64GetInstructionInfo(*CurrentPC, static_cast<uint64>(reinterpret_cast<uintptr_t>(CurrentPC)), &Info))
	{
		return FormatBuffer;
	}

	switch (Info.Category)
	{
		case VERSE_ARM64_CATEGORY_BRANCH_UNCONDITIONAL:
		case VERSE_ARM64_CATEGORY_BRANCH_CONDITIONAL:
		case VERSE_ARM64_CATEGORY_BRANCH_COMPARE:
		case VERSE_ARM64_CATEGORY_BRANCH_TEST:
		case VERSE_ARM64_CATEGORY_ADR:
			AppendPCRelativeTarget(reinterpret_cast<const uint8*>(CurrentPC) + Info.Immediate);
			break;

		case VERSE_ARM64_CATEGORY_ADRP:
			AppendPCRelativeTarget(reinterpret_cast<const uint8*>(reinterpret_cast<uintptr_t>(CurrentPC) & ~static_cast<uintptr_t>(0xfff)) + Info.Immediate);
			break;

		case VERSE_ARM64_CATEGORY_MOVZ:
		case VERSE_ARM64_CATEGORY_MOVN:
		case VERSE_ARM64_CATEGORY_MOVK:
		case VERSE_ARM64_CATEGORY_MOV:
			TrackMoveWideConstant(Info.Category, Info.Immediate, Info.ShiftAmount, Info.DestRegister, Info.Is64Bit);
			MaybeAnnotateBuiltConstant();
			break;

		default:
			if (Info.DestRegister != MoveWideDestReg)
			{
				MoveWideDestReg = 255;
			}
			break;
	}

	return FormatBuffer;
}

void FA64DOpcode::BufferPrintf(const char* Format, ...)
{
	if (BufferOffset >= BufferSize)
	{
		return;
	}

	va_list ArgList;
	va_start(ArgList, Format);
	const int Written = vsnprintf(FormatBuffer + BufferOffset, BufferSize - BufferOffset, Format, ArgList);
	va_end(ArgList);

	if (Written > 0)
	{
		BufferOffset += Written;
	}
}

void FA64DOpcode::AppendPCRelativeTarget(const uint8* TargetPC)
{
	if (!StartPC)
	{
		return;
	}

	const uint8* StartBytes = reinterpret_cast<const uint8*>(StartPC);
	const uint8* EndBytes = reinterpret_cast<const uint8*>(EndPC);
	if (TargetPC >= StartBytes && TargetPC < EndBytes)
	{
		BufferPrintf(" -> <%u>", static_cast<unsigned>(TargetPC - StartBytes));
	}
	else if (FExecutableAllocator::Get().IsJITPC(TargetPC))
	{
		BufferPrintf(" -> JIT PC");
	}
}

void FA64DOpcode::TrackMoveWideConstant(int Category, int64 Immediate, uint8 ShiftAmount, uint8 DestRegister, uint8 bIs64Bit)
{
	switch (Category)
	{
		case VERSE_ARM64_CATEGORY_MOVZ:
		case VERSE_ARM64_CATEGORY_MOV:
			BuiltConstant = static_cast<uint64>(Immediate) << ShiftAmount;
			MoveWideDestReg = DestRegister;
			break;

		case VERSE_ARM64_CATEGORY_MOVN:
			BuiltConstant = ~(static_cast<uint64>(Immediate) << ShiftAmount);
			MoveWideDestReg = DestRegister;
			break;

		case VERSE_ARM64_CATEGORY_MOVK:
			if (DestRegister == MoveWideDestReg)
			{
				const uint64 Mask = ~(static_cast<uint64>(0xFFFF) << ShiftAmount);
				BuiltConstant = (BuiltConstant & Mask) | (static_cast<uint64>(Immediate) << ShiftAmount);
				break;
			}
			BuiltConstant = 0;
			MoveWideDestReg = 255;
			break;

		default:
			checkNoEntry();
			break;
	}

	if (!bIs64Bit && MoveWideDestReg != 255)
	{
		BuiltConstant &= 0xFFFFFFFFULL;
	}
}

void FA64DOpcode::MaybeAnnotateBuiltConstant()
{
	if (!StartPC)
	{
		return;
	}

	const uint32* NextPC = CurrentPC + 1;
	if (NextPC < EndPC)
	{
		FVerseARM64InstructionInfo NextInfo;
		if (VerseARM64GetInstructionInfo(*NextPC, static_cast<uint64>(reinterpret_cast<uintptr_t>(NextPC)), &NextInfo))
		{
			if (NextInfo.Category == VERSE_ARM64_CATEGORY_MOVK && NextInfo.DestRegister == MoveWideDestReg)
			{
				return;
			}
		}
	}

	const uint64 Constant = BuiltConstant;
	BuiltConstant = 0;
	MoveWideDestReg = 255;

	if (!Constant)
	{
		return;
	}

	const void* Ptr = reinterpret_cast<const void*>(static_cast<uintptr_t>(Constant));
	if (FExecutableAllocator::Get().IsJITPC(Ptr))
	{
		BufferPrintf(" -> %p JIT PC", Ptr);
	}
	else if (Constant < 0x10000)
	{
		BufferPrintf(" -> %u", static_cast<unsigned>(Constant));
	}
	else
	{
		BufferPrintf(" -> %p", Ptr);
	}
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT_DISASSEMBLER && PLATFORM_CPU_ARM_FAMILY
