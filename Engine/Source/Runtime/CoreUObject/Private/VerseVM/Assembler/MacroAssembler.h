// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2008-2024 Apple Inc. All rights reserved.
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

#if WITH_VERSE_VM_JIT

#if PLATFORM_CPU_X86_FAMILY
#include "VerseVM/Assembler/MacroAssemblerX86_64.h"
#elif PLATFORM_CPU_ARM_FAMILY
#include "VerseVM/Assembler/MacroAssemblerARM64.h"
#endif

namespace Verse
{

#if PLATFORM_CPU_X86_FAMILY
using FMacroAssemblerBase = FMacroAssemblerX86_64;
#elif PLATFORM_CPU_ARM_FAMILY
using FMacroAssemblerBase = FMacroAssemblerARM64;
#endif

// The architecture-neutral layer: pointer-sized operations, backwards branches, and the
// convenience helpers that are expressed in terms of the per-architecture emitters.
class FMacroAssembler : public FMacroAssemblerBase
{
public:
	using Base = FMacroAssemblerBase;

	static constexpr RegisterID NextRegister(RegisterID Reg)
	{
		return static_cast<RegisterID>(Reg + 1);
	}

	static constexpr FPRegisterID NextFPRegister(FPRegisterID Reg)
	{
		return static_cast<FPRegisterID>(Reg + 1);
	}

	static constexpr uint32 RegisterIndex(RegisterID Reg)
	{
		return Reg - FirstRegister();
	}

	static constexpr uint32 FPRegisterIndex(FPRegisterID Reg)
	{
		return Reg - FirstFPRegister();
	}

	static constexpr uint32 RegisterIndex(FPRegisterID Reg)
	{
		return FPRegisterIndex(Reg) + NumberOfRegisters();
	}

	static constexpr uint32 TotalNumberOfRegisters()
	{
		return NumberOfRegisters() + NumberOfFPRegisters();
	}

	template <typename... ArgTypes>
	auto MoveConditionallyTestPtr(ArgTypes&&... Args) -> decltype(auto)
	{
		return MoveConditionallyTest64(Forward<ArgTypes>(Args)...);
	}

	using Base::Add32;
	using Base::Add64;
	using Base::And32;
	using Base::And64;
	using Base::Branch32;
	using Base::Branch64;
	using Base::BranchAdd32;
	using Base::BranchMul32;
	using Base::BranchPtr;
	using Base::BranchSub32;
	using Base::BranchTest16;
	using Base::BranchTest8;
	using Base::Compare32;
	using Base::Compare64;
	using Base::ConvertInt32ToDouble;
	using Base::Invert;
	using Base::Jump;
	using Base::Lshift32;
	using Base::Move;
	using Base::MoveDouble;
	using Base::Mul32;
	using Base::Or32;
	using Base::Or64;
	using Base::Pop;
	using Base::Rshift32;
	using Base::Store32;
	using Base::Store64;
	using Base::Sub32;
	using Base::Sub64;
	using Base::Urshift32;
	using Base::Xor32;
	using Base::Xor64;

	static bool IsPtrAlignedAddressOffset(ptrdiff_t Value)
	{
		return Value == static_cast<int32>(Value);
	}

	// True if Branch8(Cond, A, B) equals Branch32(Cond, SignExt8(A), SignExt8(B)).
	static bool IsSigned(ERelationalCondition Cond)
	{
		switch (Cond)
		{
			case Equal:
			case NotEqual:
			case GreaterThan:
			case GreaterThanOrEqual:
			case LessThan:
			case LessThanOrEqual:
				return true;
			case Above:
			case AboveOrEqual:
			case Below:
			case BelowOrEqual:
				return false;
		}
		return false;
	}

	// True if Branch8(Cond, A, B) equals Branch32(Cond, ZeroExt8(A), ZeroExt8(B)).
	static bool IsUnsigned(ERelationalCondition Cond)
	{
		switch (Cond)
		{
			case Equal:
			case NotEqual:
			case Above:
			case AboveOrEqual:
			case Below:
			case BelowOrEqual:
				return true;
			case GreaterThan:
			case GreaterThanOrEqual:
			case LessThan:
			case LessThanOrEqual:
				return false;
		}
		return false;
	}

	static bool IsSigned(EResultCondition Cond)
	{
		switch (Cond)
		{
			case Signed:
			case PositiveOrZero:
			case Zero:
			case NonZero:
				return true;
			case Carry:
			case Overflow:
				return false;
		}
		return false;
	}

	static bool IsUnsigned(EResultCondition Cond)
	{
		switch (Cond)
		{
			case Zero:
			case NonZero:
				return true;
			case Carry:
			case Overflow:
			case Signed:
			case PositiveOrZero:
				return false;
		}
		return false;
	}

	static ERelationalCondition Flip(ERelationalCondition Cond)
	{
		switch (Cond)
		{
			case Equal:
			case NotEqual:
				return Cond;
			case Above:
				return Below;
			case AboveOrEqual:
				return BelowOrEqual;
			case Below:
				return Above;
			case BelowOrEqual:
				return AboveOrEqual;
			case GreaterThan:
				return LessThan;
			case GreaterThanOrEqual:
				return LessThanOrEqual;
			case LessThan:
				return GreaterThan;
			case LessThanOrEqual:
				return GreaterThanOrEqual;
		}
		checkNoEntry();
		return Equal;
	}

	// The condition that gives the same result when the operands are exchanged.
	static ERelationalCondition Commute(ERelationalCondition Condition)
	{
		switch (Condition)
		{
			case Equal:
			case NotEqual:
				return Condition;
			case Above:
				return Below;
			case AboveOrEqual:
				return BelowOrEqual;
			case Below:
				return Above;
			case BelowOrEqual:
				return AboveOrEqual;
			case GreaterThan:
				return LessThan;
			case GreaterThanOrEqual:
				return LessThanOrEqual;
			case LessThan:
				return GreaterThan;
			case LessThanOrEqual:
				return GreaterThanOrEqual;
		}
		checkNoEntry();
		return Condition;
	}

	// Stack access without moving the stack pointer.

	void Pop()
	{
		AddPtr(FTrustedImm32(sizeof(void*)), StackPointerRegister);
	}

	void Peek(RegisterID Dst, int32 Index = 0)
	{
		LoadPtr(FAddress(StackPointerRegister, Index * sizeof(void*)), Dst);
	}

	FAddress AddressForPoke(int32 Index)
	{
		return FAddress(StackPointerRegister, Index * sizeof(void*));
	}

	void Poke(RegisterID Src, int32 Index = 0)
	{
		StorePtr(Src, AddressForPoke(Index));
	}

	void Poke(FTrustedImm32 Value, int32 Index = 0)
	{
		Store32(Value, AddressForPoke(Index));
	}

	void Poke(FTrustedImmPtr Imm, int32 Index = 0)
	{
		StorePtr(Imm, AddressForPoke(Index));
	}

	void Poke(FPRegisterID Src, int32 Index = 0)
	{
		StoreDouble(Src, AddressForPoke(Index));
	}

	void Poke(FTrustedImm64 Value, int32 Index = 0)
	{
		Store64(Value, AddressForPoke(Index));
	}

	void Peek64(RegisterID Dst, int32 Index = 0)
	{
		Load64(FAddress(StackPointerRegister, Index * sizeof(void*)), Dst);
	}

	void Poke64(RegisterID Src, int32 Index = 0)
	{
		Store64(Src, AddressForPoke(Index));
	}

#if !PLATFORM_CPU_ARM_FAMILY
	void PushToSave(RegisterID Src)
	{
		Push(Src);
	}

	void PushToSaveImmediateWithoutTouchingRegisters(FTrustedImm32 Imm)
	{
		Push(Imm);
	}

	void PopToRestore(RegisterID Dst)
	{
		Pop(Dst);
	}

	void PushToSave(FPRegisterID Src)
	{
		SubPtr(FTrustedImm32(sizeof(double)), StackPointerRegister);
		StoreDouble(Src, FAddress(StackPointerRegister));
	}

	void PopToRestore(FPRegisterID Dst)
	{
		LoadDouble(FAddress(StackPointerRegister), Dst);
		AddPtr(FTrustedImm32(sizeof(double)), StackPointerRegister);
	}

	static constexpr ptrdiff_t PushToSaveByteOffset() { return sizeof(void*); }
#endif // !PLATFORM_CPU_ARM_FAMILY

	// Backwards branches, implemented with the forwards branch emitters.

	void BranchPtr(ERelationalCondition Cond, RegisterID Op1, FTrustedImmPtr Imm, FLabel Target)
	{
		BranchPtr(Cond, Op1, Imm).LinkTo(Target, this);
	}

	FJump Branch32(ERelationalCondition Cond, RegisterID Left, FAbsoluteAddress Right)
	{
		return Branch32(Flip(Cond), Right, Left);
	}

	void Branch32(ERelationalCondition Cond, RegisterID Op1, RegisterID Op2, FLabel Target)
	{
		Branch32(Cond, Op1, Op2).LinkTo(Target, this);
	}

	void Branch32(ERelationalCondition Cond, RegisterID Op1, FTrustedImm32 Imm, FLabel Target)
	{
		Branch32(Cond, Op1, Imm).LinkTo(Target, this);
	}

	void Branch32(ERelationalCondition Cond, RegisterID Left, FAddress Right, FLabel Target)
	{
		Branch32(Cond, Left, Right).LinkTo(Target, this);
	}

	FJump Branch32(ERelationalCondition Cond, FTrustedImm32 Left, RegisterID Right)
	{
		return Branch32(Commute(Cond), Right, Left);
	}

	void Compare32(ERelationalCondition Cond, FTrustedImm32 Left, RegisterID Right, RegisterID Dst)
	{
		Compare32(Commute(Cond), Right, Left, Dst);
	}

	void BranchTestPtr(EResultCondition Cond, RegisterID Reg, FLabel Target)
	{
		BranchTestPtr(Cond, Reg).LinkTo(Target, this);
	}

#if !PLATFORM_CPU_ARM_FAMILY
	FPatchableJump PatchableBranchPtr(ERelationalCondition Cond, FAddress Left, FTrustedImmPtr Right = FTrustedImmPtr(nullptr))
	{
		PadBeforePatch();
		return FPatchableJump(BranchPtr(Cond, Left, Right));
	}

	FPatchableJump PatchableBranchPtrWithPatch(ERelationalCondition Cond, FAddress Left, FDataLabelPtr& DataLabel, FTrustedImmPtr InitialRightValue = FTrustedImmPtr(nullptr))
	{
		PadBeforePatch();
		return FPatchableJump(BranchPtrWithPatch(Cond, Left, DataLabel, InitialRightValue));
	}

	FPatchableJump PatchableJump()
	{
		PadBeforePatch();
		return FPatchableJump(Jump());
	}

	FPatchableJump PatchableBranchTest32(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		PadBeforePatch();
		return FPatchableJump(BranchTest32(Cond, Reg, Mask));
	}

	FPatchableJump PatchableBranch32(ERelationalCondition Cond, RegisterID Reg, FTrustedImm32 Imm)
	{
		PadBeforePatch();
		return FPatchableJump(Branch32(Cond, Reg, Imm));
	}

	FPatchableJump PatchableBranch8(ERelationalCondition Cond, FAddress Address, FTrustedImm32 Imm)
	{
		PadBeforePatch();
		return FPatchableJump(Branch8(Cond, Address, Imm));
	}

	FPatchableJump PatchableBranch16(ERelationalCondition Cond, FAddress Address, FTrustedImm32 Imm)
	{
		PadBeforePatch();
		return FPatchableJump(Branch16(Cond, Address, Imm));
	}

	FPatchableJump PatchableBranch32(ERelationalCondition Cond, FAddress Address, FTrustedImm32 Imm)
	{
		PadBeforePatch();
		return FPatchableJump(Branch32(Cond, Address, Imm));
	}
#endif // !PLATFORM_CPU_ARM_FAMILY

	void JumpTo(FLabel Target)
	{
		Jump().LinkTo(Target, this);
	}

	void Move(FAddress Src, FAddress Dst, RegisterID Scratch)
	{
		LoadPtr(Src, Scratch);
		StorePtr(Scratch, Dst);
	}

	void Move32(FAddress Src, FAddress Dst, RegisterID Scratch)
	{
		Load32(Src, Scratch);
		Store32(Scratch, Dst);
	}

	void MoveFloat(FAddress Src, FAddress Dst, FPRegisterID Scratch)
	{
		LoadFloat(Src, Scratch);
		StoreFloat(Scratch, Dst);
	}

	void MoveDouble(FAddress Src, FAddress Dst, FPRegisterID Scratch)
	{
		if (Src == Dst)
		{
			return;
		}
		LoadDouble(Src, Scratch);
		StoreDouble(Scratch, Dst);
	}

	// Pointer-sized operations map onto the 64-bit emitters.

	void AddPtr(RegisterID Src, RegisterID Dst)
	{
		Add64(Src, Dst);
	}

	void AddPtr(RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		Add64(Left, Right, Dst);
	}

	void AddPtr(FAddress Src, RegisterID Dst)
	{
		Add64(Src, Dst);
	}

	void AddPtr(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		Add64(Imm, SrcDest);
	}

	void AddPtr(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		Add64(Imm, Src, Dst);
	}

	void AddPtr(FTrustedImmPtr Imm, RegisterID Src, RegisterID Dst)
	{
		Add64(FTrustedImm64(Imm), Src, Dst);
	}

	void AddPtr(FTrustedImm32 Imm, FAddress Address)
	{
		Add64(Imm, Address);
	}

	void AddPtr(FAbsoluteAddress Src, RegisterID Dst)
	{
		Add64(Src, Dst);
	}

	void AddPtr(FTrustedImmPtr Imm, RegisterID Dst)
	{
		Add64(FTrustedImm64(Imm), Dst);
	}

	void AddPtr(FTrustedImm32 Imm, FAbsoluteAddress Address)
	{
		Add64(Imm, Address);
	}

	void AndPtr(RegisterID Src, RegisterID Dst)
	{
		And64(Src, Dst);
	}

	void AndPtr(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		And64(Imm, SrcDest);
	}

	void AndPtr(FTrustedImmPtr Imm, RegisterID SrcDest)
	{
		And64(Imm, SrcDest);
	}

	void LshiftPtr(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		Lshift64(Imm, SrcDest);
	}

	void LshiftPtr(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Lshift64(Src, Imm, Dst);
	}

	void LshiftPtr(FTrustedImm32 Imm, RegisterID ShiftAmount, RegisterID Dst)
	{
		Lshift64(Imm, ShiftAmount, Dst);
	}

	void RshiftPtr(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		Rshift64(Imm, SrcDest);
	}

	void RshiftPtr(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Rshift64(Src, Imm, Dst);
	}

	void UrshiftPtr(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		Urshift64(Imm, SrcDest);
	}

	void UrshiftPtr(RegisterID ShiftAmount, RegisterID SrcDest)
	{
		Urshift64(ShiftAmount, SrcDest);
	}

	void UrshiftPtr(RegisterID Src, FTrustedImm32 Imm, RegisterID Dst)
	{
		Urshift64(Src, Imm, Dst);
	}

	void NegPtr(RegisterID Dst)
	{
		Neg64(Dst);
	}

	void NegPtr(RegisterID Src, RegisterID Dst)
	{
		Neg64(Src, Dst);
	}

	void OrPtr(RegisterID Src, RegisterID Dst)
	{
		Or64(Src, Dst);
	}

	void OrPtr(FTrustedImm32 Imm, RegisterID Dst)
	{
		Or64(Imm, Dst);
	}

	void OrPtr(FTrustedImmPtr Imm, RegisterID Dst)
	{
		Or64(FTrustedImm64(Imm), Dst);
	}

	void OrPtr(RegisterID Op1, RegisterID Op2, RegisterID Dst)
	{
		Or64(Op1, Op2, Dst);
	}

	void OrPtr(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		Or64(Imm, Src, Dst);
	}

	void RotateRightPtr(FTrustedImm32 Imm, RegisterID SrcDst)
	{
		RotateRight64(Imm, SrcDst);
	}

	void SubPtr(RegisterID Src, RegisterID Dst)
	{
		Sub64(Src, Dst);
	}

	void SubPtr(RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		Sub64(Left, Right, Dst);
	}

	void SubPtr(FTrustedImm32 Imm, RegisterID Dst)
	{
		Sub64(Imm, Dst);
	}

	void SubPtr(RegisterID Left, FTrustedImm32 Right, RegisterID Dst)
	{
		Sub64(Left, Right, Dst);
	}

	void SubPtr(FTrustedImmPtr Imm, RegisterID Dst)
	{
		Sub64(FTrustedImm64(Imm), Dst);
	}

	void XorPtr(RegisterID Src, RegisterID Dst)
	{
		Xor64(Src, Dst);
	}

	void XorPtr(FAddress Src, RegisterID Dst)
	{
		Xor64(Src, Dst);
	}

	void XorPtr(RegisterID Src, FAddress Dst)
	{
		Xor64(Src, Dst);
	}

	void XorPtr(FTrustedImm32 Imm, RegisterID SrcDest)
	{
		Xor64(Imm, SrcDest);
	}

	void XorPtr(FTrustedImmPtr Imm, RegisterID SrcDest)
	{
		Xor64(FTrustedImm64(Imm), SrcDest);
	}

	void LoadPtr(FAddress Address, RegisterID Dst)
	{
		Load64(Address, Dst);
	}

	void LoadPtr(FBaseIndex Address, RegisterID Dst)
	{
		Load64(Address, Dst);
	}

	void LoadPtr(const void* Address, RegisterID Dst)
	{
		Load64(Address, Dst);
	}

	void LoadPairPtr(RegisterID Src, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair64(Src, Dest1, Dest2);
	}

	void LoadPairPtr(RegisterID Src, FTrustedImm32 Offset, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair64(Src, Offset, Dest1, Dest2);
	}

	void LoadPairPtr(FAddress Src, RegisterID Dest1, RegisterID Dest2)
	{
		LoadPair64(Src, Dest1, Dest2);
	}

	void StorePtr(RegisterID Src, FAddress Address)
	{
		Store64(Src, Address);
	}

	void StorePtr(RegisterID Src, FBaseIndex Address)
	{
		Store64(Src, Address);
	}

	void StorePtr(RegisterID Src, void* Address)
	{
		Store64(Src, Address);
	}

	void StorePtr(FTrustedImmPtr Imm, FAddress Address)
	{
		Store64(FTrustedImm64(Imm), Address);
	}

	void StorePtr(FTrustedImm32 Imm, FAddress Address)
	{
		Store64(Imm, Address);
	}

	void StorePtr(FTrustedImmPtr Imm, FBaseIndex Address)
	{
		Store64(FTrustedImm64(Imm), Address);
	}

	void StorePairPtr(RegisterID Src1, RegisterID Src2, RegisterID Dst)
	{
		StorePair64(Src1, Src2, Dst);
	}

	void StorePairPtr(RegisterID Src1, RegisterID Src2, RegisterID Dst, FTrustedImm32 Offset)
	{
		StorePair64(Src1, Src2, Dst, Offset);
	}

	void StorePairPtr(RegisterID Src1, RegisterID Src2, FAddress Dst)
	{
		StorePair64(Src1, Src2, Dst);
	}

	void ComparePtr(ERelationalCondition Cond, RegisterID Left, FTrustedImm32 Right, RegisterID Dst)
	{
		Compare64(Cond, Left, Right, Dst);
	}

	void ComparePtr(ERelationalCondition Cond, RegisterID Left, RegisterID Right, RegisterID Dst)
	{
		Compare64(Cond, Left, Right, Dst);
	}

	void TestPtr(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask, RegisterID Dst)
	{
		Test64(Cond, Reg, Mask, Dst);
	}

	void TestPtr(EResultCondition Cond, RegisterID Reg, RegisterID Mask, RegisterID Dst)
	{
		Test64(Cond, Reg, Mask, Dst);
	}

	FJump BranchPtr(ERelationalCondition Cond, RegisterID Left, RegisterID Right)
	{
		return Branch64(Cond, Left, Right);
	}

	FJump BranchPtr(ERelationalCondition Cond, RegisterID Left, FTrustedImmPtr Right)
	{
		return Branch64(Cond, Left, FTrustedImm64(Right));
	}

	FJump BranchPtr(ERelationalCondition Cond, RegisterID Left, FAddress Right)
	{
		return Branch64(Cond, Left, Right);
	}

	FJump BranchPtr(ERelationalCondition Cond, FAddress Left, RegisterID Right)
	{
		return Branch64(Cond, Left, Right);
	}

	FJump BranchPtr(ERelationalCondition Cond, FAbsoluteAddress Left, RegisterID Right)
	{
		return Branch64(Cond, Left, Right);
	}

	FJump BranchPtr(ERelationalCondition Cond, FAddress Left, FTrustedImmPtr Right)
	{
		return Branch64(Cond, Left, FTrustedImm64(Right));
	}

	FJump BranchTestPtr(EResultCondition Cond, RegisterID Reg, RegisterID Mask)
	{
		return BranchTest64(Cond, Reg, Mask);
	}

	FJump BranchTestPtr(EResultCondition Cond, RegisterID Reg, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		return BranchTest64(Cond, Reg, Mask);
	}

	FJump BranchTestPtr(EResultCondition Cond, FAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		return BranchTest64(Cond, Address, Mask);
	}

	FJump BranchTestPtr(EResultCondition Cond, FAddress Address, RegisterID Reg)
	{
		return BranchTest64(Cond, Address, Reg);
	}

	FJump BranchTestPtr(EResultCondition Cond, FBaseIndex Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		return BranchTest64(Cond, Address, Mask);
	}

	FJump BranchTestPtr(EResultCondition Cond, FAbsoluteAddress Address, FTrustedImm32 Mask = FTrustedImm32(-1))
	{
		return BranchTest64(Cond, Address, Mask);
	}

	FJump BranchAddPtr(EResultCondition Cond, FTrustedImm32 Imm, RegisterID Dst)
	{
		return BranchAdd64(Cond, Imm, Dst);
	}

	FJump BranchAddPtr(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		return BranchAdd64(Cond, Src, Dst);
	}

	FJump BranchSubPtr(EResultCondition Cond, FTrustedImm32 Imm, RegisterID Dst)
	{
		return BranchSub64(Cond, Imm, Dst);
	}

	FJump BranchSubPtr(EResultCondition Cond, RegisterID Src, RegisterID Dst)
	{
		return BranchSub64(Cond, Src, Dst);
	}

	FJump BranchSubPtr(EResultCondition Cond, RegisterID Src1, FTrustedImm32 Src2, RegisterID Dst)
	{
		return BranchSub64(Cond, Src1, Src2, Dst);
	}

	void LoadRegWord(FAddress Address, RegisterID Dst)
	{
		Load64(Address, Dst);
	}

	void LoadRegWord(FBaseIndex Address, RegisterID Dst)
	{
		Load64(Address, Dst);
	}

	void LoadRegWord(const void* Address, RegisterID Dst)
	{
		Load64(Address, Dst);
	}

	void StoreRegWord(RegisterID Src, FAddress Address)
	{
		Store64(Src, Address);
	}

	void StoreRegWord(RegisterID Src, FBaseIndex Address)
	{
		Store64(Src, Address);
	}

	void StoreRegWord(RegisterID Src, void* Address)
	{
		Store64(Src, Address);
	}

	void StoreRegWord(FTrustedImm64 Imm, FAddress Address)
	{
		Store64(Imm, Address);
	}

	void Lea32(FAddress Address, RegisterID Dst)
	{
		Add32(FTrustedImm32(Address.Offset), Address.Base, Dst);
	}

	void Lea64(FAddress Address, RegisterID Dst)
	{
		Add64(FTrustedImm32(Address.Offset), Address.Base, Dst);
	}

	void Mul32(FTrustedImm32 Imm, RegisterID Src, RegisterID Dst)
	{
		const uint32 UnsignedValue = static_cast<uint32>(Imm.Value);
		if (UnsignedValue != 0 && FMath::IsPowerOfTwo(UnsignedValue))
		{
			Lshift32(Src, FTrustedImm32(static_cast<int32>(FMath::CountTrailingZeros(UnsignedValue))), Dst);
			return;
		}
		Base::Mul32(Imm, Src, Dst);
	}
};

// Scoped permission for the macro assembler to use its scratch register (r11) while in scope.
class FAllowMacroScratchRegisterUsage
{
public:
	FAllowMacroScratchRegisterUsage(FMacroAssembler& InMasm)
		: Masm(InMasm)
		, bOldValueOfAllowScratchRegister(InMasm.AllowScratchRegister)
	{
		Masm.AllowScratchRegister = true;
	}

	~FAllowMacroScratchRegisterUsage()
	{
		Masm.AllowScratchRegister = bOldValueOfAllowScratchRegister;
	}

private:
	FMacroAssembler& Masm;
	bool bOldValueOfAllowScratchRegister;
};

// Scoped prohibition on the macro assembler using its scratch register, for code that holds a live value in it.
class FDisallowMacroScratchRegisterUsage
{
public:
	FDisallowMacroScratchRegisterUsage(FMacroAssembler& InMasm)
		: Masm(InMasm)
		, bOldValueOfAllowScratchRegister(InMasm.AllowScratchRegister)
	{
		Masm.AllowScratchRegister = false;
	}

	~FDisallowMacroScratchRegisterUsage()
	{
		Masm.AllowScratchRegister = bOldValueOfAllowScratchRegister;
	}

private:
	FMacroAssembler& Masm;
	bool bOldValueOfAllowScratchRegister;
};

static_assert(!std::is_copy_constructible_v<FMacroAssembler>);
static_assert(!std::is_copy_assignable_v<FMacroAssembler>);
static_assert(!std::is_move_constructible_v<FMacroAssembler>);
static_assert(!std::is_move_assignable_v<FMacroAssembler>);

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
