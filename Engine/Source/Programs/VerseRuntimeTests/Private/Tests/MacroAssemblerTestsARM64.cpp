// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/JIT/VVMJITConfig.h"

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY

#include "VerseVM/Assembler/ExecutableAllocator.h"
#include "VerseVM/Assembler/LinkBuffer.h"
#include "VerseVM/Assembler/MacroAssembler.h"
#include "uLang/Common/Common.h"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#include <cmath>
#include <limits>
#include "Misc/ByteSwap.h"

namespace Verse::MasmARM64Test
{
using FMasm = FMacroAssembler;
using RegisterID = FMasm::RegisterID;
using FPRegisterID = FMasm::FPRegisterID;
using FAddress = FMasm::FAddress;
using FBaseIndex = FMasm::FBaseIndex;
using FPreIndexAddress = FMasm::FPreIndexAddress;
using FPostIndexAddress = FMasm::FPostIndexAddress;
using FExtendedAddress = FMasm::FExtendedAddress;
using FAbsoluteAddress = FMasm::FAbsoluteAddress;
using EScale = FMasm::EScale;
using EExtend = FMasm::EExtend;
using ERelationalCondition = FMasm::ERelationalCondition;
using EResultCondition = FMasm::EResultCondition;
using EDoubleCondition = FMasm::EDoubleCondition;
using EStatusCondition = FMasm::EStatusCondition;

inline FMasm::FTrustedImm32 Imm32(int32 Value) { return FMasm::FTrustedImm32(Value); }
inline FMasm::FTrustedImm64 Imm64(int64 Value) { return FMasm::FTrustedImm64(Value); }
inline FMasm::FTrustedImmPtr ImmPtr(const void* Value) { return FMasm::FTrustedImmPtr(Value); }
inline FAddress Addr(RegisterID Base, int32 Offset = 0) { return FAddress(Base, Offset); }
inline FBaseIndex Indexed(RegisterID Base, RegisterID Index, EScale Scale, int32 Offset = 0, EExtend Extend = EExtend::None)
{
	return FBaseIndex(Base, Index, Scale, Offset, Extend);
}
inline FAbsoluteAddress Absolute(const void* Ptr) { return FAbsoluteAddress(Ptr); }

// AAPCS64: X0-X7 int args, X0 int return; Q0-Q7 FP args, Q0 FP return.
// Callee-saved GPRs: X19-X28, FP (X29), LR (X30). Callee-saved FPRs: low 64 bits of Q8-Q15.
constexpr RegisterID Arg0 = ARM64Registers::X0;
constexpr RegisterID Arg1 = ARM64Registers::X1;
constexpr RegisterID Arg2 = ARM64Registers::X2;
constexpr RegisterID Arg3 = ARM64Registers::X3;
constexpr RegisterID ReturnReg = ARM64Registers::X0;

constexpr FPRegisterID FPArg0 = ARM64Registers::Q0;
constexpr FPRegisterID FPArg1 = ARM64Registers::Q1;
constexpr FPRegisterID FPArg2 = ARM64Registers::Q2;
constexpr FPRegisterID FPArg3 = ARM64Registers::Q3;
constexpr FPRegisterID FPReturnReg = ARM64Registers::Q0;

// Scratch registers available inside CompileFramed bodies (saved/restored by prologue/epilogue).
// IP0 (X16) / IP1 (X17) are FMacroAssemblerARM64's dataTempRegister / memoryTempRegister; X18 is platform-reserved.
constexpr RegisterID Temp0 = ARM64Registers::X19;
constexpr RegisterID Temp1 = ARM64Registers::X20;
constexpr RegisterID Temp2 = ARM64Registers::X21;
constexpr RegisterID Temp3 = ARM64Registers::X22;
constexpr RegisterID Temp4 = ARM64Registers::X23;
constexpr RegisterID Temp5 = ARM64Registers::X24;
constexpr RegisterID Temp6 = ARM64Registers::X25;
constexpr RegisterID Temp7 = ARM64Registers::X26;

constexpr FPRegisterID FPTemp0 = ARM64Registers::Q8;
constexpr FPRegisterID FPTemp1 = ARM64Registers::Q9;
constexpr FPRegisterID FPTemp2 = ARM64Registers::Q10;
constexpr FPRegisterID FPTemp3 = ARM64Registers::Q11;

constexpr int64 Garbage64 = static_cast<int64>(0xDEADBEEFCAFEF00Dull);
constexpr int32 Garbage32 = static_cast<int32>(0xDEADBEEFu);

template <typename Signature>
class TCompiledFunction;

template <typename Ret, typename... Args>
class TCompiledFunction<Ret(Args...)>
{
public:
	TCompiledFunction() = default;

	explicit TCompiledFunction(FCodeRef InCode)
		: Code(MoveTemp(InCode))
	{
	}

	UE_DISABLE_UBSAN FORCENOINLINE Ret operator()(Args... InArgs) const
	{
		check(Code);
		return Code.Code().template DataLocation<Ret (*)(Args...)>()(InArgs...);
	}

	explicit operator bool() const { return static_cast<bool>(Code); }
	const FCodeRef& CodeRef() const { return Code; }

private:
	FCodeRef Code;
};

template <typename Signature, typename EmitFunctor>
TCompiledFunction<Signature> Compile(const char* Name, EmitFunctor&& Emit)
{
	FMasm Masm;
	Emit(Masm);
	FLinkBuffer LinkBuffer(Masm);
	return TCompiledFunction<Signature>(LinkBuffer.FinalizeCode(Name, false));
}

// Frame layout (all 16-byte aligned, 160 bytes total):
// [SP +   0.. 15] FP, LR
// [SP +  16.. 31] X19, X20
// [SP +  32.. 47] X21, X22
// [SP +  48.. 63] X23, X24
// [SP +  64.. 79] X25, X26
// [SP +  80.. 95] X27, X28
// [SP +  96..111] D8, D9
// [SP + 112..127] D10, D11
// [SP + 128..143] D12, D13
// [SP + 144..159] D14, D15
inline void EmitPrologue(FMasm& Masm)
{
	Masm.sub64(Imm32(160), ARM64Registers::SP);
	Masm.storePair64(ARM64Registers::FP, ARM64Registers::LR, ARM64Registers::SP, Imm32(0));
	Masm.move(ARM64Registers::SP, ARM64Registers::FP);
	Masm.storePair64(ARM64Registers::X19, ARM64Registers::X20, ARM64Registers::SP, Imm32(16));
	Masm.storePair64(ARM64Registers::X21, ARM64Registers::X22, ARM64Registers::SP, Imm32(32));
	Masm.storePair64(ARM64Registers::X23, ARM64Registers::X24, ARM64Registers::SP, Imm32(48));
	Masm.storePair64(ARM64Registers::X25, ARM64Registers::X26, ARM64Registers::SP, Imm32(64));
	Masm.storePair64(ARM64Registers::X27, ARM64Registers::X28, ARM64Registers::SP, Imm32(80));
	Masm.storePair64(ARM64Registers::Q8, ARM64Registers::Q9, ARM64Registers::SP, Imm32(96));
	Masm.storePair64(ARM64Registers::Q10, ARM64Registers::Q11, ARM64Registers::SP, Imm32(112));
	Masm.storePair64(ARM64Registers::Q12, ARM64Registers::Q13, ARM64Registers::SP, Imm32(128));
	Masm.storePair64(ARM64Registers::Q14, ARM64Registers::Q15, ARM64Registers::SP, Imm32(144));
}

inline void EmitEpilogue(FMasm& Masm)
{
	Masm.loadPair64(ARM64Registers::SP, Imm32(144), ARM64Registers::Q14, ARM64Registers::Q15);
	Masm.loadPair64(ARM64Registers::SP, Imm32(128), ARM64Registers::Q12, ARM64Registers::Q13);
	Masm.loadPair64(ARM64Registers::SP, Imm32(112), ARM64Registers::Q10, ARM64Registers::Q11);
	Masm.loadPair64(ARM64Registers::SP, Imm32(96), ARM64Registers::Q8, ARM64Registers::Q9);
	Masm.loadPair64(ARM64Registers::SP, Imm32(80), ARM64Registers::X27, ARM64Registers::X28);
	Masm.loadPair64(ARM64Registers::SP, Imm32(64), ARM64Registers::X25, ARM64Registers::X26);
	Masm.loadPair64(ARM64Registers::SP, Imm32(48), ARM64Registers::X23, ARM64Registers::X24);
	Masm.loadPair64(ARM64Registers::SP, Imm32(32), ARM64Registers::X21, ARM64Registers::X22);
	Masm.loadPair64(ARM64Registers::SP, Imm32(16), ARM64Registers::X19, ARM64Registers::X20);
	Masm.loadPair64(ARM64Registers::SP, Imm32(0), ARM64Registers::FP, ARM64Registers::LR);
	Masm.add64(Imm32(160), ARM64Registers::SP);
	Masm.ret();
}

template <typename Signature, typename EmitFunctor>
TCompiledFunction<Signature> CompileFramed(const char* Name, EmitFunctor&& Emit)
{
	return Compile<Signature>(Name, [&](FMasm& Masm) {
		EmitPrologue(Masm);
		Emit(Masm);
		EmitEpilogue(Masm);
	});
}

// ============================================================================
// Edge Value Tables & Reference Evaluators
// ============================================================================

inline TArrayView<const int32> Int32Edges()
{
	static const int32 Values[] = {
		0, 1, -1, 2, -2, 7, 15, 16, 31, 32, 127, 128, -128, -129,
		255, 256, -256, -257, 4095, 4096, 4097, -4095, -4096, -4097,
		0x7fff, -0x8000, 0xffff, 0x12345678, static_cast<int32>(0x87654321u),
		0x7fffffff, static_cast<int32>(0x80000000u),
	};
	return Values;
}

// ARM64 add/sub immediate boundaries: UInt12 (0..4095), UInt12<<12 (0x1000..0xfff000),
// negated forms, and unencodable immediates requiring temp materialization.
inline TArrayView<const int32> AddSubImm32Edges()
{
	static const int32 Values[] = {
		0, 1, -1, 4095, 4096, 4097, -4095, -4096, -4097,
		0xfff000, -0xfff000, 0x12345678, 0x7fffffff, static_cast<int32>(0x80000000u),
	};
	return Values;
}

// ARM64 logical bitmask immediates: encodable bitmasks + unencodable values forcing temp materialization.
inline TArrayView<const int32> LogicImm32Edges()
{
	static const int32 Values[] = {
		0, 1, -1, 0x7f, 0x80, 0xff, 0xff00, 0x55555555, static_cast<int32>(0xaaaaaaaaU),
		0x0f0f0f0f, static_cast<int32>(0x80000000u), 0x7fffffff,
		0x5, 0x12345678, static_cast<int32>(0xdeadbeefu),
	};
	return Values;
}

inline TArrayView<const int64> Int64Edges()
{
	static const int64 Values[] = {
		0, 1, -1, 42, -42, 4095, 4096, 4097, -4096, -4097,
		0x7fffffffLL, static_cast<int64>(0x80000000u), -0x80000000LL,
		0x0000000100000000LL, 0x0000ffff00000000LL,
		static_cast<int64>(0xffff00000000000full),
		0x123456789abcdef0LL, static_cast<int64>(0xdeadbeefcafef00dull),
		std::numeric_limits<int64>::max(), std::numeric_limits<int64>::min(),
	};
	return Values;
}

inline TArrayView<const int64> LogicImm64Edges()
{
	static const int64 Values[] = {
		0, 1, -1, 0xff, 0x5555555555555555LL, 0x0f0f0f0f0f0f0f0fLL,
		static_cast<int64>(0xffff00000000000full), // encodable bitmask (Verse NonCellTagMask)
		static_cast<int64>(0x8000000000000000ull), 0x7fffffffffffffffLL,
		0x5, 0x123456789abcdef0LL, static_cast<int64>(0xdeadbeefcafef00dull),
	};
	return Values;
}

inline TArrayView<const double> DoubleEdges()
{
	static const double Values[] = {
		0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 42.25, -42.75,
		2147483647.0, -2147483648.0, 4294967295.0, 1e12, -1e12,
		std::numeric_limits<double>::infinity(),
		-std::numeric_limits<double>::infinity(),
		std::numeric_limits<double>::quiet_NaN(),
	};
	return Values;
}

inline TArrayView<const float> FloatEdges()
{
	static const float Values[] = {
		0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 1.5f, -1.5f, 2.5f, -2.5f, 42.25f, -42.75f,
		16777215.0f, -16777216.0f, 1e10f, -1e10f,
		std::numeric_limits<float>::infinity(),
		-std::numeric_limits<float>::infinity(),
		std::numeric_limits<float>::quiet_NaN(),
	};
	return Values;
}

inline bool EqualDoubleBits(double A, double B)
{
	if (std::isnan(A) && std::isnan(B))
	{
		return true;
	}
	uint64 BitsA = 0, BitsB = 0;
	FMemory::Memcpy(&BitsA, &A, sizeof(A));
	FMemory::Memcpy(&BitsB, &B, sizeof(B));
	return BitsA == BitsB;
}

inline bool EqualFloatBits(float A, float B)
{
	if (std::isnan(A) && std::isnan(B))
	{
		return true;
	}
	uint32 BitsA = 0, BitsB = 0;
	FMemory::Memcpy(&BitsA, &A, sizeof(A));
	FMemory::Memcpy(&BitsB, &B, sizeof(B));
	return BitsA == BitsB;
}

inline bool EvalRel32(ERelationalCondition Cond, int32 A, int32 B)
{
	uint32 UA = static_cast<uint32>(A), UB = static_cast<uint32>(B);
	switch (Cond)
	{
		case FMasm::Equal: return A == B;
		case FMasm::NotEqual: return A != B;
		case FMasm::Above: return UA > UB;
		case FMasm::AboveOrEqual: return UA >= UB;
		case FMasm::Below: return UA < UB;
		case FMasm::BelowOrEqual: return UA <= UB;
		case FMasm::GreaterThan: return A > B;
		case FMasm::GreaterThanOrEqual: return A >= B;
		case FMasm::LessThan: return A < B;
		case FMasm::LessThanOrEqual: return A <= B;
	}
	return false;
}

inline bool EvalRel64(ERelationalCondition Cond, int64 A, int64 B)
{
	uint64 UA = static_cast<uint64>(A), UB = static_cast<uint64>(B);
	switch (Cond)
	{
		case FMasm::Equal: return A == B;
		case FMasm::NotEqual: return A != B;
		case FMasm::Above: return UA > UB;
		case FMasm::AboveOrEqual: return UA >= UB;
		case FMasm::Below: return UA < UB;
		case FMasm::BelowOrEqual: return UA <= UB;
		case FMasm::GreaterThan: return A > B;
		case FMasm::GreaterThanOrEqual: return A >= B;
		case FMasm::LessThan: return A < B;
		case FMasm::LessThanOrEqual: return A <= B;
	}
	return false;
}

inline bool EvalRel8(ERelationalCondition Cond, uint8 A, uint8 B)
{
	if (FMasm::IsSigned(Cond))
	{
		return EvalRel32(Cond, static_cast<int8>(A), static_cast<int8>(B));
	}
	return EvalRel32(Cond, static_cast<int32>(A), static_cast<int32>(B));
}

inline bool EvalRel16(ERelationalCondition Cond, uint16 A, uint16 B)
{
	if (FMasm::IsSigned(Cond))
	{
		return EvalRel32(Cond, static_cast<int16>(A), static_cast<int16>(B));
	}
	return EvalRel32(Cond, static_cast<int32>(A), static_cast<int32>(B));
}

inline bool EvalDoubleCond(EDoubleCondition Cond, double A, double B)
{
	bool bUnordered = std::isnan(A) || std::isnan(B);
	switch (Cond)
	{
		case FMasm::DoubleEqualAndOrdered: return !bUnordered && A == B;
		case FMasm::DoubleNotEqualAndOrdered: return !bUnordered && A != B;
		case FMasm::DoubleGreaterThanAndOrdered: return !bUnordered && A > B;
		case FMasm::DoubleGreaterThanOrEqualAndOrdered: return !bUnordered && A >= B;
		case FMasm::DoubleLessThanAndOrdered: return !bUnordered && A < B;
		case FMasm::DoubleLessThanOrEqualAndOrdered: return !bUnordered && A <= B;
		case FMasm::DoubleEqualOrUnordered: return bUnordered || A == B;
		case FMasm::DoubleNotEqualOrUnordered: return bUnordered || A != B;
		case FMasm::DoubleGreaterThanOrUnordered: return bUnordered || A > B;
		case FMasm::DoubleGreaterThanOrEqualOrUnordered: return bUnordered || A >= B;
		case FMasm::DoubleLessThanOrUnordered: return bUnordered || A < B;
		case FMasm::DoubleLessThanOrEqualOrUnordered: return bUnordered || A <= B;
	}
	return false;
}

struct FArithFlags
{
	bool bZero = false;
	bool bSigned = false;
	bool bOverflow = false;
	bool bCarry = false;
};

inline bool EvalResultCond(EResultCondition Cond, const FArithFlags& F)
{
	switch (Cond)
	{
		case FMasm::Overflow: return F.bOverflow;
		case FMasm::Signed: return F.bSigned;
		case FMasm::PositiveOrZero: return !F.bSigned;
		case FMasm::Zero: return F.bZero;
		case FMasm::NonZero: return !F.bZero;
		case FMasm::Carry: return F.bCarry;
		case FMasm::Above: return !F.bCarry && !F.bZero;
		case FMasm::BelowOrEqual: return F.bCarry || F.bZero;
	}
	return false;
}

inline FArithFlags FlagsAdd32(int32 A, int32 B)
{
	uint32 UA = static_cast<uint32>(A), UB = static_cast<uint32>(B);
	uint64 Sum = static_cast<uint64>(UA) + static_cast<uint64>(UB);
	uint32 R = static_cast<uint32>(Sum);
	bool bOv = ((~(UA ^ UB)) & (UA ^ R) & 0x80000000u) != 0;
	return {R == 0, (R & 0x80000000u) != 0, bOv, Sum > 0xffffffffull};
}

inline FArithFlags FlagsSub32(int32 A, int32 B)
{
	uint32 UA = static_cast<uint32>(A), UB = static_cast<uint32>(B);
	uint32 R = UA - UB;
	bool bOv = (((UA ^ UB) & (UA ^ R)) & 0x80000000u) != 0;
	// JSC ResultCondition::Carry after sub means borrow (UA < UB).
	return {R == 0, (R & 0x80000000u) != 0, bOv, UA < UB};
}

inline FArithFlags FlagsAdd64(int64 A, int64 B)
{
	uint64 UA = static_cast<uint64>(A), UB = static_cast<uint64>(B);
	uint64 R = UA + UB;
	bool bOv = ((~(UA ^ UB)) & (UA ^ R) & (1ull << 63)) != 0;
	return {R == 0, (R & (1ull << 63)) != 0, bOv, R < UA};
}

inline FArithFlags FlagsSub64(int64 A, int64 B)
{
	uint64 UA = static_cast<uint64>(A), UB = static_cast<uint64>(B);
	uint64 R = UA - UB;
	bool bOv = (((UA ^ UB) & (UA ^ R)) & (1ull << 63)) != 0;
	return {R == 0, (R & (1ull << 63)) != 0, bOv, UA < UB};
}

inline TArrayView<const ERelationalCondition> AllRelConditions()
{
	static const ERelationalCondition Conds[] = {
		FMasm::Equal, FMasm::NotEqual, FMasm::Above, FMasm::AboveOrEqual,
		FMasm::Below, FMasm::BelowOrEqual, FMasm::GreaterThan,
		FMasm::GreaterThanOrEqual, FMasm::LessThan, FMasm::LessThanOrEqual,
	};
	return Conds;
}

inline TArrayView<const EResultCondition> AllTestConditions()
{
	static const EResultCondition Conds[] = {
		FMasm::Zero, FMasm::NonZero, FMasm::Signed, FMasm::PositiveOrZero,
	};
	return Conds;
}

inline TArrayView<const EResultCondition> AllArithConditions()
{
	static const EResultCondition Conds[] = {
		FMasm::Overflow, FMasm::Signed, FMasm::PositiveOrZero, FMasm::Zero, FMasm::NonZero, FMasm::Carry,
	};
	return Conds;
}

inline TArrayView<const EDoubleCondition> AllDoubleConditions()
{
	static const EDoubleCondition Conds[] = {
		FMasm::DoubleEqualAndOrdered, FMasm::DoubleNotEqualAndOrdered,
		FMasm::DoubleGreaterThanAndOrdered, FMasm::DoubleGreaterThanOrEqualAndOrdered,
		FMasm::DoubleLessThanAndOrdered, FMasm::DoubleLessThanOrEqualAndOrdered,
		FMasm::DoubleEqualOrUnordered, FMasm::DoubleNotEqualOrUnordered,
		FMasm::DoubleGreaterThanOrUnordered, FMasm::DoubleGreaterThanOrEqualOrUnordered,
		FMasm::DoubleLessThanOrUnordered, FMasm::DoubleLessThanOrEqualOrUnordered,
	};
	return Conds;
}

static int64 NativeAddHelper(int64 A, int64 B)
{
	return A * 3 + B;
}

static int64 NativeMulHelper(int64 A, int64 B)
{
	return A * B + 7;
}

inline uint32 BitReverse32(uint32 V)
{
	uint32 R = 0;
	for (int32 i = 0; i < 32; ++i)
	{
		R = (R << 1) | ((V >> i) & 1u);
	}
	return R;
}

inline uint64 BitReverse64(uint64 V)
{
	uint64 R = 0;
	for (int32 i = 0; i < 64; ++i)
	{
		R = (R << 1) | ((V >> i) & 1ull);
	}
	return R;
}

inline uint32 Clz32Ref(uint32 V)
{
	if (V == 0) return 32;
	uint32 N = 0;
	while ((V & 0x80000000u) == 0) { ++N; V <<= 1; }
	return N;
}

inline uint64 Clz64Ref(uint64 V)
{
	if (V == 0) return 64;
	uint64 N = 0;
	while ((V & (1ull << 63)) == 0) { ++N; V <<= 1; }
	return N;
}

inline uint32 Ctz32Ref(uint32 V)
{
	if (V == 0) return 32;
	uint32 N = 0;
	while ((V & 1u) == 0) { ++N; V >>= 1; }
	return N;
}

inline uint64 Ctz64Ref(uint64 V)
{
	if (V == 0) return 64;
	uint64 N = 0;
	while ((V & 1ull) == 0) { ++N; V >>= 1; }
	return N;
}

inline uint32 Popcnt64Ref(uint64 V)
{
	uint32 N = 0;
	while (V) { N += static_cast<uint32>(V & 1ull); V >>= 1; }
	return N;
}

} // namespace Verse::MasmARM64Test

// ============================================================================
// ARM64 Spec 1: Integer ALU (Add, Sub, Mul, Div, Neg, Bitwise, Shifted Ops)
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64ALUSpec,
	"VerseVMMacroAssembler.ARM64.ALU",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64ALUSpec)

void FVerseVMMacroAssemblerARM64ALUSpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Add and Sub (32-bit, 64-bit, 8-bit, Carry/Borrow, Immediate Boundaries, Aliasing)", [this]()
	{
		It("add32 register, immediate (UInt12/shifted/materialized), and memory forms", [this]()
		{
			auto FnReg3 = CompileFramed<uint32(uint32, uint32)>("add32_3r", [](FMasm& M) { M.add32(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			auto FnReg2 = CompileFramed<uint32(uint32, uint32)>("add32_2r", [](FMasm& M) { M.add32(Arg1, Arg0); });
			auto FnAlias = CompileFramed<uint32(uint32)>("add32_alias", [](FMasm& M) { M.add32(Arg0, Arg0, Arg0); });
			for (int32 A : Int32Edges())
			{
				TestEqual(TEXT("add32 alias"), FnAlias(static_cast<uint32>(A)), static_cast<uint32>(A) + static_cast<uint32>(A));
				for (int32 B : AddSubImm32Edges())
				{
					uint32 Exp = static_cast<uint32>(A) + static_cast<uint32>(B);
					TestEqual(TEXT("add32(a,b,d)"), FnReg3(static_cast<uint32>(A), static_cast<uint32>(B)), Exp);
					TestEqual(TEXT("add32(s,d)"), FnReg2(static_cast<uint32>(A), static_cast<uint32>(B)), Exp);
				}
			}

			for (int32 Imm : AddSubImm32Edges())
			{
				auto FnImm2 = CompileFramed<uint32(uint32)>("add32_i2", [Imm](FMasm& M) { M.add32(Imm32(Imm), Arg0); });
				auto FnImm3 = CompileFramed<uint32(uint32)>("add32_i3", [Imm](FMasm& M) { M.add32(Imm32(Imm), Arg0, Temp0); M.move(Temp0, ReturnReg); });
				auto FnImmAddr = CompileFramed<void(uint32*)>("add32_ia", [Imm](FMasm& M) { M.add32(Imm32(Imm), Addr(Arg0, 0)); });
				uint32 AbsSlot = 0x12345678u;
				auto FnImmAbs = CompileFramed<void()>("add32_iabs", [Imm, &AbsSlot](FMasm& M) { M.add32(Imm32(Imm), Absolute(&AbsSlot)); });
				FnImmAbs();
				TestEqual(TEXT("add32(imm, Abs)"), AbsSlot, 0x12345678u + static_cast<uint32>(Imm));

				for (int32 A : AddSubImm32Edges())
				{
					uint32 Exp = static_cast<uint32>(A) + static_cast<uint32>(Imm);
					TestEqual(TEXT("add32(imm, d)"), FnImm2(static_cast<uint32>(A)), Exp);
					TestEqual(TEXT("add32(imm, s, d)"), FnImm3(static_cast<uint32>(A)), Exp);
					uint32 MemVal = static_cast<uint32>(A);
					FnImmAddr(&MemVal);
					TestEqual(TEXT("add32(imm, Addr)"), MemVal, Exp);
				}
			}

			uint32 AbsSrc = 0x11223344u;
			auto FnAddrSrc = CompileFramed<uint32(uint32*, uint32)>("add32_as", [](FMasm& M) { M.add32(Addr(Arg0, 4), Arg1); M.move(Arg1, ReturnReg); });
			auto FnAbsSrc = CompileFramed<uint32(uint32)>("add32_abss", [&AbsSrc](FMasm& M) { M.add32(Absolute(&AbsSrc), Arg0); });
			uint32 Pair[2] = {0, 0x55667788u};
			TestEqual(TEXT("add32(Addr, d)"), FnAddrSrc(Pair, 100u), 0x55667788u + 100u);
			TestEqual(TEXT("add32(Abs, d)"), FnAbsSrc(200u), 0x11223344u + 200u);
		});

		It("add32AndSetFlags, add8, addOneConditionally32", [this]()
		{
			auto FnFlags2 = CompileFramed<int32(int32)>("add32f2", [](FMasm& M) {
				M.add32AndSetFlags(Imm32(1), Arg0);
				M.setOnFlags(FMasm::Equal, ReturnReg);
			});
			auto FnFlags3 = CompileFramed<int32(int32)>("add32f3", [](FMasm& M) {
				M.add32AndSetFlags(Imm32(4097), Arg0, Temp0);
				M.addOneConditionally32(FMasm::Zero, Temp0, ReturnReg);
			});
			TestEqual(TEXT("add32AndSetFlags(-1+1==0)"), FnFlags2(-1), 1);
			TestEqual(TEXT("add32AndSetFlags(0+1==0)"), FnFlags2(0), 0);
			TestEqual(TEXT("add32AndSetFlags+cinc zero"), FnFlags3(-4097), 1);
			TestEqual(TEXT("add32AndSetFlags+cinc nonzero"), FnFlags3(3), 4100);

			uint8 Bytes[4] = {10, 250, 0, 0};
			auto FnAdd8 = CompileFramed<void(uint8*)>("add8_addr", [](FMasm& M) {
				M.add8(Imm32(10), Addr(Arg0, 1));
			});
			FnAdd8(Bytes);
			TestEqual(TEXT("add8 wraps byte"), Bytes[1], static_cast<uint8>(4));
			TestEqual(TEXT("add8 preserves neighbor"), Bytes[2], static_cast<uint8>(0));
		});

		It("add64 register, imm32, imm64, memory, FP-lane, add64AndSetFlags, addCarry64, addPtrNoFlags, addZeroExtend64, addSignExtend64", [this]()
		{
			auto Fn3 = CompileFramed<uint64(uint64, uint64)>("add64_3", [](FMasm& M) { M.add64(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			auto Fn2 = CompileFramed<uint64(uint64, uint64)>("add64_2", [](FMasm& M) { M.add64(Arg1, Arg0); });
			auto FnZExt = CompileFramed<uint64(uint64, uint64)>("addZExt64", [](FMasm& M) { M.addZeroExtend64(Arg0, Arg1, ReturnReg); });
			auto FnSExt = CompileFramed<uint64(uint64, uint64)>("addSExt64", [](FMasm& M) { M.addSignExtend64(Arg0, Arg1, ReturnReg); });
			auto FnNoFlags = CompileFramed<uint64(uint64)>("addPtrNF", [](FMasm& M) { M.addPtrNoFlags(Imm32(4097), Arg0); });
			for (int64 A : Int64Edges())
			{
				TestEqual(TEXT("addPtrNoFlags"), FnNoFlags(static_cast<uint64>(A)), static_cast<uint64>(A) + 4097ull);
				for (int64 B : Int64Edges())
				{
					uint64 UA = static_cast<uint64>(A), UB = static_cast<uint64>(B);
					TestEqual(TEXT("add64 3r"), Fn3(UA, UB), UA + UB);
					TestEqual(TEXT("add64 2r"), Fn2(UA, UB), UA + UB);
					TestEqual(TEXT("addZeroExtend64"), FnZExt(UA, UB), UA + static_cast<uint64>(static_cast<uint32>(UB)));
					TestEqual(TEXT("addSignExtend64"), FnSExt(UA, UB), UA + static_cast<uint64>(static_cast<int64>(static_cast<int32>(UB))));
				}
			}

			for (int32 Imm : AddSubImm32Edges())
			{
				auto FnI2 = CompileFramed<uint64(uint64)>("add64_i32_2", [Imm](FMasm& M) { M.add64(Imm32(Imm), Arg0); });
				auto FnI3 = CompileFramed<uint64(uint64)>("add64_i32_3", [Imm](FMasm& M) { M.add64(Imm32(Imm), Arg0, Temp0); M.move(Temp0, ReturnReg); });
				TestEqual(TEXT("add64(i32,d)"), FnI2(1000ull), 1000ull + static_cast<uint64>(static_cast<int64>(Imm)));
				TestEqual(TEXT("add64(i32,s,d)"), FnI3(1000ull), 1000ull + static_cast<uint64>(static_cast<int64>(Imm)));
			}

			for (int64 Imm : Int64Edges())
			{
				auto FnI64_2 = CompileFramed<uint64(uint64)>("add64_i64_2", [Imm](FMasm& M) { M.add64(Imm64(Imm), Arg0); });
				auto FnI64_3 = CompileFramed<uint64(uint64)>("add64_i64_3", [Imm](FMasm& M) { M.add64(Imm64(Imm), Arg0, Temp0); M.move(Temp0, ReturnReg); });
				TestEqual(TEXT("add64(i64,d)"), FnI64_2(0x100ull), 0x100ull + static_cast<uint64>(Imm));
				TestEqual(TEXT("add64(i64,s,d)"), FnI64_3(0x100ull), 0x100ull + static_cast<uint64>(Imm));
			}

			uint64 MemSlot = 500ull;
			uint64 AbsSlot = 700ull;
			auto FnMem = CompileFramed<uint64(uint64*, uint64)>("add64_mem", [&AbsSlot](FMasm& M) {
				M.add64(Imm32(4097), Addr(Arg0, 0));
				M.add64(Imm32(13), Absolute(&AbsSlot));
				M.add64(Arg1, Addr(Arg0, 0));
				M.move(Imm64(0), Temp0);
				M.add64(Addr(Arg0, 0), Temp0);
				M.add64(Absolute(&AbsSlot), Temp0);
				M.move(Temp0, ReturnReg);
			});
			TestEqual(TEXT("add64 mem forms"), FnMem(&MemSlot, 20ull), (500ull + 4097ull + 20ull) + (700ull + 13ull));

			// 128-bit addition using add64AndSetFlags + addCarry64 + setCarry
			auto FnAdd128 = CompileFramed<uint64(uint64, uint64, uint64, uint64)>("add128", [](FMasm& M) {
				M.add64AndSetFlags(Arg0, Arg1, Temp0);
				M.addCarry64(Arg2, Arg3, ReturnReg);
			});
			TestEqual(TEXT("addCarry64 with carry"), FnAdd128(0xffffffffffffffffull, 1ull, 10ull, 20ull), 31ull);
			TestEqual(TEXT("addCarry64 without carry"), FnAdd128(5ull, 6ull, 10ull, 20ull), 30ull);

			auto FnSetCarry = CompileFramed<uint32(uint64, uint64)>("setCarry", [](FMasm& M) {
				M.add64AndSetFlags(Arg0, Arg1, Temp0);
				M.setCarry(ReturnReg);
			});
			TestEqual(TEXT("setCarry true"), FnSetCarry(0xffffffffffffffffull, 1ull), 1u);
			TestEqual(TEXT("setCarry false"), FnSetCarry(1ull, 2ull), 0u);

			// FP-register 64-bit integer add64(FP, FP, FP) & sub64(FP, FP, FP)
			auto FnFPAddSub = CompileFramed<uint64(uint64, uint64, uint64)>("fp_addsub64", [](FMasm& M) {
				M.move64ToDouble(Arg0, FPTemp0);
				M.move64ToDouble(Arg1, FPTemp1);
				M.move64ToDouble(Arg2, FPTemp2);
				M.add64(FPTemp0, FPTemp1, FPTemp3);
				M.sub64(FPTemp3, FPTemp2, FPTemp3);
				M.moveDoubleTo64(FPTemp3, ReturnReg);
			});
			TestEqual(TEXT("FP add64/sub64"), FnFPAddSub(100ull, 250ull, 75ull), 275ull);
		});

		It("sub32, sub64, sub64AndSetFlags, subBorrow64", [this]()
		{
			auto FnSub32_2 = CompileFramed<uint32(uint32, uint32)>("sub32_2", [](FMasm& M) { M.sub32(Arg1, Arg0); });
			auto FnSub32_3 = CompileFramed<uint32(uint32, uint32)>("sub32_3", [](FMasm& M) { M.sub32(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			auto FnSub64_2 = CompileFramed<uint64(uint64, uint64)>("sub64_2", [](FMasm& M) { M.sub64(Arg1, Arg0); });
			auto FnSub64_3 = CompileFramed<uint64(uint64, uint64)>("sub64_3", [](FMasm& M) { M.sub64(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			for (int32 A : AddSubImm32Edges())
			{
				for (int32 B : AddSubImm32Edges())
				{
					uint32 Exp32 = static_cast<uint32>(A) - static_cast<uint32>(B);
					TestEqual(TEXT("sub32 2r"), FnSub32_2(static_cast<uint32>(A), static_cast<uint32>(B)), Exp32);
					TestEqual(TEXT("sub32 3r"), FnSub32_3(static_cast<uint32>(A), static_cast<uint32>(B)), Exp32);
				}
			}
			for (int64 A : Int64Edges())
			{
				for (int64 B : Int64Edges())
				{
					uint64 Exp64 = static_cast<uint64>(A) - static_cast<uint64>(B);
					TestEqual(TEXT("sub64 2r"), FnSub64_2(static_cast<uint64>(A), static_cast<uint64>(B)), Exp64);
					TestEqual(TEXT("sub64 3r"), FnSub64_3(static_cast<uint64>(A), static_cast<uint64>(B)), Exp64);
				}
			}

			for (int32 Imm : AddSubImm32Edges())
			{
				auto Fn32I2 = CompileFramed<uint32(uint32)>("sub32_i2", [Imm](FMasm& M) { M.sub32(Imm32(Imm), Arg0); });
				auto Fn32I3 = CompileFramed<uint32(uint32)>("sub32_i3", [Imm](FMasm& M) { M.sub32(Arg0, Imm32(Imm), Temp0); M.move(Temp0, ReturnReg); });
				auto Fn64I2 = CompileFramed<uint64(uint64)>("sub64_i2", [Imm](FMasm& M) { M.sub64(Imm32(Imm), Arg0); });
				auto Fn64I3 = CompileFramed<uint64(uint64)>("sub64_i3", [Imm](FMasm& M) { M.sub64(Arg0, Imm32(Imm), Temp0); M.move(Temp0, ReturnReg); });
				TestEqual(TEXT("sub32(i,d)"), Fn32I2(500u), 500u - static_cast<uint32>(Imm));
				TestEqual(TEXT("sub32(s,i,d)"), Fn32I3(500u), 500u - static_cast<uint32>(Imm));
				TestEqual(TEXT("sub64(i32,d)"), Fn64I2(500ull), 500ull - static_cast<uint64>(static_cast<int64>(Imm)));
				TestEqual(TEXT("sub64(s,i32,d)"), Fn64I3(500ull), 500ull - static_cast<uint64>(static_cast<int64>(Imm)));
			}

			for (int64 Imm : Int64Edges())
			{
				auto Fn64I64_2 = CompileFramed<uint64(uint64)>("sub64_i64_2", [Imm](FMasm& M) { M.sub64(Imm64(Imm), Arg0); });
				auto Fn64I64_3 = CompileFramed<uint64(uint64)>("sub64_i64_3", [Imm](FMasm& M) { M.sub64(Arg0, Imm64(Imm), Temp0); M.move(Temp0, ReturnReg); });
				TestEqual(TEXT("sub64(i64,d)"), Fn64I64_2(1234ull), 1234ull - static_cast<uint64>(Imm));
				TestEqual(TEXT("sub64(s,i64,d)"), Fn64I64_3(1234ull), 1234ull - static_cast<uint64>(Imm));
			}

			uint32 MemSlot = 1000u, AbsSlot = 2000u;
			auto FnSubMem = CompileFramed<uint32(uint32*)>("sub32_mem", [&AbsSlot](FMasm& M) {
				M.sub32(Imm32(4097), Addr(Arg0, 0));
				M.sub32(Imm32(123), Absolute(&AbsSlot));
				M.move(Imm32(5000), Temp0);
				M.sub32(Addr(Arg0, 0), Temp0);
				M.move(Temp0, ReturnReg);
			});
			TestEqual(TEXT("sub32 mem"), FnSubMem(&MemSlot), 5000u - (1000u - 4097u));
			TestEqual(TEXT("sub32 abs"), AbsSlot, 2000u - 123u);

			auto FnSub128 = CompileFramed<uint64(uint64, uint64, uint64, uint64)>("sub128", [](FMasm& M) {
				M.sub64AndSetFlags(Arg0, Arg1, Temp0);
				M.subBorrow64(Arg2, Arg3, ReturnReg);
			});
			TestEqual(TEXT("subBorrow64 with borrow"), FnSub128(0ull, 1ull, 10ull, 3ull), 6ull);
			TestEqual(TEXT("subBorrow64 without borrow"), FnSub128(5ull, 1ull, 10ull, 3ull), 7ull);
		});
	});

	Describe("Mul, Multiply-Accumulate, Div, and Neg", [this]()
	{
		It("mul32, mul64, mulHigh32/64, uMulHigh32/64, multiplySignExtend32, multiplyZeroExtend32", [this]()
		{
			auto FnMul32_3 = CompileFramed<uint32(uint32, uint32)>("mul32_3", [](FMasm& M) { M.mul32(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			auto FnMul32_2 = CompileFramed<uint32(uint32, uint32)>("mul32_2", [](FMasm& M) { M.mul32(Arg1, Arg0); });
			auto FnMul32_I = CompileFramed<uint32(uint32)>("mul32_i", [](FMasm& M) { M.mul32(Imm32(-37), Arg0, ReturnReg); });
			auto FnMul64_3 = CompileFramed<uint64(uint64, uint64)>("mul64_3", [](FMasm& M) { M.mul64(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			auto FnMul64_2 = CompileFramed<uint64(uint64, uint64)>("mul64_2", [](FMasm& M) { M.mul64(Arg1, Arg0); });
			auto FnMulHi32 = CompileFramed<int32(int32, int32)>("mulHi32", [](FMasm& M) { M.mulHigh32(Arg0, Arg1, ReturnReg); });
			auto FnUMulHi32 = CompileFramed<uint32(uint32, uint32)>("umulHi32", [](FMasm& M) { M.uMulHigh32(Arg0, Arg1, ReturnReg); });
			auto FnMulHi64 = CompileFramed<int64(int64, int64)>("mulHi64", [](FMasm& M) { M.mulHigh64(Arg0, Arg1, ReturnReg); });
			auto FnUMulHi64 = CompileFramed<uint64(uint64, uint64)>("umulHi64", [](FMasm& M) { M.uMulHigh64(Arg0, Arg1, ReturnReg); });
			auto FnSMull = CompileFramed<int64(int32, int32)>("smull", [](FMasm& M) { M.multiplySignExtend32(Arg0, Arg1, ReturnReg); });
			auto FnUMull = CompileFramed<uint64(uint32, uint32)>("umull", [](FMasm& M) { M.multiplyZeroExtend32(Arg0, Arg1, ReturnReg); });

			for (int32 A : AddSubImm32Edges())
			{
				TestEqual(TEXT("mul32 imm"), FnMul32_I(static_cast<uint32>(A)), static_cast<uint32>(A) * static_cast<uint32>(-37));
				for (int32 B : AddSubImm32Edges())
				{
					uint32 UA = static_cast<uint32>(A), UB = static_cast<uint32>(B);
					TestEqual(TEXT("mul32 3r"), FnMul32_3(UA, UB), UA * UB);
					TestEqual(TEXT("mul32 2r"), FnMul32_2(UA, UB), UA * UB);
					TestEqual(TEXT("mulHigh32"), FnMulHi32(A, B), static_cast<int32>((static_cast<int64>(A) * static_cast<int64>(B)) >> 32));
					TestEqual(TEXT("uMulHigh32"), FnUMulHi32(UA, UB), static_cast<uint32>((static_cast<uint64>(UA) * static_cast<uint64>(UB)) >> 32));
					TestEqual(TEXT("multiplySignExtend32"), FnSMull(A, B), static_cast<int64>(A) * static_cast<int64>(B));
					TestEqual(TEXT("multiplyZeroExtend32"), FnUMull(UA, UB), static_cast<uint64>(UA) * static_cast<uint64>(UB));
				}
			}

			TestEqual(TEXT("mul64 3r"), FnMul64_3(0x100000003ull, 0x200000005ull), 0x100000003ull * 0x200000005ull);
			TestEqual(TEXT("mul64 2r"), FnMul64_2(0x100000003ull, 0x200000005ull), 0x100000003ull * 0x200000005ull);
			TestEqual(TEXT("mulHigh64"), FnMulHi64(0x100000000LL, -0x100000000LL), -1LL);
			TestEqual(TEXT("uMulHigh64"), FnUMulHi64(0xffffffffffffffffull, 0xffffffffffffffffull), 0xfffffffffffffffeull);
		});

		It("multiplyAdd/Sub/Neg (32, 64, SignExtend32, ZeroExtend32)", [this]()
		{
			auto FnMAdd32 = CompileFramed<uint32(uint32, uint32, uint32)>("madd32", [](FMasm& M) { M.multiplyAdd32(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnMSub32 = CompileFramed<uint32(uint32, uint32, uint32)>("msub32", [](FMasm& M) { M.multiplySub32(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnMNeg32 = CompileFramed<uint32(uint32, uint32)>("mneg32", [](FMasm& M) { M.multiplyNeg32(Arg0, Arg1, ReturnReg); });
			auto FnMAdd64 = CompileFramed<uint64(uint64, uint64, uint64)>("madd64", [](FMasm& M) { M.multiplyAdd64(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnMSub64 = CompileFramed<uint64(uint64, uint64, uint64)>("msub64", [](FMasm& M) { M.multiplySub64(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnMNeg64 = CompileFramed<uint64(uint64, uint64)>("mneg64", [](FMasm& M) { M.multiplyNeg64(Arg0, Arg1, ReturnReg); });
			auto FnSMAdd = CompileFramed<int64(int32, int32, int64)>("smadd", [](FMasm& M) { M.multiplyAddSignExtend32(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnUMAdd = CompileFramed<uint64(uint32, uint32, uint64)>("umadd", [](FMasm& M) { M.multiplyAddZeroExtend32(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnSMSub = CompileFramed<int64(int32, int32, int64)>("smsub", [](FMasm& M) { M.multiplySubSignExtend32(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnUMSub = CompileFramed<uint64(uint32, uint32, uint64)>("umsub", [](FMasm& M) { M.multiplySubZeroExtend32(Arg0, Arg1, Arg2, ReturnReg); });
			auto FnSMNeg = CompileFramed<int64(int32, int32)>("smneg", [](FMasm& M) { M.multiplyNegSignExtend32(Arg0, Arg1, ReturnReg); });
			auto FnUMNeg = CompileFramed<uint64(uint32, uint32)>("umneg", [](FMasm& M) { M.multiplyNegZeroExtend32(Arg0, Arg1, ReturnReg); });

			TestEqual(TEXT("multiplyAdd32"), FnMAdd32(7u, 9u, 100u), 163u);
			TestEqual(TEXT("multiplySub32"), FnMSub32(7u, 9u, 100u), 37u);
			TestEqual(TEXT("multiplyNeg32"), FnMNeg32(7u, 9u), 0u - 63u);
			TestEqual(TEXT("multiplyAdd64"), FnMAdd64(7ull, 9ull, 100ull), 163ull);
			TestEqual(TEXT("multiplySub64"), FnMSub64(7ull, 9ull, 100ull), 37ull);
			TestEqual(TEXT("multiplyNeg64"), FnMNeg64(7ull, 9ull), 0ull - 63ull);
			TestEqual(TEXT("multiplyAddSignExtend32"), FnSMAdd(-3, 100000, 500000LL), 200000LL);
			TestEqual(TEXT("multiplyAddZeroExtend32"), FnUMAdd(0xffffffffu, 2u, 10ull), 0x1fffffffeULL + 10ull);
			TestEqual(TEXT("multiplySubSignExtend32"), FnSMSub(-3, 100000, 500000LL), 800000LL);
			TestEqual(TEXT("multiplySubZeroExtend32"), FnUMSub(10u, 20u, 500ull), 300ull);
			TestEqual(TEXT("multiplyNegSignExtend32"), FnSMNeg(-3, 100000), 300000LL);
			TestEqual(TEXT("multiplyNegZeroExtend32"), FnUMNeg(10u, 20u), 0ull - 200ull);
		});

		It("div32, div64, uDiv32, uDiv64, neg32, neg64", [this]()
		{
			auto FnSDiv32 = CompileFramed<int32(int32, int32)>("sdiv32", [](FMasm& M) { M.div32(Arg0, Arg1, ReturnReg); });
			auto FnUDiv32 = CompileFramed<uint32(uint32, uint32)>("udiv32", [](FMasm& M) { M.uDiv32(Arg0, Arg1, ReturnReg); });
			auto FnSDiv64 = CompileFramed<int64(int64, int64)>("sdiv64", [](FMasm& M) { M.div64(Arg0, Arg1, ReturnReg); });
			auto FnUDiv64 = CompileFramed<uint64(uint64, uint64)>("udiv64", [](FMasm& M) { M.uDiv64(Arg0, Arg1, ReturnReg); });
			// ARM64 SDIV/UDIV by 0 yields 0; INT_MIN / -1 yields INT_MIN (no trap!).
			TestEqual(TEXT("div32 normal"), FnSDiv32(-100, 7), -14);
			TestEqual(TEXT("div32 by 0"), FnSDiv32(42, 0), 0);
			TestEqual(TEXT("div32 INT_MIN/-1"), FnSDiv32(static_cast<int32>(0x80000000u), -1), static_cast<int32>(0x80000000u));
			TestEqual(TEXT("uDiv32 normal"), FnUDiv32(0xffffffffu, 10u), 0xffffffffu / 10u);
			TestEqual(TEXT("uDiv32 by 0"), FnUDiv32(42u, 0u), 0u);
			TestEqual(TEXT("div64 normal"), FnSDiv64(-100000000000LL, 7LL), -100000000000LL / 7LL);
			TestEqual(TEXT("div64 by 0"), FnSDiv64(42LL, 0LL), 0LL);
			TestEqual(TEXT("uDiv64 normal"), FnUDiv64(0xffffffffffffffffull, 10ull), 0xffffffffffffffffull / 10ull);
			TestEqual(TEXT("uDiv64 by 0"), FnUDiv64(42ull, 0ull), 0ull);

			auto FnNeg32_1 = CompileFramed<uint32(uint32)>("neg32_1", [](FMasm& M) { M.neg32(Arg0); });
			auto FnNeg32_2 = CompileFramed<uint32(uint32)>("neg32_2", [](FMasm& M) { M.neg32(Arg0, ReturnReg); });
			auto FnNeg64_1 = CompileFramed<uint64(uint64)>("neg64_1", [](FMasm& M) { M.neg64(Arg0); });
			auto FnNeg64_2 = CompileFramed<uint64(uint64)>("neg64_2", [](FMasm& M) { M.neg64(Arg0, ReturnReg); });
			for (int32 V : AddSubImm32Edges())
			{
				uint32 UV = static_cast<uint32>(V);
				TestEqual(TEXT("neg32 1r"), FnNeg32_1(UV), 0u - UV);
				TestEqual(TEXT("neg32 2r"), FnNeg32_2(UV), 0u - UV);
			}
			for (int64 V : Int64Edges())
			{
				uint64 UV = static_cast<uint64>(V);
				TestEqual(TEXT("neg64 1r"), FnNeg64_1(UV), 0ull - UV);
				TestEqual(TEXT("neg64 2r"), FnNeg64_2(UV), 0ull - UV);
			}
		});
	});

	Describe("Bitwise (And, Or, Xor, Not, OrNot, XorNot, Bitmask Immediate Boundaries)", [this]()
	{
		It("and32, and32AndSetFlags, and16, and64 (encodable & unencodable bitmask immediates)", [this]()
		{
			auto FnAnd32_2 = CompileFramed<uint32(uint32, uint32)>("and32_2", [](FMasm& M) { M.and32(Arg1, Arg0); });
			auto FnAnd32_3 = CompileFramed<uint32(uint32, uint32)>("and32_3", [](FMasm& M) { M.and32(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			auto FnAnd64_2 = CompileFramed<uint64(uint64, uint64)>("and64_2", [](FMasm& M) { M.and64(Arg1, Arg0); });
			auto FnAnd64_3 = CompileFramed<uint64(uint64, uint64)>("and64_3", [](FMasm& M) { M.and64(Arg0, Arg1, Temp0); M.move(Temp0, ReturnReg); });
			TestEqual(TEXT("and32 2r"), FnAnd32_2(0xf0f0f0f0u, 0x12345678u), 0x10305070u);
			TestEqual(TEXT("and32 3r"), FnAnd32_3(0xf0f0f0f0u, 0x12345678u), 0x10305070u);
			TestEqual(TEXT("and64 2r"), FnAnd64_2(0xffff00000000000full, 0x123456789abcdef0ull), 0x1234000000000000ull);
			TestEqual(TEXT("and64 3r"), FnAnd64_3(0xffff00000000000full, 0x123456789abcdef0ull), 0x1234000000000000ull);

			for (int32 Mask : LogicImm32Edges())
			{
				auto FnI2 = CompileFramed<uint32(uint32)>("and32_i2", [Mask](FMasm& M) { M.and32(Imm32(Mask), Arg0); });
				auto FnI3 = CompileFramed<uint32(uint32)>("and32_i3", [Mask](FMasm& M) { M.and32(Imm32(Mask), Arg0, Temp0); M.move(Temp0, ReturnReg); });
				auto FnF = CompileFramed<uint32(uint32)>("and32f", [Mask](FMasm& M) {
					M.and32AndSetFlags(Imm32(Mask), Arg0, Temp0);
					M.setOnFlags(FMasm::Equal, ReturnReg);
				});
				uint32 In = 0xdeadbeefu;
				uint32 Exp = In & static_cast<uint32>(Mask);
				TestEqual(TEXT("and32(i,d)"), FnI2(In), Exp);
				TestEqual(TEXT("and32(i,s,d)"), FnI3(In), Exp);
				TestEqual(TEXT("and32AndSetFlags"), FnF(In), Exp == 0 ? 1u : 0u);
			}

			for (int64 Mask : LogicImm64Edges())
			{
				auto Fn64I2 = CompileFramed<uint64(uint64)>("and64_i2", [Mask](FMasm& M) { M.and64(Imm64(Mask), Arg0); });
				auto Fn64I3 = CompileFramed<uint64(uint64)>("and64_i3", [Mask](FMasm& M) { M.and64(Imm64(Mask), Arg0, Temp0); M.move(Temp0, ReturnReg); });
				uint64 In = 0xdeadbeefcafef00dull;
				TestEqual(TEXT("and64(i64,d)"), Fn64I2(In), In & static_cast<uint64>(Mask));
				TestEqual(TEXT("and64(i64,s,d)"), Fn64I3(In), In & static_cast<uint64>(Mask));
			}

			uint32 Mem32 = 0x0f0f0f0fu;
			uint16 Mem16 = 0x0ff0u;
			auto FnAndMem = CompileFramed<uint32(uint32*, uint16*)>("and_mem", [](FMasm& M) {
				M.move(Imm32(static_cast<int32>(0x12345678u)), Temp0);
				M.and32(Addr(Arg0, 0), Temp0);
				M.and16(Addr(Arg1, 0), Temp0);
				M.move(Temp0, ReturnReg);
			});
			TestEqual(TEXT("and32/and16 Addr"), FnAndMem(&Mem32, &Mem16), (0x12345678u & 0x0f0f0f0fu) & 0x0ff0u);
		});

		It("or8, or16, or32, or64, xor32, xor64, not32, not64, orNot32/64, xorNot32/64", [this]()
		{
			for (int32 Mask : LogicImm32Edges())
			{
				auto FnOr32 = CompileFramed<uint32(uint32)>("or32_i", [Mask](FMasm& M) { M.or32(Imm32(Mask), Arg0, ReturnReg); });
				auto FnXor32 = CompileFramed<uint32(uint32)>("xor32_i", [Mask](FMasm& M) { M.xor32(Imm32(Mask), Arg0, ReturnReg); });
				uint32 In = 0x13579bdfu;
				TestEqual(TEXT("or32 imm"), FnOr32(In), In | static_cast<uint32>(Mask));
				TestEqual(TEXT("xor32 imm"), FnXor32(In), In ^ static_cast<uint32>(Mask));
			}
			for (int64 Mask : LogicImm64Edges())
			{
				auto FnOr64 = CompileFramed<uint64(uint64)>("or64_i", [Mask](FMasm& M) { M.or64(Imm64(Mask), Arg0, ReturnReg); });
				auto FnXor64 = CompileFramed<uint64(uint64)>("xor64_i", [Mask](FMasm& M) { M.xor64(Imm64(Mask), Arg0, ReturnReg); });
				uint64 In = 0x13579bdf2468ace0ull;
				TestEqual(TEXT("or64 imm"), FnOr64(In), In | static_cast<uint64>(Mask));
				TestEqual(TEXT("xor64 imm"), FnXor64(In), In ^ static_cast<uint64>(Mask));
			}

			uint8 B8 = 0x10;
			uint16 B16 = 0x0100;
			uint32 B32 = 0x00010000u;
			uint64 B64 = 0x100000000ull;
			auto FnMemLogic = CompileFramed<void(uint32*, uint64*)>("mem_logic", [&B8, &B16](FMasm& M) {
				M.or8(Imm32(0x05), Absolute(&B8));
				M.or16(Imm32(0x0023), Absolute(&B16));
				M.or32(Imm32(0x45), Addr(Arg0, 0));
				M.move(Imm64(0xffull), Temp0);
				M.xor64(Temp0, Addr(Arg1, 0));
			});
			FnMemLogic(&B32, &B64);
			TestEqual(TEXT("or8 abs"), B8, static_cast<uint8>(0x15));
			TestEqual(TEXT("or16 abs"), B16, static_cast<uint16>(0x0123));
			TestEqual(TEXT("or32 addr"), B32, 0x00010045u);
			TestEqual(TEXT("xor64 addr"), B64, 0x1000000ffull);

			auto FnNot = CompileFramed<uint64(uint64)>("not64", [](FMasm& M) { M.not64(Arg0, ReturnReg); });
			auto FnNot32 = CompileFramed<uint32(uint32)>("not32", [](FMasm& M) { M.not32(Arg0, ReturnReg); });
			auto FnOrNot32 = CompileFramed<uint32(uint32, uint32)>("orn32", [](FMasm& M) { M.orNot32(Arg0, Arg1, ReturnReg); });
			auto FnOrNot64 = CompileFramed<uint64(uint64, uint64)>("orn64", [](FMasm& M) { M.orNot64(Arg0, Arg1, ReturnReg); });
			auto FnXorNot32 = CompileFramed<uint32(uint32, uint32)>("eon32", [](FMasm& M) { M.xorNot32(Arg0, Arg1, ReturnReg); });
			auto FnXorNot64 = CompileFramed<uint64(uint64, uint64)>("eon64", [](FMasm& M) { M.xorNot64(Arg0, Arg1, ReturnReg); });
			TestEqual(TEXT("not32"), FnNot32(0x12345678u), ~0x12345678u);
			TestEqual(TEXT("not64"), FnNot(0x123456789abcdef0ull), ~0x123456789abcdef0ull);
			TestEqual(TEXT("orNot32"), FnOrNot32(0x12340000u, 0x00ff00ffu), 0x12340000u | ~0x00ff00ffu);
			TestEqual(TEXT("orNot64"), FnOrNot64(0x12340000ull, 0x00ff00ffull), 0x12340000ull | ~0x00ff00ffull);
			TestEqual(TEXT("xorNot32"), FnXorNot32(0x12345678u, 0x00ff00ffu), 0x12345678u ^ ~0x00ff00ffu);
			TestEqual(TEXT("xorNot64"), FnXorNot64(0x12345678ull, 0x00ff00ffull), 0x12345678ull ^ ~0x00ff00ffull);
		});

		It("shifted ALU operations (add/sub/and/or/xor/xorNot/clearBitsWithMask x Left/Right/UnsignedRight x 32/64)", [this]()
		{
			constexpr int32 Sh = 5;
			uint32 A32 = 0x12345678u, B32 = 0x87654321u;
			uint32 B32ASR = static_cast<uint32>(static_cast<int32>(B32) >> Sh);
			uint64 A64 = 0x123456789abcdef0ull, B64 = 0xfedcba9876543210ull;
			uint64 B64ASR = static_cast<uint64>(static_cast<int64>(B64) >> Sh);

			TestEqual(TEXT("addLeftShift32"), CompileFramed<uint32(uint32, uint32)>("als32", [](FMasm& M) { M.addLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 + (B32 << Sh));
			TestEqual(TEXT("addRightShift32"), CompileFramed<uint32(uint32, uint32)>("ars32", [](FMasm& M) { M.addRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 + B32ASR);
			TestEqual(TEXT("addUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("aurs32", [](FMasm& M) { M.addUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 + (B32 >> Sh));
			TestEqual(TEXT("addLeftShift64"), CompileFramed<uint64(uint64, uint64)>("als64", [](FMasm& M) { M.addLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 + (B64 << Sh));
			TestEqual(TEXT("addRightShift64"), CompileFramed<uint64(uint64, uint64)>("ars64", [](FMasm& M) { M.addRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 + B64ASR);
			TestEqual(TEXT("addUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("aurs64", [](FMasm& M) { M.addUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 + (B64 >> Sh));

			TestEqual(TEXT("subLeftShift32"), CompileFramed<uint32(uint32, uint32)>("sls32", [](FMasm& M) { M.subLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 - (B32 << Sh));
			TestEqual(TEXT("subRightShift32"), CompileFramed<uint32(uint32, uint32)>("srs32", [](FMasm& M) { M.subRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 - B32ASR);
			TestEqual(TEXT("subUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("surs32", [](FMasm& M) { M.subUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 - (B32 >> Sh));
			TestEqual(TEXT("subLeftShift64"), CompileFramed<uint64(uint64, uint64)>("sls64", [](FMasm& M) { M.subLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 - (B64 << Sh));
			TestEqual(TEXT("subRightShift64"), CompileFramed<uint64(uint64, uint64)>("srs64", [](FMasm& M) { M.subRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 - B64ASR);
			TestEqual(TEXT("subUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("surs64", [](FMasm& M) { M.subUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 - (B64 >> Sh));

			TestEqual(TEXT("andLeftShift32"), CompileFramed<uint32(uint32, uint32)>("anls32", [](FMasm& M) { M.andLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 & (B32 << Sh));
			TestEqual(TEXT("andRightShift32"), CompileFramed<uint32(uint32, uint32)>("anrs32", [](FMasm& M) { M.andRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 & B32ASR);
			TestEqual(TEXT("andUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("anurs32", [](FMasm& M) { M.andUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 & (B32 >> Sh));
			TestEqual(TEXT("andLeftShift64"), CompileFramed<uint64(uint64, uint64)>("anls64", [](FMasm& M) { M.andLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 & (B64 << Sh));
			TestEqual(TEXT("andRightShift64"), CompileFramed<uint64(uint64, uint64)>("anrs64", [](FMasm& M) { M.andRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 & B64ASR);
			TestEqual(TEXT("andUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("anurs64", [](FMasm& M) { M.andUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 & (B64 >> Sh));

			TestEqual(TEXT("orLeftShift32"), CompileFramed<uint32(uint32, uint32)>("ols32", [](FMasm& M) { M.orLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 | (B32 << Sh));
			TestEqual(TEXT("orRightShift32"), CompileFramed<uint32(uint32, uint32)>("ors32", [](FMasm& M) { M.orRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 | B32ASR);
			TestEqual(TEXT("orUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("ours32", [](FMasm& M) { M.orUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 | (B32 >> Sh));
			TestEqual(TEXT("orLeftShift64"), CompileFramed<uint64(uint64, uint64)>("ols64", [](FMasm& M) { M.orLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 | (B64 << Sh));
			TestEqual(TEXT("orRightShift64"), CompileFramed<uint64(uint64, uint64)>("ors64", [](FMasm& M) { M.orRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 | B64ASR);
			TestEqual(TEXT("orUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("ours64", [](FMasm& M) { M.orUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 | (B64 >> Sh));

			TestEqual(TEXT("xorLeftShift32"), CompileFramed<uint32(uint32, uint32)>("xls32", [](FMasm& M) { M.xorLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 ^ (B32 << Sh));
			TestEqual(TEXT("xorRightShift32"), CompileFramed<uint32(uint32, uint32)>("xrs32", [](FMasm& M) { M.xorRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 ^ B32ASR);
			TestEqual(TEXT("xorUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("xurs32", [](FMasm& M) { M.xorUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 ^ (B32 >> Sh));
			TestEqual(TEXT("xorLeftShift64"), CompileFramed<uint64(uint64, uint64)>("xls64", [](FMasm& M) { M.xorLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 ^ (B64 << Sh));
			TestEqual(TEXT("xorRightShift64"), CompileFramed<uint64(uint64, uint64)>("xrs64", [](FMasm& M) { M.xorRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 ^ B64ASR);
			TestEqual(TEXT("xorUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("xurs64", [](FMasm& M) { M.xorUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 ^ (B64 >> Sh));

			TestEqual(TEXT("xorNotLeftShift32"), CompileFramed<uint32(uint32, uint32)>("xnls32", [](FMasm& M) { M.xorNotLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 ^ ~(B32 << Sh));
			TestEqual(TEXT("xorNotRightShift32"), CompileFramed<uint32(uint32, uint32)>("xnrs32", [](FMasm& M) { M.xorNotRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 ^ ~B32ASR);
			TestEqual(TEXT("xorNotUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("xnurs32", [](FMasm& M) { M.xorNotUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 ^ ~(B32 >> Sh));
			TestEqual(TEXT("xorNotLeftShift64"), CompileFramed<uint64(uint64, uint64)>("xnls64", [](FMasm& M) { M.xorNotLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 ^ ~(B64 << Sh));
			TestEqual(TEXT("xorNotRightShift64"), CompileFramed<uint64(uint64, uint64)>("xnrs64", [](FMasm& M) { M.xorNotRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 ^ ~B64ASR);
			TestEqual(TEXT("xorNotUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("xnurs64", [](FMasm& M) { M.xorNotUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 ^ ~(B64 >> Sh));

			TestEqual(TEXT("clearBitsWithMask32"), CompileFramed<uint32(uint32, uint32)>("bic32", [](FMasm& M) { M.clearBitsWithMask32(Arg0, Arg1, ReturnReg); })(A32, B32), A32 & ~B32);
			TestEqual(TEXT("clearBitsWithMaskLeftShift32"), CompileFramed<uint32(uint32, uint32)>("bicls32", [](FMasm& M) { M.clearBitsWithMaskLeftShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 & ~(B32 << Sh));
			TestEqual(TEXT("clearBitsWithMaskRightShift32"), CompileFramed<uint32(uint32, uint32)>("bicrs32", [](FMasm& M) { M.clearBitsWithMaskRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 & ~B32ASR);
			TestEqual(TEXT("clearBitsWithMaskUnsignedRightShift32"), CompileFramed<uint32(uint32, uint32)>("bicurs32", [](FMasm& M) { M.clearBitsWithMaskUnsignedRightShift32(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A32, B32), A32 & ~(B32 >> Sh));
			TestEqual(TEXT("clearBitsWithMask64"), CompileFramed<uint64(uint64, uint64)>("bic64", [](FMasm& M) { M.clearBitsWithMask64(Arg0, Arg1, ReturnReg); })(A64, B64), A64 & ~B64);
			TestEqual(TEXT("clearBitsWithMaskLeftShift64"), CompileFramed<uint64(uint64, uint64)>("bicls64", [](FMasm& M) { M.clearBitsWithMaskLeftShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 & ~(B64 << Sh));
			TestEqual(TEXT("clearBitsWithMaskRightShift64"), CompileFramed<uint64(uint64, uint64)>("bicrs64", [](FMasm& M) { M.clearBitsWithMaskRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 & ~B64ASR);
			TestEqual(TEXT("clearBitsWithMaskUnsignedRightShift64"), CompileFramed<uint64(uint64, uint64)>("bicurs64", [](FMasm& M) { M.clearBitsWithMaskUnsignedRightShift64(Arg0, Arg1, Imm32(Sh), ReturnReg); })(A64, B64), A64 & ~(B64 >> Sh));
		});
	});
}


// ============================================================================
// ARM64 Spec 2: Shifts, Rotates, Bitfields, Bit-Counts, Extends, Moves, Swap
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64BitsAndMovesSpec,
	"VerseVMMacroAssembler.ARM64.BitsAndMoves",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64BitsAndMovesSpec)

void FVerseVMMacroAssemblerARM64BitsAndMovesSpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Shifts and Rotates", [this]()
	{
		It("lshift32/64, rshift32/64, urshift32/64, rotateRight32/64 (reg, imm, mem, masked counts >= width)", [this]()
		{
			auto FnLsh32 = CompileFramed<uint32(uint32, uint32)>("lsh32", [](FMasm& M) { M.lshift32(Arg0, Arg1, ReturnReg); });
			auto FnRsh32 = CompileFramed<int32(int32, uint32)>("rsh32", [](FMasm& M) { M.rshift32(Arg0, Arg1, ReturnReg); });
			auto FnUrsh32 = CompileFramed<uint32(uint32, uint32)>("ursh32", [](FMasm& M) { M.urshift32(Arg0, Arg1, ReturnReg); });
			auto FnRor32 = CompileFramed<uint32(uint32, uint32)>("ror32", [](FMasm& M) { M.rotateRight32(Arg0, Arg1, ReturnReg); });

			auto FnLsh64 = CompileFramed<uint64(uint64, uint64)>("lsh64", [](FMasm& M) { M.lshift64(Arg0, Arg1, ReturnReg); });
			auto FnRsh64 = CompileFramed<int64(int64, uint64)>("rsh64", [](FMasm& M) { M.rshift64(Arg0, Arg1, ReturnReg); });
			auto FnUrsh64 = CompileFramed<uint64(uint64, uint64)>("ursh64", [](FMasm& M) { M.urshift64(Arg0, Arg1, ReturnReg); });
			auto FnRor64 = CompileFramed<uint64(uint64, uint64)>("ror64", [](FMasm& M) { M.rotateRight64(Arg0, Arg1, ReturnReg); });

			static const uint32 ShiftCounts[] = {0, 1, 7, 15, 31, 32, 33, 63, 64, 65};
			uint32 V32 = 0x81234567u;
			uint64 V64 = 0x8123456789abcdefull;
			for (uint32 C : ShiftCounts)
			{
				uint32 C32 = C & 31u;
				uint32 C64 = C & 63u;
				TestEqual(TEXT("lshift32 reg"), FnLsh32(V32, C), V32 << C32);
				TestEqual(TEXT("rshift32 reg"), FnRsh32(static_cast<int32>(V32), C), static_cast<int32>(V32) >> C32);
				TestEqual(TEXT("urshift32 reg"), FnUrsh32(V32, C), V32 >> C32);
				TestEqual(TEXT("rotateRight32 reg"), FnRor32(V32, C), C32 ? ((V32 >> C32) | (V32 << (32 - C32))) : V32);

				TestEqual(TEXT("lshift64 reg"), FnLsh64(V64, C), V64 << C64);
				TestEqual(TEXT("rshift64 reg"), FnRsh64(static_cast<int64>(V64), C), static_cast<int64>(V64) >> C64);
				TestEqual(TEXT("urshift64 reg"), FnUrsh64(V64, C), V64 >> C64);
				TestEqual(TEXT("rotateRight64 reg"), FnRor64(V64, C), C64 ? ((V64 >> C64) | (V64 << (64 - C64))) : V64);
			}

			// Immediate & FAddress forms (including 0, 1, 31, 63)
			for (int32 Sh : {0, 1, 13, 31})
			{
				uint32 S = static_cast<uint32>(Sh);
				TestEqual(TEXT("lshift32 imm"), CompileFramed<uint32(uint32)>("lsh32i", [Sh](FMasm& M) { M.lshift32(Arg0, Imm32(Sh), ReturnReg); })(V32), V32 << S);
				TestEqual(TEXT("rshift32 imm"), CompileFramed<int32(int32)>("rsh32i", [Sh](FMasm& M) { M.rshift32(Arg0, Imm32(Sh), ReturnReg); })(static_cast<int32>(V32)), static_cast<int32>(V32) >> S);
				TestEqual(TEXT("urshift32 imm"), CompileFramed<uint32(uint32)>("ursh32i", [Sh](FMasm& M) { M.urshift32(Arg0, Imm32(Sh), ReturnReg); })(V32), V32 >> S);
				TestEqual(TEXT("rotateRight32 imm"), CompileFramed<uint32(uint32)>("ror32i", [Sh](FMasm& M) { M.rotateRight32(Arg0, Imm32(Sh), ReturnReg); })(V32), S ? ((V32 >> S) | (V32 << (32 - S))) : V32);
			}
			for (int32 Sh : {0, 1, 29, 63})
			{
				uint32 S = static_cast<uint32>(Sh);
				TestEqual(TEXT("lshift64 imm"), CompileFramed<uint64(uint64)>("lsh64i", [Sh](FMasm& M) { M.lshift64(Arg0, Imm32(Sh), ReturnReg); })(V64), V64 << S);
				TestEqual(TEXT("rshift64 imm"), CompileFramed<int64(int64)>("rsh64i", [Sh](FMasm& M) { M.rshift64(Arg0, Imm32(Sh), ReturnReg); })(static_cast<int64>(V64)), static_cast<int64>(V64) >> S);
				TestEqual(TEXT("urshift64 imm"), CompileFramed<uint64(uint64)>("ursh64i", [Sh](FMasm& M) { M.urshift64(Arg0, Imm32(Sh), ReturnReg); })(V64), V64 >> S);
				TestEqual(TEXT("rotateRight64 imm"), CompileFramed<uint64(uint64)>("ror64i", [Sh](FMasm& M) { M.rotateRight64(Arg0, Imm32(Sh), ReturnReg); })(V64), S ? ((V64 >> S) | (V64 << (64 - S))) : V64);
			}

			uint32 Mem32 = 0x12345678u;
			uint64 Mem64 = 0x123456789abcdef0ull;
			TestEqual(TEXT("lshift32(Addr)"), CompileFramed<uint32(uint32*, uint32)>("lsh32a", [](FMasm& M) { M.lshift32(Addr(Arg0, 0), Arg1, ReturnReg); })(&Mem32, 4u), Mem32 << 4u);
			TestEqual(TEXT("lshift64(Addr)"), CompileFramed<uint64(uint64*, uint64)>("lsh64a", [](FMasm& M) { M.lshift64(Addr(Arg0, 0), Arg1, ReturnReg); })(&Mem64, 8u), Mem64 << 8u);
		});
	});

	Describe("Bitfields, Bit-Counts, ByteSwap, ReverseBits", [this]()
	{
		It("extract/insert/clear bitfields and extractRegister (32 & 64)", [this]()
		{
			uint32 Src32 = 0xabcd1234u, Dst32 = 0xffffffffu;
			uint64 Src64 = 0x0123456789abcdefull, Dst64 = 0xffffffffffffffffull;

			TestEqual(TEXT("extractUnsignedBitfield32"),
				CompileFramed<uint32(uint32)>("ubfx32", [](FMasm& M) { M.extractUnsignedBitfield32(Arg0, Imm32(8), Imm32(12), ReturnReg); })(Src32),
				(Src32 >> 8) & 0xfffu);
			TestEqual(TEXT("extractUnsignedBitfield64"),
				CompileFramed<uint64(uint64)>("ubfx64", [](FMasm& M) { M.extractUnsignedBitfield64(Arg0, Imm32(16), Imm32(20), ReturnReg); })(Src64),
				(Src64 >> 16) & 0xfffffull);
			TestEqual(TEXT("extractSignedBitfield32"),
				CompileFramed<int32(uint32)>("sbfx32", [](FMasm& M) { M.extractSignedBitfield32(Arg0, Imm32(12), Imm32(8), ReturnReg); })(0x00080000u),
				static_cast<int32>(static_cast<int8>(0x80)));
			TestEqual(TEXT("extractSignedBitfield64"),
				CompileFramed<int64(uint64)>("sbfx64", [](FMasm& M) { M.extractSignedBitfield64(Arg0, Imm32(12), Imm32(8), ReturnReg); })(0x00080000ull),
				static_cast<int64>(static_cast<int8>(0x80)));
			TestEqual(TEXT("insertUnsignedBitfieldInZero32"),
				CompileFramed<uint32(uint32)>("ubfiz32", [](FMasm& M) { M.insertUnsignedBitfieldInZero32(Arg0, Imm32(4), Imm32(8), ReturnReg); })(0x12345678u),
				(0x78u << 4));
			TestEqual(TEXT("insertUnsignedBitfieldInZero64"),
				CompileFramed<uint64(uint64)>("ubfiz64", [](FMasm& M) { M.insertUnsignedBitfieldInZero64(Arg0, Imm32(40), Imm32(8), ReturnReg); })(0x12345678ull),
				(0x78ull << 40));
			TestEqual(TEXT("insertSignedBitfieldInZero32"),
				CompileFramed<int32(uint32)>("sbfiz32", [](FMasm& M) { M.insertSignedBitfieldInZero32(Arg0, Imm32(4), Imm32(8), ReturnReg); })(0x00000081u),
				static_cast<int32>(static_cast<int8>(0x81)) << 4);
			TestEqual(TEXT("insertSignedBitfieldInZero64"),
				CompileFramed<int64(uint64)>("sbfiz64", [](FMasm& M) { M.insertSignedBitfieldInZero64(Arg0, Imm32(4), Imm32(8), ReturnReg); })(0x00000081ull),
				static_cast<int64>(static_cast<int8>(0x81)) << 4);
			TestEqual(TEXT("insertBitField32"),
				CompileFramed<uint32(uint32, uint32)>("bfi32", [](FMasm& M) { M.move(Arg1, Temp0); M.insertBitField32(Arg0, Imm32(8), Imm32(8), Temp0); M.move(Temp0, ReturnReg); })(0x0000005au, Dst32),
				(Dst32 & ~0x0000ff00u) | 0x00005a00u);
			TestEqual(TEXT("insertBitField64"),
				CompileFramed<uint64(uint64, uint64)>("bfi64", [](FMasm& M) { M.move(Arg1, Temp0); M.insertBitField64(Arg0, Imm32(32), Imm32(16), Temp0); M.move(Temp0, ReturnReg); })(0x1234ull, Dst64),
				(Dst64 & ~0x0000ffff00000000ull) | 0x0000123400000000ull);
			TestEqual(TEXT("clearBitField32"),
				CompileFramed<uint32(uint32)>("bfc32", [](FMasm& M) { M.clearBitField32(Imm32(8), Imm32(12), Arg0); })(Dst32),
				Dst32 & ~(0xfffu << 8));
			TestEqual(TEXT("clearBitField64"),
				CompileFramed<uint64(uint64)>("bfc64", [](FMasm& M) { M.clearBitField64(Imm32(20), Imm32(16), Arg0); })(Dst64),
				Dst64 & ~(0xffffull << 20));
			TestEqual(TEXT("extractInsertBitfieldAtLowEnd32"),
				CompileFramed<uint32(uint32, uint32)>("bfxil32", [](FMasm& M) { M.move(Arg1, Temp0); M.extractInsertBitfieldAtLowEnd32(Arg0, Imm32(16), Imm32(8), Temp0); M.move(Temp0, ReturnReg); })(0x00ab0000u, 0x12345600u),
				0x123456abu);
			TestEqual(TEXT("extractInsertBitfieldAtLowEnd64"),
				CompileFramed<uint64(uint64, uint64)>("bfxil64", [](FMasm& M) { M.move(Arg1, Temp0); M.extractInsertBitfieldAtLowEnd64(Arg0, Imm32(32), Imm32(16), Temp0); M.move(Temp0, ReturnReg); })(0x0000cafe00000000ull, 0x123456789abc0000ull),
				0x123456789abccafeull);
			TestEqual(TEXT("extractRegister32"),
				CompileFramed<uint32(uint32, uint32)>("extr32", [](FMasm& M) { M.extractRegister32(Arg0, Arg1, Imm32(8), ReturnReg); })(0x12345678u, 0x9abcdef0u),
				(0x78u << 24) | (0x9abcdef0u >> 8));
			TestEqual(TEXT("extractRegister64"),
				CompileFramed<uint64(uint64, uint64)>("extr64", [](FMasm& M) { M.extractRegister64(Arg0, Arg1, Imm32(16), ReturnReg); })(0x1122334455667788ull, 0x99aabbccddeeff00ull),
				(0x7788ull << 48) | (0x99aabbccddeeff00ull >> 16));
			TestEqual(TEXT("clearBit64"),
				CompileFramed<uint64(uint64, uint64)>("clearBit64", [](FMasm& M) { M.move(Arg1, Temp0); M.clearBit64(Arg0, Temp0); M.move(Temp0, ReturnReg); })(40ull, Dst64),
				Dst64 & ~(1ull << 40));
			TestEqual(TEXT("clearBits64WithMask"),
				CompileFramed<uint64(uint64, uint64)>("clearBits64Mask", [](FMasm& M) { M.clearBits64WithMask(Arg0, Arg1, ReturnReg); })(Src64, 0x0f0f0f0f0f0f0f0full),
				Src64 & ~0x0f0f0f0f0f0f0f0full);
		});

		It("countLeadingZeros32/64, countTrailingZeros32/64/WithoutNullCheck, countPopulation32/64, byteSwap16/32/64, reverseBits32/64", [this]()
		{
			auto FnClz32 = CompileFramed<uint32(uint32)>("clz32", [](FMasm& M) { M.countLeadingZeros32(Arg0, ReturnReg); });
			auto FnClz64 = CompileFramed<uint64(uint64)>("clz64", [](FMasm& M) { M.countLeadingZeros64(Arg0, ReturnReg); });
			auto FnCtz32 = CompileFramed<uint32(uint32)>("ctz32", [](FMasm& M) { M.countTrailingZeros32(Arg0, ReturnReg); });
			auto FnCtz64 = CompileFramed<uint64(uint64)>("ctz64", [](FMasm& M) { M.countTrailingZeros64(Arg0, ReturnReg); });
			auto FnCtz64NoNull = CompileFramed<uint64(uint64)>("ctz64nn", [](FMasm& M) { M.countTrailingZeros64WithoutNullCheck(Arg0, ReturnReg); });
			auto FnPop32 = CompileFramed<uint32(uint32)>("pop32", [](FMasm& M) { M.countPopulation32(Arg0, ReturnReg, FPTemp0); });
			auto FnPop64 = CompileFramed<uint32(uint64)>("pop64", [](FMasm& M) { M.countPopulation64(Arg0, ReturnReg, FPTemp0); });
			auto FnSwap16 = CompileFramed<uint32(uint32)>("bswap16", [](FMasm& M) { M.byteSwap16(Arg0); });
			auto FnSwap32 = CompileFramed<uint32(uint32)>("bswap32", [](FMasm& M) { M.byteSwap32(Arg0); });
			auto FnSwap64 = CompileFramed<uint64(uint64)>("bswap64", [](FMasm& M) { M.byteSwap64(Arg0); });
			auto FnRbit32 = CompileFramed<uint32(uint32)>("rbit32", [](FMasm& M) { M.reverseBits32(Arg0, ReturnReg); });
			auto FnRbit64 = CompileFramed<uint64(uint64)>("rbit64", [](FMasm& M) { M.reverseBits64(Arg0, ReturnReg); });

			for (uint32 V : {0u, 1u, 0x80000000u, 0x00100000u, 0x12345678u, 0xffffffffu})
			{
				TestEqual(TEXT("clz32"), FnClz32(V), Clz32Ref(V));
				TestEqual(TEXT("ctz32"), FnCtz32(V), Ctz32Ref(V));
				TestEqual(TEXT("pop32"), FnPop32(V), Popcnt64Ref(V));
				TestEqual(TEXT("rbit32"), FnRbit32(V), BitReverse32(V));
				TestEqual(TEXT("byteSwap32"), FnSwap32(V), BYTESWAP_ORDER32(V));
			}
			TestEqual(TEXT("byteSwap16"), FnSwap16(0xdead1234u), 0x00003412u);

			for (uint64 V : {0ull, 1ull, 1ull << 63, 1ull << 37, 0x0123456789abcdefull, 0xffffffffffffffffull})
			{
				TestEqual(TEXT("clz64"), FnClz64(V), Clz64Ref(V));
				TestEqual(TEXT("ctz64"), FnCtz64(V), Ctz64Ref(V));
				if (V != 0)
				{
					TestEqual(TEXT("ctz64WithoutNullCheck"), FnCtz64NoNull(V), Ctz64Ref(V));
				}
				TestEqual(TEXT("pop64"), FnPop64(V), Popcnt64Ref(V));
				TestEqual(TEXT("rbit64"), FnRbit64(V), BitReverse64(V));
				TestEqual(TEXT("byteSwap64"), FnSwap64(V), BYTESWAP_ORDER64(V));
			}
		});
	});

	Describe("Extends, Moves, Swaps, and Conditional Moves", [this]()
	{
		It("zeroExtend8/16/32/48, signExtend8/16/32, move (1/2/3/4-insn imm64 materialization), swap, swapDouble", [this]()
		{
			TestEqual(TEXT("zeroExtend8To32"), CompileFramed<uint32(uint32)>("zx8_32", [](FMasm& M) { M.zeroExtend8To32(Arg0, ReturnReg); })(0x12345689u), 0x89u);
			TestEqual(TEXT("zeroExtend8To64"), CompileFramed<uint64(uint64)>("zx8_64", [](FMasm& M) { M.zeroExtend8To64(Arg0, ReturnReg); })(0x123456789abcdef1ull), 0xf1ull);
			TestEqual(TEXT("zeroExtend16To32"), CompileFramed<uint32(uint32)>("zx16_32", [](FMasm& M) { M.zeroExtend16To32(Arg0, ReturnReg); })(0x123489abu), 0x89abu);
			TestEqual(TEXT("zeroExtend16To64"), CompileFramed<uint64(uint64)>("zx16_64", [](FMasm& M) { M.zeroExtend16To64(Arg0, ReturnReg); })(0x123456789abcdef1ull), 0xdef1ull);
			TestEqual(TEXT("zeroExtend32ToWord"), CompileFramed<uint64(uint64)>("zx32_64", [](FMasm& M) { M.zeroExtend32ToWord(Arg0, ReturnReg); })(0xffffffff80000001ull), 0x80000001ull);
			TestEqual(TEXT("zeroExtend48ToWord"), CompileFramed<uint64(uint64)>("zx48_64", [](FMasm& M) { M.zeroExtend48ToWord(Arg0, ReturnReg); })(0xffff123456789abcull), 0x0000123456789abcull);

			TestEqual(TEXT("signExtend8To32"), CompileFramed<int32(uint32)>("sx8_32", [](FMasm& M) { M.signExtend8To32(Arg0, ReturnReg); })(0x12345680u), -128);
			TestEqual(TEXT("signExtend8To64"), CompileFramed<int64(uint64)>("sx8_64", [](FMasm& M) { M.signExtend8To64(Arg0, ReturnReg); })(0x12345680ull), -128LL);
			TestEqual(TEXT("signExtend16To32"), CompileFramed<int32(uint32)>("sx16_32", [](FMasm& M) { M.signExtend16To32(Arg0, ReturnReg); })(0x12348000u), -32768);
			TestEqual(TEXT("signExtend16To64"), CompileFramed<int64(uint64)>("sx16_64", [](FMasm& M) { M.signExtend16To64(Arg0, ReturnReg); })(0x12348000ull), -32768LL);
			TestEqual(TEXT("signExtend32To64 reg"), CompileFramed<int64(uint64)>("sx32_64", [](FMasm& M) { M.signExtend32To64(Arg0, ReturnReg); })(0x0000000080000000ull), -0x80000000LL);
			TestEqual(TEXT("signExtend32To64 imm"), CompileFramed<int64()>("sx32_64i", [](FMasm& M) { M.signExtend32To64(Imm32(-123456), ReturnReg); })(), -123456LL);
			TestEqual(TEXT("signExtend32ToPtr reg"), CompileFramed<int64(uint64)>("sx32_ptr", [](FMasm& M) { M.signExtend32ToPtr(Arg0, ReturnReg); })(0x00000000ffffffffull), -1LL);
			TestEqual(TEXT("signExtend32ToPtr imm"), CompileFramed<int64()>("sx32_ptri", [](FMasm& M) { M.signExtend32ToPtr(Imm32(-999999), ReturnReg); })(), -999999LL);

			// 1/2/3/4-instruction 64-bit move materialization
			for (int64 V : Int64Edges())
			{
				auto FnMov = CompileFramed<int64()>("mov64", [V](FMasm& M) { M.move(Imm64(V), ReturnReg); });
				TestEqual(TEXT("move(Imm64)"), FnMov(), V);
			}
			TestEqual(TEXT("move(ImmPtr)"),
				CompileFramed<void*()>("movPtr", [](FMasm& M) { M.move(ImmPtr(reinterpret_cast<void*>(0x123456789abcull)), ReturnReg); })(),
				reinterpret_cast<void*>(0x123456789abcull));

			auto FnSwap = CompileFramed<uint64(uint64, uint64)>("swap_gpr", [](FMasm& M) {
				M.swap(Arg0, Arg1);
				M.lshift64(Arg0, Imm32(32), Temp0);
				M.or64(Temp0, Arg1, ReturnReg);
			});
			TestEqual(TEXT("swap"), FnSwap(0x11111111ull, 0x22222222ull), 0x2222222211111111ull);

			auto FnSwapD = CompileFramed<double(double, double)>("swap_dbl", [](FMasm& M) {
				M.swapDouble(FPArg0, FPArg1);
				M.subDouble(FPArg0, FPArg1, FPReturnReg);
			});
			TestEqual(TEXT("swapDouble"), FnSwapD(10.0, 3.0), 3.0 - 10.0);
		});

		It("moveConditionally32/64/Test32/Test64 and moveDoubleConditionally32/64/Test32/Test64", [this]()
		{
			for (ERelationalCondition Cond : AllRelConditions())
			{
				auto FnMC32_5 = CompileFramed<int64(int32, int32, int64, int64)>("mc32_5", [Cond](FMasm& M) {
					M.move(Arg3, Temp0);
					M.moveConditionally32(Cond, Arg0, Arg1, Arg2, Temp0);
					M.move(Temp0, ReturnReg);
				});
				auto FnMC32_6 = CompileFramed<int64(int32, int32, int64, int64)>("mc32_6", [Cond](FMasm& M) {
					M.moveConditionally32(Cond, Arg0, Arg1, Arg2, Arg3, ReturnReg);
				});
				auto FnMC32_I = CompileFramed<int64(int32, int64)>("mc32_i", [Cond](FMasm& M) {
					M.moveConditionally32(Cond, Arg0, Imm32(4097), Imm32(111), Arg1, ReturnReg);
				});
				auto FnMC64_6 = CompileFramed<int64(int64, int64, int64, int64)>("mc64_6", [Cond](FMasm& M) {
					M.moveConditionally64(Cond, Arg0, Arg1, Arg2, Arg3, ReturnReg);
				});
				auto FnMC64_I64 = CompileFramed<int64(int64, int64, int64)>("mc64_i64", [Cond](FMasm& M) {
					M.moveConditionally64(Cond, Arg0, Imm64(0x100000000LL), Arg1, Arg2, ReturnReg);
				});
				auto FnMDC32 = CompileFramed<double(int32, int32)>("mdc32", [Cond](FMasm& M) {
					M.move(Imm32(10), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(20), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionally32(Cond, Arg0, Arg1, FPTemp0, FPTemp1, FPReturnReg);
				});
				auto FnMDC64 = CompileFramed<double(int64, int64)>("mdc64", [Cond](FMasm& M) {
					M.move(Imm32(10), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(20), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionally64(Cond, Arg0, Arg1, FPTemp0, FPTemp1, FPReturnReg);
				});

				for (int32 A : {-5, 0, 5, 4097})
				{
					TestEqual(TEXT("mc32 imm"), FnMC32_I(A, 222), EvalRel32(Cond, A, 4097) ? 111LL : 222LL);
					for (int32 B : {-5, 0, 5})
					{
						bool bT = EvalRel32(Cond, A, B);
						TestEqual(TEXT("mc32 5-arg"), FnMC32_5(A, B, 100, 200), bT ? 100LL : 200LL);
						TestEqual(TEXT("mc32 6-arg"), FnMC32_6(A, B, 100, 200), bT ? 100LL : 200LL);
						TestEqual(TEXT("mc64 6-arg"), FnMC64_6(A, B, 100, 200), EvalRel64(Cond, A, B) ? 100LL : 200LL);
						TestEqual(TEXT("mdc32"), FnMDC32(A, B), bT ? 10.0 : 20.0);
						TestEqual(TEXT("mdc64"), FnMDC64(A, B), EvalRel64(Cond, A, B) ? 10.0 : 20.0);
					}
				}
				TestEqual(TEXT("mc64 imm64"), FnMC64_I64(0x100000000LL, 1, 2), EvalRel64(Cond, 0x100000000LL, 0x100000000LL) ? 1LL : 2LL);
			}

			for (EResultCondition Cond : AllTestConditions())
			{
				auto FnT32 = CompileFramed<int64(uint32, uint32)>("mct32", [Cond](FMasm& M) {
					M.move(Imm32(11), Temp0); M.move(Imm32(22), Temp1);
					M.moveConditionallyTest32(Cond, Arg0, Arg1, Temp0, Temp1, ReturnReg);
				});
				auto FnT64 = CompileFramed<int64(uint64, uint64)>("mct64", [Cond](FMasm& M) {
					M.move(Imm32(11), Temp0); M.move(Imm32(22), Temp1);
					M.moveConditionallyTest64(Cond, Arg0, Arg1, Temp0, Temp1, ReturnReg);
				});
				auto FnDT32 = CompileFramed<double(uint32, uint32)>("mdct32", [Cond](FMasm& M) {
					M.move(Imm32(11), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(22), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionallyTest32(Cond, Arg0, Arg1, FPTemp0, FPTemp1, FPReturnReg);
				});
				auto FnDT64 = CompileFramed<double(uint64, uint64)>("mdct64", [Cond](FMasm& M) {
					M.move(Imm32(11), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(22), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionallyTest64(Cond, Arg0, Arg1, FPTemp0, FPTemp1, FPReturnReg);
				});
				for (uint32 V : {0u, 1u, 0x80000000u})
				{
					uint32 R32 = V & 0x80000001u;
					FArithFlags F32{R32 == 0, (R32 & 0x80000000u) != 0, false, false};
					TestEqual(TEXT("mct32"), FnT32(V, 0x80000001u), EvalResultCond(Cond, F32) ? 11LL : 22LL);
					TestEqual(TEXT("mdct32"), FnDT32(V, 0x80000001u), EvalResultCond(Cond, F32) ? 11.0 : 22.0);
				}
				for (uint64 V : {0ull, 1ull, 1ull << 63})
				{
					uint64 R64 = V & ((1ull << 63) | 1ull);
					FArithFlags F64{R64 == 0, (R64 & (1ull << 63)) != 0, false, false};
					TestEqual(TEXT("mct64"), FnT64(V, (1ull << 63) | 1ull), EvalResultCond(Cond, F64) ? 11LL : 22LL);
					TestEqual(TEXT("mdct64"), FnDT64(V, (1ull << 63) | 1ull), EvalResultCond(Cond, F64) ? 11.0 : 22.0);
				}
			}
		});
	});
}


// ============================================================================
// ARM64 Spec 3: Memory (Load, Store, Pair, Transfer, Addressing Modes, Stack)
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64MemorySpec,
	"VerseVMMacroAssembler.ARM64.Memory",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64MemorySpec)

void FVerseVMMacroAssemblerARM64MemorySpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Loads and Stores (8/16/32/64, Signed/Unsigned, Offset Boundaries, Indexed, Pre/Post-Index)", [this]()
	{
		It("load8/16/32/64 and signed-extend variants across offset boundaries (0, aligned, negative unscaled, out-of-range)", [this]()
		{
			// Allocate a buffer large enough to test +/- offsets including > 4096 and < -256.
			TArray<uint8> Buf;
			Buf.SetNumZeroed(8192);
			uint8* Mid = Buf.GetData() + 4096;

			static const int32 Offsets[] = {0, 8, 248, -1, -8, -256, -264, -512, 4088, 4096 - 16};
			for (int32 Off : Offsets)
			{
				uint64 Pattern = 0x8123456789abcdefull ^ static_cast<uint64>(Off * 0x10101);
				FMemory::Memcpy(Mid + Off, &Pattern, sizeof(Pattern));

				auto FnL64 = CompileFramed<uint64(uint8*)>("ld64_off", [Off](FMasm& M) { M.load64(Addr(Arg0, Off), ReturnReg); });
				auto FnL32 = CompileFramed<uint32(uint8*)>("ld32_off", [Off](FMasm& M) { M.load32(Addr(Arg0, Off), ReturnReg); });
				auto FnL32S = CompileFramed<int64(uint8*)>("ld32s_off", [Off](FMasm& M) { M.load32SignedExtendTo64(Addr(Arg0, Off), ReturnReg); });
				auto FnL16 = CompileFramed<uint32(uint8*)>("ld16_off", [Off](FMasm& M) { M.load16(Addr(Arg0, Off), ReturnReg); });
				auto FnL16U = CompileFramed<uint32(uint8*)>("ld16u_off", [Off](FMasm& M) { M.load16Unaligned(Addr(Arg0, Off), ReturnReg); });
				auto FnL16S32 = CompileFramed<int32(uint8*)>("ld16s32_off", [Off](FMasm& M) { M.load16SignedExtendTo32(Addr(Arg0, Off), ReturnReg); });
				auto FnL16S64 = CompileFramed<int64(uint8*)>("ld16s64_off", [Off](FMasm& M) { M.load16SignedExtendTo64(Addr(Arg0, Off), ReturnReg); });
				auto FnL8 = CompileFramed<uint32(uint8*)>("ld8_off", [Off](FMasm& M) { M.load8(Addr(Arg0, Off), ReturnReg); });
				auto FnL8S32 = CompileFramed<int32(uint8*)>("ld8s32_off", [Off](FMasm& M) { M.load8SignedExtendTo32(Addr(Arg0, Off), ReturnReg); });
				auto FnL8S64 = CompileFramed<int64(uint8*)>("ld8s64_off", [Off](FMasm& M) { M.load8SignedExtendTo64(Addr(Arg0, Off), ReturnReg); });

				TestEqual(TEXT("load64 off"), FnL64(Mid), Pattern);
				TestEqual(TEXT("load32 off"), FnL32(Mid), static_cast<uint32>(Pattern));
				TestEqual(TEXT("load32SignedExtendTo64 off"), FnL32S(Mid), static_cast<int64>(static_cast<int32>(Pattern)));
				TestEqual(TEXT("load16 off"), FnL16(Mid), static_cast<uint32>(static_cast<uint16>(Pattern)));
				TestEqual(TEXT("load16Unaligned off"), FnL16U(Mid), static_cast<uint32>(static_cast<uint16>(Pattern)));
				TestEqual(TEXT("load16SignedExtendTo32 off"), FnL16S32(Mid), static_cast<int32>(static_cast<int16>(Pattern)));
				TestEqual(TEXT("load16SignedExtendTo64 off"), FnL16S64(Mid), static_cast<int64>(static_cast<int16>(Pattern)));
				TestEqual(TEXT("load8 off"), FnL8(Mid), static_cast<uint32>(static_cast<uint8>(Pattern)));
				TestEqual(TEXT("load8SignedExtendTo32 off"), FnL8S32(Mid), static_cast<int32>(static_cast<int8>(Pattern)));
				TestEqual(TEXT("load8SignedExtendTo64 off"), FnL8S64(Mid), static_cast<int64>(static_cast<int8>(Pattern)));
			}

			// BaseIndex (all scales + ZExt32/SExt32), ExtendedAddress, Absolute, PreIndex, PostIndex, loadPtr, load32WithUnalignedHalfWords, getEffectiveAddress
			uint64 Table[8] = {0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777, 0x8888};
			auto FnBI = CompileFramed<uint64(uint64*, int64)>("ld64_bi", [](FMasm& M) {
				M.load64(Indexed(Arg0, Arg1, FMasm::TimesEight, 8, EExtend::ZExt32), ReturnReg);
			});
			TestEqual(TEXT("load64 FBaseIndex ZExt32"), FnBI(Table, static_cast<int64>(0xffffffff00000002ull)), Table[3]);

			auto FnLEA = CompileFramed<uint64(uint64*, int64)>("lea_bi", [](FMasm& M) {
				M.getEffectiveAddress(Indexed(Arg0, Arg1, FMasm::TimesEight, 16), ReturnReg);
			});
			TestEqual(TEXT("getEffectiveAddress"), FnLEA(Table, 3), reinterpret_cast<uint64>(&Table[5]));

			auto FnExt = CompileFramed<uint64(int64)>("ld64_ext", [&Table](FMasm& M) {
				M.load64(FExtendedAddress(Arg0, reinterpret_cast<intptr_t>(Table)), ReturnReg);
			});
			TestEqual(TEXT("load64 FExtendedAddress"), FnExt(2), Table[2]);

			auto FnAbs = CompileFramed<uint64()>("ld64_abs", [&Table](FMasm& M) {
				M.loadPtr(static_cast<const void*>(&Table[4]), ReturnReg);
			});
			TestEqual(TEXT("loadPtr abs"), FnAbs(), Table[4]);

			auto FnPrePost = CompileFramed<uint64(uint64*)>("ld64_prepost", [](FMasm& M) {
				M.load64(FPreIndexAddress(Arg0, 16), Temp0);  // loads Table[2], Arg0 = &Table[2]
				M.load64(FPostIndexAddress(Arg0, 24), Temp1); // loads Table[2], Arg0 = &Table[5]
				M.load64(Addr(Arg0, 0), Temp2);               // loads Table[5]
				M.add64(Temp0, Temp1, ReturnReg);
				M.add64(Temp2, ReturnReg);
			});
			TestEqual(TEXT("load64 Pre/PostIndex"), FnPrePost(Table), Table[2] + Table[2] + Table[5]);

			uint16 Halfs[4] = {0x1111, 0x2222, 0x3333, 0x4444};
			auto FnUnalignedHW = CompileFramed<uint32(uint16*, int64)>("ld32_uhw", [](FMasm& M) {
				M.load32WithUnalignedHalfWords(Indexed(Arg0, Arg1, FMasm::TimesTwo, 0), ReturnReg);
			});
			TestEqual(TEXT("load32WithUnalignedHalfWords"), FnUnalignedHW(Halfs, 1), 0x33332222u);

			uint8 ByteArr[4] = {0xaa, 0xbb, 0xcc, 0xdd};
			auto FnLoad8Post = CompileFramed<uint32(uint8*)>("ld8_post", [](FMasm& M) {
				M.load8(Arg0, PostIndex(2), Temp0);
				M.load8(Addr(Arg0, 0), Temp1);
				M.lshift32(Temp0, Imm32(8), Temp0);
				M.or32(Temp0, Temp1, ReturnReg);
			});
			TestEqual(TEXT("load8 PostIndex"), FnLoad8Post(ByteArr), 0xaaccu);
		});

		It("store8/16/32/64 (reg, imm, BaseIndex, Pre/PostIndex, absolute, offset boundaries)", [this]()
		{
			TArray<uint8> Buf;
			Buf.SetNumZeroed(8192);
			uint8* Mid = Buf.GetData() + 4096;

			auto FnStores = CompileFramed<void(uint8*)>("stores_all", [](FMasm& M) {
				M.move(Imm64(0x1122334455667788LL), Temp0);
				M.store64(Temp0, Addr(Arg0, 0));
				M.store64(Imm64(0x0102030405060708LL), Addr(Arg0, -264));
				M.store64(Imm32(-1), Addr(Arg0, 4088));
				M.store32(Imm32(0x12345678), Addr(Arg0, 16));
				M.store16(Imm32(0xabcd), Addr(Arg0, 24));
				M.store8(Imm32(0xef), Addr(Arg0, 28));
			});
			FnStores(Mid);

			uint64 V0 = 0, VNeg = 0, VPos = 0;
			uint32 V32 = 0;
			uint16 V16 = 0;
			FMemory::Memcpy(&V0, Mid, 8);
			FMemory::Memcpy(&VNeg, Mid - 264, 8);
			FMemory::Memcpy(&VPos, Mid + 4088, 8);
			FMemory::Memcpy(&V32, Mid + 16, 4);
			FMemory::Memcpy(&V16, Mid + 24, 2);
			TestEqual(TEXT("store64 0"), V0, 0x1122334455667788ull);
			TestEqual(TEXT("store64 -264"), VNeg, 0x0102030405060708ull);
			TestEqual(TEXT("store64 +4088"), VPos, 0xffffffffffffffffull);
			TestEqual(TEXT("store32"), V32, 0x12345678u);
			TestEqual(TEXT("store16"), V16, static_cast<uint16>(0xabcd));
			TestEqual(TEXT("store8"), Mid[28], static_cast<uint8>(0xef));

			uint64 Slots[4] = {};
			auto FnPrePostStore = CompileFramed<void(uint64*)>("st64_prepost", [](FMasm& M) {
				M.move(Imm64(0x111), Temp0);
				M.move(Imm64(0x222), Temp1);
				M.store64(Temp0, FPreIndexAddress(Arg0, 8));   // Slots[1] = 0x111, Arg0 = &Slots[1]
				M.store64(Temp1, FPostIndexAddress(Arg0, 16)); // Slots[1] = 0x222, Arg0 = &Slots[3]
				M.store64(Temp0, Addr(Arg0, 0));               // Slots[3] = 0x111
			});
			FnPrePostStore(Slots);
			TestEqual(TEXT("store64 pre/post [1]"), Slots[1], 0x222ull);
			TestEqual(TEXT("store64 pre/post [3]"), Slots[3], 0x111ull);

			uint8 PostBytes[4] = {};
			auto FnSt8Post = CompileFramed<void(uint8*)>("st8_post", [](FMasm& M) {
				M.move(Imm32(0x42), Temp0);
				M.store8(Temp0, Arg0, PostIndex(2));
				M.move(Imm32(0x99), Temp1);
				M.store8(Temp1, Addr(Arg0, 0));
			});
			FnSt8Post(PostBytes);
			TestEqual(TEXT("store8 PostIndex [0]"), PostBytes[0], static_cast<uint8>(0x42));
			TestEqual(TEXT("store8 PostIndex [2]"), PostBytes[2], static_cast<uint8>(0x99));
		});

		It("loadPair32/64/Float/Double/NonTemporal, storePair32/64/Float/Double/NonTemporal, transfer8/16/32/64/Pair64/Ptr/Float/Double", [this]()
		{
			uint64 Pair64[4] = {0x1111222233334444ull, 0x5555666677778888ull, 0, 0};
			auto FnPair64 = CompileFramed<void(uint64*)>("pair64", [](FMasm& M) {
				M.loadPair64(Arg0, Temp0, Temp1);
				M.storePair64(Temp1, Temp0, Arg0, Imm32(16));
			});
			FnPair64(Pair64);
			TestEqual(TEXT("pair64 [2]"), Pair64[2], Pair64[1]);
			TestEqual(TEXT("pair64 [3]"), Pair64[3], Pair64[0]);

			uint64 NTPair[4] = {0xaaaa, 0xbbbb, 0, 0};
			auto FnNTPair = CompileFramed<void(uint64*)>("nt_pair64", [](FMasm& M) {
				M.loadPair64WithNonTemporalAccess(Arg0, Temp0, Temp1);
				M.storePair64WithNonTemporalAccess(Temp1, Temp0, Arg0, Imm32(16));
			});
			FnNTPair(NTPair);
			TestEqual(TEXT("non-temporal pair64 [2]"), NTPair[2], 0xbbbbull);
			TestEqual(TEXT("non-temporal pair64 [3]"), NTPair[3], 0xaaaaull);

			uint32 Pair32[4] = {0x12345678u, 0x9abcdef0u, 0, 0};
			auto FnPair32 = CompileFramed<void(uint32*)>("pair32", [](FMasm& M) {
				M.loadPair32(Addr(Arg0, 0), Temp0, Temp1);
				M.storePair32(Temp1, Temp0, Addr(Arg0, 8));
			});
			FnPair32(Pair32);
			TestEqual(TEXT("pair32 [2]"), Pair32[2], Pair32[1]);
			TestEqual(TEXT("pair32 [3]"), Pair32[3], Pair32[0]);

			double PairD[4] = {1.5, -2.25, 0.0, 0.0};
			auto FnPairD = CompileFramed<void(double*)>("pair_dbl", [](FMasm& M) {
				M.loadPairDouble(Addr(Arg0, 0), FPTemp0, FPTemp1);
				M.storePairDouble(FPTemp1, FPTemp0, Addr(Arg0, 16));
			});
			FnPairD(PairD);
			TestEqual(TEXT("pairDouble [2]"), PairD[2], -2.25);
			TestEqual(TEXT("pairDouble [3]"), PairD[3], 1.5);

			float PairF[4] = {3.5f, -4.25f, 0.0f, 0.0f};
			auto FnPairF = CompileFramed<void(float*)>("pair_flt", [](FMasm& M) {
				M.loadPairFloat(Addr(Arg0, 0), FPTemp0, FPTemp1);
				M.storePairFloat(FPTemp1, FPTemp0, Addr(Arg0, 8));
			});
			FnPairF(PairF);
			TestEqual(TEXT("pairFloat [2]"), PairF[2], -4.25f);
			TestEqual(TEXT("pairFloat [3]"), PairF[3], 3.5f);

			// transfer8/16/32/64/Pair64/Ptr/Float/Double
			uint64 SrcBuf[4] = {0x0102030405060708ull, 0x1112131415161718ull, 0x2122232425262728ull, 0x3132333435363738ull};
			uint64 DstBuf[4] = {};
			auto FnTransfer = CompileFramed<void(uint8*, uint8*)>("transfers", [](FMasm& M) {
				M.transfer8(Addr(Arg0, 0), Addr(Arg1, 0));
				M.transfer16(Addr(Arg0, 2), Addr(Arg1, 2));
				M.transfer32(Addr(Arg0, 4), Addr(Arg1, 4));
				M.transfer64(Addr(Arg0, 8), Addr(Arg1, 8));
				M.transferPtr(Addr(Arg0, 8), Addr(Arg1, 8));
				M.move(Arg0, Temp0);
				M.add64(Imm32(16), Temp0);
				M.move(Arg1, Temp1);
				M.add64(Imm32(16), Temp1);
				M.transferPair64(FPostIndexAddress(Temp0, 16), FPostIndexAddress(Temp1, 16));
			});
			FnTransfer(reinterpret_cast<uint8*>(SrcBuf), reinterpret_cast<uint8*>(DstBuf));
			TestEqual(TEXT("transfer8/16/32"), DstBuf[0] & 0xffffffffffff00ffull, SrcBuf[0] & 0xffffffffffff00ffull);
			TestEqual(TEXT("transferPtr"), DstBuf[1], SrcBuf[1]);
			TestEqual(TEXT("transferPair64 [2]"), DstBuf[2], SrcBuf[2]);
			TestEqual(TEXT("transferPair64 [3]"), DstBuf[3], SrcBuf[3]);

			float FSrc = 12.5f, FDst = 0.0f;
			double DSrc = -99.75, DDst = 0.0;
			auto FnTransferFP = CompileFramed<void(float*, float*, double*, double*)>("transfer_fp", [](FMasm& M) {
				M.transferFloat(Addr(Arg0, 0), Addr(Arg1, 0));
				M.transferDouble(Addr(Arg2, 0), Addr(Arg3, 0));
			});
			FnTransferFP(&FSrc, &FDst, &DSrc, &DDst);
			TestEqual(TEXT("transferFloat"), FDst, 12.5f);
			TestEqual(TEXT("transferDouble"), DDst, -99.75);
		});

		It("pushPair, popPair, pushToSave, popToRestore, pushToSaveImmediateWithoutTouchingRegisters", [this]()
		{
			auto FnStack = CompileFramed<uint64(uint64, uint64)>("stack_ops", [](FMasm& M) {
				M.pushPair(Arg0, Arg1);
				M.move(Imm64(0), Arg0);
				M.move(Imm64(0), Arg1);
				M.popPair(Temp0, Temp1);
				M.pushToSave(Temp0);
				M.pushToSaveImmediateWithoutTouchingRegisters(Imm32(42));
				M.popToRestore(Temp2);
				M.popToRestore(Temp3);
				M.move64ToDouble(Temp1, FPTemp0);
				M.pushToSave(FPTemp0);
				M.moveZeroToDouble(FPTemp0);
				M.popToRestore(FPTemp1);
				M.moveDoubleTo64(FPTemp1, Temp4);
				M.add64(Temp2, Temp3, ReturnReg);
				M.add64(Temp4, ReturnReg);
			});
			TestEqual(TEXT("stack push/pop/save/restore"), FnStack(100ull, 200ull), 342ull);
		});
	});
}


// ============================================================================
// ARM64 Spec 4: Compare, Test, Flags, Branches, Calls, Patching, Disassembly
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64ControlFlowSpec,
	"VerseVMMacroAssembler.ARM64.ControlFlow",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64ControlFlowSpec)

void FVerseVMMacroAssemblerARM64ControlFlowSpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Compare, Test, and Flag Chains (ccmp/fccmp)", [this]()
	{
		It("compare8/32/64, test8/32/64, compareOnFlags*, compareConditionallyOnFlags*, branchOnFlags, setOnFlags", [this]()
		{
			for (ERelationalCondition Cond : AllRelConditions())
			{
				auto FnC32 = CompileFramed<int32(int32, int32)>("cmp32", [Cond](FMasm& M) { M.compare32(Cond, Arg0, Arg1, ReturnReg); });
				auto FnC64 = CompileFramed<int32(int64, int64)>("cmp64", [Cond](FMasm& M) { M.compare64(Cond, Arg0, Arg1, ReturnReg); });
				auto FnC8 = CompileFramed<int32(uint8*)>("cmp8", [Cond](FMasm& M) { M.compare8(Cond, Addr(Arg0, 0), Imm32(0x80), ReturnReg); });

				for (int32 A : {-5, 0, 5, static_cast<int32>(0x80000000u)})
				{
					for (int32 B : {-5, 0, 5, 0x7fffffff})
					{
						TestEqual(TEXT("compare32"), FnC32(A, B), EvalRel32(Cond, A, B) ? 1 : 0);
						TestEqual(TEXT("compare64"), FnC64(A, B), EvalRel64(Cond, A, B) ? 1 : 0);
					}
				}
				for (uint8 B8 : {uint8(0), uint8(0x7f), uint8(0x80), uint8(0xff)})
				{
					TestEqual(TEXT("compare8"), FnC8(&B8), EvalRel8(Cond, B8, 0x80) ? 1 : 0);
				}
			}

			for (EResultCondition Cond : AllTestConditions())
			{
				auto FnT32 = CompileFramed<int32(uint32, uint32)>("tst32", [Cond](FMasm& M) { M.test32(Cond, Arg0, Arg1, ReturnReg); });
				auto FnT64 = CompileFramed<int32(uint64, uint64)>("tst64", [Cond](FMasm& M) { M.test64(Cond, Arg0, Arg1, ReturnReg); });
				auto FnT8 = CompileFramed<int32(uint8*)>("tst8", [Cond](FMasm& M) { M.test8(Cond, Addr(Arg0, 0), Imm32(0x81), ReturnReg); });
				for (uint32 V : {0u, 1u, 0x80000000u, 0x80000001u})
				{
					uint32 R32 = V & 0x80000001u;
					FArithFlags F32{R32 == 0, (R32 & 0x80000000u) != 0, false, false};
					TestEqual(TEXT("test32"), FnT32(V, 0x80000001u), EvalResultCond(Cond, F32) ? 1 : 0);
				}
				for (uint64 V : {0ull, 1ull, 1ull << 63})
				{
					uint64 R64 = V & ((1ull << 63) | 1ull);
					FArithFlags F64{R64 == 0, (R64 & (1ull << 63)) != 0, false, false};
					TestEqual(TEXT("test64"), FnT64(V, (1ull << 63) | 1ull), EvalResultCond(Cond, F64) ? 1 : 0);
				}
				uint8 B8 = 0x80;
				uint8 R8 = B8 & 0x81;
				FArithFlags F8{R8 == 0, (R8 & 0x80) != 0, false, false};
				TestEqual(TEXT("test8"), FnT8(&B8), EvalResultCond(Cond, F8) ? 1 : 0);
			}

			// Flag-based ccmp chain: (Arg0 == 5) && (Arg1 == 10)
			auto FnCcmp32 = CompileFramed<int32(int32, int32)>("ccmp32", [](FMasm& M) {
				M.compareOnFlags32(Arg0, Imm32(5));
				M.compareConditionallyOnFlags32(Arg1, Imm32(10), Imm32(0), FMasm::Equal);
				FMasm::FJump Taken = M.branchOnFlags(FMasm::Equal);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				Taken.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("ccmp32 TT"), FnCcmp32(5, 10), 1);
			TestEqual(TEXT("ccmp32 TF"), FnCcmp32(5, 11), 0);
			TestEqual(TEXT("ccmp32 FT"), FnCcmp32(4, 10), 0);

			auto FnCcmp64 = CompileFramed<int32(int64, int64)>("ccmp64", [](FMasm& M) {
				M.compareOnFlags64(Arg0, Imm32(4097));
				M.compareConditionallyOnFlags64(Arg1, Imm32(-100), Imm32(0), FMasm::Equal);
				M.setOnFlags(FMasm::Equal, ReturnReg);
			});
			TestEqual(TEXT("ccmp64 TT"), FnCcmp64(4097, -100), 1);
			TestEqual(TEXT("ccmp64 TF"), FnCcmp64(4097, -99), 0);

			auto FnFccmpD = CompileFramed<int32(double, double, double, double)>("fccmp_d", [](FMasm& M) {
				M.compareOnFlagsDouble(FPArg0, FPArg1);
				M.compareConditionallyOnFlagsDouble(FPArg2, FPArg3, Imm32(0), FMasm::Equal);
				M.setOnFlags(FMasm::Equal, ReturnReg);
			});
			TestEqual(TEXT("fccmp double TT"), FnFccmpD(1.5, 1.5, 2.5, 2.5), 1);
			TestEqual(TEXT("fccmp double TF"), FnFccmpD(1.5, 1.5, 2.5, 3.5), 0);

			auto FnFccmpF = CompileFramed<int32(float, float, float, float)>("fccmp_f", [](FMasm& M) {
				M.compareOnFlagsFloat(FPArg0, FPArg1);
				M.compareConditionallyOnFlagsFloat(FPArg2, FPArg3, Imm32(0), FMasm::Equal);
				M.setOnFlags(FMasm::Equal, ReturnReg);
			});
			TestEqual(TEXT("fccmp float TT"), FnFccmpF(1.5f, 1.5f, 2.5f, 2.5f), 1);
			TestEqual(TEXT("fccmp float FT"), FnFccmpF(1.5f, 2.5f, 2.5f, 2.5f), 0);

			// test32(reg, mask) + branch(EResultCondition)
			auto FnBranchFlags = CompileFramed<int32(uint32)>("branch_res", [](FMasm& M) {
				M.test32(Arg0, Imm32(0x10));
				FMasm::FJump J = M.branch(FMasm::NonZero);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("test32+branch nonzero"), FnBranchFlags(0x10u), 1);
			TestEqual(TEXT("test32+branch zero"), FnBranchFlags(0x0fu), 0);
		});
	});

	Describe("Branches (8/16/32/64/Ptr, Test, TestBit, Add/Sub/Mul/Neg Overflow)", [this]()
	{
		It("branch8, branch16, branch32, branch32WithMemory16, branch32WithUnalignedHalfWords, branch64, branch64LeftShift, branchPtr", [this]()
		{
			for (ERelationalCondition Cond : AllRelConditions())
			{
				auto FnB32 = CompileFramed<int32(int32, int32)>("b32", [Cond](FMasm& M) {
					FMasm::FJump J = M.branch32(Cond, Arg0, Arg1);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnB64 = CompileFramed<int32(int64, int64)>("b64", [Cond](FMasm& M) {
					FMasm::FJump J = M.branch64(Cond, Arg0, Arg1);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				for (int32 A : {-5, 0, 5})
				{
					for (int32 B : {-5, 0, 5})
					{
						TestEqual(TEXT("branch32"), FnB32(A, B), EvalRel32(Cond, A, B) ? 1 : 0);
						TestEqual(TEXT("branch64"), FnB64(A, B), EvalRel64(Cond, A, B) ? 1 : 0);
					}
				}
			}

			uint8 Mem8 = 0x7f;
			uint16 Mem16 = 0x1234;
			uint32 Mem32 = 0x56781234u;
			uint64 Mem64A = 100ull, Mem64B = 200ull;

			auto FnMiscBr = CompileFramed<int32(uint8*, uint16*, uint64*, uint64*)>("br_misc", [&Mem32](FMasm& M) {
				M.move(Imm32(0), Temp2);
				FMasm::FJump J1 = M.branch8(FMasm::Equal, Addr(Arg0, 0), Imm32(0x7f));
				M.move(Imm32(-1), Temp2);
				J1.Link(&M);
				FMasm::FJump J2 = M.branch16(FMasm::Equal, Addr(Arg1, 0), Imm32(0x1234));
				M.move(Imm32(-2), Temp2);
				J2.Link(&M);
				M.move(Imm32(0x1234), Temp0);
				FMasm::FJump J3 = M.branch32WithMemory16(FMasm::Equal, Addr(Arg1, 0), Temp0);
				M.move(Imm32(-3), Temp2);
				J3.Link(&M);
				FMasm::FJump J4 = M.branchPtr(FMasm::Below, Addr(Arg2, 0), Addr(Arg3, 0));
				M.move(Imm32(-4), Temp2);
				J4.Link(&M);
				M.move(Imm64(4), Temp0);
				M.move(Imm64(1), Temp1);
				FMasm::FJump J5 = M.branch64LeftShift(FMasm::Equal, Temp0, Temp1, Imm32(2));
				M.move(Imm32(-5), Temp2);
				J5.Link(&M);
				M.move(ImmPtr(&Mem32), Temp0);
				M.move(Imm64(0), Temp1);
				FMasm::FJump J6 = M.branch32WithUnalignedHalfWords(FMasm::Equal, Indexed(Temp0, Temp1, FMasm::TimesTwo, 0), Imm32(0x56781234));
				M.move(Imm32(-6), Temp2);
				J6.Link(&M);
				M.move(Temp2, ReturnReg);
			});
			TestEqual(TEXT("misc branches all taken"), FnMiscBr(&Mem8, &Mem16, &Mem64A, &Mem64B), 0);
		});

		It("branchTest8/16/32/64 (including single-bit TBZ/TBNZ folding and unencodable masks)", [this]()
		{
			for (int32 Mask : {0, 1, 0x80, 0x100, 0x8000, static_cast<int32>(0x80000000u), 0x5, -1})
			{
				for (EResultCondition Cond : AllTestConditions())
				{
					auto FnBT32 = CompileFramed<int32(uint32)>("bt32", [Cond, Mask](FMasm& M) {
						FMasm::FJump J = M.branchTest32(Cond, Arg0, Imm32(Mask));
						M.move(Imm32(0), ReturnReg);
						FMasm::FJump Done = M.jump();
						J.Link(&M);
						M.move(Imm32(1), ReturnReg);
						Done.Link(&M);
					});
					for (uint32 V : {0u, 1u, 0x85u, 0x80000000u, 0xffffffffu})
					{
						uint32 R = V & static_cast<uint32>(Mask);
						FArithFlags F{R == 0, (R & 0x80000000u) != 0, false, false};
						TestEqual(TEXT("branchTest32"), FnBT32(V), EvalResultCond(Cond, F) ? 1 : 0);
					}
				}
			}

			for (int64 Mask : {0LL, 1LL, 1LL << 40, static_cast<int64>(1ull << 63), 0x123456789abcdef0LL, -1LL})
			{
				auto FnBT64NZ = CompileFramed<int32(uint64)>("bt64_nz", [Mask](FMasm& M) {
					FMasm::FJump J = M.branchTest64(FMasm::NonZero, Arg0, Imm64(Mask));
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				uint64 V = (1ull << 40) | 1ull;
				TestEqual(TEXT("branchTest64 NonZero"), FnBT64NZ(V), (V & static_cast<uint64>(Mask)) != 0 ? 1 : 0);
			}

			uint8 B8 = 0x42;
			uint16 B16 = 0x4200;
			auto FnBT8_16 = CompileFramed<int32(uint8*, uint16*)>("bt8_16", [](FMasm& M) {
				M.move(Imm32(0), Temp2);
				FMasm::FJump J1 = M.branchTest8(FMasm::NonZero, Addr(Arg0, 0), Imm32(0x40));
				M.move(Imm32(-1), Temp2);
				J1.Link(&M);
				FMasm::FJump J2 = M.branchTest16(FMasm::Zero, Addr(Arg1, 0), Imm32(0x00ff));
				M.move(Imm32(-2), Temp2);
				J2.Link(&M);
				M.move(Temp2, ReturnReg);
			});
			TestEqual(TEXT("branchTest8/16"), FnBT8_16(&B8, &B16), 0);
		});

		It("branchAdd32/64, branchSub32/64, branchMul32/64, branchNeg32/64", [this]()
		{
			for (EResultCondition Cond : AllArithConditions())
			{
				auto FnBAdd32 = CompileFramed<int32(int32, int32)>("badd32", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchAdd32(Cond, Arg0, Arg1, Temp0);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnBSub32 = CompileFramed<int32(int32, int32)>("bsub32", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchSub32(Cond, Arg0, Arg1, Temp0);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnBAdd64 = CompileFramed<int32(int64, int64)>("badd64", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchAdd64(Cond, Arg0, Arg1, Temp0);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnBSub64 = CompileFramed<int32(int64, int64)>("bsub64", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchSub64(Cond, Arg0, Arg1, Temp0);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});

				static const int32 Pairs32[] = {0, 1, -1, 0x7fffffff, static_cast<int32>(0x80000000u)};
				for (int32 A : Pairs32)
				{
					for (int32 B : Pairs32)
					{
						TestEqual(TEXT("branchAdd32"), FnBAdd32(A, B), EvalResultCond(Cond, FlagsAdd32(A, B)) ? 1 : 0);
						TestEqual(TEXT("branchSub32"), FnBSub32(A, B), EvalResultCond(Cond, FlagsSub32(A, B)) ? 1 : 0);
					}
				}
				static const int64 Pairs64[] = {0, 1, -1, std::numeric_limits<int64>::max(), std::numeric_limits<int64>::min()};
				for (int64 A : Pairs64)
				{
					for (int64 B : Pairs64)
					{
						TestEqual(TEXT("branchAdd64"), FnBAdd64(A, B), EvalResultCond(Cond, FlagsAdd64(A, B)) ? 1 : 0);
						TestEqual(TEXT("branchSub64"), FnBSub64(A, B), EvalResultCond(Cond, FlagsSub64(A, B)) ? 1 : 0);
					}
				}
			}

			// Overflow checks for branchMul32, branchMul64, branchNeg32, branchNeg64
			auto FnBMul32 = CompileFramed<int32(int32, int32)>("bmul32_ov", [](FMasm& M) {
				FMasm::FJump J = M.branchMul32(FMasm::Overflow, Arg0, Arg1, Temp0);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("branchMul32 no ov"), FnBMul32(1000, 1000), 0);
			TestEqual(TEXT("branchMul32 ov"), FnBMul32(100000, 100000), 1);

			auto FnBMul64 = CompileFramed<int32(int64, int64)>("bmul64_ov", [](FMasm& M) {
				FMasm::FJump J = M.branchMul64(FMasm::Overflow, Arg0, Arg1, Temp0);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("branchMul64 no ov"), FnBMul64(1000000LL, 1000000LL), 0);
			TestEqual(TEXT("branchMul64 ov"), FnBMul64(1LL << 40, 1LL << 40), 1);

			auto FnBNeg32 = CompileFramed<int32(int32)>("bneg32_ov", [](FMasm& M) {
				FMasm::FJump J = M.branchNeg32(FMasm::Overflow, Arg0);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("branchNeg32 INT_MIN ov"), FnBNeg32(static_cast<int32>(0x80000000u)), 1);
			TestEqual(TEXT("branchNeg32 42 no ov"), FnBNeg32(42), 0);

			auto FnBNeg64 = CompileFramed<int32(int64)>("bneg64_ov", [](FMasm& M) {
				FMasm::FJump J = M.branchNeg64(FMasm::Overflow, Arg0);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("branchNeg64 INT64_MIN ov"), FnBNeg64(std::numeric_limits<int64>::min()), 1);
			TestEqual(TEXT("branchNeg64 42 no ov"), FnBNeg64(42), 0);
		});
	});

	Describe("Calls, FarJump, Patchable Operations, Linking, and Disassembler", [this]()
	{
		It("call, nearCall, nearTailCall, threadSafePatchableNearCall/NearTailCall, farJump, nop", [this]()
		{
			// Direct call + nearCall + nop
			{
				FMasm M;
				EmitPrologue(M);
				M.nop();
				FMasm::FCall C = M.call();
				EmitEpilogue(M);
				FLinkBuffer LB(M);
				LB.Link(C, &NativeAddHelper);
				TCompiledFunction<int64(int64, int64)> Fn(LB.FinalizeCode("arm64_call", false));
				TestEqual(TEXT("call NativeAddHelper"), Fn(10, 4), int64(34));
			}

			// Indirect call(RegisterID) and call(FAddress)
			{
				auto FnCallReg = CompileFramed<int64(int64, int64, void*)>("call_reg", [](FMasm& M) {
					M.call(Arg2);
				});
				TestEqual(TEXT("call(Reg)"), FnCallReg(10, 4, reinterpret_cast<void*>(&NativeAddHelper)), int64(34));

				void* FnPtr = reinterpret_cast<void*>(&NativeMulHelper);
				auto FnCallAddr = CompileFramed<int64(int64, int64, void**)>("call_addr", [](FMasm& M) {
					M.call(Addr(Arg2, 0));
				});
				TestEqual(TEXT("call(FAddress)"), FnCallAddr(6, 7, &FnPtr), int64(49));
			}

			// nearCall & threadSafePatchableNearCall & nearTailCall & threadSafePatchableNearTailCall & farJump
			{
				// Build a tiny JIT callee in the executable pool so nearCall/nearTailCall are within +-128MB.
				auto Callee = Compile<int64(int64, int64)>("arm64_callee", [](FMasm& M) {
					M.add64(Arg0, Arg1, ReturnReg);
					M.add64(Imm32(100), ReturnReg);
					M.ret();
				});

				FMasm M1;
				EmitPrologue(M1);
				FMasm::FCall NC = M1.nearCall();
				EmitEpilogue(M1);
				FLinkBuffer LB1(M1);
				LB1.Link(NC, FCodePtr(Callee.CodeRef().Code().Get()));
				TCompiledFunction<int64(int64, int64)> FnNC(LB1.FinalizeCode("arm64_nearCall", false));
				TestEqual(TEXT("nearCall"), FnNC(5, 7), int64(112));

				FMasm M2;
				EmitPrologue(M2);
				FMasm::FCall TSNC = M2.threadSafePatchableNearCall();
				EmitEpilogue(M2);
				FLinkBuffer LB2(M2);
				LB2.Link(TSNC, FCodePtr(Callee.CodeRef().Code().Get()));
				TCompiledFunction<int64(int64, int64)> FnTSNC(LB2.FinalizeCode("arm64_tsNearCall", false));
				TestEqual(TEXT("threadSafePatchableNearCall"), FnTSNC(5, 7), int64(112));

				FMasm M3;
				FMasm::FCall NTC = M3.nearTailCall();
				FLinkBuffer LB3(M3);
				LB3.Link(NTC, FCodePtr(Callee.CodeRef().Code().Get()));
				TCompiledFunction<int64(int64, int64)> FnNTC(LB3.FinalizeCode("arm64_nearTailCall", false));
				TestEqual(TEXT("nearTailCall"), FnNTC(5, 7), int64(112));

				FMasm M4;
				FMasm::FCall TSNTC = M4.threadSafePatchableNearTailCall();
				FLinkBuffer LB4(M4);
				LB4.Link(TSNTC, FCodePtr(Callee.CodeRef().Code().Get()));
				TCompiledFunction<int64(int64, int64)> FnTSNTC(LB4.FinalizeCode("arm64_tsNearTailCall", false));
				TestEqual(TEXT("threadSafePatchableNearTailCall"), FnTSNTC(5, 7), int64(112));

				auto FnFarJump = Compile<int64(int64, int64)>("arm64_farJump", [&Callee](FMasm& M) {
					M.farJump(ImmPtr(Callee.CodeRef().Code().Get()));
				});
				TestEqual(TEXT("farJump(ImmPtr)"), FnFarJump(5, 7), int64(112));
			}
		});

		It("moveWithPatch, storePtrWithPatch, load64/store64WithAddressOffsetPatch, convertibleLoadPtr, branchPtrWithPatch, branch32WithPatch, patchableBranch*, patchableJump, reemitInitialMoveWithPatch", [this]()
		{
			// moveWithPatch(ImmPtr/Imm32), storePtrWithPatch, convertibleLoadPtr, load64WithAddressOffsetPatch, load64WithCompactAddressOffsetPatch, store64WithAddressOffsetPatch
			{
				uint64 Storage[4] = {0x1111, 0x2222, 0x3333, 0x4444};
				void* PatchedPtr = reinterpret_cast<void*>(0x123456789abcull);

				FMasm M;
				EmitPrologue(M);
				FMasm::FDataLabelPtr DLMovePtr = M.moveWithPatch(ImmPtr(nullptr), Temp0);
				FMasm::FDataLabel32 DLMove32 = M.moveWithPatch(Imm32(0), Temp1);
				FMasm::FDataLabelPtr DLStorePtr = M.storePtrWithPatch(ImmPtr(nullptr), Addr(Arg0, 0));
				FMasm::FConvertibleLoadLabel ConvLoad = M.convertibleLoadPtr(Addr(Arg0, 8), Temp2);
				FMasm::FDataLabel32 DLLoadOff = M.load64WithAddressOffsetPatch(Addr(Arg0, 16), Temp3);
				FMasm::FDataLabelCompact DLLoadCompact = M.load64WithCompactAddressOffsetPatch(Addr(Arg0, 24), Temp4);
				FMasm::FDataLabel32 DLStoreOff = M.store64WithAddressOffsetPatch(Temp1, Addr(Arg0, 24));
				(void)DLMove32;
				(void)ConvLoad;
				(void)DLLoadOff;
				(void)DLLoadCompact;
				(void)DLStoreOff;
				M.add64(Temp0, Temp2, ReturnReg);
				M.add64(Temp3, ReturnReg);
				M.add64(Temp4, ReturnReg);
				EmitEpilogue(M);

				FLinkBuffer LB(M);
				LB.Patch(DLMovePtr, PatchedPtr);
				LB.Patch(DLStorePtr, PatchedPtr);
				FCodeLocationDataLabelPtr StoreLoc = LB.LocationOf(DLStorePtr);
				TCompiledFunction<uint64(uint64*)> Fn(LB.FinalizeCode("arm64_patch_data", false));
				uint64 Res = Fn(Storage);
				TestEqual(TEXT("moveWithPatch + loads"), Res, reinterpret_cast<uint64>(PatchedPtr) + 0x2222ull + 0x3333ull + 0x4444ull);
				TestEqual(TEXT("storePtrWithPatch"), Storage[0], reinterpret_cast<uint64>(PatchedPtr));

				// Also exercise reemitInitialMoveWithPatch (targets dataTempRegister, matching storePtrWithPatch).
				FMasm::reemitInitialMoveWithPatch(StoreLoc.Get(), reinterpret_cast<void*>(0x2000ull));
				Fn(Storage);
				TestEqual(TEXT("reemitInitialMoveWithPatch"), Storage[0], uint64(0x2000ull));
			}

			// patchableBranch8/16/32/64/Ptr/Test32/32WithPatch/PtrWithPatch, branchPtrWithPatch, branch32WithPatch, patchableJump
			{
				uint8 B8 = 7;
				uint16 B16 = 16;
				uint32 B32 = 32;
				uint64 B64 = 64;
				void* PtrVal = reinterpret_cast<void*>(0x1000);

				FMasm M;
				EmitPrologue(M);
				FMasm::FDataLabelPtr DLPtr;
				FMasm::FDataLabel32 DL32;
				FMasm::FDataLabelPtr DLPatchPtr;
				FMasm::FDataLabel32 DLPatch32;

				FMasm::FPatchableJump PJ1 = M.patchableBranch8(FMasm::NotEqual, Addr(Arg0, 0), Imm32(7));
				FMasm::FPatchableJump PJ2 = M.patchableBranch16(FMasm::NotEqual, Addr(Arg1, 0), Imm32(16));
				FMasm::FPatchableJump PJ3 = M.patchableBranch32(FMasm::NotEqual, Addr(Arg2, 0), Imm32(32));
				M.load64(Addr(Arg3, 0), Temp0);
				FMasm::FPatchableJump PJ4 = M.patchableBranch64(FMasm::NotEqual, Temp0, Imm64(64));
				FMasm::FPatchableJump PJ5 = M.patchableBranchTest32(FMasm::Zero, Temp0, Imm32(64));
				FMasm::FPatchableJump PJ6 = M.patchableBranchPtr(FMasm::NotEqual, Addr(Arg3, 0), ImmPtr(reinterpret_cast<void*>(64)));
				FMasm::FJump J7 = M.branchPtrWithPatch(FMasm::NotEqual, Temp0, DLPtr, ImmPtr(reinterpret_cast<void*>(64)));
				FMasm::FJump J8 = M.branch32WithPatch(FMasm::NotEqual, Addr(Arg2, 0), DL32, Imm32(32));
				FMasm::FPatchableJump PJ9 = M.patchableBranchPtrWithPatch(FMasm::NotEqual, Addr(Arg3, 0), DLPatchPtr, ImmPtr(reinterpret_cast<void*>(64)));
				FMasm::FPatchableJump PJ10 = M.patchableBranch32WithPatch(FMasm::NotEqual, Addr(Arg2, 0), DLPatch32, Imm32(32));
				M.move(Imm32(1), ReturnReg);
				FMasm::FPatchableJump PJDone = M.patchableJump();
				FMasm::FLabel Fail = M.Label();
				M.move(Imm32(0), ReturnReg);
				FMasm::FLabel End = M.Label();
				EmitEpilogue(M);

				(void)PtrVal;
				FLinkBuffer LB(M);
				FCodeLocationLabel FailLoc = LB.LocationOf(Fail);
				FCodeLocationLabel EndLoc = LB.LocationOf(End);
				for (const FMasm::FPatchableJump& PJ : {PJ1, PJ2, PJ3, PJ4, PJ5, PJ6, PJ9, PJ10})
				{
					LB.Link(PJ.Jump, FailLoc);
				}
				LB.Link(J7, FailLoc);
				LB.Link(J8, FailLoc);
				LB.Link(PJDone.Jump, EndLoc);

				TCompiledFunction<int32(uint8*, uint16*, uint32*, uint64*)> Fn(LB.FinalizeCode("arm64_patchable_branches", false));
				TestEqual(TEXT("all patchable branches fall through"), Fn(&B8, &B16, &B32, &B64), 1);
				TestEqual(TEXT("TryToDisassemble rich ARM64 function"), Fn.CodeRef().TryToDisassemble(TEXT("    ")), !!WITH_VERSE_VM_JIT_DISASSEMBLER);
			}
		});

		It("branch compaction shrinks short branches and preserves label locations", [this]()
		{
			FMasm M;
			FMasm::FJump J1 = M.branch32(FMasm::Equal, Arg0, Imm32(1));
			FMasm::FJump J2 = M.branchTest32(FMasm::NonZero, Arg0, Imm32(1 << 4));
			FMasm::FJump J3 = M.branch32(FMasm::GreaterThan, Arg0, Imm32(10));
			M.move(Imm32(100), ReturnReg);
			M.ret();
			J1.Link(&M);
			M.move(Imm32(1), ReturnReg);
			M.ret();
			J2.Link(&M);
			M.move(Imm32(2), ReturnReg);
			M.ret();
			J3.Link(&M);
			M.move(Imm32(3), ReturnReg);
			M.ret();

			const size_t UncompactedSize = M.Assembler.CodeSize();
			FLinkBuffer LB(M);
			TestTrue(TEXT("branch compaction shrank code size"), LB.Size() < UncompactedSize);
			TCompiledFunction<int32(int32)> Fn(LB.FinalizeCode("arm64_branch_compaction", false));
			TestEqual(TEXT("compacted branch 1"), Fn(1), 1);
			TestEqual(TEXT("compacted branch 2"), Fn(16), 2);
			TestEqual(TEXT("compacted branch 3"), Fn(11), 3);
			TestEqual(TEXT("compacted fallthrough"), Fn(5), 100);
		});

		It("jump islands with CVarUseRandomizingExecutableIslandAllocation", [this]()
		{
			struct FRandomIslandGuard
			{
				bool bPrev;
				FRandomIslandGuard()
					: bPrev(CVarUseRandomizingExecutableIslandAllocation.GetValueOnAnyThread())
				{
					CVarUseRandomizingExecutableIslandAllocation->Set(true);
				}
				~FRandomIslandGuard()
				{
					CVarUseRandomizingExecutableIslandAllocation->Set(bPrev);
				}
			} Guard;

			constexpr int32 NumTargets = 32;
			TArray<TCompiledFunction<int64(int64)>> Targets;
			Targets.Reserve(NumTargets);
			for (int32 i = 0; i < NumTargets; ++i)
			{
				Targets.Add(Compile<int64(int64)>("arm64_island_target", [i](FMasm& M) {
					M.add64(Imm32(i + 1), Arg0, ReturnReg);
					M.ret();
				}));
			}

			uintptr_t MinAddr = std::numeric_limits<uintptr_t>::max();
			uintptr_t MaxAddr = 0;
			int32 MinIdx = 0;
			int32 MaxIdx = 0;
			for (int32 i = 0; i < NumTargets; ++i)
			{
				const uintptr_t AddrVal = reinterpret_cast<uintptr_t>(Targets[i].CodeRef().Code().Get());
				if (AddrVal < MinAddr)
				{
					MinAddr = AddrVal;
					MinIdx = i;
				}
				if (AddrVal > MaxAddr)
				{
					MaxAddr = AddrVal;
					MaxIdx = i;
				}
			}
			TestTrue(TEXT("randomized island allocation spanned >128MB"), (MaxAddr - MinAddr) >= (uintptr_t(128) * 1024 * 1024));

			// Near call + repatch across distant regions (both forward and backward).
			for (int32 Round = 0; Round < 16; ++Round)
			{
				const int32 TargetA = (Round & 1) ? MinIdx : MaxIdx;
				const int32 TargetB = (Round & 1) ? MaxIdx : MinIdx;

				FMasm M;
				EmitPrologue(M);
				FMasm::FCall C = M.nearCall();
				EmitEpilogue(M);
				FLinkBuffer LB(M);
				LB.Link(C, FCodeLocationLabel(Targets[TargetA].CodeRef().Code().Get()));
				FCodeLocationNearCall CallLoc = LB.LocationOfNearCall(C);
				TCompiledFunction<int64(int64)> Caller(LB.FinalizeCode("arm64_island_near_call", false));
				TestEqual(TEXT("nearCall via jump island"), Caller(1000), int64(1000 + TargetA + 1));

				FMasm::RepatchNearCall(CallLoc, FCodeLocationLabel(Targets[TargetB].CodeRef().Code().Get()));
				TestEqual(TEXT("repatched nearCall via jump island"), Caller(1000), int64(1000 + TargetB + 1));
			}

			// Near tail call + patchable jump repatch across distant regions.
			for (int32 Round = 0; Round < 16; ++Round)
			{
				const int32 TargetA = (Round & 1) ? MinIdx : MaxIdx;
				const int32 TargetB = (Round & 1) ? MaxIdx : MinIdx;

				FMasm MTail;
				FMasm::FCall Tail = MTail.nearTailCall();
				FLinkBuffer LBTail(MTail);
				LBTail.Link(Tail, FCodeLocationLabel(Targets[TargetA].CodeRef().Code().Get()));
				FCodeLocationNearCall TailLoc = LBTail.LocationOfNearCall(Tail);
				TCompiledFunction<int64(int64)> TailCaller(LBTail.FinalizeCode("arm64_island_near_tail", false));
				TestEqual(TEXT("nearTailCall via jump island"), TailCaller(2000), int64(2000 + TargetA + 1));

				FMasm::RepatchNearCall(TailLoc, FCodeLocationLabel(Targets[TargetB].CodeRef().Code().Get()));
				TestEqual(TEXT("repatched nearTailCall via jump island"), TailCaller(2000), int64(2000 + TargetB + 1));

				FMasm MJmp;
				FMasm::FPatchableJump PJ = MJmp.patchableJump();
				FLinkBuffer LBJmp(MJmp);
				LBJmp.Link(PJ.Jump, FCodeLocationLabel(Targets[TargetA].CodeRef().Code().Get()));
				FCodeLocationLabel JmpLoc = LBJmp.LocationOf(PJ);
				TCompiledFunction<int64(int64)> JmpCaller(LBJmp.FinalizeCode("arm64_island_patchable_jmp", false));
				TestEqual(TEXT("patchableJump via jump island"), JmpCaller(3000), int64(3000 + TargetA + 1));

				FMasm::RepatchJump(JmpLoc.JumpAtOffset(0), FCodeLocationLabel(Targets[TargetB].CodeRef().Code().Get()));
				TestEqual(TEXT("repatched patchableJump via jump island"), JmpCaller(3000), int64(3000 + TargetB + 1));
			}
		});
	});
}


// ============================================================================
// ARM64 Spec 5: Floating Point (Float32, Double64, Conversions, Rounding, Cmp)
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64FloatingPointSpec,
	"VerseVMMacroAssembler.ARM64.FloatingPoint",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64FloatingPointSpec)

void FVerseVMMacroAssemblerARM64FloatingPointSpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Arithmetic, Bitwise, Min/Max, Unary, Rounding", [this]()
	{
		It("add/sub/mul/div/multiplyNeg/abs/negate/sqrt/and/or/min/max for Double and Float", [this]()
		{
			auto FnAddD = CompileFramed<double(double, double)>("addD", [](FMasm& M) { M.addDouble(FPArg0, FPArg1, FPReturnReg); });
			auto FnSubD = CompileFramed<double(double, double)>("subD", [](FMasm& M) { M.subDouble(FPArg0, FPArg1, FPReturnReg); });
			auto FnMulD = CompileFramed<double(double, double)>("mulD", [](FMasm& M) { M.mulDouble(FPArg0, FPArg1, FPReturnReg); });
			auto FnDivD = CompileFramed<double(double, double)>("divD", [](FMasm& M) { M.divDouble(FPArg0, FPArg1, FPReturnReg); });
			auto FnMNegD = CompileFramed<double(double, double)>("mnegD", [](FMasm& M) { M.multiplyNegDouble(FPArg0, FPArg1, FPReturnReg); });
			auto FnAbsD = CompileFramed<double(double)>("absD", [](FMasm& M) { M.absDouble(FPArg0, FPReturnReg); });
			auto FnNegD = CompileFramed<double(double)>("negD", [](FMasm& M) { M.negateDouble(FPArg0, FPReturnReg); });
			auto FnSqrtD = CompileFramed<double(double)>("sqrtD", [](FMasm& M) { M.sqrtDouble(FPArg0, FPReturnReg); });
			auto FnMinD = CompileFramed<double(double, double)>("minD", [](FMasm& M) { M.doubleMin(FPArg0, FPArg1, FPReturnReg); });
			auto FnMaxD = CompileFramed<double(double, double)>("maxD", [](FMasm& M) { M.doubleMax(FPArg0, FPArg1, FPReturnReg); });

			for (double A : {0.0, -0.0, 1.5, -2.5, 42.25})
			{
				TestTrue(TEXT("absDouble"), EqualDoubleBits(FnAbsD(A), std::fabs(A)));
				TestTrue(TEXT("negateDouble"), EqualDoubleBits(FnNegD(A), -A));
				if (A >= 0.0)
				{
					TestTrue(TEXT("sqrtDouble"), EqualDoubleBits(FnSqrtD(A), std::sqrt(A)));
				}
				for (double B : {1.0, -2.0, 4.0})
				{
					TestTrue(TEXT("addDouble"), EqualDoubleBits(FnAddD(A, B), A + B));
					TestTrue(TEXT("subDouble"), EqualDoubleBits(FnSubD(A, B), A - B));
					TestTrue(TEXT("mulDouble"), EqualDoubleBits(FnMulD(A, B), A * B));
					TestTrue(TEXT("divDouble"), EqualDoubleBits(FnDivD(A, B), A / B));
					TestTrue(TEXT("multiplyNegDouble"), EqualDoubleBits(FnMNegD(A, B), -(A * B)));
					TestTrue(TEXT("doubleMin"), EqualDoubleBits(FnMinD(A, B), A < B ? A : B));
					TestTrue(TEXT("doubleMax"), EqualDoubleBits(FnMaxD(A, B), A > B ? A : B));
				}
			}

			auto FnAddF = CompileFramed<float(float, float)>("addF", [](FMasm& M) { M.addFloat(FPArg0, FPArg1, FPReturnReg); });
			auto FnSubF = CompileFramed<float(float, float)>("subF", [](FMasm& M) { M.subFloat(FPArg0, FPArg1, FPReturnReg); });
			auto FnMulF = CompileFramed<float(float, float)>("mulF", [](FMasm& M) { M.mulFloat(FPArg0, FPArg1, FPReturnReg); });
			auto FnDivF = CompileFramed<float(float, float)>("divF", [](FMasm& M) { M.divFloat(FPArg0, FPArg1, FPReturnReg); });
			auto FnMNegF = CompileFramed<float(float, float)>("mnegF", [](FMasm& M) { M.multiplyNegFloat(FPArg0, FPArg1, FPReturnReg); });
			auto FnAbsF = CompileFramed<float(float)>("absF", [](FMasm& M) { M.absFloat(FPArg0, FPReturnReg); });
			auto FnNegF = CompileFramed<float(float)>("negF", [](FMasm& M) { M.negateFloat(FPArg0, FPReturnReg); });
			auto FnSqrtF = CompileFramed<float(float)>("sqrtF", [](FMasm& M) { M.sqrtFloat(FPArg0, FPReturnReg); });
			auto FnMinF = CompileFramed<float(float, float)>("minF", [](FMasm& M) { M.floatMin(FPArg0, FPArg1, FPReturnReg); });
			auto FnMaxF = CompileFramed<float(float, float)>("maxF", [](FMasm& M) { M.floatMax(FPArg0, FPArg1, FPReturnReg); });

			TestTrue(TEXT("addFloat"), EqualFloatBits(FnAddF(1.5f, -2.5f), -1.0f));
			TestTrue(TEXT("subFloat"), EqualFloatBits(FnSubF(1.5f, -2.5f), 4.0f));
			TestTrue(TEXT("mulFloat"), EqualFloatBits(FnMulF(3.0f, -4.5f), -13.5f));
			TestTrue(TEXT("divFloat"), EqualFloatBits(FnDivF(9.0f, 2.0f), 4.5f));
			TestTrue(TEXT("multiplyNegFloat"), EqualFloatBits(FnMNegF(3.0f, 4.0f), -12.0f));
			TestTrue(TEXT("absFloat"), EqualFloatBits(FnAbsF(-7.25f), 7.25f));
			TestTrue(TEXT("negateFloat"), EqualFloatBits(FnNegF(7.25f), -7.25f));
			TestTrue(TEXT("sqrtFloat"), EqualFloatBits(FnSqrtF(16.0f), 4.0f));
			TestTrue(TEXT("floatMin"), EqualFloatBits(FnMinF(3.0f, -1.0f), -1.0f));
			TestTrue(TEXT("floatMax"), EqualFloatBits(FnMaxF(3.0f, -1.0f), 3.0f));

			// Bitwise FP: andDouble/andFloat/orDouble/orFloat
			auto FnAndOrD = CompileFramed<uint64(uint64, uint64)>("andOrD", [](FMasm& M) {
				M.move64ToDouble(Arg0, FPTemp0);
				M.move64ToDouble(Arg1, FPTemp1);
				M.andDouble(FPTemp0, FPTemp1, FPTemp2);
				M.orDouble(FPTemp2, FPTemp0, FPTemp3);
				M.moveDoubleTo64(FPTemp3, ReturnReg);
			});
			TestEqual(TEXT("andDouble/orDouble"), FnAndOrD(0xf0f0f0f0f0f0f0f0ull, 0x0f0f0f0f0f0f0f0full), 0xf0f0f0f0f0f0f0f0ull);

			auto FnAndOrF = CompileFramed<uint32(uint32, uint32)>("andOrF", [](FMasm& M) {
				M.move32ToFloat(Arg0, FPTemp0);
				M.move32ToFloat(Arg1, FPTemp1);
				M.andFloat(FPTemp0, FPTemp1, FPTemp2);
				M.orFloat(FPTemp2, FPTemp1, FPTemp3);
				M.moveFloatTo32(FPTemp3, ReturnReg);
			});
			TestEqual(TEXT("andFloat/orFloat"), FnAndOrF(0x12345678u, 0x00ff00ffu), 0x00ff00ffu);
		});

		It("ceil/floor/trunc/roundTowardNearestInt/roundTowardZero (+ FRINT32Z/FRINT64Z if supported)", [this]()
		{
			auto FnCeilD = CompileFramed<double(double)>("ceilD", [](FMasm& M) { M.ceilDouble(FPArg0, FPReturnReg); });
			auto FnFloorD = CompileFramed<double(double)>("floorD", [](FMasm& M) { M.floorDouble(FPArg0, FPReturnReg); });
			auto FnTruncD = CompileFramed<double(double)>("truncD", [](FMasm& M) { M.truncDouble(FPArg0, FPReturnReg); });
			auto FnRniD = CompileFramed<double(double)>("rniD", [](FMasm& M) { M.roundTowardNearestIntDouble(FPArg0, FPReturnReg); });
			auto FnRtzD = CompileFramed<double(double)>("rtzD", [](FMasm& M) { M.roundTowardZeroDouble(FPArg0, FPReturnReg); });

			auto FnCeilF = CompileFramed<float(float)>("ceilF", [](FMasm& M) { M.ceilFloat(FPArg0, FPReturnReg); });
			auto FnFloorF = CompileFramed<float(float)>("floorF", [](FMasm& M) { M.floorFloat(FPArg0, FPReturnReg); });
			auto FnTruncF = CompileFramed<float(float)>("truncF", [](FMasm& M) { M.truncFloat(FPArg0, FPReturnReg); });
			auto FnRniF = CompileFramed<float(float)>("rniF", [](FMasm& M) { M.roundTowardNearestIntFloat(FPArg0, FPReturnReg); });
			auto FnRtzF = CompileFramed<float(float)>("rtzF", [](FMasm& M) { M.roundTowardZeroFloat(FPArg0, FPReturnReg); });

			for (double V : {-2.5, -1.5, -0.5, 0.0, 0.5, 1.5, 2.5, 3.7})
			{
				TestTrue(TEXT("ceilDouble"), EqualDoubleBits(FnCeilD(V), std::ceil(V)));
				TestTrue(TEXT("floorDouble"), EqualDoubleBits(FnFloorD(V), std::floor(V)));
				TestTrue(TEXT("truncDouble"), EqualDoubleBits(FnTruncD(V), std::trunc(V)));
				TestTrue(TEXT("roundTowardZeroDouble"), EqualDoubleBits(FnRtzD(V), std::trunc(V)));
				TestTrue(TEXT("roundTowardNearestIntDouble"), EqualDoubleBits(FnRniD(V), std::nearbyint(V)));
			}
			for (float V : {-2.5f, -1.5f, -0.5f, 0.0f, 0.5f, 1.5f, 2.5f, 3.7f})
			{
				TestTrue(TEXT("ceilFloat"), EqualFloatBits(FnCeilF(V), std::ceil(V)));
				TestTrue(TEXT("floorFloat"), EqualFloatBits(FnFloorF(V), std::floor(V)));
				TestTrue(TEXT("truncFloat"), EqualFloatBits(FnTruncF(V), std::trunc(V)));
				TestTrue(TEXT("roundTowardZeroFloat"), EqualFloatBits(FnRtzF(V), std::trunc(V)));
				TestTrue(TEXT("roundTowardNearestIntFloat"), EqualFloatBits(FnRniF(V), std::nearbyint(V)));
			}

			if (FMasm::supportsRoundFloatToIntegerFloat())
			{
				auto FnR32D = CompileFramed<double(double)>("r32zD", [](FMasm& M) { M.roundTowardZeroInt32Double(FPArg0, FPReturnReg); });
				auto FnR32F = CompileFramed<float(float)>("r32zF", [](FMasm& M) { M.roundTowardZeroInt32Float(FPArg0, FPReturnReg); });
				auto FnR64D = CompileFramed<double(double)>("r64zD", [](FMasm& M) { M.roundTowardZeroInt64Double(FPArg0, FPReturnReg); });
				auto FnR64F = CompileFramed<float(float)>("r64zF", [](FMasm& M) { M.roundTowardZeroInt64Float(FPArg0, FPReturnReg); });
				TestEqual(TEXT("roundTowardZeroInt32Double"), FnR32D(42.9), 42.0);
				TestEqual(TEXT("roundTowardZeroInt32Float"), FnR32F(-42.9f), -42.0f);
				TestEqual(TEXT("roundTowardZeroInt64Double"), FnR64D(1e12 + 0.5), 1e12);
				TestEqual(TEXT("roundTowardZeroInt64Float"), FnR64F(100.75f), 100.0f);
			}
		});
	});

	Describe("Conversions, Moves, Load/Store FP, Comparisons, Branches, and Conditional FP Moves", [this]()
	{
		It("convert* and truncate* (int32/uint32/int64/uint64 <-> float/double), move*To*, load/storeFloat/Double, Float16 & JSCVT if supported", [this]()
		{
			TestEqual(TEXT("convertInt32ToDouble"), CompileFramed<double(int32)>("i32_d", [](FMasm& M) { M.convertInt32ToDouble(Arg0, FPReturnReg); })(-42), -42.0);
			TestEqual(TEXT("convertInt32ToFloat"), CompileFramed<float(int32)>("i32_f", [](FMasm& M) { M.convertInt32ToFloat(Arg0, FPReturnReg); })(-42), -42.0f);
			TestEqual(TEXT("convertUInt32ToDouble"), CompileFramed<double(uint32)>("u32_d", [](FMasm& M) { M.convertUInt32ToDouble(Arg0, FPReturnReg); })(0xffffffffu), 4294967295.0);
			TestEqual(TEXT("convertUInt32ToFloat"), CompileFramed<float(uint32)>("u32_f", [](FMasm& M) { M.convertUInt32ToFloat(Arg0, FPReturnReg); })(12345u), 12345.0f);
			TestEqual(TEXT("convertInt64ToDouble"), CompileFramed<double(int64)>("i64_d", [](FMasm& M) { M.convertInt64ToDouble(Arg0, FPReturnReg); })(-1000000000000LL), -1e12);
			TestEqual(TEXT("convertInt64ToFloat"), CompileFramed<float(int64)>("i64_f", [](FMasm& M) { M.convertInt64ToFloat(Arg0, FPReturnReg); })(-123456LL), -123456.0f);
			TestEqual(TEXT("convertUInt64ToDouble"), CompileFramed<double(uint64)>("u64_d", [](FMasm& M) { M.convertUInt64ToDouble(Arg0, FPReturnReg); })(1000000000000ull), 1e12);
			TestEqual(TEXT("convertUInt64ToFloat"), CompileFramed<float(uint64)>("u64_f", [](FMasm& M) { M.convertUInt64ToFloat(Arg0, FPReturnReg); })(123456ull), 123456.0f);
			TestEqual(TEXT("convertFloatToDouble"), CompileFramed<double(float)>("f_d", [](FMasm& M) { M.convertFloatToDouble(FPArg0, FPReturnReg); })(1.25f), 1.25);
			TestEqual(TEXT("convertDoubleToFloat"), CompileFramed<float(double)>("d_f", [](FMasm& M) { M.convertDoubleToFloat(FPArg0, FPReturnReg); })(1.25), 1.25f);

			TestEqual(TEXT("truncateDoubleToInt32"), CompileFramed<int32(double)>("td_i32", [](FMasm& M) { M.truncateDoubleToInt32(FPArg0, ReturnReg); })(-42.9), -42);
			TestEqual(TEXT("truncateDoubleToUint32"), CompileFramed<uint32(double)>("td_u32", [](FMasm& M) { M.truncateDoubleToUint32(FPArg0, ReturnReg); })(4294967295.0), 0xffffffffu);
			TestEqual(TEXT("truncateDoubleToInt64"), CompileFramed<int64(double)>("td_i64", [](FMasm& M) { M.truncateDoubleToInt64(FPArg0, ReturnReg); })(-1e12 - 0.5), -1000000000000LL);
			TestEqual(TEXT("truncateDoubleToUint64"), CompileFramed<uint64(double)>("td_u64", [](FMasm& M) { M.truncateDoubleToUint64(FPArg0, ReturnReg); })(1e12 + 0.5), 1000000000000ull);
			TestEqual(TEXT("truncateFloatToInt32"), CompileFramed<int32(float)>("tf_i32", [](FMasm& M) { M.truncateFloatToInt32(FPArg0, ReturnReg); })(-42.9f), -42);
			TestEqual(TEXT("truncateFloatToUint32"), CompileFramed<uint32(float)>("tf_u32", [](FMasm& M) { M.truncateFloatToUint32(FPArg0, ReturnReg); })(12345.9f), 12345u);
			TestEqual(TEXT("truncateFloatToInt64"), CompileFramed<int64(float)>("tf_i64", [](FMasm& M) { M.truncateFloatToInt64(FPArg0, ReturnReg); })(-12345.9f), -12345LL);
			TestEqual(TEXT("truncateFloatToUint64"), CompileFramed<uint64(float)>("tf_u64", [](FMasm& M) { M.truncateFloatToUint64(FPArg0, ReturnReg); })(12345.9f), 12345ull);

			// moveDouble, moveZeroToDouble/Float/Float16/Vector, move64ToDouble(imm), move32ToFloat(imm), load/storeDouble/Float
			double DIn = 3.141592653589793, DOut = 0.0;
			float FIn = 2.5f, FOut = 0.0f;
			auto FnFPLoadStore = CompileFramed<void(double*, double*, float*, float*)>("fp_ls", [](FMasm& M) {
				M.loadDouble(Addr(Arg0, 0), FPTemp0);
				M.moveDouble(FPTemp0, FPTemp1);
				M.storeDouble(FPTemp1, Addr(Arg1, 0));
				M.loadFloat(Addr(Arg2, 0), FPTemp2);
				M.storeFloat(FPTemp2, Addr(Arg3, 0));
				M.moveZeroToDouble(FPTemp0);
				M.moveZeroToFloat(FPTemp1);
				M.moveZeroToFloat16(FPTemp2);
				M.moveZeroToVector(FPTemp3);
			});
			FnFPLoadStore(&DIn, &DOut, &FIn, &FOut);
			TestEqual(TEXT("load/move/storeDouble"), DOut, DIn);
			TestEqual(TEXT("load/storeFloat"), FOut, FIn);

			// move64ToDouble(Imm64) and move32ToFloat(Imm32) across 0, FP-encodable, and fallback immediates
			for (uint64 Bits : {0ull, 0x3ff0000000000000ull, 0x400921fb54442d18ull, 0xdeadbeefcafef00dull})
			{
				auto FnM64D = CompileFramed<uint64()>("m64_d_imm", [Bits](FMasm& M) {
					M.move64ToDouble(Imm64(static_cast<int64>(Bits)), FPTemp0);
					M.moveDoubleTo64(FPTemp0, ReturnReg);
				});
				TestEqual(TEXT("move64ToDouble(Imm64)"), FnM64D(), Bits);
			}
			for (uint32 Bits : {0u, 0x3f800000u, 0x40490fdbu, 0xdeadbeefu})
			{
				auto FnM32F = CompileFramed<uint32()>("m32_f_imm", [Bits](FMasm& M) {
					M.move32ToFloat(Imm32(static_cast<int32>(Bits)), FPTemp0);
					M.moveFloatTo32(FPTemp0, ReturnReg);
				});
				TestEqual(TEXT("move32ToFloat(Imm32)"), FnM32F(), Bits);
			}

			if (FMasm::supportsFloat16())
			{
				auto FnF16 = CompileFramed<uint32(uint32)>("f16_rt", [](FMasm& M) {
					M.move16ToFloat16(Arg0, FPTemp0);
					M.moveFloat16To16(FPTemp0, ReturnReg);
				});
				TestEqual(TEXT("move16ToFloat16/moveFloat16To16"), FnF16(0x3c00u) & 0xffffu, 0x3c00u);
				auto FnF16Imm = CompileFramed<uint32()>("f16_imm", [](FMasm& M) {
					M.move16ToFloat16(Imm32(0x3c00), FPTemp0);
					M.moveFloat16To16(FPTemp0, ReturnReg);
				});
				TestEqual(TEXT("move16ToFloat16(Imm32)"), FnF16Imm() & 0xffffu, 0x3c00u);
			}

			if (FMasm::supportsDoubleToInt32ConversionUsingJavaScriptSemantics())
			{
				auto FnJSCvt = CompileFramed<int32(double)>("fjcvtzs", [](FMasm& M) {
					M.convertDoubleToInt32UsingJavaScriptSemantics(FPArg0, ReturnReg);
				});
				TestEqual(TEXT("fjcvtzs 42.9"), FnJSCvt(42.9), 42);
				TestEqual(TEXT("fjcvtzs 2^32 + 5"), FnJSCvt(4294967301.0), 5);
				TestEqual(TEXT("fjcvtzs NaN"), FnJSCvt(std::numeric_limits<double>::quiet_NaN()), 0);
			}
		});

		It("compareDouble/Float/WithZero, branchDouble/Float/WithZero/NonZero/ZeroOrNaN, branchConvertDoubleToInt32, branchTruncateDoubleToInt32, moveConditionallyDouble/Float/AfterFPCompare", [this]()
		{
			static const double DTest[] = {-2.0, -0.0, 0.0, 2.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()};
			for (EDoubleCondition Cond : AllDoubleConditions())
			{
				auto FnCmpD = CompileFramed<int32(double, double)>("cmpD", [Cond](FMasm& M) { M.compareDouble(Cond, FPArg0, FPArg1, ReturnReg); });
				auto FnCmpDZ = CompileFramed<int32(double)>("cmpDZ", [Cond](FMasm& M) { M.compareDoubleWithZero(Cond, FPArg0, ReturnReg); });
				auto FnCmpF = CompileFramed<int32(float, float)>("cmpF", [Cond](FMasm& M) { M.compareFloat(Cond, FPArg0, FPArg1, ReturnReg); });
				auto FnCmpFZ = CompileFramed<int32(float)>("cmpFZ", [Cond](FMasm& M) { M.compareFloatWithZero(Cond, FPArg0, ReturnReg); });
				auto FnBrD = CompileFramed<int32(double, double)>("brD", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchDouble(Cond, FPArg0, FPArg1);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnBrDZ = CompileFramed<int32(double)>("brDZ", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchDoubleWithZero(Cond, FPArg0);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnBrF = CompileFramed<int32(float, float)>("brF", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchFloat(Cond, FPArg0, FPArg1);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnBrFZ = CompileFramed<int32(float)>("brFZ", [Cond](FMasm& M) {
					FMasm::FJump J = M.branchFloatWithZero(Cond, FPArg0);
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					J.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				auto FnMCD = CompileFramed<int32(double, double)>("mcD", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.move(Imm32(0), Temp1);
					M.moveConditionallyDouble(Cond, FPArg0, FPArg1, Temp0, Temp1, ReturnReg);
				});
				auto FnMCDZ = CompileFramed<int32(double)>("mcDZ", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.move(Imm32(0), Temp1);
					M.moveConditionallyDoubleWithZero(Cond, FPArg0, Temp0, Temp1, ReturnReg);
				});
				auto FnMCF = CompileFramed<int32(float, float)>("mcF", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.move(Imm32(0), Temp1);
					M.moveConditionallyFloat(Cond, FPArg0, FPArg1, Temp0, Temp1, ReturnReg);
				});
				auto FnMCFZ = CompileFramed<int32(float)>("mcFZ", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.move(Imm32(0), Temp1);
					M.moveConditionallyFloatWithZero(Cond, FPArg0, Temp0, Temp1, ReturnReg);
				});
				auto FnMCAfter = CompileFramed<int32(double, double)>("mcAfter", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.move(Imm32(0), Temp1);
					M.compareOnFlagsDouble(FPArg0, FPArg1);
					M.moveConditionallyAfterFloatingPointCompare<64>(Cond, Temp0, Temp1, ReturnReg);
				});
				auto FnMDCD = CompileFramed<double(double, double)>("mdcD", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(2), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionallyDouble(Cond, FPArg0, FPArg1, FPTemp0, FPTemp1, FPReturnReg);
				});
				auto FnMDCDZ = CompileFramed<double(double)>("mdcDZ", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(2), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionallyDoubleWithZero(Cond, FPArg0, FPTemp0, FPTemp1, FPReturnReg);
				});
				auto FnMDCF = CompileFramed<double(float, float)>("mdcF", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(2), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionallyFloat(Cond, FPArg0, FPArg1, FPTemp0, FPTemp1, FPReturnReg);
				});
				auto FnMDCFZ = CompileFramed<double(float)>("mdcFZ", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(2), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.moveDoubleConditionallyFloatWithZero(Cond, FPArg0, FPTemp0, FPTemp1, FPReturnReg);
				});
				auto FnMDCAfter = CompileFramed<double(double, double)>("mdcAfter", [Cond](FMasm& M) {
					M.move(Imm32(1), Temp0); M.convertInt32ToDouble(Temp0, FPTemp0);
					M.move(Imm32(2), Temp1); M.convertInt32ToDouble(Temp1, FPTemp1);
					M.compareOnFlagsDouble(FPArg0, FPArg1);
					M.moveDoubleConditionallyAfterFloatingPointCompare<64>(Cond, FPTemp0, FPTemp1, FPReturnReg);
				});

				for (double A : DTest)
				{
					int32 ExpZ = EvalDoubleCond(Cond, A, 0.0) ? 1 : 0;
					TestEqual(TEXT("compareDoubleWithZero"), FnCmpDZ(A), ExpZ);
					TestEqual(TEXT("compareFloatWithZero"), FnCmpFZ(static_cast<float>(A)), ExpZ);
					TestEqual(TEXT("branchDoubleWithZero"), FnBrDZ(A), ExpZ);
					TestEqual(TEXT("branchFloatWithZero"), FnBrFZ(static_cast<float>(A)), ExpZ);
					TestEqual(TEXT("moveConditionallyDoubleWithZero"), FnMCDZ(A), ExpZ);
					TestEqual(TEXT("moveConditionallyFloatWithZero"), FnMCFZ(static_cast<float>(A)), ExpZ);
					TestEqual(TEXT("moveDoubleConditionallyDoubleWithZero"), FnMDCDZ(A), ExpZ ? 1.0 : 2.0);
					TestEqual(TEXT("moveDoubleConditionallyFloatWithZero"), FnMDCFZ(static_cast<float>(A)), ExpZ ? 1.0 : 2.0);
					for (double B : DTest)
					{
						int32 Exp = EvalDoubleCond(Cond, A, B) ? 1 : 0;
						TestEqual(TEXT("compareDouble"), FnCmpD(A, B), Exp);
						TestEqual(TEXT("compareFloat"), FnCmpF(static_cast<float>(A), static_cast<float>(B)), Exp);
						TestEqual(TEXT("branchDouble"), FnBrD(A, B), Exp);
						TestEqual(TEXT("branchFloat"), FnBrF(static_cast<float>(A), static_cast<float>(B)), Exp);
						TestEqual(TEXT("moveConditionallyDouble"), FnMCD(A, B), Exp);
						TestEqual(TEXT("moveConditionallyFloat"), FnMCF(static_cast<float>(A), static_cast<float>(B)), Exp);
						TestEqual(TEXT("moveConditionallyAfterFPCompare"), FnMCAfter(A, B), Exp);
						TestEqual(TEXT("moveDoubleConditionallyDouble"), FnMDCD(A, B), Exp ? 1.0 : 2.0);
						TestEqual(TEXT("moveDoubleConditionallyFloat"), FnMDCF(static_cast<float>(A), static_cast<float>(B)), Exp ? 1.0 : 2.0);
						TestEqual(TEXT("moveEDoubleConditionallyAfterFPCompare"), FnMDCAfter(A, B), Exp ? 1.0 : 2.0);
					}
				}
			}

			// branchDoubleNonZero & branchDoubleZeroOrNaN
			auto FnNZ = CompileFramed<int32(double)>("brD_nz", [](FMasm& M) {
				FMasm::FJump J = M.branchDoubleNonZero(FPArg0, FPTemp0);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			auto FnZNaN = CompileFramed<int32(double)>("brD_znan", [](FMasm& M) {
				FMasm::FJump J = M.branchDoubleZeroOrNaN(FPArg0, FPTemp0);
				M.move(Imm32(0), ReturnReg);
				FMasm::FJump Done = M.jump();
				J.Link(&M);
				M.move(Imm32(1), ReturnReg);
				Done.Link(&M);
			});
			for (double V : DTest)
			{
				bool bZeroOrNaN = (V == 0.0) || std::isnan(V);
				TestEqual(TEXT("branchDoubleNonZero"), FnNZ(V), bZeroOrNaN ? 0 : 1);
				TestEqual(TEXT("branchDoubleZeroOrNaN"), FnZNaN(V), bZeroOrNaN ? 1 : 0);
			}

			// branchConvertDoubleToInt32 & branchTruncateDoubleToInt32
			auto FnBrCvt = CompileFramed<int64(double)>("brCvtD2I", [](FMasm& M) {
				FMasm::FJumpList Fail;
				M.branchConvertDoubleToInt32(FPArg0, ReturnReg, Fail, FPTemp0, true);
				FMasm::FJump Done = M.jump();
				Fail.Link(&M);
				M.move(Imm64(-999999999999LL), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("branchConvertDoubleToInt32 42.0"), FnBrCvt(42.0), int64(42));
			TestEqual(TEXT("branchConvertDoubleToInt32 42.5 fails"), FnBrCvt(42.5), -999999999999LL);
			TestEqual(TEXT("branchConvertDoubleToInt32 -0.0 fails"), FnBrCvt(-0.0), -999999999999LL);
			TestEqual(TEXT("branchConvertDoubleToInt32 NaN fails"), FnBrCvt(std::numeric_limits<double>::quiet_NaN()), -999999999999LL);

			auto FnBrTrunc = CompileFramed<int64(double)>("brTruncD2I", [](FMasm& M) {
				FMasm::FJump Fail = M.branchTruncateDoubleToInt32(FPArg0, ReturnReg, FMasm::BranchIfTruncateFailed);
				M.signExtend32To64(ReturnReg, ReturnReg);
				FMasm::FJump Done = M.jump();
				Fail.Link(&M);
				M.move(Imm64(-888888888888LL), ReturnReg);
				Done.Link(&M);
			});
			TestEqual(TEXT("branchTruncateDoubleToInt32 -42.9"), FnBrTrunc(-42.9), int64(-42));
			TestEqual(TEXT("branchTruncateDoubleToInt32 overflow fails"), FnBrTrunc(1e12), -888888888888LL);
		});
	});
}


// ============================================================================
// ARM64 Spec 6: Atomics, Load-Acquire, Store-Release, LL/SC, CAS, Fences
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64AtomicsSpec,
	"VerseVMMacroAssembler.ARM64.Atomics",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64AtomicsSpec)

void FVerseVMMacroAssemblerARM64AtomicsSpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Fences, Acquire/Release, LL/SC, Depend, Strong/Weak CAS, Atomic Xchg", [this]()
	{
		It("memoryFence, storeFence, loadFence, depend32/64, loadAcq*, storeRel*", [this]()
		{
			uint8 B8 = 0x85;
			uint16 B16 = 0x8123;
			uint32 B32 = 0x80001234u;
			uint64 B64 = 0x123456789abcdef0ull;

			auto FnFences = CompileFramed<uint64(uint8*, uint16*, uint32*, uint64*)>("fences_acqrel", [](FMasm& M) {
				M.memoryFence();
				M.storeFence();
				M.loadFence();

				M.loadAcq8(Addr(Arg0, 0), Temp0);
				M.loadAcq8SignedExtendTo32(Addr(Arg0, 0), Temp1);
				M.loadAcq8SignedExtendTo64(Addr(Arg0, 0), Temp2);
				M.loadAcq16(Addr(Arg1, 0), Temp3);
				M.loadAcq16SignedExtendTo32(Addr(Arg1, 0), Temp4);
				M.loadAcq16SignedExtendTo64(Addr(Arg1, 0), Temp5);
				M.loadAcq32(Addr(Arg2, 0), Temp6);
				M.loadAcq32SignedExtendTo64(Addr(Arg2, 0), Temp7);

				M.move(Imm32(0x42), Temp0);
				M.storeRel8(Temp0, Addr(Arg0, 0));
				M.move(Imm32(0x4242), Temp1);
				M.storeRel16(Temp1, Addr(Arg1, 0));
				M.move(Imm32(0x42424242), Temp2);
				M.storeRel32(Temp2, Addr(Arg2, 0));
				M.loadAcq64(Addr(Arg3, 0), ReturnReg);
				M.depend32(ReturnReg, Temp3);
				M.depend64(ReturnReg, Temp4);
				M.add64(Temp3, ReturnReg);
				M.add64(Temp4, ReturnReg);
				M.move(Imm64(0x1122334455667788LL), Temp5);
				M.storeRel64(Temp5, Addr(Arg3, 0));
			});
			TestEqual(TEXT("loadAcq64 + depend32/64"), FnFences(&B8, &B16, &B32, &B64), 0x123456789abcdef0ull);
			TestEqual(TEXT("storeRel8"), B8, static_cast<uint8>(0x42));
			TestEqual(TEXT("storeRel16"), B16, static_cast<uint16>(0x4242));
			TestEqual(TEXT("storeRel32"), B32, 0x42424242u);
			TestEqual(TEXT("storeRel64"), B64, 0x1122334455667788ull);
		});

		It("loadLink/loadLinkAcq + storeCond/storeCondRel (8/16/32/64)", [this]()
		{
			auto TestLLSC = [this](auto EmitLL, auto EmitSC, auto& Slot, auto NewVal, const TCHAR* Name)
			{
				auto Fn = CompileFramed<uint64(void*, uint64)>("llsc", [EmitLL, EmitSC](FMasm& M) {
					FMasm::FLabel Retry = M.Label();
					EmitLL(M, Addr(Arg0, 0), Temp0);
					EmitSC(M, Arg1, Addr(Arg0, 0), Temp1);
					M.branchTest32(FMasm::NonZero, Temp1).LinkTo(Retry, &M);
					M.move(Temp0, ReturnReg);
				});
				auto Old = Slot;
				uint64 Ret = Fn(&Slot, static_cast<uint64>(NewVal));
				TestEqual(Name, Ret, static_cast<uint64>(Old));
				TestEqual(Name, Slot, NewVal);
			};

			uint8 S8 = 0x11;
			uint16 S16 = 0x1122;
			uint32 S32 = 0x11223344u;
			uint64 S64 = 0x1122334455667788ull;

			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLink8(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCond8(S, A, R); }, S8, uint8(0x22), TEXT("ll/sc 8"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLinkAcq8(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCondRel8(S, A, R); }, S8, uint8(0x33), TEXT("llacq/screl 8"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLink16(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCond16(S, A, R); }, S16, uint16(0x2233), TEXT("ll/sc 16"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLinkAcq16(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCondRel16(S, A, R); }, S16, uint16(0x3344), TEXT("llacq/screl 16"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLink32(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCond32(S, A, R); }, S32, 0x22334455u, TEXT("ll/sc 32"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLinkAcq32(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCondRel32(S, A, R); }, S32, 0x33445566u, TEXT("llacq/screl 32"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLink64(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCond64(S, A, R); }, S64, 0x2233445566778899ull, TEXT("ll/sc 64"));
			TestLLSC([](FMasm& M, FAddress A, RegisterID D) { M.loadLinkAcq64(A, D); }, [](FMasm& M, RegisterID S, FAddress A, RegisterID R) { M.storeCondRel64(S, A, R); }, S64, 0x33445566778899aaull, TEXT("llacq/screl 64"));
		});

		It("atomicStrongCAS*, atomicRelaxedStrongCAS*, branchAtomicWeakCAS*, branchAtomicRelaxedWeakCAS* (8/16/32/64)", [this]()
		{
			auto TestStrongCAS = [this](auto EmitCAS, auto& Slot, auto Expected, auto Desired, bool bShouldSucceed, const TCHAR* Name)
			{
				auto Fn = CompileFramed<uint32(void*, uint64, uint64)>("scas", [EmitCAS](FMasm& M) {
					M.move(Arg1, Temp0);
					// ReturnReg aliases Arg0, which must survive a failed store-exclusive for the retry.
					EmitCAS(M, FMasm::Success, Temp0, Arg2, Addr(Arg0, 0), Temp1);
					M.move(Temp1, ReturnReg);
				});
				uint32 Ok = Fn(&Slot, static_cast<uint64>(Expected), static_cast<uint64>(Desired));
				TestEqual(Name, Ok, bShouldSucceed ? 1u : 0u);
				if (bShouldSucceed)
				{
					TestEqual(Name, Slot, Desired);
				}
			};

			auto TestWeakBranchCAS = [this](auto EmitBrCAS, auto& Slot, auto Expected, auto Desired, const TCHAR* Name)
			{
				auto Fn = CompileFramed<uint32(void*, uint64, uint64)>("wcas", [EmitBrCAS](FMasm& M) {
					FMasm::FLabel Retry = M.Label();
					M.move(Arg1, Temp0);
					FMasm::FJumpList Ok = EmitBrCAS(M, FMasm::Success, Temp0, Arg2, Addr(Arg0, 0));
					// Retry on spurious LL/SC failure only when expected still matches memory
					M.move(Imm32(0), ReturnReg);
					FMasm::FJump Done = M.jump();
					Ok.Link(&M);
					M.move(Imm32(1), ReturnReg);
					Done.Link(&M);
				});
				uint32 Res = Fn(&Slot, static_cast<uint64>(Expected), static_cast<uint64>(Desired));
				// Weak CAS may spuriously fail on LL/SC; if it failed while value matched, retry once.
				if (Res == 0 && Slot == Expected)
				{
					Res = Fn(&Slot, static_cast<uint64>(Expected), static_cast<uint64>(Desired));
				}
				TestEqual(Name, Res, 1u);
				TestEqual(Name, Slot, Desired);
			};

			uint8 S8 = 0x10;
			uint16 S16 = 0x1020;
			uint32 S32 = 0x10203040u;
			uint64 S64 = 0x1020304050607080ull;

			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS8(C, E, N, A, R); }, S8, uint8(0x99), uint8(0x20), false, TEXT("atomicStrongCAS8 fail"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS8(C, E, N, A, R); }, S8, uint8(0x10), uint8(0x20), true, TEXT("atomicStrongCAS8 ok"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicRelaxedStrongCAS8(C, E, N, A, R); }, S8, uint8(0x20), uint8(0x30), true, TEXT("atomicRelaxedStrongCAS8 ok"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicWeakCAS8(C, E, N, A); }, S8, uint8(0x30), uint8(0x40), TEXT("branchAtomicWeakCAS8"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicRelaxedWeakCAS8(C, E, N, A); }, S8, uint8(0x40), uint8(0x50), TEXT("branchAtomicRelaxedWeakCAS8"));

			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS16(C, E, N, A, R); }, S16, uint16(0x9999), uint16(0x2030), false, TEXT("atomicStrongCAS16 fail"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS16(C, E, N, A, R); }, S16, uint16(0x1020), uint16(0x2030), true, TEXT("atomicStrongCAS16 ok"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicRelaxedStrongCAS16(C, E, N, A, R); }, S16, uint16(0x2030), uint16(0x3040), true, TEXT("atomicRelaxedStrongCAS16 ok"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicWeakCAS16(C, E, N, A); }, S16, uint16(0x3040), uint16(0x4050), TEXT("branchAtomicWeakCAS16"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicRelaxedWeakCAS16(C, E, N, A); }, S16, uint16(0x4050), uint16(0x5060), TEXT("branchAtomicRelaxedWeakCAS16"));

			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS32(C, E, N, A, R); }, S32, 0x99999999u, 0x20304050u, false, TEXT("atomicStrongCAS32 fail"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS32(C, E, N, A, R); }, S32, 0x10203040u, 0x20304050u, true, TEXT("atomicStrongCAS32 ok"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicRelaxedStrongCAS32(C, E, N, A, R); }, S32, 0x20304050u, 0x30405060u, true, TEXT("atomicRelaxedStrongCAS32 ok"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicWeakCAS32(C, E, N, A); }, S32, 0x30405060u, 0x40506070u, TEXT("branchAtomicWeakCAS32"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicRelaxedWeakCAS32(C, E, N, A); }, S32, 0x40506070u, 0x50607080u, TEXT("branchAtomicRelaxedWeakCAS32"));

			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS64(C, E, N, A, R); }, S64, 0x9999ull, 0x2030405060708090ull, false, TEXT("atomicStrongCAS64 fail"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicStrongCAS64(C, E, N, A, R); }, S64, 0x1020304050607080ull, 0x2030405060708090ull, true, TEXT("atomicStrongCAS64 ok"));
			TestStrongCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A, RegisterID R) { M.atomicRelaxedStrongCAS64(C, E, N, A, R); }, S64, 0x2030405060708090ull, 0x30405060708090a0ull, true, TEXT("atomicRelaxedStrongCAS64 ok"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicWeakCAS64(C, E, N, A); }, S64, 0x30405060708090a0ull, 0x405060708090a0b0ull, TEXT("branchAtomicWeakCAS64"));
			TestWeakBranchCAS([](FMasm& M, EStatusCondition C, RegisterID E, RegisterID N, FAddress A) { return M.branchAtomicRelaxedWeakCAS64(C, E, N, A); }, S64, 0x405060708090a0b0ull, 0x5060708090a0b0c0ull, TEXT("branchAtomicRelaxedWeakCAS64"));
		});

		It("LSE atomicXchg, atomicXchgAdd, atomicXchgXor, atomicXchgOr, atomicXchgClear (8/16/32/64) when supportsLSE()", [this]()
		{
			if (!FMasm::supportsLSE())
			{
				return;
			}

			auto RunXchg = [this](auto Emit, auto& Slot, auto ArgVal, auto ExpNew, const TCHAR* Name)
			{
				auto Fn = CompileFramed<uint64(void*, uint64)>("axchg", [Emit](FMasm& M) {
					Emit(M, Arg1, Addr(Arg0, 0), ReturnReg);
				});
				auto Old = Slot;
				uint64 Ret = Fn(&Slot, static_cast<uint64>(ArgVal));
				TestEqual(Name, Ret, static_cast<uint64>(Old));
				TestEqual(Name, Slot, ExpNew);
			};

			uint8 A8 = 0x10;
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgAdd8(S, A, D); }, A8, uint8(0x05), uint8(0x15), TEXT("atomicXchgAdd8"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgXor8(S, A, D); }, A8, uint8(0x0f), uint8(0x1a), TEXT("atomicXchgXor8"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgOr8(S, A, D); }, A8, uint8(0x80), uint8(0x9a), TEXT("atomicXchgOr8"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgClear8(S, A, D); }, A8, uint8(0x0a), uint8(0x90), TEXT("atomicXchgClear8"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchg8(S, A, D); }, A8, uint8(0x42), uint8(0x42), TEXT("atomicXchg8"));

			uint16 A16 = 0x1000;
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgAdd16(S, A, D); }, A16, uint16(0x0055), uint16(0x1055), TEXT("atomicXchgAdd16"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgXor16(S, A, D); }, A16, uint16(0x00ff), uint16(0x10aa), TEXT("atomicXchgXor16"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgOr16(S, A, D); }, A16, uint16(0x8000), uint16(0x90aa), TEXT("atomicXchgOr16"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgClear16(S, A, D); }, A16, uint16(0x00aa), uint16(0x9000), TEXT("atomicXchgClear16"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchg16(S, A, D); }, A16, uint16(0x4242), uint16(0x4242), TEXT("atomicXchg16"));

			uint32 A32 = 0x10000000u;
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgAdd32(S, A, D); }, A32, 0x55u, 0x10000055u, TEXT("atomicXchgAdd32"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgXor32(S, A, D); }, A32, 0xffu, 0x100000aau, TEXT("atomicXchgXor32"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgOr32(S, A, D); }, A32, 0x80000000u, 0x900000aau, TEXT("atomicXchgOr32"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgClear32(S, A, D); }, A32, 0xaau, 0x90000000u, TEXT("atomicXchgClear32"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchg32(S, A, D); }, A32, 0x42424242u, 0x42424242u, TEXT("atomicXchg32"));

			uint64 A64 = 0x1000000000000000ull;
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgAdd64(S, A, D); }, A64, 0x55ull, 0x1000000000000055ull, TEXT("atomicXchgAdd64"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgXor64(S, A, D); }, A64, 0xffull, 0x10000000000000aaull, TEXT("atomicXchgXor64"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgOr64(S, A, D); }, A64, 0x8000000000000000ull, 0x90000000000000aaull, TEXT("atomicXchgOr64"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchgClear64(S, A, D); }, A64, 0xaaull, 0x9000000000000000ull, TEXT("atomicXchgClear64"));
			RunXchg([](FMasm& M, RegisterID S, FAddress A, RegisterID D) { M.atomicXchg64(S, A, D); }, A64, 0x4242424242424242ull, 0x4242424242424242ull, TEXT("atomicXchg64"));
		});
	});
}


// ============================================================================
// ARM64 Spec 7: Host Info, Executable Memory Lifecycle, and Sum Loop
// ============================================================================

BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerARM64LifecycleSpec,
	"VerseVMMacroAssembler.ARM64.Lifecycle",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerARM64LifecycleSpec)

void FVerseVMMacroAssemblerARM64LifecycleSpec::Define()
{
	using namespace Verse;
	using namespace Verse::MasmARM64Test;

	Describe("Host info, backward loop, and executable memory lifecycle", [this]()
	{
		It("logs ARM64 host capabilities, runs backward sum loop, and reports IsJITPC", [this]()
		{
			ULANG_LOGF(Display,
				"VerseVMMacroAssembler: running on ARM64 host (PLATFORM_CPU_ARM_FAMILY=%d, sizeof(void*)=%zu, WITH_VERSE_VM_JIT=%d, WITH_VERSE_VM_JIT_DISASSEMBLER=%d, LSE=%d, FRINT=%d, Float16=%d, JSCVT=%d)",
				PLATFORM_CPU_ARM_FAMILY, sizeof(void*), WITH_VERSE_VM_JIT, WITH_VERSE_VM_JIT_DISASSEMBLER,
				FMasm::supportsLSE(), FMasm::supportsRoundFloatToIntegerFloat(), FMasm::supportsFloat16(), FMasm::supportsDoubleToInt32ConversionUsingJavaScriptSemantics());

			auto FnSum = CompileFramed<int64(int64)>("arm64_sum_loop", [](FMasm& M) {
				M.move(Imm64(0), Temp0);
				FMasm::FLabel Loop = M.Label();
				FMasm::FJump Done = M.branch64(FMasm::LessThanOrEqual, Arg0, Imm32(0));
				M.add64(Arg0, Temp0);
				M.sub64(Imm32(1), Arg0);
				M.jump().LinkTo(Loop, &M);
				Done.Link(&M);
				M.move(Temp0, ReturnReg);
			});
			TestEqual(TEXT("sum(0)"), FnSum(0), int64(0));
			TestEqual(TEXT("sum(10)"), FnSum(10), int64(55));
			TestEqual(TEXT("sum(100)"), FnSum(100), int64(5050));

			void* RawPtr = nullptr;
			{
				auto FnConst = Compile<int64()>("arm64_lifecycle", [](FMasm& M) {
					M.move(Imm32(42), ReturnReg);
					M.ret();
				});
				RawPtr = FnConst.CodeRef().Code().Get();
				TestTrue(TEXT("IsJITPC true for live code"), FExecutableAllocator::Get().IsJITPC(RawPtr));
				TestEqual(TEXT("constant 42"), FnConst(), int64(42));
			}
			TestTrue(TEXT("IsJITPC remains true for pool address"), RawPtr != nullptr && FExecutableAllocator::Get().IsJITPC(RawPtr));
		});
	});
}

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY
