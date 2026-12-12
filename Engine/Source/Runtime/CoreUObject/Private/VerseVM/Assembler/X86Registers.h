// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2019 Metrological Group B.V.
 * Copyright (C) 2019 Igalia S.L.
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

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY

// Macro(Id, Name)
#define VERSE_X86_FOR_EACH_GP_REGISTER(Macro) \
	Macro(RAX, "rax") \
	Macro(RCX, "rcx") \
	Macro(RDX, "rdx") \
	Macro(RBX, "rbx") \
	Macro(RSP, "rsp") \
	Macro(RBP, "rbp") \
	Macro(RSI, "rsi") \
	Macro(RDI, "rdi") \
	Macro(R8, "r8") \
	Macro(R9, "r9") \
	Macro(R10, "r10") \
	Macro(R11, "r11") \
	Macro(R12, "r12") \
	Macro(R13, "r13") \
	Macro(R14, "r14") \
	Macro(R15, "r15")

#define VERSE_X86_FOR_EACH_FP_REGISTER(Macro) \
	Macro(XMM0, "xmm0") \
	Macro(XMM1, "xmm1") \
	Macro(XMM2, "xmm2") \
	Macro(XMM3, "xmm3") \
	Macro(XMM4, "xmm4") \
	Macro(XMM5, "xmm5") \
	Macro(XMM6, "xmm6") \
	Macro(XMM7, "xmm7") \
	Macro(XMM8, "xmm8") \
	Macro(XMM9, "xmm9") \
	Macro(XMM10, "xmm10") \
	Macro(XMM11, "xmm11") \
	Macro(XMM12, "xmm12") \
	Macro(XMM13, "xmm13") \
	Macro(XMM14, "xmm14") \
	Macro(XMM15, "xmm15")

#define VERSE_X86_FOR_EACH_SP_REGISTER(Macro) \
	Macro(RIP, "rip") \
	Macro(EFLAGS, "eflags")

namespace Verse::X86Registers
{

#define VERSE_X86_REGISTER_ID(Id, Name) Id,

enum ERegisterID : int8
{
	VERSE_X86_FOR_EACH_GP_REGISTER(VERSE_X86_REGISTER_ID)
	InvalidGPRReg = -1,
};

enum ESPRegisterID : int8
{
	VERSE_X86_FOR_EACH_SP_REGISTER(VERSE_X86_REGISTER_ID)
};

enum EXMMRegisterID : int8
{
	VERSE_X86_FOR_EACH_FP_REGISTER(VERSE_X86_REGISTER_ID)
	InvalidFPRReg = -1,
};

#undef VERSE_X86_REGISTER_ID

} // namespace Verse::X86Registers

#endif // WITH_VERSE_VM_JIT
