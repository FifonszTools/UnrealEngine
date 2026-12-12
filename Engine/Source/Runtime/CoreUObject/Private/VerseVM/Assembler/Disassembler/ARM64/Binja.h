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

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

const char* VerseARM64Disassemble(const uint32_t* PC, char* Buffer, size_t Size);

typedef enum
{
	VERSE_ARM64_CATEGORY_OTHER = 0,
	VERSE_ARM64_CATEGORY_BRANCH_UNCONDITIONAL,
	VERSE_ARM64_CATEGORY_BRANCH_CONDITIONAL,
	VERSE_ARM64_CATEGORY_BRANCH_COMPARE,
	VERSE_ARM64_CATEGORY_BRANCH_TEST,
	VERSE_ARM64_CATEGORY_BRANCH_REGISTER,
	VERSE_ARM64_CATEGORY_MOVZ,
	VERSE_ARM64_CATEGORY_MOVN,
	VERSE_ARM64_CATEGORY_MOVK,
	VERSE_ARM64_CATEGORY_MOV,
	VERSE_ARM64_CATEGORY_ADR,
	VERSE_ARM64_CATEGORY_ADRP,
} EVerseARM64InstructionCategory;

typedef struct
{
	EVerseARM64InstructionCategory Category;
	int64_t Immediate;
	uint8_t DestRegister;
	uint8_t SrcRegister;
	uint8_t ShiftAmount;
	uint8_t Is64Bit;
	uint8_t IsLink;
} FVerseARM64InstructionInfo;

bool VerseARM64GetInstructionInfo(uint32_t Instruction, uint64_t PC, FVerseARM64InstructionInfo* OutInfo);

#ifdef __cplusplus
}
#endif
