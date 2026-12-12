// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2026 Apple Inc. All rights reserved.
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

/*
 * Compiles the amalgamated Binary Ninja ARM64 disassembler into the module. This is a C translation
 * unit, so the gate is spelled with the compiler-provided architecture macros and the UBT global
 * definitions rather than with VVMJITConfig.h. It must stay in sync with WITH_VERSE_VM_JIT_DISASSEMBLER.
 */

#if (defined(WITH_VERSE_VM_JIT) ? WITH_VERSE_VM_JIT : (defined(WITH_VERSE_VM) && WITH_VERSE_VM && defined(WITH_SERVER_CODE) && WITH_SERVER_CODE && (defined(_WIN64) || defined(__linux__)))) && (!defined(UE_BUILD_SHIPPING) || !UE_BUILD_SHIPPING) && (defined(__aarch64__) || defined(_M_ARM64))

#include "Binja.h"
#include <string.h>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4090) /* different 'const' qualifiers */
#pragma warning(disable : 4100) /* unreferenced formal parameter */
#pragma warning(disable : 4127) /* conditional expression is constant */
#pragma warning(disable : 4152) /* nonstandard extension, function/data pointer conversion */
#pragma warning(disable : 4189) /* local variable initialized but not referenced */
#pragma warning(disable : 4204) /* nonstandard extension, non-constant aggregate initializer */
#pragma warning(disable : 4244) /* conversion, possible loss of data */
#pragma warning(disable : 4245) /* signed/unsigned mismatch */
#pragma warning(disable : 4267) /* conversion from 'size_t' */
#pragma warning(disable : 4310) /* cast truncates constant value */
#pragma warning(disable : 4334) /* result of 32-bit shift implicitly converted to 64 bits */
#pragma warning(disable : 4389) /* signed/unsigned mismatch */
#pragma warning(disable : 4456) /* declaration hides previous local */
#pragma warning(disable : 4457) /* declaration hides function parameter */
#pragma warning(disable : 4505) /* unreferenced function removed */
#pragma warning(disable : 4701) /* potentially uninitialized local variable */
#pragma warning(disable : 4703) /* potentially uninitialized local pointer variable */
#pragma warning(disable : 4706) /* assignment within conditional expression */
#endif

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wundef"
#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wcast-qual"
#pragma clang diagnostic ignored "-Wcast-align"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wdocumentation"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#pragma clang diagnostic ignored "-Wincompatible-pointer-types-discards-qualifiers"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#pragma clang diagnostic ignored "-Wshadow"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wimplicit-int-conversion"
#endif

#include "binja_impl.c.inc"

static uint8_t ExtractRegNumber(Register Reg)
{
	if (Reg >= REG_W0 && Reg <= REG_W30)
	{
		return (uint8_t)(Reg - REG_W0);
	}
	if (Reg == REG_WZR || Reg == REG_WSP)
	{
		return 31;
	}
	if (Reg >= REG_X0 && Reg <= REG_X30)
	{
		return (uint8_t)(Reg - REG_X0);
	}
	if (Reg == REG_XZR || Reg == REG_SP)
	{
		return 31;
	}
	return 32;
}

static uint8_t IsReg64Bit(Register Reg)
{
	return (Reg >= REG_X0 && Reg <= REG_XZR) || Reg == REG_SP;
}

bool VerseARM64GetInstructionInfo(uint32_t InstructionWord, uint64_t PC, FVerseARM64InstructionInfo* OutInfo)
{
	Instruction Instr;
	memset(&Instr, 0, sizeof(Instr));
	memset(OutInfo, 0, sizeof(*OutInfo));

	int Status = aarch64_decompose(InstructionWord, &Instr, PC);
	if (Status != DECODE_STATUS_OK)
	{
		return false;
	}

	OutInfo->Category = VERSE_ARM64_CATEGORY_OTHER;
	OutInfo->DestRegister = 32;
	OutInfo->SrcRegister = 32;

	switch (Instr.operation)
	{
		case ARM64_B:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_UNCONDITIONAL;
			OutInfo->IsLink = 0;
			if (Instr.operands[0].operandClass == LABEL)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[0].immediate - (int64_t)PC;
			}
			break;

		case ARM64_BL:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_UNCONDITIONAL;
			OutInfo->IsLink = 1;
			if (Instr.operands[0].operandClass == LABEL)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[0].immediate - (int64_t)PC;
			}
			break;

		case ARM64_B_EQ:
		case ARM64_B_NE:
		case ARM64_B_CS:
		case ARM64_B_CC:
		case ARM64_B_MI:
		case ARM64_B_PL:
		case ARM64_B_VS:
		case ARM64_B_VC:
		case ARM64_B_HI:
		case ARM64_B_LS:
		case ARM64_B_GE:
		case ARM64_B_LT:
		case ARM64_B_GT:
		case ARM64_B_LE:
		case ARM64_B_AL:
		case ARM64_B_NV:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_CONDITIONAL;
			if (Instr.operands[0].operandClass == LABEL)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[0].immediate - (int64_t)PC;
			}
			break;

		case ARM64_CBZ:
		case ARM64_CBNZ:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_COMPARE;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->SrcRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
				OutInfo->Is64Bit = IsReg64Bit(Instr.operands[0].reg[0]);
			}
			if (Instr.operands[1].operandClass == LABEL)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate - (int64_t)PC;
			}
			break;

		case ARM64_TBZ:
		case ARM64_TBNZ:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_TEST;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->SrcRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
				OutInfo->Is64Bit = IsReg64Bit(Instr.operands[0].reg[0]);
			}
			for (int i = 0; i < MAX_OPERANDS; i++)
			{
				if (Instr.operands[i].operandClass == LABEL)
				{
					OutInfo->Immediate = (int64_t)Instr.operands[i].immediate - (int64_t)PC;
					break;
				}
			}
			break;

		case ARM64_BR:
		case ARM64_BRAA:
		case ARM64_BRAAZ:
		case ARM64_BRAB:
		case ARM64_BRABZ:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_REGISTER;
			OutInfo->IsLink = 0;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->SrcRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
			}
			break;

		case ARM64_BLR:
		case ARM64_BLRAA:
		case ARM64_BLRAAZ:
		case ARM64_BLRAB:
		case ARM64_BLRABZ:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_REGISTER;
			OutInfo->IsLink = 1;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->SrcRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
			}
			break;

		case ARM64_RET:
		case ARM64_RETAA:
		case ARM64_RETAB:
		case ARM64_RETAASPPC:
		case ARM64_RETAASPPCR:
		case ARM64_RETABSPPC:
		case ARM64_RETABSPPCR:
			OutInfo->Category = VERSE_ARM64_CATEGORY_BRANCH_REGISTER;
			OutInfo->IsLink = 0;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->SrcRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
			}
			else
			{
				OutInfo->SrcRegister = 30;
			}
			break;

		case ARM64_MOVZ:
			OutInfo->Category = VERSE_ARM64_CATEGORY_MOVZ;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->DestRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
				OutInfo->Is64Bit = IsReg64Bit(Instr.operands[0].reg[0]);
			}
			if (Instr.operands[1].operandClass == IMM32 || Instr.operands[1].operandClass == IMM64)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate;
				OutInfo->ShiftAmount = (uint8_t)Instr.operands[1].shiftValue;
			}
			break;

		case ARM64_MOVN:
			OutInfo->Category = VERSE_ARM64_CATEGORY_MOVN;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->DestRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
				OutInfo->Is64Bit = IsReg64Bit(Instr.operands[0].reg[0]);
			}
			if (Instr.operands[1].operandClass == IMM32 || Instr.operands[1].operandClass == IMM64)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate;
				OutInfo->ShiftAmount = (uint8_t)Instr.operands[1].shiftValue;
			}
			break;

		case ARM64_MOVK:
			OutInfo->Category = VERSE_ARM64_CATEGORY_MOVK;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->DestRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
				OutInfo->Is64Bit = IsReg64Bit(Instr.operands[0].reg[0]);
			}
			if (Instr.operands[1].operandClass == IMM32 || Instr.operands[1].operandClass == IMM64)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate;
				OutInfo->ShiftAmount = (uint8_t)Instr.operands[1].shiftValue;
			}
			break;

		case ARM64_MOV:
			if (Instr.operands[1].operandClass == IMM32 || Instr.operands[1].operandClass == IMM64)
			{
				OutInfo->Category = VERSE_ARM64_CATEGORY_MOV;
				if (Instr.operands[0].operandClass == REG)
				{
					OutInfo->DestRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
					OutInfo->Is64Bit = IsReg64Bit(Instr.operands[0].reg[0]);
				}
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate;
				OutInfo->ShiftAmount = 0;
			}
			break;

		case ARM64_ADR:
			OutInfo->Category = VERSE_ARM64_CATEGORY_ADR;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->DestRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
			}
			if (Instr.operands[1].operandClass == LABEL)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate - (int64_t)PC;
			}
			break;

		case ARM64_ADRP:
			OutInfo->Category = VERSE_ARM64_CATEGORY_ADRP;
			if (Instr.operands[0].operandClass == REG)
			{
				OutInfo->DestRegister = ExtractRegNumber(Instr.operands[0].reg[0]);
			}
			if (Instr.operands[1].operandClass == LABEL)
			{
				OutInfo->Immediate = (int64_t)Instr.operands[1].immediate - (int64_t)(PC & ~0xFFFULL);
			}
			break;

		default:
			break;
	}

	return true;
}

const char* VerseARM64Disassemble(const uint32_t* PC, char* Buffer, size_t Size)
{
	Instruction Instr;
	int Status = aarch64_decompose(*PC, &Instr, (uint64_t)(uintptr_t)PC);
	if (Status == DECODE_STATUS_OK)
	{
		aarch64_disassemble(&Instr, Buffer, Size);
	}
	else
	{
		Buffer[0] = '\0';
	}
	return Buffer;
}

#ifdef __clang__
#pragma clang diagnostic pop
#endif

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#else

/* Keep the translation unit non-empty when the disassembler is compiled out. */
typedef int VerseBinjaDisabled;

#endif
