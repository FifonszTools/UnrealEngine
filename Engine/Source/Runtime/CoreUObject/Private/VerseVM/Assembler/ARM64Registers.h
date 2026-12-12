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

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY

// Macro(Id, Name)
#define VERSE_ARM64_FOR_EACH_GP_REGISTER(Macro) \
	Macro(X0, "x0") \
	Macro(X1, "x1") \
	Macro(X2, "x2") \
	Macro(X3, "x3") \
	Macro(X4, "x4") \
	Macro(X5, "x5") \
	Macro(X6, "x6") \
	Macro(X7, "x7") \
	Macro(X8, "x8") \
	Macro(X9, "x9") \
	Macro(X10, "x10") \
	Macro(X11, "x11") \
	Macro(X12, "x12") \
	Macro(X13, "x13") \
	Macro(X14, "x14") \
	Macro(X15, "x15") \
	Macro(X16, "x16") \
	Macro(X17, "x17") \
	Macro(X18, "x18") \
	Macro(X19, "x19") \
	Macro(X20, "x20") \
	Macro(X21, "x21") \
	Macro(X22, "x22") \
	Macro(X23, "x23") \
	Macro(X24, "x24") \
	Macro(X25, "x25") \
	Macro(X26, "x26") \
	Macro(X27, "x27") \
	Macro(X28, "x28") \
	Macro(FP, "fp") \
	Macro(LR, "lr") \
	Macro(SP, "sp")

#define VERSE_ARM64_FOR_EACH_REGISTER_ALIAS(Macro) \
	Macro(IP0, "ip0", X16) \
	Macro(IP1, "ip1", X17) \
	Macro(X29, "x29", FP) \
	Macro(X30, "x30", LR) \
	Macro(ZR, "zr", 0x3f)

#define VERSE_ARM64_FOR_EACH_SP_REGISTER(Macro) \
	Macro(PC, "pc") \
	Macro(NZCV, "nzcv") \
	Macro(FPSR, "fpsr")

#define VERSE_ARM64_FOR_EACH_FP_REGISTER(Macro) \
	Macro(Q0, "q0") \
	Macro(Q1, "q1") \
	Macro(Q2, "q2") \
	Macro(Q3, "q3") \
	Macro(Q4, "q4") \
	Macro(Q5, "q5") \
	Macro(Q6, "q6") \
	Macro(Q7, "q7") \
	Macro(Q8, "q8") \
	Macro(Q9, "q9") \
	Macro(Q10, "q10") \
	Macro(Q11, "q11") \
	Macro(Q12, "q12") \
	Macro(Q13, "q13") \
	Macro(Q14, "q14") \
	Macro(Q15, "q15") \
	Macro(Q16, "q16") \
	Macro(Q17, "q17") \
	Macro(Q18, "q18") \
	Macro(Q19, "q19") \
	Macro(Q20, "q20") \
	Macro(Q21, "q21") \
	Macro(Q22, "q22") \
	Macro(Q23, "q23") \
	Macro(Q24, "q24") \
	Macro(Q25, "q25") \
	Macro(Q26, "q26") \
	Macro(Q27, "q27") \
	Macro(Q28, "q28") \
	Macro(Q29, "q29") \
	Macro(Q30, "q30") \
	Macro(Q31, "q31")

namespace Verse::ARM64Registers
{

#define VERSE_ARM64_REGISTER_ID(Id, Name) Id,
#define VERSE_ARM64_REGISTER_ALIAS(Id, Name, Alias) Id = Alias,

enum ERegisterID : int8
{
	VERSE_ARM64_FOR_EACH_GP_REGISTER(VERSE_ARM64_REGISTER_ID)
	VERSE_ARM64_FOR_EACH_REGISTER_ALIAS(VERSE_ARM64_REGISTER_ALIAS)
	InvalidGPRReg = -1,
};

enum ESPRegisterID : int8
{
	VERSE_ARM64_FOR_EACH_SP_REGISTER(VERSE_ARM64_REGISTER_ID)
};

enum EFPRegisterID : int8
{
	VERSE_ARM64_FOR_EACH_FP_REGISTER(VERSE_ARM64_REGISTER_ID)
	InvalidFPRReg = -1,
};

#undef VERSE_ARM64_REGISTER_ID
#undef VERSE_ARM64_REGISTER_ALIAS

static constexpr bool IsSp(ERegisterID Reg) { return Reg == SP; }
static constexpr bool IsZr(ERegisterID Reg) { return Reg == ZR; }

} // namespace Verse::ARM64Registers

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY
