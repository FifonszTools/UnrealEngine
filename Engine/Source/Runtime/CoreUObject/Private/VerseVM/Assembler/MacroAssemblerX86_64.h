// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2008-2025 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/AbstractMacroAssembler.h"
#include "VerseVM/Assembler/CPU.h"
#include "VerseVM/Assembler/X86Assembler.h"

// Offset in bytes from the start of the movabs $imm64, %r11 to the call *%r11 that follows it.
#define REPATCH_OFFSET_CALL_R11 3

PRAGMA_DISABLE_UNSAFE_TYPECAST_WARNINGS
PRAGMA_DISABLE_SHADOW_VARIABLE_WARNINGS

namespace Verse
{

class FMacroAssemblerX86_64 : public TAbstractMacroAssembler<FX86Assembler>
{
public:
	static constexpr size_t NearJumpRange = 2ULL * 1024 * 1024 * 1024;

	static bool SupportsSSE3() { return FX86CPUFeatures::SupportsSSE3(); }
	static bool SupportsSupplementalSSE3() { return FX86CPUFeatures::SupportsSupplementalSSE3(); }
	static bool SupportsSSE4_1() { return FX86CPUFeatures::SupportsSSE4_1(); }
	static bool SupportsSSE4_2() { return FX86CPUFeatures::SupportsSSE4_2(); }
	static bool SupportsFloatingPointRounding() { return FX86CPUFeatures::SupportsSSE4_1(); }
	static bool SupportsCountPopulation() { return FX86CPUFeatures::SupportsPOPCNT(); }
	static bool SupportsAVX() { return FX86CPUFeatures::SupportsAVX(); }
	static bool SupportsAVX2() { return FX86CPUFeatures::SupportsAVX2(); }
	static bool SupportsBMI1() { return FX86CPUFeatures::SupportsBMI1(); }
	static bool SupportsLZCNT() { return FX86CPUFeatures::SupportsLZCNT(); }

	// Use this directly only if you're not generating code with it.
	static constexpr X86Registers::ERegisterID ScratchRegisterID = X86Registers::R11;
	static constexpr X86Registers::EXMMRegisterID FpTempRegister = X86Registers::XMM15;

	// Use this when Generating code so that we get Enforcement of the Disallowing of Scratch register
	// Usage.
	X86Registers::ERegisterID ScratchRegister()
	{
		check(AllowScratchRegister);
		return ScratchRegisterID;
	}

	static constexpr int DoubleConditionBitInvert = 0x10;
	static constexpr int DoubleConditionBitSpecial = 0x20;
	static constexpr int DoubleConditionBits = DoubleConditionBitInvert | DoubleConditionBitSpecial;

	typedef FX86Assembler::XMMRegisterID XMMRegisterID;

	enum ERelationalCondition
	{
		Equal = FX86Assembler::ConditionE,
		NotEqual = FX86Assembler::ConditionNE,
		Above = FX86Assembler::ConditionA,
		AboveOrEqual = FX86Assembler::ConditionAE,
		Below = FX86Assembler::ConditionB,
		BelowOrEqual = FX86Assembler::ConditionBE,
		GreaterThan = FX86Assembler::ConditionG,
		GreaterThanOrEqual = FX86Assembler::ConditionGE,
		LessThan = FX86Assembler::ConditionL,
		LessThanOrEqual = FX86Assembler::ConditionLE
	};

	enum EResultCondition
	{
		Carry = FX86Assembler::ConditionC,
		Overflow = FX86Assembler::ConditionO,
		Signed = FX86Assembler::ConditionS,
		PositiveOrZero = FX86Assembler::ConditionNS,
		Zero = FX86Assembler::ConditionE,
		NonZero = FX86Assembler::ConditionNE
	};

	// FIXME: It would be Neat to Rename this to FloatingPointCondition in Every Assembler.
	enum EDoubleCondition
	{
		// These Conditions will only Evaluate to true if the Comparison is ordered - I.E. Neither operand is NaN.
		DoubleEqualAndOrdered = FX86Assembler::ConditionE | DoubleConditionBitSpecial,
		DoubleNotEqualAndOrdered = FX86Assembler::ConditionNE,
		DoubleGreaterThanAndOrdered = FX86Assembler::ConditionA,
		DoubleGreaterThanOrEqualAndOrdered = FX86Assembler::ConditionAE,
		DoubleLessThanAndOrdered = FX86Assembler::ConditionA | DoubleConditionBitInvert,
		DoubleLessThanOrEqualAndOrdered = FX86Assembler::ConditionAE | DoubleConditionBitInvert,
		// If either operand is NaN, these Conditions always Evaluate to true.
		DoubleEqualOrUnordered = FX86Assembler::ConditionE,
		DoubleNotEqualOrUnordered = FX86Assembler::ConditionNE | DoubleConditionBitSpecial,
		DoubleGreaterThanOrUnordered = FX86Assembler::ConditionB | DoubleConditionBitInvert,
		DoubleGreaterThanOrEqualOrUnordered = FX86Assembler::ConditionBE | DoubleConditionBitInvert,
		DoubleLessThanOrUnordered = FX86Assembler::ConditionB,
		DoubleLessThanOrEqualOrUnordered = FX86Assembler::ConditionBE,
	};
	static_assert(
		!((FX86Assembler::ConditionE | FX86Assembler::ConditionNE | FX86Assembler::ConditionA | FX86Assembler::ConditionAE | FX86Assembler::ConditionB | FX86Assembler::ConditionBE) & DoubleConditionBits),
		"DoubleConditionBits Should Not Interfere With FX86Assembler ECondition Codes");

	static constexpr RegisterID StackPointerRegister = X86Registers::RSP;
	static constexpr RegisterID FramePointerRegister = X86Registers::RBP;

	static constexpr unsigned NumGPRs = 16;
	static constexpr unsigned NumFPRs = 16;

	static constexpr RegisterID InvalidGPRReg = X86Registers::InvalidGPRReg;

	// Integer Arithmetic Operations:
	//
	// Operations are typically two operand - Operation(Source, SrcDst)
	// For Many operations the Source may be an FTrustedImm32, the SrcDst operand
	// May often be A memory Location (Explicitly Described using an address
	// Object).

	void Add32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Addl_rr(Src, Dst);
	}

	void Add32(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Addl_im(Imm.Value, Address.Offset, Address.Base);
	}

	void Add32(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Addl_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Add8(FTrustedImm32 Imm, FAddress Address)
	{
		FTrustedImm32 Imm8(static_cast<int8>(Imm.Value));
		Assembler.Addb_im(Imm8.Value, Address.Offset, Address.Base);
	}

	void Add8(FTrustedImm32 Imm, FBaseIndex Address)
	{
		FTrustedImm32 Imm8(static_cast<int8>(Imm.Value));
		Assembler.Addb_im(Imm8.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Add16(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Addw_im(Imm.Value, Address.Offset, Address.Base);
	}

	void Add16(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Addw_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Add32(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (Imm.Value == 1)
			Assembler.Inc_r(Dst);
		else
			Assembler.Addl_ir(Imm.Value, Dst);
	}

	void Add32(FAddress Src, RegisterID Dst)
	{
		Assembler.Addl_mr(Src.Offset, Src.Base, Dst);
	}

	void Add32(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Addl_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Add32(RegisterID Src, FAddress Dst)
	{
		Assembler.Addl_rm(Src, Dst.Offset, Dst.Base);
	}

	void Add32(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Addl_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Add8(RegisterID Src, FAddress Dst)
	{
		Assembler.Addb_rm(Src, Dst.Offset, Dst.Base);
	}

	void Add8(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Addb_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Add16(RegisterID Src, FAddress Dst)
	{
		Assembler.Addw_rm(Src, Dst.Offset, Dst.Base);
	}

	void Add16(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Addw_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Add32(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		if (!Imm.Value)
		{
			ZeroExtend32ToWord(Src, Dst);
			return;
		}

		if (Src == Dst)
		{
			Add32(Imm, Dst);
			return;
		}

		Assembler.Leal_mr(Imm.Value, Src, Dst);
	}

	void Add32(RegisterID A, RegisterID B, RegisterID Dst)
	{
		X86Lea32(FBaseIndex(A, B, TimesOne), Dst);
	}

	void X86Lea32(FBaseIndex Index, RegisterID Dst)
	{
		if (!Index.Scale && !Index.Offset)
		{
			if (Index.Base == Dst)
			{
				Add32(Index.Index, Dst);
				return;
			}
			if (Index.Index == Dst)
			{
				Add32(Index.Base, Dst);
				return;
			}
		}
		Assembler.Leal_mr(Index.Offset, Index.Base, Index.Index, Index.Scale, Dst);
	}

	void And32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Andl_rr(Src, Dst);
	}

	void And32(FTrustedImm32 Imm, RegisterID Dst)
	{
		And32(Imm, Dst, Dst);
	}

	void And32(RegisterID Src, FAddress Dst)
	{
		Assembler.Andl_rm(Src, Dst.Offset, Dst.Base);
	}

	void And32(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Andl_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void And16(RegisterID Src, FAddress Dst)
	{
		Assembler.Andw_rm(Src, Dst.Offset, Dst.Base);
	}

	void And16(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Andw_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void And8(RegisterID Src, FAddress Dst)
	{
		Assembler.Andb_rm(Src, Dst.Offset, Dst.Base);
	}

	void And8(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Andb_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void And32(FAddress Src, RegisterID Dst)
	{
		Assembler.Andl_mr(Src.Offset, Src.Base, Dst);
	}

	void And32(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Andl_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void And16(FAddress Src, RegisterID Dst)
	{
		Assembler.Andw_mr(Src.Offset, Src.Base, Dst);
	}

	void And16(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Andw_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void And32(FTrustedImm32 Imm, FAddress Address)
	{
		if (Imm.Value == -1)
			return;
		Assembler.Andl_im(Imm.Value, Address.Offset, Address.Base);
	}

	void And32(FTrustedImm32 Imm, FBaseIndex Address)
	{
		if (Imm.Value == -1)
			return;
		Assembler.Andl_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void And16(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Andw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base);
	}

	void And16(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Andw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void And8(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Andb_im(static_cast<int8>(Imm.Value), Address.Offset, Address.Base);
	}

	void And8(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Andb_im(static_cast<int8>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void And32(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op1 == Op2)
			ZeroExtend32ToWord(Op1, Dst);
		else if (Op1 == Dst)
			And32(Op2, Dst);
		else
		{
			Move32IfNeeded(Op2, Dst);
			And32(Op1, Dst);
		}
	}

	void And32(FAddress Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op2 == Dst)
			And32(Op1, Dst);
		else if (Op1.Base == Dst)
		{
			Load32(Op1, Dst);
			And32(Op2, Dst);
		}
		else
		{
			ZeroExtend32ToWord(Op2, Dst);
			And32(Op1, Dst);
		}
	}

	void And32(RegisterID Op1, FAddress Op2, RegisterID Dst)
	{
		And32(Op2, Op1, Dst);
	}

	void And32(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		switch (Imm.Value)
		{
			case 0:
				return Move(FTrustedImm32(0), Dst);
			case -1:
				return ZeroExtend32ToWord(Src, Dst);
			case 0xff:
				return ZeroExtend8To32(Src, Dst);
			case 0xffff:
				return ZeroExtend16To32(Src, Dst);
			default:
				break;
		}
		Move32IfNeeded(Src, Dst);
		Assembler.Andl_ir(Imm.Value, Dst);
	}

	void CountLeadingZeros32(RegisterID Src, RegisterID Dst)
	{
		if (SupportsLZCNT())
		{
			Assembler.Lzcnt_rr(Src, Dst);
			return;
		}
		Assembler.Bsr_rr(Src, Dst);
		Clz32AfterBsr(Dst);
	}

	void CountLeadingZeros32(FAddress Src, RegisterID Dst)
	{
		if (SupportsLZCNT())
		{
			Assembler.Lzcnt_mr(Src.Offset, Src.Base, Dst);
			return;
		}
		Assembler.Bsr_mr(Src.Offset, Src.Base, Dst);
		Clz32AfterBsr(Dst);
	}

	void CountTrailingZeros32(RegisterID Src, RegisterID Dst)
	{
		if (SupportsBMI1())
		{
			Assembler.Tzcnt_rr(Src, Dst);
			return;
		}
		Assembler.Bsf_rr(Src, Dst);
		CtzAfterBsf<32>(Dst);
	}

	void CountPopulation32(FAddress Src, RegisterID Dst)
	{
		checkSlow(SupportsCountPopulation());
		Assembler.Popcnt_mr(Src.Offset, Src.Base, Dst);
	}

	void CountPopulation32(RegisterID Src, RegisterID Dst)
	{
		checkSlow(SupportsCountPopulation());
		Assembler.Popcnt_rr(Src, Dst);
	}

	void ByteSwap32(RegisterID Dst)
	{
		Assembler.Bswapl_r(Dst);
	}

	void ByteSwap16(RegisterID Dst)
	{
		Assembler.Rolw_i8r(8, Dst);
		ZeroExtend16To32(Dst, Dst);
	}

	void ByteSwap64(RegisterID Dst)
	{
		Assembler.Bswapq_r(Dst);
	}

	void Lshift32(RegisterID Shift_amount, RegisterID Dst)
	{
		if (Shift_amount == X86Registers::RCX)
			Assembler.Shll_CLr(Dst);
		else
		{
			checkSlow(Shift_amount != Dst);
			// On X86 we can only shift by Ecx; if Asked to shift by Another register We'Ll
			// Need Rejig the shift Amount into Ecx first, and Restore the registers Afterwards.
			// If we Dst is Ecx, then shift the Swapped register!
			Swap(Shift_amount, X86Registers::RCX);
			Assembler.Shll_CLr(Dst == X86Registers::RCX ? Shift_amount : Dst);
			Swap(Shift_amount, X86Registers::RCX);
		}
	}

	void Lshift32(RegisterID Src, RegisterID Shift_amount, RegisterID Dst)
	{
		checkSlow(Shift_amount != Dst);

		Move32IfNeeded(Src, Dst);
		Lshift32(Shift_amount, Dst);
	}

	void Lshift32(FTrustedImm32 Imm, RegisterID Dst)
	{
		Lshift32(Dst, Imm, Dst);
	}

	void Lshift32(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x1f))
			return ZeroExtend32ToWord(Src, Dst);
		Move32IfNeeded(Src, Dst);
		Assembler.Shll_i8r(Imm.Value, Dst);
	}

	void Lshift32(FAddress Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Load32(Src, Dst);
			Lshift32(ScratchRegister(), Dst);
		}
		else
		{
			Load32(Src, Dst);
			Lshift32(ShiftAmount, Dst);
		}
	}

	void Lshift32(FTrustedImm32 Imm, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(Imm, ScratchRegister());
			Lshift32(ShiftAmount, ScratchRegister());
			Move(ScratchRegister(), Dst);
		}
		else
		{
			Move(Imm, Dst);
			Lshift32(ShiftAmount, Dst);
		}
	}

	void Mul32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Imull_rr(Src, Dst);
	}

	void Mul32(RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		if (Src2 == Dst)
		{
			Assembler.Imull_rr(Src1, Dst);
			return;
		}
		Move32IfNeeded(Src1, Dst);
		Assembler.Imull_rr(Src2, Dst);
	}

	void Mul32(FAddress Src, RegisterID Dst)
	{
		Assembler.Imull_mr(Src.Offset, Src.Base, Dst);
	}

	void Mul32(FAddress Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op2 == Dst)
			Mul32(Op1, Dst);
		else if (Op1.Base == Dst)
		{
			Load32(Op1, Dst);
			Mul32(Op2, Dst);
		}
		else
		{
			ZeroExtend32ToWord(Op2, Dst);
			Mul32(Op1, Dst);
		}
	}

	void Mul32(RegisterID Src1, FAddress Src2, RegisterID Dst)
	{
		Mul32(Src2, Src1, Dst);
	}

	void Mul32(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		Assembler.Imull_i32r(Src, Imm.Value, Dst);
	}

	void X86MulHigh32(RegisterID Src, RegisterID Rax, RegisterID Rdx)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		Assembler.Imull_r(Src);
	}

	void X86MulHigh64(RegisterID Src, RegisterID Rax, RegisterID Rdx)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		Assembler.Imulq_r(Src);
	}

	void X86UMulHigh32(RegisterID Src, RegisterID Rax, RegisterID Rdx)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		Assembler.Mull_r(Src);
	}

	void X86UMulHigh64(RegisterID Src, RegisterID Rax, RegisterID Rdx)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		Assembler.Mulq_r(Src);
	}

	void X86ConvertToDoubleWord32()
	{
		Assembler.Cdq();
	}

	void X86ConvertToDoubleWord32(RegisterID Rax, RegisterID Rdx)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		X86ConvertToDoubleWord32();
	}

	void X86Div32(RegisterID Denominator)
	{
		Assembler.Idivl_r(Denominator);
	}

	void X86Div32(RegisterID Rax, RegisterID Rdx, RegisterID Denominator)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		X86Div32(Denominator);
	}

	void X86UDiv32(RegisterID Denominator)
	{
		Assembler.Divl_r(Denominator);
	}

	void X86UDiv32(RegisterID Rax, RegisterID Rdx, RegisterID Denominator)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		X86UDiv32(Denominator);
	}

	void Neg32(RegisterID SrcDest)
	{
		Assembler.Negl_r(SrcDest);
	}

	void Neg32(RegisterID Src, RegisterID Dst)
	{
		Move32IfNeeded(Src, Dst);
		Assembler.Negl_r(Dst);
	}

	void Neg32(FAddress SrcDest)
	{
		Assembler.Negl_m(SrcDest.Offset, SrcDest.Base);
	}

	void Neg32(FBaseIndex SrcDest)
	{
		Assembler.Negl_m(SrcDest.Offset, SrcDest.Base, SrcDest.Index, SrcDest.Scale);
	}

	void Neg16(FAddress SrcDest)
	{
		Assembler.Negw_m(SrcDest.Offset, SrcDest.Base);
	}

	void Neg16(FBaseIndex SrcDest)
	{
		Assembler.Negw_m(SrcDest.Offset, SrcDest.Base, SrcDest.Index, SrcDest.Scale);
	}

	void Neg8(FAddress SrcDest)
	{
		Assembler.Negb_m(SrcDest.Offset, SrcDest.Base);
	}

	void Neg8(FBaseIndex SrcDest)
	{
		Assembler.Negb_m(SrcDest.Offset, SrcDest.Base, SrcDest.Index, SrcDest.Scale);
	}

	void Or32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Orl_rr(Src, Dst);
	}

	void Or32(FTrustedImm32 Imm, RegisterID Dst)
	{
		Assembler.Orl_ir(Imm.Value, Dst);
	}

	void Or32(RegisterID Src, FAddress Dst)
	{
		Assembler.Orl_rm(Src, Dst.Offset, Dst.Base);
	}

	void Or32(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Orl_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Or16(RegisterID Src, FAddress Dst)
	{
		Assembler.Orw_rm(Src, Dst.Offset, Dst.Base);
	}

	void Or16(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Orw_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Or8(RegisterID Src, FAddress Dst)
	{
		Assembler.Orb_rm(Src, Dst.Offset, Dst.Base);
	}

	void Or8(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Orb_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Or8(RegisterID Src, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Or8(Src, FAddress(ScratchRegister()));
	}

	void Or32(FAddress Src, RegisterID Dst)
	{
		Assembler.Orl_mr(Src.Offset, Src.Base, Dst);
	}

	void Or32(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Orl_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Or32(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Orl_im(Imm.Value, Address.Offset, Address.Base);
	}

	void Or32(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Orl_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Or16(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Orw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base);
	}

	void Or16(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Orw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Or8(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Orb_im(static_cast<int8>(Imm.Value), Address.Offset, Address.Base);
	}

	void Or8(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Orb_im(static_cast<int8>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Or8(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Or8(Imm, FAddress(ScratchRegister()));
	}

	void Or32(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op1 == Op2)
			ZeroExtend32ToWord(Op1, Dst);
		else if (Op1 == Dst)
			Or32(Op2, Dst);
		else
		{
			Move32IfNeeded(Op2, Dst);
			Or32(Op1, Dst);
		}
	}

	void Or32(FAddress Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op2 == Dst)
			Or32(Op1, Dst);
		else if (Op1.Base == Dst)
		{
			Load32(Op1, Dst);
			Or32(Op2, Dst);
		}
		else
		{
			ZeroExtend32ToWord(Op2, Dst);
			Or32(Op1, Dst);
		}
	}

	void Or32(RegisterID Op1, FAddress Op2, RegisterID Dst)
	{
		Or32(Op2, Op1, Dst);
	}

	void Or32(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		if (!Imm.Value)
			return ZeroExtend32ToWord(Src, Dst);
		if (Imm.Value == -1)
			return Move(Imm, Dst);
		Move32IfNeeded(Src, Dst);
		Or32(Imm, Dst);
	}

	void Rshift32(RegisterID Shift_amount, RegisterID Dst)
	{
		if (Shift_amount == X86Registers::RCX)
			Assembler.Sarl_CLr(Dst);
		else
		{
			checkSlow(Shift_amount != Dst);

			// On X86 we can only shift by Ecx; if Asked to shift by Another register We'Ll
			// Need Rejig the shift Amount into Ecx first, and Restore the registers Afterwards.
			// If we Dst is Ecx, then shift the Swapped register!
			Swap(Shift_amount, X86Registers::RCX);
			Assembler.Sarl_CLr(Dst == X86Registers::RCX ? Shift_amount : Dst);
			Swap(Shift_amount, X86Registers::RCX);
		}
	}

	void Rshift32(RegisterID Src, RegisterID Shift_amount, RegisterID Dst)
	{
		checkSlow(Shift_amount != Dst);

		Move32IfNeeded(Src, Dst);
		Rshift32(Shift_amount, Dst);
	}

	void Rshift32(FTrustedImm32 Imm, RegisterID Dst)
	{
		Rshift32(Dst, Imm, Dst);
	}

	void Rshift32(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x1f))
			return ZeroExtend32ToWord(Src, Dst);
		Move32IfNeeded(Src, Dst);
		Assembler.Sarl_i8r(Imm.Value, Dst);
	}

	void Rshift32(FTrustedImm32 Imm, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(Imm, ScratchRegister());
			Rshift32(ShiftAmount, ScratchRegister());
			Move(ScratchRegister(), Dst);
		}
		else
		{
			Move(Imm, Dst);
			Rshift32(ShiftAmount, Dst);
		}
	}

	void Urshift32(RegisterID Shift_amount, RegisterID Dst)
	{
		if (Shift_amount == X86Registers::RCX)
			Assembler.Shrl_CLr(Dst);
		else
		{
			checkSlow(Shift_amount != Dst);

			// On X86 we can only shift by Ecx; if Asked to shift by Another register We'Ll
			// Need Rejig the shift Amount into Ecx first, and Restore the registers Afterwards.
			// If we Dst is Ecx, then shift the Swapped register!
			Swap(Shift_amount, X86Registers::RCX);
			Assembler.Shrl_CLr(Dst == X86Registers::RCX ? Shift_amount : Dst);
			Swap(Shift_amount, X86Registers::RCX);
		}
	}

	void Urshift32(RegisterID Src, RegisterID Shift_amount, RegisterID Dst)
	{
		checkSlow(Shift_amount != Dst);

		Move32IfNeeded(Src, Dst);
		Urshift32(Shift_amount, Dst);
	}

	void Urshift32(FTrustedImm32 Imm, RegisterID Dst)
	{
		Urshift32(Dst, Imm, Dst);
	}

	void Urshift32(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x1f))
			return ZeroExtend32ToWord(Src, Dst);
		Move32IfNeeded(Src, Dst);
		Assembler.Shrl_i8r(Imm.Value, Dst);
	}

	void Urshift32(FTrustedImm32 Imm, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(Imm, ScratchRegister());
			Urshift32(ShiftAmount, ScratchRegister());
			Move(ScratchRegister(), Dst);
		}
		else
		{
			Move(Imm, Dst);
			Urshift32(ShiftAmount, Dst);
		}
	}

	void RotateRight32(FTrustedImm32 Imm, RegisterID Dst)
	{
		RotateRight32(Dst, Imm, Dst);
	}

	void RotateRight32(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Rorl_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only Rotate by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Rorl_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void RotateRight32(RegisterID Src, FTrustedImm32 Shift_amount, RegisterID Dst)
	{
		if (!(Shift_amount.Value & 0x1f))
			return ZeroExtend32ToWord(Src, Dst);
		Move32IfNeeded(Src, Dst);
		Assembler.Rorl_i8r(Shift_amount.Value, Dst);
	}

	void RotateRight32(RegisterID Src, RegisterID Shift_amount, RegisterID Dst)
	{
		checkSlow(Shift_amount != Dst);

		Move32IfNeeded(Src, Dst);
		RotateRight32(Shift_amount, Dst);
	}

	void RotateLeft32(FTrustedImm32 Imm, RegisterID Dst)
	{
		RotateLeft32(Dst, Imm, Dst);
	}

	void RotateLeft32(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Roll_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only Rotate by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Roll_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void RotateLeft32(RegisterID Src, FTrustedImm32 Shift_amount, RegisterID Dst)
	{
		if (!(Shift_amount.Value & 0x1f))
			return ZeroExtend32ToWord(Src, Dst);
		Move32IfNeeded(Src, Dst);
		Assembler.Roll_i8r(Shift_amount.Value, Dst);
	}

	void RotateLeft32(RegisterID Src, RegisterID Shift_amount, RegisterID Dst)
	{
		checkSlow(Shift_amount != Dst);

		Move32IfNeeded(Src, Dst);
		RotateLeft32(Shift_amount, Dst);
	}

	void Sub32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Subl_rr(Src, Dst);
	}

	void Sub32(RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		if (Left == Right)
		{
			Move(FTrustedImm32(0), Dst);
			return;
		}
		if (Dst == Right)
		{
			Neg32(Dst);
			Add32(Left, Dst);
			return;
		}
		Move(Left, Dst);
		Sub32(Right, Dst);
	}

	void Sub32(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!Imm.Value)
		{
			ZeroExtend32ToWord(Src, Dst);
			return;
		}

		if (Src == Dst)
		{
			Sub32(Imm, Dst);
			return;
		}

		// Add A Negative using Lea
		Assembler.Leal_mr(NegateWrapping(Imm.Value), Src, Dst);
	}

	void Sub32(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (Imm.Value == 1)
			Assembler.Dec_r(Dst);
		else
			Assembler.Subl_ir(Imm.Value, Dst);
	}

	void Sub32(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Subl_im(Imm.Value, Address.Offset, Address.Base);
	}

	void Sub16(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Subw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base);
	}

	void Sub8(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Subb_im(static_cast<int8>(Imm.Value), Address.Offset, Address.Base);
	}

	void Sub32(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Subl_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Sub16(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Subw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Sub8(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Subb_im(static_cast<int8>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Sub32(FAddress Src, RegisterID Dst)
	{
		Assembler.Subl_mr(Src.Offset, Src.Base, Dst);
	}

	void Sub32(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Subl_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Sub32(RegisterID Src, FAddress Dst)
	{
		Assembler.Subl_rm(Src, Dst.Offset, Dst.Base);
	}

	void Sub16(RegisterID Src, FAddress Dst)
	{
		Assembler.Subw_rm(Src, Dst.Offset, Dst.Base);
	}

	void Sub8(RegisterID Src, FAddress Dst)
	{
		Assembler.Subb_rm(Src, Dst.Offset, Dst.Base);
	}

	void Sub32(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Subl_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Sub16(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Subw_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Sub8(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Subb_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Xorl_rr(Src, Dst);
	}

	void Xor32(FTrustedImm32 Imm, FAddress Dst)
	{
		if (Imm.Value == -1)
			Assembler.Notl_m(Dst.Offset, Dst.Base);
		else
			Assembler.Xorl_im(Imm.Value, Dst.Offset, Dst.Base);
	}

	void Xor32(FTrustedImm32 Imm, FBaseIndex Dst)
	{
		if (Imm.Value == -1)
			Assembler.Notl_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
		else
			Assembler.Xorl_im(Imm.Value, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor16(FTrustedImm32 Imm, FAddress Dst)
	{
		Imm.Value = static_cast<int16>(Imm.Value);
		if (Imm.Value == -1)
			Assembler.Notw_m(Dst.Offset, Dst.Base);
		else
			Assembler.Xorw_im(Imm.Value, Dst.Offset, Dst.Base);
	}

	void Xor16(FTrustedImm32 Imm, FBaseIndex Dst)
	{
		Imm.Value = static_cast<int16>(Imm.Value);
		if (Imm.Value == -1)
			Assembler.Notw_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
		else
			Assembler.Xorw_im(Imm.Value, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor8(FTrustedImm32 Imm, FAddress Dst)
	{
		Imm.Value = static_cast<int8>(Imm.Value);
		if (Imm.Value == -1)
			Assembler.Notb_m(Dst.Offset, Dst.Base);
		else
			Assembler.Xorb_im(Imm.Value, Dst.Offset, Dst.Base);
	}

	void Xor8(FTrustedImm32 Imm, FBaseIndex Dst)
	{
		Imm.Value = static_cast<int8>(Imm.Value);
		if (Imm.Value == -1)
			Assembler.Notb_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
		else
			Assembler.Xorb_im(Imm.Value, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor32(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (Imm.Value == -1)
			Assembler.Notl_r(Dst);
		else
			Assembler.Xorl_ir(Imm.Value, Dst);
	}

	void Xor32(RegisterID Src, FAddress Dst)
	{
		Assembler.Xorl_rm(Src, Dst.Offset, Dst.Base);
	}

	void Xor32(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Xorl_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor16(RegisterID Src, FAddress Dst)
	{
		Assembler.Xorw_rm(Src, Dst.Offset, Dst.Base);
	}

	void Xor16(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Xorw_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor8(RegisterID Src, FAddress Dst)
	{
		Assembler.Xorb_rm(Src, Dst.Offset, Dst.Base);
	}

	void Xor8(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Xorb_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor32(FAddress Src, RegisterID Dst)
	{
		Assembler.Xorl_mr(Src.Offset, Src.Base, Dst);
	}

	void Xor32(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Xorl_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Xor32(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op1 == Op2)
			Move(FTrustedImm32(0), Dst);
		else if (Op1 == Dst)
			Xor32(Op2, Dst);
		else
		{
			Move32IfNeeded(Op2, Dst);
			Xor32(Op1, Dst);
		}
	}

	void Xor32(FAddress Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op2 == Dst)
			Xor32(Op1, Dst);
		else if (Op1.Base == Dst)
		{
			Load32(Op1, Dst);
			Xor32(Op2, Dst);
		}
		else
		{
			ZeroExtend32ToWord(Op2, Dst);
			Xor32(Op1, Dst);
		}
	}

	void Xor32(RegisterID Op1, FAddress Op2, RegisterID Dst)
	{
		Xor32(Op2, Op1, Dst);
	}

	void Xor32(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		if (!Imm.Value)
			return ZeroExtend32ToWord(Src, Dst);
		Move32IfNeeded(Src, Dst);
		Xor32(Imm, Dst);
	}

	void Not32(RegisterID Src, RegisterID Dst)
	{
		Move32IfNeeded(Src, Dst);
		Assembler.Notl_r(Dst);
	}

	void Not32(RegisterID SrcDest)
	{
		Not32(SrcDest, SrcDest);
	}

	void Not32(FAddress Dst)
	{
		Assembler.Notl_m(Dst.Offset, Dst.Base);
	}

	void Not32(FBaseIndex Dst)
	{
		Assembler.Notl_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Not16(FAddress Dst)
	{
		Assembler.Notw_m(Dst.Offset, Dst.Base);
	}

	void Not16(FBaseIndex Dst)
	{
		Assembler.Notw_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Not8(FAddress Dst)
	{
		Assembler.Notb_m(Dst.Offset, Dst.Base);
	}

	void Not8(FBaseIndex Dst)
	{
		Assembler.Notb_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void SqrtDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Sqrtsd_rr(Src, Dst);
	}

	void SqrtDouble(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Sqrtsd_mr(Src.Offset, Src.Base, Dst);
	}

	void SqrtFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Sqrtss_rr(Src, Dst);
	}

	void SqrtFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Sqrtss_mr(Src.Offset, Src.Base, Dst);
	}

	void AbsDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		MoveDouble(Src, Dst);
		Assembler.Psllq_i8r(1, Dst);
		Assembler.Psrlq_i8r(1, Dst);
	}

	void AbsFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		MoveDouble(Src, Dst);
		Assembler.Pslld_i8r(1, Dst);
		Assembler.Psrld_i8r(1, Dst);
	}

	void NegateDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		alignas(16) static constexpr double NegativeZeroConstants[] = {-0.0, -0.0};
		static_assert(sizeof(NegativeZeroConstants) == 16);
		Move(FTrustedImmPtr(NegativeZeroConstants), ScratchRegister());
		if (Src != Dst)
			MoveDouble(Src, Dst);
		Assembler.Xorpd_mr(0, ScratchRegister(), Dst);
	}

	void NegateFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		alignas(16) static constexpr float NegativeZeroConstants[] = {-0.0f, -0.0f, -0.0f, -0.0f};
		static_assert(sizeof(NegativeZeroConstants) == 16);
		Move(FTrustedImmPtr(NegativeZeroConstants), ScratchRegister());
		if (Src != Dst)
			MoveDouble(Src, Dst);
		Assembler.Xorps_mr(0, ScratchRegister(), Dst);
	}

	void CeilDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_rr(Src, Dst, FX86Assembler::ERoundingType::TowardInfiniti);
	}

	void CeilDouble(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_mr(Src.Offset, Src.Base, Dst, FX86Assembler::ERoundingType::TowardInfiniti);
	}

	void CeilFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundss_rr(Src, Dst, FX86Assembler::ERoundingType::TowardInfiniti);
	}

	void CeilFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Roundss_mr(Src.Offset, Src.Base, Dst, FX86Assembler::ERoundingType::TowardInfiniti);
	}

	void FloorDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_rr(Src, Dst, FX86Assembler::ERoundingType::TowardNegativeInfiniti);
	}

	void FloorDouble(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_mr(Src.Offset, Src.Base, Dst, FX86Assembler::ERoundingType::TowardNegativeInfiniti);
	}

	void FloorFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundss_rr(Src, Dst, FX86Assembler::ERoundingType::TowardNegativeInfiniti);
	}

	void FloorFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Roundss_mr(Src.Offset, Src.Base, Dst, FX86Assembler::ERoundingType::TowardNegativeInfiniti);
	}

	void TruncDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		RoundTowardZeroDouble(Src, Dst);
	}

	void TruncDouble(FAddress Src, FPRegisterID Dst)
	{
		RoundTowardZeroDouble(Src, Dst);
	}

	void TruncFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		RoundTowardZeroFloat(Src, Dst);
	}

	void TruncFloat(FAddress Src, FPRegisterID Dst)
	{
		RoundTowardZeroFloat(Src, Dst);
	}

	void RoundTowardNearestIntDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_rr(Src, Dst, FX86Assembler::ERoundingType::ToNearestWithTiesToEven);
	}

	void RoundTowardNearestIntFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundss_rr(Src, Dst, FX86Assembler::ERoundingType::ToNearestWithTiesToEven);
	}

	void RoundTowardZeroDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_rr(Src, Dst, FX86Assembler::ERoundingType::TowardZero);
	}

	void RoundTowardZeroDouble(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Roundsd_mr(Src.Offset, Src.Base, Dst, FX86Assembler::ERoundingType::TowardZero);
	}

	void RoundTowardZeroFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Roundss_rr(Src, Dst, FX86Assembler::ERoundingType::TowardZero);
	}

	void RoundTowardZeroFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Roundss_mr(Src.Offset, Src.Base, Dst, FX86Assembler::ERoundingType::TowardZero);
	}

	// Memory Access Operations:
	//
	// Loads are of the form Load(Address, Destination) and Stores of the form
	// Store(Source, Address).  The Source for A Store may be an FTrustedImm32.  Address
	// Operand Objects to Loads and Store will be Implicitly Constructed if A
	// register is Passed.

	void Load32(FAddress Address, RegisterID Dst)
	{
		Assembler.Movl_mr(Address.Offset, Address.Base, Dst);
	}

	void Load32(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movl_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load8(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movzbl_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load8(FAddress Address, RegisterID Dst)
	{
		Assembler.Movzbl_mr(Address.Offset, Address.Base, Dst);
	}

	void Load8SignedExtendTo32(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movsbl_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load8SignedExtendTo32(FAddress Address, RegisterID Dst)
	{
		Assembler.Movsbl_mr(Address.Offset, Address.Base, Dst);
	}

	void Load8SignedExtendTo64(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movsbq_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load8SignedExtendTo64(FAddress Address, RegisterID Dst)
	{
		Assembler.Movsbq_mr(Address.Offset, Address.Base, Dst);
	}

	void ZeroExtend8To32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movzbl_rr(Src, Dst);
	}

	void SignExtend8To32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movsbl_rr(Src, Dst);
	}

	void Load16(FAddress Address, RegisterID Dst)
	{
		Assembler.Movzwl_mr(Address.Offset, Address.Base, Dst);
	}

	void Load16(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movzwl_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load16SignedExtendTo32(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movswl_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load16SignedExtendTo32(FAddress Address, RegisterID Dst)
	{
		Assembler.Movswl_mr(Address.Offset, Address.Base, Dst);
	}

	void Load16SignedExtendTo64(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movswq_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load16SignedExtendTo64(FAddress Address, RegisterID Dst)
	{
		Assembler.Movswq_mr(Address.Offset, Address.Base, Dst);
	}

	void Load32SignedExtendTo64(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movsxdq_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load32SignedExtendTo64(FAddress Address, RegisterID Dst)
	{
		Assembler.Movsxdq_mr(Address.Offset, Address.Base, Dst);
	}

	void LoadPair32(RegisterID Src, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair32(Src, FTrustedImm32(0), Dest1, Dest2);
	}

	void LoadPair32(RegisterID Src, FTrustedImm32 Offset, RegisterID Dest1, RegisterID Dest2)
	{
		checkSlow(Dest1 != Dest2); // If it is the same, Ldp Becomes Illegal Instruction.
		if (Src == Dest1)
		{
			Load32(FAddress(Src, Offset.Value + 4), Dest2);
			Load32(FAddress(Src, Offset.Value), Dest1);
		}
		else
		{
			Load32(FAddress(Src, Offset.Value), Dest1);
			Load32(FAddress(Src, Offset.Value + 4), Dest2);
		}
	}

	void LoadPair32(FAddress Src, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair32(Src.Base, FTrustedImm32(Src.Offset), Dest1, Dest2);
	}

	void ZeroExtend16To32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movzwl_rr(Src, Dst);
	}

	void SignExtend16To32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movswl_rr(Src, Dst);
	}

	void Store32(RegisterID Src, FAddress Address)
	{
		Assembler.Movl_rm(Src, Address.Offset, Address.Base);
	}

	void Store32(RegisterID Src, FBaseIndex Address)
	{
		Assembler.Movl_rm(Src, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store32(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Movl_i32m(Imm.Value, Address.Offset, Address.Base);
	}

	void Store32(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Movl_i32m(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store8(FTrustedImm32 Imm, FAddress Address)
	{
		FTrustedImm32 Imm8(static_cast<int8>(Imm.Value));
		Assembler.Movb_i8m(Imm8.Value, Address.Offset, Address.Base);
	}

	void Store8(FTrustedImm32 Imm, FBaseIndex Address)
	{
		FTrustedImm32 Imm8(static_cast<int8>(Imm.Value));
		Assembler.Movb_i8m(Imm8.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void StorePair32(RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		StorePair32(Src1, Src2, Dst, FTrustedImm32(0));
	}

	void StorePair32(RegisterID Src1, RegisterID Src2, RegisterID Dst, FTrustedImm32 Offset)
	{
		Store32(Src1, FAddress(Dst, Offset.Value));
		Store32(Src2, FAddress(Dst, Offset.Value + 4));
	}

	void StorePair32(RegisterID Src1, RegisterID Src2, FAddress Dst)
	{
		StorePair32(Src1, Src2, Dst.Base, FTrustedImm32(Dst.Offset));
	}

	void Store8(RegisterID Src, FBaseIndex Address)
	{
		Assembler.Movb_rm(Src, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store8(RegisterID Src, FAddress Address)
	{
		Assembler.Movb_rm(Src, Address.Offset, Address.Base);
	}

	void Store16(RegisterID Src, FBaseIndex Address)
	{
		Assembler.Movw_rm(Src, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store16(RegisterID Src, FAddress Address)
	{
		Assembler.Movw_rm(Src, Address.Offset, Address.Base);
	}

	void Store16(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Movw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store16(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Movw_im(static_cast<int16>(Imm.Value), Address.Offset, Address.Base);
	}

	// Floating-Point Operation:
	//
	void MoveDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		if (Src == Dst)
			return;
		Assembler.Movaps_rr(Src, Dst);
	}

	void LoadDouble(FTrustedImmPtr Addr, FPRegisterID Dst)
	{
		Move(Addr, ScratchRegister());
		LoadDouble(FAddress(ScratchRegister()), Dst);
	}

	void LoadDouble(FAddress Address, FPRegisterID Dst)
	{
		Assembler.Movsd_mr(Address.Offset, Address.Base, Dst);
	}

	void LoadDouble(FBaseIndex Address, FPRegisterID Dst)
	{
		Assembler.Movsd_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void LoadFloat(FTrustedImmPtr Addr, FPRegisterID Dst)
	{
		Move(Addr, ScratchRegister());
		LoadFloat(FAddress(ScratchRegister()), Dst);
	}

	void LoadFloat(FAddress Address, FPRegisterID Dst)
	{
		Assembler.Movss_mr(Address.Offset, Address.Base, Dst);
	}

	void LoadFloat(FBaseIndex Address, FPRegisterID Dst)
	{
		Assembler.Movss_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void StoreDouble(FPRegisterID Src, FAddress Address)
	{
		Assembler.Movsd_rm(Src, Address.Offset, Address.Base);
	}

	void StoreDouble(FPRegisterID Src, FBaseIndex Address)
	{
		Assembler.Movsd_rm(Src, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void StoreDouble(FPRegisterID Src, FTrustedImmPtr Addr)
	{
		Move(Addr, ScratchRegister());
		StoreDouble(Src, FAddress(ScratchRegister()));
	}

	void StoreFloat(FPRegisterID Src, FAddress Address)
	{
		Assembler.Movss_rm(Src, Address.Offset, Address.Base);
	}

	void StoreFloat(FPRegisterID Src, FBaseIndex Address)
	{
		Assembler.Movss_rm(Src, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void ConvertDoubleToFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Cvtsd2ss_rr(Src, Dst);
	}

	void ConvertDoubleToFloat(FAddress Address, FPRegisterID Dst)
	{
		Assembler.Cvtsd2ss_mr(Address.Offset, Address.Base, Dst);
	}

	void ConvertFloatToDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Cvtss2sd_rr(Src, Dst);
	}

	void ConvertFloatToDouble(FAddress Address, FPRegisterID Dst)
	{
		Assembler.Cvtss2sd_mr(Address.Offset, Address.Base, Dst);
	}

	void AddDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		AddDouble(Src, Dst, Dst);
	}

	void AddDouble(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op1 == Dst)
			Assembler.Addsd_rr(Op2, Dst);
		else
		{
			MoveDouble(Op2, Dst);
			Assembler.Addsd_rr(Op1, Dst);
		}
	}

	void AddDouble(FAddress Src, FPRegisterID Dst)
	{
		AddDouble(Src, Dst, Dst);
	}

	void AddDouble(FAddress Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Addsd_mr(Op1.Offset, Op1.Base, Dst);
			return;
		}

		LoadDouble(Op1, Dst);
		AddDouble(Op2, Dst);
	}

	void AddDouble(FPRegisterID Op1, FAddress Op2, FPRegisterID Dst)
	{
		AddDouble(Op2, Op1, Dst);
	}

	void AddDouble(FBaseIndex Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Addsd_mr(Op1.Offset, Op1.Base, Op1.Index, Op1.Scale, Dst);
			return;
		}
		LoadDouble(Op1, Dst);
		AddDouble(Op2, Dst);
	}

	void AddFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		AddFloat(Src, Dst, Dst);
	}

	void AddFloat(FAddress Src, FPRegisterID Dst)
	{
		AddFloat(Src, Dst, Dst);
	}

	void AddFloat(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op1 == Dst)
			Assembler.Addss_rr(Op2, Dst);
		else
		{
			MoveDouble(Op2, Dst);
			Assembler.Addss_rr(Op1, Dst);
		}
	}

	void AddFloat(FAddress Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Addss_mr(Op1.Offset, Op1.Base, Dst);
			return;
		}

		LoadFloat(Op1, Dst);
		AddFloat(Op2, Dst);
	}

	void AddFloat(FPRegisterID Op1, FAddress Op2, FPRegisterID Dst)
	{
		AddFloat(Op2, Op1, Dst);
	}

	void AddFloat(FBaseIndex Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Addss_mr(Op1.Offset, Op1.Base, Op1.Index, Op1.Scale, Dst);
			return;
		}
		LoadFloat(Op1, Dst);
		AddFloat(Op2, Dst);
	}

	void DivDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		// Dst = Dst / Src
		// https://www.felixcloutier.com/x86/divsd
		// VEX.LIG.F2.0F.WIG 5E /R VDIVSD Xmm1, Xmm2, Xmm3/M64
		// B   NA   ModRM:Reg (W)   VEX.Vvvv (R)   ModRM:R/M (R)   NA
		Assembler.Divsd_rr(Src, Dst);
	}

	void DivDouble(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		// Dst = Op1 / Op2
		// B := A / B is Invalid.
		if (Op1 != Dst && Op2 == Dst)
		{
			MoveDouble(Op2, FpTempRegister);
			MoveDouble(Op1, Dst);
			DivDouble(FpTempRegister, Dst);
			return;
		}
		MoveDouble(Op1, Dst);
		DivDouble(Op2, Dst);
	}

	void DivDouble(FAddress Src, FPRegisterID Dst)
	{
		// Dst = Dst / Src
		Assembler.Divsd_mr(Src.Offset, Src.Base, Dst);
	}

	void DivFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Divss_rr(Src, Dst);
	}

	void DivFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Divss_mr(Src.Offset, Src.Base, Dst);
	}

	void DivFloat(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		// Dst = Op1 / Op2
		// B := A / B is Invalid.
		if (Op1 != Dst && Op2 == Dst)
		{
			MoveDouble(Op2, FpTempRegister);
			MoveDouble(Op1, Dst);
			DivFloat(FpTempRegister, Dst);
			return;
		}
		MoveDouble(Op1, Dst);
		DivFloat(Op2, Dst);
	}

	void SubDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		SubDouble(Dst, Src, Dst);
	}

	void SubDouble(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		// Dst = Op1 - Op2
		// B := A - B is Invalid.
		if (Op1 != Dst && Op2 == Dst)
		{
			MoveDouble(Op2, FpTempRegister);
			MoveDouble(Op1, Dst);
			Assembler.Subsd_rr(FpTempRegister, Dst);
			return;
		}
		MoveDouble(Op1, Dst);
		Assembler.Subsd_rr(Op2, Dst);
	}

	void SubDouble(FPRegisterID Op1, FAddress Op2, FPRegisterID Dst)
	{
		// Dst = Op1 - Op2
		MoveDouble(Op1, Dst);
		Assembler.Subsd_mr(Op2.Offset, Op2.Base, Dst);
	}

	void SubDouble(FPRegisterID Op1, FBaseIndex Op2, FPRegisterID Dst)
	{
		// Dst = Op1 - Op2
		MoveDouble(Op1, Dst);
		Assembler.Subsd_mr(Op2.Offset, Op2.Base, Op2.Index, Op2.Scale, Dst);
	}

	void SubDouble(FAddress Src, FPRegisterID Dst)
	{
		SubDouble(Dst, Src, Dst);
	}

	void SubFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		SubFloat(Dst, Src, Dst);
	}

	void SubFloat(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		// B := A - B is Invalid.
		if (Op1 != Dst && Op2 == Dst)
		{
			MoveDouble(Op2, FpTempRegister);
			MoveDouble(Op1, Dst);
			Assembler.Subss_rr(FpTempRegister, Dst);
			return;
		}
		MoveDouble(Op1, Dst);
		Assembler.Subss_rr(Op2, Dst);
	}

	void SubFloat(FPRegisterID Op1, FAddress Op2, FPRegisterID Dst)
	{
		MoveDouble(Op1, Dst);
		Assembler.Subss_mr(Op2.Offset, Op2.Base, Dst);
	}

	void SubFloat(FPRegisterID Op1, FBaseIndex Op2, FPRegisterID Dst)
	{
		MoveDouble(Op1, Dst);
		Assembler.Subss_mr(Op2.Offset, Op2.Base, Op2.Index, Op2.Scale, Dst);
	}

	void SubFloat(FAddress Src, FPRegisterID Dst)
	{
		SubFloat(Dst, Src, Dst);
	}

	void MulDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		MulDouble(Src, Dst, Dst);
	}

	void MulDouble(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op1 == Dst)
			Assembler.Mulsd_rr(Op2, Dst);
		else
		{
			MoveDouble(Op2, Dst);
			Assembler.Mulsd_rr(Op1, Dst);
		}
	}

	void MulDouble(FAddress Src, FPRegisterID Dst)
	{
		MulDouble(Src, Dst, Dst);
	}

	void MulDouble(FAddress Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Mulsd_mr(Op1.Offset, Op1.Base, Dst);
			return;
		}
		LoadDouble(Op1, Dst);
		MulDouble(Op2, Dst);
	}

	void MulDouble(FPRegisterID Op1, FAddress Op2, FPRegisterID Dst)
	{
		return MulDouble(Op2, Op1, Dst);
	}

	void MulDouble(FBaseIndex Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Mulsd_mr(Op1.Offset, Op1.Base, Op1.Index, Op1.Scale, Dst);
			return;
		}
		LoadDouble(Op1, Dst);
		MulDouble(Op2, Dst);
	}

	void MulFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		MulFloat(Src, Dst, Dst);
	}

	void MulFloat(FAddress Src, FPRegisterID Dst)
	{
		MulFloat(Src, Dst, Dst);
	}

	void MulFloat(FPRegisterID Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op1 == Dst)
			Assembler.Mulss_rr(Op2, Dst);
		else
		{
			MoveDouble(Op2, Dst);
			Assembler.Mulss_rr(Op1, Dst);
		}
	}

	void MulFloat(FAddress Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Mulss_mr(Op1.Offset, Op1.Base, Dst);
			return;
		}
		LoadFloat(Op1, Dst);
		MulFloat(Op2, Dst);
	}

	void MulFloat(FPRegisterID Op1, FAddress Op2, FPRegisterID Dst)
	{
		MulFloat(Op2, Op1, Dst);
	}

	void MulFloat(FBaseIndex Op1, FPRegisterID Op2, FPRegisterID Dst)
	{
		if (Op2 == Dst)
		{
			Assembler.Mulss_mr(Op1.Offset, Op1.Base, Op1.Index, Op1.Scale, Dst);
			return;
		}
		LoadFloat(Op1, Dst);
		MulFloat(Op2, Dst);
	}

	void AndDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		// ANDPS is defined on 128bits and is Shorter than ANDPD.
		Assembler.Andps_rr(Src, Dst);
	}

	void AndDouble(FPRegisterID Src1, FPRegisterID Src2, FPRegisterID Dst)
	{
		if (Src1 == Dst)
			AndDouble(Src2, Dst);
		else
		{
			MoveDouble(Src2, Dst);
			AndDouble(Src1, Dst);
		}
	}

	void AndFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Andps_rr(Src, Dst);
	}

	void AndFloat(FPRegisterID Src1, FPRegisterID Src2, FPRegisterID Dst)
	{
		if (Src1 == Dst)
			AndFloat(Src2, Dst);
		else
		{
			MoveDouble(Src2, Dst);
			AndFloat(Src1, Dst);
		}
	}

	void OrDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Orps_rr(Src, Dst);
	}

	void OrDouble(FPRegisterID Src1, FPRegisterID Src2, FPRegisterID Dst)
	{
		if (Src1 == Dst)
			OrDouble(Src2, Dst);
		else
		{
			MoveDouble(Src2, Dst);
			OrDouble(Src1, Dst);
		}
	}

	void OrFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Orps_rr(Src, Dst);
	}

	void OrFloat(FPRegisterID Src1, FPRegisterID Src2, FPRegisterID Dst)
	{
		if (Src1 == Dst)
			OrFloat(Src2, Dst);
		else
		{
			MoveDouble(Src2, Dst);
			OrFloat(Src1, Dst);
		}
	}

	void XorDouble(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Xorps_rr(Src, Dst);
	}

	void XorDouble(FPRegisterID Src1, FPRegisterID Src2, FPRegisterID Dst)
	{
		if (Src1 == Dst)
			XorDouble(Src2, Dst);
		else
		{
			MoveDouble(Src2, Dst);
			XorDouble(Src1, Dst);
		}
	}

	void XorFloat(FPRegisterID Src, FPRegisterID Dst)
	{
		Assembler.Xorps_rr(Src, Dst);
	}

	void XorFloat(FPRegisterID Src1, FPRegisterID Src2, FPRegisterID Dst)
	{
		if (Src1 == Dst)
			XorFloat(Src2, Dst);
		else
		{
			MoveDouble(Src2, Dst);
			XorFloat(Src1, Dst);
		}
	}

	void ConvertInt32ToDouble(RegisterID Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2sd_rr(Src, Dst);
	}

	void ConvertInt32ToDouble(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2sd_mr(Src.Offset, Src.Base, Dst);
	}

	void ConvertInt32ToFloat(RegisterID Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2ss_rr(Src, Dst);
	}

	void ConvertInt32ToFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2ss_mr(Src.Offset, Src.Base, Dst);
	}

	void ConvertUInt32ToDouble(RegisterID Src, FPRegisterID Dst)
	{
		ZeroExtend32ToWord(Src, ScratchRegister());
		ConvertInt64ToDouble(ScratchRegister(), Dst);
	}

	void ConvertUInt32ToFloat(RegisterID Src, FPRegisterID Dst)
	{
		ZeroExtend32ToWord(Src, ScratchRegister());
		ConvertInt64ToFloat(ScratchRegister(), Dst);
	}

	FJump BranchDouble(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right)
	{
		if (Cond & DoubleConditionBitInvert)
		{
			Assembler.Ucomisd_rr(Left, Right);
		}
		else
		{
			Assembler.Ucomisd_rr(Right, Left);
		}
		return JumpAfterFloatingPointCompare(Cond, Left, Right);
	}

	FJump BranchFloat(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right)
	{
		if (Cond & DoubleConditionBitInvert)
		{
			Assembler.Ucomiss_rr(Left, Right);
		}
		else
		{
			Assembler.Ucomiss_rr(Right, Left);
		}
		return JumpAfterFloatingPointCompare(Cond, Left, Right);
	}

	void CompareDouble(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID Dst)
	{
		FloatingPointCompare(Cond, Left, Right, Dst, [this](FPRegisterID Arg1, FPRegisterID Arg2) {
			Assembler.Ucomisd_rr(Arg1, Arg2);
		});
	}

	void CompareFloat(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID Dst)
	{
		FloatingPointCompare(Cond, Left, Right, Dst, [this](FPRegisterID Arg1, FPRegisterID Arg2) {
			Assembler.Ucomiss_rr(Arg1, Arg2);
		});
	}

	// Truncates 'Src' to an Integer, and Places the Resulting 'Dst'.
	// If the result is not Representable as A 32 bit value, Branch.
	// May also branch for some values that are Representable in 32 bits
	// (Specifically, in this case, INT_MIN).
	enum EBranchTruncateType
	{
		BranchIfTruncateFailed,
		BranchIfTruncateSuccessful
	};
	FJump BranchTruncateDoubleToInt32(FPRegisterID Src, RegisterID Dst, EBranchTruncateType BranchType = BranchIfTruncateFailed)
	{
		Assembler.Cvttsd2si_rr(Src, Dst);
		return Branch32(BranchType ? NotEqual : Equal, Dst, FTrustedImm32(0x80000000));
	}

	void TruncateDoubleToInt32(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Cvttsd2si_rr(Src, Dst);
	}

	void TruncateFloatToInt32(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Cvttss2si_rr(Src, Dst);
	}

	// Convert 'Src' to an Integer, and Places the Resulting 'Dst'.
	// If the result is not Representable as A 32 bit value, Branch.
	// May also branch for some values that are Representable in 32 bits
	// (Specifically, in this case, 0).
	void BranchConvertDoubleToInt32(FPRegisterID Src, RegisterID Dst, FJumpList& FailureCases, FPRegisterID FpTemp, bool NegZeroCheck = true)
	{
		Assembler.Cvttsd2si_rr(Src, Dst);

		// If the result is zero, it might have been -0.0, and the double Comparison Won'T catch this!
		if (NegZeroCheck)
		{
			FJump ValueIsNonZero = BranchTest32(NonZero, Dst);
			Assembler.Movmskpd_rr(Src, ScratchRegister());
			FailureCases.Append(BranchTest32(NonZero, ScratchRegister(), FTrustedImm32(1)));
			ValueIsNonZero.Link(this);
		}

		// Convert the Integer result Back to float & Compare to the Original value - if not equal or unordered (NaN) then Jump.
		ConvertInt32ToDouble(Dst, FpTemp);
		Assembler.Ucomisd_rr(FpTemp, Src);
		FailureCases.Append(Assembler.Jp());
		FailureCases.Append(Assembler.Jne());
	}

	void MoveZeroToDouble(FPRegisterID Reg)
	{
		Assembler.Xorps_rr(Reg, Reg);
	}

	void MoveZeroToFloat(FPRegisterID Reg)
	{
		Assembler.Xorps_rr(Reg, Reg);
	}

	FJump BranchDoubleNonZero(FPRegisterID Reg, FPRegisterID Scratch)
	{
		Assembler.Xorpd_rr(Scratch, Scratch);
		return BranchDouble(DoubleNotEqualAndOrdered, Reg, Scratch);
	}

	FJump BranchDoubleZeroOrNaN(FPRegisterID Reg, FPRegisterID Scratch)
	{
		Assembler.Xorpd_rr(Scratch, Scratch);
		return BranchDouble(DoubleEqualOrUnordered, Reg, Scratch);
	}

	void MoveFloatTo32(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Movd_rr(Src, Dst);
	}

	// Stack Manipulation Operations:
	//
	// The ABI is Assumed to Provide A stack Abstraction to memory,
	// Containing Machine word Sized Units of Data.  Push and Pop
	// Operations add and Remove A Single register Sized Unit of Data
	// To or from the Stack.  Peek and Poke operations Read or Write
	// Values on the stack, without Moving the Current stack Position.

	void Pop(RegisterID Dst)
	{
		Assembler.Pop_r(Dst);
	}

	void Push(RegisterID Src)
	{
		Assembler.Push_r(Src);
	}

	void Push(FAddress Address)
	{
		Assembler.Push_m(Address.Offset, Address.Base);
	}

	void Push(FTrustedImm32 Imm)
	{
		Assembler.Push_i32(Imm.Value);
	}

	void PopPair(RegisterID Dest1, RegisterID Dest2)
	{
		Pop(Dest2);
		Pop(Dest1);
	}

	void PushPair(RegisterID Src1, RegisterID Src2)
	{
		Push(Src1);
		Push(Src2);
	}

	// Register Move Operations:
	//
	// Move values in Registers.

	void Move(FTrustedImm32 Imm, RegisterID Dst)
	{
		// Note: On 64-Bit the FTrustedImm32 value is zero Extended into the register, it
		// May be Useful to have A Separate Version that sign Extends the Value?
		if (!Imm.Value)
			Assembler.Xorl_rr(Dst, Dst);
		else
			Assembler.Movl_i32r(Imm.Value, Dst);
	}

	void Move(RegisterID Src, RegisterID Dst)
	{
		// Note: On 64-Bit this is is A Full register Move; Perhaps it would be
		// Useful to have Separate Move32 & MovePtr, with Move32 zero Extending?
		if (Src != Dst)
			Assembler.Movq_rr(Src, Dst);
	}

	void Move(FTrustedImmPtr Imm, RegisterID Dst)
	{
		Move(FTrustedImm64(Imm.AsIntptr()), Dst);
	}

	void Move(FTrustedImm64 Imm, RegisterID Dst)
	{
		int64 Value = Imm.Value;
		if (!Value)
			Assembler.Xorl_rr(Dst, Dst);
		else if (IsRepresentableAs<uint32>(Value))
			Assembler.Movl_i32r(static_cast<int32>(Value), Dst);
		else if (IsRepresentableAs<int32>(Value))
			Assembler.Mov_i32r(static_cast<int32>(Value), Dst);
		else
			Assembler.Movq_i64r(Value, Dst);
	}

	void MoveConditionallyDouble(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID Src, RegisterID Dst)
	{
		if (Cond & DoubleConditionBitInvert)
		{
			Assembler.Ucomisd_rr(Left, Right);
		}
		else
		{
			Assembler.Ucomisd_rr(Right, Left);
		}
		MoveConditionallyAfterFloatingPointCompare(Cond, Left, Right, Src, Dst);
	}

	void MoveConditionallyDouble(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		RegisterID Src;
		if (ElseCase == Dst)
			Src = ThenCase;
		else
		{
			Cond = Invert(Cond);
			Src = ElseCase;
		}

		if (Cond & DoubleConditionBitInvert)
		{
			Assembler.Ucomisd_rr(Left, Right);
		}
		else
		{
			Assembler.Ucomisd_rr(Right, Left);
		}
		MoveConditionallyAfterFloatingPointCompare(Cond, Left, Right, Src, Dst);
	}

	void MoveConditionallyFloat(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID Src, RegisterID Dst)
	{
		if (Cond & DoubleConditionBitInvert)
		{
			Assembler.Ucomiss_rr(Left, Right);
		}
		else
		{
			Assembler.Ucomiss_rr(Right, Left);
		}
		MoveConditionallyAfterFloatingPointCompare(Cond, Left, Right, Src, Dst);
	}

	void MoveConditionallyFloat(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		RegisterID Src;
		if (ElseCase == Dst)
			Src = ThenCase;
		else
		{
			Cond = Invert(Cond);
			Src = ElseCase;
		}

		if (Cond & DoubleConditionBitInvert)
		{
			Assembler.Ucomiss_rr(Left, Right);
		}
		else
		{
			Assembler.Ucomiss_rr(Right, Left);
		}
		MoveConditionallyAfterFloatingPointCompare(Cond, Left, Right, Src, Dst);
	}

	void Swap(RegisterID Reg1, RegisterID Reg2)
	{
		if (Reg1 != Reg2)
			Assembler.Xchgq_rr(Reg1, Reg2);
	}

	void SignExtend32To64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!Imm.Value)
			Assembler.Xorq_rr(Dst, Dst);
		else
			Assembler.Mov_i32r(Imm.Value, Dst);
	}

	void SignExtend32To64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movsxdq_rr(Src, Dst);
	}

	void SignExtend32ToPtr(RegisterID Src, RegisterID Dst)
	{
		SignExtend32To64(Src, Dst);
	}

	void SignExtend32ToPtr(FTrustedImm32 Imm, RegisterID Dst)
	{
		SignExtend32To64(Imm, Dst);
	}

	void ZeroExtend32ToWord(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movl_rr(Src, Dst);
	}

	void ZeroExtend32ToWord(FTrustedImm32 Src, RegisterID Dst)
	{
		Assembler.Movl_i32r(Src.Value, Dst);
	}

	void Swap32(RegisterID Src, RegisterID Dst)
	{
		Assembler.Xchgl_rr(Src, Dst);
	}

	void Swap32(RegisterID Src, FAddress Dst)
	{
		Assembler.Xchgl_rm(Src, Dst.Offset, Dst.Base);
	}

	void MoveConditionally32(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID Src, RegisterID Dst)
	{
		Assembler.Cmpl_rr(Right, Left);
		Cmov(X86Condition(Cond), Src, Dst);
	}

	void MoveConditionally32(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		Assembler.Cmpl_rr(Right, Left);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionally32(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
			{
				MoveConditionallyTest32(*TestCondition, Left, Left, ThenCase, ElseCase, Dst);
				return;
			}
		}

		Assembler.Cmpl_ir(Right.Value, Left);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionally32(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right, FTrustedImm32 ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
			{
				MoveConditionallyTest32(*TestCondition, Left, Left, ThenCase, ElseCase, Dst);
				return;
			}
		}

		Assembler.Cmpl_ir(Right.Value, Left);

		if (ElseCase == Dst)
		{
			MovePreservingFlags(ThenCase, ScratchRegister());
			Cmov(X86Condition(Cond), ScratchRegister(), Dst);
		}
		else
		{
			MovePreservingFlags(ThenCase, Dst);
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
		}
	}

	void MoveConditionallyTest32(EResultCondition Cond, RegisterID TestReg, RegisterID Mask, RegisterID Src, RegisterID Dst)
	{
		Assembler.Testl_rr(TestReg, Mask);
		Cmov(X86Condition(Cond), Src, Dst);
	}

	void MoveConditionallyTest32(EResultCondition Cond, RegisterID Left, RegisterID Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		checkSlow(IsInvertible(Cond));
		checkSlow(Cond != Overflow);

		Assembler.Testl_rr(Right, Left);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionallyTest32(EResultCondition Cond, RegisterID Left, RegisterID Right, FTrustedImm32 ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		checkSlow(IsInvertible(Cond));
		checkSlow(Cond != Overflow);

		Assembler.Testl_rr(Right, Left);

		if (ElseCase == Dst)
		{
			MovePreservingFlags(ThenCase, ScratchRegister());
			Cmov(X86Condition(Cond), ScratchRegister(), Dst);
		}
		else
		{
			MovePreservingFlags(ThenCase, Dst);
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
		}
	}

	void MoveConditionallyTest32(EResultCondition Cond, RegisterID TestReg, FTrustedImm32 Mask, RegisterID Src, RegisterID Dst)
	{
		Test32(Cond, TestReg, Mask);
		Cmov(X86Condition(Cond), Src, Dst);
	}

	void MoveConditionallyTest32(EResultCondition Cond, RegisterID TestReg, FTrustedImm32 Mask, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		checkSlow(IsInvertible(Cond));
		checkSlow(Cond != Overflow);

		Test32(Cond, TestReg, Mask);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionallyTest32(EResultCondition Cond, RegisterID TestReg, FTrustedImm32 Mask, FTrustedImm32 ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		checkSlow(IsInvertible(Cond));
		checkSlow(Cond != Overflow);

		Test32(Cond, TestReg, Mask);

		if (ElseCase == Dst)
		{
			MovePreservingFlags(ThenCase, ScratchRegister());
			Cmov(X86Condition(Cond), ScratchRegister(), Dst);
		}
		else
		{
			MovePreservingFlags(ThenCase, Dst);
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
		}
	}

	template <typename LeftType, typename RightType>
	void MoveDoubleConditionally32(ERelationalCondition Cond, LeftType Left, RightType Right, FPRegisterID ThenCase, FPRegisterID ElseCase, FPRegisterID Dst)
	{
		static_assert(!std::same_as<LeftType, FPRegisterID> && !std::same_as<RightType, FPRegisterID>, "One Of The Tested Argument Could Be Aliased On Dst. Use MoveDoubleConditionallyDouble().");

		if (ThenCase != Dst && ElseCase != Dst)
		{
			MoveDouble(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
		{
			FJump FalseCase = Branch32(Invert(Cond), Left, Right);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
		else
		{
			FJump TrueCase = Branch32(Cond, Left, Right);
			MoveDouble(ElseCase, Dst);
			TrueCase.Link(this);
		}
	}

	template <typename TestType, typename MaskType>
	void MoveDoubleConditionallyTest32(EResultCondition Cond, TestType Test, MaskType Mask, FPRegisterID ThenCase, FPRegisterID ElseCase, FPRegisterID Dst)
	{
		static_assert(!std::same_as<TestType, FPRegisterID> && !std::same_as<MaskType, FPRegisterID>, "One Of The Tested Argument Could Be Aliased On Dst. Use MoveDoubleConditionallyDouble().");

		if (ElseCase == Dst && IsInvertible(Cond))
		{
			FJump FalseCase = BranchTest32(Invert(Cond), Test, Mask);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
		else if (ThenCase == Dst)
		{
			FJump TrueCase = BranchTest32(Cond, Test, Mask);
			MoveDouble(ElseCase, Dst);
			TrueCase.Link(this);
		}

		FJump TrueCase = BranchTest32(Cond, Test, Mask);
		MoveDouble(ElseCase, Dst);
		FJump FalseCase = Jump();
		TrueCase.Link(this);
		MoveDouble(ThenCase, Dst);
		FalseCase.Link(this);
	}

	void MoveDoubleConditionallyDouble(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, FPRegisterID ThenCase, FPRegisterID ElseCase, FPRegisterID Dst)
	{
		if (ElseCase == Dst)
		{
			FJump FalseCase = BranchDouble(Invert(Cond), Left, Right);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
		else if (ThenCase == Dst)
		{
			FJump TrueCase = BranchDouble(Cond, Left, Right);
			MoveDouble(ElseCase, Dst);
			TrueCase.Link(this);
		}
		else
		{
			FJump TrueCase = BranchDouble(Cond, Left, Right);
			MoveDouble(ElseCase, Dst);
			FJump FalseCase = Jump();
			TrueCase.Link(this);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
	}

	void MoveDoubleConditionallyFloat(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, FPRegisterID ThenCase, FPRegisterID ElseCase, FPRegisterID Dst)
	{
		if (ElseCase == Dst)
		{
			FJump FalseCase = BranchFloat(Invert(Cond), Left, Right);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
		else if (ThenCase == Dst)
		{
			FJump TrueCase = BranchFloat(Cond, Left, Right);
			MoveDouble(ElseCase, Dst);
			TrueCase.Link(this);
		}
		else
		{
			FJump TrueCase = BranchFloat(Cond, Left, Right);
			MoveDouble(ElseCase, Dst);
			FJump FalseCase = Jump();
			TrueCase.Link(this);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
	}

	// Forwards / External Control Flow Operations:
	//
	// This set of FJump and Conditional branch operations return A jump
	// Object which may Linked at A Later Point, allow Forwards jump,
	// Or jumps that will require External Linkage (after the code has been
	// Relocated).
	//
	// For branches, signed <, >, <= and >= are Denoted as L, G, Le, and Ge
	// Respecitvely, for unsigned Comparisons the Names B, A, be, and Ae are
	// Used (Representing the Names 'below' and 'Above').
	//
	// Operands to the Comparision are provided in the Expected order, E.G.
	// Jle32(Reg1, FTrustedImm32(5)) will branch if the value Held in Reg1, when
	// Treated as A signed 32bit value, is Less than or equal to 5.
	//
	// Jz and Jnz Test whether the first operand is equal to zero, and take
	// An Optional second operand of A Mask under which to Perform the Test.

public:
	FJump Branch8(ERelationalCondition Cond, FAddress Left, FTrustedImm32 Right)
	{
		FTrustedImm32 Right8(static_cast<int8>(Right.Value));
		Assembler.Cmpb_im(Right8.Value, Left.Offset, Left.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch16(ERelationalCondition Cond, FAddress Left, FTrustedImm32 Right)
	{
		FTrustedImm32 Right16(static_cast<int16>(Right.Value));
		Assembler.Cmpw_im(Right16.Value, Left.Offset, Left.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch32(ERelationalCondition Cond, RegisterID Left, RegisterID Right)
	{
		Assembler.Cmpl_rr(Right, Left);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch32(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
				return BranchTest32(*TestCondition, Left, Left);
		}

		Assembler.Cmpl_ir(Right.Value, Left);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch32(ERelationalCondition Cond, RegisterID Left, FAddress Right)
	{
		Assembler.Cmpl_mr(Right.Offset, Right.Base, Left);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch32(ERelationalCondition Cond, FAddress Left, RegisterID Right)
	{
		Assembler.Cmpl_rm(Right, Left.Offset, Left.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch32(ERelationalCondition Cond, FAddress Left, FTrustedImm32 Right)
	{
		Assembler.Cmpl_im(Right.Value, Left.Offset, Left.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch32(ERelationalCondition Cond, FBaseIndex Left, FTrustedImm32 Right)
	{
		Assembler.Cmpl_im(Right.Value, Left.Offset, Left.Base, Left.Index, Left.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest32(EResultCondition Cond, RegisterID Reg, RegisterID Mask)
	{
		Assembler.Testl_rr(Reg, Mask);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTestBit32(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Bit)
	{
		Assembler.Bt_ir(static_cast<unsigned>(Bit.Value) % 32, Reg);
		if (Cond == NonZero)
			return FJump(Assembler.Jb());
		if (Cond == Zero)
			return FJump(Assembler.Jae());
		checkNoEntry();
		return FJump();
	}

	FJump BranchTestBit32(EResultCondition Cond, FAddress TestValue, FTrustedImm32 Bit)
	{
		Assembler.Bt_im(static_cast<unsigned>(Bit.Value) % 32, TestValue.Offset, TestValue.Base);
		if (Cond == NonZero)
			return FJump(Assembler.Jb());
		if (Cond == Zero)
			return FJump(Assembler.Jae());
		checkNoEntry();
		return FJump();
	}

	FJump BranchTestBit32(EResultCondition Cond, RegisterID Reg, RegisterID Bit)
	{
		Assembler.Bt_ir(Bit, Reg);
		if (Cond == NonZero)
			return FJump(Assembler.Jb());
		if (Cond == Zero)
			return FJump(Assembler.Jae());
		checkNoEntry();
		return FJump();
	}

	void Test32(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		int32 ByteMask = ByteMaskForTest32(Cond);
		if (Mask.Value == -1)
		{
			Assembler.Testl_rr(Reg, Reg);
			return;
		}
		// Using RSP and greater as a byte register without REX yields ah/ch/dh/bh.
		if (!(Mask.Value & ~ByteMask) && Reg < X86Registers::RSP)
		{
			if (Mask.Value == 0xff)
				Assembler.Testb_rr(Reg, Reg);
			else
				Assembler.Testb_i8r(Mask.Value, Reg);
			return;
		}
		Assembler.Testl_i32r(Mask.Value, Reg);
	}

	FJump Branch(EResultCondition Cond)
	{
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest32(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		Test32(Cond, Reg, Mask);
		return Branch(Cond);
	}

	FJump BranchTest32(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		GenerateTest32(Cond, Address, Mask);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest32(EResultCondition Cond, FBaseIndex Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		if (Mask.Value == -1)
			Assembler.Cmpl_im(0, Address.Offset, Address.Base, Address.Index, Address.Scale);
		else
			Assembler.Testl_i32m(Mask.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest32(EResultCondition Cond, FAbsoluteAddress Addr, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		return BranchTest32(Cond, FAddress(ScratchRegister()), Mask);
	}

	FJump BranchTest8(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask8(static_cast<int8>(Mask.Value));
		if (Mask8.Value == -1)
			Assembler.Cmpb_im(0, Address.Offset, Address.Base);
		else
			Assembler.Testb_im(Mask8.Value, Address.Offset, Address.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest8(EResultCondition Cond, FBaseIndex Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask8(static_cast<int8>(Mask.Value));
		if (Mask8.Value == -1)
			Assembler.Cmpb_im(0, Address.Offset, Address.Base, Address.Index, Address.Scale);
		else
			Assembler.Testb_im(Mask8.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest16(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask16(static_cast<int16>(Mask.Value));
		if (Mask16.Value == -1)
			Assembler.Cmpw_im(0, Address.Offset, Address.Base);
		else
			Assembler.Testw_im(Mask16.Value, Address.Offset, Address.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest16(EResultCondition Cond, FBaseIndex Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask16(static_cast<int16>(Mask.Value));
		if (Mask16.Value == -1)
			Assembler.Cmpw_im(0, Address.Offset, Address.Base, Address.Index, Address.Scale);
		else
			Assembler.Testw_im(Mask16.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch8(ERelationalCondition Cond, FBaseIndex Left, FTrustedImm32 Right)
	{
		FTrustedImm32 Right8(static_cast<int8>(Right.Value));
		Assembler.Cmpb_im(Right8.Value, Left.Offset, Left.Base, Left.Index, Left.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch16(ERelationalCondition Cond, FBaseIndex Left, FTrustedImm32 Right)
	{
		FTrustedImm32 Right16(static_cast<int16>(Right.Value));
		Assembler.Cmpw_im(Right16.Value, Left.Offset, Left.Base, Left.Index, Left.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	class FJump Jump()
	{
		return FJump(Assembler.Jmp());
	}

	void FarJump(RegisterID Target)
	{
		Assembler.Jmp_r(Target);
	}

	void FarJump(FTrustedImmPtr Target)
	{
		Move(Target, ScratchRegister());
		Assembler.Jmp_r(ScratchRegister());
	}

	// FAddress is A memory Location containing the FAddress to FJump to
	void FarJump(FAddress Address)
	{
		Assembler.Jmp_m(Address.Offset, Address.Base);
	}

	// FAddress is A memory Location containing the FAddress to FJump to
	void FarJump(FBaseIndex Address)
	{
		Assembler.Jmp_m(Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	// Arithmetic Control Flow Operations:
	//
	// This set of Conditional branch operations branch Based
	// On the result of an Arithmetic Operation.  The operation
	// Is Performed as Normal, Storing the Result.
	//
	// * Jz operations branch if the result is Zero.
	// * Jo operations branch if the (signed) Arithmetic
	//   Operation Caused an Overflow to Occur.

	FJump BranchAdd32(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Add32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd32(EResultCondition Cond, FTrustedImm32 Imm, RegisterID Dst)
	{
		Assembler.Addl_ir(Imm.Value, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd32(EResultCondition Cond, FTrustedImm32 Src, FAddress Dst)
	{
		Add32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd32(EResultCondition Cond, RegisterID Src, FAddress Dst)
	{
		Add32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd32(EResultCondition Cond, FAddress Src, RegisterID Dst)
	{
		Add32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd32(EResultCondition Cond, RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		if (Src1 == Dst)
			return BranchAdd32(Cond, Src2, Dst);
		Move32IfNeeded(Src2, Dst);
		return BranchAdd32(Cond, Src1, Dst);
	}

	FJump BranchAdd32(EResultCondition Cond, FAddress Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op2 == Dst)
			return BranchAdd32(Cond, Op1, Dst);
		if (Op1.Base == Dst)
		{
			Load32(Op1, Dst);
			return BranchAdd32(Cond, Op2, Dst);
		}
		ZeroExtend32ToWord(Op2, Dst);
		return BranchAdd32(Cond, Op1, Dst);
	}

	FJump BranchAdd32(EResultCondition Cond, RegisterID Src1, FAddress Src2, RegisterID Dst)
	{
		return BranchAdd32(Cond, Src2, Src1, Dst);
	}

	FJump BranchAdd32(EResultCondition Cond, RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Move32IfNeeded(Src, Dst);
		return BranchAdd32(Cond, Imm, Dst);
	}

	FJump BranchMul32(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Mul32(Src, Dst);
		if (Cond != Overflow)
			Assembler.Testl_rr(Dst, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchMul32(EResultCondition Cond, FAddress Src, RegisterID Dst)
	{
		Mul32(Src, Dst);
		if (Cond != Overflow)
			Assembler.Testl_rr(Dst, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchMul32(EResultCondition Cond, RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Mul32(Imm, Src, Dst);
		if (Cond != Overflow)
			Assembler.Testl_rr(Dst, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchMul32(EResultCondition Cond, RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		if (Src1 == Dst)
			return BranchMul32(Cond, Src2, Dst);
		Move32IfNeeded(Src2, Dst);
		return BranchMul32(Cond, Src1, Dst);
	}

	FJump BranchSub32(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Sub32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub32(EResultCondition Cond, FTrustedImm32 Imm, RegisterID Dst)
	{
		Assembler.Subl_ir(Imm.Value, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub32(EResultCondition Cond, FTrustedImm32 Imm, FAddress Dst)
	{
		Sub32(Imm, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub32(EResultCondition Cond, RegisterID Src, FAddress Dst)
	{
		Sub32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub32(EResultCondition Cond, FAddress Src, RegisterID Dst)
	{
		Sub32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub32(EResultCondition Cond, RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		// B := A - B is Invalid.
		checkSlow(Src1 == Dst || Src2 != Dst);

		Move32IfNeeded(Src1, Dst);
		return BranchSub32(Cond, Src2, Dst);
	}

	FJump BranchSub32(EResultCondition Cond, RegisterID Src1, FTrustedImm32 Src2, RegisterID Dst)
	{
		Move32IfNeeded(Src1, Dst);
		return BranchSub32(Cond, Src2, Dst);
	}

	FJump BranchNeg32(EResultCondition Cond, RegisterID SrcDest)
	{
		Neg32(SrcDest);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchOr32(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Or32(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	// Miscellaneous Operations:

	void Breakpoint()
	{
		Assembler.Int3();
	}

	static bool IsBreakpoint(void* Address) { return FX86Assembler::IsInt3(Address); }

	FCall NearTailCall()
	{
		return FCall(Assembler.Jmp(), FCall::LinkableNearTail);
	}

	FCall NearCall()
	{
		return FCall(Assembler.Call(), FCall::LinkableNear);
	}

	FCall Call(RegisterID Target)
	{
		return FCall(Assembler.Call(Target), FCall::None);
	}

	void Call(FAddress Address)
	{
		Assembler.Call_m(Address.Offset, Address.Base);
	}

	void Ret()
	{
		Assembler.Ret();
	}

	void Compare8(ERelationalCondition Cond, FAddress Left, FTrustedImm32 Right, RegisterID Dst)
	{
		FTrustedImm32 Right8(static_cast<int8>(Right.Value));
		Assembler.Cmpb_im(Right8.Value, Left.Offset, Left.Base);
		Set32(X86Condition(Cond), Dst);
	}

	void Compare32(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		Assembler.Cmpl_rr(Right, Left);
		Set32(X86Condition(Cond), Dst);
	}

	void Compare32(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right, RegisterID Dst)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
			{
				Test32(*TestCondition, Left, Left, Dst);
				return;
			}
		}

		Assembler.Cmpl_ir(Right.Value, Left);
		Set32(X86Condition(Cond), Dst);
	}

	// FIXME:
	// The Mask should be Optional... Perhaps the argument order should be
	// Dst-Src, operations always have A Dst? ... Possibly not true, Considering
	// asm Ops Like Test, or Pseudo Ops Like Pop().

	void Test8(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask, RegisterID Dst)
	{
		FTrustedImm32 Mask8(static_cast<int8>(Mask.Value));
		if (Mask8.Value == -1)
			Assembler.Cmpb_im(0, Address.Offset, Address.Base);
		else
			Assembler.Testb_im(Mask8.Value, Address.Offset, Address.Base);
		Set32(X86Condition(Cond), Dst);
	}

	void Test32(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask, RegisterID Dst)
	{
		GenerateTest32(Cond, Address, Mask);
		Set32(X86Condition(Cond), Dst);
	}

	void Test32(EResultCondition Cond, RegisterID Reg, RegisterID Mask, RegisterID Dst)
	{
		Assembler.Testl_rr(Reg, Mask);
		Set32(X86Condition(Cond), Dst);
	}

	void Test32(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask, RegisterID Dst)
	{
		Test32(Cond, Reg, Mask);
		Set32(X86Condition(Cond), Dst);
	}

	void SetCarry(RegisterID Dst)
	{
		Set32(FX86Assembler::ConditionC, Dst);
	}

	// Invert A Relational Condition, E.G. == Becomes !=, < Becomes >=, Etc.
	static ERelationalCondition Invert(ERelationalCondition Cond)
	{
		return static_cast<ERelationalCondition>(Cond ^ 1);
	}

	static EDoubleCondition Invert(EDoubleCondition Cond)
	{
		switch (Cond)
		{
			case DoubleEqualAndOrdered:
				return DoubleNotEqualOrUnordered;
			case DoubleNotEqualAndOrdered:
				return DoubleEqualOrUnordered;
			case DoubleGreaterThanAndOrdered:
				return DoubleLessThanOrEqualOrUnordered;
			case DoubleGreaterThanOrEqualAndOrdered:
				return DoubleLessThanOrUnordered;
			case DoubleLessThanAndOrdered:
				return DoubleGreaterThanOrEqualOrUnordered;
			case DoubleLessThanOrEqualAndOrdered:
				return DoubleGreaterThanOrUnordered;
			case DoubleEqualOrUnordered:
				return DoubleNotEqualAndOrdered;
			case DoubleNotEqualOrUnordered:
				return DoubleEqualAndOrdered;
			case DoubleGreaterThanOrUnordered:
				return DoubleLessThanOrEqualAndOrdered;
			case DoubleGreaterThanOrEqualOrUnordered:
				return DoubleLessThanAndOrdered;
			case DoubleLessThanOrUnordered:
				return DoubleGreaterThanOrEqualAndOrdered;
			case DoubleLessThanOrEqualOrUnordered:
				return DoubleGreaterThanAndOrdered;
		}
		checkNoEntry();
		return DoubleEqualAndOrdered; // Make Compiler Happy
	}

	static bool IsInvertible(EResultCondition Cond)
	{
		switch (Cond)
		{
			case Zero:
			case NonZero:
			case Signed:
			case PositiveOrZero:
				return true;
			case Carry:
			case Overflow:
				return false;
		}
		return false;
	}

	static EResultCondition Invert(EResultCondition Cond)
	{
		switch (Cond)
		{
			case Zero:
				return NonZero;
			case NonZero:
				return Zero;
			case Signed:
				return PositiveOrZero;
			case PositiveOrZero:
				return Signed;
			case Carry:
			case Overflow:
				checkNoEntry();
				return Zero;
		}
		checkNoEntry();
		return Zero;
	}

	static TOptional<EResultCondition> CommuteCompareToZeroIntoTest(ERelationalCondition Cond)
	{
		switch (Cond)
		{
			case Equal:
				return Zero;
			case NotEqual:
				return NonZero;
			case LessThan:
				return Signed;
			case GreaterThanOrEqual:
				return PositiveOrZero;
			case Above:
				return NonZero;
			case BelowOrEqual:
				return Zero;
			case AboveOrEqual:
			case Below:
			case GreaterThan:
			case LessThanOrEqual:
				return {};
		}
		return {};
	}

	void Nop()
	{
		Assembler.Nop();
	}

	void Xchg8(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgb_rm(Reg, Address.Offset, Address.Base);
	}

	void Xchg8(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgb_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Xchg16(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgw_rm(Reg, Address.Offset, Address.Base);
	}

	void Xchg16(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgw_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Xchg32(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgl_rm(Reg, Address.Offset, Address.Base);
	}

	void Xchg32(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgl_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	// We take MemoryFence to mean Acqrel. This has Acqrel Semantics on X86.
	void MemoryFence()
	{
		// Lock; Orl $0, (%Rsp)
		Assembler.Lock();
		Assembler.Orl_im(0, 0, X86Registers::RSP);
	}

	FORCEINLINE RegisterID CheckAliasOfEAX(RegisterID ExpectedAndResult, RegisterID NewValue)
	{
		if (NewValue == ExpectedAndResult)
			return X86Registers::RAX;
		if (NewValue != X86Registers::RAX || ExpectedAndResult == X86Registers::RAX)
			return NewValue;

		RegisterID TempNewValue = ScratchRegister();
		Move(NewValue, TempNewValue);
		return TempNewValue;
	}

	void AtomicStrongCAS8(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgb_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS8(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgb_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicStrongCAS16(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgw_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS16(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgw_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicStrongCAS32(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgl_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS32(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgl_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicStrongCAS8(RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgb_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS8(RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgb_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicStrongCAS16(RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgw_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS16(RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgw_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicStrongCAS32(RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgl_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS32(RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgl_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	FJump BranchAtomicStrongCAS8(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgb_rm(NewValue, Address.Offset, Address.Base); });
	}

	FJump BranchAtomicStrongCAS8(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgb_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	FJump BranchAtomicStrongCAS16(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgw_rm(NewValue, Address.Offset, Address.Base); });
	}

	FJump BranchAtomicStrongCAS16(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgw_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	FJump BranchAtomicStrongCAS32(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgl_rm(NewValue, Address.Offset, Address.Base); });
	}

	FJump BranchAtomicStrongCAS32(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgl_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicAdd8(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Lock();
		Add8(Imm, Address);
	}

	void AtomicAdd8(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Lock();
		Add8(Imm, Address);
	}

	void AtomicAdd8(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Add8(Reg, Address);
	}

	void AtomicAdd8(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Add8(Reg, Address);
	}

	void AtomicAdd16(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Lock();
		Add16(Imm, Address);
	}

	void AtomicAdd16(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Lock();
		Add16(Imm, Address);
	}

	void AtomicAdd16(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Add16(Reg, Address);
	}

	void AtomicAdd16(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Add16(Reg, Address);
	}

	void AtomicAdd32(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Lock();
		Add32(Imm, Address);
	}

	void AtomicAdd32(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Lock();
		Add32(Imm, Address);
	}

	void AtomicAdd32(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Add32(Reg, Address);
	}

	void AtomicAdd32(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Add32(Reg, Address);
	}

	void AtomicXchgAdd8(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Assembler.Xaddb_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchgAdd8(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Assembler.Xaddb_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicXchgAdd16(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Assembler.Xaddw_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchgAdd16(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Assembler.Xaddw_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicXchgAdd32(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Assembler.Xaddl_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchgAdd32(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Assembler.Xaddl_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicXchg8(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgb_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchg8(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgb_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicXchg16(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgw_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchg16(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgw_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicXchg32(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgl_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchg32(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgl_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	// We take this to mean that it Prevents Motion of Normal Stores. So, It'S A No-Op on X86.
	void StoreFence()
	{
	}

	// We take this to mean that it Prevents Motion of Normal Loads. So, It'S A No-Op on X86.
	void LoadFence()
	{
	}

	void Lfence()
	{
		Assembler.Lfence();
	}

	void Mfence()
	{
		Assembler.Mfence();
	}

	void Sfence()
	{
		Assembler.Sfence();
	}

	void Pause()
	{
		Assembler.Pause();
	}

protected:
	FX86Assembler::ECondition X86Condition(ERelationalCondition Cond)
	{
		return static_cast<FX86Assembler::ECondition>(Cond);
	}

	FX86Assembler::ECondition X86Condition(EResultCondition Cond)
	{
		return static_cast<FX86Assembler::ECondition>(Cond);
	}

	FX86Assembler::ECondition X86Condition(EStatusCondition Cond)
	{
		switch (Cond)
		{
			case Success:
				return FX86Assembler::ConditionE;
			case Failure:
				return FX86Assembler::ConditionNE;
		}
		checkNoEntry();
		return FX86Assembler::ConditionE;
	}

	void Set32(FX86Assembler::ECondition Cond, RegisterID Dst)
	{
		Assembler.SetCC_r(Cond, Dst);
		Assembler.Movzbl_rr(Dst, Dst);
	}

	void Cmov(FX86Assembler::ECondition Cond, RegisterID Src, RegisterID Dst)
	{
		Assembler.Cmovq_rr(Cond, Src, Dst);
	}

	// Move(FTrustedImm32) uses xor for zero, which would destroy the flags a following cmov depends on.
	void MovePreservingFlags(FTrustedImm32 Imm, RegisterID Dst)
	{
		Assembler.Movl_i32r(Imm.Value, Dst);
	}

	template <int SizeOfRegister>
	void CtzAfterBsf(RegisterID Dst)
	{
		FJump SrcIsNonZero = Assembler.JCC(X86Condition(NonZero));
		Move(FTrustedImm32(SizeOfRegister), Dst);
		SrcIsNonZero.Link(this);
	}

	template <typename AddressType, typename TFunc>
	void AtomicStrongCAS(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID Result, AddressType& Address, const TFunc& Func)
	{
		Address = Address.WithSwappedRegister(X86Registers::RAX, ExpectedAndResult);
		Swap(ExpectedAndResult, X86Registers::RAX);
		Assembler.Lock();
		Func();
		Swap(ExpectedAndResult, X86Registers::RAX);
		Set32(X86Condition(Cond), Result);
	}

	template <typename AddressType, typename TFunc>
	void AtomicStrongCAS(RegisterID ExpectedAndResult, AddressType& Address, const TFunc& Func)
	{
		Address = Address.WithSwappedRegister(X86Registers::RAX, ExpectedAndResult);
		Swap(ExpectedAndResult, X86Registers::RAX);
		Assembler.Lock();
		Func();
		Swap(ExpectedAndResult, X86Registers::RAX);
	}

	template <typename AddressType, typename TFunc>
	FJump BranchAtomicStrongCAS(EStatusCondition Cond, RegisterID ExpectedAndResult, AddressType& Address, const TFunc& Func)
	{
		Address = Address.WithSwappedRegister(X86Registers::RAX, ExpectedAndResult);
		Swap(ExpectedAndResult, X86Registers::RAX);
		Assembler.Lock();
		Func();
		Swap(ExpectedAndResult, X86Registers::RAX);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

private:
	// A byte-wide TEST takes the sign flag from bit 7 of that byte, which only the top byte shares with the 32-bit result.
	static constexpr int32 ByteMaskForTest32(EResultCondition Cond)
	{
		return (Cond == Zero || Cond == NonZero) ? 0xff : 0x7f;
	}

	FORCEINLINE void GenerateTest32(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		int32 ByteMask = ByteMaskForTest32(Cond);
		if (Mask.Value == -1)
			Assembler.Cmpl_im(0, Address.Offset, Address.Base);
		else if (!(Mask.Value & ~ByteMask))
			Assembler.Testb_im(Mask.Value, Address.Offset, Address.Base);
		else if (!(Mask.Value & ~(ByteMask << 8)))
			Assembler.Testb_im(Mask.Value >> 8, Address.Offset + 1, Address.Base);
		else if (!(Mask.Value & ~(ByteMask << 16)))
			Assembler.Testb_im(Mask.Value >> 16, Address.Offset + 2, Address.Base);
		else if (!(Mask.Value & ~0xff000000))
			Assembler.Testb_im(Mask.Value >> 24, Address.Offset + 3, Address.Base);
		else
			Assembler.Testl_i32m(Mask.Value, Address.Offset, Address.Base);
	}

	// If Lzcnt is not Available, use this after BSR
	// To Count the Leading Zeros.
	void Clz32AfterBsr(RegisterID Dst)
	{
		FJump SrcIsNonZero = Assembler.JCC(X86Condition(NonZero));
		Move(FTrustedImm32(32), Dst);

		FJump SkipNonZeroCase = Jump();
		SrcIsNonZero.Link(this);
		Xor32(FTrustedImm32(0x1f), Dst);
		SkipNonZeroCase.Link(this);
	}

	template <typename Function>
	void FloatingPointCompare(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID Dst, Function Compare)
	{
		if (Cond & DoubleConditionBitSpecial)
		{
			checkSlow(!(Cond & DoubleConditionBitInvert));
			if (Cond == DoubleEqualAndOrdered)
			{
				if (Left == Right)
				{
					Compare(Right, Left);
					Set32(FX86Assembler::ConditionNP, Dst);
					return;
				}

				Move(FTrustedImm32(0), Dst);
				Compare(Right, Left);
				FJump IsUnordered = Assembler.Jp();
				Set32(FX86Assembler::ConditionE, Dst);
				IsUnordered.Link(this);
				return;
			}
			if (Cond == DoubleNotEqualOrUnordered)
			{
				if (Left == Right)
				{
					Compare(Right, Left);
					Set32(FX86Assembler::ConditionP, Dst);
					return;
				}

				Move(FTrustedImm32(1), Dst);
				Compare(Right, Left);
				FJump IsUnordered = Assembler.Jp();
				Set32(FX86Assembler::ConditionNE, Dst);
				IsUnordered.Link(this);
				return;
			}

			checkNoEntry();
			return;
		}

		if (Cond & DoubleConditionBitInvert)
			Compare(Left, Right);
		else
			Compare(Right, Left);
		Set32(static_cast<FX86Assembler::ECondition>(Cond & ~DoubleConditionBits), Dst);
	}

	FJump JumpAfterFloatingPointCompare(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right)
	{
		if (Cond == DoubleEqualAndOrdered)
		{
			if (Left == Right)
				return FJump(Assembler.Jnp());
			FJump IsUnordered(Assembler.Jp());
			FJump Result = FJump(Assembler.Je());
			IsUnordered.Link(this);
			return Result;
		}
		if (Cond == DoubleNotEqualOrUnordered)
		{
			if (Left == Right)
				return FJump(Assembler.Jp());
			FJump IsUnordered(Assembler.Jp());
			FJump IsEqual(Assembler.Je());
			IsUnordered.Link(this);
			FJump Result = Jump();
			IsEqual.Link(this);
			return Result;
		}

		checkSlow(!(Cond & DoubleConditionBitSpecial));
		return FJump(Assembler.JCC(static_cast<FX86Assembler::ECondition>(Cond & ~DoubleConditionBits)));
	}

	// The 32bit Move does not need the REX byte for low registers, Making it Shorter.
	// Use this if the top bits are Irrelevant because they will be Reset by the next Instruction.
	void Move32IfNeeded(RegisterID Src, RegisterID Dst)
	{
		if (Src == Dst)
			return;
		Assembler.Movl_rr(Src, Dst);
	}

	void MoveConditionallyAfterFloatingPointCompare(EDoubleCondition Cond, FPRegisterID Left, FPRegisterID Right, RegisterID Src, RegisterID Dst)
	{
		if (Cond == DoubleEqualAndOrdered)
		{
			if (Left == Right)
			{
				Assembler.Cmovnpq_rr(Src, Dst);
				return;
			}

			FJump IsUnordered(Assembler.Jp());
			Assembler.Cmoveq_rr(Src, Dst);
			IsUnordered.Link(this);
			return;
		}

		if (Cond == DoubleNotEqualOrUnordered)
		{
			if (Left == Right)
			{
				Assembler.Cmovpq_rr(Src, Dst);
				return;
			}

			Assembler.Cmovpq_rr(Src, Dst);
			Assembler.Cmovneq_rr(Src, Dst);
			return;
		}

		checkSlow(!(Cond & DoubleConditionBitSpecial));
		Cmov(static_cast<FX86Assembler::ECondition>(Cond & ~DoubleConditionBits), Src, Dst);
	}

public:
	void Add32(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Add32(Imm, FAddress(ScratchRegister()));
	}

	void And32(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		And32(Imm, FAddress(ScratchRegister()));
	}

	void Add32(FAbsoluteAddress Addr, RegisterID Dst)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Add32(FAddress(ScratchRegister()), Dst);
	}

	void Or32(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Or32(Imm, FAddress(ScratchRegister()));
	}

	void Or32(RegisterID Reg, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Or32(Reg, FAddress(ScratchRegister()));
	}

	void Or16(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Or16(Imm, FAddress(ScratchRegister()));
	}

	void Or16(RegisterID Mask, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Or16(Mask, FAddress(ScratchRegister()));
	}

	void Sub32(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Sub32(Imm, FAddress(ScratchRegister()));
	}

	void Load8(const void* Addr, RegisterID Dst)
	{
		Move(FTrustedImmPtr(Addr), Dst);
		Load8(FAddress(Dst), Dst);
	}

	void Load16(FExtendedAddress Address, RegisterID Dst)
	{
		FTrustedImmPtr Addr(reinterpret_cast<void*>(Address.Offset));
		Move(Addr, ScratchRegister());
		Load16(FBaseIndex(ScratchRegister(), Address.Base, TimesTwo), Dst);
	}

	void Load32(const void* Addr, RegisterID Dst)
	{
		if (Dst == X86Registers::RAX)
			Assembler.Movl_mEAX(Addr);
		else
		{
			Move(FTrustedImmPtr(Addr), Dst);
			Load32(FAddress(Dst), Dst);
		}
	}

	void AddDouble(FAbsoluteAddress Addr, FPRegisterID Dst)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Assembler.Addsd_mr(0, ScratchRegister(), Dst);
	}

	void ConvertInt32ToDouble(FTrustedImm32 Imm, FPRegisterID Dst)
	{
		Move(Imm, ScratchRegister());
		Assembler.Cvtsi2sd_rr(ScratchRegister(), Dst);
	}

	void Store32(FTrustedImm32 Imm, void* Addr)
	{
		Move(FTrustedImmPtr(Addr), ScratchRegister());
		Store32(Imm, FAddress(ScratchRegister()));
	}

	void Store32(RegisterID Source, void* Addr)
	{
		if (Source == X86Registers::RAX)
			Assembler.Movl_EAXm(Addr);
		else
		{
			Move(FTrustedImmPtr(Addr), ScratchRegister());
			Store32(Source, FAddress(ScratchRegister()));
		}
	}

	void Store8(FTrustedImm32 Imm, void* Addr)
	{
		FTrustedImm32 Imm8(static_cast<int8>(Imm.Value));
		Move(FTrustedImmPtr(Addr), ScratchRegister());
		Store8(Imm8, FAddress(ScratchRegister()));
	}

	void Store8(RegisterID Reg, void* Addr)
	{
		Move(FTrustedImmPtr(Addr), ScratchRegister());
		Store8(Reg, FAddress(ScratchRegister()));
	}

	FCall Call()
	{
		FDataLabelPtr Label = MoveWithPatch(FTrustedImmPtr(nullptr), ScratchRegister());
		FCall Result = FCall(Assembler.Call(ScratchRegister()), FCall::Linkable);
		checkSlow(DifferenceBetween(Label, Result) == REPATCH_OFFSET_CALL_R11);
		(void)Label;
		return Result;
	}

	// FAddress is A memory Location containing the FAddress to FJump to
	void FarJump(FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		FarJump(FAddress(ScratchRegister()));
	}

	FJump BranchAdd32(EResultCondition Cond, FTrustedImm32 Src, FAbsoluteAddress Dst)
	{
		Move(FTrustedImmPtr(Dst.Ptr), ScratchRegister());
		Add32(Src, FAddress(ScratchRegister()));
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	void Add64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Addq_rr(Src, Dst);
	}

	void Add64(FAddress Src, RegisterID Dst)
	{
		Assembler.Addq_mr(Src.Offset, Src.Base, Dst);
	}

	void Add64(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Addq_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Add64(RegisterID Src, FAddress Dst)
	{
		Assembler.Addq_rm(Src, Dst.Offset, Dst.Base);
	}

	void Add64(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Addq_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Add64(FAbsoluteAddress Src, RegisterID Dst)
	{
		Move(FTrustedImmPtr(Src.Ptr), ScratchRegister());
		Add64(FAddress(ScratchRegister()), Dst);
	}

	void Add64(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		if (!Imm.Value)
			return;
		if (Imm.Value == 1)
			Assembler.Incq_r(SrcDest);
		else
			Assembler.Addq_ir(Imm.Value, SrcDest);
	}

	void Add64(FTrustedImm64 Imm, RegisterID Dst)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
			return Add64(FTrustedImm32(static_cast<int32>(Imm.Value)), Dst);
		Move(Imm, ScratchRegister());
		Add64(ScratchRegister(), Dst);
	}

	void Add64(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		if (!Imm.Value)
		{
			Move(Src, Dst);
			return;
		}
		Assembler.Leaq_mr(Imm.Value, Src, Dst);
	}

	void Add64(FTrustedImm64 Imm, RegisterID Src, RegisterID Dst)
	{
		if (!Imm.Value)
		{
			Move(Src, Dst);
			return;
		}
		if (IsRepresentableAs<int32>(Imm.Value))
			Assembler.Leaq_mr(Imm.Value, Src, Dst);
		else
		{
			Move(Src, Dst);
			Add64(Imm, Dst);
		}
	}

	void Add64(FTrustedImm32 Imm, FAddress Address)
	{
		if (Imm.Value == 1)
			Assembler.Incq_m(Address.Offset, Address.Base);
		else
			Assembler.Addq_im(Imm.Value, Address.Offset, Address.Base);
	}

	void Add64(FTrustedImm32 Imm, FBaseIndex Address)
	{
		if (Imm.Value == 1)
			Assembler.Incq_m(Address.Offset, Address.Base, Address.Index, Address.Scale);
		else
			Assembler.Addq_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Add64(FTrustedImm32 Imm, FAbsoluteAddress Addr)
	{
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		Add64(Imm, FAddress(ScratchRegister()));
	}

	void Add64(RegisterID A, RegisterID B, RegisterID Dst)
	{
		X86Lea64(FBaseIndex(A, B, TimesOne), Dst);
	}

	void X86Lea64(FBaseIndex Index, RegisterID Dst)
	{
		if (!Index.Scale && !Index.Offset)
		{
			if (Index.Base == Dst)
			{
				Add64(Index.Index, Dst);
				return;
			}
			if (Index.Index == Dst)
			{
				Add64(Index.Base, Dst);
				return;
			}
		}
		Assembler.Leaq_mr(Index.Offset, Index.Base, Index.Index, Index.Scale, Dst);
	}

	void GetEffectiveAddress(FBaseIndex Address, RegisterID Dst)
	{
		return X86Lea64(Address, Dst);
	}

	void AddPtrNoFlags(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		Assembler.Leaq_mr(Imm.Value, SrcDest, SrcDest);
	}

	void And64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Andq_rr(Src, Dst);
	}

	void And64(RegisterID Src, FAddress Dst)
	{
		Assembler.Andq_rm(Src, Dst.Offset, Dst.Base);
	}

	void And64(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Andq_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void And64(FAddress Src, RegisterID Dst)
	{
		Assembler.Andq_mr(Src.Offset, Src.Base, Dst);
	}

	void And64(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Andq_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void And64(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		And64(Imm, SrcDest, SrcDest);
	}

	void And64(FTrustedImm32 Imm, FAddress Dst)
	{
		if (Imm.Value == -1)
			return;
		Assembler.Andq_im(Imm.Value, Dst.Offset, Dst.Base);
	}

	void And64(FTrustedImm32 Imm, FBaseIndex Dst)
	{
		if (Imm.Value == -1)
			return;
		Assembler.Andq_im(Imm.Value, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void And64(FTrustedImmPtr Imm, RegisterID SrcDest)
	{
		static_assert(sizeof(void*) == sizeof(int64));
		And64(FTrustedImm64(std::bit_cast<int64>(Imm.Value)), SrcDest);
	}

	void And64(FTrustedImm64 Imm, RegisterID SrcDest)
	{
		And64(Imm, SrcDest, SrcDest);
	}

	void And64(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op1 == Op2 && Op1 != Dst && Op2 != Dst)
			Move(Op1, Dst);
		else if (Op1 == Dst)
			And64(Op2, Dst);
		else
		{
			Move(Op2, Dst);
			And64(Op1, Dst);
		}
	}

	void And64(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		if (Imm.Value == -1)
			return Move(Src, Dst);
		// A non-negative mask clears the upper 32 bits either way, and the 32-bit form is shorter.
		if (Imm.Value >= 0)
			return And32(Imm, Src, Dst);
		Move(Src, Dst);
		Assembler.Andq_ir(Imm.Value, Dst);
	}

	void And64(FTrustedImm64 Imm, RegisterID Src, RegisterID Dst)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
			return And64(FTrustedImm32(static_cast<int32>(Imm.Value)), Src, Dst);
		if (IsRepresentableAs<uint32>(Imm.Value))
			return And32(FTrustedImm32(static_cast<int32>(Imm.Value)), Src, Dst);
		if (Src == Dst)
		{
			Move(Imm, ScratchRegister());
			return And64(ScratchRegister(), Dst);
		}
		Move(Imm, Dst);
		And64(Src, Dst);
	}

	void CountLeadingZeros64(RegisterID Src, RegisterID Dst)
	{
		if (SupportsLZCNT())
		{
			Assembler.Lzcntq_rr(Src, Dst);
			return;
		}
		Assembler.Bsrq_rr(Src, Dst);
		Clz64AfterBsr(Dst);
	}

	void CountLeadingZeros64(FAddress Src, RegisterID Dst)
	{
		if (SupportsLZCNT())
		{
			Assembler.Lzcntq_mr(Src.Offset, Src.Base, Dst);
			return;
		}
		Assembler.Bsrq_mr(Src.Offset, Src.Base, Dst);
		Clz64AfterBsr(Dst);
	}

	void CountTrailingZeros64(RegisterID Src, RegisterID Dst)
	{
		if (SupportsBMI1())
		{
			Assembler.Tzcntq_rr(Src, Dst);
			return;
		}
		Assembler.Bsfq_rr(Src, Dst);
		CtzAfterBsf<64>(Dst);
	}

	void ClearBit64(RegisterID BitToClear, RegisterID Dst, RegisterID = InvalidGPRReg)
	{
		Assembler.Btrq_rr(Dst, BitToClear);
	}

	enum class EClearBitsAttributes
	{
		OKToClobberMask,
		MustPreserveMask
	};

	void CountPopulation64(RegisterID Src, RegisterID Dst)
	{
		checkSlow(SupportsCountPopulation());
		Assembler.Popcntq_rr(Src, Dst);
	}

	void CountPopulation64(FAddress Src, RegisterID Dst)
	{
		checkSlow(SupportsCountPopulation());
		Assembler.Popcntq_mr(Src.Offset, Src.Base, Dst);
	}

	void Lshift64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x3f))
			return;
		Assembler.Shlq_i8r(Imm.Value, Dst);
	}

	void Lshift64(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Shlq_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only shift by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Shlq_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void Lshift64(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		if (Src == Dst)
			Lshift64(Imm, Src);
		else
		{
			Move(Src, Dst);
			Lshift64(Imm, Dst);
		}
	}

	void Lshift64(FTrustedImm32 Imm, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(Imm, ScratchRegister());
			Lshift64(ShiftAmount, ScratchRegister());
			Move(ScratchRegister(), Dst);
		}
		else
		{
			Move(Imm, Dst);
			Lshift64(ShiftAmount, Dst);
		}
	}

	void Lshift64(FAddress Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Load64(Src, Dst);
			Lshift64(ScratchRegister(), Dst);
		}
		else
		{
			Load64(Src, Dst);
			Lshift64(ShiftAmount, Dst);
		}
	}

	void Lshift64(RegisterID Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Move(Src, Dst);
			Lshift64(ScratchRegister(), Dst);
		}
		else
		{
			Move(Src, Dst);
			Lshift64(ShiftAmount, Dst);
		}
	}

	void Rshift64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x3f))
			return;
		Assembler.Sarq_i8r(Imm.Value, Dst);
	}

	void Rshift64(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Sarq_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only shift by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Sarq_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void Rshift64(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Move(Src, Dst);
		Rshift64(Imm, Dst);
	}

	void Rshift64(RegisterID Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Move(Src, Dst);
			Rshift64(ScratchRegister(), Dst);
		}
		else
		{
			Move(Src, Dst);
			Rshift64(ShiftAmount, Dst);
		}
	}

	void Urshift64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x3f))
			return;
		Assembler.Shrq_i8r(Imm.Value, Dst);
	}

	void Urshift64(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Shrq_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only shift by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Shrq_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void Urshift64(RegisterID Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Move(Src, Dst);
			Urshift64(ScratchRegister(), Dst);
		}
		else
		{
			Move(Src, Dst);
			Urshift64(ShiftAmount, Dst);
		}
	}

	void Urshift64(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Move(Src, Dst);
		Urshift64(Imm, Dst);
	}

	void RotateRight64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x3f))
			return;
		Assembler.Rorq_i8r(Imm.Value, Dst);
	}

	void RotateRight64(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Rorq_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only Rotate by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Rorq_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void RotateRight64(RegisterID Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Move(Src, Dst);
			RotateRight64(ScratchRegister(), Dst);
		}
		else
		{
			Move(Src, Dst);
			RotateRight64(ShiftAmount, Dst);
		}
	}

	void RotateRight64(RegisterID Src, FTrustedImm32 ShiftAmount, RegisterID Dst)
	{
		Move(Src, Dst);
		RotateRight64(ShiftAmount, Dst);
	}

	void RotateLeft64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!(Imm.Value & 0x3f))
			return;
		Assembler.Rolq_i8r(Imm.Value, Dst);
	}

	void RotateLeft64(RegisterID Src, RegisterID Dst)
	{
		if (Src == X86Registers::RCX)
			Assembler.Rolq_CLr(Dst);
		else
		{
			checkSlow(Src != Dst);

			// Can only Rotate by Ecx, so we do some Swapping if we see Anything else.
			Swap(Src, X86Registers::RCX);
			Assembler.Rolq_CLr(Dst == X86Registers::RCX ? Src : Dst);
			Swap(Src, X86Registers::RCX);
		}
	}

	void RotateLeft64(RegisterID Src, RegisterID ShiftAmount, RegisterID Dst)
	{
		if (ShiftAmount == Dst)
		{
			Move(ShiftAmount, ScratchRegister());
			Move(Src, Dst);
			RotateLeft64(ScratchRegister(), Dst);
		}
		else
		{
			Move(Src, Dst);
			RotateLeft64(ShiftAmount, Dst);
		}
	}

	void RotateLeft64(RegisterID Src, FTrustedImm32 ShiftAmount, RegisterID Dst)
	{
		Move(Src, Dst);
		RotateLeft64(ShiftAmount, Dst);
	}

	void Mul64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Imulq_rr(Src, Dst);
	}

	void Mul64(RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		if (Src2 == Dst)
		{
			Assembler.Imulq_rr(Src1, Dst);
			return;
		}
		Move(Src1, Dst);
		Assembler.Imulq_rr(Src2, Dst);
	}

	void X86ConvertToQuadWord64()
	{
		Assembler.Cqo();
	}

	void X86ConvertToQuadWord64(RegisterID Rax, RegisterID Rdx)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		X86ConvertToQuadWord64();
	}

	void X86Div64(RegisterID Denominator)
	{
		Assembler.Idivq_r(Denominator);
	}

	void X86Div64(RegisterID Rax, RegisterID Rdx, RegisterID Denominator)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		X86Div64(Denominator);
	}

	void X86UDiv64(RegisterID Denominator)
	{
		Assembler.Divq_r(Denominator);
	}

	void X86UDiv64(RegisterID Rax, RegisterID Rdx, RegisterID Denominator)
	{
		checkSlow(Rax == X86Registers::RAX);
		(void)Rax;
		checkSlow(Rdx == X86Registers::RDX);
		(void)Rdx;
		X86UDiv64(Denominator);
	}

	void Neg64(RegisterID Dst)
	{
		Assembler.Negq_r(Dst);
	}

	void Neg64(RegisterID Src, RegisterID Dst)
	{
		Move(Src, Dst);
		Assembler.Negq_r(Dst);
	}

	void Neg64(FAddress Dst)
	{
		Assembler.Negq_m(Dst.Offset, Dst.Base);
	}

	void Neg64(FBaseIndex Dst)
	{
		Assembler.Negq_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Or64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Orq_rr(Src, Dst);
	}

	void Or64(RegisterID Src, FAddress Dst)
	{
		Assembler.Orq_rm(Src, Dst.Offset, Dst.Base);
	}

	void Or64(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Orq_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Or64(FAddress Src, RegisterID Dst)
	{
		Assembler.Orq_mr(Src.Offset, Src.Base, Dst);
	}

	void Or64(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Orq_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Or64(FTrustedImm32 Imm, FAddress Dst)
	{
		Assembler.Orq_im(Imm.Value, Dst.Offset, Dst.Base);
	}

	void Or64(FTrustedImm32 Imm, FBaseIndex Dst)
	{
		Assembler.Orq_im(Imm.Value, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Or64(FTrustedImm64 Imm, RegisterID SrcDest)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
		{
			Or64(FTrustedImm32(static_cast<int32>(Imm.Value)), SrcDest);
			return;
		}
		Move(Imm, ScratchRegister());
		Or64(ScratchRegister(), SrcDest);
	}

	void Or64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!Imm.Value)
			return;
		Assembler.Orq_ir(Imm.Value, Dst);
	}

	void Or64(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op1 == Op2)
			Move(Op1, Dst);
		else if (Op1 == Dst)
			Or64(Op2, Dst);
		else
		{
			Move(Op2, Dst);
			Or64(Op1, Dst);
		}
	}

	void Or64(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		if (Imm.Value == -1)
			return Move(FTrustedImm64(-1), Dst);
		Move(Src, Dst);
		Or64(Imm, Dst);
	}

	void Or64(FTrustedImm64 Imm, RegisterID Src, RegisterID Dst)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
			return Or64(FTrustedImm32(static_cast<int32>(Imm.Value)), Src, Dst);
		if (Src == Dst)
			return Or64(Imm, Dst);
		Move(Imm, Dst);
		Or64(Src, Dst);
	}

	void Sub64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Subq_rr(Src, Dst);
	}

	void Sub64(RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		if (Left == Right)
		{
			Move(FTrustedImm32(0), Dst);
			return;
		}
		if (Dst == Right)
		{
			Neg64(Dst);
			Add64(Left, Dst);
			return;
		}
		Move(Left, Dst);
		Sub64(Right, Dst);
	}

	void Sub64(FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!Imm.Value)
			return;
		if (Imm.Value == 1)
			Assembler.Decq_r(Dst);
		else
			Assembler.Subq_ir(Imm.Value, Dst);
	}

	void Sub64(RegisterID A, FTrustedImm32 Imm, RegisterID Dst)
	{
		if (!Imm.Value)
		{
			Move(A, Dst);
			return;
		}
		if (A == Dst)
		{
			Sub64(Imm, Dst);
			return;
		}

		if (Imm.Value == INT32_MIN)
		{
			Move(A, Dst);
			Sub64(Imm, Dst);
		}
		else
			Assembler.Leaq_mr(-Imm.Value, A, Dst);
	}

	void Sub64(FTrustedImm64 Imm, RegisterID Dst)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
			return Sub64(FTrustedImm32(static_cast<int32>(Imm.Value)), Dst);
		Move(Imm, ScratchRegister());
		Sub64(ScratchRegister(), Dst);
	}

	void Sub64(RegisterID Src, FTrustedImm64 Imm, RegisterID Dst)
	{
		if (!Imm.Value)
		{
			Move(Src, Dst);
			return;
		}
		if (Src == Dst)
		{
			Sub64(Imm, Dst);
			return;
		}

		if (IsRepresentableAs<int32>(Imm.Value))
		{
			if (Imm.Value != INT32_MIN)
			{
				Assembler.Leaq_mr(-Imm.Value, Src, Dst);
				return;
			}
		}
		Move(Src, Dst);
		Sub64(Imm, Dst);
	}

	void Sub64(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Subq_im(Imm.Value, Address.Offset, Address.Base);
	}

	void Sub64(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Subq_im(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Sub64(FAddress Src, RegisterID Dst)
	{
		Assembler.Subq_mr(Src.Offset, Src.Base, Dst);
	}

	void Sub64(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Subq_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Sub64(RegisterID Src, FAddress Dst)
	{
		Assembler.Subq_rm(Src, Dst.Offset, Dst.Base);
	}

	void Sub64(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Subq_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Xorq_rr(Src, Dst);
	}

	void Xor64(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op1 == Op2)
			Move(FTrustedImm32(0), Dst);
		else if (Op1 == Dst)
			Xor64(Op2, Dst);
		else
		{
			Move(Op2, Dst);
			Xor64(Op1, Dst);
		}
	}

	void Xor64(RegisterID Src, FAddress Dst)
	{
		Assembler.Xorq_rm(Src, Dst.Offset, Dst.Base);
	}

	void Xor64(RegisterID Src, FBaseIndex Dst)
	{
		Assembler.Xorq_rm(Src, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor64(FAddress Src, RegisterID Dst)
	{
		Assembler.Xorq_mr(Src.Offset, Src.Base, Dst);
	}

	void Xor64(FBaseIndex Src, RegisterID Dst)
	{
		Assembler.Xorq_mr(Src.Offset, Src.Base, Src.Index, Src.Scale, Dst);
	}

	void Xor64(FTrustedImm32 Imm, FAddress Dst)
	{
		Assembler.Xorq_im(Imm.Value, Dst.Offset, Dst.Base);
	}

	void Xor64(FTrustedImm32 Imm, FBaseIndex Dst)
	{
		Assembler.Xorq_im(Imm.Value, Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void Xor64(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		if (!Imm.Value)
			return;
		if (Imm.Value == -1)
			return Not64(SrcDest);
		Assembler.Xorq_ir(Imm.Value, SrcDest);
	}

	void Xor64(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		Move(Src, Dst);
		Xor64(Imm, Dst);
	}

	void Xor64(FTrustedImm64 Imm, RegisterID SrcDest)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
			return Xor64(FTrustedImm32(static_cast<int32>(Imm.Value)), SrcDest);
		Move(Imm, ScratchRegister());
		Xor64(ScratchRegister(), SrcDest);
	}

	void Xor64(FTrustedImm64 Imm, RegisterID Src, RegisterID Dst)
	{
		if (IsRepresentableAs<int32>(Imm.Value))
			return Xor64(FTrustedImm32(static_cast<int32>(Imm.Value)), Src, Dst);
		if (Src == Dst)
			return Xor64(Imm, Dst);
		Move(Imm, Dst);
		Xor64(Src, Dst);
	}

	void Not64(RegisterID SrcDest)
	{
		Assembler.Notq_r(SrcDest);
	}

	void Not64(FAddress Dst)
	{
		Assembler.Notq_m(Dst.Offset, Dst.Base);
	}

	void Not64(FBaseIndex Dst)
	{
		Assembler.Notq_m(Dst.Offset, Dst.Base, Dst.Index, Dst.Scale);
	}

	void ZeroExtend8To64(RegisterID Src, RegisterID Dst)
	{
		ZeroExtend8To32(Src, Dst);
	}

	void SignExtend8To64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movsbq_rr(Src, Dst);
	}

	void ZeroExtend16To64(RegisterID Src, RegisterID Dst)
	{
		ZeroExtend16To32(Src, Dst);
	}

	void SignExtend16To64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Movswq_rr(Src, Dst);
	}

	void Load64(FAddress Address, RegisterID Dst)
	{
		Assembler.Movq_mr(Address.Offset, Address.Base, Dst);
	}

	void Load64(FBaseIndex Address, RegisterID Dst)
	{
		Assembler.Movq_mr(Address.Offset, Address.Base, Address.Index, Address.Scale, Dst);
	}

	void Load64(const void* Addr, RegisterID Dst)
	{
		if (Dst == X86Registers::RAX)
			Assembler.Movq_mEAX(Addr);
		else
		{
			Move(FTrustedImmPtr(Addr), Dst);
			Load64(FAddress(Dst), Dst);
		}
	}

	void LoadPair64(RegisterID Src, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair64(Src, FTrustedImm32(0), Dest1, Dest2);
	}

	void LoadPair64(RegisterID Src, FTrustedImm32 Offset, RegisterID Dest1, RegisterID Dest2)
	{
		checkSlow(Dest1 != Dest2); // If it is the same, Ldp Becomes Illegal Instruction.
		if (Src == Dest1)
		{
			Load64(FAddress(Src, Offset.Value + 8), Dest2);
			Load64(FAddress(Src, Offset.Value), Dest1);
		}
		else
		{
			Load64(FAddress(Src, Offset.Value), Dest1);
			Load64(FAddress(Src, Offset.Value + 8), Dest2);
		}
	}

	void LoadPair64(FAddress Src, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair64(Src.Base, FTrustedImm32(Src.Offset), Dest1, Dest2);
	}

	FDataLabel32 Load64WithAddressOffsetPatch(FAddress Address, RegisterID Dst)
	{
		PadBeforePatch();
		Assembler.Movq_mr_disp32(Address.Offset, Address.Base, Dst);
		return FDataLabel32(this);
	}

	void Store64(RegisterID Src, FAddress Address)
	{
		Assembler.Movq_rm(Src, Address.Offset, Address.Base);
	}

	void Store64(RegisterID Src, FBaseIndex Address)
	{
		Assembler.Movq_rm(Src, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store64(RegisterID Src, void* Addr)
	{
		if (Src == X86Registers::RAX)
			Assembler.Movq_EAXm(Addr);
		else
		{
			Move(FTrustedImmPtr(Addr), ScratchRegister());
			Store64(Src, FAddress(ScratchRegister()));
		}
	}

	void Store64(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Movq_i32m(Imm.Value, Address.Offset, Address.Base);
	}

	void Store64(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Movq_i32m(Imm.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void Store64(FTrustedImm64 Imm, void* Addr)
	{
		if (CanSignExtend32To64(Imm.Value))
		{
			auto AddressReg = ScratchRegister();
			Move(FTrustedImmPtr(Addr), AddressReg);
			Store64(FTrustedImm32(static_cast<int32>(Imm.Value)), FAddress(AddressReg));
			return;
		}

		auto Src = ScratchRegister();
		Move(Imm, Src);
		Swap(Src, X86Registers::RAX);
		Assembler.Movq_EAXm(Addr);
		Swap(Src, X86Registers::RAX);
	}

	void Store64(FTrustedImm64 Imm, FAddress Address)
	{
		if (CanSignExtend32To64(Imm.Value))
		{
			Store64(FTrustedImm32(static_cast<int32>(Imm.Value)), Address);
			return;
		}

		Move(Imm, ScratchRegister());
		Store64(ScratchRegister(), Address);
	}

	void Store64(FTrustedImmPtr Imm, FAddress Address)
	{
		Move(Imm, ScratchRegister());
		Store64(ScratchRegister(), Address);
	}

	void Store64(FTrustedImm64 Imm, FBaseIndex Address)
	{
		Move(Imm, ScratchRegister());
		Assembler.Movq_rm(ScratchRegister(), Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void StorePair64(RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		StorePair64(Src1, Src2, Dst, FTrustedImm32(0));
	}

	void StorePair64(RegisterID Src1, RegisterID Src2, RegisterID Dst, FTrustedImm32 Offset)
	{
		Store64(Src1, FAddress(Dst, Offset.Value));
		Store64(Src2, FAddress(Dst, Offset.Value + 8));
	}

	void StorePair64(RegisterID Src1, RegisterID Src2, FAddress Dst)
	{
		StorePair64(Src1, Src2, Dst.Base, FTrustedImm32(Dst.Offset));
	}

	// FIXME: This could be A Shared Implementation with A Size template but There'S no Equivalently Templated Load/Store Functions to Use.
	template <typename SrcType, typename DestType>
	void Transfer8(SrcType Src, DestType Dst)
	{
		if constexpr (std::equality_comparable_with<SrcType, DestType>)
		{
			if (Src == Dst)
				return;
		}

		Load8(Src, ScratchRegister());
		Store8(ScratchRegister(), Dst);
	}

	template <typename SrcType, typename DestType>
	void Transfer16(SrcType Src, DestType Dst)
	{
		if constexpr (std::equality_comparable_with<SrcType, DestType>)
		{
			if (Src == Dst)
				return;
		}

		Load16(Src, ScratchRegister());
		Store16(ScratchRegister(), Dst);
	}

	template <typename SrcType, typename DestType>
	void Transfer32(SrcType Src, DestType Dst)
	{
		if constexpr (std::equality_comparable_with<SrcType, DestType>)
		{
			if (Src == Dst)
				return;
		}

		Load32(Src, ScratchRegister());
		Store32(ScratchRegister(), Dst);
	}

	template <typename SrcType, typename DestType>
	void Transfer64(SrcType Src, DestType Dst)
	{
		if constexpr (std::equality_comparable_with<SrcType, DestType>)
		{
			if (Src == Dst)
				return;
		}

		Load64(Src, ScratchRegister());
		Store64(ScratchRegister(), Dst);
	}

	void TransferPtr(auto Src, auto Dst) { Transfer64(Src, Dst); }
	void TransferFloat(auto Src, auto Dst) { Transfer32(Src, Dst); }
	void TransferDouble(auto Src, auto Dst) { Transfer64(Src, Dst); }

	void Swap64(RegisterID Src, RegisterID Dst)
	{
		Assembler.Xchgq_rr(Src, Dst);
	}

	void Swap64(RegisterID Src, FAddress Dst)
	{
		Assembler.Xchgq_rm(Src, Dst.Offset, Dst.Base);
	}

	void SwapDouble(FPRegisterID Reg1, FPRegisterID Reg2)
	{
		if (Reg1 == Reg2)
			return;

		MoveDouble(Reg1, FpTempRegister);
		MoveDouble(Reg2, Reg1);
		MoveDouble(FpTempRegister, Reg2);
	}

	void Move32ToFloat(RegisterID Src, FPRegisterID Dst)
	{
		Assembler.Movd_rr(Src, Dst);
	}

	void Move32ToFloat(FTrustedImm32 Imm, FPRegisterID Dst)
	{
		if (!Imm.Value)
		{
			MoveZeroToFloat(Dst);
			return;
		}
		Move(Imm, ScratchRegister());
		Assembler.Movd_rr(ScratchRegister(), Dst);
	}

	void Move64ToDouble(RegisterID Src, FPRegisterID Dst)
	{
		Assembler.Movq_rr(Src, Dst);
	}

	void Move64ToDouble(FTrustedImm64 Imm, FPRegisterID Dst)
	{
		if (!Imm.Value)
		{
			MoveZeroToDouble(Dst);
			return;
		}
		Move(Imm, ScratchRegister());
		Assembler.Movq_rr(ScratchRegister(), Dst);
	}

	void MoveDoubleTo64(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Movq_rr(Src, Dst);
	}

	void Compare64(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right, RegisterID Dst)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
			{
				Test64(*TestCondition, Left, Left, Dst);
				return;
			}
		}

		Assembler.Cmpq_ir(Right.Value, Left);
		Set32(X86Condition(Cond), Dst);
	}

	void Compare64(ERelationalCondition Cond, RegisterID Left, FTrustedImm64 Right, RegisterID Dst)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
			{
				Test64(*TestCondition, Left, Left, Dst);
				return;
			}
		}

		if (IsRepresentableAs<int32>(Right.Value))
			Assembler.Cmpq_ir(Right.Value, Left);
		else
		{
			Move(Right, ScratchRegister());
			Assembler.Cmpq_rr(ScratchRegister(), Left);
		}
		Set32(X86Condition(Cond), Dst);
	}

	void Compare64(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		Assembler.Cmpq_rr(Right, Left);
		Set32(X86Condition(Cond), Dst);
	}

	FJump Branch64(ERelationalCondition Cond, RegisterID Left, RegisterID Right)
	{
		Assembler.Cmpq_rr(Right, Left);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch64(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
				return BranchTest64(*TestCondition, Left, Left);
		}
		Assembler.Cmpq_ir(Right.Value, Left);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch64(ERelationalCondition Cond, RegisterID Left, FTrustedImm64 Right)
	{
		if (((Cond == Equal) || (Cond == NotEqual)) && !Right.Value)
		{
			Assembler.Testq_rr(Left, Left);
			return FJump(Assembler.JCC(X86Condition(Cond)));
		}
		Move(Right, ScratchRegister());
		return Branch64(Cond, Left, ScratchRegister());
	}

	FJump Branch64(ERelationalCondition Cond, RegisterID Left, FAddress Right)
	{
		Assembler.Cmpq_mr(Right.Offset, Right.Base, Left);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch64(ERelationalCondition Cond, FAbsoluteAddress Left, RegisterID Right)
	{
		Move(FTrustedImmPtr(Left.Ptr), ScratchRegister());
		return Branch64(Cond, FAddress(ScratchRegister()), Right);
	}

	FJump Branch64(ERelationalCondition Cond, FAddress Left, RegisterID Right)
	{
		Assembler.Cmpq_rm(Right, Left.Offset, Left.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch64(ERelationalCondition Cond, FAddress Left, FTrustedImm32 Right)
	{
		Assembler.Cmpq_im(Right.Value, Left.Offset, Left.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch64(ERelationalCondition Cond, FAddress Left, FTrustedImm64 Right)
	{
		Move(Right, ScratchRegister());
		return Branch64(Cond, Left, ScratchRegister());
	}

	FJump Branch64(ERelationalCondition Cond, FBaseIndex Address, RegisterID Right)
	{
		Assembler.Cmpq_rm(Right, Address.Offset, Address.Base, Address.Index, Address.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump Branch64(ERelationalCondition Cond, FAddress Left, FAddress Right)
	{
		Load64(Right, ScratchRegister());
		return Branch64(Cond, Left, ScratchRegister());
	}

	FJump Branch32(ERelationalCondition Cond, FAbsoluteAddress Left, RegisterID Right)
	{
		Load32(Left.Ptr, ScratchRegister());
		return Branch32(Cond, ScratchRegister(), Right);
	}

	// True when the 16-bit operand must be sign extended for the comparison to match a 32-bit one.
	static bool IsSignedCondition(ERelationalCondition Cond)
	{
		switch (Cond)
		{
			case GreaterThan:
			case GreaterThanOrEqual:
			case LessThan:
			case LessThanOrEqual:
				return true;
			case Equal:
			case NotEqual:
			case Above:
			case AboveOrEqual:
			case Below:
			case BelowOrEqual:
				return false;
		}
		return false;
	}

	FJump Branch32WithMemory16(ERelationalCondition Cond, FAddress Left, RegisterID Right)
	{
		if (IsSignedCondition(Cond))
			Load16SignedExtendTo32(Left, ScratchRegister());
		else
			Load16(Left, ScratchRegister());
		return Branch32(Cond, ScratchRegister(), Right);
	}

	FJump BranchPtr(ERelationalCondition Cond, FBaseIndex Left, RegisterID Right)
	{
		return Branch64(Cond, Left, Right);
	}

	FJump BranchPtr(ERelationalCondition Cond, FBaseIndex Left, FTrustedImmPtr Right)
	{
		Move(Right, ScratchRegister());
		return BranchPtr(Cond, Left, ScratchRegister());
	}

	FJump BranchPtr(ERelationalCondition Cond, FAddress Left, FAddress Right)
	{
		return Branch64(Cond, Left, Right);
	}

	FJump BranchTest64(EResultCondition Cond, RegisterID Reg, RegisterID Mask)
	{
		Assembler.Testq_rr(Reg, Mask);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest64(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		// if we are only Interested in the low seven bits, this can be Tested with A Testb
		if (Mask.Value == -1)
			Assembler.Testq_rr(Reg, Reg);
		else if ((Mask.Value & ~0x7f) == 0)
			Assembler.Testb_i8r(Mask.Value, Reg);
		else
			Assembler.Testq_i32r(Mask.Value, Reg);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest64(EResultCondition Cond, RegisterID Reg, FTrustedImm64 Mask)
	{
		Move(Mask, ScratchRegister());
		return BranchTest64(Cond, Reg, ScratchRegister());
	}

	FJump BranchTestBit64(EResultCondition Cond, RegisterID TestValue, FTrustedImm32 Bit)
	{
		Assembler.Btw_ir(static_cast<unsigned>(Bit.Value) % 64, TestValue);
		if (Cond == NonZero)
			return FJump(Assembler.Jb());
		if (Cond == Zero)
			return FJump(Assembler.Jae());
		checkNoEntry();
		return FJump();
	}

	FJump BranchTestBit64(EResultCondition Cond, FAddress TestValue, FTrustedImm32 Bit)
	{
		Assembler.Btw_im(static_cast<unsigned>(Bit.Value) % 64, TestValue.Offset, TestValue.Base);
		if (Cond == NonZero)
			return FJump(Assembler.Jb());
		if (Cond == Zero)
			return FJump(Assembler.Jae());
		checkNoEntry();
		return FJump();
	}

	FJump BranchTestBit64(EResultCondition Cond, RegisterID Reg, RegisterID Bit)
	{
		Assembler.Btw_ir(Bit, Reg);
		if (Cond == NonZero)
			return FJump(Assembler.Jb());
		if (Cond == Zero)
			return FJump(Assembler.Jae());
		checkNoEntry();
		return FJump();
	}

	void Test64(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask, RegisterID Dst)
	{
		if (Mask.Value == -1)
			Assembler.Testq_rr(Reg, Reg);
		else if ((Mask.Value & ~0x7f) == 0)
			Assembler.Testb_i8r(Mask.Value, Reg);
		else
			Assembler.Testq_i32r(Mask.Value, Reg);
		Set32(X86Condition(Cond), Dst);
	}

	void Test64(EResultCondition Cond, RegisterID Reg, RegisterID Mask, RegisterID Dst)
	{
		Assembler.Testq_rr(Reg, Mask);
		Set32(X86Condition(Cond), Dst);
	}

	FJump BranchTest64(EResultCondition Cond, FAbsoluteAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		Load64(Address.Ptr, ScratchRegister());
		return BranchTest64(Cond, ScratchRegister(), Mask);
	}

	FJump BranchTest64(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		if (Mask.Value == -1)
			Assembler.Cmpq_im(0, Address.Offset, Address.Base);
		else
			Assembler.Testq_i32m(Mask.Value, Address.Offset, Address.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest64(EResultCondition Cond, FAddress Address, RegisterID Reg)
	{
		Assembler.Testq_rm(Reg, Address.Offset, Address.Base);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchTest64(EResultCondition Cond, FBaseIndex Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		if (Mask.Value == -1)
			Assembler.Cmpq_im(0, Address.Offset, Address.Base, Address.Index, Address.Scale);
		else
			Assembler.Testq_i32m(Mask.Value, Address.Offset, Address.Base, Address.Index, Address.Scale);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd64(EResultCondition Cond, FTrustedImm32 Imm, RegisterID Dst)
	{
		Assembler.Addq_ir(Imm.Value, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd64(EResultCondition Cond, RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Move(Src, Dst);
		return BranchAdd64(Cond, Imm, Dst);
	}

	FJump BranchAdd64(EResultCondition Cond, RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		if (Src1 == Dst)
			return BranchAdd64(Cond, Src2, Dst);
		Move(Src2, Dst);
		return BranchAdd64(Cond, Src1, Dst);
	}

	FJump BranchAdd64(EResultCondition Cond, FAddress Op1, RegisterID Op2, RegisterID Dst)
	{
		if (Op2 == Dst)
			return BranchAdd64(Cond, Op1, Dst);
		if (Op1.Base == Dst)
		{
			Load64(Op1, Dst);
			return BranchAdd64(Cond, Op2, Dst);
		}
		Move(Op2, Dst);
		return BranchAdd64(Cond, Op1, Dst);
	}

	FJump BranchAdd64(EResultCondition Cond, RegisterID Src1, FAddress Src2, RegisterID Dst)
	{
		return BranchAdd64(Cond, Src2, Src1, Dst);
	}

	FJump BranchAdd64(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Add64(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchAdd64(EResultCondition Cond, FAddress Src, RegisterID Dst)
	{
		Add64(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchMul64(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Mul64(Src, Dst);
		if (Cond != Overflow)
			Assembler.Testq_rr(Dst, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchMul64(EResultCondition Cond, RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		if (Src1 == Dst)
			return BranchMul64(Cond, Src2, Dst);
		Move(Src2, Dst);
		return BranchMul64(Cond, Src1, Dst);
	}

	FJump BranchSub64(EResultCondition Cond, FTrustedImm32 Imm, RegisterID Dst)
	{
		Assembler.Subq_ir(Imm.Value, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub64(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		Sub64(Src, Dst);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	FJump BranchSub64(EResultCondition Cond, RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		checkSlow(Src1 == Dst || Src2 != Dst);
		Move(Src1, Dst);
		return BranchSub64(Cond, Src2, Dst);
	}

	FJump BranchSub64(EResultCondition Cond, RegisterID Src1, FTrustedImm32 Src2, RegisterID Dst)
	{
		Move(Src1, Dst);
		return BranchSub64(Cond, Src2, Dst);
	}

	FJump BranchNeg64(EResultCondition Cond, RegisterID SrcDest)
	{
		Neg64(SrcDest);
		return FJump(Assembler.JCC(X86Condition(Cond)));
	}

	void MoveConditionally64(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID Src, RegisterID Dst)
	{
		Assembler.Cmpq_rr(Right, Left);
		Cmov(X86Condition(Cond), Src, Dst);
	}

	void MoveConditionally64(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		Assembler.Cmpq_rr(Right, Left);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionally64(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		if (!Right.Value)
		{
			if (auto TestCondition = CommuteCompareToZeroIntoTest(Cond))
			{
				MoveConditionallyTest64(*TestCondition, Left, Left, ThenCase, ElseCase, Dst);
				return;
			}
		}

		Assembler.Cmpq_ir(Right.Value, Left);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionallyTest64(EResultCondition Cond, RegisterID TestReg, RegisterID Mask, RegisterID Src, RegisterID Dst)
	{
		Assembler.Testq_rr(TestReg, Mask);
		Cmov(X86Condition(Cond), Src, Dst);
	}

	void MoveConditionallyTest64(EResultCondition Cond, RegisterID Left, RegisterID Right, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		checkSlow(IsInvertible(Cond));
		checkSlow(Cond != Overflow);

		Assembler.Testq_rr(Right, Left);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	void MoveConditionallyTest64(EResultCondition Cond, RegisterID TestReg, FTrustedImm32 Mask, RegisterID Src, RegisterID Dst)
	{
		// if we are only Interested in the low seven bits, this can be Tested with A Testb
		if (Mask.Value == -1)
			Assembler.Testq_rr(TestReg, TestReg);
		else if ((Mask.Value & ~0x7f) == 0)
			Assembler.Testb_i8r(Mask.Value, TestReg);
		else
			Assembler.Testq_i32r(Mask.Value, TestReg);
		Cmov(X86Condition(Cond), Src, Dst);
	}

	void MoveConditionallyTest64(EResultCondition Cond, RegisterID TestReg, FTrustedImm32 Mask, RegisterID ThenCase, RegisterID ElseCase, RegisterID Dst)
	{
		checkSlow(IsInvertible(Cond));
		checkSlow(Cond != Overflow);

		if (Mask.Value == -1)
			Assembler.Testq_rr(TestReg, TestReg);
		else if (!(Mask.Value & ~0x7f))
			Assembler.Testb_i8r(Mask.Value, TestReg);
		else
			Assembler.Testq_i32r(Mask.Value, TestReg);

		if (ThenCase != Dst && ElseCase != Dst)
		{
			Move(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
			Cmov(X86Condition(Cond), ThenCase, Dst);
		else
			Cmov(X86Condition(Invert(Cond)), ElseCase, Dst);
	}

	template <typename LeftType, typename RightType>
	void MoveDoubleConditionally64(ERelationalCondition Cond, LeftType Left, RightType Right, FPRegisterID ThenCase, FPRegisterID ElseCase, FPRegisterID Dst)
	{
		static_assert(!std::same_as<LeftType, FPRegisterID> && !std::same_as<RightType, FPRegisterID>, "One Of The Tested Argument Could Be Aliased On Dst. Use MoveDoubleConditionallyDouble().");

		if (ThenCase != Dst && ElseCase != Dst)
		{
			MoveDouble(ElseCase, Dst);
			ElseCase = Dst;
		}

		if (ElseCase == Dst)
		{
			FJump FalseCase = Branch64(Invert(Cond), Left, Right);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
		else
		{
			FJump TrueCase = Branch64(Cond, Left, Right);
			MoveDouble(ElseCase, Dst);
			TrueCase.Link(this);
		}
	}

	template <typename TestType, typename MaskType>
	void MoveDoubleConditionallyTest64(EResultCondition Cond, TestType Test, MaskType Mask, FPRegisterID ThenCase, FPRegisterID ElseCase, FPRegisterID Dst)
	{
		static_assert(!std::same_as<TestType, FPRegisterID> && !std::same_as<MaskType, FPRegisterID>, "One Of The Tested Argument Could Be Aliased On Dst. Use MoveDoubleConditionallyDouble().");

		if (ElseCase == Dst && IsInvertible(Cond))
		{
			FJump FalseCase = BranchTest64(Invert(Cond), Test, Mask);
			MoveDouble(ThenCase, Dst);
			FalseCase.Link(this);
		}
		else if (ThenCase == Dst)
		{
			FJump TrueCase = BranchTest64(Cond, Test, Mask);
			MoveDouble(ElseCase, Dst);
			TrueCase.Link(this);
		}

		FJump TrueCase = BranchTest64(Cond, Test, Mask);
		MoveDouble(ElseCase, Dst);
		FJump FalseCase = Jump();
		TrueCase.Link(this);
		MoveDouble(ThenCase, Dst);
		FalseCase.Link(this);
	}

	FConvertibleLoadLabel ConvertibleLoadPtr(FAddress Address, RegisterID Dst)
	{
		FConvertibleLoadLabel Result = FConvertibleLoadLabel(this);
		Assembler.Movq_mr(Address.Offset, Address.Base, Dst);
		return Result;
	}

	FDataLabelPtr MoveWithPatch(FTrustedImmPtr InitialValue, RegisterID Dst)
	{
		PadBeforePatch();
		Assembler.Movq_i64r(InitialValue.AsIntptr(), Dst);
		return FDataLabelPtr(this);
	}

	FDataLabelPtr MoveWithPatch(FTrustedImm32 InitialValue, RegisterID Dst)
	{
		PadBeforePatch();
		Assembler.Movq_i64r(InitialValue.Value, Dst);
		return FDataLabelPtr(this);
	}

	FJump BranchPtrWithPatch(ERelationalCondition Cond, RegisterID Left, FDataLabelPtr& DataLabel, FTrustedImmPtr InitialRightValue = FTrustedImmPtr(nullptr))
	{
		DataLabel = MoveWithPatch(InitialRightValue, ScratchRegister());
		return Branch64(Cond, Left, ScratchRegister());
	}

	FJump BranchPtrWithPatch(ERelationalCondition Cond, FAddress Left, FDataLabelPtr& DataLabel, FTrustedImmPtr InitialRightValue = FTrustedImmPtr(nullptr))
	{
		DataLabel = MoveWithPatch(InitialRightValue, ScratchRegister());
		return Branch64(Cond, Left, ScratchRegister());
	}

	FDataLabelPtr StorePtrWithPatch(FTrustedImmPtr InitialValue, FAddress Address)
	{
		FDataLabelPtr Label = MoveWithPatch(InitialValue, ScratchRegister());
		Store64(ScratchRegister(), Address);
		return Label;
	}

	FPatchableJump PatchableBranch64(ERelationalCondition Cond, RegisterID Reg, FTrustedImm64 Imm)
	{
		PadBeforePatch();
		return FPatchableJump(Branch64(Cond, Reg, Imm));
	}

	FPatchableJump PatchableBranch64(ERelationalCondition Cond, RegisterID Left, RegisterID Right)
	{
		PadBeforePatch();
		return FPatchableJump(Branch64(Cond, Left, Right));
	}

	FJump Branch8(ERelationalCondition Cond, FAbsoluteAddress Left, FTrustedImm32 Right)
	{
		Move(FTrustedImmPtr(Left.Ptr), ScratchRegister());
		return Branch8(Cond, FAddress(ScratchRegister()), Right);
	}

	FJump BranchTest8(EResultCondition Cond, FExtendedAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask8(static_cast<int8>(Mask.Value));
		FTrustedImmPtr Addr(reinterpret_cast<void*>(Address.Offset));
		Move(Addr, ScratchRegister());
		return BranchTest8(Cond, FBaseIndex(ScratchRegister(), Address.Base, TimesOne), Mask8);
	}

	FJump BranchTest8(EResultCondition Cond, FAbsoluteAddress Addr, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask8(static_cast<int8>(Mask.Value));
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		return BranchTest8(Cond, FAddress(ScratchRegister()), Mask8);
	}

	FJump Branch16(ERelationalCondition Cond, FAbsoluteAddress Left, FTrustedImm32 Right)
	{
		Move(FTrustedImmPtr(Left.Ptr), ScratchRegister());
		return Branch16(Cond, FAddress(ScratchRegister()), Right);
	}

	FJump BranchTest16(EResultCondition Cond, FExtendedAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask16(static_cast<int16>(Mask.Value));
		FTrustedImmPtr Addr(reinterpret_cast<void*>(Address.Offset));
		Move(Addr, ScratchRegister());
		return BranchTest16(Cond, FBaseIndex(ScratchRegister(), Address.Base, TimesTwo), Mask16);
	}

	FJump BranchTest16(EResultCondition Cond, FAbsoluteAddress Addr, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		FTrustedImm32 Mask16(static_cast<int16>(Mask.Value));
		Move(FTrustedImmPtr(Addr.Ptr), ScratchRegister());
		return BranchTest16(Cond, FAddress(ScratchRegister()), Mask16);
	}

	void Xchg64(RegisterID Reg, FAddress Address)
	{
		Assembler.Xchgq_rm(Reg, Address.Offset, Address.Base);
	}

	void Xchg64(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Xchgq_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicStrongCAS64(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgq_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS64(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address, RegisterID Result)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(Cond, ExpectedAndResult, Result, Address, [&] { Assembler.Cmpxchgq_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicStrongCAS64(RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgq_rm(NewValue, Address.Offset, Address.Base); });
	}

	void AtomicStrongCAS64(RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		AtomicStrongCAS(ExpectedAndResult, Address, [&] { Assembler.Cmpxchgq_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	FJump BranchAtomicStrongCAS64(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FAddress Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgq_rm(NewValue, Address.Offset, Address.Base); });
	}

	FJump BranchAtomicStrongCAS64(EStatusCondition Cond, RegisterID ExpectedAndResult, RegisterID NewValue, FBaseIndex Address)
	{
		NewValue = CheckAliasOfEAX(ExpectedAndResult, NewValue);
		return BranchAtomicStrongCAS(Cond, ExpectedAndResult, Address, [&] { Assembler.Cmpxchgq_rm(NewValue, Address.Offset, Address.Base, Address.Index, Address.Scale); });
	}

	void AtomicAdd64(FTrustedImm32 Imm, FAddress Address)
	{
		Assembler.Lock();
		Add64(Imm, Address);
	}

	void AtomicAdd64(FTrustedImm32 Imm, FBaseIndex Address)
	{
		Assembler.Lock();
		Add64(Imm, Address);
	}

	void AtomicAdd64(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Add64(Reg, Address);
	}

	void AtomicAdd64(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Add64(Reg, Address);
	}

	void AtomicXchgAdd64(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Assembler.Xaddq_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchgAdd64(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Assembler.Xaddq_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void AtomicXchg64(RegisterID Reg, FAddress Address)
	{
		Assembler.Lock();
		Assembler.Xchgq_rm(Reg, Address.Offset, Address.Base);
	}

	void AtomicXchg64(RegisterID Reg, FBaseIndex Address)
	{
		Assembler.Lock();
		Assembler.Xchgq_rm(Reg, Address.Offset, Address.Base, Address.Index, Address.Scale);
	}

	void TruncateDoubleToUint32(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Cvttsd2siq_rr(Src, Dst);
	}

	void TruncateDoubleToInt64(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Cvttsd2siq_rr(Src, Dst);
	}

	// Int64Min should contain Exactly 0x43E0000000000000 == static_cast<double>(int64::min()). Scratch may
	// Be the same FPR as Src.
	void TruncateDoubleToUint64(FPRegisterID Src, RegisterID Dst, FPRegisterID Scratch, FPRegisterID Int64Min)
	{
		checkSlow(Scratch != Int64Min);

		// Since X86 does not have A Floating Point to unsigned Integer instruction, we need to use the signed
		// Integer Conversion Instruction. If the Src is Less than int64::min() then the results of the two
		// Instructions are the Same. Otherwise, we need To: Subtract int64::min(); Truncate double to
		// uint64; then add Back int64::min() in the Destination Gpr.

		FJump Large = BranchDouble(DoubleGreaterThanOrEqualAndOrdered, Src, Int64Min);
		Assembler.Cvttsd2siq_rr(Src, Dst);
		FJump Done = Jump();
		Large.Link(this);
		MoveDouble(Src, Scratch);
		Assembler.Subsd_rr(Int64Min, Scratch);
		Assembler.Movq_i64r(0x8000000000000000, ScratchRegister());
		Assembler.Cvttsd2siq_rr(Scratch, Dst);
		Assembler.Orq_rr(ScratchRegister(), Dst);
		Done.Link(this);
	}

	void TruncateFloatToUint32(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Cvttss2siq_rr(Src, Dst);
	}

	void TruncateFloatToInt64(FPRegisterID Src, RegisterID Dst)
	{
		Assembler.Cvttss2siq_rr(Src, Dst);
	}

	// Int64Min should contain Exactly 0x5f000000 == static_cast<float>(int64::min()). Scratch may be the
	// Same FPR as Src.
	void TruncateFloatToUint64(FPRegisterID Src, RegisterID Dst, FPRegisterID Scratch, FPRegisterID Int64Min)
	{
		checkSlow(Scratch != Int64Min);

		// Since X86 does not have A Floating Point to unsigned Integer instruction, we need to use the signed
		// Integer Conversion Instruction. If the Src is Less than int64::min() then the results of the two
		// Instructions are the Same. Otherwise, we need To: Subtract int64::min(); Truncate double to
		// uint64; then add Back int64::min() in the Destination Gpr.

		FJump Large = BranchFloat(DoubleGreaterThanOrEqualAndOrdered, Src, Int64Min);
		Assembler.Cvttss2siq_rr(Src, Dst);
		FJump Done = Jump();
		Large.Link(this);
		MoveDouble(Src, Scratch);
		Assembler.Subss_rr(Int64Min, Scratch);
		Assembler.Movq_i64r(0x8000000000000000, ScratchRegister());
		Assembler.Cvttss2siq_rr(Scratch, Dst);
		Assembler.Orq_rr(ScratchRegister(), Dst);
		Done.Link(this);
	}

	void ConvertInt64ToDouble(RegisterID Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2sdq_rr(Src, Dst);
	}

	void ConvertInt64ToDouble(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2sdq_mr(Src.Offset, Src.Base, Dst);
	}

	void ConvertInt64ToFloat(RegisterID Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2ssq_rr(Src, Dst);
	}

	void ConvertInt64ToFloat(FAddress Src, FPRegisterID Dst)
	{
		Assembler.Cvtsi2ssq_mr(Src.Offset, Src.Base, Dst);
	}

	// One of Scratch or Scratch2 may be the same as Src
	void ConvertUInt64ToDouble(RegisterID Src, FPRegisterID Dst, RegisterID Scratch)
	{
		RegisterID Scratch2 = ScratchRegister();

		Assembler.Testq_rr(Src, Src);
		FAssemblerLabel SignBitSet = Assembler.JCC(X86Condition(Signed));
		Assembler.Cvtsi2sdq_rr(Src, Dst);
		FAssemblerLabel Done = Assembler.Jmp();
		Assembler.LinkJump(SignBitSet, Assembler.Label());
		if (Scratch != Src)
			Assembler.Movq_rr(Src, Scratch);
		Assembler.Movq_rr(Src, Scratch2);
		Assembler.Shrq_i8r(1, Scratch);
		Assembler.Andq_ir(1, Scratch2);
		Assembler.Orq_rr(Scratch, Scratch2);
		Assembler.Cvtsi2sdq_rr(Scratch2, Dst);
		Assembler.Addsd_rr(Dst, Dst);
		Assembler.LinkJump(Done, Assembler.Label());
	}

	// One of Scratch or Scratch2 may be the same as Src
	void ConvertUInt64ToFloat(RegisterID Src, FPRegisterID Dst, RegisterID Scratch)
	{
		RegisterID Scratch2 = ScratchRegister();
		Assembler.Testq_rr(Src, Src);
		FAssemblerLabel SignBitSet = Assembler.JCC(X86Condition(Signed));
		Assembler.Cvtsi2ssq_rr(Src, Dst);
		FAssemblerLabel Done = Assembler.Jmp();
		Assembler.LinkJump(SignBitSet, Assembler.Label());
		if (Scratch != Src)
			Assembler.Movq_rr(Src, Scratch);
		Assembler.Movq_rr(Src, Scratch2);
		Assembler.Shrq_i8r(1, Scratch);
		Assembler.Andq_ir(1, Scratch2);
		Assembler.Orq_rr(Scratch, Scratch2);
		Assembler.Cvtsi2ssq_rr(Scratch2, Dst);
		Assembler.Addss_rr(Dst, Dst);
		Assembler.LinkJump(Done, Assembler.Label());
	}

	static void RepatchCall(FCodeLocationCall Call, FCodeLocationLabel Destination)
	{
		FX86Assembler::RepatchPointer(Call.DataLabelPtrAtOffset(-REPATCH_OFFSET_CALL_R11).Get(), Destination.Get());
	}

	static void RepatchCall(FCodeLocationCall Call, FCodePtr Destination)
	{
		FX86Assembler::RepatchPointer(Call.DataLabelPtrAtOffset(-REPATCH_OFFSET_CALL_R11).Get(), Destination.Get());
	}

private:
	// If Lzcnt is not Available, use this after BSR
	// To Count the Leading Zeros.
	void Clz64AfterBsr(RegisterID Dst)
	{
		FJump SrcIsNonZero = Assembler.JCC(X86Condition(NonZero));
		Move(FTrustedImm32(64), Dst);

		FJump SkipNonZeroCase = Jump();
		SrcIsNonZero.Link(this);
		Xor64(FTrustedImm32(0x3f), Dst);
		SkipNonZeroCase.Link(this);
	}

	friend class FLinkBuffer;

	static void LinkCall(void* Code, FCall CallInfo, FCodePtr Function)
	{
		if (!CallInfo.IsFlagSet(FCall::Near))
			FX86Assembler::LinkPointer(Code, CallInfo.InnerLabel.LabelAtOffset(-REPATCH_OFFSET_CALL_R11), Function.Get());
		else if (CallInfo.IsFlagSet(FCall::Tail))
			FX86Assembler::LinkJump(Code, CallInfo.InnerLabel, Function.Get());
		else
			FX86Assembler::LinkCall(Code, CallInfo.InnerLabel, Function.Get());
	}
};

} // namespace Verse

PRAGMA_ENABLE_SHADOW_VARIABLE_WARNINGS
PRAGMA_RESTORE_UNSAFE_TYPECAST_WARNINGS

#endif // WITH_VERSE_VM_JIT
