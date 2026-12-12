// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2012-2023 Apple Inc. All rights reserved.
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

#if PLATFORM_MAC && PLATFORM_CPU_ARM_FAMILY
#include <pthread.h>
#endif

namespace Verse
{

template <size_t Bits, typename Type>
FORCEINLINE constexpr bool IsInt(Type Value)
{
	static_assert(std::is_signed_v<Type>);
	constexpr size_t Shift = sizeof(Type) * 8 - Bits;
	static_assert(sizeof(Type) * 8 > Shift, "Shift is larger than the size of the value");
	using UnsignedType = std::make_unsigned_t<Type>;
	return (static_cast<Type>(static_cast<UnsignedType>(Value) << Shift) >> Shift) == Value;
}

template <typename IntType>
FORCEINLINE constexpr bool IsRepresentableAs(int64 Value)
{
	return Value >= std::numeric_limits<IntType>::min() && Value <= std::numeric_limits<IntType>::max();
}

FORCEINLINE constexpr bool CanSignExtend8To32(int32 Value)
{
	return Value == static_cast<int32>(static_cast<int8>(Value));
}

FORCEINLINE constexpr bool CanSignExtend32To64(int64 Value)
{
	return Value == static_cast<int64>(static_cast<int32>(Value));
}

template <typename T>
FORCEINLINE constexpr T NegateWrapping(T Value)
{
	using UnsignedType = std::make_unsigned_t<T>;
	return static_cast<T>(static_cast<UnsignedType>(0) - static_cast<UnsignedType>(Value));
}

struct FScopedJITWriteScope
{
#if PLATFORM_MAC && PLATFORM_CPU_ARM_FAMILY
	FScopedJITWriteScope()
	{
		if (pthread_jit_write_protect_supported_np())
		{
			if (WriteDepth++ == 0)
			{
				pthread_jit_write_protect_np(false);
			}
		}
	}

	~FScopedJITWriteScope()
	{
		if (pthread_jit_write_protect_supported_np())
		{
			if (--WriteDepth == 0)
			{
				pthread_jit_write_protect_np(true);
			}
		}
	}

	FScopedJITWriteScope(const FScopedJITWriteScope&) = delete;
	FScopedJITWriteScope& operator=(const FScopedJITWriteScope&) = delete;

private:
	static inline thread_local int32 WriteDepth = 0;
#endif
};

FORCEINLINE void* PerformJITMemcpyAtomic32(void* Dst, const void* Src, size_t Num)
{
	V_DIE_IF((reinterpret_cast<uintptr_t>(Dst) & 0x3) != 0);
	V_DIE_IF((Num & 0x3) != 0);
	FScopedJITWriteScope WriteScope;
	volatile int32* DstWords = reinterpret_cast<volatile int32*>(Dst);
	const uint8* SrcBytes = static_cast<const uint8*>(Src);
	const size_t NumWords = Num / sizeof(int32);
	for (size_t Index = 0; Index < NumWords; ++Index)
	{
		FPlatformAtomics::AtomicStore_Relaxed(DstWords + Index, FPlatformMemory::ReadUnaligned<int32>(SrcBytes + Index * sizeof(int32)));
	}
	return Dst;
}

FORCEINLINE void* PerformJITMemcpy(void* Dst, const void* Src, size_t Num)
{
	if ((reinterpret_cast<uintptr_t>(Dst) & 0x3) == 0 && (Num & 0x3) == 0)
	{
		return PerformJITMemcpyAtomic32(Dst, Src, Num);
	}
	FScopedJITWriteScope WriteScope;
	return FMemory::Memcpy(Dst, Src, Num);
}

#if PLATFORM_CPU_ARM_FAMILY

FORCEINLINE constexpr bool IsInt9(int32 Value)
{
	return Value == ((Value << 23) >> 23);
}

template <typename Type>
FORCEINLINE constexpr bool IsUInt12(Type Value)
{
	using Promoted = std::common_type_t<Type, int>;
	return !(static_cast<Promoted>(Value) & ~static_cast<Promoted>(0xfff));
}

template <int DataSize>
FORCEINLINE constexpr bool IsValidScaledUImm12(int32 Offset)
{
	const int32 MaxPImm = 4095 * (DataSize / 8);
	if (Offset < 0 || Offset > MaxPImm)
	{
		return false;
	}
	return (Offset & ((DataSize / 8) - 1)) == 0;
}

FORCEINLINE constexpr bool IsValidSignedImm9(int32 Value)
{
	return IsInt9(Value);
}

FORCEINLINE constexpr bool IsValidSignedImm7(int32 Value, int AlignmentShiftAmount)
{
	constexpr int32 DisallowedHighBits = 32 - 7;
	const int32 ShiftedValue = Value >> AlignmentShiftAmount;
	const bool bFitsIn7Bits = ShiftedValue == ((ShiftedValue << DisallowedHighBits) >> DisallowedHighBits);
	const bool bHasCorrectAlignment = Value == (ShiftedValue << AlignmentShiftAmount);
	return bFitsIn7Bits && bHasCorrectAlignment;
}

class FARM64LogicalImmediate
{
public:
	static FARM64LogicalImmediate Create32(uint32 Value)
	{
		if (!Value || !~Value)
		{
			return InvalidLogicalImmediate;
		}

		uint32 Hsb, Lsb;
		bool bInverted;
		if (FindBitRange<32>(Value, Hsb, Lsb, bInverted))
		{
			return EncodeLogicalImmediate<32>(Hsb, Lsb, bInverted);
		}

		if ((Value & 0xffff) != (Value >> 16))
		{
			return InvalidLogicalImmediate;
		}
		Value &= 0xffff;

		if (FindBitRange<16>(Value, Hsb, Lsb, bInverted))
		{
			return EncodeLogicalImmediate<16>(Hsb, Lsb, bInverted);
		}

		if ((Value & 0xff) != (Value >> 8))
		{
			return InvalidLogicalImmediate;
		}
		Value &= 0xff;

		if (FindBitRange<8>(Value, Hsb, Lsb, bInverted))
		{
			return EncodeLogicalImmediate<8>(Hsb, Lsb, bInverted);
		}

		if ((Value & 0xf) != (Value >> 4))
		{
			return InvalidLogicalImmediate;
		}
		Value &= 0xf;

		if (FindBitRange<4>(Value, Hsb, Lsb, bInverted))
		{
			return EncodeLogicalImmediate<4>(Hsb, Lsb, bInverted);
		}

		if ((Value & 0x3) != (Value >> 2))
		{
			return InvalidLogicalImmediate;
		}
		Value &= 0x3;

		if (FindBitRange<2>(Value, Hsb, Lsb, bInverted))
		{
			return EncodeLogicalImmediate<2>(Hsb, Lsb, bInverted);
		}

		return InvalidLogicalImmediate;
	}

	static FARM64LogicalImmediate Create64(uint64 Value)
	{
		if (!Value || !~Value)
		{
			return InvalidLogicalImmediate;
		}

		uint32 Hsb, Lsb;
		bool bInverted;
		if (FindBitRange<64>(Value, Hsb, Lsb, bInverted))
		{
			return EncodeLogicalImmediate<64>(Hsb, Lsb, bInverted);
		}

		if (static_cast<uint32>(Value) == static_cast<uint32>(Value >> 32))
		{
			return Create32(static_cast<uint32>(Value));
		}
		return InvalidLogicalImmediate;
	}

	int Value() const
	{
		checkSlow(IsValid());
		return StoredValue;
	}

	bool IsValid() const
	{
		return StoredValue != InvalidLogicalImmediate;
	}

	bool Is64Bit() const
	{
		checkSlow(IsValid());
		return (StoredValue & (1 << 12)) != 0;
	}

private:
	FARM64LogicalImmediate(int InValue)
		: StoredValue(InValue)
	{
	}

	static uint64 Mask(uint32 Hsb)
	{
		checkSlow(Hsb < 64);
		return 0xffffffffffffffffull >> (63 - Hsb);
	}

	template <uint32 N>
	static void PartialHSB(uint64& Value, uint32& Result)
	{
		if (Value & (0xffffffffffffffffull << N))
		{
			Result += N;
			Value >>= N;
		}
	}

	static uint32 HighestSetBit(uint64 Value)
	{
		checkSlow(Value);
		uint32 Hsb = 0;
		PartialHSB<32>(Value, Hsb);
		PartialHSB<16>(Value, Hsb);
		PartialHSB<8>(Value, Hsb);
		PartialHSB<4>(Value, Hsb);
		PartialHSB<2>(Value, Hsb);
		PartialHSB<1>(Value, Hsb);
		return Hsb;
	}

	template <uint32 Width>
	static bool FindBitRange(uint64 Value, uint32& Hsb, uint32& Lsb, bool& bInverted)
	{
		checkSlow(Value & Mask(Width - 1));
		checkSlow(Value != Mask(Width - 1));
		checkSlow(!(Value & ~Mask(Width - 1)));

		const uint64 Msb = 1ull << (Width - 1);
		if ((bInverted = ((Value & Msb) != 0)))
		{
			Value ^= Mask(Width - 1);
		}

		Hsb = HighestSetBit(Value);
		Value ^= Mask(Hsb);
		if (!Value)
		{
			Lsb = 0;
			return true;
		}

		Lsb = HighestSetBit(Value);
		Value ^= Mask(Lsb);
		if (!Value)
		{
			++Lsb;
			return true;
		}

		return false;
	}

	template <uint32 Width>
	static int EncodeLogicalImmediate(uint32 Hsb, uint32 Lsb, bool bInverted)
	{
		checkSlow(!(Width & (Width - 1)));
		checkSlow(Width <= 64 && Width >= 2);
		checkSlow(Hsb >= Lsb);
		checkSlow(Hsb < Width);

		int ImmN = 0;
		int Imms = 0;
		int Immr = 0;

		if (Width == 64)
		{
			ImmN = 1;
		}
		else
		{
			Imms = 63 & ~(Width + Width - 1);
		}

		if (bInverted)
		{
			Immr = (Width - 1) - Hsb;
			Imms |= (Width - ((Hsb - Lsb) + 1)) - 1;
		}
		else
		{
			Immr = (Width - Lsb) & (Width - 1);
			Imms |= Hsb - Lsb;
		}

		return ImmN << 12 | Immr << 6 | Imms;
	}

	static constexpr int InvalidLogicalImmediate = -1;

	int StoredValue;
};

class FARM64FPImmediate
{
public:
	static FARM64FPImmediate Create64(uint64 Value)
	{
		uint8 Result = 0;
		for (uint32 i = 0; i < sizeof(double); ++i)
		{
			const uint8 Slice = static_cast<uint8>(Value >> (8 * i));
			if (!Slice)
			{
				continue;
			}
			if (Slice == MAX_uint8)
			{
				Result |= (1u << i);
				continue;
			}
			return {};
		}
		return FARM64FPImmediate(Result);
	}

	bool IsValid() const { return StoredValue.IsSet(); }
	uint8 Value() const
	{
		checkSlow(IsValid());
		return StoredValue.GetValue();
	}

private:
	FARM64FPImmediate() = default;
	explicit FARM64FPImmediate(uint8 InValue)
		: StoredValue(InValue)
	{
	}

	TOptional<uint8> StoredValue;
};

class ARM64ShiftedImmediate32
{
public:
	static ARM64ShiftedImmediate32 create(uint32 Value)
	{
		if (!Value)
		{
			return {};
		}
		for (uint32 Shift = 0; Shift <= 24; Shift += 8)
		{
			const uint32 Mask = 0xFFu << Shift;
			if ((Value & ~Mask) == 0)
			{
				const uint8 Imm = static_cast<uint8>(Value >> Shift);
				if (Imm != 0)
				{
					return ARM64ShiftedImmediate32(Imm, static_cast<uint8>(Shift));
				}
			}
		}
		return {};
	}

	bool IsValid() const { return StoredImmediate.IsSet(); }
	uint8 immediate() const { checkSlow(IsValid()); return StoredImmediate.GetValue(); }
	uint8 shift() const { checkSlow(IsValid()); return StoredShift; }

private:
	ARM64ShiftedImmediate32() = default;
	ARM64ShiftedImmediate32(uint8 InImm, uint8 InShift) : StoredImmediate(InImm), StoredShift(InShift) {}
	TOptional<uint8> StoredImmediate;
	uint8 StoredShift = 0;
};

class ARM64ShiftedImmediateMSL32
{
public:
	static ARM64ShiftedImmediateMSL32 create(uint32 Value)
	{
		if ((Value >> 16) == 0 && (Value & 0xFF) == 0xFF)
		{
			const uint8 Imm = static_cast<uint8>((Value >> 8) & 0xFF);
			if (Imm != 0)
			{
				return ARM64ShiftedImmediateMSL32(Imm, 8);
			}
		}
		if ((Value >> 24) == 0 && (Value & 0xFFFF) == 0xFFFF)
		{
			const uint8 Imm = static_cast<uint8>((Value >> 16) & 0xFF);
			if (Imm != 0)
			{
				return ARM64ShiftedImmediateMSL32(Imm, 16);
			}
		}
		return {};
	}

	bool IsValid() const { return StoredImmediate.IsSet(); }
	uint8 immediate() const { checkSlow(IsValid()); return StoredImmediate.GetValue(); }
	uint8 shift() const { checkSlow(IsValid()); return StoredShift; }

private:
	ARM64ShiftedImmediateMSL32() = default;
	ARM64ShiftedImmediateMSL32(uint8 InImm, uint8 InShift) : StoredImmediate(InImm), StoredShift(InShift) {}
	TOptional<uint8> StoredImmediate;
	uint8 StoredShift = 0;
};

class ARM64ShiftedImmediate16
{
public:
	static ARM64ShiftedImmediate16 create(uint16 Value)
	{
		if (!Value)
		{
			return {};
		}
		for (uint32 Shift = 0; Shift <= 8; Shift += 8)
		{
			const uint16 Mask = static_cast<uint16>(0xFFu << Shift);
			if ((Value & ~Mask) == 0)
			{
				const uint8 Imm = static_cast<uint8>(Value >> Shift);
				if (Imm != 0)
				{
					return ARM64ShiftedImmediate16(Imm, static_cast<uint8>(Shift));
				}
			}
		}
		return {};
	}

	bool IsValid() const { return StoredImmediate.IsSet(); }
	uint8 immediate() const { checkSlow(IsValid()); return StoredImmediate.GetValue(); }
	uint8 shift() const { checkSlow(IsValid()); return StoredShift; }

private:
	ARM64ShiftedImmediate16() = default;
	ARM64ShiftedImmediate16(uint8 InImm, uint8 InShift) : StoredImmediate(InImm), StoredShift(InShift) {}
	TOptional<uint8> StoredImmediate;
	uint8 StoredShift = 0;
};

namespace MacroAssemblerHelpers
{

template <typename MacroAssemblerType>
inline bool isSigned(typename MacroAssemblerType::ERelationalCondition Cond)
{
	switch (Cond)
	{
		case MacroAssemblerType::Equal:
		case MacroAssemblerType::NotEqual:
		case MacroAssemblerType::GreaterThan:
		case MacroAssemblerType::GreaterThanOrEqual:
		case MacroAssemblerType::LessThan:
		case MacroAssemblerType::LessThanOrEqual:
			return true;
		default:
			return false;
	}
}

template <typename MacroAssemblerType>
inline bool isUnsigned(typename MacroAssemblerType::ERelationalCondition Cond)
{
	switch (Cond)
	{
		case MacroAssemblerType::Equal:
		case MacroAssemblerType::NotEqual:
		case MacroAssemblerType::Above:
		case MacroAssemblerType::AboveOrEqual:
		case MacroAssemblerType::Below:
		case MacroAssemblerType::BelowOrEqual:
			return true;
		case MacroAssemblerType::GreaterThan:
		case MacroAssemblerType::GreaterThanOrEqual:
		case MacroAssemblerType::LessThan:
		case MacroAssemblerType::LessThanOrEqual:
		default:
			return false;
	}
}

template <typename MacroAssemblerType>
inline bool isSigned(typename MacroAssemblerType::EResultCondition Cond)
{
	switch (Cond)
	{
		case MacroAssemblerType::Signed:
		case MacroAssemblerType::PositiveOrZero:
		case MacroAssemblerType::Zero:
		case MacroAssemblerType::NonZero:
			return true;
		default:
			return false;
	}
}

template <typename MacroAssemblerType>
inline bool isUnsigned(typename MacroAssemblerType::EResultCondition Cond)
{
	switch (Cond)
	{
		case MacroAssemblerType::Zero:
		case MacroAssemblerType::NonZero:
			return true;
		case MacroAssemblerType::Carry:
		case MacroAssemblerType::Overflow:
		case MacroAssemblerType::Signed:
		case MacroAssemblerType::PositiveOrZero:
		default:
			return false;
	}
}

template <typename MacroAssemblerType>
inline typename MacroAssemblerType::FTrustedImm32 mask8OnCondition(MacroAssemblerType&, typename MacroAssemblerType::ERelationalCondition Cond, typename MacroAssemblerType::FTrustedImm32 Value)
{
	if (isUnsigned<MacroAssemblerType>(Cond))
	{
		return typename MacroAssemblerType::FTrustedImm32(static_cast<uint8>(Value.Value));
	}
	return typename MacroAssemblerType::FTrustedImm32(static_cast<int8>(Value.Value));
}

template <typename MacroAssemblerType>
inline typename MacroAssemblerType::FTrustedImm32 mask8OnCondition(MacroAssemblerType&, typename MacroAssemblerType::EResultCondition Cond, typename MacroAssemblerType::FTrustedImm32 Value)
{
	if ((Cond == MacroAssemblerType::Zero || Cond == MacroAssemblerType::NonZero) && Value.Value == -1)
	{
		return Value;
	}
	if (isUnsigned<MacroAssemblerType>(Cond))
	{
		return typename MacroAssemblerType::FTrustedImm32(static_cast<uint8>(Value.Value));
	}
	checkSlow(Cond != MacroAssemblerType::Overflow && isSigned<MacroAssemblerType>(Cond));
	return typename MacroAssemblerType::FTrustedImm32(static_cast<int8>(Value.Value));
}

template <typename MacroAssemblerType>
inline typename MacroAssemblerType::FTrustedImm32 mask16OnCondition(MacroAssemblerType&, typename MacroAssemblerType::ERelationalCondition Cond, typename MacroAssemblerType::FTrustedImm32 Value)
{
	if (isUnsigned<MacroAssemblerType>(Cond))
	{
		return typename MacroAssemblerType::FTrustedImm32(static_cast<uint16>(Value.Value));
	}
	return typename MacroAssemblerType::FTrustedImm32(static_cast<int16>(Value.Value));
}

template <typename MacroAssemblerType>
inline typename MacroAssemblerType::FTrustedImm32 mask16OnCondition(MacroAssemblerType&, typename MacroAssemblerType::EResultCondition Cond, typename MacroAssemblerType::FTrustedImm32 Value)
{
	if ((Cond == MacroAssemblerType::Zero || Cond == MacroAssemblerType::NonZero) && Value.Value == -1)
	{
		return Value;
	}
	if (isUnsigned<MacroAssemblerType>(Cond))
	{
		return typename MacroAssemblerType::FTrustedImm32(static_cast<uint16>(Value.Value));
	}
	checkSlow(Cond != MacroAssemblerType::Overflow && isSigned<MacroAssemblerType>(Cond));
	return typename MacroAssemblerType::FTrustedImm32(static_cast<int16>(Value.Value));
}

template <typename MacroAssemblerType, typename Condition, typename... Args>
inline void load8OnCondition(MacroAssemblerType& Jit, Condition Cond, Args... InArgs)
{
	if (isUnsigned<MacroAssemblerType>(Cond))
	{
		Jit.load8(InArgs...);
	}
	else
	{
		Jit.load8SignedExtendTo32(InArgs...);
	}
}

template <typename MacroAssemblerType, typename Condition, typename... Args>
inline void load16OnCondition(MacroAssemblerType& Jit, Condition Cond, Args... InArgs)
{
	if (isUnsigned<MacroAssemblerType>(Cond))
	{
		Jit.load16(InArgs...);
	}
	else
	{
		Jit.load16SignedExtendTo32(InArgs...);
	}
}

} // namespace MacroAssemblerHelpers

#endif // PLATFORM_CPU_ARM_FAMILY

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
