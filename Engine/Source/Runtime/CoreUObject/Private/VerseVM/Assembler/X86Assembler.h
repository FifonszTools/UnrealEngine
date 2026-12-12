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

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY

#include "VerseVM/Assembler/AssemblerBuffer.h"
#include "VerseVM/Assembler/AssemblerCommon.h"
#include "VerseVM/Assembler/X86Registers.h"

// The assembler encodes register numbers and immediates into narrower fields throughout; the
// narrowing is intentional and checked where it matters.
PRAGMA_DISABLE_UNSAFE_TYPECAST_WARNINGS
PRAGMA_DISABLE_SHADOW_VARIABLE_WARNINGS

namespace Verse
{

class FX86Assembler
{
public:
	typedef X86Registers::ERegisterID RegisterID;

	static constexpr RegisterID FirstRegister() { return X86Registers::RAX; }
	static constexpr RegisterID LastRegister()
	{
		return X86Registers::R15;
	}
	static constexpr unsigned NumberOfRegisters() { return LastRegister() - FirstRegister() + 1; }

	typedef X86Registers::ESPRegisterID SPRegisterID;

	static constexpr SPRegisterID FirstSPRegister() { return X86Registers::RIP; }
	static constexpr SPRegisterID LastSPRegister() { return X86Registers::EFLAGS; }
	static constexpr unsigned NumberOfSPRegisters() { return LastSPRegister() - FirstSPRegister() + 1; }

	typedef X86Registers::EXMMRegisterID XMMRegisterID;
	typedef XMMRegisterID FPRegisterID;

	static constexpr FPRegisterID FirstFPRegister() { return X86Registers::XMM0; }
	static constexpr FPRegisterID LastFPRegister()
	{
		return X86Registers::XMM15;
	}
	static constexpr unsigned NumberOfFPRegisters() { return LastFPRegister() - FirstFPRegister() + 1; }

	static const char* GprName(RegisterID Id)
	{
		checkSlow(Id >= FirstRegister() && Id <= LastRegister());
		static constexpr const char* NameForRegister[NumberOfRegisters()] = {
#define REGISTER_NAME(Id, Name) Name,
			VERSE_X86_FOR_EACH_GP_REGISTER(REGISTER_NAME)
#undef REGISTER_NAME
		};
		return NameForRegister[Id];
	}

	static const char* SprName(SPRegisterID Id)
	{
		checkSlow(Id >= FirstSPRegister() && Id <= LastSPRegister());
		static constexpr const char* NameForRegister[NumberOfSPRegisters()] = {
#define REGISTER_NAME(Id, Name) Name,
			VERSE_X86_FOR_EACH_SP_REGISTER(REGISTER_NAME)
#undef REGISTER_NAME
		};
		return NameForRegister[Id];
	}

	static const char* FprName(FPRegisterID Reg)
	{
		checkSlow(Reg >= FirstFPRegister() && Reg <= LastFPRegister());
		static constexpr const char* NameForRegister[NumberOfFPRegisters()] = {
#define REGISTER_NAME(Id, Name) Name,
			VERSE_X86_FOR_EACH_FP_REGISTER(REGISTER_NAME)
#undef REGISTER_NAME
		};
		return NameForRegister[Reg];
	}

	typedef enum
	{
		ConditionO,
		ConditionNO,
		ConditionB,
		ConditionAE,
		ConditionE,
		ConditionNE,
		ConditionBE,
		ConditionA,
		ConditionS,
		ConditionNS,
		ConditionP,
		ConditionNP,
		ConditionL,
		ConditionGE,
		ConditionLE,
		ConditionG,

		ConditionC = ConditionB,
		ConditionNC = ConditionAE,
	} ECondition;

private:
	// EOneByteOpcodeID Defines the Bytecode for 1 byte Instruction. It also contains the Prefixes
	// for two bytes Instructions.
	// ETwoByteOpcodeID, EThreeByteOpcodeID define the Opcodes for the Multibytes Instructions.
	//
	// The encoding for each instruction can be Found in the Intel Architecture Manual in the Appendix
	// "Opcode Map."
	//
	// Each Opcode can have A Suffix Describing the type of Argument. The Full List of Suffixes is
	// In the "Key to Abbreviations" section of the "Opcode Map".
	// The most Common argument types Are:
	//     -E: The argument is either A GPR or A memory Address.
	//     -G: The argument is A GPR.
	//     -I: The argument is an Immediate.
	// The most Common Sizes Are:
	//     -V: 32 or 64bit Depending on the Operand-Size Attribute.
	//     -Z: 32bit in both 32bit and 64bit Mode. Common for immediate Values.
	typedef enum
	{
		OP_ADD_EbGb = 0x00,
		PRE_SSE_00 = 0x00,
		OP_ADD_EvGv = 0x01,
		OP_ADD_GvEv = 0x03,
		OP_ADD_EAXIv = 0x05,
		OP_OR_EvGb = 0x08,
		OP_OR_EvGv = 0x09,
		OP_OR_GvEv = 0x0B,
		OP_OR_EAXIv = 0x0D,
		OP_2BYTE_ESCAPE = 0x0F,
		OP_AND_EvGb = 0x20,
		OP_AND_EvGv = 0x21,
		OP_AND_GvEv = 0x23,
		OP_SUB_EvGb = 0x28,
		OP_SUB_EvGv = 0x29,
		OP_SUB_GvEv = 0x2B,
		OP_SUB_EAXIv = 0x2D,
		PRE_PREDICT_BRANCH_NOT_TAKEN = 0x2E,
		OP_XOR_EvGb = 0x30,
		OP_XOR_EvGv = 0x31,
		OP_XOR_GvEv = 0x33,
		OP_XOR_EAXIv = 0x35,
		OP_CMP_EvGv = 0x39,
		OP_CMP_GvEv = 0x3B,
		OP_CMP_EAXIv = 0x3D,
		PRE_REX = 0x40,
		OP_PUSH_EAX = 0x50,
		OP_POP_EAX = 0x58,
		OP_MOVSXD_GvEv = 0x63,
		PRE_GS = 0x65,
		PRE_OPERAND_SIZE = 0x66,
		PRE_SSE_66 = 0x66,
		OP_PUSH_Iz = 0x68,
		OP_IMUL_GvEvIz = 0x69,
		OP_GROUP1_EbIb = 0x80,
		OP_GROUP1_EvIz = 0x81,
		OP_GROUP1_EvIb = 0x83,
		OP_TEST_EbGb = 0x84,
		OP_TEST_EvGv = 0x85,
		OP_XCHG_EvGb = 0x86,
		OP_XCHG_EvGv = 0x87,
		OP_MOV_EbGb = 0x88,
		OP_MOV_EvGv = 0x89,
		OP_MOV_GvEv = 0x8B,
		OP_LEA = 0x8D,
		OP_GROUP1A_Ev = 0x8F,
		OP_NOP = 0x90,
		OP_XCHG_EAX = 0x90,
		OP_PAUSE = 0x90,
		OP_CDQ = 0x99,
		OP_MOV_EAXOv = 0xA1,
		OP_MOV_OvEAX = 0xA3,
		OP_TEST_ALIb = 0xA8,
		OP_TEST_EAXIv = 0xA9,
		OP_MOV_EAXIv = 0xB8,
		OP_GROUP2_EvIb = 0xC1,
		OP_RET = 0xC3,
		OP_GROUP11_EvIb = 0xC6,
		OP_GROUP11_EvIz = 0xC7,
		OP_INT3 = 0xCC,
		OP_GROUP2_Ev1 = 0xD1,
		OP_GROUP2_EvCL = 0xD3,
		OP_ESCAPE_D9 = 0xD9,
		OP_ESCAPE_DD = 0xDD,
		OP_CALL_rel32 = 0xE8,
		OP_JMP_rel32 = 0xE9,
		PRE_LOCK = 0xF0,
		PRE_SSE_F2 = 0xF2,
		PRE_SSE_F3 = 0xF3,
		OP_HLT = 0xF4,
		OP_GROUP3_Eb = 0xF6,
		OP_GROUP3_EbIb = 0xF6,
		OP_GROUP3_Ev = 0xF7,
		OP_GROUP3_EvIz = 0xF7, // OP_GROUP3_Ev has an immediate, when instruction is A Test.
		OP_GROUP5_Ev = 0xFF,
	} EOneByteOpcodeID;

	typedef enum
	{
		OP2_UD2 = 0xB,
		OP2_MOVSD_VsdWsd = 0x10,
		OP2_MOVUPS_VsdWsd = 0x10,
		OP2_MOVSS_VsdWsd = 0x10,
		OP2_MOVSD_WsdVsd = 0x11,
		OP2_MOVUPS_WsdVsd = 0x11,
		OP2_MOVSS_WsdVsd = 0x11,
		OP2_MOVDDUP_VqWq = 0x12,
		OP2_MOVHLPS_VqUq = 0x12,
		OP2_MOVSLDUP_VqWq = 0x12,
		OP2_UNPCKLPD_VpdWpd = 0x14,
		OP2_UNPCKHPD_VpdWpd = 0x15,
		OP2_MOVSHDUP_VqWq = 0x16,
		OP2_MOVLHPS_VqUq = 0x16,
		OP2_MOVAPD_VpdWpd = 0x28,
		OP2_MOVAPS_VpsWps = 0x28,
		OP2_MOVAPS_WpsVps = 0x29,
		OP2_CVTSI2SS_VssEs = 0x2A,
		OP2_CVTSI2SD_VsdEd = 0x2A,
		OP2_CVTTSD2SI_GdWsd = 0x2C,
		OP2_CVTTSS2SI_GdWsd = 0x2C,
		OP2_UCOMISS_VssWss = 0x2E,
		OP2_UCOMISD_VsdWsd = 0x2E,
		OP2_RDTSC = 0x31,
		OP2_3BYTE_ESCAPE_38 = 0x38,
		OP2_3BYTE_ESCAPE_3A = 0x3A,
		OP2_CMOVCC = 0x40,
		OP2_MOVMSKPD_VdEd = 0x50,
		OP2_SQRTSD_VsdWsd = 0x51,
		OP2_SQRTSS_VssWss = 0x51,
		OP2_ANDPS_VpsWps = 0x54,
		OP2_ANDPD_VpdWpd = 0x54,
		OP2_ANDNPS_VpsWps = 0x55,
		OP2_ANDNPD_VpdWpd = 0x55,
		OP2_ORPS_VpsWps = 0x56,
		OP2_ORPD_VpdWpd = 0x56,
		OP2_XORPS_VpsWps = 0x57,
		OP2_XORPD_VpdWpd = 0x57,
		OP2_ADDSD_VsdWsd = 0x58,
		OP2_MULSD_VsdWsd = 0x59,
		OP2_CVTSD2SS_VsdWsd = 0x5A,
		OP2_CVTPS2PD_VsdWsd = 0x5A,
		OP2_CVTSS2SD_VsdWsd = 0x5A,
		OP2_CVTPD2PS_VsdWsd = 0x5A,
		OP2_CVTDQ2PS_VsdWsd = 0x5B,
		OP2_SUBSD_VsdWsd = 0x5C,
		OP2_MINPS_VpsWps = 0x5D,
		OP2_MINPD_VpdWpd = 0x5D,
		OP2_DIVSD_VsdWsd = 0x5E,
		OP2_MAXPS_VpsWps = 0x5F,
		OP2_MAXPD_VpdWpd = 0x5F,
		OP2_PUNPCKLBW_VdqWdq = 0x60,
		OP2_PUNPCKLWD_VdqWdq = 0x61,
		OP2_PUNPCKLDQ_VdqWdq = 0x62,
		OP2_PACKSSWB_VdqWdq = 0x63,
		OP2_PACKUSWB_VdqWdq = 0x67,
		OP2_PUNPCKHBW_VdqWdq = 0x68,
		OP2_PUNPCKHWD_VdqWdq = 0x69,
		OP2_PUNPCKHDQ_VdqWdq = 0x6A,
		OP2_PACKSSDW_VdqWdq = 0x6B,
		OP2_PUNPCKLQDQ_VdqWdq = 0x6C,
		OP2_MOVD_VdEd = 0x6E,
		OP2_MOVQ_PqQq = 0x6E,
		OP2_MOVDQA_VdqWdq = 0x6F,
		OP2_PSHUFD_VdqWdqIb = 0x70,
		OP2_PSHUFLW_VdqWdqIb = 0x70,
		OP2_PSHUFHW_VdqWdqIb = 0x70,
		OP2_PSLLW_UdqIb = 0x71,
		OP2_PSRLW_UdqIb = 0x71,
		OP2_PSRAW_UdqIb = 0x71,
		OP2_PSLLD_UdqIb = 0x72,
		OP2_PSRLD_UdqIb = 0x72,
		OP2_PSRAD_UdqIb = 0x72,
		OP2_PSLLQ_UdqIb = 0x73,
		OP2_PSRLQ_UdqIb = 0x73,
		OP2_VZEROUPPER = 0x77,
		OP2_MOVD_EdVd = 0x7E,
		OP2_MOVQ_QqPq = 0x7E,
		OP2_JCC_rel32 = 0x80,
		OP_SETCC = 0x90,
		OP2_CPUID = 0xA2,
		OP2_BT_EvEv = 0xA3,
		OP2_3BYTE_ESCAPE_AE = 0xAE,
		OP2_IMUL_GvEv = 0xAF,
		OP2_CMPXCHGb = 0xB0,
		OP2_CMPXCHG = 0xB1,
		OP2_BTR = 0xB3,
		OP2_MOVZX_GvEb = 0xB6,
		OP2_POPCNT = 0xB8,
		OP2_GROUP_BT_EvIb = 0xBA,
		OP2_BSF = 0xBC,
		OP2_TZCNT = 0xBC,
		OP2_BSR = 0xBD,
		OP2_LZCNT = 0xBD,
		OP2_MOVSX_GvEb = 0xBE,
		OP2_MOVZX_GvEw = 0xB7,
		OP2_MOVSX_GvEw = 0xBF,
		OP2_XADDb = 0xC0,
		OP2_XADD = 0xC1,
		OP2_PINSRW_VdqRdqp = 0xC4,
		OP2_PEXTRW_GdUdIb = 0xC5,
		OP2_SHUFPD_VpdWpdIb = 0xC6,
		OP2_SHUFPS_VpdWpdIb = 0xC6,
		OP2_BSWAP = 0xC8,
		OP2_PSUBUSB_VdqWdq = 0xD8,
		OP2_PSUBUSW_VdqWdq = 0xD9,
		OP2_VPAND_VxHxWx = 0xDB,
		OP2_PADDUSB_VdqWdq = 0xDC,
		OP2_PADDUSW_VdqWdq = 0xDD,
		OP2_PAVGB_VdqWdq = 0xE0,
		OP2_PAVGW_VdqWdq = 0xE3,
		OP2_PMULHUW_VdqWdq = 0xE4,
		OP2_PMULHW_VdqWdq = 0xE5,
		OP2_CVTDQ2PD_VdqWdq = 0xE6,
		OP2_CVTDPD2DQ_VdqWdq = 0xE6,
		OP2_PSUBSB_VdqWdq = 0xE8,
		OP2_PSUBSW_VdqWdq = 0xE9,
		OP2_POR_VdqWdq = 0XEB,
		OP2_PADDSB_VdqWdq = 0xEC,
		OP2_PADDSW_VdqWdq = 0xED,
		OP2_PXOR_VdqWdq = 0xEF,
		OP2_PADDB_VdqWdq = 0xFC,
		OP2_PADDW_VdqWdq = 0xFD,
		OP2_PADDD_VdqWdq = 0xFE,
		OP2_PADDQ_VdqWdq = 0xD4,
		OP2_PSUBB_VdqWdq = 0xF8,
		OP2_PSUBW_VdqWdq = 0xF9,
		OP2_PSUBD_VdqWdq = 0xFA,
		OP2_PSUBQ_VdqWdq = 0xFB,
		OP2_PMULLW_VdqWdq = 0xD5,
		OP2_PMOVMSKB_GdqpUdq = 0xD7,
		OP2_ADDPS_VpsWps = 0x58,
		OP2_ADDPD_VpdWpd = 0x58,
		OP2_SUBPS_VpsWps = 0x5C,
		OP2_SUBPD_VpdWpd = 0x5C,
		OP2_MULPS_VpsWps = 0x59,
		OP2_MULPD_VpdWpd = 0x59,
		OP2_DIVPS_VpsWps = 0x5E,
		OP2_DIVPD_VpdWpd = 0x5E,
		OP2_DIVSS_VpsWps = 0x5E,
		OP2_SQRTPS_VpsWps = 0x51,
		OP2_SQRTPD_VpdWpd = 0x51,
		OP2_PMADDWD_VdqWdq = 0xF5,
		OP2_VPSLLD_VxHxWx = 0x72,
		OP2_PCMPEQB_VdqWdq = 0x74,
		OP2_PCMPEQW_VdqWdq = 0x75,
		OP2_PCMPEQD_VdqWdq = 0x76,
		OP2_PCMPGTB_VdqWdq = 0x64,
		OP2_PCMPGTW_VdqWdq = 0x65,
		OP2_PCMPGTD_VdqWdq = 0x66,
		OP2_CMPPS_VpsWpsIb = 0xC2,
		OP2_CMPPD_VpdWpdIb = 0xC2,
		OP2_PMAXSW_VdqWdq = 0xEE,
		OP2_PMAXUB_VdqWdq = 0xDE,
		OP2_PMINSW_VdqWdq = 0xEA,
		OP2_PMINUB_VdqWdq = 0xDA,
		OP2_PSRLW_VdqWdq = 0xD1,
		OP2_PSRLD_VdqWdq = 0xD2,
		OP2_PSRLQ_VdqWdq = 0xD3,
		OP2_PSRAW_VdqWdq = 0xE1,
		OP2_PSRAD_VdqWdq = 0xE2,
		OP2_PSLLW_VdqWdq = 0xF1,
		OP2_PSLLD_VdqWdq = 0xF2,
		OP2_PSLLQ_VdqWdq = 0xF3,
		OP2_PMULUDQ_VdqWdq = 0xF4,
		OP2_PMOVMSKB_EqWdq = 0xD7,
		OP2_MOVMSKPS_EqWps = 0x50,
		OP2_MOVMSKPD_EqWpd = 0x50,
	} ETwoByteOpcodeID;

	typedef enum
	{
		OP3_PSHUFB_VdqWdq = 0x00,
		OP3_PMADDUBSW_VpdWpd = 0x04,
		OP3_ROUNDPD_MbVdqIb = 0x09,
		OP3_ROUNDSS_VssWssIb = 0x0A,
		OP3_ROUNDSD_VsdWsdIb = 0x0B,
		OP3_VPBLENDW_VxHxWxIb = 0x0E,
		OP3_PEXTRB_MbVdqIb = 0x14,
		OP3_PEXTRW_MwVdqIb = 0x15,
		OP3_PEXTRD_EyVdqIb = 0x16,
		OP3_PEXTRQ_EyVdqIb = 0x16,
		OP3_EXTRACTPS_EdVdqIb = 0x17,
		OP3_VBROADCASTSS_VxWd = 0x18,
		OP3_VBROADCASTSD_VxWd = 0x19,
		OP3_PABSB_VdqWdq = 0x1C,
		OP3_PABSW_VdqWdq = 0x1D,
		OP3_PABSD_VdqWdq = 0x1E,
		OP3_VPMOVSXBW_VxUx = 0x20,
		OP3_PINSRB_VdqRdqpIb = 0x20,
		OP3_INSERTPS_VpsUpsIb = 0x21,
		OP3_PINSRD_VdqEdIb = 0x22,
		OP3_PINSRQ_VdqEqbIb = 0x22,
		OP3_VPMOVSXWD_VxUx = 0x23,
		OP3_VPMOVSXDQ_VxUx = 0x25,
		OP3_PMULDQ_VdqWdq = 0x28,
		OP3_VPACKUSDW_VxHxWx = 0x2B,
		OP3_VPMOVZXBW_VxUx = 0x30,
		OP3_VPMOVZXWD_VxUx = 0x33,
		OP3_VPMOVZXDQ_VxUx = 0x35,
		OP3_BLENDVPD_VpdWpdXMM0 = 0x4B,
		OP3_VPBROADCASTD_VxUx = 0x58,
		OP3_VPBROADCASTQ_VxUx = 0x59,
		OP3_VPBROADCASTB_VxUx = 0x78,
		OP3_VPBROADCASTW_VxUx = 0x79,
		OP3_LFENCE = 0xE8,
		OP3_MFENCE = 0xF0,
		OP3_SFENCE = 0xF8,
		OP3_ROUNDPS_VpsWpsIb = 0x08,
		OP3_ROUNDPD_VpdWpdIb = 0x09,
		OP3_PMULLD_VdqWdq = 0x40,
		OP3_PCMPEQQ_VdqWdq = 0x29,
		OP3_PCMPGTQ_VdqWdq = 0x37,
		OP3_PMINSB_VdqWdq = 0x38,
		OP3_PMINSD_VdqWdq = 0x39,
		OP3_PMINUW_VdqWdq = 0x3A,
		OP3_PMINUD_VdqWdq = 0x3B,
		OP3_PMAXSB_VdqWdq = 0x3C,
		OP3_PMAXSD_VdqWdq = 0x3D,
		OP3_PMAXUW_VdqWdq = 0x3E,
		OP3_PMAXUD_VdqWdq = 0x3F,
		OP3_PTEST_VdqWdq = 0x17,
	} EThreeByteOpcodeID;

	ETwoByteOpcodeID Cmovcc(ECondition Cond)
	{
		return (ETwoByteOpcodeID)(OP2_CMOVCC + static_cast<ETwoByteOpcodeID>(Cond));
	}

	ETwoByteOpcodeID JccRel32(ECondition Cond)
	{
		return (ETwoByteOpcodeID)(OP2_JCC_rel32 + static_cast<ETwoByteOpcodeID>(Cond));
	}

	ETwoByteOpcodeID SetccOpcode(ECondition Cond)
	{
		return (ETwoByteOpcodeID)(OP_SETCC + static_cast<ETwoByteOpcodeID>(Cond));
	}

	typedef enum
	{
		GROUP1_OP_ADD = 0,
		GROUP1_OP_OR = 1,
		GROUP1_OP_ADC = 2,
		GROUP1_OP_AND = 4,
		GROUP1_OP_SUB = 5,
		GROUP1_OP_XOR = 6,
		GROUP1_OP_CMP = 7,

		GROUP1A_OP_POP = 0,

		GROUP2_OP_ROL = 0,
		GROUP2_OP_ROR = 1,
		GROUP2_OP_RCL = 2,
		GROUP2_OP_RCR = 3,

		GROUP2_OP_SHL = 4,
		GROUP2_OP_SHR = 5,
		GROUP2_OP_SAR = 7,

		GROUP3_OP_TEST = 0,
		GROUP3_OP_NOT = 2,
		GROUP3_OP_NEG = 3,
		GROUP3_OP_MUL = 4,
		GROUP3_OP_IMUL = 5,
		GROUP3_OP_DIV = 6,
		GROUP3_OP_IDIV = 7,

		GROUP5_OP_CALLN = 2,
		GROUP5_OP_JMPN = 4,
		GROUP5_OP_PUSH = 6,

		GROUP11_MOV = 0,

		GROUP14_OP_PSLLD = 6,
		GROUP14_OP_PSLLQ = 6,
		GROUP14_OP_PSRAQ = 4,
		GROUP14_OP_PSRLQ = 2,

		ESCAPE_D9_FSTP_singleReal = 3,
		ESCAPE_DD_FSTP_doubleReal = 3,

		GROUP_BT_OP_BT = 4,
	} EGroupOpcodeID;

	class FX86InstructionFormatter;

public:
	FX86Assembler() = default;
	FX86Assembler(const FX86Assembler&) = delete;
	FX86Assembler& operator=(const FX86Assembler&) = delete;
	FX86Assembler(FX86Assembler&&) = delete;
	FX86Assembler& operator=(FX86Assembler&&) = delete;

	FAssemblerBuffer& Buffer() { return Formatter.Buffer; }

	// Stack Operations:

	void Push_r(RegisterID Reg)
	{
		Formatter.OneByteOp(OP_PUSH_EAX, Reg);
	}

	void Pop_r(RegisterID Reg)
	{
		Formatter.OneByteOp(OP_POP_EAX, Reg);
	}

	void Push_i32(int Imm)
	{
		Formatter.OneByteOp(OP_PUSH_Iz);
		Formatter.Immediate32(Imm);
	}

	void Push_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP5_OP_PUSH, Base, Offset);
	}

	void Pop_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1A_Ev, GROUP1A_OP_POP, Base, Offset);
	}

	// Arithmetic Operations:

	void Addl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_ADD_EvGv, Src, Dst);
	}

	void Addl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_ADD_GvEv, Dst, Base, Offset);
	}

	void Addl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_ADD_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Addl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_ADD_EvGv, Src, Base, Offset);
	}

	void Addl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_ADD_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Addb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_ADD_EbGb, Src, Base, Offset);
	}

	void Addb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_ADD_EbGb, Src, Base, Index, Scale, Offset);
	}

	void Addw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp8(OP_ADD_EvGv, Src, Base, Offset);
	}

	void Addw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp8(OP_ADD_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Addl_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_ADD, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp(OP_ADD_EAXIv);
			else
				Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_ADD, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Addl_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_ADD, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_ADD, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Addl_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_ADD, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_ADD, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Addb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_GROUP1_EbIb, GROUP1_OP_ADD, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Addb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_GROUP1_EbIb, GROUP1_OP_ADD, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Addw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp8(OP_GROUP1_EvIb, GROUP1_OP_ADD, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp8(OP_GROUP1_EvIz, GROUP1_OP_ADD, Base, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Addw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp8(OP_GROUP1_EvIb, GROUP1_OP_ADD, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp8(OP_GROUP1_EvIz, GROUP1_OP_ADD, Base, Index, Scale, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Addq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_ADD_EvGv, Src, Dst);
	}

	void Addq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_ADD_GvEv, Dst, Base, Offset);
	}

	void Addq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_ADD_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Addq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_ADD_EvGv, Src, Base, Offset);
	}

	void Addq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_ADD_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Addq_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_ADD, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp64(OP_ADD_EAXIv);
			else
				Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_ADD, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Addq_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_ADD, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_ADD, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Addq_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_ADD, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_ADD, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Andl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_AND_EvGv, Src, Dst);
	}

	void Andl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_AND_GvEv, Dst, Base, Offset);
	}

	void Andl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_AND_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Andw_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Andl_mr(Offset, Base, Dst);
	}

	void Andw_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Andl_mr(Offset, Base, Index, Scale, Dst);
	}

	void Andl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_AND_EvGv, Src, Base, Offset);
	}

	void Andl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_AND_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Andw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Andl_rm(Src, Offset, Base);
	}

	void Andw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Andl_rm(Src, Offset, Base, Index, Scale);
	}

	void Andb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_AND_EvGb, Src, Base, Offset);
	}

	void Andb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_AND_EvGb, Src, Base, Index, Scale, Offset);
	}

	void Andl_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_AND, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_AND, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Andl_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_AND, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_AND, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Andl_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_AND, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_AND, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Andw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_AND, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_AND, Base, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Andw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_AND, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_AND, Base, Index, Scale, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Andb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_AND, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Andb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_AND, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Andq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_AND_EvGv, Src, Dst);
	}

	void Andq_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_AND, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_AND, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Andq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_AND_GvEv, Dst, Base, Offset);
	}

	void Andq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_AND_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Andq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_AND_EvGv, Src, Base, Offset);
	}

	void Andq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_AND_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Andq_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_AND, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_AND, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Andq_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_AND, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_AND, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Dec_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP1_OP_OR, Dst);
	}

	void Decq_r(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP5_Ev, GROUP1_OP_OR, Dst);
	}

	void Inc_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP1_OP_ADD, Dst);
	}

	void Incq_r(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP5_Ev, GROUP1_OP_ADD, Dst);
	}

	void Incq_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_GROUP5_Ev, GROUP1_OP_ADD, Base, Offset);
	}

	void Incq_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_GROUP5_Ev, GROUP1_OP_ADD, Base, Index, Scale, Offset);
	}

	void Negl_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_NEG, Dst);
	}

	void Negq_r(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_NEG, Dst);
	}

	void Negq_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_NEG, Base, Offset);
	}

	void Negq_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_NEG, Base, Index, Scale, Offset);
	}

	void Negl_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_NEG, Base, Offset);
	}

	void Negl_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_NEG, Base, Index, Scale, Offset);
	}

	void Negw_m(int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Negl_m(Offset, Base);
	}

	void Negw_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Negl_m(Offset, Base, Index, Scale);
	}

	void Negb_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP3_Eb, GROUP3_OP_NEG, Base, Offset);
	}

	void Negb_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP3_Eb, GROUP3_OP_NEG, Base, Index, Scale, Offset);
	}

	void Notl_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_NOT, Dst);
	}

	void Notl_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_NOT, Base, Offset);
	}

	void Notl_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_NOT, Base, Index, Scale, Offset);
	}

	void Notw_m(int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Notl_m(Offset, Base);
	}

	void Notw_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Notl_m(Offset, Base, Index, Scale);
	}

	void Notb_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP3_Eb, GROUP3_OP_NOT, Base, Offset);
	}

	void Notb_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP3_Eb, GROUP3_OP_NOT, Base, Index, Scale, Offset);
	}

	void Notq_r(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_NOT, Dst);
	}

	void Notq_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_NOT, Base, Offset);
	}

	void Notq_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_NOT, Base, Index, Scale, Offset);
	}

	void Orl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_OR_EvGv, Src, Dst);
	}

	void Orl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_OR_GvEv, Dst, Base, Offset);
	}

	void Orl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_OR_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Orl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_OR_EvGv, Src, Base, Offset);
	}

	void Orl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_OR_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Orw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Orl_rm(Src, Offset, Base);
	}

	void Orw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Orl_rm(Src, Offset, Base, Index, Scale);
	}

	void Orb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_OR_EvGb, Src, Base, Offset);
	}

	void Orb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_OR_EvGb, Src, Base, Index, Scale, Offset);
	}

	void Orl_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_OR, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp(OP_OR_EAXIv);
			else
				Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_OR, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Orl_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_OR, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_OR, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Orl_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_OR, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_OR, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Orw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_OR, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_OR, Base, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Orw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_OR, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_OR, Base, Index, Scale, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Orb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_OR, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Orb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_OR, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Orq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_OR_EvGv, Src, Dst);
	}

	void Orq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_OR_GvEv, Dst, Base, Offset);
	}

	void Orq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_OR_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Orq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_OR_EvGv, Src, Base, Offset);
	}

	void Orq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_OR_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Orq_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_OR, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_OR, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Orq_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_OR, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_OR, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Orq_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_OR, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp64(OP_OR_EAXIv);
			else
				Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_OR, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Subl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_SUB_EvGv, Src, Dst);
	}

	void Subl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_SUB_GvEv, Dst, Base, Offset);
	}

	void Subl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_SUB_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Subl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_SUB_EvGv, Src, Base, Offset);
	}

	void Subl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_SUB_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Subw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_SUB_EvGv, Src, Base, Offset);
	}

	void Subw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_SUB_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Subb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_SUB_EvGb, Src, Base, Offset);
	}

	void Subb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_SUB_EvGb, Src, Base, Index, Scale, Offset);
	}

	void Subl_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_SUB, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp(OP_SUB_EAXIv);
			else
				Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_SUB, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Subl_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_SUB, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_SUB, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Subl_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_SUB, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_SUB, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Subw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_SUB, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_SUB, Base, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Subw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_SUB, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_SUB, Base, Index, Scale, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Subb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_SUB, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Subb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_SUB, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Subq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_SUB_EvGv, Src, Dst);
	}

	void Subq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_SUB_GvEv, Dst, Base, Offset);
	}

	void Subq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_SUB_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Subq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_SUB_EvGv, Src, Base, Offset);
	}

	void Subq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_SUB_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Subq_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_SUB, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp64(OP_SUB_EAXIv);
			else
				Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_SUB, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Subq_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_SUB, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_SUB, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Subq_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_SUB, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_SUB, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_XOR_EvGv, Src, Dst);
	}

	void Xorl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_XOR_GvEv, Dst, Base, Offset);
	}

	void Xorl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_XOR_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Xorl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_XOR_EvGv, Src, Base, Offset);
	}

	void Xorl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_XOR_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Xorl_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_XOR, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_XOR, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorl_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_XOR, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_XOR, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Xorl_rm(Src, Offset, Base);
	}

	void Xorw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Xorl_rm(Src, Offset, Base, Index, Scale);
	}

	void Xorw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_XOR, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_XOR, Base, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Xorw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_XOR, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_XOR, Base, Index, Scale, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Xorb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_XOR_EvGb, Src, Base, Offset);
	}

	void Xorb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_XOR_EvGb, Src, Base, Index, Scale, Offset);
	}

	void Xorb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_XOR, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Xorb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_XOR, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Xorl_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_XOR, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp(OP_XOR_EAXIv);
			else
				Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_XOR, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_XOR_EvGv, Src, Dst);
	}

	void Xorq_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_XOR, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp64(OP_XOR_EAXIv);
			else
				Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_XOR, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorq_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_XOR, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_XOR, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorq_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_XOR, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_XOR, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Xorq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_XOR_EvGv, Src, Base, Offset);
	}

	void Xorq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_XOR_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Xorq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_XOR_GvEv, Dst, Base, Offset);
	}

	void Xorq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_XOR_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Lzcnt_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_LZCNT, Dst, Src);
	}

	void Lzcnt_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_LZCNT, Dst, Base, Offset);
	}

	void Lzcntq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_LZCNT, Dst, Src);
	}

	void Lzcntq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_LZCNT, Dst, Base, Offset);
	}

	void Bsr_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_BSR, Dst, Src);
	}

	void Bsr_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_BSR, Dst, Base, Offset);
	}

	void Bsrq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_BSR, Dst, Src);
	}

	void Bsrq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_BSR, Dst, Base, Offset);
	}

	void Bswapl_r(RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_BSWAP, Dst);
	}

	void Bswapq_r(RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_BSWAP, Dst);
	}

	void Tzcnt_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_TZCNT, Dst, Src);
	}

	void Tzcntq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_TZCNT, Dst, Src);
	}

	void Bsf_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_BSF, Dst, Src);
	}

	void Bsfq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_BSF, Dst, Src);
	}

	void Btrq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_BTR, Dst, Src);
	}

	void Popcnt_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_POPCNT, Dst, Src);
	}

	void Popcnt_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_POPCNT, Dst, Base, Offset);
	}

	void Popcntq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_POPCNT, Dst, Src);
	}

	void Popcntq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_POPCNT, Dst, Base, Offset);
	}

private:
	template <EGroupOpcodeID Op>
	void ShiftInstruction32(int Imm, RegisterID Dst)
	{
		if (Imm == 1)
			Formatter.OneByteOp(OP_GROUP2_Ev1, Op, Dst);
		else
		{
			Formatter.OneByteOp(OP_GROUP2_EvIb, Op, Dst);
			Formatter.Immediate8(Imm & 31);
		}
	}

	template <EGroupOpcodeID Op>
	void ShiftInstruction16(int Imm, RegisterID Dst)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		if (Imm == 1)
			Formatter.OneByteOp(OP_GROUP2_Ev1, Op, Dst);
		else
		{
			Formatter.OneByteOp(OP_GROUP2_EvIb, Op, Dst);
			Formatter.Immediate8(Imm);
		}
	}

public:
	void Sarl_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction32<GROUP2_OP_SAR>(Imm, Dst);
	}

	void Sarl_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP2_EvCL, GROUP2_OP_SAR, Dst);
	}

	void Shrl_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction32<GROUP2_OP_SHR>(Imm, Dst);
	}

	void Shrl_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP2_EvCL, GROUP2_OP_SHR, Dst);
	}

	void Shll_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction32<GROUP2_OP_SHL>(Imm, Dst);
	}

	void Shll_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP2_EvCL, GROUP2_OP_SHL, Dst);
	}

	void Rorl_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction32<GROUP2_OP_ROR>(Imm, Dst);
	}

	void Rorl_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP2_EvCL, GROUP2_OP_ROR, Dst);
	}

	void Roll_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction32<GROUP2_OP_ROL>(Imm, Dst);
	}

	void Roll_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP2_EvCL, GROUP2_OP_ROL, Dst);
	}

	void Rolw_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction16<GROUP2_OP_ROL>(Imm, Dst);
	}

private:
	template <EGroupOpcodeID Op>
	void ShiftInstruction64(int Imm, RegisterID Dst)
	{
		if (Imm == 1)
			Formatter.OneByteOp64(OP_GROUP2_Ev1, Op, Dst);
		else
		{
			Formatter.OneByteOp64(OP_GROUP2_EvIb, Op, Dst);
			Formatter.Immediate8(Imm & 63);
		}
	}

public:
	void Sarq_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP2_EvCL, GROUP2_OP_SAR, Dst);
	}

	void Sarq_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction64<GROUP2_OP_SAR>(Imm, Dst);
	}

	void Shrq_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction64<GROUP2_OP_SHR>(Imm, Dst);
	}

	void Shrq_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP2_EvCL, GROUP2_OP_SHR, Dst);
	}

	void Shlq_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction64<GROUP2_OP_SHL>(Imm, Dst);
	}

	void Shlq_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP2_EvCL, GROUP2_OP_SHL, Dst);
	}

	void Rorq_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction64<GROUP2_OP_ROR>(Imm, Dst);
	}

	void Rorq_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP2_EvCL, GROUP2_OP_ROR, Dst);
	}

	void Rolq_i8r(int Imm, RegisterID Dst)
	{
		ShiftInstruction64<GROUP2_OP_ROL>(Imm, Dst);
	}

	void Rolq_CLr(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP2_EvCL, GROUP2_OP_ROL, Dst);
	}

	void Mull_r(RegisterID Reg)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_MUL, Reg);
	}

	void Mulq_r(RegisterID Reg)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_MUL, Reg);
	}

	void Imull_r(RegisterID Reg)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_IMUL, Reg);
	}

	void Imulq_r(RegisterID Reg)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_IMUL, Reg);
	}

	void Imull_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_IMUL_GvEv, Dst, Src);
	}

	void Imulq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_IMUL_GvEv, Dst, Src);
	}

	void Imull_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_IMUL_GvEv, Dst, Base, Offset);
	}

	void Imull_i32r(RegisterID Src, int32 Value, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_IMUL_GvEvIz, Dst, Src);
		Formatter.Immediate32(Value);
	}

	void Divl_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_DIV, Dst);
	}

	void Idivl_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP3_Ev, GROUP3_OP_IDIV, Dst);
	}

	void Divq_r(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_DIV, Dst);
	}

	void Idivq_r(RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP3_Ev, GROUP3_OP_IDIV, Dst);
	}

	// Comparisons:

	void Cmpl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_CMP_EvGv, Src, Dst);
	}

	void Cmpl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_CMP_EvGv, Src, Base, Offset);
	}

	void Cmpl_mr(int Offset, RegisterID Base, RegisterID Src)
	{
		Formatter.OneByteOp(OP_CMP_GvEv, Src, Base, Offset);
	}

	void Cmpl_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_CMP, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp(OP_CMP_EAXIv);
			else
				Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Cmpl_ir_force32(int Imm, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Dst);
		Formatter.Immediate32(Imm);
	}

	void Cmpl_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_CMP, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Cmpb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_CMP, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Cmpb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP1_EbIb, GROUP1_OP_CMP, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Cmpl_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_CMP, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Cmpl_im_force32(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Offset);
		Formatter.Immediate32(Imm);
	}

	void Cmpq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_CMP_EvGv, Src, Dst);
	}

	void Cmpq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_CMP_EvGv, Src, Base, Offset);
	}

	void Cmpq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_CMP_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Cmpq_mr(int Offset, RegisterID Base, RegisterID Src)
	{
		Formatter.OneByteOp64(OP_CMP_GvEv, Src, Base, Offset);
	}

	void Cmpq_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_CMP, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			if (Dst == X86Registers::RAX)
				Formatter.OneByteOp64(OP_CMP_EAXIv);
			else
				Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_CMP, Dst);
			Formatter.Immediate32(Imm);
		}
	}

	void Cmpq_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_CMP, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Cmpq_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIb, GROUP1_OP_CMP, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.OneByteOp64(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Index, Scale, Offset);
			Formatter.Immediate32(Imm);
		}
	}

	void Cmpw_ir(int Imm, RegisterID Dst)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.Prefix(PRE_OPERAND_SIZE);
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_CMP, Dst);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.Prefix(PRE_OPERAND_SIZE);
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Dst);
			Formatter.Immediate16(Imm);
		}
	}

	void Cmpw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_CMP_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Cmpw_im(int Imm, int Offset, RegisterID Base)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.Prefix(PRE_OPERAND_SIZE);
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_CMP, Base, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.Prefix(PRE_OPERAND_SIZE);
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Cmpw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		if (CanSignExtend8To32(Imm))
		{
			Formatter.Prefix(PRE_OPERAND_SIZE);
			Formatter.OneByteOp(OP_GROUP1_EvIb, GROUP1_OP_CMP, Base, Index, Scale, Offset);
			Formatter.Immediate8(Imm);
		}
		else
		{
			Formatter.Prefix(PRE_OPERAND_SIZE);
			Formatter.OneByteOp(OP_GROUP1_EvIz, GROUP1_OP_CMP, Base, Index, Scale, Offset);
			Formatter.Immediate16(Imm);
		}
	}

	void Testl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_TEST_EvGv, Src, Dst);
	}

	void Testl_i32r(int Imm, RegisterID Dst)
	{
		if (Dst == X86Registers::RAX)
			Formatter.OneByteOp(OP_TEST_EAXIv);
		else
			Formatter.OneByteOp(OP_GROUP3_EvIz, GROUP3_OP_TEST, Dst);
		Formatter.Immediate32(Imm);
	}

	void Testl_i32m(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP3_EvIz, GROUP3_OP_TEST, Base, Offset);
		Formatter.Immediate32(Imm);
	}

	void Testb_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp8(OP_TEST_EbGb, Src, Dst);
	}

	void Testb_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP3_EbIb, GROUP3_OP_TEST, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Testb_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP3_EbIb, GROUP3_OP_TEST, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Testl_i32m(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP3_EvIz, GROUP3_OP_TEST, Base, Index, Scale, Offset);
		Formatter.Immediate32(Imm);
	}

	void Testq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_TEST_EvGv, Src, Dst);
	}

	void Testq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_TEST_EvGv, Src, Base, Offset);
	}

	void Testq_i32r(int Imm, RegisterID Dst)
	{
		if (Dst == X86Registers::RAX)
			Formatter.OneByteOp64(OP_TEST_EAXIv);
		else
			Formatter.OneByteOp64(OP_GROUP3_EvIz, GROUP3_OP_TEST, Dst);
		Formatter.Immediate32(Imm);
	}

	void Testq_i32m(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_GROUP3_EvIz, GROUP3_OP_TEST, Base, Offset);
		Formatter.Immediate32(Imm);
	}

	void Testq_i32m(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_GROUP3_EvIz, GROUP3_OP_TEST, Base, Index, Scale, Offset);
		Formatter.Immediate32(Imm);
	}

	void Testw_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_TEST_EvGv, Src, Dst);
	}

	void Testw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_GROUP3_EvIz, GROUP3_OP_TEST, Base, Offset);
		Formatter.Immediate16(Imm);
	}

	void Testw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_GROUP3_EvIz, GROUP3_OP_TEST, Base, Index, Scale, Offset);
		Formatter.Immediate16(Imm);
	}

	void Testb_i8r(int Imm, RegisterID Dst)
	{
		if (Dst == X86Registers::RAX)
			Formatter.OneByteOp(OP_TEST_ALIb);
		else
			Formatter.OneByteOp8(OP_GROUP3_EbIb, GROUP3_OP_TEST, Dst);
		Formatter.Immediate8(Imm);
	}

	void Bt_ir(int BitOffset, RegisterID TestValue)
	{
		checkSlow(-128 <= BitOffset && BitOffset < 128);
		Formatter.TwoByteOp(OP2_GROUP_BT_EvIb, GROUP_BT_OP_BT, TestValue);
		Formatter.Immediate8(BitOffset);
	}

	void Bt_im(int BitOffset, int Offset, RegisterID Base)
	{
		checkSlow(-128 <= BitOffset && BitOffset < 128);
		Formatter.TwoByteOp(OP2_GROUP_BT_EvIb, GROUP_BT_OP_BT, Base, Offset);
		Formatter.Immediate8(BitOffset);
	}

	void Bt_ir(RegisterID BitOffset, RegisterID TestValue)
	{
		Formatter.TwoByteOp(OP2_BT_EvEv, BitOffset, TestValue);
	}

	void Bt_im(RegisterID BitOffset, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp(OP2_BT_EvEv, BitOffset, Base, Offset);
	}

	void Btw_ir(int BitOffset, RegisterID TestValue)
	{
		checkSlow(-128 <= BitOffset && BitOffset < 128);
		Formatter.TwoByteOp64(OP2_GROUP_BT_EvIb, GROUP_BT_OP_BT, TestValue);
		Formatter.Immediate8(BitOffset);
	}

	void Btw_im(int BitOffset, int Offset, RegisterID Base)
	{
		checkSlow(-128 <= BitOffset && BitOffset < 128);
		Formatter.TwoByteOp64(OP2_GROUP_BT_EvIb, GROUP_BT_OP_BT, Base, Offset);
		Formatter.Immediate8(BitOffset);
	}

	void Btw_ir(RegisterID BitOffset, RegisterID TestValue)
	{
		Formatter.TwoByteOp64(OP2_BT_EvEv, BitOffset, TestValue);
	}

	void Btw_im(RegisterID BitOffset, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp64(OP2_BT_EvEv, BitOffset, Base, Offset);
	}

	void SetCC_r(ECondition Cond, RegisterID Dst)
	{
		Formatter.TwoByteOp8(SetccOpcode(Cond), (EGroupOpcodeID)0, Dst);
	}

	void Sete_r(RegisterID Dst)
	{
		Formatter.TwoByteOp8(SetccOpcode(ConditionE), (EGroupOpcodeID)0, Dst);
	}

	void Setz_r(RegisterID Dst)
	{
		Sete_r(Dst);
	}

	void Setne_r(RegisterID Dst)
	{
		Formatter.TwoByteOp8(SetccOpcode(ConditionNE), (EGroupOpcodeID)0, Dst);
	}

	void Setnz_r(RegisterID Dst)
	{
		Setne_r(Dst);
	}

	void Setnp_r(RegisterID Dst)
	{
		Formatter.TwoByteOp8(SetccOpcode(ConditionNP), (EGroupOpcodeID)0, Dst);
	}

	void Setp_r(RegisterID Dst)
	{
		Formatter.TwoByteOp8(SetccOpcode(ConditionP), (EGroupOpcodeID)0, Dst);
	}

	// Various Move Ops:

	void Cdq()
	{
		Formatter.OneByteOp(OP_CDQ);
	}

	void Cqo()
	{
		Formatter.OneByteOp64(OP_CDQ);
	}

	void Xchgl_rr(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RAX)
			Formatter.OneByteOp(OP_XCHG_EAX, Dst);
		else if (Dst == X86Registers::RAX)
			Formatter.OneByteOp(OP_XCHG_EAX, Src);
		else
			Formatter.OneByteOp(OP_XCHG_EvGv, Src, Dst);
	}

	void Xchgb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_XCHG_EvGb, Src, Base, Offset);
	}

	void Xchgb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_XCHG_EvGb, Src, Base, Index, Scale, Offset);
	}

	void Xchgw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_XCHG_EvGv, Src, Base, Offset);
	}

	void Xchgw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_XCHG_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Xchgl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_XCHG_EvGv, Src, Base, Offset);
	}

	void Xchgl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_XCHG_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Xchgq_rr(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RAX)
			Formatter.OneByteOp64(OP_XCHG_EAX, Dst);
		else if (Dst == X86Registers::RAX)
			Formatter.OneByteOp64(OP_XCHG_EAX, Src);
		else
			Formatter.OneByteOp64(OP_XCHG_EvGv, Src, Dst);
	}

	void Xchgq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_XCHG_EvGv, Src, Base, Offset);
	}

	void Xchgq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_XCHG_EvGv, Src, Base, Index, Scale, Offset);
	}

	enum class ERoundingType : uint8
	{
		ToNearestWithTiesToEven = 0,
		TowardNegativeInfiniti = 1,
		TowardInfiniti = 2,
		TowardZero = 3
	};

	void Movl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_MOV_EvGv, Src, Dst);
	}

	void Movl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_MOV_EvGv, Src, Base, Offset);
	}

	void Movl_rm_disp32(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp_disp32(OP_MOV_EvGv, Src, Base, Offset);
	}

	void Movl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_MOV_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Movl_mEAX(const void* Addr)
	{
		Formatter.OneByteOp(OP_MOV_EAXOv);
		Formatter.Immediate64(reinterpret_cast<int64>(Addr));
	}

	void Movl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_MOV_GvEv, Dst, Base, Offset);
	}

	void Movl_mr_disp32(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp_disp32(OP_MOV_GvEv, Dst, Base, Offset);
	}

	void Movl_mr_disp8(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp_disp8(OP_MOV_GvEv, Dst, Base, Offset);
	}

	void Movl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_MOV_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Movl_i32r(int Imm, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_MOV_EAXIv, Dst);
		Formatter.Immediate32(Imm);
	}

	void Movl_i32m(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP11_EvIz, GROUP11_MOV, Base, Offset);
		Formatter.Immediate32(Imm);
	}

	void Movl_i32m(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP11_EvIz, GROUP11_MOV, Base, Index, Scale, Offset);
		Formatter.Immediate32(Imm);
	}

	void Movb_i8m(int Imm, int Offset, RegisterID Base)
	{
		checkSlow(-128 <= Imm && Imm < 128);
		Formatter.OneByteOp(OP_GROUP11_EvIb, GROUP11_MOV, Base, Offset);
		Formatter.Immediate8(Imm);
	}

	void Movb_i8m(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		checkSlow(-128 <= Imm && Imm < 128);
		Formatter.OneByteOp(OP_GROUP11_EvIb, GROUP11_MOV, Base, Index, Scale, Offset);
		Formatter.Immediate8(Imm);
	}

	void Movb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp8(OP_MOV_EbGb, Src, Base, Offset);
	}

	void Movb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp8(OP_MOV_EbGb, Src, Base, Index, Scale, Offset);
	}

	void Movw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);

		// FIXME: We often use OneByteOp8 for 16-Bit Operations. It'S not clear that this is
		// Necessary. https://bugs.webkit.org/show_bug.cgi?id=153433
		Formatter.OneByteOp8(OP_MOV_EvGv, Src, Base, Offset);
	}

	void Movw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp8(OP_MOV_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Movw_im(int Imm, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_GROUP11_EvIz, GROUP11_MOV, Base, Offset);
		Formatter.Immediate16(Imm);
	}

	void Movw_im(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.OneByteOp(OP_GROUP11_EvIz, GROUP11_MOV, Base, Index, Scale, Offset);
		Formatter.Immediate16(Imm);
	}

	void Movl_EAXm(const void* Addr)
	{
		Formatter.OneByteOp(OP_MOV_OvEAX);
		Formatter.Immediate64(reinterpret_cast<int64>(Addr));
	}

	void Movq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOV_EvGv, Src, Dst);
	}

	void Movq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_MOV_EvGv, Src, Base, Offset);
	}

	void Movq_rm_disp32(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64_disp32(OP_MOV_EvGv, Src, Base, Offset);
	}

	void Movq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_MOV_EvGv, Src, Base, Index, Scale, Offset);
	}

	void Movq_mEAX(const void* Addr)
	{
		Formatter.OneByteOp64(OP_MOV_EAXOv);
		Formatter.Immediate64(reinterpret_cast<int64>(Addr));
	}

	void Movq_EAXm(const void* Addr)
	{
		Formatter.OneByteOp64(OP_MOV_OvEAX);
		Formatter.Immediate64(reinterpret_cast<int64>(Addr));
	}

	void Movq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOV_GvEv, Dst, Base, Offset);
	}

	void Movq_mr_disp32(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64_disp32(OP_MOV_GvEv, Dst, Base, Offset);
	}

	void Movq_mr_disp8(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64_disp8(OP_MOV_GvEv, Dst, Base, Offset);
	}

	void Movq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOV_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Movq_i32m(int Imm, int Offset, RegisterID Base)
	{
		Formatter.OneByteOp64(OP_GROUP11_EvIz, GROUP11_MOV, Base, Offset);
		Formatter.Immediate32(Imm);
	}

	void Movq_i32m(int Imm, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp64(OP_GROUP11_EvIz, GROUP11_MOV, Base, Index, Scale, Offset);
		Formatter.Immediate32(Imm);
	}

	void Movq_i64r(int64 Imm, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOV_EAXIv, Dst);
		Formatter.Immediate64(Imm);
	}

	void Mov_i32r(int32 Imm, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_GROUP11_EvIz, GROUP11_MOV, Dst);
		Formatter.Immediate32(Imm);
	}

	void Movsxdq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOVSXD_GvEv, Dst, Src);
	}

	void Movsxdq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOVSXD_GvEv, Dst, Base, Offset);
	}

	void Movsxdq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_MOVSXD_GvEv, Dst, Base, Index, Scale, Offset);
	}

	void Movzwl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVZX_GvEw, Dst, Base, Offset);
	}

	void Movzwl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVZX_GvEw, Dst, Base, Index, Scale, Offset);
	}

	void Movswl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVSX_GvEw, Dst, Base, Offset);
	}

	void Movswl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVSX_GvEw, Dst, Base, Index, Scale, Offset);
	}

	void Movswq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		// https://www.felixcloutier.com/x86/movsx:movsxd
		Formatter.TwoByteOp64(OP2_MOVSX_GvEw, Dst, Base, Offset);
	}

	void Movswq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		// https://www.felixcloutier.com/x86/movsx:movsxd
		Formatter.TwoByteOp64(OP2_MOVSX_GvEw, Dst, Base, Index, Scale, Offset);
	}

	void Movzbl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVZX_GvEb, Dst, Base, Offset);
	}

	void Movzbl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVZX_GvEb, Dst, Base, Index, Scale, Offset);
	}

	void Movsbl_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVSX_GvEb, Dst, Base, Offset);
	}

	void Movsbl_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVSX_GvEb, Dst, Base, Index, Scale, Offset);
	}

	void Movsbq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		// https://www.felixcloutier.com/x86/movsx:movsxd
		Formatter.TwoByteOp64(OP2_MOVSX_GvEb, Dst, Base, Offset);
	}

	void Movsbq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		// https://www.felixcloutier.com/x86/movsx:movsxd
		Formatter.TwoByteOp64(OP2_MOVSX_GvEb, Dst, Base, Index, Scale, Offset);
	}

	void Movzbl_rr(RegisterID Src, RegisterID Dst)
	{
		// In 64-Bit, this may Cause an Unnecessary REX to be planted (if the Dst register
		// Is in the Range ESP-EDI, and the Src would not have required A REX).  Unneeded
		// REX Prefixes are defined to be Silently Ignored by the Processor.
		Formatter.TwoByteOp8(OP2_MOVZX_GvEb, Dst, Src);
	}

	void Movsbl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp8(OP2_MOVSX_GvEb, Dst, Src);
	}

	void Movsbq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_MOVSX_GvEb, Dst, Src);
	}

	void Movzwl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp8(OP2_MOVZX_GvEw, Dst, Src);
	}

	void Movswl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp8(OP2_MOVSX_GvEw, Dst, Src);
	}

	void Movswq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(OP2_MOVSX_GvEw, Dst, Src);
	}

	void Cmovl_rr(ECondition Cond, RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(Cond), Dst, Src);
	}

	void Cmovl_mr(ECondition Cond, int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(Cond), Dst, Base, Offset);
	}

	void Cmovl_mr(ECondition Cond, int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(Cond), Dst, Base, Index, Scale, Offset);
	}

	void Cmovel_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(ConditionE), Dst, Src);
	}

	void Cmovnel_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(ConditionNE), Dst, Src);
	}

	void Cmovpl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(ConditionP), Dst, Src);
	}

	void Cmovnpl_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp(Cmovcc(ConditionNP), Dst, Src);
	}

	void Cmovq_rr(ECondition Cond, RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(Cond), Dst, Src);
	}

	void Cmovq_mr(ECondition Cond, int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(Cond), Dst, Base, Offset);
	}

	void Cmovq_mr(ECondition Cond, int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(Cond), Dst, Base, Index, Scale, Offset);
	}

	void Cmoveq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(ConditionE), Dst, Src);
	}

	void Cmovneq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(ConditionNE), Dst, Src);
	}

	void Cmovpq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(ConditionP), Dst, Src);
	}

	void Cmovnpq_rr(RegisterID Src, RegisterID Dst)
	{
		Formatter.TwoByteOp64(Cmovcc(ConditionNP), Dst, Src);
	}

	void Leal_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_LEA, Dst, Base, Offset);
	}

	void Leal_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp(OP_LEA, Dst, Base, Index, Scale, Offset);
	}

	void Leaq_mr(int Offset, RegisterID Base, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_LEA, Dst, Base, Offset);
	}

	void Leaq_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, RegisterID Dst)
	{
		Formatter.OneByteOp64(OP_LEA, Dst, Base, Index, Scale, Offset);
	}

	// Flow Control:

	FAssemblerLabel Call()
	{
		Formatter.OneByteOp(OP_CALL_rel32);
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Call(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP5_OP_CALLN, Dst);
		return Formatter.Label();
	}

	void Call_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP5_OP_CALLN, Base, Offset);
	}

	FAssemblerLabel Jmp()
	{
		Formatter.OneByteOp(OP_JMP_rel32);
		return Formatter.ImmediateRel32();
	}

	// Return A FAssemblerLabel so we have A label to the jump, so we can use this
	// To make A Tail Recursive call on X86-64.  The MacroAssembler
	// Really Shouldn'T Wrap this as A jump, since it Can'T be Linked. :-/
	FAssemblerLabel Jmp_r(RegisterID Dst)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP5_OP_JMPN, Dst);
		return Formatter.Label();
	}

	void Jmp_m(int Offset, RegisterID Base)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP5_OP_JMPN, Base, Offset);
	}

	void Jmp_m(int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.OneByteOp(OP_GROUP5_Ev, GROUP5_OP_JMPN, Base, Index, Scale, Offset);
	}

	FAssemblerLabel Jne()
	{
		Formatter.TwoByteOp(JccRel32(ConditionNE));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jnz()
	{
		return Jne();
	}

	FAssemblerLabel Je()
	{
		Formatter.TwoByteOp(JccRel32(ConditionE));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jz()
	{
		return Je();
	}

	FAssemblerLabel Jl()
	{
		Formatter.TwoByteOp(JccRel32(ConditionL));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jb()
	{
		Formatter.TwoByteOp(JccRel32(ConditionB));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jle()
	{
		Formatter.TwoByteOp(JccRel32(ConditionLE));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jbe()
	{
		Formatter.TwoByteOp(JccRel32(ConditionBE));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jge()
	{
		Formatter.TwoByteOp(JccRel32(ConditionGE));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jg()
	{
		Formatter.TwoByteOp(JccRel32(ConditionG));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Ja()
	{
		Formatter.TwoByteOp(JccRel32(ConditionA));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jae()
	{
		Formatter.TwoByteOp(JccRel32(ConditionAE));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jo()
	{
		Formatter.TwoByteOp(JccRel32(ConditionO));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jnp()
	{
		Formatter.TwoByteOp(JccRel32(ConditionNP));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Jp()
	{
		Formatter.TwoByteOp(JccRel32(ConditionP));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel Js()
	{
		Formatter.TwoByteOp(JccRel32(ConditionS));
		return Formatter.ImmediateRel32();
	}

	FAssemblerLabel JCC(ECondition Cond)
	{
		Formatter.TwoByteOp(JccRel32(Cond));
		return Formatter.ImmediateRel32();
	}

	// SSE Operations:

	void Addsd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_ADDSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Addsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_ADDSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Addsd_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_ADDSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Addss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_ADDSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Addss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_ADDSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Addss_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_ADDSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Cvtsi2sd_rr(RegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Src);
	}

	void Cvtsi2ss_rr(RegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Src);
	}

	void Cvtsi2sdq_rr(RegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp64(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Src);
	}

	void Cvtsi2ssq_rr(RegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Src);
	}

	void Cvtsi2sdq_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp64(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Base, Offset);
	}

	void Cvtsi2ssq_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Base, Offset);
	}

	void Cvtsi2sd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Base, Offset);
	}

	void Cvtsi2ss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_CVTSI2SD_VsdEd, (RegisterID)Dst, Base, Offset);
	}

	void Cvttsd2si_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_CVTTSD2SI_GdWsd, Dst, (RegisterID)Src);
	}

	void Cvttss2si_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_CVTTSS2SI_GdWsd, Dst, (RegisterID)Src);
	}

	void Cvttss2siq_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp64(OP2_CVTTSS2SI_GdWsd, Dst, (RegisterID)Src);
	}

	void Cvtsd2ss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_CVTSD2SS_VsdWsd, Dst, (RegisterID)Src);
	}

	void Cvtsd2ss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_CVTSD2SS_VsdWsd, Dst, Base, Offset);
	}

	void Cvtss2sd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_CVTSS2SD_VsdWsd, Dst, (RegisterID)Src);
	}

	void Cvtss2sd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_CVTSS2SD_VsdWsd, Dst, Base, Offset);
	}

	void Cvttsd2siq_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp64(OP2_CVTTSD2SI_GdWsd, Dst, (RegisterID)Src);
	}

	void Movd_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_MOVD_EdVd, (RegisterID)Src, Dst);
	}

	void Movd_rr(RegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_MOVD_VdEd, (RegisterID)Dst, Src);
	}

	void Movmskpd_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp64(OP2_MOVMSKPD_VdEd, Dst, (RegisterID)Src);
	}

	void Movq_rr(XMMRegisterID Src, RegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp64(OP2_MOVD_EdVd, (RegisterID)Src, Dst);
	}

	void Movq_rr(RegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp64(OP2_MOVD_VdEd, (RegisterID)Dst, Src);
	}

	void Movapd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_MOVAPD_VpdWpd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Movaps_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_MOVAPS_VpsWps, (RegisterID)Dst, (RegisterID)Src);
	}

	void Movsd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MOVSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Movsd_rm(XMMRegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MOVSD_WsdVsd, (RegisterID)Src, Base, Offset);
	}

	void Movsd_rm(XMMRegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MOVSD_WsdVsd, (RegisterID)Src, Base, Index, Scale, Offset);
	}

	void Movss_rm(XMMRegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MOVSD_WsdVsd, (RegisterID)Src, Base, Offset);
	}

	void Movss_rm(XMMRegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MOVSD_WsdVsd, (RegisterID)Src, Base, Index, Scale, Offset);
	}

	void Movsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MOVSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Movsd_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MOVSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Movss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MOVSS_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Movss_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MOVSS_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Mulsd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MULSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Mulsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MULSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Mulsd_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_MULSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Mulss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MULSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Mulss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MULSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Mulss_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_MULSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Pslld_i8r(uint8 Imm8, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp8(OP2_PSLLD_UdqIb, GROUP14_OP_PSLLD, (RegisterID)Dst);
		Formatter.Immediate8(Imm8);
	}

	void Psllq_i8r(int Imm, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp8(OP2_PSLLQ_UdqIb, GROUP14_OP_PSLLQ, (RegisterID)Dst);
		Formatter.Immediate8(Imm);
	}

	void Psrld_i8r(uint8 Imm8, XMMRegisterID Dst)
	{
		// https://www.felixcloutier.com/x86/psrlw:psrld:psrlq
		// // 66 0F 72 /2 Ib PSRLD Xmm1, Imm8
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp8(OP2_PSRLD_UdqIb, GROUP14_OP_PSRLQ, (RegisterID)Dst);
		Formatter.Immediate8(Imm8);
	}

	void Psrlq_i8r(int Imm, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp8(OP2_PSRLQ_UdqIb, GROUP14_OP_PSRLQ, (RegisterID)Dst);
		Formatter.Immediate8(Imm);
	}

	void Subsd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_SUBSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Subsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_SUBSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Subsd_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_SUBSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Subss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_SUBSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Subss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_SUBSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Subss_mr(int Offset, RegisterID Base, RegisterID Index, int Scale, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_SUBSD_VsdWsd, Dst, Base, Index, Scale, Offset);
	}

	void Ucomisd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_UCOMISD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Ucomisd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_UCOMISD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Ucomiss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_UCOMISD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Ucomiss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_UCOMISD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Divsd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_DIVSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Divsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_DIVSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Divss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_DIVSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Divss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_DIVSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Andps_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_ANDPS_VpsWps, (RegisterID)Dst, (RegisterID)Src);
	}

	void Orps_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_ORPS_VpsWps, (RegisterID)Dst, (RegisterID)Src);
	}

	void Xorps_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_XORPD_VpdWpd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Xorps_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_XORPS_VpsWps, (RegisterID)Dst, Base, Offset);
	}

	void Xorpd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		if (Src == Dst)
		{
			Xorps_rr(Src, Dst);
			return;
		}
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_XORPD_VpdWpd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Xorpd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_XORPD_VpdWpd, (RegisterID)Dst, Base, Offset);
	}

	void Andnpd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.TwoByteOp(OP2_ANDNPD_VpdWpd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Andnps_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.TwoByteOp(OP2_ANDNPS_VpsWps, (RegisterID)Dst, (RegisterID)Src);
	}

	void Sqrtsd_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_SQRTSD_VsdWsd, (RegisterID)Dst, (RegisterID)Src);
	}

	void Sqrtsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F2);
		Formatter.TwoByteOp(OP2_SQRTSD_VsdWsd, (RegisterID)Dst, Base, Offset);
	}

	void Sqrtss_rr(XMMRegisterID Src, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_SQRTSS_VssWss, (RegisterID)Dst, (RegisterID)Src);
	}

	void Sqrtss_mr(int Offset, RegisterID Base, XMMRegisterID Dst)
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.TwoByteOp(OP2_SQRTSS_VssWss, (RegisterID)Dst, Base, Offset);
	}

	void Roundss_rr(XMMRegisterID Src, XMMRegisterID Dst, ERoundingType Rounding)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_3A, OP3_ROUNDSS_VssWssIb, (RegisterID)Dst, (RegisterID)Src);
		Formatter.Immediate8(static_cast<uint8>(Rounding));
	}

	void Roundss_mr(int Offset, RegisterID Base, XMMRegisterID Dst, ERoundingType Rounding)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_3A, OP3_ROUNDSS_VssWssIb, (RegisterID)Dst, Base, Offset);
		Formatter.Immediate8(static_cast<uint8>(Rounding));
	}

	void Roundsd_rr(XMMRegisterID Src, XMMRegisterID Dst, ERoundingType Rounding)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_3A, OP3_ROUNDSD_VsdWsdIb, (RegisterID)Dst, (RegisterID)Src);
		Formatter.Immediate8(static_cast<uint8>(Rounding));
	}

	void Roundsd_mr(int Offset, RegisterID Base, XMMRegisterID Dst, ERoundingType Rounding)
	{
		Formatter.Prefix(PRE_SSE_66);
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_3A, OP3_ROUNDSD_VsdWsdIb, (RegisterID)Dst, Base, Offset);
		Formatter.Immediate8(static_cast<uint8>(Rounding));
	}

	// Misc Instructions:

	void Int3()
	{
		Formatter.OneByteOp(OP_INT3);
	}

	static bool IsInt3(void* Address)
	{
		uint8 CandidateInstruction = *static_cast<uint8*>(Address);
		return CandidateInstruction == OP_INT3;
	}

	void Ret()
	{
		Formatter.OneByteOp(OP_RET);
	}

	void Lock()
	{
		Formatter.Prefix(PRE_LOCK);
	}

	void Cmpxchgb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp8(OP2_CMPXCHGb, Src, Base, Offset);
	}

	void Cmpxchgb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.TwoByteOp8(OP2_CMPXCHGb, Src, Base, Index, Scale, Offset);
	}

	void Cmpxchgw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.TwoByteOp(OP2_CMPXCHG, Src, Base, Offset);
	}

	void Cmpxchgw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.TwoByteOp(OP2_CMPXCHG, Src, Base, Index, Scale, Offset);
	}

	void Cmpxchgl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp(OP2_CMPXCHG, Src, Base, Offset);
	}

	void Cmpxchgl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.TwoByteOp(OP2_CMPXCHG, Src, Base, Index, Scale, Offset);
	}

	void Cmpxchgq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp64(OP2_CMPXCHG, Src, Base, Offset);
	}

	void Cmpxchgq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.TwoByteOp64(OP2_CMPXCHG, Src, Base, Index, Scale, Offset);
	}

	void Xaddb_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp8(OP2_XADDb, Src, Base, Offset);
	}

	void Xaddb_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.TwoByteOp8(OP2_XADDb, Src, Base, Index, Scale, Offset);
	}

	void Xaddw_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.TwoByteOp(OP2_XADD, Src, Base, Offset);
	}

	void Xaddw_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.Prefix(PRE_OPERAND_SIZE);
		Formatter.TwoByteOp(OP2_XADD, Src, Base, Index, Scale, Offset);
	}

	void Xaddl_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp(OP2_XADD, Src, Base, Offset);
	}

	void Xaddl_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.TwoByteOp(OP2_XADD, Src, Base, Index, Scale, Offset);
	}

	void Xaddq_rm(RegisterID Src, int Offset, RegisterID Base)
	{
		Formatter.TwoByteOp64(OP2_XADD, Src, Base, Offset);
	}

	void Xaddq_rm(RegisterID Src, int Offset, RegisterID Base, RegisterID Index, int Scale)
	{
		Formatter.TwoByteOp64(OP2_XADD, Src, Base, Index, Scale, Offset);
	}

	void Lfence()
	{
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_AE, OP3_LFENCE);
	}

	void Mfence()
	{
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_AE, OP3_MFENCE);
	}

	void Sfence()
	{
		Formatter.ThreeByteOp(OP2_3BYTE_ESCAPE_AE, OP3_SFENCE);
	}

	void Pause()
	{
		Formatter.Prefix(PRE_SSE_F3);
		Formatter.OneByteOp(OP_PAUSE);
	}

	// Assembler Admin Methods:

	size_t CodeSize() const
	{
		return Formatter.CodeSize();
	}

	FAssemblerLabel Label()
	{
		return Formatter.Label();
	}

	FAssemblerLabel Align(int Alignment)
	{
		while (!Formatter.IsAligned(Alignment))
			Formatter.OneByteOp(OP_HLT);

		return Label();
	}

	// Linking & Patching:
	//
	// 'Link' and 'Patch' methods are for use on Unprotected code - such as the code
	// Within the FAssemblerBuffer, and code being Patched by the Patch Buffer.  Once
	// Code has been Finalized it is (Platform support Permitting) Within A Non-
	// Writable Region of memory; to Modify the code in an Execute-Only Execuable
	// Pool the 'Repatch' and 'Relink' methods should be Used.

	void LinkJump(FAssemblerLabel From, FAssemblerLabel To)
	{
		checkSlow(From.IsSet());
		checkSlow(To.IsSet());

		char* Code = static_cast<char*>(Formatter.Data());
		checkSlow(!FPlatformMemory::ReadUnaligned<int32>(std::bit_cast<int32*>(Code + From.Offset()) - 1));
		SetRel32(Code + From.Offset(), Code + To.Offset());
	}

	static void LinkJump(void* Code, FAssemblerLabel From, void* To)
	{
		checkSlow(From.IsSet());

		SetRel32(static_cast<char*>(Code) + From.Offset(), To);
	}

	static void LinkCall(void* Code, FAssemblerLabel From, void* To)
	{
		checkSlow(From.IsSet());

		SetRel32(static_cast<char*>(Code) + From.Offset(), To);
	}

	static void LinkPointer(void* Code, FAssemblerLabel Where, void* Value)
	{
		checkSlow(Where.IsSet());

		SetPointer(static_cast<char*>(Code) + Where.Offset(), Value);
	}

	static void RelinkJump(void* From, void* To)
	{
		SetRel32(From, To);
	}

	static void RelinkCall(void* From, void* To)
	{
		SetRel32(From, To);
	}

	static void RelinkTailCall(void* From, void* To)
	{
		RelinkJump(From, To);
	}

	static void RepatchPointer(void* Where, void* Value)
	{
		SetPointer(Where, Value);
	}

	static void* ReadPointer(void* Where)
	{
		return FPlatformMemory::ReadUnaligned<void*>(std::bit_cast<void**>(Where) - 1);
	}

	static unsigned GetCallReturnOffset(FAssemblerLabel Call)
	{
		checkSlow(Call.IsSet());
		return Call.Offset();
	}

	static void* GetRelocatedAddress(void* Code, FAssemblerLabel Label)
	{
		checkSlow(Label.IsSet());
		return reinterpret_cast<void*>(reinterpret_cast<ptrdiff_t>(Code) + Label.Offset());
	}

	static int GetDifferenceBetweenLabels(FAssemblerLabel A, FAssemblerLabel B)
	{
		return B.Offset() - A.Offset();
	}

	unsigned DebugOffset() { return Formatter.DebugOffset(); }

	void Nop()
	{
		Formatter.OneByteOp(OP_NOP);
	}

	static void FillNops(void* Base, size_t Size)
	{
		static const uint8 Nops[10][10] = {
			// Nop
			{0x90},
			// Xchg %Ax,%Ax
			{0x66, 0x90},
			// Nopl (%[Re]Ax)
			{0x0f, 0x1f, 0x00},
			// Nopl 8(%[Re]Ax)
			{0x0f, 0x1f, 0x40, 0x08},
			// Nopl 8(%[Re]Ax,%[Re]Ax,1)
			{0x0f, 0x1f, 0x44, 0x00, 0x08},
			// Nopw 8(%[Re]Ax,%[Re]Ax,1)
			{0x66, 0x0f, 0x1f, 0x44, 0x00, 0x08},
			// Nopl 512(%[Re]Ax)
			{0x0f, 0x1f, 0x80, 0x00, 0x02, 0x00, 0x00},
			// Nopl 512(%[Re]Ax,%[Re]Ax,1)
			{0x0f, 0x1f, 0x84, 0x00, 0x00, 0x02, 0x00, 0x00},
			// Nopw 512(%[Re]Ax,%[Re]Ax,1)
			{0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x02, 0x00, 0x00},
			// Nopw %Cs:512(%[Re]Ax,%[Re]Ax,1)
			{0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x02, 0x00, 0x00}
        };

		uint8* Where = static_cast<uint8*>(Base);
		while (Size)
		{
			unsigned NopSize = static_cast<unsigned>(FMath::Min<size_t>(Size, 15));
			unsigned NumPrefixes = NopSize <= 10 ? 0 : NopSize - 10;
			uint8 Buffer[16];
			uint8* BufferWriter = Buffer;
			for (unsigned I = 0; I != NumPrefixes; ++I)
				*BufferWriter++ = 0x66;

			unsigned NopRest = NopSize - NumPrefixes;
			for (unsigned I = 0; I != NopRest; ++I)
				*BufferWriter++ = Nops[NopRest - 1][I];

			checkSlow(NopSize == BufferWriter - Buffer);
			FMemory::Memcpy(Where, Buffer, NopSize);
			Where += NopSize;
			Size -= NopSize;
		}
	}

	// This is A No-Op on X86
	FORCEINLINE static void CacheFlush(void*, size_t) {}

private:
	static void SetPointer(void* Where, void* Value)
	{
		FPlatformMemory::WriteUnaligned<void*>(std::bit_cast<void**>(Where) - 1, Value);
	}

	static void SetInt32(void* Where, int32 Value)
	{
		FPlatformMemory::WriteUnaligned<int32>(std::bit_cast<int32*>(Where) - 1, Value);
	}

	static void SetInt8(void* Where, int8 Value)
	{
		FPlatformMemory::WriteUnaligned<int8>(std::bit_cast<int8*>(Where) - 1, Value);
	}

	static void SetRel32(void* From, void* To)
	{
		intptr_t Offset = reinterpret_cast<intptr_t>(To) - reinterpret_cast<intptr_t>(From);
		checkSlow(Offset == static_cast<int32>(Offset));

		SetInt32(From, Offset);
	}

	class FX86InstructionFormatter
	{
		static constexpr int MaxInstructionSize = 16;

	public:
		enum EModRmMode
		{
			ModRmMemoryNoDisp = 0,
			ModRmMemoryDisp8 = 1 << 6,
			ModRmMemoryDisp32 = 2 << 6,
			ModRmRegister = 3 << 6,
		};

		// Legacy Prefix Bytes:
		//
		// These are Emmitted Prior to the Instruction.

		void Prefix(EOneByteOpcodeID Pre)
		{
			Buffer.PutByte(Pre);
		}

		// Byte operand register Spl & above require A REX Prefix (to Prevent the 'H' registers be Accessed).
		static bool ByteRegRequiresRex(int Reg)
		{
			static_assert(X86Registers::RSP == 4, "Necessary Condition for OR-Masking");
			return (Reg >= X86Registers::RSP);
		}
		static bool ByteRegRequiresRex(int A, int B)
		{
			return ByteRegRequiresRex(A | B);
		}

		// Registers R8 & above require A REX Prefixe.
		static bool RegRequiresRex(int Reg)
		{
			static_assert(X86Registers::R8 == 8, "Necessary Condition for OR-Masking");
			return (Reg >= X86Registers::R8);
		}
		static bool RegRequiresRex(int A, int B)
		{
			return RegRequiresRex(A | B);
		}
		static bool RegRequiresRex(int A, int B, int C)
		{
			return RegRequiresRex(A | B | C);
		}

		class FSingleInstructionBufferWriter : public FAssemblerBuffer::FLocalWriter
		{
		public:
			FSingleInstructionBufferWriter(FAssemblerBuffer& Buffer)
				: FAssemblerBuffer::FLocalWriter(Buffer, MaxInstructionSize)
			{
			}

			// Internals; ModRm and REX Formatters.

			static constexpr RegisterID NoBase = X86Registers::RBP;
			static constexpr RegisterID HasSib = X86Registers::RSP;
			static constexpr RegisterID NoIndex = X86Registers::RSP;

			static constexpr RegisterID NoBase2 = X86Registers::R13;
			static constexpr RegisterID HasSib2 = X86Registers::R12;

			// Format A REX Prefix Byte.
			FORCEINLINE void EmitRex(bool W, int R, int X, int B)
			{
				checkSlow(R >= 0);
				checkSlow(X >= 0);
				checkSlow(B >= 0);
				PutByteUnchecked(static_cast<int8>(PRE_REX | ((int)W << 3) | ((R >> 3) << 2) | ((X >> 3) << 1) | (B >> 3)));
			}

			// Used to plant A REX byte with REX.W set (for 64-Bit Operations).
			FORCEINLINE void EmitRexW(int R, int X, int B)
			{
				EmitRex(true, R, X, B);
			}

			// Used for operations with byte operands - use ByteRegRequiresRex() to check register operands,
			// RegRequiresRex() to check other registers (I.E. Address base & Index).
			FORCEINLINE void EmitRexIf(bool Condition, int R, int X, int B)
			{
				if (Condition)
					EmitRex(false, R, X, B);
			}

			// Used for word Sized operations, will plant A REX Prefix if Necessary (if any register is R8 or Above).
			FORCEINLINE void EmitRexIfNeeded(int R, int X, int B)
			{
				EmitRexIf(RegRequiresRex(R, X, B), R, X, B);
			}

			FORCEINLINE void PutModRm(EModRmMode Mode, int Reg, RegisterID Rm)
			{
				PutByteUnchecked(static_cast<int8>(Mode | ((Reg & 7) << 3) | (Rm & 7)));
			}

			FORCEINLINE void PutModRmSib(EModRmMode Mode, int Reg, RegisterID Base, RegisterID Index, int Scale)
			{
				checkSlow(Mode != ModRmRegister);

				PutModRm(Mode, Reg, HasSib);
				PutByteUnchecked(static_cast<int8>((Scale << 6) | ((Index & 7) << 3) | (Base & 7)));
			}

			FORCEINLINE void RegisterModRM(int Reg, RegisterID Rm)
			{
				PutModRm(ModRmRegister, Reg, Rm);
			}

			FORCEINLINE void MemoryModRM(int Reg, RegisterID Base, int Offset)
			{
				// A base of Esp or R12 would be Interpreted as A Sib, so Force A Sib with no index & put the base in There.
				if ((Base == HasSib) || (Base == HasSib2))
				{
					if (!Offset) // No need to check if the base is NoBase, since we know it is HasSib!
						PutModRmSib(ModRmMemoryNoDisp, Reg, Base, NoIndex, 0);
					else if (CanSignExtend8To32(Offset))
					{
						PutModRmSib(ModRmMemoryDisp8, Reg, Base, NoIndex, 0);
						PutByteUnchecked(static_cast<int8>(Offset));
					}
					else
					{
						PutModRmSib(ModRmMemoryDisp32, Reg, Base, NoIndex, 0);
						PutIntUnchecked(Offset);
					}
				}
				else
				{
					if (!Offset && (Base != NoBase) && (Base != NoBase2))
						PutModRm(ModRmMemoryNoDisp, Reg, Base);
					else if (CanSignExtend8To32(Offset))
					{
						PutModRm(ModRmMemoryDisp8, Reg, Base);
						PutByteUnchecked(static_cast<int8>(Offset));
					}
					else
					{
						PutModRm(ModRmMemoryDisp32, Reg, Base);
						PutIntUnchecked(Offset);
					}
				}
			}

			FORCEINLINE void MemoryModRM_disp8(int Reg, RegisterID Base, int Offset)
			{
				// A base of Esp or R12 would be Interpreted as A Sib, so Force A Sib with no index & put the base in There.
				checkSlow(CanSignExtend8To32(Offset));
				if ((Base == HasSib) || (Base == HasSib2))
				{
					PutModRmSib(ModRmMemoryDisp8, Reg, Base, NoIndex, 0);
					PutByteUnchecked(static_cast<int8>(Offset));
				}
				else
				{
					PutModRm(ModRmMemoryDisp8, Reg, Base);
					PutByteUnchecked(static_cast<int8>(Offset));
				}
			}

			FORCEINLINE void MemoryModRM_disp32(int Reg, RegisterID Base, int Offset)
			{
				// A base of Esp or R12 would be Interpreted as A Sib, so Force A Sib with no index & put the base in There.
				if ((Base == HasSib) || (Base == HasSib2))
				{
					PutModRmSib(ModRmMemoryDisp32, Reg, Base, NoIndex, 0);
					PutIntUnchecked(Offset);
				}
				else
				{
					PutModRm(ModRmMemoryDisp32, Reg, Base);
					PutIntUnchecked(Offset);
				}
			}

			FORCEINLINE void MemoryModRM(int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
			{
				checkSlow(Index != NoIndex);

				if (!Offset && (Base != NoBase) && (Base != NoBase2))
					PutModRmSib(ModRmMemoryNoDisp, Reg, Base, Index, Scale);
				else if (CanSignExtend8To32(Offset))
				{
					PutModRmSib(ModRmMemoryDisp8, Reg, Base, Index, Scale);
					PutByteUnchecked(static_cast<int8>(Offset));
				}
				else
				{
					PutModRmSib(ModRmMemoryDisp32, Reg, Base, Index, Scale);
					PutIntUnchecked(Offset);
				}
			}

		private:
		};

		// Word-Sized operands / no operand instruction Formatters.
		//
		// In Addition to the Opcode, the following operand Permutations are Supported:
		//   * None - instruction takes no Operands.
		//   * one register - the low three bits of the RegisterID are added into the Opcode.
		//   * two registers - encode A register form ModRm (for all ModRm Formats, the Reg Field is Passed first, and A EGroupOpcodeID may be Passed in its Place).
		//   * three argument ModRM - A register, and A register and an offset Describing A memory Operand.
		//   * five argument ModRM - A register, and A base register, an index, scale, and offset Describing A memory Operand.
		//
		// For 32-Bit X86 Targets, the address operand may also be provided as A void*.
		// On 64-Bit Targets REX Prefixes will be planted as Necessary, where high Numbered registers are Used.
		//
		// The TwoByteOp methods plant Two-Byte Intel instructions Sequences (first Opcode byte 0x0F).

		void OneByteOp(EOneByteOpcodeID Opcode)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.PutByteUnchecked(Opcode);
		}

		void OneByteOp(EOneByteOpcodeID Opcode, RegisterID Reg)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(0, 0, Reg);
			Writer.PutByteUnchecked(Opcode + (Reg & 7));
		}

		void OneByteOp(EOneByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Rm);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void OneByteOp(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Offset);
		}

		void OneByteOp_disp32(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM_disp32(Reg, Base, Offset);
		}

		void OneByteOp_disp8(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM_disp8(Reg, Base, Offset);
		}

		void OneByteOp(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, Index, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Index, Scale, Offset);
		}

		void TwoByteOp(ETwoByteOpcodeID Opcode)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
		}

		void TwoByteOp(ETwoByteOpcodeID Opcode, int Reg)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(0, 0, Reg);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode + (Reg & 7));
		}

		void TwoByteOp(ETwoByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Rm);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void TwoByteOp(ETwoByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Offset);
		}

		void TwoByteOp(ETwoByteOpcodeID Opcode, int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, Index, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Index, Scale, Offset);
		}

		void ThreeByteOp(ETwoByteOpcodeID TwoBytePrefix, EThreeByteOpcodeID Opcode)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(TwoBytePrefix);
			Writer.PutByteUnchecked(Opcode);
		}

		void ThreeByteOp(ETwoByteOpcodeID TwoBytePrefix, EThreeByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Rm);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(TwoBytePrefix);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void ThreeByteOp(ETwoByteOpcodeID TwoBytePrefix, EThreeByteOpcodeID Opcode, int Reg, RegisterID Base, int Displacement)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIfNeeded(Reg, 0, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(TwoBytePrefix);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Displacement);
		}

		// Quad-Word-Sized Operands:
		//
		// Used to Format 64-Bit Operantions, Planting A REX.W Prefix.
		// When Planting D64 or F64 instructions, not Requiring A REX.W Prefix,
		// The Normal (Non-'64'-Postfixed) Formatters should be Used.

		void OneByteOp64(EOneByteOpcodeID Opcode)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(0, 0, 0);
			Writer.PutByteUnchecked(Opcode);
		}

		void OneByteOp64(EOneByteOpcodeID Opcode, RegisterID Reg)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(0, 0, Reg);
			Writer.PutByteUnchecked(Opcode + (Reg & 7));
		}

		void OneByteOp64(EOneByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Rm);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void OneByteOp64(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Offset);
		}

		void OneByteOp64_disp32(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM_disp32(Reg, Base, Offset);
		}

		void OneByteOp64_disp8(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM_disp8(Reg, Base, Offset);
		}

		void OneByteOp64(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, Index, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Index, Scale, Offset);
		}

		void TwoByteOp64(ETwoByteOpcodeID Opcode, int Reg)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(0, 0, Reg);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode + (Reg & 7));
		}

		void TwoByteOp64(ETwoByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Rm);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void TwoByteOp64(ETwoByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Offset);
		}

		void TwoByteOp64(ETwoByteOpcodeID Opcode, int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, Index, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Index, Scale, Offset);
		}

		void ThreeByteOp64(ETwoByteOpcodeID TwoBytePrefix, EThreeByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexW(Reg, 0, Rm);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(TwoBytePrefix);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		// Byte-Operands:
		//
		// These methods Format byte Operations.  Byte operations Differ from the Normal
		// Formatters in the Circumstances under which they will Decide to emit REX Prefixes.
		// These should be used where any register operand Signifies A byte register.
		//
		// The Disctinction is Due to the Handling of register Numbers in the Range 4..7 on
		// X86-64.  These register Numbers may either Represent the second byte of the first
		// Four registers (Ah..Bh) or the first byte of the second four registers (Spl..Dil).
		//
		// Since Ah..Bh Cannot be used in all Permutations of operands (Specifically Cannot
		// Be Accessed where A REX Prefix is Present), these are Likely Best Treated as
		// Deprecated.  In order to ensure the Correct registers Spl..Dil are Selected A
		// REX Prefix will be emitted for any byte register operand in the Range 4..15.
		//
		// These Formatters may be used in instructions where A Mix of operand Sizes, in which
		// case an Unnecessary REX will be emitted, for Example:
		//     Movzbl %Al, %Edi
		// In this case A REX will be planted since Edi is 7 (and were this A byte operand
		// A REX would be required to specify Dil Instead of Bh).  Unneeded REX Prefixes will
		// Be Silently Ignored by the Processor.
		//
		// Address operands should Still be checked using RegRequiresRex(), while ByteRegRequiresRex()
		// Is provided to check byte register Operands.

		void OneByteOp8(EOneByteOpcodeID Opcode, EGroupOpcodeID GroupOp, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Rm), 0, 0, Rm);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(GroupOp, Rm);
		}

		void OneByteOp8(EOneByteOpcodeID Opcode, int Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Reg, Rm), Reg, 0, Rm);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void OneByteOp8(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Reg, Base), Reg, 0, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Offset);
		}

		void OneByteOp8(EOneByteOpcodeID Opcode, int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Reg) || RegRequiresRex(Index, Base), Reg, Index, Base);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Index, Scale, Offset);
		}

		void TwoByteOp8(ETwoByteOpcodeID Opcode, RegisterID Reg, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Reg, Rm), Reg, 0, Rm);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(Reg, Rm);
		}

		void TwoByteOp8(ETwoByteOpcodeID Opcode, EGroupOpcodeID GroupOp, RegisterID Rm)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Rm), 0, 0, Rm);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.RegisterModRM(GroupOp, Rm);
		}

		void TwoByteOp8(ETwoByteOpcodeID Opcode, int Reg, RegisterID Base, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Reg, Base), Reg, 0, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Offset);
		}

		void TwoByteOp8(ETwoByteOpcodeID Opcode, int Reg, RegisterID Base, RegisterID Index, int Scale, int Offset)
		{
			FSingleInstructionBufferWriter Writer(Buffer);
			Writer.EmitRexIf(ByteRegRequiresRex(Reg) || RegRequiresRex(Index, Base), Reg, Index, Base);
			Writer.PutByteUnchecked(OP_2BYTE_ESCAPE);
			Writer.PutByteUnchecked(Opcode);
			Writer.MemoryModRM(Reg, Base, Index, Scale, Offset);
		}

		// Immediates:
		//
		// An immediate should be Appended where Appropriate after an Op has been Emitted.
		// The Writes are Unchecked since the Opcode Formatters above will have Ensured Space.

		void Immediate8(int Imm)
		{
			Buffer.PutByteUnchecked(static_cast<int8>(Imm));
		}

		void Immediate16(int Imm)
		{
			Buffer.PutShortUnchecked(static_cast<int16>(Imm));
		}

		void Immediate32(int Imm)
		{
			Buffer.PutIntUnchecked(Imm);
		}

		void Immediate64(int64 Imm)
		{
			Buffer.PutInt64Unchecked(Imm);
		}

		FAssemblerLabel ImmediateRel32()
		{
			Buffer.PutIntUnchecked(0);
			return Label();
		}

		// Administrative Methods:

		size_t CodeSize() const { return Buffer.CodeSize(); }
		FAssemblerLabel Label() const { return Buffer.Label(); }
		bool IsAligned(int Alignment) const { return Buffer.IsAligned(Alignment); }
		void* Data() const { return Buffer.Data(); }

		unsigned DebugOffset() { return Buffer.DebugOffset(); }

	public:
		FAssemblerBuffer Buffer;
	} Formatter;
};

} // namespace Verse

PRAGMA_ENABLE_SHADOW_VARIABLE_WARNINGS
PRAGMA_RESTORE_UNSAFE_TYPECAST_WARNINGS

#endif // WITH_VERSE_VM_JIT
