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

#pragma once

#include "VerseVM/Assembler/JITCommon.h"

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY

#include "VerseVM/Assembler/ARM64Assembler.h"
#include "VerseVM/Assembler/AbstractMacroAssembler.h"
#include "VerseVM/Assembler/CPU.h"
#include <cmath>
#include <optional>
#include <tuple>
#include <utility>

PRAGMA_DISABLE_UNSAFE_TYPECAST_WARNINGS
PRAGMA_DISABLE_SHADOW_VARIABLE_WARNINGS

namespace Verse
{

template <typename T>
FORCEINLINE constexpr bool hasOneBitSet(T Value)
{
	using U = std::make_unsigned_t<T>;
	const U Unsigned = static_cast<U>(Value);
	return Unsigned != 0 && (Unsigned & (Unsigned - 1)) == 0;
}

template <typename T>
FORCEINLINE constexpr uint32 getLSBSet(T Value)
{
	using U = std::make_unsigned_t<T>;
	return static_cast<uint32>(std::countr_zero(static_cast<U>(Value)));
}

template <typename T>
FORCEINLINE constexpr T toTwosComplement(T Value)
{
	return NegateWrapping(Value);
}

using FTargetARM64Assembler = FARM64Assembler;

class FMacroAssemblerARM64 : public TAbstractMacroAssembler<FTargetARM64Assembler>
{

public:
    static constexpr unsigned numGPRs = 32;
    static constexpr unsigned numFPRs = 32;

    static constexpr size_t nearJumpRange = 128ULL * 1024 * 1024;

    static constexpr RegisterID dataTempRegister = ARM64Registers::IP0;
    static constexpr RegisterID memoryTempRegister = ARM64Registers::IP1;

    static constexpr RegisterID InvalidGPRReg = ARM64Registers::InvalidGPRReg;
    static constexpr FPRegisterID InvalidFPRReg = ARM64Registers::InvalidFPRReg;

    static constexpr ARM64Registers::EFPRegisterID fpTempRegister = ARM64Registers::Q31;

    RegisterID scratchRegister()
    {
        check(AllowScratchRegister);
        return getCachedDataTempRegisterIDAndInvalidate();
    }

protected:
    static constexpr FTargetARM64Assembler::SetFlags S = FTargetARM64Assembler::S;
    static constexpr int64_t maskHalfWord0 = 0xffffl;
    static constexpr int64_t maskHalfWord1 = 0xffff0000l;
    static constexpr int64_t maskUpperWord = 0xffffffff00000000l;

    static constexpr size_t INSTRUCTION_SIZE = 4;

    // N instructions to load the pointer + 1 call instruction.
    static constexpr ptrdiff_t REPATCH_OFFSET_CALL_TO_POINTER = -((FTargetARM64Assembler::NUMBER_OF_ADDRESS_ENCODING_INSTRUCTIONS + 1) * INSTRUCTION_SIZE);

public:
    FMacroAssemblerARM64()
        : m_dataMemoryTempRegister(this, dataTempRegister)
        , m_cachedMemoryTempRegister(this, memoryTempRegister)
        , m_makeJumpPatchable(false)
    {
    }

    typedef FTargetARM64Assembler::LinkRecord LinkRecord;
    typedef FTargetARM64Assembler::JumpType JumpType;
    typedef FTargetARM64Assembler::JumpLinkType JumpLinkType;
    typedef FTargetARM64Assembler::Condition Condition;

    static constexpr FTargetARM64Assembler::Condition DefaultCondition = FTargetARM64Assembler::ConditionInvalid;
    static constexpr FTargetARM64Assembler::JumpType DefaultJump = FTargetARM64Assembler::JumpNoConditionFixedSize;

    TArray<LinkRecord>& jumpsToLink()  { return Assembler.jumpsToLink(); }
    static bool canCompact(JumpType jumpType) { return FTargetARM64Assembler::canCompact(jumpType); }
    static JumpLinkType computeJumpType(LinkRecord& record, const uint8_t* from, const uint8_t* to) { return FTargetARM64Assembler::computeJumpType(record, from, to); }
    static int jumpSizeDelta(JumpType jumpType, JumpLinkType jumpLinkType) { return FTargetARM64Assembler::jumpSizeDelta(jumpType, jumpLinkType); }

    template<FRepatchingInfo repatch>
    FORCEINLINE static void link(LinkRecord& record, uint8_t* from, const uint8_t* fromInstruction, uint8_t* to) { return FTargetARM64Assembler::link<repatch>(record, from, fromInstruction, to); }

    static bool isCompactPtrAlignedAddressOffset(ptrdiff_t value)
    {
        // This is the largest 32-bit access allowed, aligned to 64-bit boundary.
        return !(value & ~0x3ff8);
    }

    enum ERelationalCondition {
        Equal = FTargetARM64Assembler::ConditionEQ,
        NotEqual = FTargetARM64Assembler::ConditionNE,
        Above = FTargetARM64Assembler::ConditionHI,
        AboveOrEqual = FTargetARM64Assembler::ConditionHS,
        Below = FTargetARM64Assembler::ConditionLO,
        BelowOrEqual = FTargetARM64Assembler::ConditionLS,
        GreaterThan = FTargetARM64Assembler::ConditionGT,
        GreaterThanOrEqual = FTargetARM64Assembler::ConditionGE,
        LessThan = FTargetARM64Assembler::ConditionLT,
        LessThanOrEqual = FTargetARM64Assembler::ConditionLE
    };

    enum EResultCondition {
        Carry = FTargetARM64Assembler::ConditionCS,
        Overflow = FTargetARM64Assembler::ConditionVS,
        Signed = FTargetARM64Assembler::ConditionMI,
        PositiveOrZero = FTargetARM64Assembler::ConditionPL,
        Zero = FTargetARM64Assembler::ConditionEQ,
        NonZero = FTargetARM64Assembler::ConditionNE
    };

    enum EZeroCondition {
        IsZero = FTargetARM64Assembler::ConditionEQ,
        IsNonZero = FTargetARM64Assembler::ConditionNE
    };

    enum EDoubleCondition {
        // These conditions will only evaluate to true if the comparison is ordered - i.e. neither operand is NaN.
        DoubleEqualAndOrdered = FTargetARM64Assembler::ConditionEQ,
        DoubleNotEqualAndOrdered = FTargetARM64Assembler::ConditionVC, // Not the right flag! check for this & handle differently.
        DoubleGreaterThanAndOrdered = FTargetARM64Assembler::ConditionGT,
        DoubleGreaterThanOrEqualAndOrdered = FTargetARM64Assembler::ConditionGE,
        DoubleLessThanAndOrdered = FTargetARM64Assembler::ConditionLO,
        DoubleLessThanOrEqualAndOrdered = FTargetARM64Assembler::ConditionLS,
        // If either operand is NaN, these conditions always evaluate to true.
        DoubleEqualOrUnordered = FTargetARM64Assembler::ConditionVS, // Not the right flag! check for this & handle differently.
        DoubleNotEqualOrUnordered = FTargetARM64Assembler::ConditionNE,
        DoubleGreaterThanOrUnordered = FTargetARM64Assembler::ConditionHI,
        DoubleGreaterThanOrEqualOrUnordered = FTargetARM64Assembler::ConditionHS,
        DoubleLessThanOrUnordered = FTargetARM64Assembler::ConditionLT,
        DoubleLessThanOrEqualOrUnordered = FTargetARM64Assembler::ConditionLE,
    };

    static constexpr RegisterID stackPointerRegister = ARM64Registers::SP;
    static constexpr RegisterID framePointerRegister = ARM64Registers::FP;
    static constexpr RegisterID linkRegister = ARM64Registers::LR;

    // FIXME: Get reasonable implementations for these
    static bool constexpr shouldBlindForSpecificArch(uint32_t value) { return value >= 0x00ffffff; }
    static bool constexpr shouldBlindForSpecificArch(uint64_t value) { return value >= 0x00ffffff; }

    // Integer operations:

    void add32(RegisterID a, RegisterID b, RegisterID dest)
    {
        checkSlow(a != ARM64Registers::SP || b != ARM64Registers::SP);
        if (b == ARM64Registers::SP)
            std::swap(a, b);
        Assembler.add<32>(dest, a, b);
    }

    void add32(RegisterID src, RegisterID dest)
    {
        if (src == ARM64Registers::SP)
            Assembler.add<32>(dest, src, dest);
        else
            Assembler.add<32>(dest, dest, src);
    }

    void add32(FTrustedImm32 imm, RegisterID dest)
    {
        add32(imm, dest, dest);
    }

    void add32AndSetFlags(FTrustedImm32 imm, RegisterID dest)
    {
        add32AndSetFlags(imm, dest, dest);
    }

    void add32(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (!immediate) {
            zeroExtend32ToWord(src, dest);
            return;
        }
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32>(dest, src, u12, shift);
            else
                Assembler.sub<32>(dest, src, u12, shift);
            return;
        }

        if (src != dest) {
            move(imm, dest);
            add32(src, dest);
        } else {
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.add<32>(dest, src, dataTempRegister);
        }
    }

    void add32AndSetFlags(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32, S>(dest, src, u12, shift);
            else
                Assembler.sub<32, S>(dest, src, u12, shift);
            return;
        }

        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.add<32, S>(dest, src, dataTempRegister);
    }

    void add32(FTrustedImm32 imm, FAddress address)
    {
        load32(address, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.sub<32>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            move(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.add<32>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store32(dataTempRegister, address);
    }

    void add32(FTrustedImm32 imm, FAbsoluteAddress address)
    {
        load32(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.sub<32>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            move(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.add<32>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store32(dataTempRegister, address.Ptr);
    }

    void add32(FAddress src, RegisterID dest)
    {
        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        add32(dataTempRegister, dest);
    }

    void add32(FAbsoluteAddress src, RegisterID dest)
    {
        load32(src.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        add32(dataTempRegister, dest);
    }

    void add64(RegisterID a, RegisterID b, RegisterID dest)
    {
        checkSlow(a != ARM64Registers::SP || b != ARM64Registers::SP);
        if (b == ARM64Registers::SP)
            std::swap(a, b);
        Assembler.add<64>(dest, a, b);
    }

    void add64(RegisterID src, RegisterID dest)
    {
        if (src == ARM64Registers::SP)
            Assembler.add<64>(dest, src, dest);
        else
            Assembler.add<64>(dest, dest, src);
    }

    void add64(FTrustedImm32 imm, RegisterID dest)
    {
        add64(imm, dest, dest);
    }

    void add64AndSetFlags(FTrustedImm32 imm, RegisterID dest)
    {
        add64AndSetFlags(imm, dest, dest);
    }

    void add64AndSetFlags(RegisterID a, RegisterID b, RegisterID dest)
    {
        Assembler.add<64, S>(dest, a, b);
    }

    void addCarry64(RegisterID a, RegisterID b, RegisterID dest)
    {
        Assembler.adc<64>(dest, a, b);
    }

    void add64(FTrustedImm64 imm, RegisterID dest)
    {
        add64(imm, dest, dest);
    }

    void add64AndSetFlags(FTrustedImm64 imm, RegisterID dest)
    {
        add64AndSetFlags(imm, dest, dest);
    }

    void add64(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (!immediate) {
            move(src, dest);
            return;
        }
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64>(dest, src, u12, shift);
            else
                Assembler.sub<64>(dest, src, u12, shift);
        } else {
            signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.add<64>(dest, src, dataTempRegister);
        }
    }

    void add64AndSetFlags(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64, S>(dest, src, u12, shift);
            else
                Assembler.sub<64, S>(dest, src, u12, shift);
        } else {
            signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.add<64, S>(dest, src, dataTempRegister);
        }
    }

    void add64(FTrustedImm64 imm, RegisterID src, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (!immediate) {
            move(src, dest);
            return;
        }
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64>(dest, src, u12, shift);
            else
                Assembler.sub<64>(dest, src, u12, shift);
        } else {
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.add<64>(dest, src, dataTempRegister);
        }
    }

    void add64AndSetFlags(FTrustedImm64 imm, RegisterID src, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64, S>(dest, src, u12, shift);
            else
                Assembler.sub<64, S>(dest, src, u12, shift);
        } else {
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.add<64, S>(dest, src, dataTempRegister);
        }
    }

    void add64(FTrustedImm32 imm, FAddress address)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.sub<64>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            signExtend32ToPtr(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.add<64>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store64(dataTempRegister, address);
    }

    void add64(FTrustedImm32 imm, FAbsoluteAddress address)
    {
        load64(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.sub<64>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            signExtend32ToPtr(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.add<64>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store64(dataTempRegister, address.Ptr);
    }

    void addZeroExtend64(RegisterID src, RegisterID srcExtend, RegisterID dest)
    {
        checkSlow(srcExtend != ARM64Registers::SP);
        Assembler.add<64>(dest, src, srcExtend, FTargetARM64Assembler::UXTW, 0);
    }

    void addSignExtend64(RegisterID src, RegisterID srcExtend, RegisterID dest)
    {
        checkSlow(srcExtend != ARM64Registers::SP);
        Assembler.add<64>(dest, src, srcExtend, FTargetARM64Assembler::SXTW, 0);
    }

    void addPtrNoFlags(FTrustedImm32 imm, RegisterID srcDest)
    {
        add64(imm, srcDest);
    }

    void add64(FAddress src, RegisterID dest)
    {
        load64(src, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.add<64>(dest, dest, dataTempRegister);
    }

    void add64(RegisterID src, FAddress dest)
    {
        load64(dest, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.add<64>(dataTempRegister, dataTempRegister, src);
        store64(dataTempRegister, dest);
    }

    void add64(FAbsoluteAddress src, RegisterID dest)
    {
        load64(src.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.add<64>(dest, dest, dataTempRegister);
    }

    void add8(FTrustedImm32 imm, FAddress address)
    {
        load8(address, getCachedMemoryTempRegisterIDAndInvalidate());
        add32(imm, memoryTempRegister, getCachedDataTempRegisterIDAndInvalidate());
        store8(dataTempRegister, address);
    }

    void and32(RegisterID src, RegisterID dest)
    {
        and32(dest, src, dest);
    }

    void and32AndSetFlags(RegisterID src, RegisterID dest)
    {
        and32AndSetFlags(dest, src, dest);
    }

    void and32(RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.and_<32>(dest, op1, op2);
    }

    void and32AndSetFlags(RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.and_<32, S>(dest, op1, op2);
    }

    void and32(FTrustedImm32 imm, RegisterID dest)
    {
        and32(imm, dest, dest);
    }

    void and32AndSetFlags(FTrustedImm32 imm, RegisterID dest)
    {
        and32AndSetFlags(imm, dest, dest);
    }

    void and32(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            return move(FTrustedImm32(0), dest);
        if (imm.Value == -1)
            return zeroExtend32ToWord(src, dest);

        LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);

        if (logicalImm.IsValid()) {
            Assembler.and_<32>(dest, src, logicalImm);
            return;
        }

        checkSlow(src != dataTempRegister);
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.and_<32>(dest, src, dataTempRegister);
    }

    void and32AndSetFlags(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);

        if (logicalImm.IsValid()) {
            Assembler.and_<32, S>(dest, src, logicalImm);
            return;
        }

        checkSlow(src != dataTempRegister);
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.and_<32, S>(dest, src, dataTempRegister);
    }

    void and32(FAddress src, RegisterID dest)
    {
        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        and32(dataTempRegister, dest);
    }

    void and16(FAddress src, RegisterID dest)
    {
        load16(src, getCachedDataTempRegisterIDAndInvalidate());
        and32(dataTempRegister, dest);
    }

    void and64(RegisterID src1, RegisterID src2, RegisterID dest)
    {
        Assembler.and_<64>(dest, src1, src2);
    }

    void and64(FTrustedImm64 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            return move(FTrustedImm32(0), dest);
        if (imm.Value == -1)
            return move(src, dest);
        if (imm.Value == 0xffffffffLL)
            return zeroExtend32ToWord(src, dest);

        LogicalImmediate logicalImm = LogicalImmediate::Create64(imm.Value);

        if (logicalImm.IsValid()) {
            Assembler.and_<64>(dest, src, logicalImm);
            return;
        }

        checkSlow(src != dataTempRegister);
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.and_<64>(dest, src, dataTempRegister);
    }

    void and64(RegisterID src, RegisterID dest)
    {
        Assembler.and_<64>(dest, dest, src);
    }

    void and64(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            return move(FTrustedImm32(0), dest);
        if (imm.Value == -1)
            return move(src, dest);

        LogicalImmediate logicalImm = LogicalImmediate::Create64(static_cast<intptr_t>(static_cast<int64_t>(imm.Value)));

        if (logicalImm.IsValid()) {
            Assembler.and_<64>(dest, src, logicalImm);
            return;
        }

        checkSlow(src != dataTempRegister);
        signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.and_<64>(dest, src, dataTempRegister);
    }

    void and64(FTrustedImm32 imm, RegisterID dest)
    {
        and64(imm, dest, dest);
    }

    void and64(FTrustedImmPtr imm, RegisterID dest)
    {
        intptr_t value = imm.AsIntptr();
        if constexpr (sizeof(void*) == sizeof(uint64_t))
            and64(FTrustedImm64(value), dest);
        else
            and64(FTrustedImm32(static_cast<int32_t>(value)), dest);
    }

    void and64(FTrustedImm64 imm, RegisterID dest)
    {
        and64(imm, dest, dest);
    }

    // Bit operations:
    void extractUnsignedBitfield32(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.ubfx<32>(dest, src, lsb.Value, width.Value);
    }

    void extractUnsignedBitfield64(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.ubfx<64>(dest, src, lsb.Value, width.Value);
    }

    void insertUnsignedBitfieldInZero32(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.ubfiz<32>(dest, src, lsb.Value, width.Value);
    }

    void insertUnsignedBitfieldInZero64(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.ubfiz<64>(dest, src, lsb.Value, width.Value);
    }

    void insertBitField32(RegisterID source, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.bfi<32>(dest, source, lsb.Value, width.Value);
    }

    void insertBitField64(RegisterID source, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.bfi<64>(dest, source, lsb.Value, width.Value);
    }

    void clearBitField32(FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.bfc<32>(dest, lsb.Value, width.Value);
    }

    void clearBitField64(FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.bfc<64>(dest, lsb.Value, width.Value);
    }

    void clearBitsWithMask32(RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.bic<32>(dest, src, mask);
    }

    void clearBitsWithMaskLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.bic<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void clearBitsWithMaskRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.bic<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void clearBitsWithMaskUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.bic<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void clearBitsWithMask64(RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.bic<64>(dest, src, mask);
    }

    void clearBitsWithMaskLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.bic<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void clearBitsWithMaskRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.bic<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void clearBitsWithMaskUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.bic<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void orNot32(RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.orn<32>(dest, src, mask);
    }

    void orNot64(RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.orn<64>(dest, src, mask);
    }

    void xorNot32(RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.eon<32>(dest, src, mask);
    }

    void xorNot64(RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.eon<64>(dest, src, mask);
    }

    void xorNotLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eon<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void xorNotRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eon<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void xorNotUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eon<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void xorNotLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eon<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void xorNotRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eon<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void xorNotUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eon<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void extractInsertBitfieldAtLowEnd32(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.bfxil<32>(dest, src, lsb.Value, width.Value);
    }

    void extractInsertBitfieldAtLowEnd64(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.bfxil<64>(dest, src, lsb.Value, width.Value);
    }

    void insertSignedBitfieldInZero32(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.sbfiz<32>(dest, src, lsb.Value, width.Value);
    }

    void insertSignedBitfieldInZero64(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.sbfiz<64>(dest, src, lsb.Value, width.Value);
    }

    void extractSignedBitfield32(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.sbfx<32>(dest, src, lsb.Value, width.Value);
    }

    void extractSignedBitfield64(RegisterID src, FTrustedImm32 lsb, FTrustedImm32 width, RegisterID dest)
    {
        Assembler.sbfx<64>(dest, src, lsb.Value, width.Value);
    }    

    void extractRegister32(RegisterID n, RegisterID m, FTrustedImm32 lsb, RegisterID d)
    {
        Assembler.extr<32>(d, n, m, lsb.Value);
    }

    void extractRegister64(RegisterID n, RegisterID m, FTrustedImm32 lsb, RegisterID d)
    {
        Assembler.extr<64>(d, n, m, lsb.Value);
    } 

    void addLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.add<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void addRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.add<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void addUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.add<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void addLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.add<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void addRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.add<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void addUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.add<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void subLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.sub<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void subRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.sub<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void subUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.sub<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void subLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.sub<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void subRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.sub<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void subUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.sub<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void andLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.and_<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void andRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.and_<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void andUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.and_<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void andLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.and_<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void andRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.and_<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void andUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.and_<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void xorLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eor<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void xorRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eor<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void xorUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eor<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void xorLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eor<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void xorRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eor<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void xorUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.eor<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void orLeftShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.orr<32>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void orRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.orr<32>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void orUnsignedRightShift32(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.orr<32>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void orLeftShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.orr<64>(d, n, m, FTargetARM64Assembler::LSL, amount.Value);
    }

    void orRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.orr<64>(d, n, m, FTargetARM64Assembler::ASR, amount.Value);
    }

    void orUnsignedRightShift64(RegisterID n, RegisterID m, FTrustedImm32 amount, RegisterID d)
    {
        Assembler.orr<64>(d, n, m, FTargetARM64Assembler::LSR, amount.Value);
    }

    void clearBit64(RegisterID bitToClear, RegisterID dest, RegisterID scratchForMask = InvalidGPRReg)
    {
        if (scratchForMask == InvalidGPRReg)
            scratchForMask = scratchRegister();

        move(FTrustedImm32(1), scratchForMask);
        lshift64(bitToClear, scratchForMask);
        clearBits64WithMask(scratchForMask, dest);
    }

    enum class ClearBitsAttributes {
        OKToClobberMask,
        MustPreserveMask
    };

    void clearBits64WithMask(RegisterID mask, RegisterID dest, ClearBitsAttributes = ClearBitsAttributes::OKToClobberMask)
    {
        clearBits64WithMask(dest, mask, dest);
    }

    void clearBits64WithMask(RegisterID src, RegisterID mask, RegisterID dest, ClearBitsAttributes = ClearBitsAttributes::OKToClobberMask)
    {
        Assembler.bic<64>(dest, src, mask);
    }

    void countLeadingZeros32(RegisterID src, RegisterID dest)
    {
        Assembler.clz<32>(dest, src);
    }

    void countLeadingZeros64(RegisterID src, RegisterID dest)
    {
        Assembler.clz<64>(dest, src);
    }

    void countTrailingZeros32(RegisterID src, RegisterID dest)
    {
        // Arm does not have a count trailing zeros only a count leading zeros.
        Assembler.rbit<32>(dest, src);
        Assembler.clz<32>(dest, dest);
    }

    void countTrailingZeros64(RegisterID src, RegisterID dest)
    {
        // Arm does not have a count trailing zeros only a count leading zeros.
        Assembler.rbit<64>(dest, src);
        Assembler.clz<64>(dest, dest);
    }

    void countTrailingZeros64WithoutNullCheck(RegisterID src, RegisterID dest)
    {
#if DO_GUARD_SLOW
        FJump notZero = branchTest64(NonZero, src);
        abortWithReason(MacroAssemblerOops, __LINE__);
        notZero.Link(this);
#endif
        // Arm did not need an explicit null check to begin with. So, we can do
        // exactly the same thing as in countTrailingZeros64().
        countTrailingZeros64(src, dest);
    }

    void byteSwap16(RegisterID dst)
    {
        Assembler.rev16<32>(dst, dst);
        zeroExtend16To32(dst, dst);
    }

    void byteSwap32(RegisterID dst)
    {
        Assembler.rev<32>(dst, dst);
    }

    void byteSwap64(RegisterID dst)
    {
        Assembler.rev<64>(dst, dst);
    }

    // Only used for testing purposes.
    void illegalInstruction()
    {
        Assembler.illegalInstruction();
    }

    void countPopulation32(RegisterID src, RegisterID dst, FPRegisterID temp)
    {
        move32ToFloat(src, temp);
        Assembler.vectorCnt(temp, temp, ESIMDLane::i8x16);
        Assembler.addv(temp, temp, ESIMDLane::i8x16);
        moveFloatTo32(temp, dst);
    }

    void countPopulation64(RegisterID src, RegisterID dst, FPRegisterID temp)
    {
        move64ToDouble(src, temp);
        Assembler.vectorCnt(temp, temp, ESIMDLane::i8x16);
        Assembler.addv(temp, temp, ESIMDLane::i8x16);
        moveDoubleTo64(temp, dst);
    }

    void lshift32(RegisterID src, RegisterID shiftAmount, RegisterID dest)
    {
        Assembler.lsl<32>(dest, src, shiftAmount);
    }

    void lshift32(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 0x1f))
            return zeroExtend32ToWord(src, dest);
        Assembler.lsl<32>(dest, src, imm.Value & 0x1f);
    }

    void lshift32(FTrustedImm32 imm, RegisterID shiftAmount, RegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.lsl<32>(dest, dataTempRegister, shiftAmount);
    }

    void lshift32(RegisterID shiftAmount, RegisterID dest)
    {
        lshift32(dest, shiftAmount, dest);
    }

    void lshift32(FTrustedImm32 imm, RegisterID dest)
    {
        lshift32(dest, imm, dest);
    }

    void lshift32(FAddress src, RegisterID shiftAmount, RegisterID dest)
    {
        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.lsl<32>(dest, dataTempRegister, shiftAmount);
    }

    void lshift64(RegisterID src, RegisterID shiftAmount, RegisterID dest)
    {
        Assembler.lsl<64>(dest, src, shiftAmount);
    }

    void lshift64(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 0x3f)) [[unlikely]]
            return move(src, dest);
        Assembler.lsl<64>(dest, src, imm.Value & 0x3f);
    }

    void lshift64(FTrustedImm32 imm, RegisterID shiftAmount, RegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.lsl<64>(dest, dataTempRegister, shiftAmount);
    }

    void lshift64(RegisterID shiftAmount, RegisterID dest)
    {
        lshift64(dest, shiftAmount, dest);
    }

    void lshift64(FTrustedImm32 imm, RegisterID dest)
    {
        lshift64(dest, imm, dest);
    }

    void lshift64(FAddress src, RegisterID shiftAmount, RegisterID dest)
    {
        load64(src, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.lsl<64>(dest, dataTempRegister, shiftAmount);
    }

    void mul32(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.mul<32>(dest, left, right);
    }
    
    void mul32(RegisterID src, RegisterID dest)
    {
        Assembler.mul<32>(dest, dest, src);
    }

    void mul32(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.mul<32>(dest, src, dataTempRegister);
    }

    void mul64(RegisterID src, RegisterID dest)
    {
        Assembler.mul<64>(dest, dest, src);
    }

    void mul64(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.mul<64>(dest, left, right);
    }

    void multiplyAdd32(RegisterID mulLeft, RegisterID mulRight, RegisterID summand, RegisterID dest)
    {
        Assembler.madd<32>(dest, mulLeft, mulRight, summand);
    }

    void multiplySub32(RegisterID mulLeft, RegisterID mulRight, RegisterID minuend, RegisterID dest)
    {
        Assembler.msub<32>(dest, mulLeft, mulRight, minuend);
    }

    void multiplyNeg32(RegisterID mulLeft, RegisterID mulRight, RegisterID dest)
    {
        Assembler.mneg<32>(dest, mulLeft, mulRight);
    }

    void multiplyAdd64(RegisterID mulLeft, RegisterID mulRight, RegisterID summand, RegisterID dest)
    {
        Assembler.madd<64>(dest, mulLeft, mulRight, summand);
    }

    void multiplyAddSignExtend32(RegisterID mulLeft, RegisterID mulRight, RegisterID summand, RegisterID dest)
    {
        Assembler.smaddl(dest, mulLeft, mulRight, summand);
    }

    void multiplyAddZeroExtend32(RegisterID mulLeft, RegisterID mulRight, RegisterID summand, RegisterID dest)
    {
        Assembler.umaddl(dest, mulLeft, mulRight, summand);
    }

    void multiplySub64(RegisterID mulLeft, RegisterID mulRight, RegisterID minuend, RegisterID dest)
    {
        Assembler.msub<64>(dest, mulLeft, mulRight, minuend);
    }

    void multiplySubSignExtend32(RegisterID mulLeft, RegisterID mulRight, RegisterID minuend, RegisterID dest)
    {
        Assembler.smsubl(dest, mulLeft, mulRight, minuend);
    }

    void multiplySubZeroExtend32(RegisterID mulLeft, RegisterID mulRight, RegisterID minuend, RegisterID dest)
    {
        Assembler.umsubl(dest, mulLeft, mulRight, minuend);
    }

    void multiplyNeg64(RegisterID mulLeft, RegisterID mulRight, RegisterID dest)
    {
        Assembler.mneg<64>(dest, mulLeft, mulRight);
    }

    void multiplyNegSignExtend32(RegisterID mulLeft, RegisterID mulRight, RegisterID dest)
    {
        Assembler.smnegl(dest, mulLeft, mulRight);
    }

    void multiplyNegZeroExtend32(RegisterID mulLeft, RegisterID mulRight, RegisterID dest)
    {
        Assembler.umnegl(dest, mulLeft, mulRight);
    }

    void multiplySignExtend32(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.smull(dest, left, right);
    }

    void multiplyZeroExtend32(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.umull(dest, left, right);
    }

    void mulHigh32(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.smull(dest, left, right);
        Assembler.asr<64>(dest, dest, 32);
    }

    void mulHigh64(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.smulh(dest, left, right);
    }

    void uMulHigh32(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.umull(dest, left, right);
        Assembler.lsr<64>(dest, dest, 32);
    }

    void uMulHigh64(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.umulh(dest, left, right);
    }

    void div32(RegisterID dividend, RegisterID divisor, RegisterID dest)
    {
        Assembler.sdiv<32>(dest, dividend, divisor);
    }

    void div64(RegisterID dividend, RegisterID divisor, RegisterID dest)
    {
        Assembler.sdiv<64>(dest, dividend, divisor);
    }

    void uDiv32(RegisterID dividend, RegisterID divisor, RegisterID dest)
    {
        Assembler.udiv<32>(dest, dividend, divisor);
    }

    void uDiv64(RegisterID dividend, RegisterID divisor, RegisterID dest)
    {
        Assembler.udiv<64>(dest, dividend, divisor);
    }

    void neg32(RegisterID dest)
    {
        Assembler.neg<32>(dest, dest);
    }

    void neg32(RegisterID src, RegisterID dest)
    {
        Assembler.neg<32>(dest, src);
    }

    void neg64(RegisterID dest)
    {
        Assembler.neg<64>(dest, dest);
    }

    void neg64(RegisterID src, RegisterID dest)
    {
        Assembler.neg<64>(dest, src);
    }

    void or16(FTrustedImm32 imm, FAbsoluteAddress address)
    {
        LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);
        if (logicalImm.IsValid()) {
            load16(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.orr<32>(dataTempRegister, dataTempRegister, logicalImm);
            store16(dataTempRegister, address.Ptr);
        } else {
            load16(address.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
            or32(imm, memoryTempRegister, getCachedDataTempRegisterIDAndInvalidate());
            store16(dataTempRegister, address.Ptr);
        }
    }

    void or16(RegisterID mask, FAbsoluteAddress address)
    {
        load16(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.orr<32>(dataTempRegister, dataTempRegister, mask);
        store16(dataTempRegister, address.Ptr);
    }

    void or32(RegisterID src, RegisterID dest)
    {
        or32(dest, src, dest);
    }

    void or32(RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.orr<32>(dest, op1, op2);
    }

    void or32(FTrustedImm32 imm, RegisterID dest)
    {
        or32(imm, dest, dest);
    }

    void or32(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            return zeroExtend32ToWord(src, dest);
        if (imm.Value == -1)
            return move(imm, dest);

        LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);

        if (logicalImm.IsValid()) {
            Assembler.orr<32>(dest, src, logicalImm);
            return;
        }

        checkSlow(src != dataTempRegister);
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.orr<32>(dest, src, dataTempRegister);
    }

    void or32(RegisterID src, FAbsoluteAddress address)
    {
        load32(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.orr<32>(dataTempRegister, dataTempRegister, src);
        store32(dataTempRegister, address.Ptr);
    }

    void or32(RegisterID src, FAddress dest)
    {
        load32(dest, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.orr<32>(dataTempRegister, dataTempRegister, src);
        store32(dataTempRegister, dest);
    }

    void or32(FTrustedImm32 imm, FAbsoluteAddress address)
    {
        LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);
        if (logicalImm.IsValid()) {
            load32(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.orr<32>(dataTempRegister, dataTempRegister, logicalImm);
            store32(dataTempRegister, address.Ptr);
        } else {
            load32(address.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
            or32(imm, memoryTempRegister, getCachedDataTempRegisterIDAndInvalidate());
            store32(dataTempRegister, address.Ptr);
        }
    }

    void or32(FTrustedImm32 imm, FAddress address)
    {
        load32(address, getCachedMemoryTempRegisterIDAndInvalidate());
        or32(imm, memoryTempRegister, getCachedDataTempRegisterIDAndInvalidate());
        store32(dataTempRegister, address);
    }

    void or8(RegisterID src, FAbsoluteAddress address)
    {
        load8(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        or32(src, dataTempRegister, dataTempRegister);
        store8(dataTempRegister, address.Ptr);
    }

    void or8(FTrustedImm32 imm, FAbsoluteAddress address)
    {
        LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);
        if (logicalImm.IsValid()) {
            load8(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.orr<32>(dataTempRegister, dataTempRegister, logicalImm);
            store8(dataTempRegister, address.Ptr);
        } else {
            load8(address.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
            or32(imm, memoryTempRegister, getCachedDataTempRegisterIDAndInvalidate());
            store8(dataTempRegister, address.Ptr);
        }
    }

    void or64(RegisterID src, RegisterID dest)
    {
        or64(dest, src, dest);
    }

    void or64(RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.orr<64>(dest, op1, op2);
    }

    void or64(FTrustedImm32 imm, RegisterID dest)
    {
        or64(imm, dest, dest);
    }

    void or64(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            return move(src, dest);
        if (imm.Value == -1)
            return move(FTrustedImm64(-1), dest);

        LogicalImmediate logicalImm = LogicalImmediate::Create64(static_cast<intptr_t>(static_cast<int64_t>(imm.Value)));

        if (logicalImm.IsValid()) {
            Assembler.orr<64>(dest, src, logicalImm);
            return;
        }

        signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.orr<64>(dest, src, dataTempRegister);
    }

    void or64(FTrustedImm64 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            return move(src, dest);
        if (imm.Value == -1)
            return move(imm, dest);

        LogicalImmediate logicalImm = LogicalImmediate::Create64(imm.Value);

        if (logicalImm.IsValid()) {
            Assembler.orr<64>(dest, src, logicalImm);
            return;
        }

        checkSlow(src != dataTempRegister);
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.orr<64>(dest, src, dataTempRegister);
    }

    void or64(FTrustedImm64 imm, RegisterID dest)
    {
        or64(imm, dest, dest);
    }

    void rotateRight32(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 31))
            return zeroExtend32ToWord(src, dest);
        Assembler.ror<32>(dest, src, imm.Value & 31);
    }

    void rotateRight32(FTrustedImm32 imm, RegisterID srcDst)
    {
        rotateRight32(srcDst, imm, srcDst);
    }

    void rotateRight32(RegisterID src, RegisterID shiftAmmount, RegisterID dest)
    {
        Assembler.ror<32>(dest, src, shiftAmmount);
    }

    void rotateRight64(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 63)) [[unlikely]]
            return move(src, dest);
        Assembler.ror<64>(dest, src, imm.Value & 63);
    }

    void rotateRight64(FTrustedImm32 imm, RegisterID srcDst)
    {
        rotateRight64(srcDst, imm, srcDst);
    }

    void rotateRight64(RegisterID src, RegisterID shiftAmmount, RegisterID dest)
    {
        Assembler.ror<64>(dest, src, shiftAmmount);
    }

    void rshift32(RegisterID src, RegisterID shiftAmount, RegisterID dest)
    {
        Assembler.asr<32>(dest, src, shiftAmount);
    }

    void rshift32(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 0x1f))
            return zeroExtend32ToWord(src, dest);
        Assembler.asr<32>(dest, src, imm.Value & 0x1f);
    }

    void rshift32(FTrustedImm32 imm, RegisterID shiftAmount, RegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.asr<32>(dest, dataTempRegister, shiftAmount);
    }

    void rshift32(RegisterID shiftAmount, RegisterID dest)
    {
        rshift32(dest, shiftAmount, dest);
    }
    
    void rshift32(FTrustedImm32 imm, RegisterID dest)
    {
        rshift32(dest, imm, dest);
    }
    
    void rshift64(RegisterID src, RegisterID shiftAmount, RegisterID dest)
    {
        Assembler.asr<64>(dest, src, shiftAmount);
    }
    
    void rshift64(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 0x3f)) [[unlikely]]
            return move(src, dest);
        Assembler.asr<64>(dest, src, imm.Value & 0x3f);
    }
    
    void rshift64(RegisterID shiftAmount, RegisterID dest)
    {
        rshift64(dest, shiftAmount, dest);
    }
    
    void rshift64(FTrustedImm32 imm, RegisterID dest)
    {
        rshift64(dest, imm, dest);
    }

    void sub32(RegisterID src, RegisterID dest)
    {
        Assembler.sub<32>(dest, dest, src);
    }

    void sub32(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.sub<32>(dest, left, right);
    }

    void sub32(FTrustedImm32 imm, RegisterID dest)
    {
        sub32(dest, imm, dest);
    }

    void sub32(RegisterID left, FTrustedImm32 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (!immediate) {
            zeroExtend32ToWord(left, dest);
            return;
        }
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<32>(dest, left, u12, shift);
            else
                Assembler.add<32>(dest, left, u12, shift);
        } else {
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.sub<32>(dest, left, dataTempRegister);
        }
    }

    void sub32(FTrustedImm32 imm, FAddress address)
    {
        load32(address, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<32>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.add<32>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            move(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.sub<32>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store32(dataTempRegister, address);
    }

    void sub32(FTrustedImm32 imm, FAbsoluteAddress address)
    {
        load32(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<32>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.add<32>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            move(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.sub<32>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store32(dataTempRegister, address.Ptr);
    }

    void sub32(FAddress src, RegisterID dest)
    {
        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        sub32(dataTempRegister, dest);
    }

    void sub64(RegisterID src, RegisterID dest)
    {
        Assembler.sub<64>(dest, dest, src);
    }

    void sub64(RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.sub<64>(dest, left, right);
    }

    void sub64(FTrustedImm32 imm, RegisterID dest)
    {
        sub64(dest, imm, dest);
    }

    void sub64(RegisterID left, FTrustedImm32 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (!immediate) {
            move(left, dest);
            return;
        }
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<64>(dest, left, u12, shift);
            else
                Assembler.add<64>(dest, left, u12, shift);
        } else {
            signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.sub<64>(dest, left, dataTempRegister);
        }
    }

    void sub64(FTrustedImm64 imm, RegisterID dest)
    {
        sub64(dest, imm, dest);
    }

    void sub64(RegisterID left, FTrustedImm64 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (!immediate) {
            move(left, dest);
            return;
        }
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<64>(dest, left, u12, shift);
            else
                Assembler.add<64>(dest, left, u12, shift);
        } else {
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.sub<64>(dest, left, dataTempRegister);
        }
    }

    void sub64AndSetFlags(RegisterID a, RegisterID b, RegisterID dest)
    {
        Assembler.sub<64, S>(dest, a, b);
    }

    void subBorrow64(RegisterID a, RegisterID b, RegisterID dest)
    {
        Assembler.sbc<64>(dest, a, b);
    }

    void urshift32(RegisterID src, RegisterID shiftAmount, RegisterID dest)
    {
        Assembler.lsr<32>(dest, src, shiftAmount);
    }
    
    void urshift32(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 0x1f))
            return zeroExtend32ToWord(src, dest);
        Assembler.lsr<32>(dest, src, imm.Value & 0x1f);
    }

    void urshift32(FTrustedImm32 imm, RegisterID shiftAmount, RegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.lsr<32>(dest, dataTempRegister, shiftAmount);
    }

    void urshift32(RegisterID shiftAmount, RegisterID dest)
    {
        urshift32(dest, shiftAmount, dest);
    }
    
    void urshift32(FTrustedImm32 imm, RegisterID dest)
    {
        urshift32(dest, imm, dest);
    }

    void urshift64(RegisterID src, RegisterID shiftAmount, RegisterID dest)
    {
        Assembler.lsr<64>(dest, src, shiftAmount);
    }
    
    void urshift64(RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        if (!(imm.Value & 0x3f)) [[unlikely]]
            return move(src, dest);
        Assembler.lsr<64>(dest, src, imm.Value & 0x3f);
    }

    void urshift64(RegisterID shiftAmount, RegisterID dest)
    {
        urshift64(dest, shiftAmount, dest);
    }
    
    void urshift64(FTrustedImm32 imm, RegisterID dest)
    {
        urshift64(dest, imm, dest);
    }

    void xor32(RegisterID src, RegisterID dest)
    {
        xor32(dest, src, dest);
    }

    void xor32(FAddress src, RegisterID dest)
    {
        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        xor32(dataTempRegister, dest);
    }

    void xor32(RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.eor<32>(dest, op1, op2);
    }

    void xor32(FTrustedImm32 imm, RegisterID dest)
    {
        xor32(imm, dest, dest);
    }

    void xor32(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            zeroExtend32ToWord(src, dest);
        else if (imm.Value == -1)
            Assembler.mvn<32>(dest, src);
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create32(imm.Value);

            if (logicalImm.IsValid()) {
                Assembler.eor<32>(dest, src, logicalImm);
                return;
            }

            checkSlow(src != dataTempRegister);
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.eor<32>(dest, src, dataTempRegister);
        }
    }

    void xor64(RegisterID src, FAddress address)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.eor<64>(dataTempRegister, dataTempRegister, src);
        store64(dataTempRegister, address);
    }

    void xor64(RegisterID src, RegisterID dest)
    {
        xor64(dest, src, dest);
    }

    void xor64(RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.eor<64>(dest, op1, op2);
    }

    void xor64(FTrustedImm32 imm, RegisterID dest)
    {
        xor64(imm, dest, dest);
    }

    void xor64(FTrustedImm64 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            move(src, dest);
        else if (imm.Value == -1)
            Assembler.mvn<64>(dest, src);
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create64(imm.Value);

            if (logicalImm.IsValid()) {
                Assembler.eor<64>(dest, src, logicalImm);
                return;
            }

            checkSlow(src != dataTempRegister);
            move(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.eor<64>(dest, src, dataTempRegister);
        }
    }

    void xor64(FTrustedImm64 imm, RegisterID srcDest)
    {
        xor64(imm, srcDest, srcDest);
    }

    void xor64(FTrustedImm32 imm, RegisterID src, RegisterID dest)
    {
        if (!imm.Value)
            move(src, dest);
        else if (imm.Value == -1)
            Assembler.mvn<64>(dest, src);
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create64(static_cast<intptr_t>(static_cast<int64_t>(imm.Value)));

            if (logicalImm.IsValid()) {
                Assembler.eor<64>(dest, src, logicalImm);
                return;
            }

            checkSlow(src != dataTempRegister);
            signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.eor<64>(dest, src, dataTempRegister);
        }
    }
    
    void xor64(FAddress src, RegisterID dest)
    {
        load64(src, getCachedDataTempRegisterIDAndInvalidate());
        xor64(dataTempRegister, dest);
    }

    void not32(RegisterID srcDest)
    {
        Assembler.mvn<32>(srcDest, srcDest);
    }

    void not32(RegisterID src, RegisterID dest)
    {
        Assembler.mvn<32>(dest, src);
    }

    void not64(RegisterID src, RegisterID dest)
    {
        Assembler.mvn<64>(dest, src);
    }

    void not64(RegisterID srcDst)
    {
        Assembler.mvn<64>(srcDst, srcDst);
    }

    // Memory access operations:
    FTargetARM64Assembler::ExtendType indexExtendType(FBaseIndex address)
    {
        switch (address.Extend) {
        case EExtend::ZExt32:
            return FTargetARM64Assembler::UXTW;
        case EExtend::SExt32:
            return FTargetARM64Assembler::SXTW;
        case EExtend::None:
            return FTargetARM64Assembler::UXTX;
        }
        checkNoEntry();
    }

    void load64(FAddress address, RegisterID dest)
    {
        if (tryLoadWithOffset<64>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldr<64>(dest, address.Base, memoryTempRegister);
    }

    void load64(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesEight) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldr<64>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldr<64>(dest, address.Base, memoryTempRegister);
    }

    void load64(FExtendedAddress address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(reinterpret_cast<void*>(address.Offset)), cachedMemoryTempRegister());
        Assembler.ldr<64>(dest, memoryTempRegister, address.Base, FTargetARM64Assembler::UXTX, 3);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void load64(const void* address, RegisterID dest)
    {
        load<64>(address, dest);
    }

    void load64(FPreIndexAddress src, RegisterID dest)
    {
        Assembler.ldr<64>(dest, src.Base, PreIndex(src.Index));
    }

    void load64(FPostIndexAddress src, RegisterID dest)
    {
        Assembler.ldr<64>(dest, src.Base, PostIndex(src.Index));
    }

    FDataLabel32 load64WithAddressOffsetPatch(FAddress address, RegisterID dest)
    {
        FDataLabel32 label(this);
        signExtend32ToPtrWithFixedWidth(address.Offset, getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldr<64>(dest, address.Base, memoryTempRegister, FTargetARM64Assembler::SXTW, 0);
        return label;
    }
    
    FDataLabelCompact load64WithCompactAddressOffsetPatch(FAddress address, RegisterID dest)
    {
        checkSlow(isCompactPtrAlignedAddressOffset(address.Offset));
        FDataLabelCompact label(this);
        Assembler.ldr<64>(dest, address.Base, address.Offset);
        return label;
    }

    void loadPair32(RegisterID src, RegisterID dest1, RegisterID dest2)
    {
        loadPair32(src, FTrustedImm32(0), dest1, dest2);
    }

    void loadPair32(RegisterID src, FTrustedImm32 offset, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        if (FTargetARM64Assembler::isValidLDPImm<32>(offset.Value)) {
            Assembler.ldp<32>(dest1, dest2, src, offset.Value);
            return;
        }
        if (src == dest1) {
            load32(FAddress(src, offset.Value + 4), dest2);
            load32(FAddress(src, offset.Value), dest1);
        } else {
            load32(FAddress(src, offset.Value), dest1);
            load32(FAddress(src, offset.Value + 4), dest2);
        }
    }

    void loadPair32(FPreIndexAddress src, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        Assembler.ldp<32>(dest1, dest2, src.Base, PairPreIndex(src.Index));
    }

    void loadPair32(FPostIndexAddress src, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        Assembler.ldp<32>(dest1, dest2, src.Base, PairPostIndex(src.Index));
    }

    void loadPair32(FAddress address, RegisterID dest1, RegisterID dest2)
    {
        loadPair32(address.Base, FTrustedImm32(address.Offset), dest1, dest2);
    }

    void loadPair32(RegisterID src, FTrustedImm32 offset, FPRegisterID dest1, FPRegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        if (FTargetARM64Assembler::isValidLDPFPImm<32>(offset.Value)) {
            Assembler.ldp<32>(dest1, dest2, src, offset.Value);
            return;
        }
        loadFloat(FAddress(src, offset.Value), dest1);
        loadFloat(FAddress(src, offset.Value + 4), dest2);
    }

    void loadPairFloat(FAddress src, FPRegisterID dest1, FPRegisterID dest2)
    {
        loadPair32(src.Base, FTrustedImm32(src.Offset), dest1, dest2);
    }

    void loadPair64(RegisterID src, RegisterID dest1, RegisterID dest2)
    {
        loadPair64(src, FTrustedImm32(0), dest1, dest2);
    }

    void loadPair64(RegisterID src, FTrustedImm32 offset, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        if (FTargetARM64Assembler::isValidLDPImm<64>(offset.Value)) {
            Assembler.ldp<64>(dest1, dest2, src, offset.Value);
            return;
        }
        if (src == dest1) {
            load64(FAddress(src, offset.Value + 8), dest2);
            load64(FAddress(src, offset.Value), dest1);
        } else {
            load64(FAddress(src, offset.Value), dest1);
            load64(FAddress(src, offset.Value + 8), dest2);
        }
    }

    void loadPair64(FPreIndexAddress src, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        Assembler.ldp<64>(dest1, dest2, src.Base, PairPreIndex(src.Index));
    }

    void loadPair64(FPostIndexAddress src, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        Assembler.ldp<64>(dest1, dest2, src.Base, PairPostIndex(src.Index));
    }

    void loadPair64(FAddress address, RegisterID dest1, RegisterID dest2)
    {
        loadPair64(address.Base, FTrustedImm32(address.Offset), dest1, dest2);
    }

    void loadPair64WithNonTemporalAccess(RegisterID src, RegisterID dest1, RegisterID dest2)
    {
        loadPair64WithNonTemporalAccess(src, FTrustedImm32(0), dest1, dest2);
    }

    void loadPair64WithNonTemporalAccess(RegisterID src, FTrustedImm32 offset, RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        if (FTargetARM64Assembler::isValidLDPImm<64>(offset.Value)) {
            Assembler.ldnp<64>(dest1, dest2, src, offset.Value);
            return;
        }
        if (src == dest1) {
            load64(FAddress(src, offset.Value + 8), dest2);
            load64(FAddress(src, offset.Value), dest1);
        } else {
            load64(FAddress(src, offset.Value), dest1);
            load64(FAddress(src, offset.Value + 8), dest2);
        }
    }

    void loadPair64(RegisterID src, FPRegisterID dest1, FPRegisterID dest2)
    {
        loadPair64(src, FTrustedImm32(0), dest1, dest2);
    }

    void loadPair64(RegisterID src, FTrustedImm32 offset, FPRegisterID dest1, FPRegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        if (FTargetARM64Assembler::isValidLDPFPImm<64>(offset.Value)) {
            Assembler.ldp<64>(dest1, dest2, src, offset.Value);
            return;
        }
        loadDouble(FAddress(src, offset.Value), dest1);
        loadDouble(FAddress(src, offset.Value + 8), dest2);
    }

    void loadPairDouble(FAddress src, FPRegisterID dest1, FPRegisterID dest2)
    {
        loadPair64(src.Base, FTrustedImm32(src.Offset), dest1, dest2);
    }

    void abortWithReason(int32 reason)
    {
        // It is safe to use dataTempRegister directly since this is a crashing JIT Assert.
        move(FTrustedImm32(reason), dataTempRegister);
        breakpoint();
    }

    void abortWithReason(int32 reason, intptr_t misc)
    {
        // It is safe to use memoryTempRegister directly since this is a crashing JIT Assert.
        move(FTrustedImm64(misc), memoryTempRegister);
        abortWithReason(reason);
    }

    FConvertibleLoadLabel convertibleLoadPtr(FAddress address, RegisterID dest)
    {
        FConvertibleLoadLabel result(this);
        checkSlow(!(address.Offset & ~0xff8));
        Assembler.ldr<64>(dest, address.Base, address.Offset);
        return result;
    }

    void load32(FAddress address, RegisterID dest)
    {
        if (tryLoadWithOffset<32>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldr<32>(dest, address.Base, memoryTempRegister);
    }

    void load32(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesFour) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldr<32>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldr<32>(dest, address.Base, memoryTempRegister);
    }

    void load32(const void* address, RegisterID dest)
    {
        load<32>(address, dest);
    }

    void load32(FPreIndexAddress src, RegisterID dest)
    {
        Assembler.ldr<32>(dest, src.Base, PreIndex(src.Index));
    }

    void load32(FPostIndexAddress src, RegisterID dest)
    {
        Assembler.ldr<32>(dest, src.Base, PostIndex(src.Index));
    }

    void load32WithUnalignedHalfWords(FBaseIndex address, RegisterID dest)
    {
        load32(address, dest);
    }

    void load16(FAddress address, RegisterID dest)
    {
        if (tryLoadWithOffset<16>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrh(dest, address.Base, memoryTempRegister);
    }
    
    void load16(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesTwo) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrh(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrh(dest, address.Base, memoryTempRegister);
    }

    void load16(FExtendedAddress address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(reinterpret_cast<void*>(address.Offset)), cachedMemoryTempRegister());
        Assembler.ldrh(dest, memoryTempRegister, address.Base, FTargetARM64Assembler::UXTX, 1);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void load16(const void* address, RegisterID dest)
    {
        load<16>(address, dest);
    }

    void load16Unaligned(FAddress address, RegisterID dest)
    {
        load16(address, dest);
    }

    void load16Unaligned(FBaseIndex address, RegisterID dest)
    {
        load16(address, dest);
    }

    void load16SignedExtendTo32(FAddress address, RegisterID dest)
    {
        if (tryLoadSignedWithOffset<32, 16>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrsh<32>(dest, address.Base, memoryTempRegister);
    }

    void load16SignedExtendTo32(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesTwo) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrsh<32>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrsh<32>(dest, address.Base, memoryTempRegister);
    }

    void load16SignedExtendTo32(const void* address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(address), cachedMemoryTempRegister());
        Assembler.ldrsh<32>(dest, memoryTempRegister, ARM64Registers::ZR);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void load16SignedExtendTo64(FAddress address, RegisterID dest)
    {
        if (tryLoadSignedWithOffset<64, 16>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrsh<64>(dest, address.Base, memoryTempRegister);
    }

    void load16SignedExtendTo64(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesTwo) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrsh<64>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrsh<64>(dest, address.Base, memoryTempRegister);
    }

    void load16SignedExtendTo64(const void* address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(address), cachedMemoryTempRegister());
        Assembler.ldrsh<64>(dest, memoryTempRegister, ARM64Registers::ZR);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void load32SignedExtendTo64(FAddress address, RegisterID dest)
    {
        if (tryLoadSignedWithOffset<64, 32>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrsw<64>(dest, address.Base, memoryTempRegister);
    }

    void load32SignedExtendTo64(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesFour) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrsw<64>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrsw<64>(dest, address.Base, memoryTempRegister);
    }

    void load32SignedExtendTo64(const void* address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(address), cachedMemoryTempRegister());
        Assembler.ldrsw<64>(dest, memoryTempRegister, ARM64Registers::ZR);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void zeroExtend16To32(RegisterID src, RegisterID dest)
    {
        and32(FTrustedImm32(0xffff), src, dest);
    }

    void signExtend16To32(RegisterID src, RegisterID dest)
    {
        Assembler.sxth<32>(dest, src);
    }

    void zeroExtend16To64(RegisterID src, RegisterID dest)
    {
        and64(FTrustedImm64(0xffff), src, dest);
    }

    void signExtend16To64(RegisterID src, RegisterID dest)
    {
        Assembler.sxth<64>(dest, src);
    }

    void load8(FAddress address, RegisterID dest)
    {
        if (tryLoadWithOffset<8>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrb(dest, address.Base, memoryTempRegister);
    }

    void load8(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrb(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrb(dest, address.Base, memoryTempRegister);
    }
    
    void load8(const void* address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(address), cachedMemoryTempRegister());
        Assembler.ldrb(dest, memoryTempRegister, ARM64Registers::ZR);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void load8(RegisterID src, PostIndex simm, RegisterID dest)
    {
        Assembler.ldrb(dest, src, simm);
    }

    void load8SignedExtendTo32(FAddress address, RegisterID dest)
    {
        if (tryLoadSignedWithOffset<32, 8>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrsb<32>(dest, address.Base, memoryTempRegister);
    }

    void load8SignedExtendTo32(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrsb<32>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrsb<32>(dest, address.Base, memoryTempRegister);
    }

    void load8SignedExtendTo32(const void* address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(address), cachedMemoryTempRegister());
        Assembler.ldrsb<32>(dest, memoryTempRegister, ARM64Registers::ZR);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void load8SignedExtendTo64(FAddress address, RegisterID dest)
    {
        if (tryLoadSignedWithOffset<64, 8>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldrsb<64>(dest, address.Base, memoryTempRegister);
    }

    void load8SignedExtendTo64(FBaseIndex address, RegisterID dest)
    {
        if (address.Scale == TimesOne) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldrsb<64>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldrsb<64>(dest, address.Base, memoryTempRegister);
    }

    void load8SignedExtendTo64(const void* address, RegisterID dest)
    {
        moveToCachedReg(FTrustedImmPtr(address), cachedMemoryTempRegister());
        Assembler.ldrsb<64>(dest, memoryTempRegister, ARM64Registers::ZR);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
    }

    void zeroExtend8To32(RegisterID src, RegisterID dest)
    {
        and32(FTrustedImm32(0xff), src, dest);
    }

    void signExtend8To32(RegisterID src, RegisterID dest)
    {
        Assembler.sxtb<32>(dest, src);
    }

    void zeroExtend8To64(RegisterID src, RegisterID dest)
    {
        and64(FTrustedImm64(0xff), src, dest);
    }

    void signExtend8To64(RegisterID src, RegisterID dest)
    {
        Assembler.sxtb<64>(dest, src);
    }

    void store64(RegisterID src, FAddress address)
    {
        if (tryStoreWithOffset<64>(src, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.str<64>(src, address.Base, memoryTempRegister);
    }

    void store64(RegisterID src, FBaseIndex address)
    {
        if (address.Scale == TimesOne || address.Scale == TimesEight) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.str<64>(src, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.str<64>(src, address.Base, memoryTempRegister);
    }

    void store64(RegisterID src, FPreIndexAddress dest)
    {
        Assembler.str<64>(src, dest.Base, PreIndex(dest.Index));
    }

    void store64(RegisterID src, FPostIndexAddress dest)
    {
        Assembler.str<64>(src, dest.Base, PostIndex(dest.Index));
    }

    void store64(RegisterID src, const void* address)
    {
        store<64>(src, address);
    }

    void store64(FTrustedImm64 imm, const void* address)
    {
        if (!imm.Value) {
            store64(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store64(dataTempRegister, address);
    }

    void store64(FTrustedImm32 imm, FAddress address)
    {
        store64(FTrustedImm64(imm.Value), address);
    }

    void store64(FTrustedImm64 imm, FAddress address)
    {
        if (!imm.Value) {
            store64(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store64(dataTempRegister, address);
    }

    void store64(FTrustedImmPtr imm, FAddress address)
    {
        if (!imm.Value) {
            store64(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store64(dataTempRegister, address);
    }

    void store64(FTrustedImm32 imm, FBaseIndex address)
    {
        store64(FTrustedImm64(imm.Value), address);
    }

    void store64(FTrustedImm64 imm, FBaseIndex address)
    {
        if (!imm.Value) {
            store64(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store64(dataTempRegister, address);
    }

    // FIXME: This could be a shared implementation with a size template but there's no equivalently templated load/store functions to use.
    template<typename SrcType, typename DestType>
    void transfer8(SrcType src, DestType dest)
    {
        if constexpr (std::equality_comparable_with<SrcType, DestType>) {
            if (src == dest)
                return;
        }

        load8(src, getCachedDataTempRegisterIDAndInvalidate());
        store8(getCachedDataTempRegisterIDAndInvalidate(), dest);
    }

    template<typename SrcType, typename DestType>
    void transfer16(SrcType src, DestType dest)
    {
        if constexpr (std::equality_comparable_with<SrcType, DestType>) {
            if (src == dest)
                return;
        }

        load16(src, getCachedDataTempRegisterIDAndInvalidate());
        store16(getCachedDataTempRegisterIDAndInvalidate(), dest);
    }

    template<typename SrcType, typename DestType>
    void transfer32(SrcType src, DestType dest)
    {
        if constexpr (std::equality_comparable_with<SrcType, DestType>) {
            if (src == dest)
                return;
        }

        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        store32(getCachedDataTempRegisterIDAndInvalidate(), dest);
    }

    template<typename SrcType, typename DestType>
    void transfer64(SrcType src, DestType dest)
    {
        if constexpr (std::equality_comparable_with<SrcType, DestType>) {
            if (src == dest)
                return;
        }

        load64(src, getCachedDataTempRegisterIDAndInvalidate());
        store64(getCachedDataTempRegisterIDAndInvalidate(), dest);
    }

    void transfer64(FPostIndexAddress src, FPostIndexAddress dest)
    {
        auto temp = getCachedDataTempRegisterIDAndInvalidate();
        load64(src, temp);
        store64(temp, dest);
    }

    void transferPair64(FPostIndexAddress src, FPostIndexAddress dest)
    {
        auto temp1 = getCachedDataTempRegisterIDAndInvalidate();
        auto temp2 = getCachedMemoryTempRegisterIDAndInvalidate();
        loadPair64(src, temp1, temp2);
        storePair64(temp1, temp2, dest);
    }

    void transferPtr(auto src, auto dest) { transfer64(src, dest); }
    void transferFloat(auto src, auto dest) { transfer32(src, dest); }
    void transferDouble(auto src, auto dest) { transfer64(src, dest); }

    template<typename SrcType, typename DestType>
    void transferVector(SrcType src, DestType dest)
    {
        if constexpr (std::equality_comparable_with<SrcType, DestType>) {
            if (src == dest)
                return;
        }

        loadVector(src, fpTempRegister);
        storeVector(fpTempRegister, dest);
    }

    FDataLabel32 store64WithAddressOffsetPatch(RegisterID src, FAddress address)
    {
        FDataLabel32 label(this);
        signExtend32ToPtrWithFixedWidth(address.Offset, getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.str<64>(src, address.Base, memoryTempRegister, FTargetARM64Assembler::SXTW, 0);
        return label;
    }

    void storePair32(RegisterID src1, RegisterID src2, RegisterID dest)
    {
        storePair32(src1, src2, dest, FTrustedImm32(0));
    }

    void storePair32(RegisterID src1, RegisterID src2, RegisterID dest, FTrustedImm32 offset)
    {
        if (FTargetARM64Assembler::isValidSTPImm<32>(offset.Value)) {
            Assembler.stp<32>(src1, src2, dest, offset.Value);
            return;
        }
        store32(src1, FAddress(dest, offset.Value));
        store32(src2, FAddress(dest, offset.Value + 4));
    }

    void storePair32(RegisterID src1, RegisterID src2, FPreIndexAddress dest)
    {
        Assembler.stp<32>(src1, src2, dest.Base, PairPreIndex(dest.Index));
    }

    void storePair32(RegisterID src1, RegisterID src2, FPostIndexAddress dest)
    {
        Assembler.stp<32>(src1, src2, dest.Base, PairPostIndex(dest.Index));
    }

    void storePair32(RegisterID src1, RegisterID src2, FAddress dest)
    {
        storePair32(src1, src2, dest.Base, FTrustedImm32(dest.Offset));
    }

    void storePair32(FPRegisterID src1, FPRegisterID src2, RegisterID dest, FTrustedImm32 offset)
    {
        if (FTargetARM64Assembler::isValidSTPFPImm<32>(offset.Value)) {
            Assembler.stp<32>(src1, src2, dest, offset.Value);
            return;
        }
        storeFloat(src1, FAddress(dest, offset.Value));
        storeFloat(src2, FAddress(dest, offset.Value + 4));
    }

    void storePairFloat(FPRegisterID src1, FPRegisterID src2, FAddress dest)
    {
        storePair32(src1, src2, dest.Base, FTrustedImm32(dest.Offset));
    }

    void storePair64(RegisterID src1, RegisterID src2, RegisterID dest)
    {
        storePair64(src1, src2, dest, FTrustedImm32(0));
    }

    void storePair64(RegisterID src1, RegisterID src2, RegisterID dest, FTrustedImm32 offset)
    {
        if (FTargetARM64Assembler::isValidSTPImm<64>(offset.Value)) {
            Assembler.stp<64>(src1, src2, dest, offset.Value);
            return;
        }
        store64(src1, FAddress(dest, offset.Value));
        store64(src2, FAddress(dest, offset.Value + 8));
    }

    void storePair64(RegisterID src1, RegisterID src2, FPreIndexAddress dest)
    {
        Assembler.stp<64>(src1, src2, dest.Base, PairPreIndex(dest.Index));
    }

    void storePair64(RegisterID src1, RegisterID src2, FPostIndexAddress dest)
    {
        Assembler.stp<64>(src1, src2, dest.Base, PairPostIndex(dest.Index));
    }

    void storePair64WithNonTemporalAccess(RegisterID src1, RegisterID src2, RegisterID dest)
    {
        storePair64WithNonTemporalAccess(src1, src2, dest, FTrustedImm32(0));
    }

    void storePair64WithNonTemporalAccess(RegisterID src1, RegisterID src2, RegisterID dest, FTrustedImm32 offset)
    {
        if (FTargetARM64Assembler::isValidSTPImm<64>(offset.Value)) {
            Assembler.stnp<64>(src1, src2, dest, offset.Value);
            return;
        }
        store64(src1, FAddress(dest, offset.Value));
        store64(src2, FAddress(dest, offset.Value + 8));
    }

    void storePair64(RegisterID src1, RegisterID src2, FAddress dest)
    {
        storePair64(src1, src2, dest.Base, FTrustedImm32(dest.Offset));
    }

    void storePair64(FPRegisterID src1, FPRegisterID src2, RegisterID dest)
    {
        storePair64(src1, src2, dest, FTrustedImm32(0));
    }

    void storePair64(FPRegisterID src1, FPRegisterID src2, RegisterID dest, FTrustedImm32 offset)
    {
        if (FTargetARM64Assembler::isValidSTPFPImm<64>(offset.Value)) {
            Assembler.stp<64>(src1, src2, dest, offset.Value);
            return;
        }
        storeDouble(src1, FAddress(dest, offset.Value));
        storeDouble(src2, FAddress(dest, offset.Value + 8));
    }

    void storePairDouble(FPRegisterID src1, FPRegisterID src2, FAddress dest)
    {
        storePair64(src1, src2, dest.Base, FTrustedImm32(dest.Offset));
    }

    void store32(RegisterID src, FAddress address)
    {
        if (tryStoreWithOffset<32>(src, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.str<32>(src, address.Base, memoryTempRegister);
    }

    void store32(RegisterID src, FBaseIndex address)
    {
        if (address.Scale == TimesOne || address.Scale == TimesFour) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.str<32>(src, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.str<32>(src, address.Base, memoryTempRegister);
    }

    void store32(RegisterID src, const void* address)
    {
        store<32>(src, address);
    }

    void store32(FTrustedImm32 imm, FAddress address)
    {
        if (!imm.Value) {
            store32(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store32(dataTempRegister, address);
    }

    void store32(FTrustedImm32 imm, FBaseIndex address)
    {
        if (!imm.Value) {
            store32(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store32(dataTempRegister, address);
    }

    void store32(FTrustedImm32 imm, const void* address)
    {
        if (!imm.Value) {
            store32(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store32(dataTempRegister, address);
    }

    void store32(RegisterID src, FPreIndexAddress dest)
    {
        Assembler.str<32>(src, dest.Base, PreIndex(dest.Index));
    }

    void store32(RegisterID src, FPostIndexAddress dest)
    {
        Assembler.str<32>(src, dest.Base, PostIndex(dest.Index));
    }

    void store16(RegisterID src, FAddress address)
    {
        if (tryStoreWithOffset<16>(src, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.strh(src, address.Base, memoryTempRegister);
    }

    void store16(RegisterID src, FBaseIndex address)
    {
        if (address.Scale == TimesOne || address.Scale == TimesTwo) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.strh(src, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.strh(src, address.Base, memoryTempRegister);
    }

    void store16(RegisterID src, const void* address)
    {
        store<16>(src, address);
    }

    void store16(FTrustedImm32 imm, const void* address)
    {
        if (!imm.Value) {
            store16(ARM64Registers::ZR, address);
            return;
        }

        moveToCachedReg(imm, dataMemoryTempRegister());
        store16(dataTempRegister, address);
    }

    void store16(FTrustedImm32 imm, FAddress address)
    {
        FTrustedImm32 imm16(static_cast<int16_t>(imm.Value));
        if (!imm16.Value) {
            store16(ARM64Registers::ZR, address);
            return;
        }

        move(imm16, getCachedDataTempRegisterIDAndInvalidate());
        store16(dataTempRegister, address);
    }

    void store16(FTrustedImm32 imm, FBaseIndex address)
    {
        FTrustedImm32 imm16(static_cast<int16_t>(imm.Value));
        if (!imm16.Value) {
            store16(ARM64Registers::ZR, address);
            return;
        }

        move(imm16, getCachedDataTempRegisterIDAndInvalidate());
        store16(dataTempRegister, address);
    }

    void store8(RegisterID src, FBaseIndex address)
    {
        if (address.Scale == TimesOne) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.strb(src, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.strb(src, address.Base, memoryTempRegister);
    }

    void store8(RegisterID src, const void* address)
    {
        move(FTrustedImmPtr(address), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.strb(src, memoryTempRegister, 0);
    }

    void store8(RegisterID src, FAddress address)
    {
        if (tryStoreWithOffset<8>(src, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.strb(src, address.Base, memoryTempRegister);
    }

    void store8(FTrustedImm32 imm, const void* address)
    {
        FTrustedImm32 imm8(static_cast<int8_t>(imm.Value));
        if (!imm8.Value) {
            store8(ARM64Registers::ZR, address);
            return;
        }

        move(imm8, getCachedDataTempRegisterIDAndInvalidate());
        store8(dataTempRegister, address);
    }

    void store8(FTrustedImm32 imm, FAddress address)
    {
        FTrustedImm32 imm8(static_cast<int8_t>(imm.Value));
        if (!imm8.Value) {
            store8(ARM64Registers::ZR, address);
            return;
        }

        move(imm8, getCachedDataTempRegisterIDAndInvalidate());
        store8(dataTempRegister, address);
    }

    void store8(FTrustedImm32 imm, FBaseIndex address)
    {
        FTrustedImm32 imm8(static_cast<int8_t>(imm.Value));
        if (!imm8.Value) {
            store8(ARM64Registers::ZR, address);
            return;
        }

        move(imm8, getCachedDataTempRegisterIDAndInvalidate());
        store8(dataTempRegister, address);
    }

    void store8(RegisterID src, RegisterID dest, PostIndex simm)
    {
        Assembler.strb(src, dest, simm);
    }

    void getEffectiveAddress(FBaseIndex address, RegisterID dest)
    {
        if (address.Extend == EExtend::None)
            Assembler.add<64>(dest, address.Base, address.Index, FTargetARM64Assembler::LSL, address.Scale);
        else
            Assembler.add<64>(dest, address.Base, address.Index, indexExtendType(address), address.Scale);
        if (address.Offset)
            add64(FTrustedImm32(address.Offset), dest);
    }

    // Floating-point operations:

    static bool supportsFloatingPointRounding() { return true; }
    static bool supportsCountPopulation() { return true; }

    enum BranchTruncateType { BranchIfTruncateFailed, BranchIfTruncateSuccessful };

    void absDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fabs<64>(dest, src);
    }

    void absFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fabs<32>(dest, src);
    }

    void addDouble(FPRegisterID src, FPRegisterID dest)
    {
        addDouble(dest, src, dest);
    }

    void addDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fadd<64>(dest, op1, op2);
    }

    void addDouble(FAddress src, FPRegisterID dest)
    {
        loadDouble(src, fpTempRegister);
        addDouble(fpTempRegister, dest);
    }

    void addDouble(FAbsoluteAddress address, FPRegisterID dest)
    {
        loadDouble(FTrustedImmPtr(address.Ptr), fpTempRegister);
        addDouble(fpTempRegister, dest);
    }

    void addFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fadd<32>(dest, op1, op2);
    }

    void ceilDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintp<64>(dest, src);
    }

    void ceilFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintp<32>(dest, src);
    }

    void floorDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintm<64>(dest, src);
    }

    void floorFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintm<32>(dest, src);
    }

    void truncDouble(FPRegisterID src, FPRegisterID dst)
    {
        roundTowardZeroDouble(src, dst);
    }

    void truncFloat(FPRegisterID src, FPRegisterID dst)
    {
        roundTowardZeroFloat(src, dst);
    }

    void roundTowardNearestIntDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintn<64>(dest, src);
    }

    void roundTowardNearestIntFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintn<32>(dest, src);
    }

    void roundTowardZeroDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintz<64>(dest, src);
    }

    void roundTowardZeroFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.frintz<32>(dest, src);
    }

    void roundTowardZeroInt32Double(FPRegisterID src, FPRegisterID dest)
    {
        checkSlow(supportsRoundFloatToIntegerFloat());
        Assembler.frint32z<64>(dest, src);
    }

    void roundTowardZeroInt32Float(FPRegisterID src, FPRegisterID dest)
    {
        checkSlow(supportsRoundFloatToIntegerFloat());
        Assembler.frint32z<32>(dest, src);
    }

    void roundTowardZeroInt64Double(FPRegisterID src, FPRegisterID dest)
    {
        checkSlow(supportsRoundFloatToIntegerFloat());
        Assembler.frint64z<64>(dest, src);
    }

    void roundTowardZeroInt64Float(FPRegisterID src, FPRegisterID dest)
    {
        checkSlow(supportsRoundFloatToIntegerFloat());
        Assembler.frint64z<32>(dest, src);
    }

    // Convert 'src' to an integer, and places the resulting 'dest'.
    // If the result is not representable as a 32 bit value, branch.
    // May also branch for some values that are representable in 32 bits
    // (specifically, in this case, 0).
    void branchConvertDoubleToInt32(FPRegisterID src, RegisterID dest, FJumpList& failureCases, FPRegisterID, bool negZeroCheck = true)
    {
        Assembler.fcvtns<32, 64>(dest, src);
        if (supportsRoundFloatToIntegerFloat())
            Assembler.frint32z<64>(fpTempRegister, src);
        else {
            // Convert the integer result back to float & compare to the original value - if not equal or unordered (NaN) then jump.
            Assembler.scvtf<64, 32>(fpTempRegister, dest);
        }
        failureCases.Append(branchDouble(DoubleNotEqualOrUnordered, src, fpTempRegister));

        // Test for negative zero.
        if (negZeroCheck) {
            FJump valueIsNonZero = branchTest32(NonZero, dest);
            RegisterID scratch = getCachedMemoryTempRegisterIDAndInvalidate();
            Assembler.fmov<64>(scratch, src);
            failureCases.Append(makeTestBitAndBranch(scratch, 63, IsNonZero));
            valueIsNonZero.Link(this);
        }
    }

    FJump branchDouble(EDoubleCondition cond, FPRegisterID left, FPRegisterID right)
    {
        Assembler.fcmp<64>(left, right);
        return jumpAfterFloatingPointCompare(cond);
    }

    FJump branchFloat(EDoubleCondition cond, FPRegisterID left, FPRegisterID right)
    {
        Assembler.fcmp<32>(left, right);
        return jumpAfterFloatingPointCompare(cond);
    }

    FJump branchDoubleWithZero(EDoubleCondition cond, FPRegisterID left)
    {
        Assembler.fcmp_0<64>(left);
        return jumpAfterFloatingPointCompare(cond);
    }

    FJump branchFloatWithZero(EDoubleCondition cond, FPRegisterID left)
    {
        Assembler.fcmp_0<32>(left);
        return jumpAfterFloatingPointCompare(cond);
    }

    void compareDouble(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, RegisterID dest)
    {
        floatingPointCompare(cond, dest, [&]() {
            Assembler.fcmp<64>(left, right);
        });
    }

    void compareFloat(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, RegisterID dest)
    {
        floatingPointCompare(cond, dest, [&]() {
            Assembler.fcmp<32>(left, right);
        });
    }

    void compareDoubleWithZero(EDoubleCondition cond, FPRegisterID left, RegisterID dest)
    {
        floatingPointCompare(cond, dest, [&]() {
            Assembler.fcmp_0<64>(left);
        });
    }

    void compareFloatWithZero(EDoubleCondition cond, FPRegisterID left, RegisterID dest)
    {
        floatingPointCompare(cond, dest, [&]() {
            Assembler.fcmp_0<32>(left);
        });
    }

    FJump branchDoubleNonZero(FPRegisterID reg, FPRegisterID)
    {
        Assembler.fcmp_0<64>(reg);
        FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
        FJump result = makeBranch(FTargetARM64Assembler::ConditionNE);
        unordered.Link(this);
        return result;
    }

    FJump branchDoubleZeroOrNaN(FPRegisterID reg, FPRegisterID)
    {
        Assembler.fcmp_0<64>(reg);
        FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
        FJump notEqual = makeBranch(FTargetARM64Assembler::ConditionNE);
        unordered.Link(this);
        // We get here if either unordered or equal.
        FJump result = jump();
        notEqual.Link(this);
        return result;
    }

    FJump branchTruncateDoubleToInt32(FPRegisterID src, RegisterID dest, BranchTruncateType branchType = BranchIfTruncateFailed)
    {
        // Truncate to a 64-bit integer in dataTempRegister, copy the low 32-bit to dest.
        Assembler.fcvtzs<64, 64>(getCachedDataTempRegisterIDAndInvalidate(), src);
        zeroExtend32ToWord(dataTempRegister, dest);
        // Check the low 32-bits sign extend to be equal to the full value.
        Assembler.cmp<64>(dataTempRegister, dataTempRegister, FTargetARM64Assembler::SXTW, 0);
        return FJump(makeBranch(branchType == BranchIfTruncateSuccessful ? Equal : NotEqual));
    }

    void convertDoubleToFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fcvt<32, 64>(dest, src);
    }

    void convertFloatToDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fcvt<64, 32>(dest, src);
    }



    void convertInt32ToDouble(FTrustedImm32 imm, FPRegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        convertInt32ToDouble(dataTempRegister, dest);
    }
    
    void convertInt32ToDouble(RegisterID src, FPRegisterID dest)
    {
        Assembler.scvtf<64, 32>(dest, src);
    }

    void convertInt32ToDouble(FAddress address, FPRegisterID dest)
    {
        load32(address, getCachedDataTempRegisterIDAndInvalidate());
        convertInt32ToDouble(dataTempRegister, dest);
    }

    void convertInt32ToDouble(FAbsoluteAddress address, FPRegisterID dest)
    {
        load32(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        convertInt32ToDouble(dataTempRegister, dest);
    }

    void convertInt32ToFloat(RegisterID src, FPRegisterID dest)
    {
        Assembler.scvtf<32, 32>(dest, src);
    }

    void convertUInt32ToDouble(RegisterID src, FPRegisterID dest)
    {
        Assembler.ucvtf<64, 32>(dest, src);
    }

    void convertUInt32ToFloat(RegisterID src, FPRegisterID dest)
    {
        Assembler.ucvtf<32, 32>(dest, src);
    }

    void convertInt64ToDouble(RegisterID src, FPRegisterID dest)
    {
        Assembler.scvtf<64, 64>(dest, src);
    }

    void convertInt64ToFloat(RegisterID src, FPRegisterID dest)
    {
        Assembler.scvtf<32, 64>(dest, src);
    }

    void convertUInt64ToDouble(RegisterID src, FPRegisterID dest)
    {
        Assembler.ucvtf<64, 64>(dest, src);
    }

    void convertUInt64ToFloat(RegisterID src, FPRegisterID dest)
    {
        Assembler.ucvtf<32, 64>(dest, src);
    }

    void divDouble(FPRegisterID src, FPRegisterID dest)
    {
        divDouble(dest, src, dest);
    }

    void divDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fdiv<64>(dest, op1, op2);
    }

    void divFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fdiv<32>(dest, op1, op2);
    }
    

    

    void loadDouble(FAddress address, FPRegisterID dest)
    {
        if (tryLoadWithOffset<64>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldr<64>(dest, address.Base, memoryTempRegister);
    }

    void loadDouble(FBaseIndex address, FPRegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesEight) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldr<64>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldr<64>(dest, address.Base, memoryTempRegister);
    }
    
    void loadDouble(FTrustedImmPtr address, FPRegisterID dest)
    {
        moveToCachedReg(address, cachedMemoryTempRegister());
        Assembler.ldr<64>(dest, memoryTempRegister, ARM64Registers::ZR);
    }

    void loadFloat(FAddress address, FPRegisterID dest)
    {
        if (tryLoadWithOffset<32>(dest, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.ldr<32>(dest, address.Base, memoryTempRegister);
    }

    void loadFloat(FBaseIndex address, FPRegisterID dest)
    {
        if (address.Scale == TimesOne || address.Scale == TimesFour) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.ldr<32>(dest, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.ldr<32>(dest, address.Base, memoryTempRegister);
    }

    void loadFloat(FTrustedImmPtr address, FPRegisterID dest)
    {
        moveToCachedReg(address, cachedMemoryTempRegister());
        Assembler.ldr<32>(dest, memoryTempRegister, ARM64Registers::ZR);
    }




    void moveDouble(FPRegisterID src, FPRegisterID dest)
    {
        if (src != dest)
            Assembler.fmov<64>(dest, src);
    }



    void moveZeroToDouble(FPRegisterID reg)
    {
        // Intentionally use 128bit width here to clear all part of this register with zero.
        Assembler.movi<128, 8>(reg, 0);
    }

    void moveZeroToFloat(FPRegisterID reg)
    {
        // Intentionally use 128bit width here to clear all part of this register with zero.
        Assembler.movi<128, 8>(reg, 0);
    }

    void moveZeroToFloat16(FPRegisterID reg)
    {
        // Intentionally use 128bit width here to clear all part of this register with zero.
        Assembler.movi<128, 8>(reg, 0);
    }

    void moveDoubleTo64(FPRegisterID src, RegisterID dest)
    {
        Assembler.fmov<64>(dest, src);
    }

    void moveFloatTo32(FPRegisterID src, RegisterID dest)
    {
        Assembler.fmov<32>(dest, src);
    }

    void moveFloat16To16(FPRegisterID src, RegisterID dest)
    {
        checkSlow(supportsFloat16());
        Assembler.fmov<16>(dest, src);
    }

    void move64ToDouble(RegisterID src, FPRegisterID dest)
    {
        Assembler.fmov<64>(dest, src);
    }

    // Move a 64-bit immediate into a double register (D register).
    // This function tries multiple ARM64 SIMD immediate encoding schemes in order of preference:
    //
    // 1. Zero: Use movi<128> to clear the entire register (handled by moveZeroToDouble)
    // 2. FP immediate: Use fmov if the value matches ARM64's 8-bit FP immediate format
    // 3. Byte mask: Use movi<64> for patterns where each byte is 0x00 or 0xFF
    // 4. Inverted byte mask: Use mvni<64> for patterns where ~value is a byte mask
    // 5. Repeated 32-bit: If top and bottom 32 bits are equal, use move32ToFloat logic
    // 6. Fallback: Load immediate to GPR, then use fmov to transfer to FP register
    //
    // The recursive 32-bit check (step 5) allows us to use all the 32-bit optimizations
    // (LSL shifts, MSL patterns, etc.) for 64-bit values with repeated halves.
    //
    // Examples:
    //   0x8000000080000000 → Use move32ToFloat logic for 0x80000000
    //   0xFF00FF00FF00FF00 → Byte mask pattern
    //   0x00FF00FF00FF00FF → Inverted byte mask of 0xFF00FF00FF00FF00
    void move64ToDouble(FTrustedImm64 imm, FPRegisterID dest)
    {
        if (!imm.Value) {
            moveZeroToDouble(dest);
            return;
        }

        if (FTargetARM64Assembler::canEncodeFPImm<64>(imm.Value)) {
            Assembler.fmov<64>(dest, imm.Value);
            return;
        }

        uint64_t value = static_cast<uint64_t>(imm.Value);

        // Check for byte-mask pattern where each byte is 0x00 or 0xFF
        auto fpImm = FARM64FPImmediate::Create64(value);
        if (fpImm.IsValid()) {
            Assembler.movi<64, 64>(dest, fpImm.Value());
            return;
        }

        // Check if top and bottom 32 bits are equal - if so, we can use all
        // the 32-bit immediate patterns (LSL, MSL, byte mask) on the repeated value
        {
            uint32_t low32 = static_cast<uint32_t>(value);
            uint32_t high32 = static_cast<uint32_t>(value >> 32);
            if (low32 == high32) {
                // Try FP immediate encoding - use vector FMOV to load both lanes
                if (FTargetARM64Assembler::canEncodeFPImm<32>(low32)) {
                    Assembler.fmov_v<64, 32>(dest, low32);
                    return;
                }

                // Try 32-bit shifted immediate (LSL)
                auto shiftedImm = ARM64ShiftedImmediate32::create(low32);
                if (shiftedImm.IsValid()) {
                    Assembler.movi<64, 32>(dest, shiftedImm.immediate(), shiftedImm.shift());
                    return;
                }

                // Try inverted 32-bit shifted immediate (LSL)
                auto shiftedImmInverted = ARM64ShiftedImmediate32::create(~low32);
                if (shiftedImmInverted.IsValid()) {
                    Assembler.mvni<64, 32>(dest, shiftedImmInverted.immediate(), shiftedImmInverted.shift());
                    return;
                }

                // Try MSL (Mask Shift Left) patterns
                auto mslImm = ARM64ShiftedImmediateMSL32::create(low32);
                if (mslImm.IsValid()) {
                    Assembler.movi<64, 32, FTargetARM64Assembler::ShiftMode::MSL>(dest, mslImm.immediate(), mslImm.shift());
                    return;
                }

                // Try inverted MSL patterns
                auto mslImmInverted = ARM64ShiftedImmediateMSL32::create(~low32);
                if (mslImmInverted.IsValid()) {
                    Assembler.mvni<64, 32, FTargetARM64Assembler::ShiftMode::MSL>(dest, mslImmInverted.immediate(), mslImmInverted.shift());
                    return;
                }
            }
        }

        // Check if all four 16-bit values are equal
        // Example: 0x1200120012001200 can be encoded as movi Vd.4H, #0x12, lsl #8
        {
            uint16_t lane0 = static_cast<uint16_t>(value);
            uint16_t lane1 = static_cast<uint16_t>(value >> 16);
            uint16_t lane2 = static_cast<uint16_t>(value >> 32);
            uint16_t lane3 = static_cast<uint16_t>(value >> 48);
            if (lane0 == lane1 && lane0 == lane2 && lane0 == lane3) {
                // Try FP immediate encoding - use vector FMOV to load both lanes
                if (supportsFloat16() && FTargetARM64Assembler::canEncodeFPImm<16>(lane0)) {
                    Assembler.fmov_v<64, 16>(dest, lane0);
                    return;
                }

                // Try 16-bit LSL shifted immediate
                auto shiftedImm16 = ARM64ShiftedImmediate16::create(lane0);
                if (shiftedImm16.IsValid()) {
                    Assembler.movi<64, 16>(dest, shiftedImm16.immediate(), shiftedImm16.shift());
                    return;
                }

                // Try inverted 16-bit LSL shifted immediate
                auto shiftedImm16Inverted = ARM64ShiftedImmediate16::create(static_cast<uint16_t>(~lane0));
                if (shiftedImm16Inverted.IsValid()) {
                    Assembler.mvni<64, 16>(dest, shiftedImm16Inverted.immediate(), shiftedImm16Inverted.shift());
                    return;
                }
            }
        }

        // Check if all 8 bytes are the same (8-bit scalar replication)
        // Example: 0x4242424242424242 → movi v0.8B, #0x42
        uint8_t byte0 = static_cast<uint8_t>(value);
        bool allBytesEqual = true;
        for (int i = 1; i < 8; ++i) {
            if (static_cast<uint8_t>(value >> (i * 8)) != byte0) {
                allBytesEqual = false;
                break;
            }
        }
        if (allBytesEqual) {
            Assembler.movi<64, 8>(dest, byte0);
            return;
        }

        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.fmov<64>(dest, dataTempRegister);
    }

    void move32ToFloat(RegisterID src, FPRegisterID dest)
    {
        Assembler.fmov<32>(dest, src);
    }

    // Move a 32-bit immediate into a float register (S register).
    // This function tries multiple ARM64 SIMD immediate encoding schemes in order of preference:
    //
    // 1. Zero: Use movi<128> to clear the entire register (handled by moveZeroToFloat)
    // 2. FP immediate: Use fmov if the value matches ARM64's 8-bit FP immediate format
    // 3. Shifted immediate (LSL): Use movi Vd.2S, #imm8, lsl #shift for patterns like 0x80000000
    // 4. Inverted shifted (LSL): Use mvni Vd.2S, #imm8, lsl #shift for patterns like 0x7FFFFFFF
    // 5. MSL patterns: Use movi/mvni Vd.2S, #imm8, MSL #shift for masks with ones (e.g., 0x0042FFFF)
    // 6. Byte mask: Use movi<64> for patterns where each byte is 0x00 or 0xFF
    // 7. Fallback: Load immediate to GPR, then use fmov to transfer to FP register
    //
    // Encodings 3-6 provide single-instruction materialization (vs 2-instruction fallback),
    // which reduces code size by 50% and potentially improves performance.
    //
    // Common patterns optimized:
    //   0x80000000 → movi v0.2S, #0x80, lsl #24  (sign bit, used in abs/negate)
    //   0x7FFFFFFF → mvni v0.2S, #0x80, lsl #24  (INT32_MAX, used in range checking)
    //   0x000000FF → movi v0.2S, #0xFF, lsl #0   (byte mask)
    //   0x0042FFFF → movi v0.2S, #0x42, MSL #16  (mask with specific byte)
    //   0xFFBD0000 → mvni v0.2S, #0x42, MSL #16  (inverted mask)
    void move32ToFloat(FTrustedImm32 imm, FPRegisterID dest)
    {
        if (!imm.Value) {
            moveZeroToFloat(dest);
            return;
        }

        if (FTargetARM64Assembler::canEncodeFPImm<32>(imm.Value)) {
            Assembler.fmov<32>(dest, imm.Value);
            return;
        }

        // Check for 32-bit shifted immediate (single byte at shift 0, 8, 16, or 24)
        // Example: 0x80000000 → imm=0x80, shift=24
        auto shiftedImm = ARM64ShiftedImmediate32::create(static_cast<uint32_t>(imm.Value));
        if (shiftedImm.IsValid()) {
            Assembler.movi<64, 32>(dest, shiftedImm.immediate(), shiftedImm.shift());
            return;
        }

        // Check for inverted 32-bit shifted immediate
        // Example: 0x7FFFFFFF → ~0x80000000 → imm=0x80, shift=24
        auto shiftedImmInverted = ARM64ShiftedImmediate32::create(static_cast<uint32_t>(~imm.Value));
        if (shiftedImmInverted.IsValid()) {
            Assembler.mvni<64, 32>(dest, shiftedImmInverted.immediate(), shiftedImmInverted.shift());
            return;
        }

        // Check for MSL (Mask Shift Left) patterns
        // Example: 0x0042FFFF → imm=0x42, shift=16, MSL
        auto mslImm = ARM64ShiftedImmediateMSL32::create(static_cast<uint32_t>(imm.Value));
        if (mslImm.IsValid()) {
            Assembler.movi<64, 32, FTargetARM64Assembler::ShiftMode::MSL>(dest, mslImm.immediate(), mslImm.shift());
            return;
        }

        // Check for inverted MSL patterns
        // Example: 0xFFBD0000 → ~0x0042FFFF → imm=0x42, shift=16, MSL
        auto mslImmInverted = ARM64ShiftedImmediateMSL32::create(static_cast<uint32_t>(~imm.Value));
        if (mslImmInverted.IsValid()) {
            Assembler.mvni<64, 32, FTargetARM64Assembler::ShiftMode::MSL>(dest, mslImmInverted.immediate(), mslImmInverted.shift());
            return;
        }

        // Check for byte-mask pattern where each byte is 0x00 or 0xFF
        // Example: 0xFF00FF00 → each byte is independently 0x00 or 0xFF
        // Generate 64bit movi pattern and use movi<64>.
        auto fpImm = FARM64FPImmediate::Create64(static_cast<uint32_t>(imm.Value));
        if (fpImm.IsValid()) {
            Assembler.movi<64, 64>(dest, fpImm.Value());
            return;
        }

        // Check if the 32-bit value consists of two repeated 16-bit halves
        // Example: 0x12001200 can be encoded as movi Vd.4H, #0x12, lsl #8
        {
            uint16_t low16 = static_cast<uint16_t>(imm.Value);
            uint16_t high16 = static_cast<uint16_t>(imm.Value >> 16);
            if (low16 == high16) {
                // Try FP immediate encoding - use vector FMOV to load both lanes
                if (supportsFloat16() && FTargetARM64Assembler::canEncodeFPImm<16>(low16)) {
                    Assembler.fmov_v<64, 16>(dest, low16);
                    return;
                }

                // Try 16-bit LSL shifted immediate
                auto shiftedImm16 = ARM64ShiftedImmediate16::create(low16);
                if (shiftedImm16.IsValid()) {
                    Assembler.movi<64, 16>(dest, shiftedImm16.immediate(), shiftedImm16.shift());
                    return;
                }

                // Try inverted 16-bit LSL shifted immediate
                auto shiftedImm16Inverted = ARM64ShiftedImmediate16::create(static_cast<uint16_t>(~low16));
                if (shiftedImm16Inverted.IsValid()) {
                    Assembler.mvni<64, 16>(dest, shiftedImm16Inverted.immediate(), shiftedImm16Inverted.shift());
                    return;
                }
            }
        }

        // Check if all 4 bytes are the same (8-bit scalar replication)
        // Example: 0x42424242 → movi v0.8B, #0x42
        uint8_t byte0 = static_cast<uint8_t>(imm.Value);
        uint8_t byte1 = static_cast<uint8_t>(imm.Value >> 8);
        uint8_t byte2 = static_cast<uint8_t>(imm.Value >> 16);
        uint8_t byte3 = static_cast<uint8_t>(imm.Value >> 24);
        if (byte0 == byte1 && byte0 == byte2 && byte0 == byte3) {
            Assembler.movi<64, 8>(dest, byte0);
            return;
        }

        // Fallback: Two-instruction sequence (GPR load + fmov)
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.fmov<32>(dest, dataTempRegister);
    }

    void move16ToFloat16(RegisterID src, FPRegisterID dest)
    {
        checkSlow(supportsFloat16());
        Assembler.fmov<16>(dest, src);
    }

    void move16ToFloat16(FTrustedImm32 imm, FPRegisterID dest)
    {
        checkSlow(supportsFloat16());
        uint16_t value = static_cast<uint16_t>(imm.Value);

        if (!value) {
            moveZeroToFloat(dest);
            return;
        }

        if (FTargetARM64Assembler::canEncodeFPImm<16>(value)) {
            Assembler.fmov<16>(dest, value);
            return;
        }

        // Try 16-bit LSL shifted immediate
        auto shiftedImm16 = ARM64ShiftedImmediate16::create(value);
        if (shiftedImm16.IsValid()) {
            Assembler.movi<64, 16>(dest, shiftedImm16.immediate(), shiftedImm16.shift());
            return;
        }

        // Try inverted 16-bit LSL shifted immediate
        auto shiftedImm16Inverted = ARM64ShiftedImmediate16::create(static_cast<uint16_t>(~value));
        if (shiftedImm16Inverted.IsValid()) {
            Assembler.mvni<64, 16>(dest, shiftedImm16Inverted.immediate(), shiftedImm16Inverted.shift());
            return;
        }

        // Check if all 4 bytes are the same (8-bit scalar replication)
        // Example: 0x42424242 → movi v0.8B, #0x42
        uint8_t byte0 = static_cast<uint8_t>(value);
        uint8_t byte1 = static_cast<uint8_t>(value >> 8);
        if (byte0 == byte1) {
            Assembler.movi<64, 8>(dest, byte0);
            return;
        }

        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.fmov<16>(dest, dataTempRegister);
    }

    void moveConditionallyDouble(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, RegisterID src, RegisterID dest)
    {
        Assembler.fcmp<64>(left, right);
        moveConditionallyAfterFloatingPointCompare<64>(cond, src, dest);
    }

    void moveConditionallyDouble(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.fcmp<64>(left, right);
        moveConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void moveConditionallyDoubleWithZero(EDoubleCondition cond, FPRegisterID left, RegisterID src, RegisterID dest)
    {
        Assembler.fcmp_0<64>(left);
        moveConditionallyAfterFloatingPointCompare<64>(cond, src, dest);
    }

    void moveConditionallyDoubleWithZero(EDoubleCondition cond, FPRegisterID left, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.fcmp_0<64>(left);
        moveConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void moveConditionallyFloat(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, RegisterID src, RegisterID dest)
    {
        Assembler.fcmp<32>(left, right);
        moveConditionallyAfterFloatingPointCompare<64>(cond, src, dest);
    }

    void moveConditionallyFloat(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.fcmp<32>(left, right);
        moveConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void moveConditionallyFloatWithZero(EDoubleCondition cond, FPRegisterID left, RegisterID src, RegisterID dest)
    {
        Assembler.fcmp_0<32>(left);
        moveConditionallyAfterFloatingPointCompare<64>(cond, src, dest);
    }

    void moveConditionallyFloatWithZero(EDoubleCondition cond, FPRegisterID left, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.fcmp_0<32>(left);
        moveConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    template<int datasize>
    void moveConditionallyAfterFloatingPointCompare(EDoubleCondition cond, RegisterID src, RegisterID dest)
    {
        if (cond == DoubleNotEqualAndOrdered) {
            FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
            Assembler.csel<datasize>(dest, src, dest, FTargetARM64Assembler::ConditionNE);
            unordered.Link(this);
            return;
        }
        if (cond == DoubleEqualOrUnordered) {
            // If the compare is unordered, src is copied to dest and the
            // next csel has all arguments equal to src.
            // If the compare is ordered, dest is unchanged and EQ decides
            // what value to set.
            Assembler.csel<datasize>(dest, src, dest, FTargetARM64Assembler::ConditionVS);
            Assembler.csel<datasize>(dest, src, dest, FTargetARM64Assembler::ConditionEQ);
            return;
        }
        Assembler.csel<datasize>(dest, src, dest, ARM64Condition(cond));
    }

    template<int datasize>
    void moveConditionallyAfterFloatingPointCompare(EDoubleCondition cond, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        if (cond == DoubleNotEqualAndOrdered) {
            if (dest == thenCase) {
                // If the compare is unordered, elseCase is copied to thenCase and the
                // next csel has all arguments equal to elseCase.
                // If the compare is ordered, dest is unchanged and NE decides
                // what value to set.
                Assembler.csel<datasize>(thenCase, elseCase, thenCase, FTargetARM64Assembler::ConditionVS);
                Assembler.csel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionNE);
            } else {
                move(elseCase, dest);
                FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
                Assembler.csel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionNE);
                unordered.Link(this);
            }
            return;
        }
        if (cond == DoubleEqualOrUnordered) {
            if (dest == elseCase) {
                // If the compare is unordered, thenCase is copied to elseCase and the
                // next csel has all arguments equal to thenCase.
                // If the compare is ordered, dest is unchanged and EQ decides
                // what value to set.
                Assembler.csel<datasize>(elseCase, thenCase, elseCase, FTargetARM64Assembler::ConditionVS);
                Assembler.csel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionEQ);
            } else {
                move(thenCase, dest);
                FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
                Assembler.csel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionEQ);
                unordered.Link(this);
            }
            return;
        }
        Assembler.csel<datasize>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    template<int datasize>
    void moveDoubleConditionallyAfterFloatingPointCompare(EDoubleCondition cond, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        if (cond == DoubleNotEqualAndOrdered) {
            if (dest == thenCase) {
                // If the compare is unordered, elseCase is copied to thenCase and the
                // next fcsel has all arguments equal to elseCase.
                // If the compare is ordered, dest is unchanged and NE decides
                // what value to set.
                Assembler.fcsel<datasize>(thenCase, elseCase, thenCase, FTargetARM64Assembler::ConditionVS);
                Assembler.fcsel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionNE);
            } else {
                moveDouble(elseCase, dest);
                FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
                Assembler.fcsel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionNE);
                unordered.Link(this);
            }
            return;
        }
        if (cond == DoubleEqualOrUnordered) {
            if (dest == elseCase) {
                // If the compare is unordered, thenCase is copied to elseCase and the
                // next csel has all arguments equal to thenCase.
                // If the compare is ordered, dest is unchanged and EQ decides
                // what value to set.
                Assembler.fcsel<datasize>(elseCase, thenCase, elseCase, FTargetARM64Assembler::ConditionVS);
                Assembler.fcsel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionEQ);
            } else {
                moveDouble(thenCase, dest);
                FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
                Assembler.fcsel<datasize>(dest, thenCase, elseCase, FTargetARM64Assembler::ConditionEQ);
                unordered.Link(this);
            }
            return;
        }
        Assembler.fcsel<datasize>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionallyDouble(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.fcmp<64>(left, right);
        moveDoubleConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void moveDoubleConditionallyDoubleWithZero(EDoubleCondition cond, FPRegisterID left, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.fcmp_0<64>(left);
        moveDoubleConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void moveDoubleConditionallyFloat(EDoubleCondition cond, FPRegisterID left, FPRegisterID right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.fcmp<32>(left, right);
        moveDoubleConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void moveDoubleConditionallyFloatWithZero(EDoubleCondition cond, FPRegisterID left, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.fcmp_0<32>(left);
        moveDoubleConditionallyAfterFloatingPointCompare<64>(cond, thenCase, elseCase, dest);
    }

    void mulDouble(FPRegisterID src, FPRegisterID dest)
    {
        mulDouble(dest, src, dest);
    }

    void mulDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fmul<64>(dest, op1, op2);
    }

    void mulDouble(FAddress src, FPRegisterID dest)
    {
        loadDouble(src, fpTempRegister);
        mulDouble(fpTempRegister, dest);
    }

    void mulFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fmul<32>(dest, op1, op2);
    }

    void multiplyNegDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fnmul<64>(dest, op1, op2);
    }

    void multiplyNegFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fnmul<32>(dest, op1, op2);
    }

    void andDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.vand<64>(dest, op1, op2);
    }

    void andFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        andDouble(op1, op2, dest);
    }

    void orDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.vorr<64>(dest, op1, op2);
    }

    void orFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        orDouble(op1, op2, dest);
    }

    void floatMax(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fmax<32>(dest, op1, op2);
    }

    void floatMin(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fmin<32>(dest, op1, op2);
    }

    void doubleMax(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fmax<64>(dest, op1, op2);
    }

    void doubleMin(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fmin<64>(dest, op1, op2);
    }

    void negateDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fneg<64>(dest, src);
    }

    void negateFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fneg<32>(dest, src);
    }

    void sqrtDouble(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fsqrt<64>(dest, src);
    }

    void sqrtFloat(FPRegisterID src, FPRegisterID dest)
    {
        Assembler.fsqrt<32>(dest, src);
    }

    void storeDouble(FPRegisterID src, FAddress address)
    {
        if (tryStoreWithOffset<64>(src, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.str<64>(src, address.Base, memoryTempRegister);
    }

    void storeDouble(FPRegisterID src, FTrustedImmPtr address)
    {
        moveToCachedReg(address, cachedMemoryTempRegister());
        Assembler.str<64>(src, memoryTempRegister, ARM64Registers::ZR);
    }

    void storeDouble(FPRegisterID src, FBaseIndex address)
    {
        if (address.Scale == TimesOne || address.Scale == TimesEight) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.str<64>(src, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.str<64>(src, address.Base, memoryTempRegister);
    }

    void storeFloat(FPRegisterID src, FAddress address)
    {
        if (tryStoreWithOffset<32>(src, address.Base, address.Offset))
            return;

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.str<32>(src, address.Base, memoryTempRegister);
    }

    void storeFloat(FPRegisterID src, FBaseIndex address)
    {
        if (address.Scale == TimesOne || address.Scale == TimesFour) {
            if (auto baseGPR = tryFoldBaseAndOffsetPart(address)) {
                Assembler.str<32>(src, baseGPR.value(), address.Index, indexExtendType(address), address.Scale);
                return;
            }
        }

        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        Assembler.add<64>(memoryTempRegister, memoryTempRegister, address.Index, indexExtendType(address), address.Scale);
        Assembler.str<32>(src, address.Base, memoryTempRegister);
    }






    void subDouble(FPRegisterID src, FPRegisterID dest)
    {
        subDouble(dest, src, dest);
    }

    void subDouble(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fsub<64>(dest, op1, op2);
    }

    void subDouble(FAddress src, FPRegisterID dest)
    {
        loadDouble(src, fpTempRegister);
        subDouble(fpTempRegister, dest);
    }

    void subFloat(FPRegisterID op1, FPRegisterID op2, FPRegisterID dest)
    {
        Assembler.fsub<32>(dest, op1, op2);
    }

    // Result is undefined if the value is outside of the integer range.
    void truncateDoubleToInt32(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzs<32, 64>(dest, src);
    }

    void truncateDoubleToUint32(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzu<32, 64>(dest, src);
    }

    void truncateDoubleToInt64(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzs<64, 64>(dest, src);
    }

    void truncateDoubleToUint64(FPRegisterID src, RegisterID dest, FPRegisterID, FPRegisterID)
    {
        truncateDoubleToUint64(src, dest);
    }

    void truncateDoubleToUint64(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzu<64, 64>(dest, src);
    }

    void truncateFloatToInt32(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzs<32, 32>(dest, src);
    }

    void truncateFloatToUint32(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzu<32, 32>(dest, src);
    }

    void truncateFloatToInt64(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzs<64, 32>(dest, src);
    }

    void truncateFloatToUint64(FPRegisterID src, RegisterID dest, FPRegisterID, FPRegisterID)
    {
        truncateFloatToUint64(src, dest);
    }

    void truncateFloatToUint64(FPRegisterID src, RegisterID dest)
    {
        Assembler.fcvtzu<64, 32>(dest, src);
    }

    // Stack manipulation operations:
    //
    // The ABI is assumed to provide a stack abstraction to memory,
    // containing machine word sized units of data. Push and pop
    // operations add and remove a single register sized unit of data
    // to or from the stack. These operations are not supported on
    // ARM64. Peek and poke operations read or write values on the
    // stack, without moving the current stack position. Additionally,
    // there are popToRestore and pushToSave operations, which are
    // designed just for quick-and-dirty saving and restoring of
    // temporary values. These operations don't claim to have any
    // ABI compatibility.
    
    void pop(RegisterID)
    {
        checkNoEntry();
    }

    void push(RegisterID)
    {
        checkNoEntry();
    }

    void push(FAddress)
    {
        checkNoEntry();
    }

    void push(FTrustedImm32)
    {
        checkNoEntry();
    }

    void popPair(RegisterID dest1, RegisterID dest2)
    {
        checkSlow(dest1 != dest2); // If it is the same, ldp becomes illegal instruction.
        Assembler.ldp<64>(dest1, dest2, ARM64Registers::SP, PairPostIndex(16));
    }

    void pushPair(RegisterID src1, RegisterID src2)
    {
        Assembler.stp<64>(src1, src2, ARM64Registers::SP, PairPreIndex(-16));
    }

    void popToRestore(RegisterID dest)
    {
        Assembler.ldr<64>(dest, ARM64Registers::SP, PostIndex(16));
    }

    void pushToSave(RegisterID src)
    {
        Assembler.str<64>(src, ARM64Registers::SP, PreIndex(-16));
    }
    
    void pushToSaveImmediateWithoutTouchingRegisters(FTrustedImm32 imm)
    {
        // We can use any non-hardware reserved register here since we restore its value.
        // We pick dataTempRegister arbitrarily. We don't need to invalidate it here since
        // we restore its original value.
        RegisterID reg = dataTempRegister;

        pushPair(reg, reg);
        move(imm, reg);
        store64(reg, FAddress(stackPointerRegister));
        load64(FAddress(stackPointerRegister, 8), reg);
    }

    void pushToSave(FAddress address)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());
        pushToSave(dataTempRegister);
    }

    void pushToSave(FTrustedImm32 imm)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        pushToSave(dataTempRegister);
    }
    
    void popToRestore(FPRegisterID dest)
    {
        loadDouble(FAddress(stackPointerRegister), dest);
        add64(FTrustedImm32(16), stackPointerRegister);
    }
    
    void pushToSave(FPRegisterID src)
    {
        sub64(FTrustedImm32(16), stackPointerRegister);
        storeDouble(src, FAddress(stackPointerRegister));
    }

    static constexpr ptrdiff_t pushToSaveByteOffset() { return 16; }

    // Register move operations:

    void move(RegisterID src, RegisterID dest)
    {
        if (src != dest) {
            if (src == ARM64Registers::ZR && dest != ARM64Registers::SP)
                Assembler.movz<64>(dest, 0);
            else
                Assembler.mov<64>(dest, src);
        }
    }

    void move(FTrustedImm32 imm, RegisterID dest)
    {
        moveInternal<FTrustedImm32, int32_t>(imm, dest);
    }

    void move(FTrustedImmPtr imm, RegisterID dest)
    {
        moveInternal<FTrustedImmPtr, intptr_t>(imm, dest);
    }

    void move(FTrustedImm64 imm, RegisterID dest)
    {
        moveInternal<FTrustedImm64, int64_t>(imm, dest);
    }

    void swap(RegisterID reg1, RegisterID reg2)
    {
        if (reg1 == reg2)
            return;
        move(reg1, getCachedDataTempRegisterIDAndInvalidate());
        move(reg2, reg1);
        move(dataTempRegister, reg2);
    }

    void swapDouble(FPRegisterID reg1, FPRegisterID reg2)
    {
        if (reg1 == reg2)
            return;
        moveDouble(reg1, fpTempRegister);
        moveDouble(reg2, reg1);
        moveDouble(fpTempRegister, reg2);
    }

    void signExtend32To64(FTrustedImm32 imm, RegisterID dest)
    {
        move(FTrustedImm64(imm.Value), dest);
    }

    void signExtend32To64(RegisterID src, RegisterID dest)
    {
        Assembler.sxtw(dest, src);
    }

    void signExtend32ToPtr(FTrustedImm32 imm, RegisterID dest)
    {
        signExtend32To64(imm, dest);
    }

    void signExtend32ToPtr(RegisterID src, RegisterID dest)
    {
        signExtend32To64(src, dest);
    }

    void zeroExtend32ToWord(RegisterID src, RegisterID dest)
    {
        if (src == ARM64Registers::ZR && dest != ARM64Registers::SP)
            Assembler.movz<32>(dest, 0);
        else
            Assembler.mov<32>(dest, src);
    }

    void zeroExtend48ToWord(RegisterID src, RegisterID dest)
    {
        Assembler.ubfx<64>(dest, src, 0, 48);
    }

    void moveConditionally32(ERelationalCondition cond, RegisterID left, RegisterID right, RegisterID src, RegisterID dest)
    {
        Assembler.cmp<32>(left, right);
        Assembler.csel<64>(dest, src, dest, ARM64Condition(cond));
    }

    void moveConditionally32(ERelationalCondition cond, RegisterID left, RegisterID right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.cmp<32>(left, right);
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionally32(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                moveConditionallyTest32(*resultCondition, left, left, thenCase, elseCase, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<32>(left, u12, shift);
            else
                Assembler.cmn<32>(left, u12, shift);
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<32>(left, dataTempRegister);
        }
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionally32(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, FTrustedImm32 thenCase, RegisterID elseCase, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                moveConditionallyTest32(*resultCondition, left, left, thenCase, elseCase, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<32>(left, u12, shift);
            else
                Assembler.cmn<32>(left, u12, shift);
            moveToCachedReg(thenCase, dataMemoryTempRegister());
            Assembler.csel<64>(dest, dataTempRegister, elseCase, ARM64Condition(cond));
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<32>(left, dataTempRegister);
            moveToCachedReg(thenCase, dataMemoryTempRegister());
            Assembler.csel<64>(dest, dataTempRegister, elseCase, ARM64Condition(cond));
        }
    }

    void moveConditionally64(ERelationalCondition cond, RegisterID left, RegisterID right, RegisterID src, RegisterID dest)
    {
        Assembler.cmp<64>(left, right);
        Assembler.csel<64>(dest, src, dest, ARM64Condition(cond));
    }

    void moveConditionally64(ERelationalCondition cond, RegisterID left, RegisterID right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.cmp<64>(left, right);
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionally64(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                moveConditionallyTest64(*resultCondition, left, left, thenCase, elseCase, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            moveToCachedReg(FTrustedImm64(right.Value), dataMemoryTempRegister());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionally64(ERelationalCondition cond, RegisterID left, FTrustedImm64 right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                moveConditionallyTest64(*resultCondition, left, left, thenCase, elseCase, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionallyTest32(EResultCondition cond, RegisterID testReg, RegisterID mask, RegisterID src, RegisterID dest)
    {
        Assembler.tst<32>(testReg, mask);
        Assembler.csel<64>(dest, src, dest, ARM64Condition(cond));
    }

    void moveConditionallyTest32(EResultCondition cond, RegisterID testReg, FTrustedImm32 mask, RegisterID src, RegisterID dest)
    {
        test32(testReg, mask);
        Assembler.csel<64>(dest, src, dest, ARM64Condition(cond));
    }

    void moveConditionallyTest32(EResultCondition cond, RegisterID left, RegisterID right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.tst<32>(left, right);
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionallyTest32(EResultCondition cond, RegisterID left, RegisterID right, FTrustedImm32 thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.tst<32>(left, right);
        moveToCachedReg(thenCase, dataMemoryTempRegister());
        Assembler.csel<64>(dest, dataTempRegister, elseCase, ARM64Condition(cond));
    }

    void moveConditionallyTest32(EResultCondition cond, RegisterID left, FTrustedImm32 right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        test32(left, right);
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveConditionallyTest32(EResultCondition cond, RegisterID left, FTrustedImm32 right, FTrustedImm32 thenCase, RegisterID elseCase, RegisterID dest)
    {
        test32(left, right);
        moveToCachedReg(thenCase, dataMemoryTempRegister());
        Assembler.csel<64>(dest, dataTempRegister, elseCase, ARM64Condition(cond));
    }

    void moveConditionallyTest64(EResultCondition cond, RegisterID testReg, RegisterID mask, RegisterID src, RegisterID dest)
    {
        Assembler.tst<64>(testReg, mask);
        Assembler.csel<64>(dest, src, dest, ARM64Condition(cond));
    }

    void moveConditionallyTest64(EResultCondition cond, RegisterID left, RegisterID right, RegisterID thenCase, RegisterID elseCase, RegisterID dest)
    {
        Assembler.tst<64>(left, right);
        Assembler.csel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionally32(ERelationalCondition cond, RegisterID left, RegisterID right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.cmp<32>(left, right);
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionally32(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                moveDoubleConditionallyTest32(*resultCondition, left, left, thenCase, elseCase, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<32>(left, u12, shift);
            else
                Assembler.cmn<32>(left, u12, shift);
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<32>(left, dataTempRegister);
        }
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionally64(ERelationalCondition cond, RegisterID left, RegisterID right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.cmp<64>(left, right);
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionally64(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                moveDoubleConditionallyTest64(*resultCondition, left, left, thenCase, elseCase, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            moveToCachedReg(FTrustedImm64(right.Value), dataMemoryTempRegister());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionallyTest32(EResultCondition cond, RegisterID left, RegisterID right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.tst<32>(left, right);
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionallyTest32(EResultCondition cond, RegisterID left, FTrustedImm32 right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        test32(left, right);
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    void moveDoubleConditionallyTest64(EResultCondition cond, RegisterID left, RegisterID right, FPRegisterID thenCase, FPRegisterID elseCase, FPRegisterID dest)
    {
        Assembler.tst<64>(left, right);
        Assembler.fcsel<64>(dest, thenCase, elseCase, ARM64Condition(cond));
    }

    // Forwards / external control flow operations:
    //
    // This set of jump and conditional branch operations return a FJump
    // object which may linked at a later point, allow forwards jump,
    // or jumps that will require external linkage (after the code has been
    // relocated).
    //
    // For branches, signed <, >, <= and >= are denoted as l, g, le, and ge
    // respecitvely, for unsigned comparisons the names b, a, be, and ae are
    // used (representing the names 'below' and 'above').
    //
    // Operands to the comparision are provided in the expected order, e.g.
    // jle32(reg1, FTrustedImm32(5)) will branch if the value held in reg1, when
    // treated as a signed 32bit value, is less than or equal to 5.
    //
    // jz and jnz test whether the first operand is equal to zero, and take
    // an optional second operand of a mask under which to perform the test.

    FJump branch32(ERelationalCondition cond, RegisterID left, RegisterID right)
    {
        Assembler.cmp<32>(left, right);
        return FJump(makeBranch(cond));
    }

    FJump branch32(ERelationalCondition cond, RegisterID left, FTrustedImm32 right)
    {
        auto immediate = right.Value;

        if (auto result = attemptToFoldToBitTest32(cond, left, immediate))
            return result.value();

        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond))
                return branchTest32(*resultCondition, left, left);
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<32>(left, u12, shift);
            else
                Assembler.cmn<32>(left, u12, shift);
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<32>(left, dataTempRegister);
        }
        return FJump(makeBranch(cond));
    }

    FJump branch32(ERelationalCondition cond, RegisterID left, FAddress right)
    {
        load32(right, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, left, memoryTempRegister);
    }

    FJump branch32(ERelationalCondition cond, FAddress left, RegisterID right)
    {
        load32(left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right);
    }

    FJump branch32(ERelationalCondition cond, FAddress left, FTrustedImm32 right)
    {
        load32(left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right);
    }

    FJump branch32(ERelationalCondition cond, FBaseIndex left, FTrustedImm32 right)
    {
        load32(left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right);
    }

    FJump branch32(ERelationalCondition cond, FAbsoluteAddress left, RegisterID right)
    {
        load32(left.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        return branch32(cond, dataTempRegister, right);
    }

    FJump branch32(ERelationalCondition cond, FAbsoluteAddress left, FTrustedImm32 right)
    {
        load32(left.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right);
    }

    FJump branch64(ERelationalCondition cond, RegisterID left, RegisterID right)
    {
        if (right == ARM64Registers::SP) {
            if (cond == Equal && left != ARM64Registers::SP) {
                // CMP can only use SP for the left argument, since we are testing for equality, the order
                // does not matter here.
                std::swap(left, right);
            } else {
                move(right, getCachedDataTempRegisterIDAndInvalidate());
                right = dataTempRegister;
            }
        }
        Assembler.cmp<64>(left, right);
        return FJump(makeBranch(cond));
    }

    // Compares left against (right << amount).
    FJump branch64LeftShift(ERelationalCondition cond, RegisterID left, RegisterID right, FTrustedImm32 amount)
    {
        checkSlow(left != ARM64Registers::SP);
        checkSlow(right != ARM64Registers::SP);
        Assembler.cmp<64>(left, right, FTargetARM64Assembler::LSL, amount.Value);
        return FJump(makeBranch(cond));
    }

    FJump branch64(ERelationalCondition cond, RegisterID left, FTrustedImm32 right)
    {
        auto immediate = right.Value;

        if (auto result = attemptToFoldToBitTest64(cond, left, immediate))
            return result.value();

        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond))
                return branchTest64(*resultCondition, left, left);
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            moveToCachedReg(FTrustedImm64(right.Value), dataMemoryTempRegister());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        return FJump(makeBranch(cond));
    }

    FJump branch64(ERelationalCondition cond, RegisterID left, FTrustedImm64 right)
    {
        auto immediate = right.Value;

        if (auto result = attemptToFoldToBitTest64(cond, left, immediate))
            return result.value();

        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond))
                return branchTest64(*resultCondition, left, left);
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        return FJump(makeBranch(cond));
    }

    FJump branch64(ERelationalCondition cond, RegisterID left, FImm64 right)
    {
        return branch64(cond, left, right.AsTrustedImm64());
    }

    FJump branch64(ERelationalCondition cond, RegisterID left, FAddress right)
    {
        load64(right, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch64(cond, left, memoryTempRegister);
    }

    FJump branch64(ERelationalCondition cond, FAbsoluteAddress left, RegisterID right)
    {
        load64(left.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch64(cond, memoryTempRegister, right);
    }

    FJump branch64(ERelationalCondition cond, FAddress left, RegisterID right)
    {
        load64(left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch64(cond, memoryTempRegister, right);
    }

    FJump branch64(ERelationalCondition cond, FAddress left, FTrustedImm64 right)
    {
        load64(left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch64(cond, memoryTempRegister, right);
    }

    FJump branch64(ERelationalCondition cond, FBaseIndex left, RegisterID right)
    {
        load64(left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch64(cond, memoryTempRegister, right);
    }

    FJump branch64(ERelationalCondition cond, FAddress left, FAddress right)
    {
        // load64 clobbers memoryTempRegister, thus we should first use dataTempRegister here.
        load64(left, getCachedDataTempRegisterIDAndInvalidate());
        // And branch64 will use memoryTempRegister to load right to a register.
        return branch64(cond, dataTempRegister, right);
    }

    FJump branchPtr(ERelationalCondition cond, FAddress left, FAddress right)
    {
        return branch64(cond, left, right);
    }

    FJump branchPtr(ERelationalCondition cond, FBaseIndex left, RegisterID right)
    {
        return branch64(cond, left, right);
    }

    FJump branch8(ERelationalCondition cond, FAddress left, FTrustedImm32 right)
    {
        FTrustedImm32 right8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right8);
    }

    FJump branch8(ERelationalCondition cond, FBaseIndex left, FTrustedImm32 right)
    {
        FTrustedImm32 right8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right8);
    }

    FJump branch8(ERelationalCondition cond, FAbsoluteAddress left, FTrustedImm32 right)
    {
        FTrustedImm32 right8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, left.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right8);
    }

    FJump branch16(ERelationalCondition cond, FAddress left, FTrustedImm32 right)
    {
        FTrustedImm32 right16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load16OnCondition(*this, cond, left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right16);
    }

    FJump branch16(ERelationalCondition cond, FBaseIndex left, FTrustedImm32 right)
    {
        FTrustedImm32 right16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load16OnCondition(*this, cond, left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right16);
    }

    FJump branch16(ERelationalCondition cond, FAbsoluteAddress left, FTrustedImm32 right)
    {
        FTrustedImm32 right16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load16OnCondition(*this, cond, left.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right16);
    }

    FJump branchTest32(EResultCondition cond, RegisterID reg, RegisterID mask)
    {
        if (reg == mask && (cond == Zero || cond == NonZero))
            return FJump(makeCompareAndBranch<32>(static_cast<EZeroCondition>(cond), reg));
        Assembler.tst<32>(reg, mask);
        return FJump(makeBranch(cond));
    }

    void test32(RegisterID reg, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        if (mask.Value == -1)
            Assembler.tst<32>(reg, reg);
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create32(mask.Value);

            if (logicalImm.IsValid())
                Assembler.tst<32>(reg, logicalImm);
            else {
                checkSlow(reg != dataTempRegister);
                move(mask, getCachedDataTempRegisterIDAndInvalidate());
                Assembler.tst<32>(reg, dataTempRegister);
            }
        }
    }

    void test32(EResultCondition, RegisterID reg, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        test32(reg, mask);
    }

    FJump branch(EResultCondition cond)
    {
        return FJump(makeBranch(cond));
    }

    FJump branchTest32(EResultCondition cond, RegisterID reg, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        if (mask.Value == -1) {
            if ((cond == Zero) || (cond == NonZero))
                return FJump(makeCompareAndBranch<32>(static_cast<EZeroCondition>(cond), reg));
            Assembler.tst<32>(reg, reg);
        } else if (hasOneBitSet(mask.Value) && ((cond == Zero) || (cond == NonZero)))
            return FJump(makeTestBitAndBranch(reg, getLSBSet(mask.Value), static_cast<EZeroCondition>(cond)));
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create32(mask.Value);
            if (logicalImm.IsValid()) {
                Assembler.tst<32>(reg, logicalImm);
                return FJump(makeBranch(cond));
            }

            checkSlow(reg != dataTempRegister);
            move(mask, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.tst<32>(reg, dataTempRegister);
        }
        return FJump(makeBranch(cond));
    }

    FJump branchTest32(EResultCondition cond, FAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        load32(address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask);
    }

    FJump branchTest32(EResultCondition cond, FBaseIndex address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        load32(address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask);
    }

    FJump branchTest32(EResultCondition cond, FAbsoluteAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        move(FTrustedImmPtr(address.Ptr), getCachedMemoryTempRegisterIDAndInvalidate());
        load32(FAddress(memoryTempRegister), memoryTempRegister);
        return branchTest32(cond, memoryTempRegister, mask);
    }

    FJump branchTest64(EResultCondition cond, RegisterID reg, RegisterID mask)
    {
        if (reg == mask && (cond == Zero || cond == NonZero))
            return FJump(makeCompareAndBranch<64>(static_cast<EZeroCondition>(cond), reg));
        Assembler.tst<64>(reg, mask);
        return FJump(makeBranch(cond));
    }

    FJump branchTest64(EResultCondition cond, RegisterID reg, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        if (mask.Value == -1) {
            if ((cond == Zero) || (cond == NonZero))
                return FJump(makeCompareAndBranch<64>(static_cast<EZeroCondition>(cond), reg));
            Assembler.tst<64>(reg, reg);
        } else if (hasOneBitSet(static_cast<int64_t>(mask.Value)) && ((cond == Zero) || (cond == NonZero)))
            return FJump(makeTestBitAndBranch(reg, getLSBSet(mask.Value), static_cast<EZeroCondition>(cond)));
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create64(mask.Value);

            if (logicalImm.IsValid()) {
                Assembler.tst<64>(reg, logicalImm);
                return FJump(makeBranch(cond));
            }

            checkSlow(reg != dataTempRegister);
            signExtend32ToPtr(mask, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.tst<64>(reg, dataTempRegister);
        }
        return FJump(makeBranch(cond));
    }

    FJump branchTest64(EResultCondition cond, RegisterID reg, FTrustedImm64 mask)
    {
        if (mask.Value == -1) {
            if ((cond == Zero) || (cond == NonZero))
                return FJump(makeCompareAndBranch<64>(static_cast<EZeroCondition>(cond), reg));
            Assembler.tst<64>(reg, reg);
        } else if (hasOneBitSet(mask.Value) && ((cond == Zero) || (cond == NonZero)))
            return FJump(makeTestBitAndBranch(reg, getLSBSet(mask.Value), static_cast<EZeroCondition>(cond)));
        else {
            LogicalImmediate logicalImm = LogicalImmediate::Create64(mask.Value);

            if (logicalImm.IsValid()) {
                Assembler.tst<64>(reg, logicalImm);
                return FJump(makeBranch(cond));
            }

            checkSlow(reg != dataTempRegister);
            move(mask, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.tst<64>(reg, dataTempRegister);
        }
        return FJump(makeBranch(cond));
    }

    FJump branchTest64(EResultCondition cond, FAddress address, RegisterID mask)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());
        return branchTest64(cond, dataTempRegister, mask);
    }

    FJump branchTest64(EResultCondition cond, FAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        load64(address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest64(cond, memoryTempRegister, mask);
    }

    FJump branchTest64(EResultCondition cond, FBaseIndex address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        load64(address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest64(cond, memoryTempRegister, mask);
    }

    FJump branchTest64(EResultCondition cond, FAbsoluteAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        load64(address.Ptr, memoryTempRegister);
        return branchTest64(cond, memoryTempRegister, mask);
    }

    FJump branchTest8(EResultCondition cond, FAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask8);
    }

    FJump branchTest8(EResultCondition cond, FAbsoluteAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, address.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask8);
    }

    FJump branchTest8(EResultCondition cond, FExtendedAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, mask);
        move(FTrustedImmPtr(reinterpret_cast<void*>(address.Offset)), getCachedMemoryTempRegisterIDAndInvalidate());

        if (MacroAssemblerHelpers::isUnsigned<FMacroAssemblerARM64>(cond))
            Assembler.ldrb(memoryTempRegister, memoryTempRegister, address.Base);
        else
            Assembler.ldrsb<32>(memoryTempRegister, memoryTempRegister, address.Base);

        return branchTest32(cond, memoryTempRegister, mask8);
    }

    FJump branchTest8(EResultCondition cond, FBaseIndex address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask8);
    }

    FJump branchTest16(EResultCondition cond, FAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load16OnCondition(*this, cond, address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask16);
    }

    FJump branchTest16(EResultCondition cond, FAbsoluteAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load16OnCondition(*this, cond, address.Ptr, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask16);
    }

    FJump branchTest16(EResultCondition cond, FExtendedAddress address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, mask);
        move(FTrustedImmPtr(reinterpret_cast<void*>(address.Offset)), getCachedMemoryTempRegisterIDAndInvalidate());

        if (MacroAssemblerHelpers::isUnsigned<FMacroAssemblerARM64>(cond))
            Assembler.ldrh(memoryTempRegister, memoryTempRegister, address.Base, FTargetARM64Assembler::UXTX, 1);
        else
            Assembler.ldrsh<32>(memoryTempRegister, memoryTempRegister, address.Base, FTargetARM64Assembler::UXTX, 1);

        return branchTest32(cond, memoryTempRegister, mask16);
    }

    FJump branchTest16(EResultCondition cond, FBaseIndex address, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        FTrustedImm32 mask16 = MacroAssemblerHelpers::mask16OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load16OnCondition(*this, cond, address, getCachedMemoryTempRegisterIDAndInvalidate());
        return branchTest32(cond, memoryTempRegister, mask16);
    }

    FJump branch32WithUnalignedHalfWords(ERelationalCondition cond, FBaseIndex left, FTrustedImm32 right)
    {
        return branch32(cond, left, right);
    }

    FJump branch32WithMemory16(ERelationalCondition cond, FAddress left, RegisterID right)
    {
        MacroAssemblerHelpers::load16OnCondition(*this, cond, left, getCachedMemoryTempRegisterIDAndInvalidate());
        return branch32(cond, memoryTempRegister, right);
    }

    // Arithmetic control flow operations:
    //
    // This set of conditional branch operations branch based
    // on the result of an arithmetic operation. The operation
    // is performed as normal, storing the result.
    //
    // * jz operations branch if the result is zero.
    // * jo operations branch if the (signed) arithmetic
    //   operation caused an overflow to occur.
    
    FJump branchAdd32(EResultCondition cond, RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.add<32, S>(dest, op1, op2);
        return FJump(makeBranch(cond));
    }

    FJump branchAdd32(EResultCondition cond, RegisterID op1, FTrustedImm32 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32, S>(dest, op1, u12, shift);
            else
                Assembler.sub<32, S>(dest, op1, u12, shift);
            return FJump(makeBranch(cond));
        }
        signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
        return branchAdd32(cond, op1, dataTempRegister, dest);
    }

    FJump branchAdd32(EResultCondition cond, FAddress src, RegisterID dest)
    {
        load32(src, getCachedDataTempRegisterIDAndInvalidate());
        return branchAdd32(cond, dest, dataTempRegister, dest);
    }

    FJump branchAdd32(EResultCondition cond, RegisterID src, RegisterID dest)
    {
        return branchAdd32(cond, dest, src, dest);
    }

    FJump branchAdd32(EResultCondition cond, FTrustedImm32 imm, RegisterID dest)
    {
        return branchAdd32(cond, dest, imm, dest);
    }

    FJump branchAdd32(EResultCondition cond, FTrustedImm32 imm, FAbsoluteAddress address)
    {
        load32(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32, S>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.sub<32, S>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            move(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.add<32, S>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store32(dataTempRegister, address.Ptr);
        return FJump(makeBranch(cond));
    }

    FJump branchAdd32(EResultCondition cond, FTrustedImm32 imm, FAddress address)
    {
        load32(address, getCachedDataTempRegisterIDAndInvalidate());

        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<32, S>(dataTempRegister, dataTempRegister, u12, shift);
            else
                Assembler.sub<32, S>(dataTempRegister, dataTempRegister, u12, shift);
        } else {
            move(imm, getCachedMemoryTempRegisterIDAndInvalidate());
            Assembler.add<32, S>(dataTempRegister, dataTempRegister, memoryTempRegister);
        }
        store32(dataTempRegister, address);
        return FJump(makeBranch(cond));
    }

    FJump branchAdd64(EResultCondition cond, RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.add<64, S>(dest, op1, op2);
        return FJump(makeBranch(cond));
    }

    FJump branchAdd64(EResultCondition cond, RegisterID op1, FTrustedImm32 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64, S>(dest, op1, u12, shift);
            else
                Assembler.sub<64, S>(dest, op1, u12, shift);
            return FJump(makeBranch(cond));
        }

        signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
        return branchAdd64(cond, op1, dataTempRegister, dest);
    }

    FJump branchAdd64(EResultCondition cond, RegisterID src, RegisterID dest)
    {
        return branchAdd64(cond, dest, src, dest);
    }

    FJump branchAdd64(EResultCondition cond, FTrustedImm32 imm, RegisterID dest)
    {
        return branchAdd64(cond, dest, imm, dest);
    }

    FJump branchAdd64(ERelationalCondition cond, FTrustedImm32 imm, RegisterID dest)
    {
        // This is not supporting -imm.Value UInt12. Thus we are not listing BranchAdd64 RelCond, Imm, Tmp in AirOpcode.opcodes.
        checkSlow(IsUInt12(imm.Value));
        Assembler.add<64, S>(dest, dest, UInt12(imm.Value));
        return FJump(makeBranch(cond));
    }

    FJump branchMul32(EResultCondition cond, RegisterID src1, RegisterID src2, RegisterID dest)
    {
        checkSlow(cond != Signed);

        if (cond != Overflow) {
            Assembler.mul<32>(dest, src1, src2);
            return branchTest32(cond, dest);
        }

        // This is a signed multiple of two 32-bit values, producing a 64-bit result.
        Assembler.smull(dest, src1, src2);
        Assembler.cmp<64>(dest, dest, FTargetARM64Assembler::SXTW, 0);
        zeroExtend32ToWord(dest, dest);
        return FJump(makeBranch(NotEqual));
    }

    FJump branchMul32(EResultCondition cond, RegisterID src, RegisterID dest)
    {
        return branchMul32(cond, dest, src, dest);
    }

    FJump branchMul32(EResultCondition cond, RegisterID src, FTrustedImm32 imm, RegisterID dest)
    {
        move(imm, getCachedDataTempRegisterIDAndInvalidate());
        return branchMul32(cond, dataTempRegister, src, dest);
    }

    FJump branchMul64(EResultCondition cond, RegisterID src1, RegisterID src2, RegisterID scratch1, RegisterID dest)
    {
        checkSlow(cond != Signed);
        checkSlow(src1 != scratch1);
        checkSlow(src2 != scratch1);

        // mul<64> does a signed multiple of two 64-bit values, producing a 64-bit result.
        if (cond != Overflow) {
            Assembler.mul<64>(dest, src1, src2);
            return branchTest64(cond, dest);
        }

        // Compute bits 127..64 of the result into scratch1.
        Assembler.smulh(scratch1, src1, src2);
        // dest may equal src1 or src2. So, we should always compute dest after we've
        // computed the smulh result in scratch1 so as not to corrupt src1 and src2.
        Assembler.mul<64>(dest, src1, src2);

        // Splat bit 63 of the result to bits 63..0 of scratch1.
        Assembler.cmp<64>(scratch1, dest, FTargetARM64Assembler::ASR, 63);
        // Check that bits 31..63 of the original result were all equal.
        return FJump(makeBranch(NotEqual));
    }

    FJump branchMul64(EResultCondition cond, RegisterID src1, RegisterID src2, RegisterID dest)
    {
        return branchMul64(cond, src1, src2, getCachedDataTempRegisterIDAndInvalidate(), dest);
    }

    FJump branchNeg32(EResultCondition cond, RegisterID dest)
    {
        Assembler.neg<32, S>(dest, dest);
        return FJump(makeBranchAfterSubtract(cond));
    }

    FJump branchNeg64(EResultCondition cond, RegisterID srcDest)
    {
        Assembler.neg<64, S>(srcDest, srcDest);
        return FJump(makeBranchAfterSubtract(cond));
    }

    FJump branchSub32(EResultCondition cond, RegisterID dest)
    {
        Assembler.neg<32, S>(dest, dest);
        return FJump(makeBranchAfterSubtract(cond));
    }

    FJump branchSub32(EResultCondition cond, RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.sub<32, S>(dest, op1, op2);
        return FJump(makeBranchAfterSubtract(cond));
    }

    FJump branchSub32(EResultCondition cond, RegisterID op1, FTrustedImm32 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<32, S>(dest, op1, u12, shift);
            else
                Assembler.add<32, S>(dest, op1, u12, shift);
            return FJump(makeBranchAfterSubtract(cond));
        }

        signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
        return branchSub32(cond, op1, dataTempRegister, dest);
    }

    FJump branchSub32(EResultCondition cond, RegisterID src, RegisterID dest)
    {
        return branchSub32(cond, dest, src, dest);
    }

    FJump branchSub32(EResultCondition cond, FTrustedImm32 imm, RegisterID dest)
    {
        return branchSub32(cond, dest, imm, dest);
    }

    FJump branchSub64(EResultCondition cond, RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.sub<64, S>(dest, op1, op2);
        return FJump(makeBranchAfterSubtract(cond));
    }

    FJump branchSub64(EResultCondition cond, RegisterID op1, FTrustedImm32 imm, RegisterID dest)
    {
        auto immediate = imm.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.sub<64, S>(dest, op1, u12, shift);
            else
                Assembler.add<64, S>(dest, op1, u12, shift);
            return FJump(makeBranchAfterSubtract(cond));
        }

        signExtend32ToPtr(imm, getCachedDataTempRegisterIDAndInvalidate());
        return branchSub64(cond, op1, dataTempRegister, dest);
    }

    FJump branchSub64(EResultCondition cond, RegisterID src, RegisterID dest)
    {
        return branchSub64(cond, dest, src, dest);
    }

    FJump branchSub64(EResultCondition cond, FTrustedImm32 imm, RegisterID dest)
    {
        return branchSub64(cond, dest, imm, dest);
    }

    FJump branchSub64(ERelationalCondition cond, FTrustedImm32 imm, RegisterID dest)
    {
        // This is not supporting -imm.Value UInt12. Thus we are not listing BranchSub64 RelCond, Imm, Tmp in AirOpcode.opcodes.
        checkSlow(IsUInt12(imm.Value));
        Assembler.sub<64, S>(dest, dest, UInt12(imm.Value));
        return FJump(makeBranch(cond));
    }

    // Jumps, calls, returns

    // duplicate MacroAssembler's loadPtr for loading call targets.
    template<typename... Args>
    FORCEINLINE void loadPtr(Args... args)
    {
        load64(args...);
    }

    FORCEINLINE FCall call()
    {
        FDataLabelPtr label = moveWithPatch(FTrustedImmPtr(nullptr), getCachedDataTempRegisterIDAndInvalidate());
        InvalidateAllTempRegisters();
        Assembler.blr(dataTempRegister);
        FCall result = FCall(Assembler.label(), FCall::Linkable);
        checkSlow(DifferenceBetween(result, label) == REPATCH_OFFSET_CALL_TO_POINTER);
        return result;
    }

    FORCEINLINE FCall call(RegisterID target)
    {
        InvalidateAllTempRegisters();
        Assembler.blr(target);
        return FCall(Assembler.label(), FCall::None);
    }

    FORCEINLINE FCall call(FAddress address)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());
        return call(dataTempRegister);
    }

        FORCEINLINE void callOperation(const FCodePtr operation)
    {
        auto tmp = getCachedDataTempRegisterIDAndInvalidate();
        move(FTrustedImmPtr(operation.Get()), tmp);
        call(tmp);
    }

    FORCEINLINE FJump jump()
    {
        FAssemblerLabel label = Assembler.label();
        Assembler.b();
        return FJump(label, m_makeJumpPatchable ? FTargetARM64Assembler::JumpNoConditionFixedSize : FTargetARM64Assembler::JumpNoCondition);
    }

    void farJump(RegisterID target)
    {
        Assembler.br(target);
    }

    void farJump(FTrustedImmPtr target)
    {
        move(target, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.br(dataTempRegister);
    }

    void farJump(FAddress address)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.br(dataTempRegister);
    }

    void farJump(FBaseIndex address)
    {
        load64(address, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.br(dataTempRegister);
    }

    void farJump(FAbsoluteAddress address)
    {
        load64(address.Ptr, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.br(dataTempRegister);
    }

    FORCEINLINE FCall nearCall()
    {
        InvalidateAllTempRegisters();
        Assembler.bl();
        return FCall(Assembler.labelIgnoringWatchpoints(), FCall::LinkableNear);
    }

    FORCEINLINE FCall nearTailCall()
    {
        FAssemblerLabel label = Assembler.label();
        Assembler.b();
        return FCall(label, FCall::LinkableNearTail);
    }

    FORCEINLINE FCall threadSafePatchableNearCall()
    {
        InvalidateAllTempRegisters();
        PadBeforePatch();
        Assembler.bl();
        return FCall(Assembler.labelIgnoringWatchpoints(), FCall::LinkableNear);
    }

    FORCEINLINE FCall threadSafePatchableNearTailCall()
    {
        FAssemblerLabel label = Assembler.label();
        Assembler.b();
        return FCall(label, FCall::LinkableNearTail);
    }

    FORCEINLINE void ret()
    {
        Assembler.ret();
    }

    // Comparisons operations

    void compare32(ERelationalCondition cond, RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.cmp<32>(left, right);
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void compare32(ERelationalCondition cond, FAddress left, RegisterID right, RegisterID dest)
    {
        load32(left, getCachedDataTempRegisterIDAndInvalidate());
        Assembler.cmp<32>(dataTempRegister, right);
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void compare32(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                test32(*resultCondition, left, left, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<32>(left, u12, shift);
            else
                Assembler.cmn<32>(left, u12, shift);
        } else {
            move(right, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.cmp<32>(left, dataTempRegister);
        }
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void compare64(ERelationalCondition cond, RegisterID left, RegisterID right, RegisterID dest)
    {
        Assembler.cmp<64>(left, right);
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }
    
    void compare64(ERelationalCondition cond, RegisterID left, FTrustedImm32 right, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                test64(*resultCondition, left, left, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            signExtend32ToPtr(right, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void compare64(ERelationalCondition cond, RegisterID left, FTrustedImm64 right, RegisterID dest)
    {
        auto immediate = right.Value;
        if (!immediate) {
            if (auto resultCondition = commuteCompareToZeroIntoTest(cond)) {
                test64(*resultCondition, left, left, dest);
                return;
            }
        }

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            move(right, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.cmp<64>(left, dataTempRegister);
        }
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void compare8(ERelationalCondition cond, FAddress left, FTrustedImm32 right, RegisterID dest)
    {
        FTrustedImm32 right8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, right);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, left, getCachedMemoryTempRegisterIDAndInvalidate());
        move(right8, getCachedDataTempRegisterIDAndInvalidate());
        compare32(cond, memoryTempRegister, dataTempRegister, dest);
    }

    // ARM64 compare instructions that only set flags (for use with ccmp chains)
    // These emit cmp/fcmp instructions that set NZCV flags without storing result
    void compareOnFlags32(RegisterID left, RegisterID right)
    {
        Assembler.cmp<32>(left, right);
    }

    void compareOnFlags32(RegisterID left, FTrustedImm32 right)
    {
        auto immediate = right.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<32>(left, u12, shift);
            else
                Assembler.cmn<32>(left, u12, shift);
        } else {
            moveToCachedReg(right, dataMemoryTempRegister());
            Assembler.cmp<32>(left, dataTempRegister);
        }
    }

    void compareOnFlags64(RegisterID left, RegisterID right)
    {
        Assembler.cmp<64>(left, right);
    }

    void compareOnFlags64(RegisterID left, FTrustedImm32 right)
    {
        auto immediate = right.Value;
        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.cmp<64>(left, u12, shift);
            else
                Assembler.cmn<64>(left, u12, shift);
        } else {
            moveToCachedReg(FTrustedImm64(static_cast<int64_t>(right.Value)), dataMemoryTempRegister());
            Assembler.cmp<64>(left, dataTempRegister);
        }
    }

    void compareOnFlagsFloat(FPRegisterID left, FPRegisterID right)
    {
        Assembler.fcmp<32>(left, right);
    }

    void compareOnFlagsDouble(FPRegisterID left, FPRegisterID right)
    {
        Assembler.fcmp<64>(left, right);
    }

    // ARM64 conditional compare (ccmp) instructions
    // These conditionally update flags based on a condition
    void compareConditionallyOnFlags32(RegisterID left, RegisterID right, FTrustedImm32 nzcv, ERelationalCondition cond)
    {
        Assembler.ccmp<32>(left, right, nzcv.Value, ARM64Condition(cond));
    }

    void compareConditionallyOnFlags32(RegisterID left, FTrustedImm32 right, FTrustedImm32 nzcv, ERelationalCondition cond)
    {
        // ccmp supports 5-bit immediates (0-31), ccmn supports negative immediates (-31 to -1)
        if (-31 <= right.Value && right.Value <= 31) {
            if (right.Value < 0)
                Assembler.ccmn<32>(left, UInt5(-right.Value), nzcv.Value, ARM64Condition(cond));
            else
                Assembler.ccmp<32>(left, UInt5(right.Value), nzcv.Value, ARM64Condition(cond));
            return;
        }

        moveToCachedReg(right, dataMemoryTempRegister());
        compareConditionallyOnFlags32(left, dataTempRegister, nzcv, cond);
    }

    void compareConditionallyOnFlags64(RegisterID left, RegisterID right, FTrustedImm32 nzcv, ERelationalCondition cond)
    {
        Assembler.ccmp<64>(left, right, nzcv.Value, ARM64Condition(cond));
    }

    void compareConditionallyOnFlags64(RegisterID left, FTrustedImm32 right, FTrustedImm32 nzcv, ERelationalCondition cond)
    {
        // ccmp supports 5-bit immediates (0-31), ccmn supports negative immediates (-31 to -1)
        if (-31 <= right.Value && right.Value <= 31) {
            if (right.Value < 0)
                Assembler.ccmn<64>(left, UInt5(-right.Value), nzcv.Value, ARM64Condition(cond));
            else
                Assembler.ccmp<64>(left, UInt5(right.Value), nzcv.Value, ARM64Condition(cond));
            return;
        }
        moveToCachedReg(FTrustedImm64(static_cast<int64_t>(right.Value)), dataMemoryTempRegister());
        compareConditionallyOnFlags64(left, dataTempRegister, nzcv, cond);
    }

    void compareConditionallyOnFlagsFloat(FPRegisterID left, FPRegisterID right, FTrustedImm32 nzcv, ERelationalCondition cond)
    {
        Assembler.fccmp<32>(left, right, nzcv.Value, ARM64Condition(cond));
    }

    void compareConditionallyOnFlagsDouble(FPRegisterID left, FPRegisterID right, FTrustedImm32 nzcv, ERelationalCondition cond)
    {
        Assembler.fccmp<64>(left, right, nzcv.Value, ARM64Condition(cond));
    }

    // Branch on already-set condition flags (for use after ccmp)
    // This emits a conditional branch without any comparison instruction.
    // The flags must have been set by a previous instruction (e.g., ccmp).
    FJump branchOnFlags(ERelationalCondition cond)
    {
        return FJump(makeBranch(cond));
    }

    void setOnFlags(ERelationalCondition cond, RegisterID dest)
    {
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void test32(EResultCondition cond, RegisterID src, RegisterID mask, RegisterID dest)
    {
        Assembler.tst<32>(src, mask);
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void test32(EResultCondition cond, RegisterID src, FTrustedImm32 mask, RegisterID dest)
    {
        test32(src, mask);
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void addOneConditionally32(EResultCondition cond, RegisterID src, RegisterID dest)
    {
        Assembler.cinc<32>(dest, src, ARM64Condition(cond));
    }

    void test32(EResultCondition cond, FAddress address, FTrustedImm32 mask, RegisterID dest)
    {
        load32(address, getCachedMemoryTempRegisterIDAndInvalidate());
        test32(cond, memoryTempRegister, mask, dest);
    }

    void test8(EResultCondition cond, FAddress address, FTrustedImm32 mask, RegisterID dest)
    {
        FTrustedImm32 mask8 = MacroAssemblerHelpers::mask8OnCondition(*this, cond, mask);
        MacroAssemblerHelpers::load8OnCondition(*this, cond, address, getCachedMemoryTempRegisterIDAndInvalidate());
        test32(cond, memoryTempRegister, mask8, dest);
    }

    void test64(EResultCondition cond, RegisterID op1, RegisterID op2, RegisterID dest)
    {
        Assembler.tst<64>(op1, op2);
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void test64(EResultCondition cond, RegisterID src, FTrustedImm32 mask, RegisterID dest)
    {
        if (mask.Value == -1)
            Assembler.tst<64>(src, src);
        else {
            checkSlow(src != dataTempRegister);
            signExtend32ToPtr(mask, getCachedDataTempRegisterIDAndInvalidate());
            Assembler.tst<64>(src, dataTempRegister);
        }
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }

    void setCarry(RegisterID dest)
    {
        Assembler.cset<32>(dest, FTargetARM64Assembler::ConditionCS);
    }

    // Patchable operations

    FORCEINLINE FDataLabel32 moveWithPatch(FTrustedImm32 imm, RegisterID dest)
    {
        FDataLabel32 label(this);
        moveWithFixedWidth(imm, dest);
        return label;
    }

    FORCEINLINE FDataLabelPtr moveWithPatch(FTrustedImmPtr imm, RegisterID dest)
    {
        FDataLabelPtr label(this);
        moveWithFixedWidth(imm, dest);
        return label;
    }

    FORCEINLINE FJump branchPtrWithPatch(ERelationalCondition cond, RegisterID left, FDataLabelPtr& dataLabel, FTrustedImmPtr initialRightValue = FTrustedImmPtr(nullptr))
    {
        dataLabel = FDataLabelPtr(this);
        moveWithPatch(initialRightValue, getCachedDataTempRegisterIDAndInvalidate());
        return branch64(cond, left, dataTempRegister);
    }

    FORCEINLINE FJump branchPtrWithPatch(ERelationalCondition cond, FAddress left, FDataLabelPtr& dataLabel, FTrustedImmPtr initialRightValue = FTrustedImmPtr(nullptr))
    {
        dataLabel = FDataLabelPtr(this);
        moveWithPatch(initialRightValue, getCachedDataTempRegisterIDAndInvalidate());
        return branch64(cond, left, dataTempRegister);
    }

    FORCEINLINE FJump branch32WithPatch(ERelationalCondition cond, FAddress left, FDataLabel32& dataLabel, FTrustedImm32 initialRightValue = FTrustedImm32(0))
    {
        dataLabel = FDataLabel32(this);
        moveWithPatch(initialRightValue, getCachedDataTempRegisterIDAndInvalidate());
        return branch32(cond, left, dataTempRegister);
    }

    FPatchableJump patchableBranchPtr(ERelationalCondition cond, FAddress left, FTrustedImmPtr right)
    {
        m_makeJumpPatchable = true;
        FJump result = branch64(cond, left, FTrustedImm64(right));
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch8(ERelationalCondition cond, FAddress left, FTrustedImm32 imm)
    {
        m_makeJumpPatchable = true;
        FJump result = branch8(cond, left, imm);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch16(ERelationalCondition cond, FAddress left, FTrustedImm32 imm)
    {
        m_makeJumpPatchable = true;
        FJump result = branch16(cond, left, imm);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranchTest32(EResultCondition cond, RegisterID reg, FTrustedImm32 mask = FTrustedImm32(-1))
    {
        m_makeJumpPatchable = true;
        FJump result = branchTest32(cond, reg, mask);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch32(ERelationalCondition cond, RegisterID reg, FTrustedImm32 imm)
    {
        m_makeJumpPatchable = true;
        FJump result = branch32(cond, reg, imm);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch32(ERelationalCondition cond, FAddress left, FTrustedImm32 imm)
    {
        m_makeJumpPatchable = true;
        FJump result = branch32(cond, left, imm);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch64(ERelationalCondition cond, RegisterID reg, FTrustedImm64 imm)
    {
        m_makeJumpPatchable = true;
        FJump result = branch64(cond, reg, imm);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch64(ERelationalCondition cond, RegisterID left, RegisterID right)
    {
        m_makeJumpPatchable = true;
        FJump result = branch64(cond, left, right);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranchPtrWithPatch(ERelationalCondition cond, FAddress left, FDataLabelPtr& dataLabel, FTrustedImmPtr initialRightValue = FTrustedImmPtr(nullptr))
    {
        m_makeJumpPatchable = true;
        FJump result = branchPtrWithPatch(cond, left, dataLabel, initialRightValue);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableBranch32WithPatch(ERelationalCondition cond, FAddress left, FDataLabel32& dataLabel, FTrustedImm32 initialRightValue = FTrustedImm32(0))
    {
        m_makeJumpPatchable = true;
        FJump result = branch32WithPatch(cond, left, dataLabel, initialRightValue);
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FPatchableJump patchableJump()
    {
        m_makeJumpPatchable = true;
        FJump result = jump();
        m_makeJumpPatchable = false;
        return FPatchableJump(result);
    }

    FORCEINLINE FDataLabelPtr storePtrWithPatch(FTrustedImmPtr initialValue, FAddress address)
    {
        FDataLabelPtr label(this);
        moveWithFixedWidth(initialValue, getCachedDataTempRegisterIDAndInvalidate());
        store64(dataTempRegister, address);
        return label;
    }

    FORCEINLINE FDataLabelPtr storePtrWithPatch(FAddress address)
    {
        return storePtrWithPatch(FTrustedImmPtr(nullptr), address);
    }

    static void reemitInitialMoveWithPatch(void* address, void* value)
    {
        FTargetARM64Assembler::setPointer<JitMemcpyRepatchFlush>(static_cast<int*>(address), value, dataTempRegister);
    }

    // Miscellaneous operations:

    void breakpoint(uint16_t imm = 0xc471)
    {
        Assembler.brk(imm);
    }

    static bool isBreakpoint(void* address) { return FTargetARM64Assembler::isBrk(address); }

    void nop()
    {
        Assembler.nop();
    }
    
    // We take memoryFence to mean acqrel. This has acqrel semantics on ARM64.
    void memoryFence()
    {
        Assembler.dmbISH();
    }

    // We take this to mean that it prevents motion of normal stores. That's a store fence on ARM64 (hence the "ST").
    void storeFence()
    {
        Assembler.dmbISHST();
    }

    // We take this to mean that it prevents motion of normal loads. Ideally we'd have expressed this
    // using dependencies or half fences, but there are cases where this is as good as it gets. The only
    // way to get a standalone load fence instruction on ARM is to use the ISH fence, which is just like
    // the memoryFence().
    void loadFence()
    {
        Assembler.dmbISH();
    }

    void loadAcq8SignedExtendTo32(FAddress address, RegisterID dest)
    {
        loadAcq8(address, dest);
        signExtend8To32(dest, dest);
    }

    void loadAcq8SignedExtendTo64(FAddress address, RegisterID dest)
    {
        loadAcq8(address, dest);
        signExtend8To64(dest, dest);
    }

    void loadAcq8(FAddress address, RegisterID dest)
    {
        Assembler.ldar<8>(dest, extractSimpleAddress(address));
    }
    
    void storeRel8(RegisterID src, FAddress address)
    {
        Assembler.stlr<8>(src, extractSimpleAddress(address));
    }

    void loadAcq16SignedExtendTo32(FAddress address, RegisterID dest)
    {
        loadAcq16(address, dest);
        signExtend16To32(dest, dest);
    }

    void loadAcq16SignedExtendTo64(FAddress address, RegisterID dest)
    {
        loadAcq16(address, dest);
        signExtend16To64(dest, dest);
    }

    void loadAcq16(FAddress address, RegisterID dest)
    {
        Assembler.ldar<16>(dest, extractSimpleAddress(address));
    }
    
    void storeRel16(RegisterID src, FAddress address)
    {
        Assembler.stlr<16>(src, extractSimpleAddress(address));
    }
    
    void loadAcq32(FAddress address, RegisterID dest)
    {
        Assembler.ldar<32>(dest, extractSimpleAddress(address));
    }

    void loadAcq32SignedExtendTo64(FAddress address, RegisterID dest)
    {
        loadAcq32(address, dest);
        signExtend32To64(dest, dest);
    }

    void loadAcq64(FAddress address, RegisterID dest)
    {
        Assembler.ldar<64>(dest, extractSimpleAddress(address));
    }

    void loadAcq32(FBaseIndex address, RegisterID dest)
    {
        Assembler.ldar<32>(dest, extractSimpleAddress(address));
    }

    void loadAcq64(FBaseIndex address, RegisterID dest)
    {
        Assembler.ldar<64>(dest, extractSimpleAddress(address));
    }

    void storeRel32(RegisterID dest, FAddress address)
    {
        Assembler.stlr<32>(dest, extractSimpleAddress(address));
    }
    
    void storeRel64(RegisterID dest, FAddress address)
    {
        Assembler.stlr<64>(dest, extractSimpleAddress(address));
    }
    
    void loadLink8(FAddress address, RegisterID dest)
    {
        Assembler.ldxr<8>(dest, extractSimpleAddress(address));
    }
    
    void loadLinkAcq8(FAddress address, RegisterID dest)
    {
        Assembler.ldaxr<8>(dest, extractSimpleAddress(address));
    }
    
    void storeCond8(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stxr<8>(result, src, extractSimpleAddress(address));
    }
    
    void storeCondRel8(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stlxr<8>(result, src, extractSimpleAddress(address));
    }
    
    void loadLink16(FAddress address, RegisterID dest)
    {
        Assembler.ldxr<16>(dest, extractSimpleAddress(address));
    }
    
    void loadLinkAcq16(FAddress address, RegisterID dest)
    {
        Assembler.ldaxr<16>(dest, extractSimpleAddress(address));
    }
    
    void storeCond16(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stxr<16>(result, src, extractSimpleAddress(address));
    }
    
    void storeCondRel16(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stlxr<16>(result, src, extractSimpleAddress(address));
    }
    
    void loadLink32(FAddress address, RegisterID dest)
    {
        Assembler.ldxr<32>(dest, extractSimpleAddress(address));
    }
    
    void loadLinkAcq32(FAddress address, RegisterID dest)
    {
        Assembler.ldaxr<32>(dest, extractSimpleAddress(address));
    }
    
    void storeCond32(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stxr<32>(result, src, extractSimpleAddress(address));
    }
    
    void storeCondRel32(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stlxr<32>(result, src, extractSimpleAddress(address));
    }
    
    void loadLink64(FAddress address, RegisterID dest)
    {
        Assembler.ldxr<64>(dest, extractSimpleAddress(address));
    }
    
    void loadLinkAcq64(FAddress address, RegisterID dest)
    {
        Assembler.ldaxr<64>(dest, extractSimpleAddress(address));
    }
    
    void storeCond64(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stxr<64>(result, src, extractSimpleAddress(address));
    }
    
    void storeCondRel64(RegisterID src, FAddress address, RegisterID result)
    {
        Assembler.stlxr<64>(result, src, extractSimpleAddress(address));
    }
    
    template<typename FAddressType>
    void atomicStrongCAS8(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicStrongCAS<8>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicStrongCAS16(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicStrongCAS<16>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicStrongCAS32(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicStrongCAS<32>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicStrongCAS64(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicStrongCAS<64>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicRelaxedStrongCAS8(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicRelaxedStrongCAS<8>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicRelaxedStrongCAS16(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicRelaxedStrongCAS<16>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicRelaxedStrongCAS32(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicRelaxedStrongCAS<32>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    void atomicRelaxedStrongCAS64(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        atomicRelaxedStrongCAS<64>(cond, expectedAndResult, newValue, address, result);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicWeakCAS8(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicWeakCAS<8>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicWeakCAS16(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicWeakCAS<16>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicWeakCAS32(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicWeakCAS<32>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicWeakCAS64(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicWeakCAS<64>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicRelaxedWeakCAS8(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicRelaxedWeakCAS<8>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicRelaxedWeakCAS16(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicRelaxedWeakCAS<16>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicRelaxedWeakCAS32(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicRelaxedWeakCAS<32>(cond, expectedAndClobbered, newValue, address);
    }
    
    template<typename FAddressType>
    FJumpList branchAtomicRelaxedWeakCAS64(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        return branchAtomicRelaxedWeakCAS<64>(cond, expectedAndClobbered, newValue, address);
    }

    void atomicXchgAdd8(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldaddal<8>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgAdd16(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldaddal<16>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgAdd32(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldaddal<32>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgAdd64(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldaddal<64>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgXor8(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldeoral<8>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgXor16(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldeoral<16>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgXor32(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldeoral<32>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgXor64(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldeoral<64>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgOr8(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldsetal<8>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgOr16(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldsetal<16>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgOr32(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldsetal<32>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgOr64(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldsetal<64>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgClear8(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldclral<8>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgClear16(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldclral<16>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgClear32(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldclral<32>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchgClear64(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.ldclral<64>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchg8(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.swpal<8>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchg16(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.swpal<16>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchg32(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.swpal<32>(src, dest, extractSimpleAddress(address));
    }

    void atomicXchg64(RegisterID src, FAddress address, RegisterID dest)
    {
        checkSlow(supportsLSE());
        Assembler.swpal<64>(src, dest, extractSimpleAddress(address));
    }

    void atomicStrongCAS8(RegisterID expectedAndResult, RegisterID newValue, FAddress address)
    {
        checkSlow(supportsLSE());
        Assembler.casal<8>(expectedAndResult, newValue, extractSimpleAddress(address));
    }

    void atomicStrongCAS16(RegisterID expectedAndResult, RegisterID newValue, FAddress address)
    {
        checkSlow(supportsLSE());
        Assembler.casal<16>(expectedAndResult, newValue, extractSimpleAddress(address));
    }

    void atomicStrongCAS32(RegisterID expectedAndResult, RegisterID newValue, FAddress address)
    {
        checkSlow(supportsLSE());
        Assembler.casal<32>(expectedAndResult, newValue, extractSimpleAddress(address));
    }

    void atomicStrongCAS64(RegisterID expectedAndResult, RegisterID newValue, FAddress address)
    {
        checkSlow(supportsLSE());
        Assembler.casal<64>(expectedAndResult, newValue, extractSimpleAddress(address));
    }
    
    void depend32(RegisterID src, RegisterID dest)
    {
        Assembler.eor<32>(dest, src, src);
    }
    
    void depend64(RegisterID src, RegisterID dest)
    {
        Assembler.eor<64>(dest, src, src);
    }

    FORCEINLINE static bool supportsFloat16()
    {
        collectCPUFeatures();
        return s_float16CheckState == ECPUIDCheckState::Set;
    }

    FORCEINLINE static bool supportsDotProd()
    {
        collectCPUFeatures();
        return s_dotProdCheckState == ECPUIDCheckState::Set;
    }

    FORCEINLINE static bool supportsLSE()
    {
        collectCPUFeatures();
        return s_lseCheckState == ECPUIDCheckState::Set;
    }

    FORCEINLINE static bool supportsDoubleToInt32ConversionUsingJavaScriptSemantics()
    {
        collectCPUFeatures();
        return s_jscvtCheckState == ECPUIDCheckState::Set;
    }

    FORCEINLINE static bool supportsRoundFloatToIntegerFloat()
    {
        collectCPUFeatures();
        return s_frintCheckState == ECPUIDCheckState::Set;
    }

    FORCEINLINE static bool supportsSHA3()
    {
        collectCPUFeatures();
        return s_sha3CheckState == ECPUIDCheckState::Set;
    }

    void convertDoubleToInt32UsingJavaScriptSemantics(FPRegisterID src, RegisterID dest)
    {
        Assembler.fjcvtzs(dest, src); // This zero extends.
    }
    
    
    // SIMD

    // The behavior is the same to vectorExtractLane on ARM64.




    void add64(FPRegisterID left, FPRegisterID right, FPRegisterID dest)
    {
        Assembler.add(dest, left, right);
    }

    void sub64(FPRegisterID left, FPRegisterID right, FPRegisterID dest)
    {
        Assembler.sub(dest, left, right);
    }






























    void moveZeroToVector(FPRegisterID dest)
    {
        Assembler.movi<128, 8>(dest, 0);
    }






























    void reverseBits64(RegisterID src, RegisterID dest)
    {
        Assembler.rbit<64>(dest, src);
    }

    void reverseBits32(RegisterID src, RegisterID dest)
    {
        Assembler.rbit<32>(dest, src);
    }

















    





    // Misc helper functions.

    // Invert a relational condition, e.g. == becomes !=, < becomes >=, etc.
    static ERelationalCondition invert(ERelationalCondition cond)
    {
        return static_cast<ERelationalCondition>(FTargetARM64Assembler::invert(static_cast<FTargetARM64Assembler::Condition>(cond)));
    }

    static std::optional<EResultCondition> commuteCompareToZeroIntoTest(ERelationalCondition cond)
    {
        switch (cond) {
        case Equal:
            return Zero;
        case NotEqual:
            return NonZero;
        case LessThan:
            return Signed;
        case GreaterThanOrEqual:
            return PositiveOrZero;
            break;
        case Above:
            // Unsigned x > 0 is exactly x != 0.
            return NonZero;
        case BelowOrEqual:
            // Unsigned x <= 0 is exactly x == 0.
            return Zero;
        case AboveOrEqual:
        case Below:
        case GreaterThan:
        case LessThanOrEqual:
        default:
            return std::nullopt;
        }
    }

    std::optional<FJump> attemptToFoldToBitTest32(ERelationalCondition cond, RegisterID left, int32_t immediate)
    {
        int32_t signbit = static_cast<int32_t>(1U << (32 - 1));
        switch (cond) {
        case LessThan:
            // left < 0
            if (!immediate)
                return branchTest32(NonZero, left, FTrustedImm32(signbit));
            break;
        case LessThanOrEqual:
            // left <= -1
            if (immediate == -1)
                return branchTest32(NonZero, left, FTrustedImm32(signbit));
            break;
        case GreaterThan:
            // left > -1
            if (immediate == -1)
                return branchTest32(Zero, left, FTrustedImm32(signbit));
            break;
        case GreaterThanOrEqual:
            // left >= 0
            if (!immediate)
                return branchTest32(Zero, left, FTrustedImm32(signbit));
            break;

        case Below:
            // left < signbit
            if (immediate == signbit)
                return branchTest32(Zero, left, FTrustedImm32(signbit));
            break;
        case BelowOrEqual:
            // left <= (signbit - 1)
            if (immediate == (signbit - 1))
                return branchTest32(Zero, left, FTrustedImm32(signbit));
            break;
        case Above:
            // left > (signbit - 1)
            if (immediate == (signbit - 1))
                return branchTest32(NonZero, left, FTrustedImm32(signbit));
            break;
        case AboveOrEqual:
            // left >= signbit
            if (immediate == signbit)
                return branchTest32(NonZero, left, FTrustedImm32(signbit));
            break;
        case Equal:
        case NotEqual:
        default:
            break;
        }
        return std::nullopt;
    }

    std::optional<FJump> attemptToFoldToBitTest64(ERelationalCondition cond, RegisterID left, int64_t immediate)
    {
        int64_t signbit = static_cast<int64_t>(1ULL << (64 - 1));
        switch (cond) {
        case LessThan:
            // left < 0
            if (!immediate)
                return branchTest64(NonZero, left, FTrustedImm64(signbit));
            break;
        case LessThanOrEqual:
            // left <= -1
            if (immediate == -1)
                return branchTest64(NonZero, left, FTrustedImm64(signbit));
            break;
        case GreaterThan:
            // left > -1
            if (immediate == -1)
                return branchTest64(Zero, left, FTrustedImm64(signbit));
            break;
        case GreaterThanOrEqual:
            // left >= 0
            if (!immediate)
                return branchTest64(Zero, left, FTrustedImm64(signbit));
            break;
        case Below:
            // left < signbit
            if (immediate == signbit)
                return branchTest64(Zero, left, FTrustedImm64(signbit));
            break;
        case BelowOrEqual:
            // left <= (signbit - 1)
            if (immediate == (signbit - 1))
                return branchTest64(Zero, left, FTrustedImm64(signbit));
            break;
        case Above:
            // left > (signbit - 1)
            if (immediate == (signbit - 1))
                return branchTest64(NonZero, left, FTrustedImm64(signbit));
            break;
        case AboveOrEqual:
            // left >= signbit
            if (immediate == signbit)
                return branchTest64(NonZero, left, FTrustedImm64(signbit));
            break;
        case Equal:
        case NotEqual:
        default:
            break;
        }
        return std::nullopt;
    }

        static FCodePtr readCallTarget(FCodeLocationCall call)
    {
        return FCodePtr(FTargetARM64Assembler::readCallTarget(call.Get()));
    }

        static void replaceWithVMHalt(FCodeLocationLabel instructionStart)
    {
        FTargetARM64Assembler::replaceWithVMHalt(instructionStart.Get());
    }

        static void replaceWithJump(FCodeLocationLabel instructionStart, FCodeLocationLabel destination)
    {
        FTargetARM64Assembler::replaceWithJump(instructionStart.Get(), destination.Get());
    }

        static void replaceWithNops(FCodeLocationLabel instructionStart, size_t memoryToFillWithNopsInBytes)
    {
        FTargetARM64Assembler::replaceWithNops(instructionStart.Get(), memoryToFillWithNopsInBytes);
    }

    static ptrdiff_t maxJumpReplacementSize()
    {
        return FTargetARM64Assembler::maxJumpReplacementSize();
    }

    static ptrdiff_t patchableJumpSize()
    {
        return FTargetARM64Assembler::patchableJumpSize();
    }

    RegisterID scratchRegisterForBlinding()
    {
        // We *do not* have a scratch register for blinding.
        checkNoEntry();
        return getCachedDataTempRegisterIDAndInvalidate();
    }

    static bool canJumpReplacePatchableBranchPtrWithPatch() { return false; }
    static bool canJumpReplacePatchableBranch32WithPatch() { return false; }

        static FCodeLocationLabel startOfBranchPtrWithPatchOnRegister(FCodeLocationDataLabelPtr label)
    {
        return label.LabelAtOffset(0);
    }

        static FCodeLocationLabel startOfPatchableBranchPtrWithPatchOnAddress(FCodeLocationDataLabelPtr)
    {
        checkNoEntry();
        return FCodeLocationLabel();
    }

        static FCodeLocationLabel startOfPatchableBranch32WithPatchOnAddress(FCodeLocationDataLabel32)
    {
        checkNoEntry();
        return FCodeLocationLabel();
    }

        static void revertJumpReplacementToBranchPtrWithPatch(FCodeLocationLabel instructionStart, RegisterID, void* initialValue)
    {
        reemitInitialMoveWithPatch(instructionStart.Get(), initialValue);
    }

        static void revertJumpReplacementToPatchableBranchPtrWithPatch(FCodeLocationLabel, FAddress, void*)
    {
        checkNoEntry();
    }

        static void revertJumpReplacementToPatchableBranch32WithPatch(FCodeLocationLabel, FAddress, int32_t)
    {
        checkNoEntry();
    }

        static void repatchCall(FCodeLocationCall call, FCodeLocationLabel destination)
    {
        FTargetARM64Assembler::repatchPointer(call.DataLabelPtrAtOffset(REPATCH_OFFSET_CALL_TO_POINTER).Get(), destination.Get());
    }

        static void repatchCall(FCodeLocationCall call, FCodePtr destination)
    {
        FTargetARM64Assembler::repatchPointer(call.DataLabelPtrAtOffset(REPATCH_OFFSET_CALL_TO_POINTER).Get(), destination.Get());
    }


protected:
    FORCEINLINE FJump makeBranch(FTargetARM64Assembler::Condition cond)
    {
        if (m_makeJumpPatchable)
            PadBeforePatch();
        Assembler.b_cond(cond);
        FAssemblerLabel label = Assembler.labelIgnoringWatchpoints();
        Assembler.nop();
        return FJump(label, m_makeJumpPatchable ? FTargetARM64Assembler::JumpConditionFixedSize : FTargetARM64Assembler::JumpCondition, cond);
    }
    FORCEINLINE FJump makeBranch(ERelationalCondition cond) { return makeBranch(ARM64Condition(cond)); }
    FORCEINLINE FJump makeBranch(EResultCondition cond) { return makeBranch(ARM64Condition(cond)); }
    FORCEINLINE FJump makeBranch(EDoubleCondition cond) { return makeBranch(ARM64Condition(cond)); }

    // AArch64 subtraction sets C when there is no borrow, whereas Carry means borrow on x86.
    FORCEINLINE FJump makeBranchAfterSubtract(EResultCondition cond)
    {
        if (cond == Carry)
            return makeBranch(FTargetARM64Assembler::ConditionCC);
        return makeBranch(cond);
    }

    template <int dataSize>
    FORCEINLINE FJump makeCompareAndBranch(EZeroCondition cond, RegisterID reg)
    {
        if (m_makeJumpPatchable)
            PadBeforePatch();
        if (cond == IsZero)
            Assembler.cbz<dataSize>(reg);
        else
            Assembler.cbnz<dataSize>(reg);
        FAssemblerLabel label = Assembler.labelIgnoringWatchpoints();
        Assembler.nop();
        return FJump(label, m_makeJumpPatchable ? FTargetARM64Assembler::JumpCompareAndBranchFixedSize : FTargetARM64Assembler::JumpCompareAndBranch, static_cast<FTargetARM64Assembler::Condition>(cond), dataSize == 64, reg);
    }

    FORCEINLINE FJump makeTestBitAndBranch(RegisterID reg, unsigned bit, EZeroCondition cond)
    {
        if (m_makeJumpPatchable)
            PadBeforePatch();
        checkSlow(bit < 64);
        bit &= 0x3f;
        if (cond == IsZero)
            Assembler.tbz(reg, bit);
        else
            Assembler.tbnz(reg, bit);
        FAssemblerLabel label = Assembler.labelIgnoringWatchpoints();
        Assembler.nop();
        return FJump(label, m_makeJumpPatchable ? FTargetARM64Assembler::JumpTestBitFixedSize : FTargetARM64Assembler::JumpTestBit, static_cast<FTargetARM64Assembler::Condition>(cond), bit, reg);
    }

    FTargetARM64Assembler::Condition ARM64Condition(ERelationalCondition cond)
    {
        return static_cast<FTargetARM64Assembler::Condition>(cond);
    }

    FTargetARM64Assembler::Condition ARM64Condition(EResultCondition cond)
    {
        return static_cast<FTargetARM64Assembler::Condition>(cond);
    }

    FTargetARM64Assembler::Condition ARM64Condition(EDoubleCondition cond)
    {
        return static_cast<FTargetARM64Assembler::Condition>(cond);
    }
    
protected:
    FORCEINLINE RegisterID getCachedDataTempRegisterIDAndInvalidate()
    {
        check(AllowScratchRegister);
        return dataMemoryTempRegister().RegisterIDInvalidate();
    }
    FORCEINLINE RegisterID getCachedMemoryTempRegisterIDAndInvalidate()
    {
        check(AllowScratchRegister);
        return cachedMemoryTempRegister().RegisterIDInvalidate();
    }
    FORCEINLINE FCachedTempRegister& dataMemoryTempRegister()
    {
        check(AllowScratchRegister);
        return m_dataMemoryTempRegister;
    }
    FORCEINLINE FCachedTempRegister& cachedMemoryTempRegister()
    {
        check(AllowScratchRegister);
        return m_cachedMemoryTempRegister;
    }

    template<typename ImmediateType, typename rawType>
    void moveInternal(ImmediateType imm, RegisterID dest)
    {
        const int dataSize = sizeof(rawType) * 8;
        const int numberHalfWords = dataSize / 16;
        rawType value = std::bit_cast<rawType>(imm.Value);
        uint16_t halfword[numberHalfWords];

        // Handle 0 and ~0 here to simplify code below
        if (!value) {
            Assembler.movz<dataSize>(dest, 0);
            return;
        }
        if (!~value) {
            Assembler.movn<dataSize>(dest, 0);
            return;
        }

        LogicalImmediate logicalImm = dataSize == 64 ? LogicalImmediate::Create64(static_cast<uint64_t>(value)) : LogicalImmediate::Create32(static_cast<uint32_t>(value));

        if (logicalImm.IsValid()) {
            Assembler.movi<dataSize>(dest, logicalImm);
            return;
        }

        // Figure out how many halfwords are 0 or FFFF, then choose movz or movn accordingly.
        int zeroOrNegateVote = 0;
        for (int i = 0; i < numberHalfWords; ++i) {
            halfword[i] = getHalfword(value, i);
            if (!halfword[i])
                zeroOrNegateVote++;
            else if (halfword[i] == 0xffff)
                zeroOrNegateVote--;
        }

        bool needToClearRegister = true;
        if (zeroOrNegateVote >= 0) {
            for (int i = 0; i < numberHalfWords; i++) {
                if (halfword[i]) {
                    if (needToClearRegister) {
                        Assembler.movz<dataSize>(dest, halfword[i], 16*i);
                        needToClearRegister = false;
                    } else
                        Assembler.movk<dataSize>(dest, halfword[i], 16*i);
                }
            }
        } else {
            for (int i = 0; i < numberHalfWords; i++) {
                if (halfword[i] != 0xffff) {
                    if (needToClearRegister) {
                        Assembler.movn<dataSize>(dest, ~halfword[i], 16*i);
                        needToClearRegister = false;
                    } else
                        Assembler.movk<dataSize>(dest, halfword[i], 16*i);
                }
            }
        }
    }

    template<int datasize>
    FORCEINLINE void loadUnsignedImmediate(RegisterID rt, RegisterID rn, unsigned pimm)
    {
        Assembler.ldr<datasize>(rt, rn, pimm);
    }

    template<int datasize>
    FORCEINLINE void loadUnscaledImmediate(RegisterID rt, RegisterID rn, int simm)
    {
        Assembler.ldur<datasize>(rt, rn, simm);
    }

    template<int datasize, int loadSize>
    FORCEINLINE void loadSignedAddressedByUnsignedImmediate(RegisterID rt, RegisterID rn, unsigned pimm)
    {
        static_assert(datasize >= loadSize);
        if constexpr (datasize == loadSize)
            loadUnsignedImmediate<datasize>(rt, rn, pimm);
        else if constexpr (loadSize == 8)
            Assembler.ldrsb<datasize>(rt, rn, pimm);
        else if constexpr (loadSize == 16)
            Assembler.ldrsh<datasize>(rt, rn, pimm);
        else if constexpr (loadSize == 32)
            Assembler.ldrsw<datasize>(rt, rn, pimm);
        else
            checkNoEntry();
    }

    template<int datasize, int loadSize>
    FORCEINLINE void loadSignedAddressedByUnscaledImmediate(RegisterID rt, RegisterID rn, int simm)
    {
        static_assert(datasize >= loadSize);
        if constexpr (datasize == loadSize)
            loadUnscaledImmediate<datasize>(rt, rn, simm);
        else if constexpr (loadSize == 8)
            Assembler.ldursb<datasize>(rt, rn, simm);
        else if constexpr (loadSize == 16)
            Assembler.ldursh<datasize>(rt, rn, simm);
        else if constexpr (loadSize == 32)
            Assembler.ldursw<datasize>(rt, rn, simm);
        else
            checkNoEntry();
    }

    template<int datasize>
    FORCEINLINE void storeUnsignedImmediate(RegisterID rt, RegisterID rn, unsigned pimm)
    {
        Assembler.str<datasize>(rt, rn, pimm);
    }

    template<int datasize>
    FORCEINLINE void storeUnscaledImmediate(RegisterID rt, RegisterID rn, int simm)
    {
        Assembler.stur<datasize>(rt, rn, simm);
    }

    void moveWithFixedWidth(FTrustedImm32 imm, RegisterID dest)
    {
        int32_t value = imm.Value;
        Assembler.movz<32>(dest, getHalfword(value, 0));
        Assembler.movk<32>(dest, getHalfword(value, 1), 16);
    }

    void moveWithFixedWidth(FTrustedImmPtr imm, RegisterID dest)
    {
        intptr_t value = reinterpret_cast<intptr_t>(imm.Value);
        Assembler.movz<64>(dest, getHalfword(value, 0));
        Assembler.movk<64>(dest, getHalfword(value, 1), 16);
        if constexpr (FTargetARM64Assembler::NUMBER_OF_ADDRESS_ENCODING_INSTRUCTIONS > 2)
            Assembler.movk<64>(dest, getHalfword(value, 2), 32);
        if constexpr (FTargetARM64Assembler::NUMBER_OF_ADDRESS_ENCODING_INSTRUCTIONS > 3)
            Assembler.movk<64>(dest, getHalfword(value, 3), 48);
    }

    void signExtend32ToPtrWithFixedWidth(int32_t value, RegisterID dest)
    {
        if (value >= 0) {
            Assembler.movz<32>(dest, getHalfword(value, 0));
            Assembler.movk<32>(dest, getHalfword(value, 1), 16);
        } else {
            Assembler.movn<32>(dest, ~getHalfword(value, 0));
            Assembler.movk<32>(dest, getHalfword(value, 1), 16);
        }
    }

    template<int datasize>
    FORCEINLINE void load(const void* address, RegisterID dest)
    {
        intptr_t currentRegisterContents;
        if (cachedMemoryTempRegister().Value(currentRegisterContents)) {
            intptr_t addressAsInt = reinterpret_cast<intptr_t>(address);
            intptr_t addressDelta = addressAsInt - currentRegisterContents;

            if (dest == memoryTempRegister)
                cachedMemoryTempRegister().Invalidate();

            if (IsInt<32>(addressDelta)) {
                if (FTargetARM64Assembler::canEncodeSImmOffset(addressDelta)) {
                    loadUnscaledImmediate<datasize>(dest, memoryTempRegister, addressDelta);
                    return;
                }

                if (FTargetARM64Assembler::canEncodePImmOffset<datasize>(addressDelta)) {
                    loadUnsignedImmediate<datasize>(dest, memoryTempRegister, addressDelta);
                    return;
                }
            }

            if ((addressAsInt & (~maskHalfWord0)) == (currentRegisterContents & (~maskHalfWord0))) {
                Assembler.movk<64>(memoryTempRegister, addressAsInt & maskHalfWord0, 0);
                if (dest != memoryTempRegister)
                    cachedMemoryTempRegister().SetValue(reinterpret_cast<intptr_t>(address));
                if constexpr (datasize == 16)
                    Assembler.ldrh(dest, memoryTempRegister, ARM64Registers::ZR);
                else
                    Assembler.ldr<datasize>(dest, memoryTempRegister, ARM64Registers::ZR);
                return;
            }
        }

        move(FTrustedImmPtr(address), memoryTempRegister);
        if (dest == memoryTempRegister)
            cachedMemoryTempRegister().Invalidate();
        else
            cachedMemoryTempRegister().SetValue(reinterpret_cast<intptr_t>(address));
        if constexpr (datasize == 16)
            Assembler.ldrh(dest, memoryTempRegister, ARM64Registers::ZR);
        else
            Assembler.ldr<datasize>(dest, memoryTempRegister, ARM64Registers::ZR);
    }

    template<int datasize>
    FORCEINLINE void store(RegisterID src, const void* address)
    {
        checkSlow(src != memoryTempRegister);
        intptr_t currentRegisterContents;
        if (cachedMemoryTempRegister().Value(currentRegisterContents)) {
            intptr_t addressAsInt = reinterpret_cast<intptr_t>(address);
            intptr_t addressDelta = addressAsInt - currentRegisterContents;

            if (IsInt<32>(addressDelta)) {
                if (FTargetARM64Assembler::canEncodeSImmOffset(addressDelta)) {
                    storeUnscaledImmediate<datasize>(src, memoryTempRegister, addressDelta);
                    return;
                }

                if (FTargetARM64Assembler::canEncodePImmOffset<datasize>(addressDelta)) {
                    storeUnsignedImmediate<datasize>(src, memoryTempRegister, addressDelta);
                    return;
                }
            }

            if ((addressAsInt & (~maskHalfWord0)) == (currentRegisterContents & (~maskHalfWord0))) {
                Assembler.movk<64>(memoryTempRegister, addressAsInt & maskHalfWord0, 0);
                cachedMemoryTempRegister().SetValue(reinterpret_cast<intptr_t>(address));
                if constexpr (datasize == 16)
                    Assembler.strh(src, memoryTempRegister, ARM64Registers::ZR);
                else
                    Assembler.str<datasize>(src, memoryTempRegister, ARM64Registers::ZR);
                return;
            }
        }

        move(FTrustedImmPtr(address), memoryTempRegister);
        cachedMemoryTempRegister().SetValue(reinterpret_cast<intptr_t>(address));
        if constexpr (datasize == 16)
            Assembler.strh(src, memoryTempRegister, ARM64Registers::ZR);
        else
            Assembler.str<datasize>(src, memoryTempRegister, ARM64Registers::ZR);
    }

    template <int dataSize>
    FORCEINLINE bool tryMoveUsingCacheRegisterContents(intptr_t immediate, FCachedTempRegister& dest)
    {
        // 32-bit moves zero-extend to 64 bits on ARM64, so normalize the immediate
        // to the zero-extended form to match what the hardware register will contain.
        if constexpr (dataSize == 32)
            immediate = static_cast<intptr_t>(static_cast<uint32_t>(immediate));

        intptr_t currentRegisterContents;
        if (dest.Value(currentRegisterContents)) {
            if (currentRegisterContents == immediate)
                return true;

            LogicalImmediate logicalImm = dataSize == 64 ? LogicalImmediate::Create64(static_cast<uint64_t>(immediate)) : LogicalImmediate::Create32(static_cast<uint32_t>(immediate));

            if (logicalImm.IsValid()) {
                Assembler.movi<dataSize>(dest.RegisterIDNoInvalidate(), logicalImm);
                dest.SetValue(immediate);
                return true;
            }

            if ((immediate & maskUpperWord) == (currentRegisterContents & maskUpperWord)) {
                if ((immediate & maskHalfWord1) != (currentRegisterContents & maskHalfWord1))
                    Assembler.movk<dataSize>(dest.RegisterIDNoInvalidate(), (immediate & maskHalfWord1) >> 16, 16);

                if ((immediate & maskHalfWord0) != (currentRegisterContents & maskHalfWord0))
                    Assembler.movk<dataSize>(dest.RegisterIDNoInvalidate(), immediate & maskHalfWord0, 0);

                dest.SetValue(immediate);
                return true;
            }
        }

        return false;
    }

    void moveToCachedReg(FTrustedImm32 imm, FCachedTempRegister& dest)
    {
        if (tryMoveUsingCacheRegisterContents<32>(static_cast<intptr_t>(imm.Value), dest))
            return;

        moveInternal<FTrustedImm32, int32_t>(imm, dest.RegisterIDNoInvalidate());
        dest.SetValue(static_cast<intptr_t>(static_cast<uint32_t>(imm.Value)));
    }

    void moveToCachedReg(FTrustedImmPtr imm, FCachedTempRegister& dest)
    {
        if (tryMoveUsingCacheRegisterContents<64>(imm.AsIntptr(), dest))
            return;

        moveInternal<FTrustedImmPtr, intptr_t>(imm, dest.RegisterIDNoInvalidate());
        dest.SetValue(imm.AsIntptr());
    }

    void moveToCachedReg(FTrustedImm64 imm, FCachedTempRegister& dest)
    {
        if (tryMoveUsingCacheRegisterContents<64>(static_cast<intptr_t>(imm.Value), dest))
            return;

        moveInternal<FTrustedImm64, int64_t>(imm, dest.RegisterIDNoInvalidate());
        dest.SetValue(imm.Value);
    }

    template<int datasize>
    FORCEINLINE bool tryLoadWithOffset(RegisterID rt, RegisterID rn, int32_t offset)
    {
        if (FTargetARM64Assembler::canEncodeSImmOffset(offset)) {
            loadUnscaledImmediate<datasize>(rt, rn, offset);
            return true;
        }
        if (FTargetARM64Assembler::canEncodePImmOffset<datasize>(offset)) {
            loadUnsignedImmediate<datasize>(rt, rn, static_cast<unsigned>(offset));
            return true;
        }
        return false;
    }

    template<int datasize, int loadSize>
    FORCEINLINE bool tryLoadSignedWithOffset(RegisterID rt, RegisterID rn, int32_t offset)
    {
        if (FTargetARM64Assembler::canEncodeSImmOffset(offset)) {
            loadSignedAddressedByUnscaledImmediate<datasize, loadSize>(rt, rn, offset);
            return true;
        }
        if (FTargetARM64Assembler::canEncodePImmOffset<loadSize>(offset)) {
            loadSignedAddressedByUnsignedImmediate<datasize, loadSize>(rt, rn, static_cast<unsigned>(offset));
            return true;
        }
        return false;
    }

    template<int datasize>
    FORCEINLINE bool tryLoadWithOffset(FPRegisterID rt, RegisterID rn, int32_t offset)
    {
        if (FTargetARM64Assembler::canEncodeSImmOffset(offset)) {
            Assembler.ldur<datasize>(rt, rn, offset);
            return true;
        }
        if (FTargetARM64Assembler::canEncodePImmOffset<datasize>(offset)) {
            Assembler.ldr<datasize>(rt, rn, static_cast<unsigned>(offset));
            return true;
        }
        return false;
    }

    template<int datasize>
    FORCEINLINE bool tryStoreWithOffset(RegisterID rt, RegisterID rn, int32_t offset)
    {
        if (FTargetARM64Assembler::canEncodeSImmOffset(offset)) {
            storeUnscaledImmediate<datasize>(rt, rn, offset);
            return true;
        }
        if (FTargetARM64Assembler::canEncodePImmOffset<datasize>(offset)) {
            storeUnsignedImmediate<datasize>(rt, rn, static_cast<unsigned>(offset));
            return true;
        }
        return false;
    }

    template<int datasize>
    FORCEINLINE bool tryStoreWithOffset(FPRegisterID rt, RegisterID rn, int32_t offset)
    {
        if (FTargetARM64Assembler::canEncodeSImmOffset(offset)) {
            Assembler.stur<datasize>(rt, rn, offset);
            return true;
        }
        if (FTargetARM64Assembler::canEncodePImmOffset<datasize>(offset)) {
            Assembler.str<datasize>(rt, rn, static_cast<unsigned>(offset));
            return true;
        }
        return false;
    }

    std::optional<RegisterID> tryFoldBaseAndOffsetPart(FBaseIndex address)
    {
        auto immediate = address.Offset;
        if (!immediate)
            return address.Base;

        if (auto tuple = tryExtractShiftedImm(immediate)) {
            auto [u12, shift, inverted] = tuple.value();
            if (!inverted)
                Assembler.add<64>(getCachedMemoryTempRegisterIDAndInvalidate(), address.Base, u12, shift);
            else
                Assembler.sub<64>(getCachedMemoryTempRegisterIDAndInvalidate(), address.Base, u12, shift);
            return memoryTempRegister;
        }

        return std::nullopt;
    }

    template<typename IntType>
    std::optional<std::tuple<UInt12, int32_t, bool>> tryExtractShiftedImm(IntType immediate)
    {
        if (IsUInt12(immediate))
            return std::tuple { UInt12(immediate), 0, false };

        auto negatedImmediate = toTwosComplement(immediate);
        if (IsUInt12(negatedImmediate))
            return std::tuple { UInt12(negatedImmediate), 0, true };

        auto shifted = immediate >> 12;
        if ((shifted << 12) == immediate) {
            if (IsUInt12(shifted))
                return std::tuple { UInt12(shifted), 12, false };

            auto negatedShifted = toTwosComplement(shifted);
            if (IsUInt12(negatedShifted))
                return std::tuple { UInt12(negatedShifted), 12, true };
        }

        return std::nullopt;
    }
    
    template<int datasize>
    void loadLink(RegisterID src, RegisterID dest)
    {
        Assembler.ldxr<datasize>(dest, src);
    }
    
    template<int datasize>
    void loadLinkAcq(RegisterID src, RegisterID dest)
    {
        Assembler.ldaxr<datasize>(dest, src);
    }
    
    template<int datasize>
    void storeCond(RegisterID src, RegisterID dest, RegisterID result)
    {
        Assembler.stxr<datasize>(result, src, dest);
    }
    
    template<int datasize>
    void storeCondRel(RegisterID src, RegisterID dest, RegisterID result)
    {
        Assembler.stlxr<datasize>(result, src, dest);
    }
    
    template<int datasize>
    void zeroExtend(RegisterID src, RegisterID dest)
    {
        if constexpr (datasize == 8)
            zeroExtend8To32(src, dest);
        else if constexpr (datasize == 16)
            zeroExtend16To32(src, dest);
        else
            move(src, dest);
    }
    
    template<int datasize>
    FJump branch(ERelationalCondition cond, RegisterID left, RegisterID right)
    {
        return branch32(cond, left, right);
    }
    
    template<int datasize>
    void atomicStrongCAS(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddress address, RegisterID result)
    {
        zeroExtend<datasize>(expectedAndResult, expectedAndResult);
        
        RegisterID simpleAddress = extractSimpleAddress(address);
        RegisterID tmp = getCachedDataTempRegisterIDAndInvalidate();
        
        FLabel reloop = Label();
        loadLinkAcq<datasize>(simpleAddress, tmp);
        FJump failure = branch<datasize>(NotEqual, expectedAndResult, tmp);
        
        storeCondRel<datasize>(newValue, simpleAddress, result);
        branchTest32(NonZero, result).LinkTo(reloop, this);
        move(FTrustedImm32(cond == Success), result);
        FJump done = jump();
        
        failure.Link(this);
        storeCondRel<datasize>(tmp, simpleAddress, result);
        branchTest32(NonZero, result).LinkTo(reloop, this);
        move(tmp, expectedAndResult);
        move(FTrustedImm32(cond == Failure), result);
        
        done.Link(this);
    }
    
    template<int datasize, typename FAddressType>
    void atomicRelaxedStrongCAS(EStatusCondition cond, RegisterID expectedAndResult, RegisterID newValue, FAddressType address, RegisterID result)
    {
        zeroExtend<datasize>(expectedAndResult, expectedAndResult);
        
        RegisterID simpleAddress = extractSimpleAddress(address);
        RegisterID tmp = getCachedDataTempRegisterIDAndInvalidate();
        
        FLabel reloop = Label();
        loadLink<datasize>(simpleAddress, tmp);
        FJump failure = branch<datasize>(NotEqual, expectedAndResult, tmp);
        
        storeCond<datasize>(newValue, simpleAddress, result);
        branchTest32(NonZero, result).LinkTo(reloop, this);
        move(FTrustedImm32(cond == Success), result);
        FJump done = jump();
        
        failure.Link(this);
        move(tmp, expectedAndResult);
        move(FTrustedImm32(cond == Failure), result);
        
        done.Link(this);
    }
    
    template<int datasize, typename FAddressType>
    FJumpList branchAtomicWeakCAS(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        zeroExtend<datasize>(expectedAndClobbered, expectedAndClobbered);
        
        RegisterID simpleAddress = extractSimpleAddress(address);
        RegisterID tmp = getCachedDataTempRegisterIDAndInvalidate();
        
        FJumpList success;
        FJumpList failure;

        loadLinkAcq<datasize>(simpleAddress, tmp);
        failure.Append(branch<datasize>(NotEqual, expectedAndClobbered, tmp));
        storeCondRel<datasize>(newValue, simpleAddress, expectedAndClobbered);
        
        switch (cond) {
        case Success:
            success.Append(branchTest32(Zero, expectedAndClobbered));
            failure.Link(this);
            return success;
        case Failure:
            failure.Append(branchTest32(NonZero, expectedAndClobbered));
            return failure;
        }
        
        checkNoEntry();
    }
    
    template<int datasize, typename FAddressType>
    FJumpList branchAtomicRelaxedWeakCAS(EStatusCondition cond, RegisterID expectedAndClobbered, RegisterID newValue, FAddressType address)
    {
        zeroExtend<datasize>(expectedAndClobbered, expectedAndClobbered);
        
        RegisterID simpleAddress = extractSimpleAddress(address);
        RegisterID tmp = getCachedDataTempRegisterIDAndInvalidate();
        
        FJumpList success;
        FJumpList failure;

        loadLink<datasize>(simpleAddress, tmp);
        failure.Append(branch<datasize>(NotEqual, expectedAndClobbered, tmp));
        storeCond<datasize>(newValue, simpleAddress, expectedAndClobbered);
        
        switch (cond) {
        case Success:
            success.Append(branchTest32(Zero, expectedAndClobbered));
            failure.Link(this);
            return success;
        case Failure:
            failure.Append(branchTest32(NonZero, expectedAndClobbered));
            return failure;
        }
        
        checkNoEntry();
    }

    void atomicLoad32(FAddress address, RegisterID dest)
    {
        loadAcq32(address, dest);
    }

    void atomicLoad64(FAddress address, RegisterID dest)
    {
        loadAcq64(address, dest);
    }

    void atomicLoad32(FBaseIndex address, RegisterID dest)
    {
        loadAcq32(address, dest);
    }

    void atomicLoad64(FBaseIndex address, RegisterID dest)
    {
        loadAcq64(address, dest);
    }

    RegisterID extractSimpleAddress(FAddress address)
    {
        if (!address.Offset)
            return address.Base;
        
        signExtend32ToPtr(FTrustedImm32(address.Offset), getCachedMemoryTempRegisterIDAndInvalidate());
        add64(address.Base, memoryTempRegister);
        return memoryTempRegister;
    }

    // This uses both the memory and data temp, but only returns the memorty temp. So you can use the
    // data temp after this finishes.
    RegisterID extractSimpleAddress(FBaseIndex address)
    {
        RegisterID result = getCachedMemoryTempRegisterIDAndInvalidate();
        if (address.Extend == EExtend::None) {
            lshift64(address.Index, FTrustedImm32(address.Scale), result);
            add64(address.Base, result);
        } else
            Assembler.add<64>(result, address.Base, address.Index, indexExtendType(address), address.Scale);
        add64(FTrustedImm32(address.Offset), result);
        return result;
    }

    FJump jumpAfterFloatingPointCompare(EDoubleCondition cond)
    {
        if (cond == DoubleNotEqualAndOrdered) {
            // ConditionNE jumps if NotEqual *or* unordered - force the unordered cases not to jump.
            FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
            FJump result = makeBranch(FTargetARM64Assembler::ConditionNE);
            unordered.Link(this);
            return result;
        }
        if (cond == DoubleEqualOrUnordered) {
            FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
            FJump notEqual = makeBranch(FTargetARM64Assembler::ConditionNE);
            unordered.Link(this);
            // We get here if either unordered or equal.
            FJump result = jump();
            notEqual.Link(this);
            return result;
        }
        return makeBranch(cond);
    }

    template<typename Function>
    void floatingPointCompare(EDoubleCondition cond, RegisterID dest, Function compare)
    {
        if (cond == DoubleNotEqualAndOrdered) {
            // ConditionNE sets 1 if NotEqual *or* unordered - force the unordered cases not to set 1.
            move(FTrustedImm32(0), dest);
            compare();
            FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
            Assembler.cset<32>(dest, FTargetARM64Assembler::ConditionNE);
            unordered.Link(this);
            return;
        }
        if (cond == DoubleEqualOrUnordered) {
            // ConditionEQ sets 1 only if Equal - force the unordered cases to set 1 too.
            move(FTrustedImm32(1), dest);
            compare();
            FJump unordered = makeBranch(FTargetARM64Assembler::ConditionVS);
            Assembler.cset<32>(dest, FTargetARM64Assembler::ConditionEQ);
            unordered.Link(this);
            return;
        }
        compare();
        Assembler.cset<32>(dest, ARM64Condition(cond));
    }


public:
    // PascalCase bridge methods for FMacroAssembler and FLinkBuffer compatibility.
    static constexpr RegisterID StackPointerRegister = stackPointerRegister;
    static constexpr RegisterID FramePointerRegister = framePointerRegister;
    static constexpr RegisterID LinkRegister = linkRegister;
    static constexpr RegisterID ScratchRegisterID = dataTempRegister;
    static constexpr FPRegisterID FpTempRegister = fpTempRegister;

    RegisterID ScratchRegister() { return scratchRegister(); }

    void Ret() { ret(); }
    void Breakpoint() { breakpoint(); }
    void Nop() { nop(); }
    FJump Jump() { return jump(); }
    void Jump(RegisterID Target) { farJump(Target); }
    void Jump(FAddress Address) { farJump(Address); }
    FCall Call() { return call(); }
    FCall Call(RegisterID Target) { return call(Target); }
    FCall Call(FAddress Address) { return call(Address); }
    FCall NearCall() { return nearCall(); }
    FCall NearTailCall() { return nearTailCall(); }

    template <typename... Args> auto Add32(Args&&... InArgs) -> decltype(add32(Forward<Args>(InArgs)...)) { return add32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Add64(Args&&... InArgs) -> decltype(add64(Forward<Args>(InArgs)...)) { return add64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Sub32(Args&&... InArgs) -> decltype(sub32(Forward<Args>(InArgs)...)) { return sub32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Sub64(Args&&... InArgs) -> decltype(sub64(Forward<Args>(InArgs)...)) { return sub64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Mul32(Args&&... InArgs) -> decltype(mul32(Forward<Args>(InArgs)...)) { return mul32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Mul64(Args&&... InArgs) -> decltype(mul64(Forward<Args>(InArgs)...)) { return mul64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto And32(Args&&... InArgs) -> decltype(and32(Forward<Args>(InArgs)...)) { return and32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto And64(Args&&... InArgs) -> decltype(and64(Forward<Args>(InArgs)...)) { return and64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Or32(Args&&... InArgs) -> decltype(or32(Forward<Args>(InArgs)...)) { return or32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Or64(Args&&... InArgs) -> decltype(or64(Forward<Args>(InArgs)...)) { return or64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Xor32(Args&&... InArgs) -> decltype(xor32(Forward<Args>(InArgs)...)) { return xor32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Xor64(Args&&... InArgs) -> decltype(xor64(Forward<Args>(InArgs)...)) { return xor64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Neg32(Args&&... InArgs) -> decltype(neg32(Forward<Args>(InArgs)...)) { return neg32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Neg64(Args&&... InArgs) -> decltype(neg64(Forward<Args>(InArgs)...)) { return neg64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Lshift32(Args&&... InArgs) -> decltype(lshift32(Forward<Args>(InArgs)...)) { return lshift32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Lshift64(Args&&... InArgs) -> decltype(lshift64(Forward<Args>(InArgs)...)) { return lshift64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Rshift32(Args&&... InArgs) -> decltype(rshift32(Forward<Args>(InArgs)...)) { return rshift32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Rshift64(Args&&... InArgs) -> decltype(rshift64(Forward<Args>(InArgs)...)) { return rshift64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Urshift32(Args&&... InArgs) -> decltype(urshift32(Forward<Args>(InArgs)...)) { return urshift32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Urshift64(Args&&... InArgs) -> decltype(urshift64(Forward<Args>(InArgs)...)) { return urshift64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto RotateRight32(Args&&... InArgs) -> decltype(rotateRight32(Forward<Args>(InArgs)...)) { return rotateRight32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto RotateRight64(Args&&... InArgs) -> decltype(rotateRight64(Forward<Args>(InArgs)...)) { return rotateRight64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Move(Args&&... InArgs) -> decltype(move(Forward<Args>(InArgs)...)) { return move(Forward<Args>(InArgs)...); }
    template <typename... Args> auto MoveDouble(Args&&... InArgs) -> decltype(moveDouble(Forward<Args>(InArgs)...)) { return moveDouble(Forward<Args>(InArgs)...); }
    template <typename... Args> auto MoveConditionallyTest64(Args&&... InArgs) -> decltype(moveConditionallyTest64(Forward<Args>(InArgs)...)) { return moveConditionallyTest64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Load32(Args&&... InArgs) -> decltype(load32(Forward<Args>(InArgs)...)) { return load32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Load64(Args&&... InArgs) -> decltype(load64(Forward<Args>(InArgs)...)) { return load64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto LoadFloat(Args&&... InArgs) -> decltype(loadFloat(Forward<Args>(InArgs)...)) { return loadFloat(Forward<Args>(InArgs)...); }
    template <typename... Args> auto LoadDouble(Args&&... InArgs) -> decltype(loadDouble(Forward<Args>(InArgs)...)) { return loadDouble(Forward<Args>(InArgs)...); }
    template <typename... Args> auto LoadPair64(Args&&... InArgs) -> decltype(loadPair64(Forward<Args>(InArgs)...)) { return loadPair64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Store32(Args&&... InArgs) -> decltype(store32(Forward<Args>(InArgs)...)) { return store32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Store64(Args&&... InArgs) -> decltype(store64(Forward<Args>(InArgs)...)) { return store64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto StoreFloat(Args&&... InArgs) -> decltype(storeFloat(Forward<Args>(InArgs)...)) { return storeFloat(Forward<Args>(InArgs)...); }
    template <typename... Args> auto StoreDouble(Args&&... InArgs) -> decltype(storeDouble(Forward<Args>(InArgs)...)) { return storeDouble(Forward<Args>(InArgs)...); }
    template <typename... Args> auto StorePair64(Args&&... InArgs) -> decltype(storePair64(Forward<Args>(InArgs)...)) { return storePair64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Compare32(Args&&... InArgs) -> decltype(compare32(Forward<Args>(InArgs)...)) { return compare32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Compare64(Args&&... InArgs) -> decltype(compare64(Forward<Args>(InArgs)...)) { return compare64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Test64(Args&&... InArgs) -> decltype(test64(Forward<Args>(InArgs)...)) { return test64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Branch8(Args&&... InArgs) -> decltype(branch8(Forward<Args>(InArgs)...)) { return branch8(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Branch16(Args&&... InArgs) -> decltype(branch16(Forward<Args>(InArgs)...)) { return branch16(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Branch32(Args&&... InArgs) -> decltype(branch32(Forward<Args>(InArgs)...)) { return branch32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Branch64(Args&&... InArgs) -> decltype(branch64(Forward<Args>(InArgs)...)) { return branch64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchPtr(Args&&... InArgs) -> decltype(branch64(Forward<Args>(InArgs)...)) { return branch64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchPtrWithPatch(Args&&... InArgs) -> decltype(branchPtrWithPatch(Forward<Args>(InArgs)...)) { return branchPtrWithPatch(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchTest8(Args&&... InArgs) -> decltype(branchTest8(Forward<Args>(InArgs)...)) { return branchTest8(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchTest16(Args&&... InArgs) -> decltype(branchTest16(Forward<Args>(InArgs)...)) { return branchTest16(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchTest32(Args&&... InArgs) -> decltype(branchTest32(Forward<Args>(InArgs)...)) { return branchTest32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchTest64(Args&&... InArgs) -> decltype(branchTest64(Forward<Args>(InArgs)...)) { return branchTest64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchAdd32(Args&&... InArgs) -> decltype(branchAdd32(Forward<Args>(InArgs)...)) { return branchAdd32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchAdd64(Args&&... InArgs) -> decltype(branchAdd64(Forward<Args>(InArgs)...)) { return branchAdd64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchSub32(Args&&... InArgs) -> decltype(branchSub32(Forward<Args>(InArgs)...)) { return branchSub32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchSub64(Args&&... InArgs) -> decltype(branchSub64(Forward<Args>(InArgs)...)) { return branchSub64(Forward<Args>(InArgs)...); }
    template <typename... Args> auto BranchMul32(Args&&... InArgs) -> decltype(branchMul32(Forward<Args>(InArgs)...)) { return branchMul32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto ConvertInt32ToDouble(Args&&... InArgs) -> decltype(convertInt32ToDouble(Forward<Args>(InArgs)...)) { return convertInt32ToDouble(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Push(Args&&... InArgs) -> decltype(push(Forward<Args>(InArgs)...)) { return push(Forward<Args>(InArgs)...); }
    template <typename... Args> auto Pop(Args&&... InArgs) -> decltype(pop(Forward<Args>(InArgs)...)) { return pop(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PushToSave(Args&&... InArgs) -> decltype(pushToSave(Forward<Args>(InArgs)...)) { return pushToSave(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PushToSaveImmediateWithoutTouchingRegisters(Args&&... InArgs) -> decltype(pushToSaveImmediateWithoutTouchingRegisters(Forward<Args>(InArgs)...)) { return pushToSaveImmediateWithoutTouchingRegisters(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PopToRestore(Args&&... InArgs) -> decltype(popToRestore(Forward<Args>(InArgs)...)) { return popToRestore(Forward<Args>(InArgs)...); }
    static constexpr ptrdiff_t PushToSaveByteOffset() { return pushToSaveByteOffset(); }
    template <typename... Args> auto PatchableBranchPtr(Args&&... InArgs) -> decltype(patchableBranchPtr(Forward<Args>(InArgs)...)) { return patchableBranchPtr(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranchPtrWithPatch(Args&&... InArgs) -> decltype(patchableBranchPtrWithPatch(Forward<Args>(InArgs)...)) { return patchableBranchPtrWithPatch(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranch32WithPatch(Args&&... InArgs) -> decltype(patchableBranch32WithPatch(Forward<Args>(InArgs)...)) { return patchableBranch32WithPatch(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranchTest32(Args&&... InArgs) -> decltype(patchableBranchTest32(Forward<Args>(InArgs)...)) { return patchableBranchTest32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranch8(Args&&... InArgs) -> decltype(patchableBranch8(Forward<Args>(InArgs)...)) { return patchableBranch8(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranch16(Args&&... InArgs) -> decltype(patchableBranch16(Forward<Args>(InArgs)...)) { return patchableBranch16(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranch32(Args&&... InArgs) -> decltype(patchableBranch32(Forward<Args>(InArgs)...)) { return patchableBranch32(Forward<Args>(InArgs)...); }
    template <typename... Args> auto PatchableBranch64(Args&&... InArgs) -> decltype(patchableBranch64(Forward<Args>(InArgs)...)) { return patchableBranch64(Forward<Args>(InArgs)...); }
    FPatchableJump PatchableJump() { return patchableJump(); }

    static ERelationalCondition Invert(ERelationalCondition Cond) { return invert(Cond); }
    static EResultCondition Invert(EResultCondition Cond) { return static_cast<EResultCondition>(FTargetARM64Assembler::invert(static_cast<FTargetARM64Assembler::Condition>(Cond))); }
    static EDoubleCondition Invert(EDoubleCondition Cond)
    {
        switch (Cond)
        {
            case DoubleEqualAndOrdered: return DoubleNotEqualOrUnordered;
            case DoubleNotEqualAndOrdered: return DoubleEqualOrUnordered;
            case DoubleGreaterThanAndOrdered: return DoubleLessThanOrEqualOrUnordered;
            case DoubleGreaterThanOrEqualAndOrdered: return DoubleLessThanOrUnordered;
            case DoubleLessThanAndOrdered: return DoubleGreaterThanOrEqualOrUnordered;
            case DoubleLessThanOrEqualAndOrdered: return DoubleGreaterThanOrUnordered;
            case DoubleEqualOrUnordered: return DoubleNotEqualAndOrdered;
            case DoubleNotEqualOrUnordered: return DoubleEqualAndOrdered;
            case DoubleGreaterThanOrUnordered: return DoubleLessThanOrEqualAndOrdered;
            case DoubleGreaterThanOrEqualOrUnordered: return DoubleLessThanAndOrdered;
            case DoubleLessThanOrUnordered: return DoubleGreaterThanOrEqualAndOrdered;
            case DoubleLessThanOrEqualOrUnordered: return DoubleGreaterThanAndOrdered;
        }
        checkNoEntry();
        return DoubleEqualAndOrdered;
    }
    static void LinkCall(void* Code, FCall Call, FCodePtr Function) { linkCall(Code, Call, Function); }
    static void RepatchCall(FCodeLocationCall Call, FCodeLocationLabel Destination) { repatchCall(Call, Destination); }
    static void RepatchCall(FCodeLocationCall Call, FCodePtr Destination) { repatchCall(Call, Destination); }

    friend class FLinkBuffer;

        static void linkCall(void* code, FCall call, FCodePtr function)
    {
        if (!call.IsFlagSet(FCall::Near))
            FTargetARM64Assembler::linkPointer(code, call.InnerLabel.LabelAtOffset(REPATCH_OFFSET_CALL_TO_POINTER), function.Get());
        else if (call.IsFlagSet(FCall::Tail))
            FTargetARM64Assembler::linkJump(code, call.InnerLabel, function.Get());
        else
            FTargetARM64Assembler::linkCall(code, call.InnerLabel, function.Get());
    }

    COREUOBJECT_API static void collectCPUFeatures();

    COREUOBJECT_API static ECPUIDCheckState s_lseCheckState;
    COREUOBJECT_API static ECPUIDCheckState s_jscvtCheckState;
    COREUOBJECT_API static ECPUIDCheckState s_float16CheckState;
    COREUOBJECT_API static ECPUIDCheckState s_frintCheckState;
    COREUOBJECT_API static ECPUIDCheckState s_sha3CheckState;
    COREUOBJECT_API static ECPUIDCheckState s_dotProdCheckState;

    FCachedTempRegister m_dataMemoryTempRegister;
    FCachedTempRegister m_cachedMemoryTempRegister;
    bool m_makeJumpPatchable;
};

// EExtend the {load,store}{Unsigned,Unscaled}Immediate templated general register methods to cover all load/store sizes
template<>
FORCEINLINE void FMacroAssemblerARM64::loadUnsignedImmediate<8>(RegisterID rt, RegisterID rn, unsigned pimm)
{
    Assembler.ldrb(rt, rn, pimm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::loadUnsignedImmediate<16>(RegisterID rt, RegisterID rn, unsigned pimm)
{
    Assembler.ldrh(rt, rn, pimm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::loadUnscaledImmediate<8>(RegisterID rt, RegisterID rn, int simm)
{
    Assembler.ldurb(rt, rn, simm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::loadUnscaledImmediate<16>(RegisterID rt, RegisterID rn, int simm)
{
    Assembler.ldurh(rt, rn, simm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::storeUnsignedImmediate<8>(RegisterID rt, RegisterID rn, unsigned pimm)
{
    Assembler.strb(rt, rn, pimm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::storeUnsignedImmediate<16>(RegisterID rt, RegisterID rn, unsigned pimm)
{
    Assembler.strh(rt, rn, pimm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::storeUnscaledImmediate<8>(RegisterID rt, RegisterID rn, int simm)
{
    Assembler.sturb(rt, rn, simm);
}

template<>
FORCEINLINE void FMacroAssemblerARM64::storeUnscaledImmediate<16>(RegisterID rt, RegisterID rn, int simm)
{
    Assembler.sturh(rt, rn, simm);
}

template<>
inline FMacroAssemblerARM64::FJump FMacroAssemblerARM64::branch<64>(ERelationalCondition cond, RegisterID left, RegisterID right)
{
    return branch64(cond, left, right);
}

} // namespace Verse

PRAGMA_ENABLE_SHADOW_VARIABLE_WARNINGS
PRAGMA_RESTORE_UNSAFE_TYPECAST_WARNINGS

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY
