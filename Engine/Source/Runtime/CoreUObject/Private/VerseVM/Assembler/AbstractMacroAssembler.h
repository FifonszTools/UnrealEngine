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

#if WITH_VERSE_VM_JIT

#include "Containers/UnrealString.h"
#include "VerseVM/Assembler/AssemblerBuffer.h"
#include "VerseVM/Assembler/AssemblerCommon.h"
#include "VerseVM/Assembler/CPU.h"
#include "VerseVM/Assembler/CodeLocation.h"
#include "VerseVM/Assembler/MacroAssemblerCodeRef.h"

namespace Verse
{

class FLinkBuffer;
class FAllowMacroScratchRegisterUsage;
class FDisallowMacroScratchRegisterUsage;

// Turns on assembly comment collection in the assemblers and disassembly logging in FLinkBuffer::FinalizeCode.
extern COREUOBJECT_API bool GVerseJITDumpDisassembly;

class FAbstractMacroAssemblerBase
{
public:
	enum class ECPUIDCheckState : uint8
	{
		NotChecked,
		Clear,
		Set
	};

	enum EStatusCondition
	{
		Success,
		Failure
	};

	static EStatusCondition Invert(EStatusCondition Condition)
	{
		switch (Condition)
		{
			case Success:
				return Failure;
			case Failure:
				return Success;
		}
		checkNoEntry();
		return Success;
	}
};

template <class AssemblerType>
class TAbstractMacroAssembler : public FAbstractMacroAssemblerBase
{
public:
	using FAbstractMacroAssemblerType = TAbstractMacroAssembler<AssemblerType>;
	using FAssemblerType = AssemblerType;

	using RegisterID = typename AssemblerType::RegisterID;
	using SPRegisterID = typename AssemblerType::SPRegisterID;
	using FPRegisterID = typename AssemblerType::FPRegisterID;

	static constexpr RegisterID FirstRegister() { return AssemblerType::FirstRegister(); }
	static constexpr RegisterID LastRegister() { return AssemblerType::LastRegister(); }
	static constexpr uint32 NumberOfRegisters() { return AssemblerType::NumberOfRegisters(); }
	static const char* GprName(RegisterID Id) { return AssemblerType::GprName(Id); }

	static constexpr SPRegisterID FirstSPRegister() { return AssemblerType::FirstSPRegister(); }
	static constexpr SPRegisterID LastSPRegister() { return AssemblerType::LastSPRegister(); }
	static constexpr uint32 NumberOfSPRegisters() { return AssemblerType::NumberOfSPRegisters(); }
	static const char* SprName(SPRegisterID Id) { return AssemblerType::SprName(Id); }

	static constexpr FPRegisterID FirstFPRegister() { return AssemblerType::FirstFPRegister(); }
	static constexpr FPRegisterID LastFPRegister() { return AssemblerType::LastFPRegister(); }
	static constexpr uint32 NumberOfFPRegisters() { return AssemblerType::NumberOfFPRegisters(); }
	static const char* FprName(FPRegisterID Id) { return AssemblerType::FprName(Id); }

	// Section 1: operand types.
	//
	// These describe the immediate and memory operands of the instructions to be planted.

	enum EScale
	{
		TimesOne,
		TimesTwo,
		TimesFour,
		TimesEight,
		ScalePtr = TimesEight,
	};

	// Index register extension for FBaseIndex. Only EExtend::None is encodable on x86-64; the
	// field exists so that ARM64 code can share the FBaseIndex type later.
	enum class EExtend : uint8
	{
		ZExt32,
		SExt32,
		None
	};

	struct FBaseIndex;

	static RegisterID WithSwappedRegister(RegisterID Original, RegisterID Left, RegisterID Right)
	{
		if (Original == Left)
		{
			return Right;
		}
		if (Original == Right)
		{
			return Left;
		}
		return Original;
	}

	// A simple base plus offset address.
	struct FAddress
	{
		explicit FAddress(RegisterID InBase, int32 InOffset = 0)
			: Base(InBase)
			, Offset(InOffset)
		{
		}

		FAddress WithOffset(int32 AdditionalOffset) const
		{
			return FAddress(Base, Offset + AdditionalOffset);
		}

		FAddress WithSwappedRegister(RegisterID Left, RegisterID Right) const
		{
			return FAddress(TAbstractMacroAssembler::WithSwappedRegister(Base, Left, Right), Offset);
		}

		FBaseIndex IndexedBy(RegisterID Index, EScale Scale) const;

		bool operator==(const FAddress& Other) const { return Base == Other.Base && Offset == Other.Offset; }

		RegisterID Base;
		int32 Offset;
	};

	struct FPreIndexAddress
	{
		explicit FPreIndexAddress(RegisterID InBase, int32 InIndex = 0)
			: Base(InBase)
			, Index(InIndex)
		{
		}

		RegisterID Base;
		int32 Index;
	};

	struct FPostIndexAddress
	{
		explicit FPostIndexAddress(RegisterID InBase, int32 InIndex = 0)
			: Base(InBase)
			, Index(InIndex)
		{
		}

		RegisterID Base;
		int32 Index;
	};

	struct FExtendedAddress
	{
		explicit FExtendedAddress(RegisterID InBase, intptr_t InOffset = 0)
			: Base(InBase)
			, Offset(InOffset)
		{
		}

		bool operator==(const FExtendedAddress& Other) const { return Base == Other.Base && Offset == Other.Offset; }

		RegisterID Base;
		intptr_t Offset;
	};

	// Base + Index * Scale + Offset.
	struct FBaseIndex
	{
		FBaseIndex(RegisterID InBase, RegisterID InIndex, EScale InScale, int32 InOffset = 0, EExtend InExtend = EExtend::None)
			: Base(InBase)
			, Index(InIndex)
			, Scale(InScale)
			, Offset(InOffset)
			, Extend(InExtend)
		{
#if !PLATFORM_CPU_ARM_FAMILY
			checkSlow(Extend == EExtend::None);
#endif
		}

		FBaseIndex WithOffset(int32 AdditionalOffset) const
		{
			return FBaseIndex(Base, Index, Scale, Offset + AdditionalOffset, Extend);
		}

		FBaseIndex WithSwappedRegister(RegisterID Left, RegisterID Right) const
		{
			return FBaseIndex(TAbstractMacroAssembler::WithSwappedRegister(Base, Left, Right), TAbstractMacroAssembler::WithSwappedRegister(Index, Left, Right), Scale, Offset, Extend);
		}

		bool operator==(const FBaseIndex& Other) const
		{
			return Base == Other.Base && Index == Other.Index && Scale == Other.Scale && Offset == Other.Offset && Extend == Other.Extend;
		}

		RegisterID Base;
		RegisterID Index;
		EScale Scale;
		int32 Offset;
		EExtend Extend;
	};

	// A memory operand given by an absolute pointer.
	struct FAbsoluteAddress
	{
		explicit FAbsoluteAddress(const void* InPtr)
			: Ptr(InPtr)
		{
		}

		const void* Ptr;
	};

	// Empty base of the immediate types, for template overloads on "any immediate".
	struct FTrustedImm
	{
	};

	// A pointer sized immediate. Wrapped so that it cannot be confused with an absolute address operand.
	struct FTrustedImmPtr : public FTrustedImm
	{
		constexpr FTrustedImmPtr() = default;

		explicit constexpr FTrustedImmPtr(const void* InValue)
			: Value(InValue)
		{
		}

		template <typename ReturnType, typename... ArgumentTypes>
		explicit FTrustedImmPtr(ReturnType (*InValue)(ArgumentTypes...))
			: Value(reinterpret_cast<void*>(InValue))
		{
		}

#if PLATFORM_WINDOWS && PLATFORM_COMPILER_CLANG && PLATFORM_CPU_X86_FAMILY
		template <typename ReturnType, typename... ArgumentTypes>
		explicit FTrustedImmPtr(ReturnType(__attribute__((sysv_abi)) * InValue)(ArgumentTypes...))
			: Value(reinterpret_cast<void*>(InValue))
		{
		}
#endif

		explicit constexpr FTrustedImmPtr(std::nullptr_t)
		{
		}

		explicit constexpr FTrustedImmPtr(size_t InValue)
			: Value(reinterpret_cast<void*>(InValue))
		{
		}

		intptr_t AsIntptr() const
		{
			return reinterpret_cast<intptr_t>(Value);
		}

		void* AsPtr() const
		{
			return const_cast<void*>(Value);
		}

		const void* Value = nullptr;
	};

	// A 32-bit immediate. Wrapped so that RegisterIDs (plain enums) cannot be passed as immediates by accident.
	struct FTrustedImm32 : public FTrustedImm
	{
		constexpr FTrustedImm32() = default;

		explicit constexpr FTrustedImm32(int32 InValue)
			: Value(InValue)
		{
		}

		int32 Value = 0;
	};

	struct FTrustedImm64 : public FTrustedImm
	{
		constexpr FTrustedImm64() = default;

		explicit constexpr FTrustedImm64(int64 InValue)
			: Value(InValue)
		{
		}

		explicit constexpr FTrustedImm64(FTrustedImmPtr Ptr)
			: Value(Ptr.AsIntptr())
		{
		}

		int64 Value = 0;
	};

	// JavaScriptCore blinded these against JIT spraying. Verse has no untrusted constants, so they
	// are plain trusted immediates kept as distinct names for source compatibility.
	struct FImmPtr : public FTrustedImmPtr
	{
		using FTrustedImmPtr::FTrustedImmPtr;
		constexpr FTrustedImmPtr AsTrustedImmPtr() const { return *this; }
	};

	struct FImm32 : public FTrustedImm32
	{
		using FTrustedImm32::FTrustedImm32;
		constexpr FTrustedImm32 AsTrustedImm32() const { return *this; }
	};

	struct FImm64 : public FTrustedImm64
	{
		using FTrustedImm64::FTrustedImm64;
		constexpr FTrustedImm64 AsTrustedImm64() const { return *this; }
	};

	// Section 2: code buffer handles.
	//
	// These reference items in the code buffer during generation, e.g. an FJump records a jump
	// instruction so that it can be linked to a label later.

	class FJump;

	class FLabel
	{
		friend class TAbstractMacroAssembler<AssemblerType>;
		friend class FJump;
		friend class FLinkBuffer;

	public:
		FLabel() = default;

		FLabel(FAbstractMacroAssemblerType& Masm)
			: FLabel(&Masm)
		{
		}

		FLabel(FAbstractMacroAssemblerType* Masm)
			: InnerLabel(Masm->Assembler.Label())
		{
			Masm->InvalidateAllTempRegisters();
		}

		bool operator==(const FLabel& Other) const { return InnerLabel == Other.InnerLabel; }

		bool IsSet() const { return InnerLabel.IsSet(); }

	private:
		FAssemblerLabel InnerLabel;
	};

	// Records a LoadPtr(FAddress(A, I), B) that can later be patched into AddPtr(FTrustedImmPtr(I), A, B).
	class FConvertibleLoadLabel
	{
		friend class TAbstractMacroAssembler<AssemblerType>;
		friend class FLinkBuffer;

	public:
		FConvertibleLoadLabel() = default;

		FConvertibleLoadLabel(FAbstractMacroAssemblerType* Masm)
			: InnerLabel(Masm->Assembler.Label())
		{
		}

		bool IsSet() const { return InnerLabel.IsSet(); }

	private:
		FAssemblerLabel InnerLabel;
	};

	// A location in the code holding a pointer to be patched after generation.
	class FDataLabelPtr
	{
		friend class TAbstractMacroAssembler<AssemblerType>;
		friend class FLinkBuffer;

	public:
		FDataLabelPtr() = default;

		FDataLabelPtr(FAbstractMacroAssemblerType* Masm)
			: InnerLabel(Masm->Assembler.Label())
		{
		}

		bool IsSet() const { return InnerLabel.IsSet(); }

	private:
		FAssemblerLabel InnerLabel;
	};

	// A location in the code holding a 32-bit constant to be patched after generation.
	class FDataLabel32
	{
		friend class TAbstractMacroAssembler<AssemblerType>;
		friend class FLinkBuffer;

	public:
		FDataLabel32() = default;

		FDataLabel32(FAbstractMacroAssemblerType* Masm)
			: InnerLabel(Masm->Assembler.Label())
		{
		}

		FAssemblerLabel Label() const { return InnerLabel; }

	private:
		FAssemblerLabel InnerLabel;
	};

	// A location in the code holding a compact (8-bit) immediate to be patched after generation.
	class FDataLabelCompact
	{
		friend class TAbstractMacroAssembler<AssemblerType>;
		friend class FLinkBuffer;

	public:
		FDataLabelCompact() = default;

		FDataLabelCompact(FAbstractMacroAssemblerType* Masm)
			: InnerLabel(Masm->Assembler.Label())
		{
		}

		FDataLabelCompact(FAssemblerLabel InLabel)
			: InnerLabel(InLabel)
		{
		}

		FAssemblerLabel Label() const { return InnerLabel; }

	private:
		FAssemblerLabel InnerLabel;
	};

	// A reference to a call instruction, used to link it to its destination.
	class FCall
	{
		friend class TAbstractMacroAssembler<AssemblerType>;

	public:
		enum EFlags
		{
			None = 0x0,
			Linkable = 0x1,
			Near = 0x2,
			Tail = 0x4,
			LinkableNear = Linkable | Near,
			LinkableNearTail = Linkable | Near | Tail,
		};

		FCall()
			: CallFlags(None)
		{
		}

		FCall(FAssemblerLabel Jmp, EFlags InFlags)
			: InnerLabel(Jmp)
			, CallFlags(InFlags)
		{
		}

		bool IsFlagSet(EFlags Flag) const
		{
			return CallFlags & Flag;
		}

		FAssemblerLabel InnerLabel;

	private:
		EFlags CallFlags;
	};

	// A reference to a jump instruction, used to link it to its destination.
	class FJump
	{
		friend class TAbstractMacroAssembler<AssemblerType>;
		friend class FCall;
		friend class FLinkBuffer;

	public:
		FJump() = default;

#if PLATFORM_CPU_ARM_FAMILY
		FJump(FAssemblerLabel Jmp, typename AssemblerType::JumpType InType = AssemblerType::JumpNoCondition, typename AssemblerType::Condition InCondition = AssemblerType::ConditionInvalid)
			: InnerLabel(Jmp)
			, Type(InType)
			, Condition(InCondition)
		{
		}

		FJump(FAssemblerLabel Jmp, typename AssemblerType::JumpType InType, typename AssemblerType::Condition InCondition, bool bInIs64Bit, RegisterID InCompareRegister)
			: InnerLabel(Jmp)
			, Type(InType)
			, Condition(InCondition)
			, bIs64Bit(bInIs64Bit)
			, CompareRegister(InCompareRegister)
		{
		}

		FJump(FAssemblerLabel Jmp, typename AssemblerType::JumpType InType, typename AssemblerType::Condition InCondition, uint32 InBitNumber, RegisterID InCompareRegister)
			: InnerLabel(Jmp)
			, BitNumber(InBitNumber)
			, Type(InType)
			, Condition(InCondition)
			, CompareRegister(InCompareRegister)
		{
		}
#else
		FJump(FAssemblerLabel Jmp)
			: InnerLabel(Jmp)
		{
		}
#endif

		FLabel Label() const
		{
			FLabel Result;
			Result.InnerLabel = InnerLabel;
			return Result;
		}

		void Link(FAbstractMacroAssemblerType& Masm) const { Link(&Masm); }
		void Link(FAbstractMacroAssemblerType* Masm) const
		{
			Masm->InvalidateAllTempRegisters();
#if PLATFORM_CPU_ARM_FAMILY
			if (Type == AssemblerType::JumpCompareAndBranch || Type == AssemblerType::JumpCompareAndBranchFixedSize)
			{
				Masm->Assembler.linkJump(InnerLabel, Masm->Assembler.Label(), Type, Condition, bIs64Bit, CompareRegister);
			}
			else if (Type == AssemblerType::JumpTestBit || Type == AssemblerType::JumpTestBitFixedSize)
			{
				Masm->Assembler.linkJump(InnerLabel, Masm->Assembler.Label(), Type, Condition, BitNumber, CompareRegister);
			}
			else
			{
				Masm->Assembler.linkJump(InnerLabel, Masm->Assembler.Label(), Type, Condition);
			}
#else
			Masm->Assembler.LinkJump(InnerLabel, Masm->Assembler.Label());
#endif
		}

		void LinkTo(FLabel InLabel, FAbstractMacroAssemblerType& Masm) const { LinkTo(InLabel, &Masm); }
		void LinkTo(FLabel InLabel, FAbstractMacroAssemblerType* Masm) const
		{
#if PLATFORM_CPU_ARM_FAMILY
			if (Type == AssemblerType::JumpCompareAndBranch || Type == AssemblerType::JumpCompareAndBranchFixedSize)
			{
				Masm->Assembler.linkJump(InnerLabel, InLabel.InnerLabel, Type, Condition, bIs64Bit, CompareRegister);
			}
			else if (Type == AssemblerType::JumpTestBit || Type == AssemblerType::JumpTestBitFixedSize)
			{
				Masm->Assembler.linkJump(InnerLabel, InLabel.InnerLabel, Type, Condition, BitNumber, CompareRegister);
			}
			else
			{
				Masm->Assembler.linkJump(InnerLabel, InLabel.InnerLabel, Type, Condition);
			}
#else
			Masm->Assembler.LinkJump(InnerLabel, InLabel.InnerLabel);
#endif
		}

		bool IsSet() const { return InnerLabel.IsSet(); }

	private:
		FAssemblerLabel InnerLabel;
#if PLATFORM_CPU_ARM_FAMILY
		uint32 BitNumber = 0;
		typename AssemblerType::JumpType Type = AssemblerType::JumpNoCondition;
		typename AssemblerType::Condition Condition = AssemblerType::ConditionInvalid;
		bool bIs64Bit = false;
		RegisterID CompareRegister = static_cast<RegisterID>(-1);
#endif
	};

	// A jump padded so that it can be re-targeted after the code has been finalized.
	struct FPatchableJump
	{
		FPatchableJump() = default;

		explicit FPatchableJump(FJump InJump)
			: Jump(InJump)
		{
		}

		operator FJump&() { return Jump; }

		FJump Jump;
	};

	// A set of jumps that all link to the same destination.
	class FJumpList
	{
	public:
		using FJumpVector = TArray<FJump, TInlineAllocator<2>>;

		FJumpList() = default;

		FJumpList(FJump Jump)
		{
			if (Jump.IsSet())
			{
				Append(Jump);
			}
		}

		void Link(FAbstractMacroAssemblerType& Masm) const { Link(&Masm); }
		void Link(FAbstractMacroAssemblerType* Masm) const
		{
			for (const FJump& Jump : StoredJumps)
			{
				Jump.Link(Masm);
			}
		}

		void LinkTo(FLabel InLabel, FAbstractMacroAssemblerType* Masm) const
		{
			for (const FJump& Jump : StoredJumps)
			{
				Jump.LinkTo(InLabel, Masm);
			}
		}

		void Append(FJump Jump)
		{
			if (Jump.IsSet())
			{
				StoredJumps.Add(Jump);
			}
		}

		void Append(const FJumpList& Other)
		{
			StoredJumps.Append(Other.StoredJumps);
		}

		bool IsEmpty() const
		{
			return StoredJumps.IsEmpty();
		}

		void Clear()
		{
			StoredJumps.Reset();
		}

		void Shrink(int32 Num)
		{
			StoredJumps.SetNum(Num);
		}

		const FJumpVector& Jumps() const { return StoredJumps; }

	private:
		FJumpVector StoredJumps;
	};

	// Section 3: misc admin methods.

	FLabel Label()
	{
		return FLabel(this);
	}

	// Patchable sequences must not share a byte with the preceding instruction; taking a label is enough on x86.
	void PadBeforePatch()
	{
		(void)Label();
	}

	FLabel Align()
	{
		Assembler.Align(16);
		return FLabel(this);
	}

	template <typename T, typename U>
	static ptrdiff_t DifferenceBetween(T From, U To)
	{
		return AssemblerType::GetDifferenceBetweenLabels(From.InnerLabel, To.InnerLabel);
	}

	static ptrdiff_t DifferenceBetweenCodePtr(const FCodePtr& A, const FCodePtr& B)
	{
		return B.template DataLocation<ptrdiff_t>() - A.template DataLocation<ptrdiff_t>();
	}

	uint32 DebugOffset() { return Assembler.DebugOffset(); }

	FORCEINLINE static void CacheFlush(void* Code, size_t Size)
	{
		AssemblerType::CacheFlush(Code, Size);
	}

	static void LinkJump(void* Code, FJump Jump, FCodeLocationLabel Target)
	{
		AssemblerType::LinkJump(Code, Jump.InnerLabel, Target.Get());
	}

	static void LinkPointer(void* Code, FAssemblerLabel InLabel, void* Value)
	{
		AssemblerType::LinkPointer(Code, InLabel, Value);
	}

	static void LinkPointer(void* Code, FAssemblerLabel InLabel, FCodePtr Value)
	{
		AssemblerType::LinkPointer(Code, InLabel, Value.Get());
	}

	static void* GetLinkerAddress(void* Code, FAssemblerLabel InLabel)
	{
		return AssemblerType::GetRelocatedAddress(Code, InLabel);
	}

	static uint32 GetLinkerCallReturnOffset(FCall Call)
	{
		return AssemblerType::GetCallReturnOffset(Call.InnerLabel);
	}

	static void RepatchJump(FCodeLocationJump Jump, FCodeLocationLabel Destination)
	{
		AssemblerType::RelinkJump(Jump.Get(), Destination.Get());
	}

	static void RepatchNearCall(FCodeLocationNearCall NearCall, FCodeLocationLabel Destination)
	{
		switch (NearCall.CallMode())
		{
			case ENearCallMode::Tail:
				AssemblerType::RelinkTailCall(NearCall.Get(), Destination.Get());
				return;
			case ENearCallMode::Regular:
				AssemblerType::RelinkCall(NearCall.Get(), Destination.Get());
				return;
		}
		checkNoEntry();
	}

	static void RepatchPointer(FCodeLocationDataLabelPtr DataLabelPtr, void* Value)
	{
		AssemblerType::RepatchPointer(DataLabelPtr.Get(), Value);
	}

	static void* ReadPointer(FCodeLocationDataLabelPtr DataLabelPtr)
	{
		return AssemblerType::ReadPointer(DataLabelPtr.Get());
	}

	// Link tasks run inside FLinkBuffer::FinalizeCode with the FLinkBuffer as argument. Callers
	// need the complete FLinkBuffer type, i.e. must include LinkBuffer.h.
	template <typename FunctorType>
	void AddLinkTask(FunctorType&& Functor)
	{
		LinkTasks.Emplace(Forward<FunctorType>(Functor));
	}

	// Runs after all regular link tasks.
	template <typename FunctorType>
	void AddLateLinkTask(FunctorType&& Functor)
	{
		LateLinkTasks.Emplace(Forward<FunctorType>(Functor));
	}

	void EmitNops(size_t MemoryToFillWithNopsInBytes)
	{
		FAssemblerBuffer& Buffer = Assembler.Buffer();
		const size_t StartCodeSize = Buffer.CodeSize();
		const size_t TargetCodeSize = StartCodeSize + MemoryToFillWithNopsInBytes;
		Buffer.EnsureSpace(static_cast<uint32>(MemoryToFillWithNopsInBytes));
		AssemblerType::FillNops(static_cast<uint8*>(Buffer.Data()) + StartCodeSize, MemoryToFillWithNopsInBytes);
		Buffer.SetCodeSize(TargetCodeSize);
	}

	// Attaches a comment to the next emitted instruction for the disassembly dump. Free when dumping is off.
	void Comment(FString&& Text)
	{
		if (GVerseJITDumpDisassembly)
		{
			Comments.Emplace(Label(), MoveTemp(Text));
		}
	}

	void Comment(const TCHAR* Text)
	{
		if (GVerseJITDumpDisassembly)
		{
			Comments.Emplace(Label(), FString(Text));
		}
	}

protected:
	TAbstractMacroAssembler() = default;
	TAbstractMacroAssembler(const TAbstractMacroAssembler&) = delete;
	TAbstractMacroAssembler& operator=(const TAbstractMacroAssembler&) = delete;
	TAbstractMacroAssembler(TAbstractMacroAssembler&&) = delete;
	TAbstractMacroAssembler& operator=(TAbstractMacroAssembler&&) = delete;

	class FCachedTempRegister
	{
	public:
		FCachedTempRegister(FAbstractMacroAssemblerType* InMasm, RegisterID InRegisterID)
			: Masm(InMasm)
			, RegID(InRegisterID)
			, StoredValue(0)
			, ValidBit(1u << static_cast<uint32>(InRegisterID))
		{
			checkSlow(static_cast<uint32>(InRegisterID) < (sizeof(uint32) * 8));
		}

		FORCEINLINE RegisterID RegisterIDInvalidate()
		{
			Invalidate();
			return RegID;
		}

		FORCEINLINE RegisterID RegisterIDNoInvalidate() { return RegID; }

		bool Value(intptr_t& OutValue)
		{
			OutValue = StoredValue;
			return Masm->IsTempRegisterValid(ValidBit);
		}

		void SetValue(intptr_t InValue)
		{
			StoredValue = InValue;
			Masm->SetTempRegisterValid(ValidBit);
		}

		FORCEINLINE void Invalidate() { Masm->ClearTempRegisterValid(ValidBit); }

	private:
		FAbstractMacroAssemblerType* Masm;
		RegisterID RegID;
		intptr_t StoredValue;
		uint32 ValidBit;
	};

	FORCEINLINE void InvalidateAllTempRegisters() { TempRegistersValidBits = 0; }
	FORCEINLINE bool IsTempRegisterValid(uint32 Mask) const { return (TempRegistersValidBits & Mask) != 0; }
	FORCEINLINE void ClearTempRegisterValid(uint32 Mask) { TempRegistersValidBits &= ~Mask; }
	FORCEINLINE void SetTempRegisterValid(uint32 Mask) { TempRegistersValidBits |= Mask; }

public:
	AssemblerType Assembler;

protected:
	friend class FLinkBuffer;
	friend class FAllowMacroScratchRegisterUsage;
	friend class FDisallowMacroScratchRegisterUsage;

	uint32 TempRegistersValidBits = 0;
	bool AllowScratchRegister = true;

	TArray<TPair<FLabel, FString>> Comments;

	TArray<TFunction<void(FLinkBuffer&)>> LinkTasks;
	TArray<TFunction<void(FLinkBuffer&)>> LateLinkTasks;
};

template <class AssemblerType>
inline typename TAbstractMacroAssembler<AssemblerType>::FBaseIndex
TAbstractMacroAssembler<AssemblerType>::FAddress::IndexedBy(
	typename TAbstractMacroAssembler<AssemblerType>::RegisterID Index,
	typename TAbstractMacroAssembler<AssemblerType>::EScale Scale) const
{
	return FBaseIndex(Base, Index, Scale, Offset);
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
