// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/JIT/VVMJITConfig.h"

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY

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


// ============================================================================
// Test Helpers
// ============================================================================

// Shared by the VerseVMMacroAssembler* specs: compiles a tiny function through FMacroAssembler and FLinkBuffer,
// calls it through a C function pointer with the host ABI, and provides the edge values and C++ reference
// evaluators the per-emitter tests compare against.
namespace Verse::MasmTest
{
using FMasm = FMacroAssembler;
using RegisterID = FMasm::RegisterID;
using FPRegisterID = FMasm::FPRegisterID;
using FAddress = FMasm::FAddress;
using FBaseIndex = FMasm::FBaseIndex;
using FAbsoluteAddress = FMasm::FAbsoluteAddress;
using EScale = FMasm::EScale;
using ERelationalCondition = FMasm::ERelationalCondition;
using EResultCondition = FMasm::EResultCondition;
using EDoubleCondition = FMasm::EDoubleCondition;
using EStatusCondition = FMasm::EStatusCondition;

inline FMasm::FTrustedImm32 Imm32(int32 Value) { return FMasm::FTrustedImm32(Value); }
inline FMasm::FTrustedImm64 Imm64(int64 Value) { return FMasm::FTrustedImm64(Value); }
inline FMasm::FTrustedImmPtr ImmPtr(const void* Value) { return FMasm::FTrustedImmPtr(Value); }
inline FAddress Addr(RegisterID Base, int32 Offset = 0) { return FAddress(Base, Offset); }
inline FBaseIndex Indexed(RegisterID Base, RegisterID Index, EScale Scale, int32 Offset = 0) { return FBaseIndex(Base, Index, Scale, Offset); }
inline FAbsoluteAddress Absolute(const void* Ptr) { return FAbsoluteAddress(Ptr); }

// Host C calling convention.
#if PLATFORM_WINDOWS
constexpr RegisterID WinIntArgs[4] = {X86Registers::RCX, X86Registers::RDX, X86Registers::R8, X86Registers::R9};
constexpr RegisterID CalleeSavedGPRs[] = {X86Registers::RBX, X86Registers::RBP, X86Registers::RSI, X86Registers::RDI, X86Registers::R12, X86Registers::R13, X86Registers::R14, X86Registers::R15};
constexpr int32 NumCalleeSavedFPRs = 10; // XMM6..XMM15
constexpr int32 ShadowSpaceBytes = 32;
#else
constexpr RegisterID SysVIntArgs[6] = {X86Registers::RDI, X86Registers::RSI, X86Registers::RDX, X86Registers::RCX, X86Registers::R8, X86Registers::R9};
constexpr RegisterID CalleeSavedGPRs[] = {X86Registers::RBX, X86Registers::RBP, X86Registers::R12, X86Registers::R13, X86Registers::R14, X86Registers::R15};
constexpr int32 NumCalleeSavedFPRs = 0;
constexpr int32 ShadowSpaceBytes = 0;
#endif
constexpr int32 NumCalleeSavedGPRs = static_cast<int32>(sizeof(CalleeSavedGPRs) / sizeof(CalleeSavedGPRs[0]));

// Register of the integer parameter at PositionalIndex in the signature, being the IntegerIndex-th integer parameter.
// Windows assigns argument registers by position, SysV by class, so mixed int/double signatures differ.
constexpr RegisterID IntArg(int32 PositionalIndex, int32 IntegerIndex)
{
#if PLATFORM_WINDOWS
	(void)IntegerIndex;
	return WinIntArgs[PositionalIndex];
#else
	(void)PositionalIndex;
	return SysVIntArgs[IntegerIndex];
#endif
}

constexpr FPRegisterID FPArg(int32 PositionalIndex, int32 FPIndex)
{
#if PLATFORM_WINDOWS
	(void)FPIndex;
	return static_cast<FPRegisterID>(X86Registers::XMM0 + PositionalIndex);
#else
	(void)PositionalIndex;
	return static_cast<FPRegisterID>(X86Registers::XMM0 + FPIndex);
#endif
}

// Integer-only signatures.
constexpr RegisterID Arg0 = IntArg(0, 0);
constexpr RegisterID Arg1 = IntArg(1, 1);
constexpr RegisterID Arg2 = IntArg(2, 2);
constexpr RegisterID Arg3 = IntArg(3, 3);
constexpr RegisterID ReturnReg = X86Registers::RAX;
// Double-only signatures.
constexpr FPRegisterID FPArg0 = FPArg(0, 0);
constexpr FPRegisterID FPArg1 = FPArg(1, 1);
constexpr FPRegisterID FPArg2 = FPArg(2, 2);
constexpr FPRegisterID FPArg3 = FPArg(3, 3);
constexpr FPRegisterID FPReturnReg = X86Registers::XMM0;

// Registers a framed test body may clobber freely. They are callee-saved on both ABIs (restored by the frame)
// or caller-saved and never used for arguments. R11 is the macro assembler's own scratch register.
constexpr RegisterID Temp0 = X86Registers::RBX;
constexpr RegisterID Temp1 = X86Registers::R12;
constexpr RegisterID Temp2 = X86Registers::R13;
constexpr RegisterID Temp3 = X86Registers::R14;
constexpr RegisterID Temp4 = X86Registers::R15;
constexpr RegisterID Temp5 = X86Registers::RBP;
constexpr RegisterID Temp6 = X86Registers::R10;
constexpr FPRegisterID FPTemp0 = X86Registers::XMM4;
constexpr FPRegisterID FPTemp1 = X86Registers::XMM5;
constexpr FPRegisterID FPTemp2 = X86Registers::XMM6;
constexpr FPRegisterID FPTemp3 = X86Registers::XMM7;
constexpr FPRegisterID FPTemp4 = X86Registers::XMM12;

constexpr int64 Garbage64 = static_cast<int64>(0xDEADBEEFCAFEF00Dull);
constexpr int32 Garbage32 = static_cast<int32>(0xDEADBEEFu);

template <typename Signature>
class TCompiledFunction;

// Owns the executable memory of a finalized function and calls it with the host C ABI.
template <typename Ret, typename... Args>
class TCompiledFunction<Ret(Args...)>
{
public:
	TCompiledFunction() = default;

	explicit TCompiledFunction(FCodeRef InCode)
		: Code(MoveTemp(InCode))
	{
	}

	// UBSan's -fsanitize=function reads 8 bytes before an indirect call target to check a type-hash prologue;
	// JIT code has no such prologue and may start on a page boundary whose preceding page is unmapped.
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

// Unframed: the body is responsible for Ret and may only clobber caller-saved registers.
template <typename Signature, typename EmitFunctor>
TCompiledFunction<Signature> Compile(const char* Name, EmitFunctor&& Emit)
{
	FMasm Masm;
	Emit(Masm);
	FLinkBuffer LinkBuffer(Masm);
	return TCompiledFunction<Signature>(LinkBuffer.FinalizeCode(Name));
}

// The assembler has no 128-bit SSE store, and Windows requires the full XMM6-XMM15 to be preserved, so the
// frame spills them with hand-encoded movups [rsp + Disp], xmm / movups xmm, [rsp + Disp].
inline void EmitMovupsRsp(FMasm& Masm, bool bStore, FPRegisterID Reg, int32 Disp)
{
	FAssemblerBuffer& Buffer = Masm.Assembler.Buffer();
	Buffer.EnsureSpace(16);
	if (Reg >= X86Registers::XMM8)
	{
		Buffer.PutByte(0x44); // REX.R
	}
	Buffer.PutByte(0x0f);
	Buffer.PutByte(bStore ? 0x11 : 0x10);
	Buffer.PutByte(static_cast<int8>(0x84 | ((Reg & 7) << 3))); // ModRM: [base + disp32], SIB follows
	Buffer.PutByte(0x24);                                         // SIB: base = rsp, no index
	Buffer.PutInt(Disp);
}

// Local area below the pushed callee-saved GPRs: shadow space for calls, the FPR spill area, and padding so
// that RSP is 16-byte aligned in the body (on entry RSP is 8 mod 16 because of the return address).
constexpr int32 FPRAreaBytes = NumCalleeSavedFPRs * 16;
constexpr int32 LocalAreaBytesUnpadded = ShadowSpaceBytes + FPRAreaBytes;
constexpr int32 LocalAreaBytes = LocalAreaBytesUnpadded + (((8 + NumCalleeSavedGPRs * 8 + LocalAreaBytesUnpadded) % 16) == 0 ? 0 : 8);
static_assert((8 + NumCalleeSavedGPRs * 8 + LocalAreaBytes) % 16 == 0);

inline void EmitPrologue(FMasm& Masm)
{
	for (RegisterID Reg : CalleeSavedGPRs)
	{
		Masm.Push(Reg);
	}
	Masm.SubPtr(Imm32(LocalAreaBytes), FMasm::StackPointerRegister);
	for (int32 I = 0; I < NumCalleeSavedFPRs; ++I)
	{
		EmitMovupsRsp(Masm, true, static_cast<FPRegisterID>(X86Registers::XMM6 + I), ShadowSpaceBytes + I * 16);
	}
}

inline void EmitEpilogue(FMasm& Masm)
{
	for (int32 I = 0; I < NumCalleeSavedFPRs; ++I)
	{
		EmitMovupsRsp(Masm, false, static_cast<FPRegisterID>(X86Registers::XMM6 + I), ShadowSpaceBytes + I * 16);
	}
	Masm.AddPtr(Imm32(LocalAreaBytes), FMasm::StackPointerRegister);
	for (int32 I = NumCalleeSavedGPRs - 1; I >= 0; --I)
	{
		Masm.Pop(CalleeSavedGPRs[I]);
	}
	Masm.Ret();
}

// Framed: all callee-saved registers are preserved, RSP is 16-byte aligned with shadow space reserved so the body
// may Call C functions, and the body must fall through to the epilogue with its result in RAX / XMM0.
template <typename Signature, typename EmitFunctor>
TCompiledFunction<Signature> CompileFramed(const char* Name, EmitFunctor&& Emit)
{
	FMasm Masm;
	EmitPrologue(Masm);
	Emit(Masm);
	EmitEpilogue(Masm);
	FLinkBuffer LinkBuffer(Masm);
	return TCompiledFunction<Signature>(LinkBuffer.FinalizeCode(Name));
}

// Framed with a hook that runs against the FLinkBuffer before finalization, for patch and link tests.
template <typename Signature, typename EmitFunctor, typename LinkFunctor>
TCompiledFunction<Signature> CompileFramed(const char* Name, EmitFunctor&& Emit, LinkFunctor&& Link)
{
	FMasm Masm;
	EmitPrologue(Masm);
	Emit(Masm);
	EmitEpilogue(Masm);
	FLinkBuffer LinkBuffer(Masm);
	Link(LinkBuffer);
	return TCompiledFunction<Signature>(LinkBuffer.FinalizeCode(Name));
}

// Moves several registers at once, routing through free registers so that sources overwritten early are not lost.
struct FRegMove
{
	RegisterID Src;
	RegisterID Dst;
};

inline void EmitParallelMove(FMasm& Masm, std::initializer_list<FRegMove> Moves)
{
	constexpr RegisterID Candidates[] = {X86Registers::RAX, X86Registers::R10, X86Registers::R8, X86Registers::R9, X86Registers::RDX, X86Registers::RCX, X86Registers::RSI, X86Registers::RDI, X86Registers::RBX, X86Registers::R12, X86Registers::R13, X86Registers::R14, X86Registers::R15, X86Registers::RBP};
	TArray<RegisterID, TInlineAllocator<8>> Temps;
	for (RegisterID Candidate : Candidates)
	{
		bool bUsed = false;
		for (const FRegMove& Move : Moves)
		{
			bUsed |= Move.Src == Candidate || Move.Dst == Candidate;
		}
		if (!bUsed)
		{
			Temps.Add(Candidate);
		}
	}
	check(Temps.Num() >= static_cast<int32>(Moves.size()));
	int32 Index = 0;
	for (const FRegMove& Move : Moves)
	{
		Masm.Move(Move.Src, Temps[Index++]);
	}
	Index = 0;
	for (const FRegMove& Move : Moves)
	{
		Masm.Move(Temps[Index++], Move.Dst);
	}
}

struct FFPRegMove
{
	FPRegisterID Src;
	FPRegisterID Dst;
};

inline void EmitParallelMoveDouble(FMasm& Masm, std::initializer_list<FFPRegMove> Moves)
{
	constexpr FPRegisterID Candidates[] = {X86Registers::XMM8, X86Registers::XMM9, X86Registers::XMM10, X86Registers::XMM11, X86Registers::XMM13, X86Registers::XMM14, X86Registers::XMM4, X86Registers::XMM5};
	TArray<FPRegisterID, TInlineAllocator<8>> Temps;
	for (FPRegisterID Candidate : Candidates)
	{
		bool bUsed = false;
		for (const FFPRegMove& Move : Moves)
		{
			bUsed |= Move.Src == Candidate || Move.Dst == Candidate;
		}
		if (!bUsed)
		{
			Temps.Add(Candidate);
		}
	}
	check(Temps.Num() >= static_cast<int32>(Moves.size()));
	int32 Index = 0;
	for (const FFPRegMove& Move : Moves)
	{
		Masm.MoveDouble(Move.Src, Temps[Index++]);
	}
	Index = 0;
	for (const FFPRegMove& Move : Moves)
	{
		Masm.MoveDouble(Temps[Index++], Move.Dst);
	}
}

// Edge values.

inline TArrayView<const int32> Int32Values()
{
	static const int32 Values[] = {
		0, 1, -1, 2, -2, 42, -42, 0x7f, 0x80, -0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x12345678,
		static_cast<int32>(0x89abcdef), 0x7fffffff, static_cast<int32>(0x80000000u), static_cast<int32>(0xffffff00u), 0x00ff0000};
	return Values;
}

inline TArrayView<const int64> Int64Values()
{
	static const int64 Values[] = {
		0, 1, -1, 2, -2, 42, -42, 0x7f, 0x80, 0xff, 0x7fff, 0xffff, 0x7fffffff, static_cast<int64>(0x80000000), static_cast<int64>(0xffffffff),
		static_cast<int64>(0x100000000), -static_cast<int64>(0x80000000), -static_cast<int64>(0x80000001), 0x7fffffffffffffff, std::numeric_limits<int64>::min(),
		static_cast<int64>(0x123456789abcdef0ull), static_cast<int64>(0x8000000080000000ull), static_cast<int64>(0xfedcba9876543210ull), static_cast<int64>(0xffffffff00000000ull)};
	return Values;
}

// Immediates representative of every encoding path: zero, one, imm8, imm32, negative, INT32_MIN/MAX.
inline TArrayView<const int32> Imm32Values()
{
	static const int32 Values[] = {0, 1, -1, 2, 7, -7, 0x7f, 0x80, -0x80, -0x81, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x12345678, 0x7fffffff, static_cast<int32>(0x80000000u), static_cast<int32>(0xff00ff00u)};
	return Values;
}

inline TArrayView<const int64> Imm64Values()
{
	static const int64 Values[] = {0, 1, -1, 0x7f, -0x80, 0x7fffffff, static_cast<int64>(0x80000000), std::numeric_limits<int32>::min(), static_cast<int64>(std::numeric_limits<int32>::min()) - 1,
		static_cast<int64>(0x123456789abcdef0ull), std::numeric_limits<int64>::max(), std::numeric_limits<int64>::min(), static_cast<int64>(0xffffffff00000000ull)};
	return Values;
}

inline TArrayView<const int32> ShiftCounts()
{
	static const int32 Values[] = {0, 1, 2, 7, 8, 15, 16, 30, 31, 32, 33, 62, 63, 64, 65, 100, -1};
	return Values;
}

inline TArrayView<const double> DoubleValues()
{
	static const double Values[] = {
		0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 3.75, -3.75, 0.1, 123456.789, -98765.4321,
		1e300, -1e300, std::numeric_limits<double>::max(), -std::numeric_limits<double>::max(), std::numeric_limits<double>::min(),
		std::numeric_limits<double>::denorm_min(), -std::numeric_limits<double>::denorm_min(),
		std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN(),
		2147483647.0, 2147483648.0, -2147483648.0, -2147483649.0, 4294967295.0, 4294967296.0,
		9223372036854775808.0, -9223372036854775808.0, 18446744073709551616.0, 9223372036854777856.0, 4503599627370496.0, 4503599627370497.0};
	return Values;
}

inline TArrayView<const float> FloatValues()
{
	static const float Values[] = {
		0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 1.5f, -1.5f, 2.5f, -2.5f, 3.75f, 0.1f, 123456.75f, -98765.5f,
		1e38f, -1e38f, std::numeric_limits<float>::max(), std::numeric_limits<float>::min(), std::numeric_limits<float>::denorm_min(),
		std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN(),
		2147483648.0f, -2147483648.0f, 4294967296.0f, 9223372036854775808.0f, -9223372036854775808.0f, 18446744073709551616.0f, 8388608.0f, 8388609.0f};
	return Values;
}

inline TArrayView<const EScale> AllScales()
{
	static const EScale Values[] = {FMasm::TimesOne, FMasm::TimesTwo, FMasm::TimesFour, FMasm::TimesEight};
	return Values;
}

inline int32 ScaleBytes(EScale Scale)
{
	return 1 << static_cast<int32>(Scale);
}

// Conditions and their C++ semantics.

struct FRelationalCondition
{
	ERelationalCondition Cond;
	const TCHAR* Name;
};

inline TArrayView<const FRelationalCondition> RelationalConditions()
{
	static const FRelationalCondition Values[] = {
		{FMasm::Equal, TEXT("Equal")},
		{FMasm::NotEqual, TEXT("NotEqual")},
		{FMasm::Above, TEXT("Above")},
		{FMasm::AboveOrEqual, TEXT("AboveOrEqual")},
		{FMasm::Below, TEXT("Below")},
		{FMasm::BelowOrEqual, TEXT("BelowOrEqual")},
		{FMasm::GreaterThan, TEXT("GreaterThan")},
		{FMasm::GreaterThanOrEqual, TEXT("GreaterThanOrEqual")},
		{FMasm::LessThan, TEXT("LessThan")},
		{FMasm::LessThanOrEqual, TEXT("LessThanOrEqual")}};
	return Values;
}

// Left and Right are the operand bit patterns; Bits is the operand width (8, 16, 32 or 64).
inline bool EvalRelational(ERelationalCondition Cond, int64 Left, int64 Right, int32 Bits)
{
	const uint64 Mask = Bits == 64 ? ~0ull : ((1ull << Bits) - 1);
	const uint64 UL = static_cast<uint64>(Left) & Mask;
	const uint64 UR = static_cast<uint64>(Right) & Mask;
	const uint64 SignBit = 1ull << (Bits - 1);
	const int64 SL = (UL & SignBit) ? static_cast<int64>(UL | ~Mask) : static_cast<int64>(UL);
	const int64 SR = (UR & SignBit) ? static_cast<int64>(UR | ~Mask) : static_cast<int64>(UR);
	switch (Cond)
	{
		case FMasm::Equal:
			return UL == UR;
		case FMasm::NotEqual:
			return UL != UR;
		case FMasm::Above:
			return UL > UR;
		case FMasm::AboveOrEqual:
			return UL >= UR;
		case FMasm::Below:
			return UL < UR;
		case FMasm::BelowOrEqual:
			return UL <= UR;
		case FMasm::GreaterThan:
			return SL > SR;
		case FMasm::GreaterThanOrEqual:
			return SL >= SR;
		case FMasm::LessThan:
			return SL < SR;
		case FMasm::LessThanOrEqual:
			return SL <= SR;
		default:
			checkNoEntry();
			return false;
	}
}

struct FResultCondition
{
	EResultCondition Cond;
	const TCHAR* Name;
};

inline TArrayView<const FResultCondition> ResultConditions()
{
	static const FResultCondition Values[] = {
		{FMasm::Carry, TEXT("Carry")},
		{FMasm::Overflow, TEXT("Overflow")},
		{FMasm::Signed, TEXT("Signed")},
		{FMasm::PositiveOrZero, TEXT("PositiveOrZero")},
		{FMasm::Zero, TEXT("Zero")},
		{FMasm::NonZero, TEXT("NonZero")}};
	return Values;
}

// The subset usable after a TEST instruction (which clears carry and overflow) and by the invertible-only emitters.
inline TArrayView<const FResultCondition> TestResultConditions()
{
	static const FResultCondition Values[] = {
		{FMasm::Signed, TEXT("Signed")},
		{FMasm::PositiveOrZero, TEXT("PositiveOrZero")},
		{FMasm::Zero, TEXT("Zero")},
		{FMasm::NonZero, TEXT("NonZero")}};
	return Values;
}

inline TArrayView<const FResultCondition> ZeroResultConditions()
{
	static const FResultCondition Values[] = {
		{FMasm::Zero, TEXT("Zero")},
		{FMasm::NonZero, TEXT("NonZero")}};
	return Values;
}

struct FFlags
{
	bool bCarry = false;
	bool bOverflow = false;
	bool bSign = false;
	bool bZero = false;
};

inline bool EvalResult(EResultCondition Cond, const FFlags& Flags)
{
	switch (Cond)
	{
		case FMasm::Carry:
			return Flags.bCarry;
		case FMasm::Overflow:
			return Flags.bOverflow;
		case FMasm::Signed:
			return Flags.bSign;
		case FMasm::PositiveOrZero:
			return !Flags.bSign;
		case FMasm::Zero:
			return Flags.bZero;
		case FMasm::NonZero:
			return !Flags.bZero;
		default:
			checkNoEntry();
			return false;
	}
}

// Flags of an N-bit two's complement result. Carry and overflow are supplied by the specific operation.
inline FFlags FlagsOfResult(uint64 Result, int32 Bits, bool bCarry, bool bOverflow)
{
	const uint64 Mask = Bits == 64 ? ~0ull : ((1ull << Bits) - 1);
	FFlags Flags;
	Flags.bCarry = bCarry;
	Flags.bOverflow = bOverflow;
	Flags.bSign = ((Result >> (Bits - 1)) & 1) != 0;
	Flags.bZero = (Result & Mask) == 0;
	return Flags;
}

inline FFlags FlagsAfterAdd32(uint32 A, uint32 B)
{
	const uint32 Result = A + B;
	const bool bOverflow = (((A ^ Result) & (B ^ Result)) >> 31) != 0;
	return FlagsOfResult(Result, 32, Result < A, bOverflow);
}

inline FFlags FlagsAfterAdd64(uint64 A, uint64 B)
{
	const uint64 Result = A + B;
	const bool bOverflow = (((A ^ Result) & (B ^ Result)) >> 63) != 0;
	return FlagsOfResult(Result, 64, Result < A, bOverflow);
}

inline FFlags FlagsAfterSub32(uint32 A, uint32 B)
{
	const uint32 Result = A - B;
	const bool bOverflow = (((A ^ B) & (A ^ Result)) >> 31) != 0;
	return FlagsOfResult(Result, 32, A < B, bOverflow);
}

inline FFlags FlagsAfterSub64(uint64 A, uint64 B)
{
	const uint64 Result = A - B;
	const bool bOverflow = (((A ^ B) & (A ^ Result)) >> 63) != 0;
	return FlagsOfResult(Result, 64, A < B, bOverflow);
}

inline FFlags FlagsAfterNeg32(uint32 A)
{
	return FlagsOfResult(0u - A, 32, A != 0, A == 0x80000000u);
}

inline FFlags FlagsAfterNeg64(uint64 A)
{
	return FlagsOfResult(0ull - A, 64, A != 0, A == 0x8000000000000000ull);
}

inline FFlags FlagsAfterLogic32(uint32 Result)
{
	return FlagsOfResult(Result, 32, false, false);
}

inline FFlags FlagsAfterLogic64(uint64 Result)
{
	return FlagsOfResult(Result, 64, false, false);
}

inline bool Mul32Overflows(int32 A, int32 B)
{
	const int64 Wide = static_cast<int64>(A) * static_cast<int64>(B);
	return Wide != static_cast<int64>(static_cast<int32>(Wide));
}

inline bool Mul64Overflows(int64 A, int64 B)
{
	const __int128 Wide = static_cast<__int128>(A) * static_cast<__int128>(B);
	return Wide != static_cast<__int128>(static_cast<int64>(Wide));
}

// BranchMul tests the product for everything except Overflow, so carry is irrelevant there.
inline FFlags FlagsAfterMul32(int32 A, int32 B)
{
	const uint32 Result = static_cast<uint32>(A) * static_cast<uint32>(B);
	return FlagsOfResult(Result, 32, false, Mul32Overflows(A, B));
}

inline FFlags FlagsAfterMul64(int64 A, int64 B)
{
	const uint64 Result = static_cast<uint64>(A) * static_cast<uint64>(B);
	return FlagsOfResult(Result, 64, false, Mul64Overflows(A, B));
}

struct FDoubleCondition
{
	EDoubleCondition Cond;
	const TCHAR* Name;
};

inline TArrayView<const FDoubleCondition> DoubleConditions()
{
	static const FDoubleCondition Values[] = {
		{FMasm::DoubleEqualAndOrdered, TEXT("DoubleEqualAndOrdered")},
		{FMasm::DoubleNotEqualAndOrdered, TEXT("DoubleNotEqualAndOrdered")},
		{FMasm::DoubleGreaterThanAndOrdered, TEXT("DoubleGreaterThanAndOrdered")},
		{FMasm::DoubleGreaterThanOrEqualAndOrdered, TEXT("DoubleGreaterThanOrEqualAndOrdered")},
		{FMasm::DoubleLessThanAndOrdered, TEXT("DoubleLessThanAndOrdered")},
		{FMasm::DoubleLessThanOrEqualAndOrdered, TEXT("DoubleLessThanOrEqualAndOrdered")},
		{FMasm::DoubleEqualOrUnordered, TEXT("DoubleEqualOrUnordered")},
		{FMasm::DoubleNotEqualOrUnordered, TEXT("DoubleNotEqualOrUnordered")},
		{FMasm::DoubleGreaterThanOrUnordered, TEXT("DoubleGreaterThanOrUnordered")},
		{FMasm::DoubleGreaterThanOrEqualOrUnordered, TEXT("DoubleGreaterThanOrEqualOrUnordered")},
		{FMasm::DoubleLessThanOrUnordered, TEXT("DoubleLessThanOrUnordered")},
		{FMasm::DoubleLessThanOrEqualOrUnordered, TEXT("DoubleLessThanOrEqualOrUnordered")}};
	return Values;
}

template <typename FloatType>
bool EvalDouble(EDoubleCondition Cond, FloatType Left, FloatType Right)
{
	const bool bUnordered = std::isnan(Left) || std::isnan(Right);
	switch (Cond)
	{
		case FMasm::DoubleEqualAndOrdered:
			return !bUnordered && Left == Right;
		case FMasm::DoubleNotEqualAndOrdered:
			return !bUnordered && Left != Right;
		case FMasm::DoubleGreaterThanAndOrdered:
			return !bUnordered && Left > Right;
		case FMasm::DoubleGreaterThanOrEqualAndOrdered:
			return !bUnordered && Left >= Right;
		case FMasm::DoubleLessThanAndOrdered:
			return !bUnordered && Left < Right;
		case FMasm::DoubleLessThanOrEqualAndOrdered:
			return !bUnordered && Left <= Right;
		case FMasm::DoubleEqualOrUnordered:
			return bUnordered || Left == Right;
		case FMasm::DoubleNotEqualOrUnordered:
			return bUnordered || Left != Right;
		case FMasm::DoubleGreaterThanOrUnordered:
			return bUnordered || Left > Right;
		case FMasm::DoubleGreaterThanOrEqualOrUnordered:
			return bUnordered || Left >= Right;
		case FMasm::DoubleLessThanOrUnordered:
			return bUnordered || Left < Right;
		case FMasm::DoubleLessThanOrEqualOrUnordered:
			return bUnordered || Left <= Right;
		default:
			checkNoEntry();
			return false;
	}
}

// Reference helpers.

inline uint32 RotateLeft32(uint32 Value, int32 Count)
{
	Count &= 31;
	return Count ? (Value << Count) | (Value >> (32 - Count)) : Value;
}

inline uint32 RotateRight32(uint32 Value, int32 Count)
{
	return RotateLeft32(Value, 32 - (Count & 31));
}

inline uint64 RotateLeft64(uint64 Value, int32 Count)
{
	Count &= 63;
	return Count ? (Value << Count) | (Value >> (64 - Count)) : Value;
}

inline uint64 RotateRight64(uint64 Value, int32 Count)
{
	return RotateLeft64(Value, 64 - (Count & 63));
}

inline uint64 ZeroExtend32(uint32 Value)
{
	return static_cast<uint64>(Value);
}

inline int64 SignExtend32(uint32 Value)
{
	return static_cast<int64>(static_cast<int32>(Value));
}

inline int64 BitsOf(double Value)
{
	return std::bit_cast<int64>(Value);
}

inline int32 BitsOf(float Value)
{
	return std::bit_cast<int32>(Value);
}

inline double DoubleFromBits(int64 Bits)
{
	return std::bit_cast<double>(Bits);
}

inline float FloatFromBits(int32 Bits)
{
	return std::bit_cast<float>(Bits);
}

// SSE truncation of out-of-range or NaN inputs yields the "integer indefinite" value.
inline int32 TruncateToInt32(double Value)
{
	if (std::isnan(Value) || Value >= 2147483648.0 || Value <= -2147483649.0)
	{
		return std::numeric_limits<int32>::min();
	}
	return static_cast<int32>(Value);
}

inline int64 TruncateToInt64(double Value)
{
	if (std::isnan(Value) || Value >= 9223372036854775808.0 || Value <= -9223372036854777856.0)
	{
		return std::numeric_limits<int64>::min();
	}
	return static_cast<int64>(Value);
}

inline int32 TruncateToInt32(float Value)
{
	if (std::isnan(Value) || Value >= 2147483648.0f || Value < -2147483648.0f)
	{
		return std::numeric_limits<int32>::min();
	}
	return static_cast<int32>(Value);
}

inline int64 TruncateToInt64(float Value)
{
	if (std::isnan(Value) || Value >= 9223372036854775808.0f || Value < -9223372036854775808.0f)
	{
		return std::numeric_limits<int64>::min();
	}
	return static_cast<int64>(Value);
}

// Result checks that report the mismatching values. The automation TestEqual overloads for floating point apply a
// tolerance, so floating point results are compared bit for bit (any NaN equals any NaN).

inline void ExpectEq(FAutomationTestBase& Test, const FString& What, int64 Actual, int64 Expected)
{
	if (Actual != Expected)
	{
		Test.AddError(FString::Printf(TEXT("%s: actual %lld (0x%llx), expected %lld (0x%llx)"), *What, Actual, static_cast<uint64>(Actual), Expected, static_cast<uint64>(Expected)));
	}
}

inline void ExpectEqU(FAutomationTestBase& Test, const FString& What, uint64 Actual, uint64 Expected)
{
	ExpectEq(Test, What, static_cast<int64>(Actual), static_cast<int64>(Expected));
}

inline void ExpectTrue(FAutomationTestBase& Test, const FString& What, bool bValue)
{
	if (!bValue)
	{
		Test.AddError(FString::Printf(TEXT("%s: expected true"), *What));
	}
}

inline void ExpectBits(FAutomationTestBase& Test, const FString& What, double Actual, double Expected)
{
	if (std::isnan(Actual) && std::isnan(Expected))
	{
		return;
	}
	if (BitsOf(Actual) != BitsOf(Expected))
	{
		Test.AddError(FString::Printf(TEXT("%s: actual %.17g (0x%llx), expected %.17g (0x%llx)"), *What, Actual, static_cast<uint64>(BitsOf(Actual)), Expected, static_cast<uint64>(BitsOf(Expected))));
	}
}

inline void ExpectBits(FAutomationTestBase& Test, const FString& What, float Actual, float Expected)
{
	if (std::isnan(Actual) && std::isnan(Expected))
	{
		return;
	}
	if (BitsOf(Actual) != BitsOf(Expected))
	{
		Test.AddError(FString::Printf(TEXT("%s: actual %.9g (0x%x), expected %.9g (0x%x)"), *What, Actual, static_cast<uint32>(BitsOf(Actual)), Expected, static_cast<uint32>(BitsOf(Expected))));
	}
}

inline FString FmtArgs(const TCHAR* Op, int64 A)
{
	return FString::Printf(TEXT("%s(0x%llx)"), Op, static_cast<uint64>(A));
}

inline FString FmtArgs(const TCHAR* Op, int64 A, int64 B)
{
	return FString::Printf(TEXT("%s(0x%llx, 0x%llx)"), Op, static_cast<uint64>(A), static_cast<uint64>(B));
}

inline FString FmtArgs(const TCHAR* Op, int64 A, int64 B, int64 C)
{
	return FString::Printf(TEXT("%s(0x%llx, 0x%llx, 0x%llx)"), Op, static_cast<uint64>(A), static_cast<uint64>(B), static_cast<uint64>(C));
}

inline FString FmtArgs(const TCHAR* Op, double A)
{
	return FString::Printf(TEXT("%s(%.17g)"), Op, A);
}

inline FString FmtArgs(const TCHAR* Op, double A, double B)
{
	return FString::Printf(TEXT("%s(%.17g, %.17g)"), Op, A, B);
}

inline FString RegName(RegisterID Reg)
{
	return FString(ANSI_TO_TCHAR(FMasm::GprName(Reg)));
}

// Register assignments for the two-operand (Src, Dst) and three-operand (Op1, Op2, Dst) emitter forms, chosen
// to cover REX-prefixed registers and every aliasing pattern the emitters special-case.
struct FTwoRegs
{
	RegisterID Src;
	RegisterID Dst;
};

inline TArrayView<const FTwoRegs> TwoRegisterForms()
{
	static const FTwoRegs Values[] = {
		{X86Registers::RDX, X86Registers::RAX},
		{X86Registers::R9, X86Registers::R12},
		{X86Registers::RBX, X86Registers::R14},
		{X86Registers::R13, X86Registers::R13}};
	return Values;
}

struct FThreeRegs
{
	RegisterID Op1;
	RegisterID Op2;
	RegisterID Dst;
};

inline TArrayView<const FThreeRegs> ThreeRegisterForms()
{
	static const FThreeRegs Values[] = {
		{X86Registers::RDX, X86Registers::R8, X86Registers::RAX},
		{X86Registers::R12, X86Registers::R13, X86Registers::R14},
		{X86Registers::RAX, X86Registers::RBX, X86Registers::RAX},
		{X86Registers::RBX, X86Registers::R12, X86Registers::R12},
		{X86Registers::R13, X86Registers::R13, X86Registers::RBP},
		{X86Registers::R10, X86Registers::R10, X86Registers::R10}};
	return Values;
}

// Base registers for memory operands: covers the SIB-only (RSP, R12), disp-required (RBP, R13) and REX cases.
inline TArrayView<const RegisterID> BaseRegisters()
{
	static const RegisterID Values[] = {X86Registers::RBX, X86Registers::RBP, X86Registers::R12, X86Registers::R13, X86Registers::R14};
	return Values;
}

inline TArrayView<const RegisterID> IndexRegisters()
{
	static const RegisterID Values[] = {X86Registers::RBX, X86Registers::RBP, X86Registers::R12, X86Registers::R13};
	return Values;
}

inline TArrayView<const int32> MemoryOffsets()
{
	static const int32 Values[] = {0, 8, -8, 0x7f, -0x80, 0x80, 0x100, -0x100};
	return Values;
}

// Enough room for any MemoryOffsets() displacement around the middle of the buffer.
constexpr int32 MemoryBufferBytes = 1024;
constexpr int32 MemoryBufferMiddle = MemoryBufferBytes / 2;

struct alignas(16) FMemoryBuffer
{
	uint8 Bytes[MemoryBufferBytes];

	FMemoryBuffer()
	{
		Fill();
	}

	void Fill()
	{
		for (int32 I = 0; I < MemoryBufferBytes; ++I)
		{
			Bytes[I] = static_cast<uint8>(I * 7 + 3);
		}
	}

	uint8* At(int32 Offset) { return Bytes + MemoryBufferMiddle + Offset; }
	const uint8* At(int32 Offset) const { return Bytes + MemoryBufferMiddle + Offset; }

	template <typename T>
	T Read(int32 Offset) const
	{
		return FPlatformMemory::ReadUnaligned<T>(At(Offset));
	}

	template <typename T>
	void Write(int32 Offset, T Value)
	{
		FPlatformMemory::WriteUnaligned<T>(At(Offset), Value);
	}

	// True when every byte outside [Offset, Offset + Width) still holds the fill pattern.
	bool OthersUntouched(int32 Offset, int32 Width) const
	{
		for (int32 I = 0; I < MemoryBufferBytes; ++I)
		{
			const int32 Rel = I - MemoryBufferMiddle;
			if (Rel >= Offset && Rel < Offset + Width)
			{
				continue;
			}
			if (Bytes[I] != static_cast<uint8>(I * 7 + 3))
			{
				return false;
			}
		}
		return true;
	}
};

// Generic runners. Each compiles the emitter under test once per register assignment (and per immediate for the
// immediate forms), then calls it with every edge value and compares against the C++ reference. The first mismatch
// per compiled form is reported and the loop moves on, so a broken emitter does not flood the log.

inline bool Check(FAutomationTestBase& Test, const FString& What, int64 Actual, int64 Expected)
{
	ExpectEq(Test, What, Actual, Expected);
	return Actual == Expected;
}

inline FString FormName(const TCHAR* Name, RegisterID A)
{
	return FString::Printf(TEXT("%s [%s]"), Name, *RegName(A));
}

inline FString FormName(const TCHAR* Name, RegisterID A, RegisterID B)
{
	return FString::Printf(TEXT("%s [%s, %s]"), Name, *RegName(A), *RegName(B));
}

inline FString FormName(const TCHAR* Name, RegisterID A, RegisterID B, RegisterID C)
{
	return FString::Printf(TEXT("%s [%s, %s, %s]"), Name, *RegName(A), *RegName(B), *RegName(C));
}

inline FString FormName(const TCHAR* Name, RegisterID Base, int32 Offset)
{
	return FString::Printf(TEXT("%s [%d(%s)]"), Name, Offset, *RegName(Base));
}

inline FString FormName(const TCHAR* Name, RegisterID Base, RegisterID Index, EScale Scale, int32 Offset)
{
	return FString::Printf(TEXT("%s [%d(%s,%s,%d)]"), Name, Offset, *RegName(Base), *RegName(Index), ScaleBytes(Scale));
}

// Emit(Masm, Src, Dst); Ref(DstBefore, SrcValue). Both inputs are 64-bit patterns.
template <typename EmitFn, typename RefFn>
void RunSrcDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref, TArrayView<const FTwoRegs> Forms = TwoRegisterForms())
{
	for (const FTwoRegs& Regs : Forms)
	{
		const FString Form = FormName(Name, Regs.Src, Regs.Dst);
		TCompiledFunction<int64(int64, int64)> Fn = CompileFramed<int64(int64, int64)>("RunSrcDst", [&](FMasm& Masm) {
			EmitParallelMove(Masm, {{Arg0, Regs.Dst}, {Arg1, Regs.Src}});
			Emit(Masm, Regs.Src, Regs.Dst);
			Masm.Move(Regs.Dst, ReturnReg);
		});
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (int64 B : Int64Values())
			{
				const int64 EffectiveA = Regs.Src == Regs.Dst ? B : A;
				bOk = Check(Test, Form + FmtArgs(TEXT(""), EffectiveA, B), Fn(A, B), Ref(EffectiveA, B));
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Emit(Masm, Op1, Op2, Dst); Ref(Op1Value, Op2Value).
template <typename EmitFn, typename RefFn>
void RunOp1Op2Dst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref, TArrayView<const FThreeRegs> Forms = ThreeRegisterForms())
{
	for (const FThreeRegs& Regs : Forms)
	{
		const FString Form = FormName(Name, Regs.Op1, Regs.Op2, Regs.Dst);
		TCompiledFunction<int64(int64, int64)> Fn = CompileFramed<int64(int64, int64)>("RunOp1Op2Dst", [&](FMasm& Masm) {
			EmitParallelMove(Masm, {{Arg0, Regs.Op1}, {Arg1, Regs.Op2}});
			if (Regs.Dst != Regs.Op1 && Regs.Dst != Regs.Op2)
			{
				Masm.Move(Imm64(Garbage64), Regs.Dst);
			}
			Emit(Masm, Regs.Op1, Regs.Op2, Regs.Dst);
			Masm.Move(Regs.Dst, ReturnReg);
		});
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (int64 B : Int64Values())
			{
				const int64 EffectiveA = Regs.Op1 == Regs.Op2 ? B : A;
				bOk = Check(Test, Form + FmtArgs(TEXT(""), EffectiveA, B), Fn(A, B), Ref(EffectiveA, B));
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Emit(Masm, Dst); Ref(DstBefore).
template <typename EmitFn, typename RefFn>
void RunDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FTwoRegs& Regs : TwoRegisterForms())
	{
		const FString Form = FormName(Name, Regs.Dst);
		TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunDst", [&](FMasm& Masm) {
			Masm.Move(Arg0, Regs.Dst);
			Emit(Masm, Regs.Dst);
			Masm.Move(Regs.Dst, ReturnReg);
		});
		for (int64 A : Int64Values())
		{
			if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A)))
			{
				break;
			}
		}
	}
}

// Emit(Masm, Src, Dst) where Dst is write-only; Ref(SrcValue).
template <typename EmitFn, typename RefFn>
void RunUnarySrcDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref, TArrayView<const FTwoRegs> Forms = TwoRegisterForms())
{
	for (const FTwoRegs& Regs : Forms)
	{
		const FString Form = FormName(Name, Regs.Src, Regs.Dst);
		TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunUnarySrcDst", [&](FMasm& Masm) {
			Masm.Move(Arg0, Regs.Src);
			if (Regs.Dst != Regs.Src)
			{
				Masm.Move(Imm64(Garbage64), Regs.Dst);
			}
			Emit(Masm, Regs.Src, Regs.Dst);
			Masm.Move(Regs.Dst, ReturnReg);
		});
		for (int64 A : Int64Values())
		{
			if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A)))
			{
				break;
			}
		}
	}
}

// Emit(Masm, Imm32, Dst); Ref(DstBefore, Imm).
template <typename EmitFn, typename RefFn>
void RunImmDst(FAutomationTestBase& Test, const TCHAR* Name, TArrayView<const int32> Imms, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FTwoRegs& Regs : TwoRegisterForms())
	{
		for (int32 Imm : Imms)
		{
			const FString Form = FormName(Name, Regs.Dst) + FString::Printf(TEXT(" imm 0x%x"), static_cast<uint32>(Imm));
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunImmDst", [&](FMasm& Masm) {
				Masm.Move(Arg0, Regs.Dst);
				Emit(Masm, Imm32(Imm), Regs.Dst);
				Masm.Move(Regs.Dst, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A, Imm)))
				{
					break;
				}
			}
		}
	}
}

// Emit(Masm, Imm64, Dst); Ref(DstBefore, Imm).
template <typename EmitFn, typename RefFn>
void RunImm64Dst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FTwoRegs& Regs : TwoRegisterForms())
	{
		for (int64 Imm : Imm64Values())
		{
			const FString Form = FormName(Name, Regs.Dst) + FString::Printf(TEXT(" imm 0x%llx"), static_cast<uint64>(Imm));
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunImm64Dst", [&](FMasm& Masm) {
				Masm.Move(Arg0, Regs.Dst);
				Emit(Masm, Imm64(Imm), Regs.Dst);
				Masm.Move(Regs.Dst, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A, Imm)))
				{
					break;
				}
			}
		}
	}
}

// Emit(Masm, Imm32, Src, Dst); Ref(SrcValue, Imm). Covers Src == Dst.
template <typename EmitFn, typename RefFn>
void RunImmSrcDst(FAutomationTestBase& Test, const TCHAR* Name, TArrayView<const int32> Imms, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FTwoRegs& Regs : TwoRegisterForms())
	{
		for (int32 Imm : Imms)
		{
			const FString Form = FormName(Name, Regs.Src, Regs.Dst) + FString::Printf(TEXT(" imm 0x%x"), static_cast<uint32>(Imm));
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunImmSrcDst", [&](FMasm& Masm) {
				Masm.Move(Arg0, Regs.Src);
				if (Regs.Dst != Regs.Src)
				{
					Masm.Move(Imm64(Garbage64), Regs.Dst);
				}
				Emit(Masm, Imm32(Imm), Regs.Src, Regs.Dst);
				Masm.Move(Regs.Dst, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A, Imm)))
				{
					break;
				}
			}
		}
	}
}

// Emit(Masm, Imm64, Src, Dst); Ref(SrcValue, Imm).
template <typename EmitFn, typename RefFn>
void RunImm64SrcDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FTwoRegs& Regs : TwoRegisterForms())
	{
		for (int64 Imm : Imm64Values())
		{
			const FString Form = FormName(Name, Regs.Src, Regs.Dst) + FString::Printf(TEXT(" imm 0x%llx"), static_cast<uint64>(Imm));
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunImm64SrcDst", [&](FMasm& Masm) {
				Masm.Move(Arg0, Regs.Src);
				if (Regs.Dst != Regs.Src)
				{
					Masm.Move(Imm64(Garbage64), Regs.Dst);
				}
				Emit(Masm, Imm64(Imm), Regs.Src, Regs.Dst);
				Masm.Move(Regs.Dst, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A, Imm)))
				{
					break;
				}
			}
		}
	}
}

// Memory operand runners. T is the memory operand type; the buffer is refilled and checked for stray writes.

template <typename T>
TArray<T> MemoryValues()
{
	TArray<T> Values;
	for (int64 V : Int64Values())
	{
		Values.AddUnique(static_cast<T>(V));
	}
	return Values;
}

inline TArrayView<const RegisterID> DstRegistersForMemory()
{
	static const RegisterID Values[] = {X86Registers::RAX, X86Registers::R12};
	return Values;
}

// Emit(Masm, FAddress, Dst); Ref(DstBefore, MemValue zero-extended).
template <typename T, typename EmitFn, typename RefFn>
void RunMemDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Dst : DstRegistersForMemory())
	{
		for (RegisterID Base : BaseRegisters())
		{
			if (Base == Dst)
			{
				continue;
			}
			for (int32 Offset : MemoryOffsets())
			{
				const FString Form = FormName(Name, Base, Offset) + FString::Printf(TEXT(" -> %s"), *RegName(Dst));
				TCompiledFunction<int64(uint8*, int64)> Fn = CompileFramed<int64(uint8*, int64)>("RunMemDst", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Base}, {Arg1, Dst}});
					Emit(Masm, Addr(Base, Offset), Dst);
					Masm.Move(Dst, ReturnReg);
				});
				bool bOk = true;
				for (int64 A : Int64Values())
				{
					for (T M : Values)
					{
						Buffer.Write<T>(Offset, M);
						bOk = Check(Test, Form + FmtArgs(TEXT(""), A, static_cast<int64>(M)), Fn(Buffer.At(0), A), Ref(A, static_cast<uint64>(M)));
						if (!bOk)
						{
							break;
						}
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

inline TArrayView<const RegisterID> SrcRegistersForMemory()
{
	static const RegisterID Values[] = {X86Registers::RAX, X86Registers::RBP, X86Registers::R12};
	return Values;
}

// Emit(Masm, Src, FAddress); Ref(MemBefore, SrcValue) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunSrcMem(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Src : SrcRegistersForMemory())
	{
		for (RegisterID Base : BaseRegisters())
		{
			if (Base == Src)
			{
				continue;
			}
			for (int32 Offset : MemoryOffsets())
			{
				const FString Form = FormName(Name, Base, Offset) + FString::Printf(TEXT(" <- %s"), *RegName(Src));
				TCompiledFunction<void(uint8*, int64)> Fn = CompileFramed<void(uint8*, int64)>("RunSrcMem", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Base}, {Arg1, Src}});
					Emit(Masm, Src, Addr(Base, Offset));
				});
				bool bOk = true;
				for (int64 A : Int64Values())
				{
					for (T M : Values)
					{
						Buffer.Fill();
						Buffer.Write<T>(Offset, M);
						Fn(Buffer.At(0), A);
						const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M), A);
						bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(Offset)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M), A))));
						if (!Buffer.OthersUntouched(Offset, sizeof(T)))
						{
							Test.AddError(What + TEXT(": wrote outside the operand"));
							bOk = false;
						}
						if (!bOk)
						{
							break;
						}
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

// Emit(Masm, Imm32, FAddress); Ref(MemBefore, Imm) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunImmMem(FAutomationTestBase& Test, const TCHAR* Name, TArrayView<const int32> Imms, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Base : BaseRegisters())
	{
		for (int32 Offset : MemoryOffsets())
		{
			for (int32 Imm : Imms)
			{
				const FString Form = FormName(Name, Base, Offset) + FString::Printf(TEXT(" imm 0x%x"), static_cast<uint32>(Imm));
				TCompiledFunction<void(uint8*)> Fn = CompileFramed<void(uint8*)>("RunImmMem", [&](FMasm& Masm) {
					Masm.Move(Arg0, Base);
					Emit(Masm, Imm32(Imm), Addr(Base, Offset));
				});
				for (T M : Values)
				{
					Buffer.Fill();
					Buffer.Write<T>(Offset, M);
					Fn(Buffer.At(0));
					const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M));
					bool bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(Offset)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M), Imm))));
					if (!Buffer.OthersUntouched(Offset, sizeof(T)))
					{
						Test.AddError(What + TEXT(": wrote outside the operand"));
						bOk = false;
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

// Emit(Masm, FAddress); Ref(MemBefore) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunMem(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Base : BaseRegisters())
	{
		for (int32 Offset : MemoryOffsets())
		{
			const FString Form = FormName(Name, Base, Offset);
			TCompiledFunction<void(uint8*)> Fn = CompileFramed<void(uint8*)>("RunMem", [&](FMasm& Masm) {
				Masm.Move(Arg0, Base);
				Emit(Masm, Addr(Base, Offset));
			});
			for (T M : Values)
			{
				Buffer.Fill();
				Buffer.Write<T>(Offset, M);
				Fn(Buffer.At(0));
				const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M));
				bool bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(Offset)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M)))));
				if (!Buffer.OthersUntouched(Offset, sizeof(T)))
				{
					Test.AddError(What + TEXT(": wrote outside the operand"));
					bOk = false;
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// FBaseIndex forms. The index register holds IndexValue; the base pointer is adjusted so the operand lands at
// Buffer.At(Offset) for every scale.
struct FBaseIndexForm
{
	RegisterID Base;
	RegisterID Index;
	EScale Scale;
	int32 Offset;
	int64 IndexValue;
};

inline TArray<FBaseIndexForm> BaseIndexForms()
{
	TArray<FBaseIndexForm> Forms;
	const int32 Offsets[] = {0, 8, -0x80, 0x100};
	const int64 IndexValues[] = {3, -5};
	int32 Counter = 0;
	for (EScale Scale : AllScales())
	{
		for (RegisterID Base : BaseRegisters())
		{
			for (RegisterID Index : IndexRegisters())
			{
				if (Base == Index)
				{
					continue;
				}
				// Rotate through offsets and index values so every (Base, Index, Scale) is covered without the full product.
				Forms.Add({Base, Index, Scale, Offsets[Counter % 4], IndexValues[(Counter / 4) % 2]});
				++Counter;
			}
		}
	}
	return Forms;
}

inline uint8* BaseForIndexed(FMemoryBuffer& Buffer, const FBaseIndexForm& Form)
{
	return Buffer.At(0) - Form.IndexValue * ScaleBytes(Form.Scale);
}

// Emit(Masm, FBaseIndex, Dst); Ref(DstBefore, MemValue).
template <typename T, typename EmitFn, typename RefFn>
void RunMemDstBI(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (const FBaseIndexForm& BI : BaseIndexForms())
	{
		for (RegisterID Dst : DstRegistersForMemory())
		{
			if (Dst == BI.Base || Dst == BI.Index)
			{
				continue;
			}
			const FString Form = FormName(Name, BI.Base, BI.Index, BI.Scale, BI.Offset) + FString::Printf(TEXT(" -> %s"), *RegName(Dst));
			TCompiledFunction<int64(uint8*, int64, int64)> Fn = CompileFramed<int64(uint8*, int64, int64)>("RunMemDstBI", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, BI.Base}, {Arg1, BI.Index}, {Arg2, Dst}});
				Emit(Masm, Indexed(BI.Base, BI.Index, BI.Scale, BI.Offset), Dst);
				Masm.Move(Dst, ReturnReg);
			});
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (T M : Values)
				{
					Buffer.Write<T>(BI.Offset, M);
					bOk = Check(Test, Form + FmtArgs(TEXT(""), A, static_cast<int64>(M)), Fn(BaseForIndexed(Buffer, BI), BI.IndexValue, A), Ref(A, static_cast<uint64>(M)));
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// Emit(Masm, Src, FBaseIndex); Ref(MemBefore, SrcValue) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunSrcMemBI(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (const FBaseIndexForm& BI : BaseIndexForms())
	{
		for (RegisterID Src : SrcRegistersForMemory())
		{
			if (Src == BI.Base || Src == BI.Index)
			{
				continue;
			}
			const FString Form = FormName(Name, BI.Base, BI.Index, BI.Scale, BI.Offset) + FString::Printf(TEXT(" <- %s"), *RegName(Src));
			TCompiledFunction<void(uint8*, int64, int64)> Fn = CompileFramed<void(uint8*, int64, int64)>("RunSrcMemBI", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, BI.Base}, {Arg1, BI.Index}, {Arg2, Src}});
				Emit(Masm, Src, Indexed(BI.Base, BI.Index, BI.Scale, BI.Offset));
			});
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (T M : Values)
				{
					Buffer.Fill();
					Buffer.Write<T>(BI.Offset, M);
					Fn(BaseForIndexed(Buffer, BI), BI.IndexValue, A);
					const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M), A);
					bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(BI.Offset)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M), A))));
					if (!Buffer.OthersUntouched(BI.Offset, sizeof(T)))
					{
						Test.AddError(What + TEXT(": wrote outside the operand"));
						bOk = false;
					}
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// Emit(Masm, Imm32, FBaseIndex); Ref(MemBefore, Imm) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunImmMemBI(FAutomationTestBase& Test, const TCHAR* Name, TArrayView<const int32> Imms, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (const FBaseIndexForm& BI : BaseIndexForms())
	{
		for (int32 Imm : Imms)
		{
			const FString Form = FormName(Name, BI.Base, BI.Index, BI.Scale, BI.Offset) + FString::Printf(TEXT(" imm 0x%x"), static_cast<uint32>(Imm));
			TCompiledFunction<void(uint8*, int64)> Fn = CompileFramed<void(uint8*, int64)>("RunImmMemBI", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, BI.Base}, {Arg1, BI.Index}});
				Emit(Masm, Imm32(Imm), Indexed(BI.Base, BI.Index, BI.Scale, BI.Offset));
			});
			for (T M : Values)
			{
				Buffer.Fill();
				Buffer.Write<T>(BI.Offset, M);
				Fn(BaseForIndexed(Buffer, BI), BI.IndexValue);
				const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M));
				bool bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(BI.Offset)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M), Imm))));
				if (!Buffer.OthersUntouched(BI.Offset, sizeof(T)))
				{
					Test.AddError(What + TEXT(": wrote outside the operand"));
					bOk = false;
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// Emit(Masm, FBaseIndex); Ref(MemBefore) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunMemBI(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (const FBaseIndexForm& BI : BaseIndexForms())
	{
		const FString Form = FormName(Name, BI.Base, BI.Index, BI.Scale, BI.Offset);
		TCompiledFunction<void(uint8*, int64)> Fn = CompileFramed<void(uint8*, int64)>("RunMemBI", [&](FMasm& Masm) {
			EmitParallelMove(Masm, {{Arg0, BI.Base}, {Arg1, BI.Index}});
			Emit(Masm, Indexed(BI.Base, BI.Index, BI.Scale, BI.Offset));
		});
		for (T M : Values)
		{
			Buffer.Fill();
			Buffer.Write<T>(BI.Offset, M);
			Fn(BaseForIndexed(Buffer, BI), BI.IndexValue);
			const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M));
			bool bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(BI.Offset)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M)))));
			if (!Buffer.OthersUntouched(BI.Offset, sizeof(T)))
			{
				Test.AddError(What + TEXT(": wrote outside the operand"));
				bOk = false;
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// FAbsoluteAddress forms. The buffer address is baked into the code, so one function per Dst/Src register.

// Emit(Masm, FAbsoluteAddress, Dst); Ref(DstBefore, MemValue).
template <typename T, typename EmitFn, typename RefFn>
void RunAbsDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Dst : DstRegistersForMemory())
	{
		const FString Form = FormName(Name, Dst);
		TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("RunAbsDst", [&](FMasm& Masm) {
			Masm.Move(Arg0, Dst);
			Emit(Masm, Absolute(Buffer.At(0)), Dst);
			Masm.Move(Dst, ReturnReg);
		});
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (T M : Values)
			{
				Buffer.Write<T>(0, M);
				bOk = Check(Test, Form + FmtArgs(TEXT(""), A, static_cast<int64>(M)), Fn(A), Ref(A, static_cast<uint64>(M)));
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Emit(Masm, Src, FAbsoluteAddress); Ref(MemBefore, SrcValue) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunSrcAbs(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Src : SrcRegistersForMemory())
	{
		const FString Form = FormName(Name, Src);
		TCompiledFunction<void(int64)> Fn = CompileFramed<void(int64)>("RunSrcAbs", [&](FMasm& Masm) {
			Masm.Move(Arg0, Src);
			Emit(Masm, Src, Absolute(Buffer.At(0)));
		});
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (T M : Values)
			{
				Buffer.Fill();
				Buffer.Write<T>(0, M);
				Fn(A);
				const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M), A);
				bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(0)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M), A))));
				if (!Buffer.OthersUntouched(0, sizeof(T)))
				{
					Test.AddError(What + TEXT(": wrote outside the operand"));
					bOk = false;
				}
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Emit(Masm, Imm32, FAbsoluteAddress); Ref(MemBefore, Imm) -> new memory value.
template <typename T, typename EmitFn, typename RefFn>
void RunImmAbs(FAutomationTestBase& Test, const TCHAR* Name, TArrayView<const int32> Imms, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (int32 Imm : Imms)
	{
		const FString Form = FString::Printf(TEXT("%s imm 0x%x"), Name, static_cast<uint32>(Imm));
		TCompiledFunction<void()> Fn = CompileFramed<void()>("RunImmAbs", [&](FMasm& Masm) {
			Emit(Masm, Imm32(Imm), Absolute(Buffer.At(0)));
		});
		for (T M : Values)
		{
			Buffer.Fill();
			Buffer.Write<T>(0, M);
			Fn();
			const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M));
			bool bOk = Check(Test, What, static_cast<int64>(Buffer.Read<T>(0)), static_cast<int64>(static_cast<T>(Ref(static_cast<uint64>(M), Imm))));
			if (!Buffer.OthersUntouched(0, sizeof(T)))
			{
				Test.AddError(What + TEXT(": wrote outside the operand"));
				bOk = false;
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Three-operand forms with a memory operand: Emit(Masm, FAddress Mem, RegisterID Reg, RegisterID Dst);
// Ref(MemValue, RegValue). Covers Reg == Dst, Mem.Base == Dst and all distinct.
template <typename T, typename EmitFn, typename RefFn>
void RunMemRegDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	struct FForm
	{
		RegisterID Base;
		RegisterID Reg;
		RegisterID Dst;
	};
	const FForm Forms[] = {
		{X86Registers::RBX, X86Registers::R12, X86Registers::RAX},
		{X86Registers::R13, X86Registers::RAX, X86Registers::RAX},
		{X86Registers::RAX, X86Registers::R14, X86Registers::RAX},
		{X86Registers::R12, X86Registers::RBX, X86Registers::R13}};
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (const FForm& F : Forms)
	{
		for (int32 Offset : {0, 0x40, -0x100})
		{
			const FString Form = FormName(Name, F.Base, Offset) + FString::Printf(TEXT(", %s -> %s"), *RegName(F.Reg), *RegName(F.Dst));
			TCompiledFunction<int64(uint8*, int64)> Fn = CompileFramed<int64(uint8*, int64)>("RunMemRegDst", [&](FMasm& Masm) {
				if (F.Dst != F.Base && F.Dst != F.Reg)
				{
					Masm.Move(Imm64(Garbage64), F.Dst);
				}
				EmitParallelMove(Masm, {{Arg0, F.Base}, {Arg1, F.Reg}});
				Emit(Masm, Addr(F.Base, Offset), F.Reg, F.Dst);
				Masm.Move(F.Dst, ReturnReg);
			});
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (T M : Values)
				{
					Buffer.Write<T>(Offset, M);
					bOk = Check(Test, Form + FmtArgs(TEXT(""), static_cast<int64>(M), A), Fn(Buffer.At(0), A), Ref(static_cast<uint64>(M), A));
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

} // namespace Verse::MasmTest

// ============================================================================
// Integer ALU, Shifts, Moves, Stack, Calls, and Patching Tests
// ============================================================================

// Integer ALU, shift, rotate, bit count, move and extension emitters of FMacroAssemblerX86_64 and the pointer-sized
// wrappers of FMacroAssembler. Compare, branch, memory, stack, call, patching and floating point emitters live in
// the sibling VerseVMMacroAssembler.* specs.
BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerTestFixture,
	"VerseVMMacroAssembler",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerTestFixture)

namespace
{
using namespace Verse;
using namespace Verse::MasmTest;

int64 NativeDoubleIt(int64 Value)
{
	return Value * 2;
}

// Register forms for the shift-by-register emitters: the count must end up in CL, so the emitters swap registers
// when it is elsewhere, and Dst == RCX takes yet another path.
TArrayView<const FTwoRegs> ShiftRegDstForms()
{
	static const FTwoRegs Values[] = {
		{X86Registers::RCX, X86Registers::RAX},
		{X86Registers::RDX, X86Registers::RAX},
		{X86Registers::RDX, X86Registers::RCX},
		{X86Registers::R8, X86Registers::R12},
		{X86Registers::RCX, X86Registers::RCX}};
	return Values;
}

// (Src, ShiftAmount, Dst) for the 32-bit three-operand shifts, which assert ShiftAmount != Dst.
TArrayView<const FThreeRegs> Shift32SrcCountDstForms()
{
	static const FThreeRegs Values[] = {
		{X86Registers::RDX, X86Registers::RCX, X86Registers::RAX},
		{X86Registers::RDX, X86Registers::R8, X86Registers::RAX},
		{X86Registers::RAX, X86Registers::RDX, X86Registers::RCX},
		{X86Registers::R12, X86Registers::R13, X86Registers::R12},
		{X86Registers::RCX, X86Registers::RCX, X86Registers::RAX},
		{X86Registers::RBX, X86Registers::RCX, X86Registers::RBX}};
	return Values;
}

// The 64-bit three-operand shifts also accept ShiftAmount == Dst.
TArrayView<const FThreeRegs> Shift64SrcCountDstForms()
{
	static const FThreeRegs Values[] = {
		{X86Registers::RDX, X86Registers::RCX, X86Registers::RAX},
		{X86Registers::RDX, X86Registers::R8, X86Registers::RAX},
		{X86Registers::RAX, X86Registers::RDX, X86Registers::RCX},
		{X86Registers::R12, X86Registers::R13, X86Registers::R12},
		{X86Registers::RCX, X86Registers::RCX, X86Registers::RAX},
		{X86Registers::RBX, X86Registers::RCX, X86Registers::RBX},
		{X86Registers::R12, X86Registers::R13, X86Registers::R13},
		{X86Registers::RBX, X86Registers::RCX, X86Registers::RCX}};
	return Values;
}

// Values to be shifted in the (Imm, ShiftAmount, Dst) forms.
TArrayView<const int32> ShiftOperandImms()
{
	static const int32 Values[] = {0, 1, -1, 0x12345678, 0x7fffffff, static_cast<int32>(0x80000000u), 0x100};
	return Values;
}

// Register pairs for the byte and word extensions, including registers whose byte form needs a REX prefix.
TArrayView<const FTwoRegs> ExtendForms()
{
	static const FTwoRegs Values[] = {
		{X86Registers::RDX, X86Registers::RAX},
		{X86Registers::RBP, X86Registers::R12},
		{X86Registers::R13, X86Registers::RBX},
		{X86Registers::R14, X86Registers::R14}};
	return Values;
}

uint64 Lo32(int64 Value)
{
	return static_cast<uint32>(Value);
}

uint64 Lo16(int64 Value)
{
	return static_cast<uint16>(Value);
}

uint64 Lo8(int64 Value)
{
	return static_cast<uint8>(Value);
}

// A 16-bit register-destination op keeps the upper 48 bits of Dst.
int64 Merge16(int64 Dst, uint64 Low16)
{
	return static_cast<int64>((static_cast<uint64>(Dst) & ~0xffffull) | (Low16 & 0xffff));
}

int32 Clz32(uint32 Value)
{
	return Value ? static_cast<int32>(FMath::CountLeadingZeros(Value)) : 32;
}

int32 Ctz32(uint32 Value)
{
	return Value ? static_cast<int32>(FMath::CountTrailingZeros(Value)) : 32;
}

int32 Clz64(uint64 Value)
{
	return Value ? static_cast<int32>(FMath::CountLeadingZeros64(Value)) : 64;
}

int32 Ctz64(uint64 Value)
{
	return Value ? static_cast<int32>(FMath::CountTrailingZeros64(Value)) : 64;
}

int32 Popcount32(uint32 Value)
{
	return static_cast<int32>(FMath::CountBits64(Value));
}

int32 Popcount64(uint64 Value)
{
	return static_cast<int32>(FMath::CountBits64(Value));
}
} // namespace

void FVerseVMMacroAssemblerTestFixture::Define()
{
	Describe("Smoke", [this] {
		It("returns an immediate", [this] {
			TCompiledFunction<int64()> Fn = Compile<int64()>("Return42", [](FMasm& Masm) {
				Masm.Move(Imm32(42), ReturnReg);
				Masm.Ret();
			});
			TestEqual("Return42", Fn(), int64(42));
		});

		It("adds two 64-bit integers", [this] {
			TCompiledFunction<int64(int64, int64)> Fn = Compile<int64(int64, int64)>("Add64", [](FMasm& Masm) {
				Masm.Add64(Arg0, Arg1, ReturnReg);
				Masm.Ret();
			});
			TestEqual("1 + 2", Fn(1, 2), int64(3));
			TestEqual("-5 + 3", Fn(-5, 3), int64(-2));
			TestEqual("large", Fn(int64(1) << 40, int64(1) << 41), (int64(1) << 40) + (int64(1) << 41));
		});

		It("loads and stores through a scaled base plus index address", [this] {
			TCompiledFunction<int64(int64*, int64)> Fn = Compile<int64(int64*, int64)>("LoadStoreBaseIndex", [](FMasm& Masm) {
				Masm.Load64(Indexed(Arg0, Arg1, FMasm::TimesEight), ReturnReg);
				Masm.Add64(Imm32(1), ReturnReg, X86Registers::R10);
				Masm.Store64(X86Registers::R10, Indexed(Arg0, Arg1, FMasm::TimesEight, sizeof(int64)));
				Masm.Ret();
			});
			int64 Array[4] = {10, 20, 30, 40};
			TestEqual("loaded Array[1]", Fn(Array, 1), int64(20));
			TestEqual("stored Array[2]", Array[2], int64(21));
			TestEqual("Array[0] untouched", Array[0], int64(10));
			TestEqual("Array[3] untouched", Array[3], int64(40));
		});

		It("jumps backwards to a label", [this] {
			TCompiledFunction<int64(int64)> Fn = Compile<int64(int64)>("SumLoop", [](FMasm& Masm) {
				Masm.Move(Imm32(0), ReturnReg);
				FMasm::FLabel LoopHead = Masm.Label();
				FMasm::FJump Exit = Masm.Branch64(FMasm::LessThanOrEqual, Arg0, Imm32(0));
				Masm.Add64(Arg0, ReturnReg);
				Masm.Sub64(Imm32(1), Arg0);
				Masm.JumpTo(LoopHead);
				Exit.Link(Masm);
				Masm.Ret();
			});
			TestEqual("sum 0", Fn(0), int64(0));
			TestEqual("sum 1..10", Fn(10), int64(55));
			TestEqual("sum 1..1000", Fn(1000), int64(500500));
		});

		It("calls a native function through a linked FCall", [this] {
			TCompiledFunction<int64(int64)> Fn = Compile<int64(int64)>("CallNative", [](FMasm& Masm) {
				// Keep the stack 16-byte aligned at the call and leave the 32 bytes of Win64 shadow space.
				Masm.SubPtr(Imm32(40), FMasm::StackPointerRegister);
				FMasm::FCall Call = Masm.Call();
				Masm.AddPtr(Imm32(40), FMasm::StackPointerRegister);
				Masm.Ret();
				Masm.AddLinkTask([Call](FLinkBuffer& LinkBuffer) {
					LinkBuffer.Link(Call, FCodePtr(&NativeDoubleIt));
				});
			});
			TestEqual("double 21", Fn(21), int64(42));
			TestEqual("double -4", Fn(-4), int64(-8));
		});

		It("disassembles generated code in non-shipping builds", [this] {
			TCompiledFunction<int64(int64, int64)> Fn = Compile<int64(int64, int64)>("Disassemble", [](FMasm& Masm) {
				Masm.Comment(TEXT("add the two arguments"));
				Masm.Comment(FString(TEXT("a second comment on the same instruction")));
				Masm.Add64(Arg0, Arg1, ReturnReg);
				Masm.Ret();
			});
			TestEqual("still runs", Fn(2, 3), int64(5));
			TestEqual("TryToDisassemble", Fn.CodeRef().TryToDisassemble(TEXT("    ")), !!WITH_VERSE_VM_JIT_DISASSEMBLER);
		});

		It("releases executable memory when the code reference dies", [this] {
			const size_t Before = FExecutableAllocator::Get().CommittedByteCount();
			{
				TCompiledFunction<int64()> Fn = Compile<int64()>("Transient", [](FMasm& Masm) {
					Masm.Move(Imm32(7), ReturnReg);
					Masm.Ret();
				});
				TestEqual("Transient", Fn(), int64(7));
				TestTrue("code is inside the JIT pool", FExecutableAllocator::Get().IsJITPC(Fn.CodeRef().Code().Get()));
				TestTrue("committed grew or stayed", FExecutableAllocator::Get().CommittedByteCount() >= Before);
			}
			TestTrue("stack address is not JIT code", !FExecutableAllocator::Get().IsJITPC(&Before));
		});

		It("preserves callee-saved registers through the test frame", [this] {
			// Clobber every register the frame claims to save; the C++ caller must not notice.
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("ClobberAll", [](FMasm& Masm) {
				for (RegisterID Reg : CalleeSavedGPRs)
				{
					Masm.Move(Imm64(Garbage64), Reg);
				}
				for (int32 I = 0; I < 16; ++I)
				{
					Masm.Move64ToDouble(Imm64(Garbage64 + I), static_cast<FPRegisterID>(X86Registers::XMM0 + I));
				}
				Masm.Move(Arg0, ReturnReg);
			});
			volatile double Keep = 1.5;
			const int64 Result = Fn(99);
			TestEqual("returns arg", Result, int64(99));
			TestEqual("local survived", Keep, 1.5);
		});
	});

	Describe("Add", [this] {
		It("Add32(Src, Dst)", [this] {
			RunSrcDst(*this, TEXT("Add32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Add32(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + static_cast<uint64>(B))); });
		});
		It("Add32(Imm, Dst)", [this] {
			RunImmDst(*this, TEXT("Add32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Add32(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + static_cast<uint64>(static_cast<int64>(I)))); });
		});
		It("Add32(Imm, Src, Dst)", [this] {
			RunImmSrcDst(*this, TEXT("Add32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Add32(I, S, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + static_cast<uint64>(static_cast<int64>(I)))); });
		});
		It("Add32(A, B, Dst)", [this] {
			RunOp1Op2Dst(*this, TEXT("Add32"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Add32(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + static_cast<uint64>(B))); });
		});
		It("Add32(FAddress, Dst)", [this] {
			RunMemDst<uint32>(*this, TEXT("Add32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Add32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + Mem)); });
		});
		It("Add32(FBaseIndex, Dst)", [this] {
			RunMemDstBI<uint32>(*this, TEXT("Add32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Add32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + Mem)); });
		});
		It("Add32(Src, FAddress)", [this] {
			RunSrcMem<uint32>(*this, TEXT("Add32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Add32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); });
		});
		It("Add32(Src, FBaseIndex)", [this] {
			RunSrcMemBI<uint32>(*this, TEXT("Add32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Add32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); });
		});
		It("Add32(Imm, FAddress)", [this] {
			RunImmMem<uint32>(*this, TEXT("Add32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Add32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Add32(Imm, FBaseIndex)", [this] {
			RunImmMemBI<uint32>(*this, TEXT("Add32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Add32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Add32(Imm, FAbsoluteAddress)", [this] {
			RunImmAbs<uint32>(*this, TEXT("Add32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Add32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Add32(FAbsoluteAddress, Dst)", [this] {
			RunAbsDst<uint32>(*this, TEXT("Add32"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.Add32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + Mem)); });
		});
		It("Add16(Imm, FAddress) and Add16(Imm, FBaseIndex)", [this] {
			RunImmMem<uint16>(*this, TEXT("Add16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Add16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint16>(*this, TEXT("Add16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Add16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Add16(Src, FAddress) and Add16(Src, FBaseIndex)", [this] {
			RunSrcMem<uint16>(*this, TEXT("Add16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Add16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); });
			RunSrcMemBI<uint16>(*this, TEXT("Add16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Add16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); });
		});
		It("Add8(Imm, FAddress) and Add8(Imm, FBaseIndex)", [this] {
			RunImmMem<uint8>(*this, TEXT("Add8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Add8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint8>(*this, TEXT("Add8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Add8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Add8(Src, FAddress) and Add8(Src, FBaseIndex)", [this] {
			RunSrcMem<uint8>(*this, TEXT("Add8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Add8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); });
			RunSrcMemBI<uint8>(*this, TEXT("Add8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Add8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); });
		});
		It("Add64(Src, Dst)", [this] {
			RunSrcDst(*this, TEXT("Add64"), [](FMasm& M, RegisterID S, RegisterID D) { M.Add64(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(B)); });
		});
		It("Add64(A, B, Dst)", [this] {
			RunOp1Op2Dst(*this, TEXT("Add64"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Add64(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(B)); });
		});
		It("Add64(Imm32, Dst) and Add64(Imm64, Dst)", [this] {
			RunImmDst(*this, TEXT("Add64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Add64(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(static_cast<int64>(I))); });
			RunImm64Dst(*this, TEXT("Add64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.Add64(I, D); }, [](int64 A, int64 I) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(I)); });
		});
		It("Add64(Imm32, Src, Dst) and Add64(Imm64, Src, Dst)", [this] {
			RunImmSrcDst(*this, TEXT("Add64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Add64(I, S, D); }, [](int64 A, int32 I) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(static_cast<int64>(I))); });
			RunImm64SrcDst(*this, TEXT("Add64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID S, RegisterID D) { M.Add64(I, S, D); }, [](int64 A, int64 I) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(I)); });
		});
		It("Add64(FAddress, Dst) and Add64(FBaseIndex, Dst) and Add64(FAbsoluteAddress, Dst)", [this] {
			auto Ref = [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) + Mem); };
			RunMemDst<uint64>(*this, TEXT("Add64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Add64(Mem, D); }, Ref);
			RunMemDstBI<uint64>(*this, TEXT("Add64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Add64(Mem, D); }, Ref);
			RunAbsDst<uint64>(*this, TEXT("Add64"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.Add64(Mem, D); }, Ref);
		});
		It("Add64(Src, FAddress) and Add64(Src, FBaseIndex)", [this] {
			auto Ref = [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); };
			RunSrcMem<uint64>(*this, TEXT("Add64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Add64(S, Mem); }, Ref);
			RunSrcMemBI<uint64>(*this, TEXT("Add64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Add64(S, Mem); }, Ref);
		});
		It("Add64(Imm, FAddress) and Add64(Imm, FBaseIndex) and Add64(Imm, FAbsoluteAddress)", [this] {
			auto Ref = [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); };
			RunImmMem<uint64>(*this, TEXT("Add64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Add64(I, Mem); }, Ref);
			RunImmMemBI<uint64>(*this, TEXT("Add64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Add64(I, Mem); }, Ref);
			RunImmAbs<uint64>(*this, TEXT("Add64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Add64(I, Mem); }, Ref);
		});
		It("X86Lea32 and X86Lea64 and GetEffectiveAddress", [this] {
			struct FForm
			{
				RegisterID Base;
				RegisterID Index;
				RegisterID Dst;
			};
			const FForm Forms[] = {
				{X86Registers::RDX, X86Registers::R8, X86Registers::RAX},
				{X86Registers::RAX, X86Registers::R8, X86Registers::RAX},
				{X86Registers::RDX, X86Registers::RAX, X86Registers::RAX},
				{X86Registers::R12, X86Registers::R13, X86Registers::R14},
				{X86Registers::RBX, X86Registers::R12, X86Registers::RBX}};
			for (const FForm& F : Forms)
			{
				for (EScale Scale : AllScales())
				{
					for (int32 Offset : {0, 16, -32, 0x1000})
					{
						const FString Form = FormName(TEXT("Lea"), F.Base, F.Index, Scale, Offset) + FString::Printf(TEXT(" -> %s"), *RegName(F.Dst));
						TCompiledFunction<int64(int64, int64)> Lea32 = CompileFramed<int64(int64, int64)>("X86Lea32", [&](FMasm& Masm) {
							Masm.Move(Imm64(Garbage64), F.Dst);
							EmitParallelMove(Masm, {{Arg0, F.Base}, {Arg1, F.Index}});
							Masm.X86Lea32(Indexed(F.Base, F.Index, Scale, Offset), F.Dst);
							Masm.Move(F.Dst, ReturnReg);
						});
						TCompiledFunction<int64(int64, int64)> Lea64 = CompileFramed<int64(int64, int64)>("X86Lea64", [&](FMasm& Masm) {
							Masm.Move(Imm64(Garbage64), F.Dst);
							EmitParallelMove(Masm, {{Arg0, F.Base}, {Arg1, F.Index}});
							Masm.X86Lea64(Indexed(F.Base, F.Index, Scale, Offset), F.Dst);
							Masm.Move(F.Dst, ReturnReg);
						});
						TCompiledFunction<int64(int64, int64)> Ea = CompileFramed<int64(int64, int64)>("GetEffectiveAddress", [&](FMasm& Masm) {
							EmitParallelMove(Masm, {{Arg0, F.Base}, {Arg1, F.Index}});
							Masm.GetEffectiveAddress(Indexed(F.Base, F.Index, Scale, Offset), F.Dst);
							Masm.Move(F.Dst, ReturnReg);
						});
						for (int64 A : Int64Values())
						{
							for (int64 B : {int64(0), int64(1), int64(-1), int64(0x7fffffff), int64(0x123456789), std::numeric_limits<int64>::min()})
							{
								const int64 EffA = F.Base == F.Index ? B : A;
								const uint64 Full = static_cast<uint64>(EffA) + (static_cast<uint64>(B) << static_cast<int32>(Scale)) + static_cast<uint64>(static_cast<int64>(Offset));
								if (!Check(*this, Form + FmtArgs(TEXT(" lea32"), EffA, B), Lea32(A, B), static_cast<int64>(Lo32(static_cast<int64>(Full)))))
								{
									break;
								}
								if (!Check(*this, Form + FmtArgs(TEXT(" lea64"), EffA, B), Lea64(A, B), static_cast<int64>(Full)))
								{
									break;
								}
								if (!Check(*this, Form + FmtArgs(TEXT(" ea"), EffA, B), Ea(A, B), static_cast<int64>(Full)))
								{
									break;
								}
							}
						}
					}
				}
			}
		});
		It("AddPtrNoFlags preserves the flags", [this] {
			// Set the flags with a test of Arg1, add to Arg0 without touching them, then branch on the preserved flags.
			TCompiledFunction<int64(int64, int64)> Fn = CompileFramed<int64(int64, int64)>("AddPtrNoFlags", [](FMasm& Masm) {
				Masm.Test32(FMasm::Zero, Arg1, Imm32(-1));
				Masm.AddPtrNoFlags(Imm32(1000), Arg0);
				FMasm::FJump WasZero = Masm.Branch(FMasm::Zero);
				Masm.Move(Arg0, ReturnReg);
				FMasm::FJump Done = Masm.Jump();
				WasZero.Link(Masm);
				Masm.Neg64(Arg0, ReturnReg);
				Done.Link(Masm);
			});
			ExpectEq(*this, TEXT("nonzero flags"), Fn(5, 1), 1005);
			ExpectEq(*this, TEXT("zero flags"), Fn(5, 0), -1005);
			ExpectEq(*this, TEXT("zero flags (upper bits only)"), Fn(7, int64(1) << 40), -1007);
		});
	});

	Describe("Sub", [this] {
		It("Sub32(Src, Dst)", [this] {
			RunSrcDst(*this, TEXT("Sub32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Sub32(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(static_cast<uint64>(A) - static_cast<uint64>(B))); });
		});
		It("Sub32(Left, Right, Dst)", [this] {
			RunOp1Op2Dst(*this, TEXT("Sub32"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Sub32(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(static_cast<uint64>(A) - static_cast<uint64>(B))); });
		});
		It("Sub32(Imm, Dst) and Sub32(Src, Imm, Dst)", [this] {
			RunImmDst(*this, TEXT("Sub32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Sub32(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(static_cast<uint64>(A) - static_cast<uint64>(static_cast<int64>(I)))); });
			RunImmSrcDst(*this, TEXT("Sub32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Sub32(S, I, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(static_cast<uint64>(A) - static_cast<uint64>(static_cast<int64>(I)))); });
		});
		It("Sub32 memory forms", [this] {
			RunMemDst<uint32>(*this, TEXT("Sub32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Sub32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(static_cast<uint64>(A) - Mem)); });
			RunMemDstBI<uint32>(*this, TEXT("Sub32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Sub32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(static_cast<uint64>(A) - Mem)); });
			RunSrcMem<uint32>(*this, TEXT("Sub32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Sub32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem - static_cast<uint64>(S); });
			RunSrcMemBI<uint32>(*this, TEXT("Sub32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Sub32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem - static_cast<uint64>(S); });
			RunImmMem<uint32>(*this, TEXT("Sub32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Sub32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem - static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint32>(*this, TEXT("Sub32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Sub32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem - static_cast<uint64>(static_cast<int64>(I)); });
			RunImmAbs<uint32>(*this, TEXT("Sub32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Sub32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem - static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Sub16 and Sub8 memory forms", [this] {
			auto RefImm = [](uint64 Mem, int32 I) { return Mem - static_cast<uint64>(static_cast<int64>(I)); };
			auto RefSrc = [](uint64 Mem, int64 S) { return Mem - static_cast<uint64>(S); };
			RunImmMem<uint16>(*this, TEXT("Sub16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Sub16(I, Mem); }, RefImm);
			RunImmMemBI<uint16>(*this, TEXT("Sub16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Sub16(I, Mem); }, RefImm);
			RunSrcMem<uint16>(*this, TEXT("Sub16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Sub16(S, Mem); }, RefSrc);
			RunSrcMemBI<uint16>(*this, TEXT("Sub16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Sub16(S, Mem); }, RefSrc);
			RunImmMem<uint8>(*this, TEXT("Sub8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Sub8(I, Mem); }, RefImm);
			RunImmMemBI<uint8>(*this, TEXT("Sub8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Sub8(I, Mem); }, RefImm);
			RunSrcMem<uint8>(*this, TEXT("Sub8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Sub8(S, Mem); }, RefSrc);
			RunSrcMemBI<uint8>(*this, TEXT("Sub8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Sub8(S, Mem); }, RefSrc);
		});
		It("Sub64(Src, Dst) and Sub64(Left, Right, Dst)", [this] {
			RunSrcDst(*this, TEXT("Sub64"), [](FMasm& M, RegisterID S, RegisterID D) { M.Sub64(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) - static_cast<uint64>(B)); });
			RunOp1Op2Dst(*this, TEXT("Sub64"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Sub64(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) - static_cast<uint64>(B)); });
		});
		It("Sub64 immediate forms", [this] {
			auto Ref32 = [](int64 A, int32 I) { return static_cast<int64>(static_cast<uint64>(A) - static_cast<uint64>(static_cast<int64>(I))); };
			auto Ref64 = [](int64 A, int64 I) { return static_cast<int64>(static_cast<uint64>(A) - static_cast<uint64>(I)); };
			RunImmDst(*this, TEXT("Sub64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Sub64(I, D); }, Ref32);
			RunImmSrcDst(*this, TEXT("Sub64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Sub64(S, I, D); }, Ref32);
			RunImm64Dst(*this, TEXT("Sub64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.Sub64(I, D); }, Ref64);
			RunImm64SrcDst(*this, TEXT("Sub64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID S, RegisterID D) { M.Sub64(S, I, D); }, Ref64);
		});
		It("Sub64 memory forms", [this] {
			RunMemDst<uint64>(*this, TEXT("Sub64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Sub64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) - Mem); });
			RunMemDstBI<uint64>(*this, TEXT("Sub64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Sub64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) - Mem); });
			RunSrcMem<uint64>(*this, TEXT("Sub64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Sub64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem - static_cast<uint64>(S); });
			RunSrcMemBI<uint64>(*this, TEXT("Sub64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Sub64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem - static_cast<uint64>(S); });
			RunImmMem<uint64>(*this, TEXT("Sub64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Sub64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem - static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint64>(*this, TEXT("Sub64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Sub64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem - static_cast<uint64>(static_cast<int64>(I)); });
		});
	});

	Describe("Mul", [this] {
		It("Mul32(Src, Dst) and Mul32(Src1, Src2, Dst)", [this] {
			RunSrcDst(*this, TEXT("Mul32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Mul32(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(A) * static_cast<uint32>(B)))); });
			RunOp1Op2Dst(*this, TEXT("Mul32"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Mul32(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(A) * static_cast<uint32>(B)))); });
		});
		It("Mul32(Imm, Src, Dst) including the power-of-two and zero immediates", [this] {
			RunImmSrcDst(*this, TEXT("Mul32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Mul32(I, S, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(A) * static_cast<uint32>(I)))); });
		});
		It("Mul32 memory forms", [this] {
			RunMemDst<uint32>(*this, TEXT("Mul32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Mul32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(A) * static_cast<uint32>(Mem)))); });
			RunMemRegDst<uint32>(*this, TEXT("Mul32(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Mul32(Mem, R, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(Mem) * static_cast<uint32>(R)))); });
			RunMemRegDst<uint32>(*this, TEXT("Mul32(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Mul32(R, Mem, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(Mem) * static_cast<uint32>(R)))); });
		});
		It("Mul64(Src, Dst) and Mul64(Src1, Src2, Dst)", [this] {
			RunSrcDst(*this, TEXT("Mul64"), [](FMasm& M, RegisterID S, RegisterID D) { M.Mul64(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) * static_cast<uint64>(B)); });
			RunOp1Op2Dst(*this, TEXT("Mul64"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Mul64(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) * static_cast<uint64>(B)); });
		});
		It("X86MulHigh32 and X86UMulHigh32", [this] {
			TCompiledFunction<int64(int64, int64, int64*)> Signed = CompileFramed<int64(int64, int64, int64*)>("X86MulHigh32", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86MulHigh32(X86Registers::R12, X86Registers::RAX, X86Registers::RDX);
				Masm.Store64(X86Registers::RAX, Addr(X86Registers::R13));
				Masm.Move(X86Registers::RDX, ReturnReg);
			});
			TCompiledFunction<int64(int64, int64, int64*)> Unsigned = CompileFramed<int64(int64, int64, int64*)>("X86UMulHigh32", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86UMulHigh32(X86Registers::R12, X86Registers::RAX, X86Registers::RDX);
				Masm.Store64(X86Registers::RAX, Addr(X86Registers::R13));
				Masm.Move(X86Registers::RDX, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					int64 Low = 0;
					const int64 SignedProduct = static_cast<int64>(static_cast<int32>(A)) * static_cast<int64>(static_cast<int32>(B));
					ExpectEq(*this, FmtArgs(TEXT("X86MulHigh32 high"), A, B), Signed(A, B, &Low), static_cast<int64>(Lo32(SignedProduct >> 32)));
					ExpectEq(*this, FmtArgs(TEXT("X86MulHigh32 low"), A, B), Low, static_cast<int64>(Lo32(SignedProduct)));
					const uint64 UnsignedProduct = static_cast<uint64>(static_cast<uint32>(A)) * static_cast<uint64>(static_cast<uint32>(B));
					ExpectEq(*this, FmtArgs(TEXT("X86UMulHigh32 high"), A, B), Unsigned(A, B, &Low), static_cast<int64>(UnsignedProduct >> 32));
					ExpectEq(*this, FmtArgs(TEXT("X86UMulHigh32 low"), A, B), Low, static_cast<int64>(UnsignedProduct & 0xffffffffu));
				}
			}
		});
		It("X86MulHigh64 and X86UMulHigh64", [this] {
			TCompiledFunction<int64(int64, int64, int64*)> Signed = CompileFramed<int64(int64, int64, int64*)>("X86MulHigh64", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86MulHigh64(X86Registers::R12, X86Registers::RAX, X86Registers::RDX);
				Masm.Store64(X86Registers::RAX, Addr(X86Registers::R13));
				Masm.Move(X86Registers::RDX, ReturnReg);
			});
			TCompiledFunction<int64(int64, int64, int64*)> Unsigned = CompileFramed<int64(int64, int64, int64*)>("X86UMulHigh64", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86UMulHigh64(X86Registers::R12, X86Registers::RAX, X86Registers::RDX);
				Masm.Store64(X86Registers::RAX, Addr(X86Registers::R13));
				Masm.Move(X86Registers::RDX, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					int64 Low = 0;
					const __int128 SignedProduct = static_cast<__int128>(A) * static_cast<__int128>(B);
					ExpectEq(*this, FmtArgs(TEXT("X86MulHigh64 high"), A, B), Signed(A, B, &Low), static_cast<int64>(SignedProduct >> 64));
					ExpectEq(*this, FmtArgs(TEXT("X86MulHigh64 low"), A, B), Low, static_cast<int64>(static_cast<uint64>(SignedProduct)));
					const unsigned __int128 UnsignedProduct = static_cast<unsigned __int128>(static_cast<uint64>(A)) * static_cast<unsigned __int128>(static_cast<uint64>(B));
					ExpectEq(*this, FmtArgs(TEXT("X86UMulHigh64 high"), A, B), Unsigned(A, B, &Low), static_cast<int64>(static_cast<uint64>(UnsignedProduct >> 64)));
					ExpectEq(*this, FmtArgs(TEXT("X86UMulHigh64 low"), A, B), Low, static_cast<int64>(static_cast<uint64>(UnsignedProduct)));
				}
			}
		});
	});

	Describe("Div", [this] {
		It("X86ConvertToDoubleWord32 and X86Div32 and X86UDiv32", [this] {
			// Returns the quotient; the remainder goes to *Out. Both the implicit-register and the checked three-register forms.
			TCompiledFunction<int64(int64, int64, int64*)> SignedImplicit = CompileFramed<int64(int64, int64, int64*)>("X86Div32", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86ConvertToDoubleWord32();
				Masm.X86Div32(X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			TCompiledFunction<int64(int64, int64, int64*)> SignedExplicit = CompileFramed<int64(int64, int64, int64*)>("X86Div32 explicit", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86ConvertToDoubleWord32(X86Registers::RAX, X86Registers::RDX);
				Masm.X86Div32(X86Registers::RAX, X86Registers::RDX, X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			TCompiledFunction<int64(int64, int64, int64*)> UnsignedImplicit = CompileFramed<int64(int64, int64, int64*)>("X86UDiv32", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.Move(Imm32(0), X86Registers::RDX);
				Masm.X86UDiv32(X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			TCompiledFunction<int64(int64, int64, int64*)> UnsignedExplicit = CompileFramed<int64(int64, int64, int64*)>("X86UDiv32 explicit", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.Move(Imm32(0), X86Registers::RDX);
				Masm.X86UDiv32(X86Registers::RAX, X86Registers::RDX, X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					const int32 SA = static_cast<int32>(A);
					const int32 SB = static_cast<int32>(B);
					const uint32 UA = static_cast<uint32>(A);
					const uint32 UB = static_cast<uint32>(B);
					int64 Remainder = 0;
					if (SB != 0 && !(SA == std::numeric_limits<int32>::min() && SB == -1))
					{
						ExpectEq(*this, FmtArgs(TEXT("X86Div32 quotient"), A, B), SignedImplicit(A, B, &Remainder), static_cast<int64>(Lo32(SA / SB)));
						ExpectEq(*this, FmtArgs(TEXT("X86Div32 remainder"), A, B), Remainder, static_cast<int64>(Lo32(SA % SB)));
						ExpectEq(*this, FmtArgs(TEXT("X86Div32 explicit quotient"), A, B), SignedExplicit(A, B, &Remainder), static_cast<int64>(Lo32(SA / SB)));
						ExpectEq(*this, FmtArgs(TEXT("X86Div32 explicit remainder"), A, B), Remainder, static_cast<int64>(Lo32(SA % SB)));
					}
					if (UB != 0)
					{
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv32 quotient"), A, B), UnsignedImplicit(A, B, &Remainder), static_cast<int64>(UA / UB));
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv32 remainder"), A, B), Remainder, static_cast<int64>(UA % UB));
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv32 explicit quotient"), A, B), UnsignedExplicit(A, B, &Remainder), static_cast<int64>(UA / UB));
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv32 explicit remainder"), A, B), Remainder, static_cast<int64>(UA % UB));
					}
				}
			}
		});
		It("X86ConvertToQuadWord64 and X86Div64 and X86UDiv64", [this] {
			TCompiledFunction<int64(int64, int64, int64*)> SignedImplicit = CompileFramed<int64(int64, int64, int64*)>("X86Div64", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86ConvertToQuadWord64();
				Masm.X86Div64(X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			TCompiledFunction<int64(int64, int64, int64*)> SignedExplicit = CompileFramed<int64(int64, int64, int64*)>("X86Div64 explicit", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.X86ConvertToQuadWord64(X86Registers::RAX, X86Registers::RDX);
				Masm.X86Div64(X86Registers::RAX, X86Registers::RDX, X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			TCompiledFunction<int64(int64, int64, int64*)> UnsignedImplicit = CompileFramed<int64(int64, int64, int64*)>("X86UDiv64", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.Move(Imm32(0), X86Registers::RDX);
				Masm.X86UDiv64(X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			TCompiledFunction<int64(int64, int64, int64*)> UnsignedExplicit = CompileFramed<int64(int64, int64, int64*)>("X86UDiv64 explicit", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RAX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
				Masm.Move(Imm32(0), X86Registers::RDX);
				Masm.X86UDiv64(X86Registers::RAX, X86Registers::RDX, X86Registers::R12);
				Masm.Store64(X86Registers::RDX, Addr(X86Registers::R13));
			});
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					const uint64 UA = static_cast<uint64>(A);
					const uint64 UB = static_cast<uint64>(B);
					int64 Remainder = 0;
					if (B != 0 && !(A == std::numeric_limits<int64>::min() && B == -1))
					{
						ExpectEq(*this, FmtArgs(TEXT("X86Div64 quotient"), A, B), SignedImplicit(A, B, &Remainder), A / B);
						ExpectEq(*this, FmtArgs(TEXT("X86Div64 remainder"), A, B), Remainder, A % B);
						ExpectEq(*this, FmtArgs(TEXT("X86Div64 explicit quotient"), A, B), SignedExplicit(A, B, &Remainder), A / B);
						ExpectEq(*this, FmtArgs(TEXT("X86Div64 explicit remainder"), A, B), Remainder, A % B);
					}
					if (UB != 0)
					{
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv64 quotient"), A, B), UnsignedImplicit(A, B, &Remainder), static_cast<int64>(UA / UB));
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv64 remainder"), A, B), Remainder, static_cast<int64>(UA % UB));
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv64 explicit quotient"), A, B), UnsignedExplicit(A, B, &Remainder), static_cast<int64>(UA / UB));
						ExpectEq(*this, FmtArgs(TEXT("X86UDiv64 explicit remainder"), A, B), Remainder, static_cast<int64>(UA % UB));
					}
				}
			}
		});
	});

	Describe("And", [this] {
		It("And32 register forms", [this] {
			RunSrcDst(*this, TEXT("And32"), [](FMasm& M, RegisterID S, RegisterID D) { M.And32(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(A & B)); });
			RunOp1Op2Dst(*this, TEXT("And32"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.And32(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(A & B)); });
			RunImmDst(*this, TEXT("And32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.And32(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(A & I)); });
			RunImmSrcDst(*this, TEXT("And32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.And32(I, S, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(A & I)); });
		});
		It("And32 memory forms", [this] {
			RunMemDst<uint32>(*this, TEXT("And32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.And32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(A & static_cast<int64>(Mem))); });
			RunMemDstBI<uint32>(*this, TEXT("And32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.And32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(A & static_cast<int64>(Mem))); });
			RunSrcMem<uint32>(*this, TEXT("And32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.And32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunSrcMemBI<uint32>(*this, TEXT("And32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.And32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunImmMem<uint32>(*this, TEXT("And32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.And32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint32>(*this, TEXT("And32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.And32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
			RunImmAbs<uint32>(*this, TEXT("And32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.And32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
			RunMemRegDst<uint32>(*this, TEXT("And32(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.And32(Mem, R, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(Mem) & R)); });
			RunMemRegDst<uint32>(*this, TEXT("And32(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.And32(R, Mem, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(Mem) & R)); });
		});
		It("And16 forms", [this] {
			RunSrcMem<uint16>(*this, TEXT("And16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.And16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunSrcMemBI<uint16>(*this, TEXT("And16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.And16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunMemDst<uint16>(*this, TEXT("And16"), [](FMasm& M, FAddress Mem, RegisterID D) { M.And16(Mem, D); }, [](int64 A, uint64 Mem) { return Merge16(A, static_cast<uint64>(A) & Mem); });
			RunMemDstBI<uint16>(*this, TEXT("And16"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.And16(Mem, D); }, [](int64 A, uint64 Mem) { return Merge16(A, static_cast<uint64>(A) & Mem); });
			RunImmMem<uint16>(*this, TEXT("And16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.And16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint16>(*this, TEXT("And16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.And16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("And8 forms", [this] {
			RunSrcMem<uint8>(*this, TEXT("And8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.And8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunSrcMemBI<uint8>(*this, TEXT("And8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.And8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunImmMem<uint8>(*this, TEXT("And8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.And8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint8>(*this, TEXT("And8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.And8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("And64 register forms", [this] {
			RunSrcDst(*this, TEXT("And64"), [](FMasm& M, RegisterID S, RegisterID D) { M.And64(S, D); }, [](int64 A, int64 B) { return A & B; });
			RunOp1Op2Dst(*this, TEXT("And64"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.And64(A, B, D); }, [](int64 A, int64 B) { return A & B; });
			RunImmDst(*this, TEXT("And64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.And64(I, D); }, [](int64 A, int32 I) { return A & static_cast<int64>(I); });
			RunImmSrcDst(*this, TEXT("And64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.And64(I, S, D); }, [](int64 A, int32 I) { return A & static_cast<int64>(I); });
			RunImm64Dst(*this, TEXT("And64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.And64(I, D); }, [](int64 A, int64 I) { return A & I; });
			RunImm64SrcDst(*this, TEXT("And64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID S, RegisterID D) { M.And64(I, S, D); }, [](int64 A, int64 I) { return A & I; });
			RunImm64Dst(*this, TEXT("And64(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.And64(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, [](int64 A, int64 I) { return A & I; });
		});
		It("And64 memory forms", [this] {
			RunMemDst<uint64>(*this, TEXT("And64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.And64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) & Mem); });
			RunMemDstBI<uint64>(*this, TEXT("And64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.And64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) & Mem); });
			RunSrcMem<uint64>(*this, TEXT("And64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.And64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunSrcMemBI<uint64>(*this, TEXT("And64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.And64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem & static_cast<uint64>(S); });
			RunImmMem<uint64>(*this, TEXT("And64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.And64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint64>(*this, TEXT("And64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.And64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem & static_cast<uint64>(static_cast<int64>(I)); });
		});
	});

	Describe("Or", [this] {
		It("Or32 register forms", [this] {
			RunSrcDst(*this, TEXT("Or32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Or32(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(A | B)); });
			RunOp1Op2Dst(*this, TEXT("Or32"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Or32(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(A | B)); });
			RunImmDst(*this, TEXT("Or32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Or32(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(A | I)); });
			RunImmSrcDst(*this, TEXT("Or32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Or32(I, S, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(A | I)); });
		});
		It("Or32 memory forms", [this] {
			RunMemDst<uint32>(*this, TEXT("Or32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Or32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(A | static_cast<int64>(Mem))); });
			RunMemDstBI<uint32>(*this, TEXT("Or32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Or32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(A | static_cast<int64>(Mem))); });
			RunSrcMem<uint32>(*this, TEXT("Or32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Or32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcMemBI<uint32>(*this, TEXT("Or32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Or32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcAbs<uint32>(*this, TEXT("Or32"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.Or32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunImmMem<uint32>(*this, TEXT("Or32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Or32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint32>(*this, TEXT("Or32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Or32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmAbs<uint32>(*this, TEXT("Or32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Or32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunMemRegDst<uint32>(*this, TEXT("Or32(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Or32(Mem, R, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(Mem) | R)); });
			RunMemRegDst<uint32>(*this, TEXT("Or32(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Or32(R, Mem, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(Mem) | R)); });
		});
		It("Or16 forms", [this] {
			RunSrcMem<uint16>(*this, TEXT("Or16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Or16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcMemBI<uint16>(*this, TEXT("Or16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Or16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcAbs<uint16>(*this, TEXT("Or16"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.Or16(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunImmMem<uint16>(*this, TEXT("Or16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Or16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint16>(*this, TEXT("Or16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Or16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmAbs<uint16>(*this, TEXT("Or16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Or16(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Or8 forms", [this] {
			RunSrcMem<uint8>(*this, TEXT("Or8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Or8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcMemBI<uint8>(*this, TEXT("Or8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Or8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcAbs<uint8>(*this, TEXT("Or8"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.Or8(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunImmMem<uint8>(*this, TEXT("Or8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Or8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint8>(*this, TEXT("Or8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Or8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmAbs<uint8>(*this, TEXT("Or8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Or8(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("Or64 register forms", [this] {
			RunSrcDst(*this, TEXT("Or64"), [](FMasm& M, RegisterID S, RegisterID D) { M.Or64(S, D); }, [](int64 A, int64 B) { return A | B; });
			RunOp1Op2Dst(*this, TEXT("Or64"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Or64(A, B, D); }, [](int64 A, int64 B) { return A | B; });
			RunImmDst(*this, TEXT("Or64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Or64(I, D); }, [](int64 A, int32 I) { return A | static_cast<int64>(I); });
			RunImmSrcDst(*this, TEXT("Or64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Or64(I, S, D); }, [](int64 A, int32 I) { return A | static_cast<int64>(I); });
			RunImm64Dst(*this, TEXT("Or64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.Or64(I, D); }, [](int64 A, int64 I) { return A | I; });
			RunImm64SrcDst(*this, TEXT("Or64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID S, RegisterID D) { M.Or64(I, S, D); }, [](int64 A, int64 I) { return A | I; });
		});
		It("Or64 memory forms", [this] {
			RunMemDst<uint64>(*this, TEXT("Or64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Or64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) | Mem); });
			RunMemDstBI<uint64>(*this, TEXT("Or64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Or64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) | Mem); });
			RunSrcMem<uint64>(*this, TEXT("Or64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Or64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunSrcMemBI<uint64>(*this, TEXT("Or64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Or64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem | static_cast<uint64>(S); });
			RunImmMem<uint64>(*this, TEXT("Or64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Or64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint64>(*this, TEXT("Or64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Or64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem | static_cast<uint64>(static_cast<int64>(I)); });
		});
	});

	Describe("Xor", [this] {
		It("Xor32 register forms", [this] {
			RunSrcDst(*this, TEXT("Xor32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Xor32(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(A ^ B)); });
			RunOp1Op2Dst(*this, TEXT("Xor32"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Xor32(A, B, D); }, [](int64 A, int64 B) { return static_cast<int64>(Lo32(A ^ B)); });
			RunImmDst(*this, TEXT("Xor32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Xor32(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(A ^ I)); });
			RunImmSrcDst(*this, TEXT("Xor32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Xor32(I, S, D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(A ^ I)); });
		});
		It("Xor32 memory forms", [this] {
			RunMemDst<uint32>(*this, TEXT("Xor32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Xor32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(A ^ static_cast<int64>(Mem))); });
			RunMemDstBI<uint32>(*this, TEXT("Xor32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Xor32(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(Lo32(A ^ static_cast<int64>(Mem))); });
			RunSrcMem<uint32>(*this, TEXT("Xor32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Xor32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem ^ static_cast<uint64>(S); });
			RunSrcMemBI<uint32>(*this, TEXT("Xor32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Xor32(S, Mem); }, [](uint64 Mem, int64 S) { return Mem ^ static_cast<uint64>(S); });
			RunImmMem<uint32>(*this, TEXT("Xor32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Xor32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem ^ static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint32>(*this, TEXT("Xor32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Xor32(I, Mem); }, [](uint64 Mem, int32 I) { return Mem ^ static_cast<uint64>(static_cast<int64>(I)); });
			RunMemRegDst<uint32>(*this, TEXT("Xor32(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Xor32(Mem, R, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(Mem) ^ R)); });
			RunMemRegDst<uint32>(*this, TEXT("Xor32(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Xor32(R, Mem, D); }, [](uint64 Mem, int64 R) { return static_cast<int64>(Lo32(static_cast<int64>(Mem) ^ R)); });
		});
		It("Xor16 and Xor8 forms", [this] {
			auto RefImm = [](uint64 Mem, int32 I) { return Mem ^ static_cast<uint64>(static_cast<int64>(I)); };
			auto RefSrc = [](uint64 Mem, int64 S) { return Mem ^ static_cast<uint64>(S); };
			RunImmMem<uint16>(*this, TEXT("Xor16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Xor16(I, Mem); }, RefImm);
			RunImmMemBI<uint16>(*this, TEXT("Xor16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Xor16(I, Mem); }, RefImm);
			RunSrcMem<uint16>(*this, TEXT("Xor16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Xor16(S, Mem); }, RefSrc);
			RunSrcMemBI<uint16>(*this, TEXT("Xor16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Xor16(S, Mem); }, RefSrc);
			RunImmMem<uint8>(*this, TEXT("Xor8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Xor8(I, Mem); }, RefImm);
			RunImmMemBI<uint8>(*this, TEXT("Xor8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Xor8(I, Mem); }, RefImm);
			RunSrcMem<uint8>(*this, TEXT("Xor8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Xor8(S, Mem); }, RefSrc);
			RunSrcMemBI<uint8>(*this, TEXT("Xor8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Xor8(S, Mem); }, RefSrc);
		});
		It("Xor64 register forms", [this] {
			RunSrcDst(*this, TEXT("Xor64"), [](FMasm& M, RegisterID S, RegisterID D) { M.Xor64(S, D); }, [](int64 A, int64 B) { return A ^ B; });
			RunOp1Op2Dst(*this, TEXT("Xor64"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Xor64(A, B, D); }, [](int64 A, int64 B) { return A ^ B; });
			RunImmDst(*this, TEXT("Xor64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Xor64(I, D); }, [](int64 A, int32 I) { return A ^ static_cast<int64>(I); });
			RunImmSrcDst(*this, TEXT("Xor64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Xor64(I, S, D); }, [](int64 A, int32 I) { return A ^ static_cast<int64>(I); });
			RunImm64Dst(*this, TEXT("Xor64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.Xor64(I, D); }, [](int64 A, int64 I) { return A ^ I; });
			RunImm64SrcDst(*this, TEXT("Xor64"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID S, RegisterID D) { M.Xor64(I, S, D); }, [](int64 A, int64 I) { return A ^ I; });
		});
		It("Xor64 memory forms", [this] {
			RunMemDst<uint64>(*this, TEXT("Xor64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Xor64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) ^ Mem); });
			RunMemDstBI<uint64>(*this, TEXT("Xor64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Xor64(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) ^ Mem); });
			RunSrcMem<uint64>(*this, TEXT("Xor64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Xor64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem ^ static_cast<uint64>(S); });
			RunSrcMemBI<uint64>(*this, TEXT("Xor64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Xor64(S, Mem); }, [](uint64 Mem, int64 S) { return Mem ^ static_cast<uint64>(S); });
			RunImmMem<uint64>(*this, TEXT("Xor64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Xor64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem ^ static_cast<uint64>(static_cast<int64>(I)); });
			RunImmMemBI<uint64>(*this, TEXT("Xor64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Xor64(I, Mem); }, [](uint64 Mem, int32 I) { return Mem ^ static_cast<uint64>(static_cast<int64>(I)); });
		});
	});

	Describe("Not and Neg", [this] {
		It("Not32 forms", [this] {
			RunDst(*this, TEXT("Not32"), [](FMasm& M, RegisterID D) { M.Not32(D); }, [](int64 A) { return static_cast<int64>(Lo32(~A)); });
			RunUnarySrcDst(*this, TEXT("Not32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Not32(S, D); }, [](int64 A) { return static_cast<int64>(Lo32(~A)); });
			RunMem<uint32>(*this, TEXT("Not32"), [](FMasm& M, FAddress Mem) { M.Not32(Mem); }, [](uint64 Mem) { return ~Mem; });
			RunMemBI<uint32>(*this, TEXT("Not32"), [](FMasm& M, FBaseIndex Mem) { M.Not32(Mem); }, [](uint64 Mem) { return ~Mem; });
		});
		It("Not16 and Not8 forms", [this] {
			RunMem<uint16>(*this, TEXT("Not16"), [](FMasm& M, FAddress Mem) { M.Not16(Mem); }, [](uint64 Mem) { return ~Mem; });
			RunMemBI<uint16>(*this, TEXT("Not16"), [](FMasm& M, FBaseIndex Mem) { M.Not16(Mem); }, [](uint64 Mem) { return ~Mem; });
			RunMem<uint8>(*this, TEXT("Not8"), [](FMasm& M, FAddress Mem) { M.Not8(Mem); }, [](uint64 Mem) { return ~Mem; });
			RunMemBI<uint8>(*this, TEXT("Not8"), [](FMasm& M, FBaseIndex Mem) { M.Not8(Mem); }, [](uint64 Mem) { return ~Mem; });
		});
		It("Not64 forms", [this] {
			RunDst(*this, TEXT("Not64"), [](FMasm& M, RegisterID D) { M.Not64(D); }, [](int64 A) { return ~A; });
			RunMem<uint64>(*this, TEXT("Not64"), [](FMasm& M, FAddress Mem) { M.Not64(Mem); }, [](uint64 Mem) { return ~Mem; });
			RunMemBI<uint64>(*this, TEXT("Not64"), [](FMasm& M, FBaseIndex Mem) { M.Not64(Mem); }, [](uint64 Mem) { return ~Mem; });
		});
		It("Neg32 forms", [this] {
			RunDst(*this, TEXT("Neg32"), [](FMasm& M, RegisterID D) { M.Neg32(D); }, [](int64 A) { return static_cast<int64>(Lo32(0ull - static_cast<uint64>(A))); });
			RunUnarySrcDst(*this, TEXT("Neg32"), [](FMasm& M, RegisterID S, RegisterID D) { M.Neg32(S, D); }, [](int64 A) { return static_cast<int64>(Lo32(0ull - static_cast<uint64>(A))); });
			RunMem<uint32>(*this, TEXT("Neg32"), [](FMasm& M, FAddress Mem) { M.Neg32(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
			RunMemBI<uint32>(*this, TEXT("Neg32"), [](FMasm& M, FBaseIndex Mem) { M.Neg32(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
		});
		It("Neg16 and Neg8 forms", [this] {
			RunMem<uint16>(*this, TEXT("Neg16"), [](FMasm& M, FAddress Mem) { M.Neg16(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
			RunMemBI<uint16>(*this, TEXT("Neg16"), [](FMasm& M, FBaseIndex Mem) { M.Neg16(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
			RunMem<uint8>(*this, TEXT("Neg8"), [](FMasm& M, FAddress Mem) { M.Neg8(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
			RunMemBI<uint8>(*this, TEXT("Neg8"), [](FMasm& M, FBaseIndex Mem) { M.Neg8(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
		});
		It("Neg64 forms", [this] {
			RunDst(*this, TEXT("Neg64"), [](FMasm& M, RegisterID D) { M.Neg64(D); }, [](int64 A) { return static_cast<int64>(0ull - static_cast<uint64>(A)); });
			RunUnarySrcDst(*this, TEXT("Neg64"), [](FMasm& M, RegisterID S, RegisterID D) { M.Neg64(S, D); }, [](int64 A) { return static_cast<int64>(0ull - static_cast<uint64>(A)); });
			RunMem<uint64>(*this, TEXT("Neg64"), [](FMasm& M, FAddress Mem) { M.Neg64(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
			RunMemBI<uint64>(*this, TEXT("Neg64"), [](FMasm& M, FBaseIndex Mem) { M.Neg64(Mem); }, [](uint64 Mem) { return 0ull - Mem; });
		});
	});

	Describe("Shifts", [this] {
		It("Lshift32 forms", [this] {
			auto Ref = [](int64 Value, int64 Count) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<uint32>(Value) << (Count & 31)))); };
			RunSrcDst(*this, TEXT("Lshift32(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.Lshift32(S, D); }, Ref, ShiftRegDstForms());
			RunOp1Op2Dst(*this, TEXT("Lshift32(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Lshift32(A, B, D); }, Ref, Shift32SrcCountDstForms());
			RunImmDst(*this, TEXT("Lshift32(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Lshift32(I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Lshift32(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Lshift32(S, I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Lshift32(Imm, Count, Dst)"), ShiftOperandImms(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Lshift32(I, S, D); }, [Ref](int64 Count, int32 I) { return Ref(I, Count); });
			RunMemRegDst<uint32>(*this, TEXT("Lshift32(Mem, Count, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Lshift32(Mem, R, D); }, [Ref](uint64 Mem, int64 Count) { return Ref(static_cast<int64>(Mem), Count); });
		});
		It("Rshift32 forms", [this] {
			auto Ref = [](int64 Value, int64 Count) { return static_cast<int64>(Lo32(static_cast<int64>(static_cast<int32>(Value) >> (Count & 31)))); };
			RunSrcDst(*this, TEXT("Rshift32(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.Rshift32(S, D); }, Ref, ShiftRegDstForms());
			RunOp1Op2Dst(*this, TEXT("Rshift32(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Rshift32(A, B, D); }, Ref, Shift32SrcCountDstForms());
			RunImmDst(*this, TEXT("Rshift32(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Rshift32(I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Rshift32(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Rshift32(S, I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Rshift32(Imm, Count, Dst)"), ShiftOperandImms(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Rshift32(I, S, D); }, [Ref](int64 Count, int32 I) { return Ref(I, Count); });
		});
		It("Urshift32 forms", [this] {
			auto Ref = [](int64 Value, int64 Count) { return static_cast<int64>(static_cast<uint32>(Value) >> (Count & 31)); };
			RunSrcDst(*this, TEXT("Urshift32(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.Urshift32(S, D); }, Ref, ShiftRegDstForms());
			RunOp1Op2Dst(*this, TEXT("Urshift32(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Urshift32(A, B, D); }, Ref, Shift32SrcCountDstForms());
			RunImmDst(*this, TEXT("Urshift32(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Urshift32(I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Urshift32(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Urshift32(S, I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Urshift32(Imm, Count, Dst)"), ShiftOperandImms(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Urshift32(I, S, D); }, [Ref](int64 Count, int32 I) { return Ref(I, Count); });
		});
		It("RotateRight32 and RotateLeft32 forms", [this] {
			auto RefR = [](int64 Value, int64 Count) { return static_cast<int64>(RotateRight32(static_cast<uint32>(Value), static_cast<int32>(Count & 31))); };
			auto RefL = [](int64 Value, int64 Count) { return static_cast<int64>(RotateLeft32(static_cast<uint32>(Value), static_cast<int32>(Count & 31))); };
			RunImmDst(*this, TEXT("RotateRight32(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.RotateRight32(I, D); }, [RefR](int64 A, int32 I) { return RefR(A, I); });
			RunSrcDst(*this, TEXT("RotateRight32(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.RotateRight32(S, D); }, RefR, ShiftRegDstForms());
			RunImmSrcDst(*this, TEXT("RotateRight32(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.RotateRight32(S, I, D); }, [RefR](int64 A, int32 I) { return RefR(A, I); });
			RunOp1Op2Dst(*this, TEXT("RotateRight32(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.RotateRight32(A, B, D); }, RefR, Shift32SrcCountDstForms());
			RunImmDst(*this, TEXT("RotateLeft32(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.RotateLeft32(I, D); }, [RefL](int64 A, int32 I) { return RefL(A, I); });
			RunSrcDst(*this, TEXT("RotateLeft32(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.RotateLeft32(S, D); }, RefL, ShiftRegDstForms());
			RunImmSrcDst(*this, TEXT("RotateLeft32(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.RotateLeft32(S, I, D); }, [RefL](int64 A, int32 I) { return RefL(A, I); });
			RunOp1Op2Dst(*this, TEXT("RotateLeft32(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.RotateLeft32(A, B, D); }, RefL, Shift32SrcCountDstForms());
		});
		It("Lshift64 forms", [this] {
			auto Ref = [](int64 Value, int64 Count) { return static_cast<int64>(static_cast<uint64>(Value) << (Count & 63)); };
			RunImmDst(*this, TEXT("Lshift64(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Lshift64(I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunSrcDst(*this, TEXT("Lshift64(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.Lshift64(S, D); }, Ref, ShiftRegDstForms());
			RunImmSrcDst(*this, TEXT("Lshift64(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Lshift64(S, I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunImmSrcDst(*this, TEXT("Lshift64(Imm, Count, Dst)"), ShiftOperandImms(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Lshift64(I, S, D); }, [Ref](int64 Count, int32 I) { return Ref(static_cast<int64>(static_cast<uint32>(I)), Count); });
			RunMemRegDst<uint64>(*this, TEXT("Lshift64(Mem, Count, Dst)"), [](FMasm& M, FAddress Mem, RegisterID R, RegisterID D) { M.Lshift64(Mem, R, D); }, [Ref](uint64 Mem, int64 Count) { return Ref(static_cast<int64>(Mem), Count); });
			RunOp1Op2Dst(*this, TEXT("Lshift64(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Lshift64(A, B, D); }, Ref, Shift64SrcCountDstForms());
		});
		It("Rshift64 forms", [this] {
			auto Ref = [](int64 Value, int64 Count) { return Value >> (Count & 63); };
			RunImmDst(*this, TEXT("Rshift64(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Rshift64(I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunSrcDst(*this, TEXT("Rshift64(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.Rshift64(S, D); }, Ref, ShiftRegDstForms());
			RunImmSrcDst(*this, TEXT("Rshift64(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Rshift64(S, I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunOp1Op2Dst(*this, TEXT("Rshift64(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Rshift64(A, B, D); }, Ref, Shift64SrcCountDstForms());
		});
		It("Urshift64 forms", [this] {
			auto Ref = [](int64 Value, int64 Count) { return static_cast<int64>(static_cast<uint64>(Value) >> (Count & 63)); };
			RunImmDst(*this, TEXT("Urshift64(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Urshift64(I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
			RunSrcDst(*this, TEXT("Urshift64(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.Urshift64(S, D); }, Ref, ShiftRegDstForms());
			RunOp1Op2Dst(*this, TEXT("Urshift64(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.Urshift64(A, B, D); }, Ref, Shift64SrcCountDstForms());
			RunImmSrcDst(*this, TEXT("Urshift64(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Urshift64(S, I, D); }, [Ref](int64 A, int32 I) { return Ref(A, I); });
		});
		It("RotateRight64 and RotateLeft64 forms", [this] {
			auto RefR = [](int64 Value, int64 Count) { return static_cast<int64>(RotateRight64(static_cast<uint64>(Value), static_cast<int32>(Count & 63))); };
			auto RefL = [](int64 Value, int64 Count) { return static_cast<int64>(RotateLeft64(static_cast<uint64>(Value), static_cast<int32>(Count & 63))); };
			RunImmDst(*this, TEXT("RotateRight64(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.RotateRight64(I, D); }, [RefR](int64 A, int32 I) { return RefR(A, I); });
			RunSrcDst(*this, TEXT("RotateRight64(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.RotateRight64(S, D); }, RefR, ShiftRegDstForms());
			RunOp1Op2Dst(*this, TEXT("RotateRight64(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.RotateRight64(A, B, D); }, RefR, Shift64SrcCountDstForms());
			RunImmSrcDst(*this, TEXT("RotateRight64(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.RotateRight64(S, I, D); }, [RefR](int64 A, int32 I) { return RefR(A, I); });
			RunImmDst(*this, TEXT("RotateLeft64(Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.RotateLeft64(I, D); }, [RefL](int64 A, int32 I) { return RefL(A, I); });
			RunSrcDst(*this, TEXT("RotateLeft64(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.RotateLeft64(S, D); }, RefL, ShiftRegDstForms());
			RunOp1Op2Dst(*this, TEXT("RotateLeft64(Src, Count, Dst)"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.RotateLeft64(A, B, D); }, RefL, Shift64SrcCountDstForms());
			RunImmSrcDst(*this, TEXT("RotateLeft64(Src, Imm, Dst)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.RotateLeft64(S, I, D); }, [RefL](int64 A, int32 I) { return RefL(A, I); });
		});
	});

	Describe("Bit counting and byte swapping", [this] {
		It("CountLeadingZeros32 and CountTrailingZeros32", [this] {
			RunUnarySrcDst(*this, TEXT("CountLeadingZeros32"), [](FMasm& M, RegisterID S, RegisterID D) { M.CountLeadingZeros32(S, D); }, [](int64 A) { return static_cast<int64>(Clz32(static_cast<uint32>(A))); });
			RunMemDst<uint32>(*this, TEXT("CountLeadingZeros32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.CountLeadingZeros32(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Clz32(static_cast<uint32>(Mem))); });
			RunUnarySrcDst(*this, TEXT("CountTrailingZeros32"), [](FMasm& M, RegisterID S, RegisterID D) { M.CountTrailingZeros32(S, D); }, [](int64 A) { return static_cast<int64>(Ctz32(static_cast<uint32>(A))); });
		});
		It("CountLeadingZeros64 and CountTrailingZeros64", [this] {
			RunUnarySrcDst(*this, TEXT("CountLeadingZeros64"), [](FMasm& M, RegisterID S, RegisterID D) { M.CountLeadingZeros64(S, D); }, [](int64 A) { return static_cast<int64>(Clz64(static_cast<uint64>(A))); });
			RunMemDst<uint64>(*this, TEXT("CountLeadingZeros64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.CountLeadingZeros64(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Clz64(Mem)); });
			RunUnarySrcDst(*this, TEXT("CountTrailingZeros64"), [](FMasm& M, RegisterID S, RegisterID D) { M.CountTrailingZeros64(S, D); }, [](int64 A) { return static_cast<int64>(Ctz64(static_cast<uint64>(A))); });
		});
		It("CountPopulation32 and CountPopulation64", [this] {
			if (!FMasm::SupportsCountPopulation())
			{
				AddInfo(TEXT("host CPU has no POPCNT; skipping"));
				return;
			}
			RunUnarySrcDst(*this, TEXT("CountPopulation32"), [](FMasm& M, RegisterID S, RegisterID D) { M.CountPopulation32(S, D); }, [](int64 A) { return static_cast<int64>(Popcount32(static_cast<uint32>(A))); });
			RunMemDst<uint32>(*this, TEXT("CountPopulation32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.CountPopulation32(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Popcount32(static_cast<uint32>(Mem))); });
			RunUnarySrcDst(*this, TEXT("CountPopulation64"), [](FMasm& M, RegisterID S, RegisterID D) { M.CountPopulation64(S, D); }, [](int64 A) { return static_cast<int64>(Popcount64(static_cast<uint64>(A))); });
			RunMemDst<uint64>(*this, TEXT("CountPopulation64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.CountPopulation64(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Popcount64(Mem)); });
		});
		It("ClearBit64", [this] {
			RunSrcDst(*this, TEXT("ClearBit64"), [](FMasm& M, RegisterID S, RegisterID D) { M.ClearBit64(S, D); }, [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) & ~(1ull << (B & 63))); });
		});
		It("ByteSwap16 and ByteSwap32 and ByteSwap64", [this] {
			RunDst(*this, TEXT("ByteSwap16"), [](FMasm& M, RegisterID D) { M.ByteSwap16(D); }, [](int64 A) { return static_cast<int64>(static_cast<uint16>(((static_cast<uint16>(A) & 0xff) << 8) | (static_cast<uint16>(A) >> 8))); });
			RunDst(*this, TEXT("ByteSwap32"), [](FMasm& M, RegisterID D) { M.ByteSwap32(D); }, [](int64 A) { return static_cast<int64>(BYTESWAP_ORDER32(static_cast<uint32>(A))); });
			RunDst(*this, TEXT("ByteSwap64"), [](FMasm& M, RegisterID D) { M.ByteSwap64(D); }, [](int64 A) { return static_cast<int64>(BYTESWAP_ORDER64(static_cast<uint64>(A))); });
		});
	});

	Describe("Moves and extensions", [this] {
		It("Move immediates zero or sign extend as documented", [this] {
			RunImmDst(*this, TEXT("Move(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.Move(I, D); }, [](int64, int32 I) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(I))); });
			RunImm64Dst(*this, TEXT("Move(Imm64)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.Move(I, D); }, [](int64, int64 I) { return I; });
			RunImm64Dst(*this, TEXT("Move(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.Move(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, [](int64, int64 I) { return I; });
			RunImmDst(*this, TEXT("SignExtend32To64(Imm)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.SignExtend32To64(I, D); }, [](int64, int32 I) { return static_cast<int64>(I); });
			RunImmDst(*this, TEXT("SignExtend32ToPtr(Imm)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.SignExtend32ToPtr(I, D); }, [](int64, int32 I) { return static_cast<int64>(I); });
			RunImmDst(*this, TEXT("ZeroExtend32ToWord(Imm)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.ZeroExtend32ToWord(I, D); }, [](int64, int32 I) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(I))); });
		});
		It("Move(Reg, Reg) and Swap", [this] {
			RunUnarySrcDst(*this, TEXT("Move"), [](FMasm& M, RegisterID S, RegisterID D) { M.Move(S, D); }, [](int64 A) { return A; });
			// Swap exchanges and then the source holds the old destination value.
			for (const FTwoRegs& Regs : TwoRegisterForms())
			{
				TCompiledFunction<int64(int64, int64, int64*)> Fn = CompileFramed<int64(int64, int64, int64*)>("Swap", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Regs.Dst}, {Arg1, Regs.Src}, {Arg2, X86Registers::R10}});
					Masm.Swap(Regs.Src, Regs.Dst);
					Masm.Store64(Regs.Src, Addr(X86Registers::R10));
					Masm.Move(Regs.Dst, ReturnReg);
				});
				for (int64 A : Int64Values())
				{
					int64 SrcAfter = 0;
					const int64 B = ~A;
					const int64 DstAfter = Fn(A, B, &SrcAfter);
					if (Regs.Src == Regs.Dst)
					{
						ExpectEq(*this, FormName(TEXT("Swap same"), Regs.Src), DstAfter, B);
					}
					else
					{
						ExpectEq(*this, FormName(TEXT("Swap dst"), Regs.Src, Regs.Dst), DstAfter, B);
						ExpectEq(*this, FormName(TEXT("Swap src"), Regs.Src, Regs.Dst), SrcAfter, A);
					}
				}
			}
		});
		It("Swap32 and Swap64 register and memory forms", [this] {
			for (const FTwoRegs& Regs : TwoRegisterForms())
			{
				if (Regs.Src == Regs.Dst)
				{
					continue;
				}
				TCompiledFunction<int64(int64, int64, int64*)> Fn32 = CompileFramed<int64(int64, int64, int64*)>("Swap32", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Regs.Dst}, {Arg1, Regs.Src}, {Arg2, X86Registers::R10}});
					Masm.Swap32(Regs.Src, Regs.Dst);
					Masm.Store64(Regs.Src, Addr(X86Registers::R10));
					Masm.Move(Regs.Dst, ReturnReg);
				});
				TCompiledFunction<int64(int64, int64, int64*)> Fn64 = CompileFramed<int64(int64, int64, int64*)>("Swap64", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Regs.Dst}, {Arg1, Regs.Src}, {Arg2, X86Registers::R10}});
					Masm.Swap64(Regs.Src, Regs.Dst);
					Masm.Store64(Regs.Src, Addr(X86Registers::R10));
					Masm.Move(Regs.Dst, ReturnReg);
				});
				for (int64 A : Int64Values())
				{
					const int64 B = static_cast<int64>(~static_cast<uint64>(A) + 12345ull);
					int64 SrcAfter = 0;
					ExpectEq(*this, FormName(TEXT("Swap32 dst"), Regs.Src, Regs.Dst), Fn32(A, B, &SrcAfter), static_cast<int64>(Lo32(B)));
					ExpectEq(*this, FormName(TEXT("Swap32 src"), Regs.Src, Regs.Dst), SrcAfter, static_cast<int64>(Lo32(A)));
					ExpectEq(*this, FormName(TEXT("Swap64 dst"), Regs.Src, Regs.Dst), Fn64(A, B, &SrcAfter), B);
					ExpectEq(*this, FormName(TEXT("Swap64 src"), Regs.Src, Regs.Dst), SrcAfter, A);
				}
			}
			// Memory forms: the register receives the old memory value and memory the register value.
			RunSrcMem<uint32>(*this, TEXT("Swap32(Reg, Mem) memory"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Swap32(S, Mem); }, [](uint64, int64 S) { return static_cast<uint64>(S); });
			RunMemDst<uint32>(*this, TEXT("Swap32(Reg, Mem) register"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Swap32(D, Mem); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunSrcMem<uint64>(*this, TEXT("Swap64(Reg, Mem) memory"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Swap64(S, Mem); }, [](uint64, int64 S) { return static_cast<uint64>(S); });
			RunMemDst<uint64>(*this, TEXT("Swap64(Reg, Mem) register"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Swap64(D, Mem); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
		});
		It("byte and word extensions", [this] {
			RunUnarySrcDst(*this, TEXT("ZeroExtend8To32"), [](FMasm& M, RegisterID S, RegisterID D) { M.ZeroExtend8To32(S, D); }, [](int64 A) { return static_cast<int64>(Lo8(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("ZeroExtend8To64"), [](FMasm& M, RegisterID S, RegisterID D) { M.ZeroExtend8To64(S, D); }, [](int64 A) { return static_cast<int64>(Lo8(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("SignExtend8To32"), [](FMasm& M, RegisterID S, RegisterID D) { M.SignExtend8To32(S, D); }, [](int64 A) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(static_cast<int32>(static_cast<int8>(A))))); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("SignExtend8To64"), [](FMasm& M, RegisterID S, RegisterID D) { M.SignExtend8To64(S, D); }, [](int64 A) { return static_cast<int64>(static_cast<int8>(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("ZeroExtend16To32"), [](FMasm& M, RegisterID S, RegisterID D) { M.ZeroExtend16To32(S, D); }, [](int64 A) { return static_cast<int64>(Lo16(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("ZeroExtend16To64"), [](FMasm& M, RegisterID S, RegisterID D) { M.ZeroExtend16To64(S, D); }, [](int64 A) { return static_cast<int64>(Lo16(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("SignExtend16To32"), [](FMasm& M, RegisterID S, RegisterID D) { M.SignExtend16To32(S, D); }, [](int64 A) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(static_cast<int32>(static_cast<int16>(A))))); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("SignExtend16To64"), [](FMasm& M, RegisterID S, RegisterID D) { M.SignExtend16To64(S, D); }, [](int64 A) { return static_cast<int64>(static_cast<int16>(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("SignExtend32To64"), [](FMasm& M, RegisterID S, RegisterID D) { M.SignExtend32To64(S, D); }, [](int64 A) { return SignExtend32(static_cast<uint32>(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("SignExtend32ToPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.SignExtend32ToPtr(S, D); }, [](int64 A) { return SignExtend32(static_cast<uint32>(A)); }, ExtendForms());
			RunUnarySrcDst(*this, TEXT("ZeroExtend32ToWord"), [](FMasm& M, RegisterID S, RegisterID D) { M.ZeroExtend32ToWord(S, D); }, [](int64 A) { return static_cast<int64>(Lo32(A)); }, ExtendForms());
		});
		It("SetCarry", [this] {
			TCompiledFunction<int64(int64, int64)> Fn = CompileFramed<int64(int64, int64)>("SetCarry", [](FMasm& Masm) {
				Masm.Move(Imm64(Garbage64), X86Registers::R12);
				Masm.Move(Arg0, X86Registers::R13);
				Masm.Add32(Arg1, X86Registers::R13);
				Masm.SetCarry(X86Registers::R12);
				Masm.Move(X86Registers::R12, ReturnReg);
			});
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					ExpectEq(*this, FmtArgs(TEXT("SetCarry"), A, B), Fn(A, B), FlagsAfterAdd32(static_cast<uint32>(A), static_cast<uint32>(B)).bCarry ? 1 : 0);
				}
			}
		});
	});

	Describe("Pointer-sized wrappers", [this] {
		It("AddPtr forms", [this] {
			auto Add = [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(B)); };
			RunSrcDst(*this, TEXT("AddPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.AddPtr(S, D); }, Add);
			RunOp1Op2Dst(*this, TEXT("AddPtr"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.AddPtr(A, B, D); }, Add);
			RunMemDst<uint64>(*this, TEXT("AddPtr"), [](FMasm& M, FAddress Mem, RegisterID D) { M.AddPtr(Mem, D); }, [Add](int64 A, uint64 Mem) { return Add(A, static_cast<int64>(Mem)); });
			RunAbsDst<uint64>(*this, TEXT("AddPtr"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.AddPtr(Mem, D); }, [Add](int64 A, uint64 Mem) { return Add(A, static_cast<int64>(Mem)); });
			RunImmDst(*this, TEXT("AddPtr(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.AddPtr(I, D); }, [Add](int64 A, int32 I) { return Add(A, I); });
			RunImmSrcDst(*this, TEXT("AddPtr(Imm32, Src)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.AddPtr(I, S, D); }, [Add](int64 A, int32 I) { return Add(A, I); });
			RunImm64Dst(*this, TEXT("AddPtr(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.AddPtr(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, Add);
			RunImm64SrcDst(*this, TEXT("AddPtr(ImmPtr, Src)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID S, RegisterID D) { M.AddPtr(ImmPtr(reinterpret_cast<const void*>(I.Value)), S, D); }, Add);
			RunImmMem<uint64>(*this, TEXT("AddPtr"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.AddPtr(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
			RunImmAbs<uint64>(*this, TEXT("AddPtr"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.AddPtr(I, Mem); }, [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); });
		});
		It("SubPtr forms", [this] {
			auto Sub = [](int64 A, int64 B) { return static_cast<int64>(static_cast<uint64>(A) - static_cast<uint64>(B)); };
			RunSrcDst(*this, TEXT("SubPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.SubPtr(S, D); }, Sub);
			RunOp1Op2Dst(*this, TEXT("SubPtr"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.SubPtr(A, B, D); }, Sub);
			RunImmDst(*this, TEXT("SubPtr(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.SubPtr(I, D); }, [Sub](int64 A, int32 I) { return Sub(A, I); });
			RunImmSrcDst(*this, TEXT("SubPtr(Src, Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.SubPtr(S, I, D); }, [Sub](int64 A, int32 I) { return Sub(A, I); });
			RunImm64Dst(*this, TEXT("SubPtr(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.SubPtr(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, Sub);
		});
		It("AndPtr and OrPtr and XorPtr forms", [this] {
			RunSrcDst(*this, TEXT("AndPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.AndPtr(S, D); }, [](int64 A, int64 B) { return A & B; });
			RunImmDst(*this, TEXT("AndPtr(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.AndPtr(I, D); }, [](int64 A, int32 I) { return A & static_cast<int64>(I); });
			RunImm64Dst(*this, TEXT("AndPtr(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.AndPtr(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, [](int64 A, int64 I) { return A & I; });
			RunSrcDst(*this, TEXT("OrPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.OrPtr(S, D); }, [](int64 A, int64 B) { return A | B; });
			RunOp1Op2Dst(*this, TEXT("OrPtr"), [](FMasm& M, RegisterID A, RegisterID B, RegisterID D) { M.OrPtr(A, B, D); }, [](int64 A, int64 B) { return A | B; });
			RunImmDst(*this, TEXT("OrPtr(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.OrPtr(I, D); }, [](int64 A, int32 I) { return A | static_cast<int64>(I); });
			RunImmSrcDst(*this, TEXT("OrPtr(Imm32, Src)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.OrPtr(I, S, D); }, [](int64 A, int32 I) { return A | static_cast<int64>(I); });
			RunImm64Dst(*this, TEXT("OrPtr(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.OrPtr(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, [](int64 A, int64 I) { return A | I; });
			RunSrcDst(*this, TEXT("XorPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.XorPtr(S, D); }, [](int64 A, int64 B) { return A ^ B; });
			RunMemDst<uint64>(*this, TEXT("XorPtr"), [](FMasm& M, FAddress Mem, RegisterID D) { M.XorPtr(Mem, D); }, [](int64 A, uint64 Mem) { return static_cast<int64>(static_cast<uint64>(A) ^ Mem); });
			RunSrcMem<uint64>(*this, TEXT("XorPtr"), [](FMasm& M, RegisterID S, FAddress Mem) { M.XorPtr(S, Mem); }, [](uint64 Mem, int64 S) { return Mem ^ static_cast<uint64>(S); });
			RunImmDst(*this, TEXT("XorPtr(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.XorPtr(I, D); }, [](int64 A, int32 I) { return A ^ static_cast<int64>(I); });
			RunImm64Dst(*this, TEXT("XorPtr(ImmPtr)"), [](FMasm& M, FMasm::FTrustedImm64 I, RegisterID D) { M.XorPtr(ImmPtr(reinterpret_cast<const void*>(I.Value)), D); }, [](int64 A, int64 I) { return A ^ I; });
		});
		It("LshiftPtr and RshiftPtr and UrshiftPtr and RotateRightPtr and NegPtr", [this] {
			auto Lsh = [](int64 Value, int64 Count) { return static_cast<int64>(static_cast<uint64>(Value) << (Count & 63)); };
			auto Rsh = [](int64 Value, int64 Count) { return Value >> (Count & 63); };
			auto Ursh = [](int64 Value, int64 Count) { return static_cast<int64>(static_cast<uint64>(Value) >> (Count & 63)); };
			RunImmDst(*this, TEXT("LshiftPtr(Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.LshiftPtr(I, D); }, [Lsh](int64 A, int32 I) { return Lsh(A, I); });
			RunImmSrcDst(*this, TEXT("LshiftPtr(Src, Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.LshiftPtr(S, I, D); }, [Lsh](int64 A, int32 I) { return Lsh(A, I); });
			RunImmSrcDst(*this, TEXT("LshiftPtr(Imm, Count)"), ShiftOperandImms(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.LshiftPtr(I, S, D); }, [Lsh](int64 Count, int32 I) { return Lsh(static_cast<int64>(static_cast<uint32>(I)), Count); });
			RunImmDst(*this, TEXT("RshiftPtr(Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.RshiftPtr(I, D); }, [Rsh](int64 A, int32 I) { return Rsh(A, I); });
			RunImmSrcDst(*this, TEXT("RshiftPtr(Src, Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.RshiftPtr(S, I, D); }, [Rsh](int64 A, int32 I) { return Rsh(A, I); });
			RunImmDst(*this, TEXT("UrshiftPtr(Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.UrshiftPtr(I, D); }, [Ursh](int64 A, int32 I) { return Ursh(A, I); });
			RunSrcDst(*this, TEXT("UrshiftPtr(Count, Dst)"), [](FMasm& M, RegisterID S, RegisterID D) { M.UrshiftPtr(S, D); }, Ursh, ShiftRegDstForms());
			RunImmSrcDst(*this, TEXT("UrshiftPtr(Src, Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.UrshiftPtr(S, I, D); }, [Ursh](int64 A, int32 I) { return Ursh(A, I); });
			RunImmDst(*this, TEXT("RotateRightPtr(Imm)"), ShiftCounts(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID D) { M.RotateRightPtr(I, D); }, [](int64 A, int32 I) { return static_cast<int64>(RotateRight64(static_cast<uint64>(A), I & 63)); });
			RunDst(*this, TEXT("NegPtr"), [](FMasm& M, RegisterID D) { M.NegPtr(D); }, [](int64 A) { return static_cast<int64>(0ull - static_cast<uint64>(A)); });
			RunUnarySrcDst(*this, TEXT("NegPtr"), [](FMasm& M, RegisterID S, RegisterID D) { M.NegPtr(S, D); }, [](int64 A) { return static_cast<int64>(0ull - static_cast<uint64>(A)); });
		});
		It("Lea32 and Lea64", [this] {
			RunImmSrcDst(*this, TEXT("Lea32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Lea32(Addr(S, I.Value), D); }, [](int64 A, int32 I) { return static_cast<int64>(Lo32(static_cast<uint64>(A) + static_cast<uint64>(static_cast<int64>(I)))); });
			RunImmSrcDst(*this, TEXT("Lea64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, RegisterID S, RegisterID D) { M.Lea64(Addr(S, I.Value), D); }, [](int64 A, int32 I) { return static_cast<int64>(static_cast<uint64>(A) + static_cast<uint64>(static_cast<int64>(I))); });
		});
		It("register index helpers", [this] {
			TestEqual("NextRegister", static_cast<int32>(FMasm::NextRegister(X86Registers::RAX)), static_cast<int32>(X86Registers::RCX));
			TestEqual("NextFPRegister", static_cast<int32>(FMasm::NextFPRegister(X86Registers::XMM3)), static_cast<int32>(X86Registers::XMM4));
			TestEqual("RegisterIndex", static_cast<int32>(FMasm::RegisterIndex(X86Registers::R15)), 15);
			TestEqual("FPRegisterIndex", static_cast<int32>(FMasm::FPRegisterIndex(X86Registers::XMM15)), 15);
			TestEqual("RegisterIndex(FPR)", static_cast<int32>(FMasm::RegisterIndex(X86Registers::XMM1)), 17);
			TestEqual("TotalNumberOfRegisters", static_cast<int32>(FMasm::TotalNumberOfRegisters()), 32);
			TestTrue("IsPtrAlignedAddressOffset small", FMasm::IsPtrAlignedAddressOffset(16));
			TestFalse("IsPtrAlignedAddressOffset huge", FMasm::IsPtrAlignedAddressOffset(ptrdiff_t(1) << 40));
			TestEqual("PushToSaveByteOffset", static_cast<int64>(FMasm::PushToSaveByteOffset()), int64(8));
			TestTrue("IsBreakpoint on int3", [] {
				uint8 Int3 = 0xcc;
				return FMasm::IsBreakpoint(&Int3);
			}());
			TestFalse("IsBreakpoint on nop", [] {
				uint8 Nop = 0x90;
				return FMasm::IsBreakpoint(&Nop);
			}());
		});
		It("condition helpers", [this] {
			for (const FRelationalCondition& Rel : RelationalConditions())
			{
				const FString Name = Rel.Name;
				for (int64 A : {int64(-3), int64(0), int64(5)})
				{
					for (int64 B : {int64(-3), int64(0), int64(5)})
					{
						ExpectEq(*this, Name + TEXT(" Invert"), EvalRelational(FMasm::Invert(Rel.Cond), A, B, 64) ? 1 : 0, EvalRelational(Rel.Cond, A, B, 64) ? 0 : 1);
						ExpectEq(*this, Name + TEXT(" Commute"), EvalRelational(FMasm::Commute(Rel.Cond), B, A, 64) ? 1 : 0, EvalRelational(Rel.Cond, A, B, 64) ? 1 : 0);
						ExpectEq(*this, Name + TEXT(" Flip"), EvalRelational(FMasm::Flip(Rel.Cond), B, A, 64) ? 1 : 0, EvalRelational(Rel.Cond, A, B, 64) ? 1 : 0);
					}
				}
				TestEqual(*(Name + TEXT(" IsSigned")), FMasm::IsSigned(Rel.Cond), Rel.Cond == FMasm::Equal || Rel.Cond == FMasm::NotEqual || Rel.Cond == FMasm::GreaterThan || Rel.Cond == FMasm::GreaterThanOrEqual || Rel.Cond == FMasm::LessThan || Rel.Cond == FMasm::LessThanOrEqual);
				TestEqual(*(Name + TEXT(" IsUnsigned")), FMasm::IsUnsigned(Rel.Cond), Rel.Cond == FMasm::Equal || Rel.Cond == FMasm::NotEqual || Rel.Cond == FMasm::Above || Rel.Cond == FMasm::AboveOrEqual || Rel.Cond == FMasm::Below || Rel.Cond == FMasm::BelowOrEqual);
			}
			for (const FResultCondition& Res : TestResultConditions())
			{
				TestTrue(*FString::Printf(TEXT("%s IsInvertible"), Res.Name), FMasm::IsInvertible(Res.Cond));
				const FFlags Flags{false, false, true, false};
				TestEqual(*FString::Printf(TEXT("%s Invert"), Res.Name), EvalResult(FMasm::Invert(Res.Cond), Flags), !EvalResult(Res.Cond, Flags));
				TestEqual(*FString::Printf(TEXT("%s IsSigned"), Res.Name), FMasm::IsSigned(Res.Cond), true);
				TestEqual(*FString::Printf(TEXT("%s IsUnsigned"), Res.Name), FMasm::IsUnsigned(Res.Cond), Res.Cond == FMasm::Zero || Res.Cond == FMasm::NonZero);
			}
			TestFalse("Carry IsInvertible", FMasm::IsInvertible(FMasm::Carry));
			TestFalse("Overflow IsInvertible", FMasm::IsInvertible(FMasm::Overflow));
			for (const FDoubleCondition& Dbl : DoubleConditions())
			{
				const double Values[] = {1.0, 2.0, std::numeric_limits<double>::quiet_NaN()};
				for (double A : Values)
				{
					for (double B : Values)
					{
						TestEqual(*FString::Printf(TEXT("%s Invert"), Dbl.Name), EvalDouble(FMasm::Invert(Dbl.Cond), A, B), !EvalDouble(Dbl.Cond, A, B));
					}
				}
			}
			TestEqual("Invert(Success)", static_cast<int32>(FAbstractMacroAssemblerBase::Invert(FMasm::Success)), static_cast<int32>(FMasm::Failure));
			TestEqual("Invert(Failure)", static_cast<int32>(FAbstractMacroAssemblerBase::Invert(FMasm::Failure)), static_cast<int32>(FMasm::Success));
			TestTrue("CommuteCompareToZeroIntoTest(Equal)", FMasm::CommuteCompareToZeroIntoTest(FMasm::Equal).Get(FMasm::Carry) == FMasm::Zero);
			TestTrue("CommuteCompareToZeroIntoTest(NotEqual)", FMasm::CommuteCompareToZeroIntoTest(FMasm::NotEqual).Get(FMasm::Carry) == FMasm::NonZero);
			TestTrue("CommuteCompareToZeroIntoTest(LessThan)", FMasm::CommuteCompareToZeroIntoTest(FMasm::LessThan).Get(FMasm::Carry) == FMasm::Signed);
			TestTrue("CommuteCompareToZeroIntoTest(GreaterThanOrEqual)", FMasm::CommuteCompareToZeroIntoTest(FMasm::GreaterThanOrEqual).Get(FMasm::Carry) == FMasm::PositiveOrZero);
			TestTrue("CommuteCompareToZeroIntoTest(Above)", FMasm::CommuteCompareToZeroIntoTest(FMasm::Above).Get(FMasm::Carry) == FMasm::NonZero);
			TestTrue("CommuteCompareToZeroIntoTest(BelowOrEqual)", FMasm::CommuteCompareToZeroIntoTest(FMasm::BelowOrEqual).Get(FMasm::Carry) == FMasm::Zero);
			TestFalse("CommuteCompareToZeroIntoTest(Below)", FMasm::CommuteCompareToZeroIntoTest(FMasm::Below).IsSet());
			TestTrue("IsSignedCondition", FMasm::IsSignedCondition(FMasm::LessThan) && !FMasm::IsSignedCondition(FMasm::Below));
		});
	});

	Describe("Miscellaneous", [this] {
		It("Nop and Pause and fences execute", [this] {
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("Misc", [](FMasm& Masm) {
				Masm.Nop();
				Masm.Pause();
				Masm.MemoryFence();
				Masm.StoreFence();
				Masm.LoadFence();
				Masm.Lfence();
				Masm.Mfence();
				Masm.Sfence();
				Masm.EmitNops(17);
				Masm.Move(Arg0, ReturnReg);
			});
			ExpectEq(*this, TEXT("Misc"), Fn(123), 123);
		});
		It("Breakpoint plants an int3 and Align pads to 16 bytes", [this] {
			FMasm Masm;
			Masm.Move(Imm32(1), ReturnReg);
			Masm.Ret();
			FMasm::FLabel BreakLabel = Masm.Label();
			Masm.Breakpoint();
			FMasm::FLabel Aligned = Masm.Align();
			Masm.Move(Imm32(2), ReturnReg);
			Masm.Ret();
			FLinkBuffer LinkBuffer(Masm);
			const uint32 AlignedOffset = LinkBuffer.OffsetOf(Aligned);
			FCodeLocationLabel BreakLocation = LinkBuffer.LocationOf(BreakLabel);
			FCodeLocationLabel AlignedLocation = LinkBuffer.LocationOf(Aligned);
			TCompiledFunction<int64()> Fn(LinkBuffer.FinalizeCode("Breakpoint"));
			ExpectEq(*this, TEXT("runs"), Fn(), 1);
			TestTrue("int3 at label", FMasm::IsBreakpoint(BreakLocation.Get()));
			TestEqual("aligned offset", static_cast<int32>(AlignedOffset % 16), 0);
			TestTrue("aligned address", (reinterpret_cast<uintptr_t>(AlignedLocation.Get()) % 16) == 0);
			TCompiledFunction<int64()> Second(FCodeRef::CreateSelfManagedCodeRef(FCodePtr(AlignedLocation.Get())));
			ExpectEq(*this, TEXT("code after alignment"), Second(), 2);
		});
		It("scratch register permission scopes", [this] {
			FMasm Masm;
			{
				FDisallowMacroScratchRegisterUsage Disallow(Masm);
				{
					FAllowMacroScratchRegisterUsage Allow(Masm);
					TestEqual("ScratchRegister inside Allow", static_cast<int32>(Masm.ScratchRegister()), static_cast<int32>(FMasm::ScratchRegisterID));
				}
			}
			TestEqual("ScratchRegister after scopes", static_cast<int32>(Masm.ScratchRegister()), static_cast<int32>(X86Registers::R11));
			TestEqual("FpTempRegister", static_cast<int32>(FMasm::FpTempRegister), static_cast<int32>(X86Registers::XMM15));
			TestEqual("DebugOffset starts at zero", static_cast<int32>(Masm.DebugOffset()), 0);
			Masm.Nop();
			TestEqual("DebugOffset advances", static_cast<int32>(Masm.DebugOffset()), 1);
		});
		It("CPU feature queries agree with the host", [this] {
			// The emitters used throughout these tests require at least SSE2; the rest only need to be consistent.
			TestEqual("SSE4.1 implies SSE3", FMasm::SupportsSSE4_1() && !FMasm::SupportsSSE3(), false);
			TestEqual("SSE4.2 implies SSE4.1", FMasm::SupportsSSE4_2() && !FMasm::SupportsSSE4_1(), false);
			TestEqual("AVX2 implies AVX", FMasm::SupportsAVX2() && !FMasm::SupportsAVX(), false);
			TestEqual("rounding is SSE4.1", FMasm::SupportsFloatingPointRounding(), FMasm::SupportsSSE4_1());
			(void)FMasm::SupportsSupplementalSSE3();
			(void)FMasm::SupportsBMI1();
			(void)FMasm::SupportsLZCNT();
			(void)FMasm::SupportsCountPopulation();
		});
	});
}

// ============================================================================
// Compare, Branch, and Conditional Move Tests
// ============================================================================

// Compare, branch, conditional move and arithmetic-branch emitters: every ERelationalCondition and EResultCondition
// with both the taken and the not-taken outcome.
BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerBranchTestFixture,
	"VerseVMMacroAssembler.Branch",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerBranchTestFixture)

namespace
{
using namespace Verse;
using namespace Verse::MasmTest;

// Registers prepared by the branch runners before the emitter under test runs.
// Left = A, Right = B, Mem points at a two-slot buffer holding A then B, One holds 1, Dst is a free register.
struct FBranchOps
{
	RegisterID Left = X86Registers::RBX;
	RegisterID Right = X86Registers::R12;
	RegisterID Mem = X86Registers::R13;
	RegisterID One = X86Registers::R14;
	RegisterID Dst = X86Registers::R15;
	// Register holding the arithmetic result after an arithmetic branch; the aliasing forms point it at their Dst.
	RegisterID Result = X86Registers::R15;
	int64* MemPtr = nullptr;

	FAddress LeftAddr() const { return Addr(Mem, 0); }
	FAddress RightAddr() const { return Addr(Mem, 8); }
	FBaseIndex LeftIndexed() const { return Indexed(Mem, One, FMasm::TimesEight, -8); }
	FBaseIndex RightIndexed() const { return Indexed(Mem, One, FMasm::TimesEight, 0); }
	FAbsoluteAddress LeftAbsolute() const { return Absolute(MemPtr); }
	FAbsoluteAddress RightAbsolute() const { return Absolute(MemPtr + 1); }
};

void EmitBranchSetup(FMasm& Masm, const FBranchOps& Ops, RegisterID OutReg = FMasm::InvalidGPRReg)
{
	if (OutReg != FMasm::InvalidGPRReg)
	{
		EmitParallelMove(Masm, {{Arg0, Ops.Left}, {Arg1, Ops.Right}, {Arg2, Ops.Mem}, {Arg3, OutReg}});
	}
	else
	{
		EmitParallelMove(Masm, {{Arg0, Ops.Left}, {Arg1, Ops.Right}, {Arg2, Ops.Mem}});
	}
	Masm.Move(Imm32(1), Ops.One);
	Masm.Move(Imm64(Garbage64), Ops.Dst);
}

// Returns 1 when Taken is reached, 0 otherwise.
void EmitTakenFlag(FMasm& Masm, FMasm::FJump Taken)
{
	Masm.Move(Imm32(0), ReturnReg);
	FMasm::FJump Done = Masm.Jump();
	Taken.Link(Masm);
	Masm.Move(Imm32(1), ReturnReg);
	Done.Link(Masm);
}

using FBranchFn = TCompiledFunction<int64(int64, int64, int64*)>;

// Emit(Masm, Cond, Ops) -> FJump; Expected(Cond, A, B) -> bool.
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunBranch(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, EmitFn&& Emit, ExpectFn&& Expected)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const auto& Cond : Conds)
	{
		FBranchOps Ops;
		Ops.MemPtr = Mem;
		FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunBranch", [&](FMasm& Masm) {
			EmitBranchSetup(Masm, Ops);
			EmitTakenFlag(Masm, Emit(Masm, Cond.Cond, Ops));
		});
		const FString Form = FString::Printf(TEXT("%s %s"), Name, Cond.Name);
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (int64 B : Int64Values())
			{
				Mem[0] = A;
				Mem[1] = B;
				bOk = Check(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, Mem), Expected(Cond.Cond, A, B) ? 1 : 0);
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Emit(Masm, Cond, Ops, Imm) -> FJump; Expected(Cond, A, Imm) -> bool. One function per immediate.
template <typename CondList, typename ImmType, typename EmitFn, typename ExpectFn>
void RunBranchImm(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, TArrayView<const ImmType> Imms, EmitFn&& Emit, ExpectFn&& Expected)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const auto& Cond : Conds)
	{
		for (ImmType Imm : Imms)
		{
			FBranchOps Ops;
			Ops.MemPtr = Mem;
			FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunBranchImm", [&](FMasm& Masm) {
				EmitBranchSetup(Masm, Ops);
				EmitTakenFlag(Masm, Emit(Masm, Cond.Cond, Ops, Imm));
			});
			const FString Form = FString::Printf(TEXT("%s %s imm 0x%llx"), Name, Cond.Name, static_cast<uint64>(static_cast<int64>(Imm)));
			for (int64 A : Int64Values())
			{
				Mem[0] = A;
				Mem[1] = A;
				if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A, A, Mem), Expected(Cond.Cond, A, Imm) ? 1 : 0))
				{
					break;
				}
			}
		}
	}
}

// Backwards branch forms: Emit(Masm, Cond, Ops, Target) links to a label emitted earlier.
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunBranchLabel(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, EmitFn&& Emit, ExpectFn&& Expected)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const auto& Cond : Conds)
	{
		FBranchOps Ops;
		Ops.MemPtr = Mem;
		FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunBranchLabel", [&](FMasm& Masm) {
			EmitBranchSetup(Masm, Ops);
			Masm.Move(Imm32(0), ReturnReg);
			FMasm::FJump Skip = Masm.Jump();
			FMasm::FLabel Target = Masm.Label();
			Masm.Move(Imm32(1), ReturnReg);
			FMasm::FJump Done = Masm.Jump();
			Skip.Link(Masm);
			Emit(Masm, Cond.Cond, Ops, Target);
			Done.Link(Masm);
		});
		const FString Form = FString::Printf(TEXT("%s %s"), Name, Cond.Name);
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (int64 B : Int64Values())
			{
				Mem[0] = A;
				Mem[1] = B;
				bOk = Check(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, Mem), Expected(Cond.Cond, A, B) ? 1 : 0);
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Arithmetic branches: Emit(Masm, Cond, Ops) performs the operation leaving the result in Ops.Dst (register forms)
// or in Mem[1] (memory forms) and returns the FJump. Flags(A, B) gives the expected flags, Result(A, B) the expected
// value, compared as Bits wide.
template <typename CondList, typename EmitFn, typename FlagsFn, typename ResultFn>
void RunBranchArith(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, bool bResultInMemory, int32 Bits, EmitFn&& Emit, FlagsFn&& Flags, ResultFn&& Result)
{
	alignas(16) int64 Mem[2] = {0, 0};
	const uint64 Mask = Bits == 64 ? ~0ull : ((1ull << Bits) - 1);
	for (const auto& Cond : Conds)
	{
		FBranchOps Ops;
		Ops.MemPtr = Mem;
		TCompiledFunction<int64(int64, int64, int64*, int64*)> Fn = CompileFramed<int64(int64, int64, int64*, int64*)>("RunBranchArith", [&](FMasm& Masm) {
			EmitBranchSetup(Masm, Ops, X86Registers::R10);
			EmitTakenFlag(Masm, Emit(Masm, Cond.Cond, Ops));
			Masm.Store64(Ops.Result, Addr(X86Registers::R10));
		});
		const FString Form = FString::Printf(TEXT("%s %s"), Name, Cond.Name);
		bool bOk = true;
		for (int64 A : Int64Values())
		{
			for (int64 B : Int64Values())
			{
				Mem[0] = A;
				Mem[1] = B;
				int64 Out = 0;
				const int64 Taken = Fn(A, B, Mem, &Out);
				const FString What = Form + FmtArgs(TEXT(""), A, B);
				bOk = Check(Test, What, Taken, EvalResult(Cond.Cond, Flags(A, B)) ? 1 : 0);
				const uint64 Actual = bResultInMemory ? static_cast<uint64>(Mem[1]) : static_cast<uint64>(Out);
				const uint64 ExpectedResult = bResultInMemory ? (Result(A, B) & Mask) | (static_cast<uint64>(B) & ~Mask) : (Bits == 64 ? Result(A, B) : (Result(A, B) & Mask));
				bOk = Check(Test, What + TEXT(" result"), static_cast<int64>(Actual), static_cast<int64>(ExpectedResult)) && bOk;
				if (!bOk)
				{
					break;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

// Set-on-condition: Emit(Masm, Cond, Ops, Dst) writes 0 or 1 to Dst. Dst aliases Left and Right in turn.
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunCompare(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, EmitFn&& Emit, ExpectFn&& Expected)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const auto& Cond : Conds)
	{
		for (RegisterID Dst : {X86Registers::RAX, X86Registers::RBX, X86Registers::R12, X86Registers::R15})
		{
			FBranchOps Ops;
			Ops.MemPtr = Mem;
			FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunCompare", [&](FMasm& Masm) {
				EmitBranchSetup(Masm, Ops);
				if (Dst == X86Registers::RAX)
				{
					Masm.Move(Imm64(Garbage64), Dst);
				}
				Emit(Masm, Cond.Cond, Ops, Dst);
				Masm.Move(Dst, ReturnReg);
			});
			const FString Form = FString::Printf(TEXT("%s %s -> %s"), Name, Cond.Name, *RegName(Dst));
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					Mem[0] = A;
					Mem[1] = B;
					bOk = Check(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, Mem), Expected(Cond.Cond, A, B) ? 1 : 0);
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

template <typename CondList, typename ImmType, typename EmitFn, typename ExpectFn>
void RunCompareImm(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, TArrayView<const ImmType> Imms, EmitFn&& Emit, ExpectFn&& Expected)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const auto& Cond : Conds)
	{
		for (ImmType Imm : Imms)
		{
			for (RegisterID Dst : {X86Registers::RAX, X86Registers::RBX})
			{
				FBranchOps Ops;
				Ops.MemPtr = Mem;
				FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunCompareImm", [&](FMasm& Masm) {
					EmitBranchSetup(Masm, Ops);
					if (Dst == X86Registers::RAX)
					{
						Masm.Move(Imm64(Garbage64), Dst);
					}
					Emit(Masm, Cond.Cond, Ops, Imm, Dst);
					Masm.Move(Dst, ReturnReg);
				});
				const FString Form = FString::Printf(TEXT("%s %s imm 0x%llx -> %s"), Name, Cond.Name, static_cast<uint64>(static_cast<int64>(Imm)), *RegName(Dst));
				for (int64 A : Int64Values())
				{
					Mem[0] = A;
					Mem[1] = A;
					if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A, A, Mem), Expected(Cond.Cond, A, Imm) ? 1 : 0))
					{
						break;
					}
				}
			}
		}
	}
}

// Conditional moves selecting between Then and Else into Dst, over the aliasing patterns the emitters special-case.
struct FCMovRegs
{
	RegisterID Then;
	RegisterID Else;
	RegisterID Dst;
};

TArrayView<const FCMovRegs> CMovForms()
{
	static const FCMovRegs Values[] = {
		{X86Registers::R8, X86Registers::R9, X86Registers::RAX},
		{X86Registers::RAX, X86Registers::R9, X86Registers::RAX},
		{X86Registers::R8, X86Registers::RAX, X86Registers::RAX},
		{X86Registers::R10, X86Registers::R15, X86Registers::RBP}};
	return Values;
}

// Emit(Masm, Cond, Ops, Then, Else, Dst); Expected(Cond, L, R) -> bool. Fn(L, R, Then, Else) returns Dst.
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunCMov(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, EmitFn&& Emit, ExpectFn&& Expected)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const auto& Cond : Conds)
	{
		for (const FCMovRegs& Regs : CMovForms())
		{
			FBranchOps Ops;
			Ops.MemPtr = Mem;
			TCompiledFunction<int64(int64, int64, int64, int64)> Fn = CompileFramed<int64(int64, int64, int64, int64)>("RunCMov", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, Ops.Left}, {Arg1, Ops.Right}, {Arg2, Regs.Then}, {Arg3, Regs.Else}});
				Masm.Move(Imm32(1), Ops.One);
				if (Regs.Dst != Regs.Then && Regs.Dst != Regs.Else)
				{
					Masm.Move(Imm64(Garbage64), Regs.Dst);
				}
				Emit(Masm, Cond.Cond, Ops, Regs.Then, Regs.Else, Regs.Dst);
				Masm.Move(Regs.Dst, ReturnReg);
			});
			const FString Form = FString::Printf(TEXT("%s %s [%s, %s, %s]"), Name, Cond.Name, *RegName(Regs.Then), *RegName(Regs.Else), *RegName(Regs.Dst));
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					const int64 Then = 0x1111000011110000ll ^ A;
					const int64 Else = 0x2222000022220000ll ^ B;
					bOk = Check(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, Then, Else), Expected(Cond.Cond, A, B) ? Then : Else);
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// Two-operand conditional move: Dst = Cond ? Src : Dst. Emit(Masm, Cond, Ops, Src, Dst).
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunCMovSrcDst(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, EmitFn&& Emit, ExpectFn&& Expected)
{
	for (const auto& Cond : Conds)
	{
		for (const FTwoRegs& Regs : {FTwoRegs{X86Registers::R8, X86Registers::RAX}, FTwoRegs{X86Registers::R10, X86Registers::RBP}})
		{
			FBranchOps Ops;
			TCompiledFunction<int64(int64, int64, int64, int64)> Fn = CompileFramed<int64(int64, int64, int64, int64)>("RunCMovSrcDst", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, Ops.Left}, {Arg1, Ops.Right}, {Arg2, Regs.Src}, {Arg3, Regs.Dst}});
				Emit(Masm, Cond.Cond, Ops, Regs.Src, Regs.Dst);
				Masm.Move(Regs.Dst, ReturnReg);
			});
			const FString Form = FString::Printf(TEXT("%s %s [%s, %s]"), Name, Cond.Name, *RegName(Regs.Src), *RegName(Regs.Dst));
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					const int64 Then = 0x1111000011110000ll ^ A;
					const int64 Else = 0x2222000022220000ll ^ B;
					bOk = Check(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, Then, Else), Expected(Cond.Cond, A, B) ? Then : Else);
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// Conditional move with an immediate right operand (and optionally an immediate Then case).
// Emit(Masm, Cond, Ops, Imm, Then, Else, Dst); Expected(Cond, L, Imm) -> bool. ThenImm, when set, replaces Then.
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunCMovImm(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, TArrayView<const int32> Imms, TOptional<int32> ThenImm, EmitFn&& Emit, ExpectFn&& Expected)
{
	for (const auto& Cond : Conds)
	{
		for (int32 Imm : Imms)
		{
			for (const FCMovRegs& Regs : CMovForms())
			{
				FBranchOps Ops;
				TCompiledFunction<int64(int64, int64, int64, int64)> Fn = CompileFramed<int64(int64, int64, int64, int64)>("RunCMovImm", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Ops.Left}, {Arg1, Ops.Right}, {Arg2, Regs.Then}, {Arg3, Regs.Else}});
					if (Regs.Dst != Regs.Then && Regs.Dst != Regs.Else)
					{
						Masm.Move(Imm64(Garbage64), Regs.Dst);
					}
					Emit(Masm, Cond.Cond, Ops, Imm, Regs.Then, Regs.Else, Regs.Dst);
					Masm.Move(Regs.Dst, ReturnReg);
				});
				const FString Form = FString::Printf(TEXT("%s %s imm 0x%x [%s, %s, %s]"), Name, Cond.Name, static_cast<uint32>(Imm), *RegName(Regs.Then), *RegName(Regs.Else), *RegName(Regs.Dst));
				for (int64 A : Int64Values())
				{
					const int64 Then = ThenImm.IsSet() ? static_cast<int64>(ZeroExtend32(static_cast<uint32>(ThenImm.GetValue()))) : (0x1111000011110000ll ^ A);
					const int64 Else = 0x2222000022220000ll ^ A;
					if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A, A, Then, Else), Expected(Cond.Cond, A, Imm) ? Then : Else))
					{
						break;
					}
				}
			}
		}
	}
}

// Conditional move with an immediate Then case: Dst = Cond ? ZeroExtend(ThenImm) : Else.
// Emit(Masm, Cond, Ops, ThenImm, Else, Dst); Expected(Cond, L, R) -> bool.
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunCMovThenImm(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, TArrayView<const int32> ThenImms, EmitFn&& Emit, ExpectFn&& Expected)
{
	for (const auto& Cond : Conds)
	{
		for (int32 ThenImm : ThenImms)
		{
			for (const FTwoRegs& Regs : {FTwoRegs{X86Registers::R9, X86Registers::RAX}, FTwoRegs{X86Registers::RAX, X86Registers::RAX}, FTwoRegs{X86Registers::R15, X86Registers::RBP}})
			{
				FBranchOps Ops;
				TCompiledFunction<int64(int64, int64, int64)> Fn = CompileFramed<int64(int64, int64, int64)>("RunCMovThenImm", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Ops.Left}, {Arg1, Ops.Right}, {Arg2, Regs.Src}});
					if (Regs.Dst != Regs.Src)
					{
						Masm.Move(Imm64(Garbage64), Regs.Dst);
					}
					Emit(Masm, Cond.Cond, Ops, Imm32(ThenImm), Regs.Src, Regs.Dst);
					Masm.Move(Regs.Dst, ReturnReg);
				});
				const FString Form = FString::Printf(TEXT("%s %s then 0x%x [%s, %s]"), Name, Cond.Name, static_cast<uint32>(ThenImm), *RegName(Regs.Src), *RegName(Regs.Dst));
				bool bOk = true;
				for (int64 A : Int64Values())
				{
					for (int64 B : Int64Values())
					{
						const int64 Else = 0x2222000022220000ll ^ B;
						bOk = Check(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, Else), Expected(Cond.Cond, A, B) ? static_cast<int64>(ZeroExtend32(static_cast<uint32>(ThenImm))) : Else);
						if (!bOk)
						{
							break;
						}
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

TArrayView<const int32> ThenImms()
{
	static const int32 Values[] = {0, 1, -1, 0x12345678};
	return Values;
}

TArrayView<const int32> TestMasks()
{
	static const int32 Values[] = {-1, 0, 1, 0x7f, 0x80, 0xff, 0x100, 0x8000, 0xff00, 0xff0000, static_cast<int32>(0xff000000u), static_cast<int32>(0x80000000u), 0x7fffffff, 0x12345678, static_cast<int32>(0xffff0000u), 0x00010001};
	return Values;
}

TArrayView<const int32> BitIndices()
{
	static const int32 Values[] = {0, 1, 7, 8, 15, 16, 31, 32, 33, 62, 63, 64, 65, 100};
	return Values;
}

// The 32-bit test emitters use a byte test when the mask fits one byte lane, which makes the sign flag reflect bit 7
// of that lane rather than bit 31. Signed and PositiveOrZero are therefore only checked with masks spanning the top
// lane or more than one lane, matching how the emitters are meant to be used.
bool IsSignSafeMask32(int32 Mask)
{
	if (Mask == -1)
	{
		return true;
	}
	const uint32 U = static_cast<uint32>(Mask);
	const bool bSingleLane = !(U & ~0xffu) || !(U & ~0xff00u) || !(U & ~0xff0000u) || !(U & ~0xff000000u);
	return !bSingleLane || !(U & ~0xff000000u);
}

bool ConditionNeedsSignSafeMask(EResultCondition Cond)
{
	return Cond == FMasm::Signed || Cond == FMasm::PositiveOrZero;
}

// Filters (Cond, Mask) pairs for the 32-bit test emitters.
template <typename CondList>
TArray<TPair<FResultCondition, int32>> TestPairs32(const CondList& Conds)
{
	TArray<TPair<FResultCondition, int32>> Pairs;
	for (const FResultCondition& Cond : Conds)
	{
		for (int32 Mask : TestMasks())
		{
			if (!ConditionNeedsSignSafeMask(Cond.Cond) || IsSignSafeMask32(Mask))
			{
				Pairs.Emplace(Cond, Mask);
			}
		}
	}
	return Pairs;
}

// Branch on TEST with an immediate mask: Emit(Masm, Cond, Ops, Mask) -> FJump; Flags(A, Mask) -> FFlags.
template <typename CondList, typename EmitFn, typename FlagsFn>
void RunBranchTestMask(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, bool bFilterSign32, EmitFn&& Emit, FlagsFn&& Flags)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const FResultCondition& Cond : Conds)
	{
		for (int32 Mask : TestMasks())
		{
			if (bFilterSign32 && ConditionNeedsSignSafeMask(Cond.Cond) && !IsSignSafeMask32(Mask))
			{
				continue;
			}
			FBranchOps Ops;
			Ops.MemPtr = Mem;
			FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunBranchTestMask", [&](FMasm& Masm) {
				EmitBranchSetup(Masm, Ops);
				EmitTakenFlag(Masm, Emit(Masm, Cond.Cond, Ops, Imm32(Mask)));
			});
			const FString Form = FString::Printf(TEXT("%s %s mask 0x%x"), Name, Cond.Name, static_cast<uint32>(Mask));
			for (int64 A : Int64Values())
			{
				Mem[0] = A;
				Mem[1] = A;
				if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A, A, Mem), EvalResult(Cond.Cond, Flags(A, Mask)) ? 1 : 0))
				{
					break;
				}
			}
		}
	}
}

// Set-on-TEST with an immediate mask: Emit(Masm, Cond, Ops, Mask, Dst).
template <typename CondList, typename EmitFn, typename FlagsFn>
void RunTestMask(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, bool bFilterSign32, EmitFn&& Emit, FlagsFn&& Flags)
{
	alignas(16) int64 Mem[2] = {0, 0};
	for (const FResultCondition& Cond : Conds)
	{
		for (int32 Mask : TestMasks())
		{
			if (bFilterSign32 && ConditionNeedsSignSafeMask(Cond.Cond) && !IsSignSafeMask32(Mask))
			{
				continue;
			}
			for (RegisterID Dst : {X86Registers::RAX, X86Registers::RBX})
			{
				FBranchOps Ops;
				Ops.MemPtr = Mem;
				FBranchFn Fn = CompileFramed<int64(int64, int64, int64*)>("RunTestMask", [&](FMasm& Masm) {
					EmitBranchSetup(Masm, Ops);
					if (Dst != Ops.Left && Dst != Ops.Right)
					{
						Masm.Move(Imm64(Garbage64), Dst);
					}
					Emit(Masm, Cond.Cond, Ops, Imm32(Mask), Dst);
					Masm.Move(Dst, ReturnReg);
				});
				const FString Form = FString::Printf(TEXT("%s %s mask 0x%x -> %s"), Name, Cond.Name, static_cast<uint32>(Mask), *RegName(Dst));
				for (int64 A : Int64Values())
				{
					Mem[0] = A;
					Mem[1] = A;
					if (!Check(Test, Form + FmtArgs(TEXT(""), A), Fn(A, A, Mem), EvalResult(Cond.Cond, Flags(A, Mask)) ? 1 : 0))
					{
						break;
					}
				}
			}
		}
	}
}

FFlags TestFlags32(int64 A, int64 Mask)
{
	return FlagsAfterLogic32(static_cast<uint32>(A) & static_cast<uint32>(Mask));
}

FFlags TestFlags64(int64 A, int64 Mask)
{
	return FlagsAfterLogic64(static_cast<uint64>(A) & static_cast<uint64>(Mask));
}

FFlags TestFlags16(int64 A, int64 Mask)
{
	return FlagsOfResult(static_cast<uint16>(A) & static_cast<uint16>(Mask), 16, false, false);
}

FFlags TestFlags8(int64 A, int64 Mask)
{
	return FlagsOfResult(static_cast<uint8>(A) & static_cast<uint8>(Mask), 8, false, false);
}

bool Rel32(ERelationalCondition Cond, int64 A, int64 B)
{
	return EvalRelational(Cond, A, B, 32);
}

bool Rel64(ERelationalCondition Cond, int64 A, int64 B)
{
	return EvalRelational(Cond, A, B, 64);
}

bool Rel16(ERelationalCondition Cond, int64 A, int64 B)
{
	return EvalRelational(Cond, A, B, 16);
}

bool Rel8(ERelationalCondition Cond, int64 A, int64 B)
{
	return EvalRelational(Cond, A, B, 8);
}

int64 NativeAddOne(int64 Value)
{
	return Value + 1;
}

int64 NativeTimesTen(int64 Value)
{
	return Value * 10;
}

uint64 Add32Result(int64 A, int64 B)
{
	return static_cast<uint64>(static_cast<uint32>(A) + static_cast<uint32>(B));
}

uint64 Sub32Result(int64 A, int64 B)
{
	return static_cast<uint64>(static_cast<uint32>(A) - static_cast<uint32>(B));
}

uint64 Mul32Result(int64 A, int64 B)
{
	return static_cast<uint64>(static_cast<uint32>(A) * static_cast<uint32>(B));
}

FFlags AddFlags32(int64 A, int64 B)
{
	return FlagsAfterAdd32(static_cast<uint32>(A), static_cast<uint32>(B));
}

FFlags SubFlags32(int64 A, int64 B)
{
	return FlagsAfterSub32(static_cast<uint32>(A), static_cast<uint32>(B));
}

FFlags MulFlags32(int64 A, int64 B)
{
	return FlagsAfterMul32(static_cast<int32>(A), static_cast<int32>(B));
}

FFlags AddFlags64(int64 A, int64 B)
{
	return FlagsAfterAdd64(static_cast<uint64>(A), static_cast<uint64>(B));
}

FFlags SubFlags64(int64 A, int64 B)
{
	return FlagsAfterSub64(static_cast<uint64>(A), static_cast<uint64>(B));
}

uint64 Add64Result(int64 A, int64 B)
{
	return static_cast<uint64>(A) + static_cast<uint64>(B);
}

uint64 Sub64Result(int64 A, int64 B)
{
	return static_cast<uint64>(A) - static_cast<uint64>(B);
}

// BranchMul tests the result for every condition except Overflow.
TArrayView<const FResultCondition> MulConditions()
{
	static const FResultCondition Values[] = {
		{FMasm::Overflow, TEXT("Overflow")},
		{FMasm::Signed, TEXT("Signed")},
		{FMasm::PositiveOrZero, TEXT("PositiveOrZero")},
		{FMasm::Zero, TEXT("Zero")},
		{FMasm::NonZero, TEXT("NonZero")}};
	return Values;
}

// Immediates for the arithmetic-branch immediate forms, applied as the right operand B via a per-immediate compile.
TArrayView<const int32> ArithImms()
{
	static const int32 Values[] = {0, 1, -1, 2, 0x7f, 0x80, 0x7fffffff, static_cast<int32>(0x80000000u), 0x12345678};
	return Values;
}

// Emit(Masm, Cond, Ops, Imm) -> FJump with result in Ops.Dst (or Mem[1] when bResultInMemory).
template <typename CondList, typename EmitFn, typename FlagsFn, typename ResultFn>
void RunBranchArithImm(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, bool bResultInMemory, int32 Bits, EmitFn&& Emit, FlagsFn&& Flags, ResultFn&& Result)
{
	alignas(16) int64 Mem[2] = {0, 0};
	const uint64 Mask = Bits == 64 ? ~0ull : ((1ull << Bits) - 1);
	for (const auto& Cond : Conds)
	{
		for (int32 Imm : ArithImms())
		{
			FBranchOps Ops;
			Ops.MemPtr = Mem;
			TCompiledFunction<int64(int64, int64, int64*, int64*)> Fn = CompileFramed<int64(int64, int64, int64*, int64*)>("RunBranchArithImm", [&](FMasm& Masm) {
				EmitBranchSetup(Masm, Ops, X86Registers::R10);
				EmitTakenFlag(Masm, Emit(Masm, Cond.Cond, Ops, Imm32(Imm)));
				Masm.Store64(Ops.Result, Addr(X86Registers::R10));
			});
			const FString Form = FString::Printf(TEXT("%s %s imm 0x%x"), Name, Cond.Name, static_cast<uint32>(Imm));
			for (int64 A : Int64Values())
			{
				Mem[0] = A;
				Mem[1] = A;
				int64 Out = 0;
				const int64 Taken = Fn(A, A, Mem, &Out);
				const FString What = Form + FmtArgs(TEXT(""), A);
				bool bOk = Check(Test, What, Taken, EvalResult(Cond.Cond, Flags(A, Imm)) ? 1 : 0);
				const uint64 Actual = bResultInMemory ? static_cast<uint64>(Mem[1]) : static_cast<uint64>(Out);
				const uint64 ExpectedResult = bResultInMemory ? (Result(A, Imm) & Mask) | (static_cast<uint64>(A) & ~Mask) : (Bits == 64 ? Result(A, Imm) : (Result(A, Imm) & Mask));
				bOk = Check(Test, What + TEXT(" result"), static_cast<int64>(Actual), static_cast<int64>(ExpectedResult)) && bOk;
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}
} // namespace

void FVerseVMMacroAssemblerBranchTestFixture::Define()
{
	Describe("Branch8 and Branch16", [this] {
		It("Branch8(Cond, FAddress, Imm) and Branch8(Cond, FBaseIndex, Imm) and Branch8(Cond, FAbsoluteAddress, Imm)", [this] {
			RunBranchImm(*this, TEXT("Branch8 addr"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch8(C, O.LeftAddr(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel8(C, A, I); });
			RunBranchImm(*this, TEXT("Branch8 indexed"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch8(C, O.LeftIndexed(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel8(C, A, I); });
			RunBranchImm(*this, TEXT("Branch8 absolute"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch8(C, O.LeftAbsolute(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel8(C, A, I); });
		});
		It("Branch16(Cond, FAddress, Imm) and Branch16(Cond, FBaseIndex, Imm) and Branch16(Cond, FAbsoluteAddress, Imm)", [this] {
			RunBranchImm(*this, TEXT("Branch16 addr"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch16(C, O.LeftAddr(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel16(C, A, I); });
			RunBranchImm(*this, TEXT("Branch16 indexed"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch16(C, O.LeftIndexed(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel16(C, A, I); });
			RunBranchImm(*this, TEXT("Branch16 absolute"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch16(C, O.LeftAbsolute(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel16(C, A, I); });
		});
		It("Branch32WithMemory16", [this] {
			TestFalse(TEXT("IsSignedCondition(Equal)"), FMasm::IsSignedCondition(FMasm::Equal));
			TestFalse(TEXT("IsSignedCondition(NotEqual)"), FMasm::IsSignedCondition(FMasm::NotEqual));
			RunBranch(*this, TEXT("Branch32WithMemory16"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch32WithMemory16(C, O.LeftAddr(), O.Right); }, [](ERelationalCondition C, int64 A, int64 B) {
				const bool bSigned = (C == FMasm::GreaterThan || C == FMasm::GreaterThanOrEqual || C == FMasm::LessThan || C == FMasm::LessThanOrEqual);
				const int64 Extended = bSigned ? static_cast<int64>(static_cast<int16>(A)) : static_cast<int64>(static_cast<uint16>(A));
				return Rel32(C, Extended, B);
			});
			// Verify Equal/NotEqual zero-extend the 16-bit memory operand (0x8000 == 0x00008000, != 0xffff8000).
			auto MakeEq = [](ERelationalCondition Cond) {
				return Compile<int64(const uint16*, int64)>("Branch32WithMemory16ZeroExt", [Cond](FMasm& M) {
					FMasm::FJump Taken = M.Branch32WithMemory16(Cond, Addr(Arg0), Arg1);
					M.Move(Imm32(0), ReturnReg);
					M.Ret();
					Taken.Link(&M);
					M.Move(Imm32(1), ReturnReg);
					M.Ret();
				});
			};
			const uint16 HighBit = 0x8000;
			auto FnEq = MakeEq(FMasm::Equal);
			auto FnNe = MakeEq(FMasm::NotEqual);
			TestEqual(TEXT("Branch32WithMemory16 Equal 0x8000 == 0x00008000"), FnEq(&HighBit, 0x00008000), int64(1));
			TestEqual(TEXT("Branch32WithMemory16 Equal 0x8000 != 0xffff8000"), FnEq(&HighBit, static_cast<int32>(0xffff8000u)), int64(0));
			TestEqual(TEXT("Branch32WithMemory16 NotEqual 0x8000 == 0x00008000"), FnNe(&HighBit, 0x00008000), int64(0));
			TestEqual(TEXT("Branch32WithMemory16 NotEqual 0x8000 != 0xffff8000"), FnNe(&HighBit, static_cast<int32>(0xffff8000u)), int64(1));
		});
	});

	Describe("Branch32", [this] {
		It("Branch32 register and memory forms", [this] {
			RunBranch(*this, TEXT("Branch32(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch32(C, O.Left, O.Right); }, Rel32);
			RunBranch(*this, TEXT("Branch32(Reg, FAddress)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch32(C, O.Left, O.RightAddr()); }, Rel32);
			RunBranch(*this, TEXT("Branch32(FAddress, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch32(C, O.LeftAddr(), O.Right); }, Rel32);
			RunBranch(*this, TEXT("Branch32(FAbsoluteAddress, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch32(C, O.LeftAbsolute(), O.Right); }, Rel32);
			RunBranch(*this, TEXT("Branch32(Reg, FAbsoluteAddress)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch32(C, O.Left, O.RightAbsolute()); }, Rel32);
		});
		It("Branch32 immediate forms", [this] {
			RunBranchImm(*this, TEXT("Branch32(Reg, Imm)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch32(C, O.Left, Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, A, I); });
			RunBranchImm(*this, TEXT("Branch32(Imm, Reg)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch32(C, Imm32(I), O.Right); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, I, A); });
			RunBranchImm(*this, TEXT("Branch32(FAddress, Imm)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch32(C, O.LeftAddr(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, A, I); });
			RunBranchImm(*this, TEXT("Branch32(FBaseIndex, Imm)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch32(C, O.LeftIndexed(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, A, I); });
		});
		It("Branch32 backwards label forms", [this] {
			RunBranchLabel(*this, TEXT("Branch32(Reg, Reg, Label)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, FMasm::FLabel L) { M.Branch32(C, O.Left, O.Right, L); }, Rel32);
			RunBranchLabel(*this, TEXT("Branch32(Reg, FAddress, Label)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, FMasm::FLabel L) { M.Branch32(C, O.Left, O.RightAddr(), L); }, Rel32);
			for (int32 Imm : {0, 1, -1, 0x7fffffff})
			{
				RunBranchLabel(*this, *FString::Printf(TEXT("Branch32(Reg, Imm %d, Label)"), Imm), RelationalConditions(), [Imm](FMasm& M, ERelationalCondition C, const FBranchOps& O, FMasm::FLabel L) { M.Branch32(C, O.Left, Imm32(Imm), L); }, [Imm](ERelationalCondition C, int64 A, int64) { return Rel32(C, A, Imm); });
			}
		});
	});

	Describe("Branch64 and BranchPtr", [this] {
		It("Branch64 register and memory forms", [this] {
			RunBranch(*this, TEXT("Branch64(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch64(C, O.Left, O.Right); }, Rel64);
			RunBranch(*this, TEXT("Branch64(Reg, FAddress)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch64(C, O.Left, O.RightAddr()); }, Rel64);
			RunBranch(*this, TEXT("Branch64(FAbsoluteAddress, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch64(C, O.LeftAbsolute(), O.Right); }, Rel64);
			RunBranch(*this, TEXT("Branch64(FAddress, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch64(C, O.LeftAddr(), O.Right); }, Rel64);
			RunBranch(*this, TEXT("Branch64(FBaseIndex, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch64(C, O.LeftIndexed(), O.Right); }, Rel64);
			RunBranch(*this, TEXT("Branch64(FAddress, FAddress)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.Branch64(C, O.LeftAddr(), O.RightAddr()); }, Rel64);
		});
		It("Branch64 immediate forms", [this] {
			RunBranchImm(*this, TEXT("Branch64(Reg, Imm32)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch64(C, O.Left, Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel64(C, A, I); });
			RunBranchImm(*this, TEXT("Branch64(Reg, Imm64)"), RelationalConditions(), Imm64Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int64 I) { return M.Branch64(C, O.Left, Imm64(I)); }, [](ERelationalCondition C, int64 A, int64 I) { return Rel64(C, A, I); });
			RunBranchImm(*this, TEXT("Branch64(FAddress, Imm32)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I) { return M.Branch64(C, O.LeftAddr(), Imm32(I)); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel64(C, A, I); });
			RunBranchImm(*this, TEXT("Branch64(FAddress, Imm64)"), RelationalConditions(), Imm64Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int64 I) { return M.Branch64(C, O.LeftAddr(), Imm64(I)); }, [](ERelationalCondition C, int64 A, int64 I) { return Rel64(C, A, I); });
		});
		It("BranchPtr forms", [this] {
			RunBranch(*this, TEXT("BranchPtr(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.BranchPtr(C, O.Left, O.Right); }, Rel64);
			RunBranch(*this, TEXT("BranchPtr(Reg, FAddress)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.BranchPtr(C, O.Left, O.RightAddr()); }, Rel64);
			RunBranch(*this, TEXT("BranchPtr(FAddress, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.BranchPtr(C, O.LeftAddr(), O.Right); }, Rel64);
			RunBranch(*this, TEXT("BranchPtr(FAbsoluteAddress, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.BranchPtr(C, O.LeftAbsolute(), O.Right); }, Rel64);
			RunBranch(*this, TEXT("BranchPtr(FBaseIndex, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.BranchPtr(C, O.LeftIndexed(), O.Right); }, Rel64);
			RunBranch(*this, TEXT("BranchPtr(FAddress, FAddress)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O) { return M.BranchPtr(C, O.LeftAddr(), O.RightAddr()); }, Rel64);
			RunBranchImm(*this, TEXT("BranchPtr(Reg, ImmPtr)"), RelationalConditions(), Imm64Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int64 I) { return M.BranchPtr(C, O.Left, ImmPtr(reinterpret_cast<const void*>(I))); }, [](ERelationalCondition C, int64 A, int64 I) { return Rel64(C, A, I); });
			RunBranchImm(*this, TEXT("BranchPtr(FAddress, ImmPtr)"), RelationalConditions(), Imm64Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int64 I) { return M.BranchPtr(C, O.LeftAddr(), ImmPtr(reinterpret_cast<const void*>(I))); }, [](ERelationalCondition C, int64 A, int64 I) { return Rel64(C, A, I); });
			RunBranchImm(*this, TEXT("BranchPtr(FBaseIndex, ImmPtr)"), RelationalConditions(), Imm64Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int64 I) { return M.BranchPtr(C, O.LeftIndexed(), ImmPtr(reinterpret_cast<const void*>(I))); }, [](ERelationalCondition C, int64 A, int64 I) { return Rel64(C, A, I); });
			for (int64 Imm : {int64(0), int64(-1), int64(0x7fffffff), int64(0x123456789abcdef0ll)})
			{
				RunBranchLabel(*this, *FString::Printf(TEXT("BranchPtr(Reg, ImmPtr 0x%llx, Label)"), static_cast<uint64>(Imm)), RelationalConditions(), [Imm](FMasm& M, ERelationalCondition C, const FBranchOps& O, FMasm::FLabel L) { M.BranchPtr(C, O.Left, ImmPtr(reinterpret_cast<const void*>(Imm)), L); }, [Imm](ERelationalCondition C, int64 A, int64) { return Rel64(C, A, Imm); });
			}
		});
	});

	Describe("BranchTest", [this] {
		It("BranchTest8 forms", [this] {
			RunBranchTestMask(*this, TEXT("BranchTest8(FAddress)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest8(C, O.LeftAddr(), Mask); }, TestFlags8);
			RunBranchTestMask(*this, TEXT("BranchTest8(FBaseIndex)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest8(C, O.LeftIndexed(), Mask); }, TestFlags8);
			RunBranchTestMask(*this, TEXT("BranchTest8(FAbsoluteAddress)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest8(C, O.LeftAbsolute(), Mask); }, TestFlags8);
			// FExtendedAddress is an absolute offset plus a register: Offset = &Mem[0] - 1 with the register holding 1.
			RunBranchTestMask(*this, TEXT("BranchTest8(FExtendedAddress)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest8(C, FMasm::FExtendedAddress(O.One, reinterpret_cast<intptr_t>(O.MemPtr) - 1), Mask); }, TestFlags8);
		});
		It("BranchTest16 forms", [this] {
			RunBranchTestMask(*this, TEXT("BranchTest16(FAddress)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest16(C, O.LeftAddr(), Mask); }, TestFlags16);
			RunBranchTestMask(*this, TEXT("BranchTest16(FBaseIndex)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest16(C, O.LeftIndexed(), Mask); }, TestFlags16);
			RunBranchTestMask(*this, TEXT("BranchTest16(FAbsoluteAddress)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest16(C, O.LeftAbsolute(), Mask); }, TestFlags16);
			RunBranchTestMask(*this, TEXT("BranchTest16(FExtendedAddress)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest16(C, FMasm::FExtendedAddress(O.One, reinterpret_cast<intptr_t>(O.MemPtr) - 2), Mask); }, TestFlags16);
		});
		It("BranchTest32 forms", [this] {
			RunBranch(*this, TEXT("BranchTest32(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTest32(C, O.Left, O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags32(A, B)); });
			RunBranchTestMask(*this, TEXT("BranchTest32(Reg, Mask)"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest32(C, O.Left, Mask); }, TestFlags32);
			RunBranchTestMask(*this, TEXT("BranchTest32(FAddress, Mask)"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest32(C, O.LeftAddr(), Mask); }, TestFlags32);
			RunBranchTestMask(*this, TEXT("BranchTest32(FBaseIndex, Mask)"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest32(C, O.LeftIndexed(), Mask); }, TestFlags32);
			RunBranchTestMask(*this, TEXT("BranchTest32(FAbsoluteAddress, Mask)"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest32(C, O.LeftAbsolute(), Mask); }, TestFlags32);
			// Default mask of -1 tests the whole register.
			RunBranch(*this, TEXT("BranchTest32(Reg) default mask"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTest32(C, O.Left); }, [](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags32(A, -1)); });
		});
		It("BranchTest64 and BranchTestPtr forms", [this] {
			RunBranch(*this, TEXT("BranchTest64(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTest64(C, O.Left, O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunBranch(*this, TEXT("BranchTest64(FAddress, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTest64(C, O.LeftAddr(), O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunBranchTestMask(*this, TEXT("BranchTest64(Reg, Imm32)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest64(C, O.Left, Mask); }, TestFlags64);
			RunBranchTestMask(*this, TEXT("BranchTest64(FAddress, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest64(C, O.LeftAddr(), Mask); }, TestFlags64);
			RunBranchTestMask(*this, TEXT("BranchTest64(FBaseIndex, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest64(C, O.LeftIndexed(), Mask); }, TestFlags64);
			RunBranchTestMask(*this, TEXT("BranchTest64(FAbsoluteAddress, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTest64(C, O.LeftAbsolute(), Mask); }, TestFlags64);
			RunBranchImm(*this, TEXT("BranchTest64(Reg, Imm64)"), TestResultConditions(), Imm64Values(), [](FMasm& M, EResultCondition C, const FBranchOps& O, int64 I) { return M.BranchTest64(C, O.Left, Imm64(I)); }, [](EResultCondition C, int64 A, int64 I) { return EvalResult(C, TestFlags64(A, I)); });
			RunBranch(*this, TEXT("BranchTestPtr(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTestPtr(C, O.Left, O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunBranch(*this, TEXT("BranchTestPtr(FAddress, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTestPtr(C, O.LeftAddr(), O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunBranchTestMask(*this, TEXT("BranchTestPtr(Reg, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTestPtr(C, O.Left, Mask); }, TestFlags64);
			RunBranchTestMask(*this, TEXT("BranchTestPtr(FAddress, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTestPtr(C, O.LeftAddr(), Mask); }, TestFlags64);
			RunBranchTestMask(*this, TEXT("BranchTestPtr(FBaseIndex, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTestPtr(C, O.LeftIndexed(), Mask); }, TestFlags64);
			RunBranchTestMask(*this, TEXT("BranchTestPtr(FAbsoluteAddress, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) { return M.BranchTestPtr(C, O.LeftAbsolute(), Mask); }, TestFlags64);
			RunBranchLabel(*this, TEXT("BranchTestPtr(Reg, Label)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FLabel L) { M.BranchTestPtr(C, O.Left, L); }, [](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags64(A, -1)); });
		});
		It("BranchTestBit32 and BranchTestBit64", [this] {
			RunBranchImm(*this, TEXT("BranchTestBit32(Reg, Imm)"), ZeroResultConditions(), BitIndices(), [](FMasm& M, EResultCondition C, const FBranchOps& O, int32 Bit) { return M.BranchTestBit32(C, O.Left, Imm32(Bit)); }, [](EResultCondition C, int64 A, int32 Bit) { return EvalResult(C, FlagsAfterLogic32(static_cast<uint32>(A) & (1u << (Bit % 32)))); });
			RunBranchImm(*this, TEXT("BranchTestBit32(FAddress, Imm)"), ZeroResultConditions(), BitIndices(), [](FMasm& M, EResultCondition C, const FBranchOps& O, int32 Bit) { return M.BranchTestBit32(C, O.LeftAddr(), Imm32(Bit)); }, [](EResultCondition C, int64 A, int32 Bit) { return EvalResult(C, FlagsAfterLogic32(static_cast<uint32>(A) & (1u << (Bit % 32)))); });
			RunBranch(*this, TEXT("BranchTestBit32(Reg, Reg)"), ZeroResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTestBit32(C, O.Left, O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, FlagsAfterLogic32(static_cast<uint32>(A) & (1u << (B & 31)))); });
			RunBranchImm(*this, TEXT("BranchTestBit64(Reg, Imm)"), ZeroResultConditions(), BitIndices(), [](FMasm& M, EResultCondition C, const FBranchOps& O, int32 Bit) { return M.BranchTestBit64(C, O.Left, Imm32(Bit)); }, [](EResultCondition C, int64 A, int32 Bit) { return EvalResult(C, FlagsAfterLogic64(static_cast<uint64>(A) & (1ull << (Bit % 64)))); });
			RunBranchImm(*this, TEXT("BranchTestBit64(FAddress, Imm)"), ZeroResultConditions(), BitIndices(), [](FMasm& M, EResultCondition C, const FBranchOps& O, int32 Bit) { return M.BranchTestBit64(C, O.LeftAddr(), Imm32(Bit)); }, [](EResultCondition C, int64 A, int32 Bit) { return EvalResult(C, FlagsAfterLogic64(static_cast<uint64>(A) & (1ull << (Bit % 64)))); });
			RunBranch(*this, TEXT("BranchTestBit64(Reg, Reg)"), ZeroResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchTestBit64(C, O.Left, O.Right); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, FlagsAfterLogic64(static_cast<uint64>(A) & (1ull << (B & 63)))); });
		});
		It("Branch(EResultCondition) on existing flags and Test32(Reg, Mask) flags only", [this] {
			RunBranchTestMask(*this, TEXT("Test32 then Branch"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask) {
				M.Test32(C, O.Left, Mask);
				return M.Branch(C); }, TestFlags32);
			RunBranch(*this, TEXT("Sub32 then Branch"), ResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O) {
				M.Sub32(O.Right, O.Left);
				return M.Branch(C); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, SubFlags32(A, B)); });
		});
	});

	Describe("Arithmetic branches", [this] {
		It("BranchAdd32 forms", [this] {
			RunBranchArith(*this, TEXT("BranchAdd32(Src, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchAdd32(C, O.Right, O.Dst); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(Src1, Src2, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd32(C, O.Left, O.Right, O.Dst); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(Src1, Src2, Dst==Src1)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Left; return M.BranchAdd32(C, O.Left, O.Right, O.Left); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(FAddress, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Right, O.Dst); return M.BranchAdd32(C, O.LeftAddr(), O.Dst); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(FAddress, Op2, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd32(C, O.LeftAddr(), O.Right, O.Dst); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(FAddress, Op2, Dst==Op2)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Right; return M.BranchAdd32(C, O.LeftAddr(), O.Right, O.Right); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(FAddress, Op2, Dst==Base)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Mem; return M.BranchAdd32(C, O.LeftAddr(), O.Right, O.Mem); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(Op1, FAddress, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd32(C, O.Left, O.RightAddr(), O.Dst); }, AddFlags32, Add32Result);
			RunBranchArith(*this, TEXT("BranchAdd32(Src, FAddress Dst)"), ResultConditions(), true, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd32(C, O.Left, O.RightAddr()); }, AddFlags32, Add32Result);
			RunBranchArithImm(*this, TEXT("BranchAdd32(Imm, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { M.Move(O.Left, O.Dst); return M.BranchAdd32(C, I, O.Dst); }, AddFlags32, Add32Result);
			RunBranchArithImm(*this, TEXT("BranchAdd32(Src, Imm, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchAdd32(C, O.Left, I, O.Dst); }, AddFlags32, Add32Result);
			RunBranchArithImm(*this, TEXT("BranchAdd32(Imm, FAddress)"), ResultConditions(), true, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchAdd32(C, I, O.RightAddr()); }, AddFlags32, Add32Result);
			RunBranchArithImm(*this, TEXT("BranchAdd32(Imm, FAbsoluteAddress)"), ResultConditions(), true, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchAdd32(C, I, O.RightAbsolute()); }, AddFlags32, Add32Result);
		});
		It("BranchSub32 forms", [this] {
			RunBranchArith(*this, TEXT("BranchSub32(Src, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchSub32(C, O.Right, O.Dst); }, SubFlags32, Sub32Result);
			RunBranchArith(*this, TEXT("BranchSub32(Src1, Src2, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchSub32(C, O.Left, O.Right, O.Dst); }, SubFlags32, Sub32Result);
			RunBranchArith(*this, TEXT("BranchSub32(Src1, Src2, Dst==Src1)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Left; return M.BranchSub32(C, O.Left, O.Right, O.Left); }, SubFlags32, Sub32Result);
			RunBranchArith(*this, TEXT("BranchSub32(FAddress, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchSub32(C, O.RightAddr(), O.Dst); }, SubFlags32, Sub32Result);
			RunBranchArith(*this, TEXT("BranchSub32(Src, FAddress Dst)"), ResultConditions(), true, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchSub32(C, O.Left, O.RightAddr()); }, [](int64 A, int64 B) { return SubFlags32(B, A); }, [](int64 A, int64 B) { return Sub32Result(B, A); });
			RunBranchArithImm(*this, TEXT("BranchSub32(Imm, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { M.Move(O.Left, O.Dst); return M.BranchSub32(C, I, O.Dst); }, SubFlags32, Sub32Result);
			RunBranchArithImm(*this, TEXT("BranchSub32(Src, Imm, Dst)"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchSub32(C, O.Left, I, O.Dst); }, SubFlags32, Sub32Result);
			RunBranchArithImm(*this, TEXT("BranchSub32(Imm, FAddress)"), ResultConditions(), true, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchSub32(C, I, O.RightAddr()); }, SubFlags32, Sub32Result);
		});
		It("BranchMul32 forms", [this] {
			RunBranchArith(*this, TEXT("BranchMul32(Src, Dst)"), MulConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchMul32(C, O.Right, O.Dst); }, MulFlags32, Mul32Result);
			RunBranchArith(*this, TEXT("BranchMul32(FAddress, Dst)"), MulConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchMul32(C, O.RightAddr(), O.Dst); }, MulFlags32, Mul32Result);
			RunBranchArith(*this, TEXT("BranchMul32(Src1, Src2, Dst)"), MulConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchMul32(C, O.Left, O.Right, O.Dst); }, MulFlags32, Mul32Result);
			RunBranchArith(*this, TEXT("BranchMul32(Src1, Src2, Dst==Src1)"), MulConditions(), false, 32, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Left; return M.BranchMul32(C, O.Left, O.Right, O.Left); }, MulFlags32, Mul32Result);
			RunBranchArithImm(*this, TEXT("BranchMul32(Src, Imm, Dst)"), MulConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchMul32(C, O.Left, I, O.Dst); }, MulFlags32, Mul32Result);
		});
		It("BranchNeg32 and BranchOr32", [this] {
			RunBranchArith(*this, TEXT("BranchNeg32"), ResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchNeg32(C, O.Dst); }, [](int64 A, int64) { return FlagsAfterNeg32(static_cast<uint32>(A)); }, [](int64 A, int64) { return static_cast<uint64>(0u - static_cast<uint32>(A)); });
			RunBranchArith(*this, TEXT("BranchOr32"), TestResultConditions(), false, 32, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchOr32(C, O.Right, O.Dst); }, [](int64 A, int64 B) { return FlagsAfterLogic32(static_cast<uint32>(A | B)); }, [](int64 A, int64 B) { return static_cast<uint64>(static_cast<uint32>(A | B)); });
		});
		It("BranchAdd64 and BranchAddPtr forms", [this] {
			RunBranchArith(*this, TEXT("BranchAdd64(Src, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchAdd64(C, O.Right, O.Dst); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(Src1, Src2, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd64(C, O.Left, O.Right, O.Dst); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(Src1, Src2, Dst==Src1)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Left; return M.BranchAdd64(C, O.Left, O.Right, O.Left); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(FAddress, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Right, O.Dst); return M.BranchAdd64(C, O.LeftAddr(), O.Dst); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(FAddress, Op2, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd64(C, O.LeftAddr(), O.Right, O.Dst); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(FAddress, Op2, Dst==Op2)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Right; return M.BranchAdd64(C, O.LeftAddr(), O.Right, O.Right); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(FAddress, Op2, Dst==Base)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Mem; return M.BranchAdd64(C, O.LeftAddr(), O.Right, O.Mem); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAdd64(Op1, FAddress, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchAdd64(C, O.Left, O.RightAddr(), O.Dst); }, AddFlags64, Add64Result);
			RunBranchArithImm(*this, TEXT("BranchAdd64(Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { M.Move(O.Left, O.Dst); return M.BranchAdd64(C, I, O.Dst); }, AddFlags64, Add64Result);
			RunBranchArithImm(*this, TEXT("BranchAdd64(Src, Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchAdd64(C, O.Left, I, O.Dst); }, AddFlags64, Add64Result);
			RunBranchArithImm(*this, TEXT("BranchAdd64(Src, Imm, Dst==Src)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, FBranchOps& O, FMasm::FTrustedImm32 I) { O.Result = O.Left; return M.BranchAdd64(C, O.Left, I, O.Left); }, AddFlags64, Add64Result);
			RunBranchArith(*this, TEXT("BranchAddPtr(Src, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchAddPtr(C, O.Right, O.Dst); }, AddFlags64, Add64Result);
			RunBranchArithImm(*this, TEXT("BranchAddPtr(Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { M.Move(O.Left, O.Dst); return M.BranchAddPtr(C, I, O.Dst); }, AddFlags64, Add64Result);
		});
		It("BranchSub64 and BranchSubPtr forms", [this] {
			RunBranchArith(*this, TEXT("BranchSub64(Src, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchSub64(C, O.Right, O.Dst); }, SubFlags64, Sub64Result);
			RunBranchArith(*this, TEXT("BranchSub64(Op1, Op2, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchSub64(C, O.Left, O.Right, O.Dst); }, SubFlags64, Sub64Result);
			RunBranchArith(*this, TEXT("BranchSub64(Op1, Op2, Dst==Op1)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Left; return M.BranchSub64(C, O.Left, O.Right, O.Left); }, SubFlags64, Sub64Result);
			RunBranchArithImm(*this, TEXT("BranchSub64(Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { M.Move(O.Left, O.Dst); return M.BranchSub64(C, I, O.Dst); }, SubFlags64, Sub64Result);
			RunBranchArithImm(*this, TEXT("BranchSub64(Src, Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchSub64(C, O.Left, I, O.Dst); }, SubFlags64, Sub64Result);
			RunBranchArith(*this, TEXT("BranchSubPtr(Src, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchSubPtr(C, O.Right, O.Dst); }, SubFlags64, Sub64Result);
			RunBranchArithImm(*this, TEXT("BranchSubPtr(Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { M.Move(O.Left, O.Dst); return M.BranchSubPtr(C, I, O.Dst); }, SubFlags64, Sub64Result);
			RunBranchArithImm(*this, TEXT("BranchSubPtr(Src, Imm, Dst)"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 I) { return M.BranchSubPtr(C, O.Left, I, O.Dst); }, SubFlags64, Sub64Result);
		});
		It("FBaseIndex::WithOffset and WithSwappedRegister preserve fields", [this] {
			FMasm::FBaseIndex BI(X86Registers::RAX, X86Registers::RCX, FMasm::TimesEight, 16);
			FMasm::FBaseIndex Shifted = BI.WithOffset(24);
			TestEqual(TEXT("WithOffset Base"), Shifted.Base, X86Registers::RAX);
			TestEqual(TEXT("WithOffset Index"), Shifted.Index, X86Registers::RCX);
			TestEqual(TEXT("WithOffset Scale"), Shifted.Scale, FMasm::TimesEight);
			TestEqual(TEXT("WithOffset Offset"), Shifted.Offset, 40);
			TestEqual(TEXT("WithOffset Extend"), Shifted.Extend, FMasm::EExtend::None);

			FMasm::FBaseIndex Swapped = BI.WithSwappedRegister(X86Registers::RAX, X86Registers::RDX);
			TestEqual(TEXT("WithSwappedRegister Base"), Swapped.Base, X86Registers::RDX);
			TestEqual(TEXT("WithSwappedRegister Index"), Swapped.Index, X86Registers::RCX);
			TestEqual(TEXT("WithSwappedRegister Scale"), Swapped.Scale, FMasm::TimesEight);
			TestEqual(TEXT("WithSwappedRegister Offset"), Swapped.Offset, 16);
			TestEqual(TEXT("WithSwappedRegister Extend"), Swapped.Extend, FMasm::EExtend::None);
		});
		It("BranchMul64 and BranchNeg64", [this] {
			auto Flags = [](int64 A, int64 B) { return FlagsAfterMul64(A, B); };
			auto Result = [](int64 A, int64 B) { return static_cast<uint64>(A) * static_cast<uint64>(B); };
			RunBranchArith(*this, TEXT("BranchMul64(Src, Dst)"), MulConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchMul64(C, O.Right, O.Dst); }, Flags, Result);
			RunBranchArith(*this, TEXT("BranchMul64(Src1, Src2, Dst)"), MulConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { return M.BranchMul64(C, O.Left, O.Right, O.Dst); }, Flags, Result);
			RunBranchArith(*this, TEXT("BranchMul64(Src1, Src2, Dst==Src1)"), MulConditions(), false, 64, [](FMasm& M, EResultCondition C, FBranchOps& O) { O.Result = O.Left; return M.BranchMul64(C, O.Left, O.Right, O.Left); }, Flags, Result);
			RunBranchArith(*this, TEXT("BranchNeg64"), ResultConditions(), false, 64, [](FMasm& M, EResultCondition C, const FBranchOps& O) { M.Move(O.Left, O.Dst); return M.BranchNeg64(C, O.Dst); }, [](int64 A, int64) { return FlagsAfterNeg64(static_cast<uint64>(A)); }, [](int64 A, int64) { return 0ull - static_cast<uint64>(A); });
		});
	});

	Describe("Compare and Test", [this] {
		It("Compare8 and Compare32 and Compare64 and ComparePtr", [this] {
			RunCompareImm(*this, TEXT("Compare8(FAddress, Imm)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID D) { M.Compare8(C, O.LeftAddr(), Imm32(I), D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel8(C, A, I); });
			RunCompare(*this, TEXT("Compare32(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID D) { M.Compare32(C, O.Left, O.Right, D); }, Rel32);
			RunCompareImm(*this, TEXT("Compare32(Reg, Imm)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID D) { M.Compare32(C, O.Left, Imm32(I), D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, A, I); });
			RunCompareImm(*this, TEXT("Compare32(Imm, Reg)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID D) { M.Compare32(C, Imm32(I), O.Right, D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, I, A); });
			RunCompare(*this, TEXT("Compare64(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID D) { M.Compare64(C, O.Left, O.Right, D); }, Rel64);
			RunCompareImm(*this, TEXT("Compare64(Reg, Imm32)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID D) { M.Compare64(C, O.Left, Imm32(I), D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel64(C, A, I); });
			RunCompareImm(*this, TEXT("Compare64(Reg, Imm64)"), RelationalConditions(), Imm64Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int64 I, RegisterID D) { M.Compare64(C, O.Left, Imm64(I), D); }, [](ERelationalCondition C, int64 A, int64 I) { return Rel64(C, A, I); });
			RunCompare(*this, TEXT("ComparePtr(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID D) { M.ComparePtr(C, O.Left, O.Right, D); }, Rel64);
			RunCompareImm(*this, TEXT("ComparePtr(Reg, Imm32)"), RelationalConditions(), Imm32Values(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID D) { M.ComparePtr(C, O.Left, Imm32(I), D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel64(C, A, I); });
		});
		It("Test8 and Test32 and Test64 and TestPtr", [this] {
			RunTestMask(*this, TEXT("Test8(FAddress, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask, RegisterID D) { M.Test8(C, O.LeftAddr(), Mask, D); }, TestFlags8);
			RunTestMask(*this, TEXT("Test32(FAddress, Mask)"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask, RegisterID D) { M.Test32(C, O.LeftAddr(), Mask, D); }, TestFlags32);
			RunTestMask(*this, TEXT("Test32(Reg, Mask)"), TestResultConditions(), true, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask, RegisterID D) { M.Test32(C, O.Left, Mask, D); }, TestFlags32);
			RunCompare(*this, TEXT("Test32(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID D) { M.Test32(C, O.Left, O.Right, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags32(A, B)); });
			RunTestMask(*this, TEXT("Test64(Reg, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask, RegisterID D) { M.Test64(C, O.Left, Mask, D); }, TestFlags64);
			RunCompare(*this, TEXT("Test64(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID D) { M.Test64(C, O.Left, O.Right, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunTestMask(*this, TEXT("TestPtr(Reg, Mask)"), TestResultConditions(), false, [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 Mask, RegisterID D) { M.TestPtr(C, O.Left, Mask, D); }, TestFlags64);
			RunCompare(*this, TEXT("TestPtr(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID D) { M.TestPtr(C, O.Left, O.Right, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
		});
	});

	Describe("Conditional moves", [this] {
		It("MoveConditionally32 forms", [this] {
			RunCMovSrcDst(*this, TEXT("MoveConditionally32(Src, Dst)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionally32(C, O.Left, O.Right, S, D); }, Rel32);
			RunCMov(*this, TEXT("MoveConditionally32(Then, Else, Dst)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionally32(C, O.Left, O.Right, T, E, D); }, Rel32);
			RunCMovImm(*this, TEXT("MoveConditionally32(Reg, Imm, Then, Else, Dst)"), RelationalConditions(), Imm32Values(), TOptional<int32>(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionally32(C, O.Left, Imm32(I), T, E, D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, A, I); });
			for (int32 ThenImm : {0, 1, -1, 0x12345678})
			{
				RunCMovImm(*this, TEXT("MoveConditionally32(Reg, Imm, ThenImm, Else, Dst)"), RelationalConditions(), Imm32Values(), TOptional<int32>(ThenImm), [ThenImm](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID, RegisterID E, RegisterID D) { M.MoveConditionally32(C, O.Left, Imm32(I), Imm32(ThenImm), E, D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel32(C, A, I); });
			}
		});
		It("MoveConditionallyTest32 forms", [this] {
			RunCMovSrcDst(*this, TEXT("MoveConditionallyTest32(Reg, Mask Reg, Src, Dst)"), ResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionallyTest32(C, O.Left, O.Right, S, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags32(A, B)); });
			RunCMov(*this, TEXT("MoveConditionallyTest32(Reg, Mask Reg, Then, Else, Dst)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionallyTest32(C, O.Left, O.Right, T, E, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags32(A, B)); });
			RunCMovThenImm(*this, TEXT("MoveConditionallyTest32(Reg, Mask Reg, ThenImm, Else, Dst)"), TestResultConditions(), ThenImms(), [](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 T, RegisterID E, RegisterID D) { M.MoveConditionallyTest32(C, O.Left, O.Right, T, E, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags32(A, B)); });
			TArray<TPair<FResultCondition, int32>> Pairs = TestPairs32(TestResultConditions());
			for (const TPair<FResultCondition, int32>& Pair : Pairs)
			{
				const TArray<FResultCondition> One = {Pair.Key};
				const int32 Mask = Pair.Value;
				RunCMovSrcDst(*this, *FString::Printf(TEXT("MoveConditionallyTest32(Reg, Mask 0x%x, Src, Dst)"), static_cast<uint32>(Mask)), One, [Mask](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionallyTest32(C, O.Left, Imm32(Mask), S, D); }, [Mask](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags32(A, Mask)); });
				RunCMov(*this, *FString::Printf(TEXT("MoveConditionallyTest32(Reg, Mask 0x%x, Then, Else, Dst)"), static_cast<uint32>(Mask)), One, [Mask](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionallyTest32(C, O.Left, Imm32(Mask), T, E, D); }, [Mask](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags32(A, Mask)); });
				RunCMovThenImm(*this, *FString::Printf(TEXT("MoveConditionallyTest32(Reg, Mask 0x%x, ThenImm, Else, Dst)"), static_cast<uint32>(Mask)), One, ThenImms(), [Mask](FMasm& M, EResultCondition C, const FBranchOps& O, FMasm::FTrustedImm32 T, RegisterID E, RegisterID D) { M.MoveConditionallyTest32(C, O.Left, Imm32(Mask), T, E, D); }, [Mask](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags32(A, Mask)); });
			}
		});
		It("MoveConditionally64 and MoveConditionallyTest64 and MoveConditionallyTestPtr forms", [this] {
			RunCMovSrcDst(*this, TEXT("MoveConditionally64(Src, Dst)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionally64(C, O.Left, O.Right, S, D); }, Rel64);
			RunCMov(*this, TEXT("MoveConditionally64(Then, Else, Dst)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionally64(C, O.Left, O.Right, T, E, D); }, Rel64);
			RunCMovImm(*this, TEXT("MoveConditionally64(Reg, Imm, Then, Else, Dst)"), RelationalConditions(), Imm32Values(), TOptional<int32>(), [](FMasm& M, ERelationalCondition C, const FBranchOps& O, int32 I, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionally64(C, O.Left, Imm32(I), T, E, D); }, [](ERelationalCondition C, int64 A, int32 I) { return Rel64(C, A, I); });
			RunCMovSrcDst(*this, TEXT("MoveConditionallyTest64(Reg, Mask Reg, Src, Dst)"), ResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionallyTest64(C, O.Left, O.Right, S, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunCMov(*this, TEXT("MoveConditionallyTest64(Reg, Mask Reg, Then, Else, Dst)"), TestResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionallyTest64(C, O.Left, O.Right, T, E, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			RunCMovSrcDst(*this, TEXT("MoveConditionallyTestPtr(Reg, Mask Reg, Src, Dst)"), ResultConditions(), [](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionallyTestPtr(C, O.Left, O.Right, S, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, TestFlags64(A, B)); });
			for (int32 Mask : TestMasks())
			{
				RunCMovSrcDst(*this, *FString::Printf(TEXT("MoveConditionallyTest64(Reg, Mask 0x%x, Src, Dst)"), static_cast<uint32>(Mask)), ResultConditions(), [Mask](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID S, RegisterID D) { M.MoveConditionallyTest64(C, O.Left, Imm32(Mask), S, D); }, [Mask](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags64(A, Mask)); });
				RunCMov(*this, *FString::Printf(TEXT("MoveConditionallyTest64(Reg, Mask 0x%x, Then, Else, Dst)"), static_cast<uint32>(Mask)), TestResultConditions(), [Mask](FMasm& M, EResultCondition C, const FBranchOps& O, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionallyTest64(C, O.Left, Imm32(Mask), T, E, D); }, [Mask](EResultCondition C, int64 A, int64) { return EvalResult(C, TestFlags64(A, Mask)); });
			}
		});
	});

	Describe("Jumps, labels and jump lists", [this] {
		It("Jump and JumpTo and FJumpList link forwards and backwards", [this] {
			TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("JumpList", [](FMasm& Masm) {
				// Count down Arg0 to zero through a loop built from a jump list, returning the number of iterations.
				Masm.Move(Imm32(0), ReturnReg);
				FMasm::FJumpList ToExit;
				FMasm::FLabel Head = Masm.Label();
				ToExit.Append(Masm.Branch64(FMasm::LessThanOrEqual, Arg0, Imm32(0)));
				ToExit.Append(Masm.Branch64(FMasm::Equal, ReturnReg, Imm32(1000)));
				Masm.Add64(Imm32(1), ReturnReg);
				Masm.Sub64(Imm32(1), Arg0);
				FMasm::FJumpList Odd(Masm.BranchTest64(FMasm::NonZero, Arg0, Imm32(1)));
				Masm.JumpTo(Head);
				Odd.LinkTo(Head, &Masm);
				FMasm::FJumpList Empty;
				ToExit.Append(Empty);
				ToExit.Append(FMasm::FJump());
				ToExit.Link(Masm);
			});
			ExpectEq(*this, TEXT("count 0"), Fn(0), 0);
			ExpectEq(*this, TEXT("count 7"), Fn(7), 7);
			ExpectEq(*this, TEXT("count capped"), Fn(5000), 1000);

			FMasm Masm;
			FMasm::FJumpList List;
			TestTrue("empty list", List.IsEmpty());
			FMasm::FJump J1 = Masm.Jump();
			FMasm::FJump J2 = Masm.Jump();
			List.Append(J1);
			List.Append(J2);
			TestEqual("two jumps", List.Jumps().Num(), 2);
			List.Shrink(1);
			TestEqual("shrunk", List.Jumps().Num(), 1);
			FMasm::FJumpList Other(J2);
			List.Append(Other);
			TestEqual("appended list", List.Jumps().Num(), 2);
			TestTrue("jump is set", J1.IsSet());
			TestFalse("default jump unset", FMasm::FJump().IsSet());
			TestTrue("jump label set", J1.Label().IsSet());
			TestFalse("default label unset", FMasm::FLabel().IsSet());
			List.Clear();
			TestTrue("cleared", List.IsEmpty());
			FMasm::FLabel Target = Masm.Label();
			J1.LinkTo(Target, Masm);
			J2.Link(&Masm);
			TestEqual("DifferenceBetween", static_cast<int64>(FMasm::DifferenceBetween(J1.Label(), Target)), int64(5));
		});
		It("FarJump forms transfer control to another function", [this] {
			TCompiledFunction<int64()> Target = Compile<int64()>("FarJumpTarget", [](FMasm& Masm) {
				Masm.Move(Imm32(77), ReturnReg);
				Masm.Ret();
			});
			void* TargetPtr = Target.CodeRef().Code().Get();
			void* Slot[3] = {nullptr, TargetPtr, nullptr};
			TCompiledFunction<int64()> ViaImm = Compile<int64()>("FarJumpImm", [&](FMasm& Masm) {
				Masm.FarJump(ImmPtr(TargetPtr));
			});
			TCompiledFunction<int64()> ViaReg = Compile<int64()>("FarJumpReg", [&](FMasm& Masm) {
				Masm.Move(ImmPtr(TargetPtr), X86Registers::R10);
				Masm.FarJump(X86Registers::R10);
			});
			TCompiledFunction<int64(void**)> ViaAddr = Compile<int64(void**)>("FarJumpAddr", [&](FMasm& Masm) {
				Masm.FarJump(Addr(Arg0, 8));
			});
			TCompiledFunction<int64(void**, int64)> ViaIndexed = Compile<int64(void**, int64)>("FarJumpIndexed", [&](FMasm& Masm) {
				Masm.FarJump(Indexed(Arg0, Arg1, FMasm::TimesEight, -8));
			});
			TCompiledFunction<int64()> ViaAbsolute = Compile<int64()>("FarJumpAbsolute", [&](FMasm& Masm) {
				Masm.FarJump(Absolute(&Slot[1]));
			});
			ExpectEq(*this, TEXT("FarJump(ImmPtr)"), ViaImm(), 77);
			ExpectEq(*this, TEXT("FarJump(Reg)"), ViaReg(), 77);
			ExpectEq(*this, TEXT("FarJump(FAddress)"), ViaAddr(Slot), 77);
			ExpectEq(*this, TEXT("FarJump(FBaseIndex)"), ViaIndexed(Slot, 2), 77);
			ExpectEq(*this, TEXT("FarJump(FAbsoluteAddress)"), ViaAbsolute(), 77);
		});
	});

	Describe("Calls", [this] {
		It("Call() links to a native function and RepatchCall redirects it", [this] {
			FMasm Masm;
			EmitPrologue(Masm);
			FMasm::FCall Call = Masm.Call();
			EmitEpilogue(Masm);
			FLinkBuffer LinkBuffer(Masm);
			LinkBuffer.Link(Call, &NativeAddOne);
			FCodeLocationCall CallLocation = LinkBuffer.LocationOf(Call);
			const uint32 ReturnOffset = LinkBuffer.ReturnAddressOffset(Call);
			TCompiledFunction<int64(int64)> Fn(LinkBuffer.FinalizeCode("Call"));
			ExpectEq(*this, TEXT("initial target"), Fn(41), 42);
			FMasm::RepatchCall(CallLocation, FCodePtr(&NativeTimesTen));
			ExpectEq(*this, TEXT("repatched target"), Fn(4), 40);
			FMasm::RepatchCall(CallLocation, FCodeLocationLabel(FCodePtr(&NativeAddOne)));
			ExpectEq(*this, TEXT("repatched to label"), Fn(9), 10);
			TestTrue("return address inside code", ReturnOffset > 0 && ReturnOffset < Fn.CodeRef().Size());
			TestEqual("return address is after the call", static_cast<int64>(reinterpret_cast<uintptr_t>(CallLocation.Get()) - reinterpret_cast<uintptr_t>(Fn.CodeRef().Code().Get())), static_cast<int64>(ReturnOffset));
		});
		It("Call(RegisterID) and Call(FAddress)", [this] {
			void* Slot = reinterpret_cast<void*>(&NativeTimesTen);
			TCompiledFunction<int64(int64)> ViaReg = CompileFramed<int64(int64)>("CallReg", [](FMasm& Masm) {
				Masm.Move(ImmPtr(reinterpret_cast<const void*>(&NativeAddOne)), X86Registers::R12);
				FMasm::FCall Call = Masm.Call(X86Registers::R12);
				(void)Call;
			});
			TCompiledFunction<int64(int64, void**)> ViaAddr = CompileFramed<int64(int64, void**)>("CallAddr", [](FMasm& Masm) {
				Masm.Move(Arg1, X86Registers::R12);
				Masm.Call(Addr(X86Registers::R12));
			});
			ExpectEq(*this, TEXT("Call(Reg)"), ViaReg(1), 2);
			ExpectEq(*this, TEXT("Call(FAddress)"), ViaAddr(3, &Slot), 30);
		});
		It("NearCall and NearTailCall link to labels in the same block and RepatchNearCall retargets them", [this] {
			FMasm Masm;
			EmitPrologue(Masm);
			FMasm::FCall Near = Masm.NearCall();
			Masm.Move(ReturnReg, X86Registers::R12);
			FMasm::FCall Tail = Masm.NearTailCall();
			// Subroutines: each returns a constant; the tail target adds R12 to it.
			FMasm::FLabel SubA = Masm.Label();
			Masm.Move(Imm32(100), ReturnReg);
			Masm.Ret();
			FMasm::FLabel SubB = Masm.Label();
			Masm.Move(Imm32(200), ReturnReg);
			Masm.Ret();
			FMasm::FLabel TailA = Masm.Label();
			Masm.Add64(Imm32(1), X86Registers::R12, ReturnReg);
			EmitEpilogue(Masm);
			FMasm::FLabel TailB = Masm.Label();
			Masm.Add64(Imm32(2), X86Registers::R12, ReturnReg);
			EmitEpilogue(Masm);
			FLinkBuffer LinkBuffer(Masm);
			LinkBuffer.Link(Near, LinkBuffer.LocationOf(SubA));
			LinkBuffer.Link(Tail, LinkBuffer.LocationOf(TailA));
			FCodeLocationNearCall NearLocation = LinkBuffer.LocationOfNearCall(Near);
			FCodeLocationNearCall TailLocation = LinkBuffer.LocationOfNearCall(Tail);
			FCodeLocationLabel SubBLocation = LinkBuffer.LocationOf(SubB);
			FCodeLocationLabel TailBLocation = LinkBuffer.LocationOf(TailB);
			TestEqual("near call mode", static_cast<int32>(NearLocation.CallMode()), static_cast<int32>(ENearCallMode::Regular));
			TestEqual("tail call mode", static_cast<int32>(TailLocation.CallMode()), static_cast<int32>(ENearCallMode::Tail));
			TCompiledFunction<int64()> Fn(LinkBuffer.FinalizeCode("NearCall"));
			ExpectEq(*this, TEXT("initial"), Fn(), 101);
			FMasm::RepatchNearCall(NearLocation, SubBLocation);
			ExpectEq(*this, TEXT("near call repatched"), Fn(), 201);
			FMasm::RepatchNearCall(TailLocation, TailBLocation);
			ExpectEq(*this, TEXT("tail call repatched"), Fn(), 202);
		});
		It("FLinkBuffer links jump lists and calls to code locations and exposes trampolines", [this] {
			FMasm Masm;
			EmitPrologue(Masm);
			FMasm::FJumpList Jumps;
			Jumps.Append(Masm.Branch64(FMasm::Equal, Arg0, Imm32(1)));
			Jumps.Append(Masm.Branch64(FMasm::Equal, Arg0, Imm32(2)));
			FMasm::FCall Call = Masm.Call();
			EmitEpilogue(Masm);
			FMasm::FLabel Trampoline = Masm.Label();
			Masm.Move(Imm32(5), ReturnReg);
			EmitEpilogue(Masm);
			FMasm::FLabel Helper = Masm.Label();
			Masm.Move(Imm32(9), ReturnReg);
			Masm.Ret();
			FLinkBuffer LinkBuffer(Masm);
			TestTrue("valid", LinkBuffer.IsValid());
			TestTrue("size", LinkBuffer.Size() > 0);
			TestTrue("entrypoint", LinkBuffer.Entrypoint().Get() == LinkBuffer.DebugAddress());
			LinkBuffer.Link(Jumps, LinkBuffer.LocationOf(Trampoline));
			LinkBuffer.Link(Call, LinkBuffer.LocationOf(Helper));
			TestEqual("OffsetOf label", static_cast<int64>(reinterpret_cast<uintptr_t>(LinkBuffer.LocationOf(Helper).Get()) - reinterpret_cast<uintptr_t>(LinkBuffer.DebugAddress())), static_cast<int64>(LinkBuffer.OffsetOf(Helper)));
			FCodePtr TrampolinePtr = LinkBuffer.TrampolineAt(Trampoline);
			TCompiledFunction<int64(int64)> Fn(LinkBuffer.FinalizeCode("LinkList"));
			ExpectEq(*this, TEXT("jump list 1"), Fn(1), 5);
			ExpectEq(*this, TEXT("jump list 2"), Fn(2), 5);
			ExpectEq(*this, TEXT("call helper"), Fn(3), 9);
			TestTrue("trampoline inside code", TrampolinePtr.Get() > Fn.CodeRef().Code().Get() && TrampolinePtr.Get() < static_cast<uint8*>(Fn.CodeRef().Code().Get()) + Fn.CodeRef().Size());
		});
	});

	Describe("Patching", [this] {
		It("MoveWithPatch(ImmPtr) and MoveWithPatch(Imm32) with Patch, RepatchPointer and ReadPointer", [this] {
			static int64 First = 111;
			static int64 Second = 222;
			FMasm Masm;
			FMasm::FDataLabelPtr PointerLabel = Masm.MoveWithPatch(ImmPtr(nullptr), ReturnReg);
			Masm.Load64(Addr(ReturnReg), ReturnReg);
			FMasm::FDataLabelPtr ImmLabel = Masm.MoveWithPatch(Imm32(-5), X86Registers::R10);
			Masm.Add64(X86Registers::R10, ReturnReg);
			Masm.Ret();
			TestTrue("data label set", PointerLabel.IsSet());
			FLinkBuffer LinkBuffer(Masm);
			LinkBuffer.Patch(PointerLabel, &First);
			FCodeLocationDataLabelPtr PatchLocation = LinkBuffer.LocationOf(PointerLabel);
			FCodeLocationDataLabelPtr ImmLocation = LinkBuffer.LocationOf(ImmLabel);
			TCompiledFunction<int64()> Fn(LinkBuffer.FinalizeCode("PatchPointer"));
			ExpectEq(*this, TEXT("initial patch, sign-extended imm32"), Fn(), 106);
			TestEqual("ReadPointer", FMasm::ReadPointer(PatchLocation), static_cast<void*>(&First));
			TestEqual("ReadPointer imm", reinterpret_cast<int64>(FMasm::ReadPointer(ImmLocation)), int64(-5));
			FMasm::RepatchPointer(PatchLocation, &Second);
			FMasm::RepatchPointer(ImmLocation, reinterpret_cast<void*>(static_cast<intptr_t>(1000)));
			ExpectEq(*this, TEXT("after repatch"), Fn(), 1222);
			TestEqual("ReadPointer after repatch", FMasm::ReadPointer(PatchLocation), static_cast<void*>(&Second));
		});
		It("Patch(FDataLabelPtr, FCodeLocationLabel) loads a code address", [this] {
			FMasm Masm;
			FMasm::FDataLabelPtr Label = Masm.MoveWithPatch(ImmPtr(nullptr), ReturnReg);
			Masm.Ret();
			FMasm::FLabel Marker = Masm.Label();
			Masm.Nop();
			FLinkBuffer LinkBuffer(Masm);
			LinkBuffer.Patch(Label, LinkBuffer.LocationOf(Marker));
			void* Expected = LinkBuffer.LocationOf(Marker).Get();
			TCompiledFunction<void*()> Fn(LinkBuffer.FinalizeCode("PatchCodeLabel"));
			TestEqual("code address", Fn(), Expected);
		});
		It("BranchPtrWithPatch register and memory forms repatch the compared pointer", [this] {
			for (int32 Form = 0; Form < 2; ++Form)
			{
				FMasm Masm;
				FMasm::FDataLabelPtr DataLabel;
				Masm.Move(Arg0, X86Registers::R10);
				Masm.Store64(Arg0, Addr(Arg1));
				FMasm::FJump Equal = Form == 0 ? Masm.BranchPtrWithPatch(FMasm::Equal, X86Registers::R10, DataLabel, ImmPtr(reinterpret_cast<const void*>(static_cast<intptr_t>(10))))
											   : Masm.BranchPtrWithPatch(FMasm::Equal, Addr(Arg1), DataLabel);
				Masm.Move(Imm32(0), ReturnReg);
				Masm.Ret();
				Equal.Link(Masm);
				Masm.Move(Imm32(1), ReturnReg);
				Masm.Ret();
				FLinkBuffer LinkBuffer(Masm);
				if (Form == 1)
				{
					LinkBuffer.Patch(DataLabel, reinterpret_cast<void*>(static_cast<intptr_t>(10)));
				}
				FCodeLocationDataLabelPtr Location = LinkBuffer.LocationOf(DataLabel);
				TCompiledFunction<int64(int64, int64*)> Fn(LinkBuffer.FinalizeCode("BranchPtrWithPatch"));
				int64 Slot = 0;
				ExpectEq(*this, FString::Printf(TEXT("form %d equal 10"), Form), Fn(10, &Slot), 1);
				ExpectEq(*this, FString::Printf(TEXT("form %d not equal 11"), Form), Fn(11, &Slot), 0);
				FMasm::RepatchPointer(Location, reinterpret_cast<void*>(static_cast<intptr_t>(11)));
				ExpectEq(*this, FString::Printf(TEXT("form %d repatched equal 11"), Form), Fn(11, &Slot), 1);
				ExpectEq(*this, FString::Printf(TEXT("form %d repatched not equal 10"), Form), Fn(10, &Slot), 0);
			}
		});
		It("StorePtrWithPatch stores the patched pointer", [this] {
			FMasm Masm;
			FMasm::FDataLabelPtr Label = Masm.StorePtrWithPatch(ImmPtr(reinterpret_cast<const void*>(static_cast<intptr_t>(0x1234))), Addr(Arg0, 8));
			Masm.Ret();
			FLinkBuffer LinkBuffer(Masm);
			FCodeLocationDataLabelPtr Location = LinkBuffer.LocationOf(Label);
			TCompiledFunction<void(int64*)> Fn(LinkBuffer.FinalizeCode("StorePtrWithPatch"));
			int64 Slots[2] = {0, 0};
			Fn(Slots);
			ExpectEq(*this, TEXT("initial"), Slots[1], 0x1234);
			ExpectEq(*this, TEXT("neighbour untouched"), Slots[0], 0);
			FMasm::RepatchPointer(Location, reinterpret_cast<void*>(static_cast<intptr_t>(-99)));
			Fn(Slots);
			ExpectEq(*this, TEXT("repatched"), Slots[1], -99);
		});
		It("Load64WithAddressOffsetPatch uses a 32-bit displacement that can be rewritten", [this] {
			FMasm Masm;
			FMasm::FDataLabel32 Label = Masm.Load64WithAddressOffsetPatch(Addr(Arg0, 8), ReturnReg);
			Masm.Ret();
			TestTrue("label set", Label.Label().IsSet());
			FLinkBuffer LinkBuffer(Masm);
			FCodeLocationDataLabel32 Location = LinkBuffer.LocationOf(Label);
			TCompiledFunction<int64(int64*)> Fn(LinkBuffer.FinalizeCode("Load64WithAddressOffsetPatch"));
			int64 Slots[3] = {5, 6, 7};
			ExpectEq(*this, TEXT("initial offset"), Fn(Slots), 6);
			// The label sits just after the disp32, which is therefore the four bytes before it.
			int32* Displacement = reinterpret_cast<int32*>(static_cast<uint8*>(Location.Get()) - 4);
			ExpectEq(*this, TEXT("disp32 value"), FPlatformMemory::ReadUnaligned<int32>(Displacement), 8);
			FPlatformMemory::WriteUnaligned<int32>(Displacement, 16);
			ExpectEq(*this, TEXT("rewritten offset"), Fn(Slots), 7);
		});
		It("ConvertibleLoadPtr loads like LoadPtr and records its location", [this] {
			FMasm Masm;
			FMasm::FConvertibleLoadLabel Label = Masm.ConvertibleLoadPtr(Addr(Arg0, 16), ReturnReg);
			Masm.Ret();
			TestTrue("label set", Label.IsSet());
			TestFalse("default unset", FMasm::FConvertibleLoadLabel().IsSet());
			FLinkBuffer LinkBuffer(Masm);
			FCodeLocationConvertibleLoad Location = LinkBuffer.LocationOf(Label);
			TCompiledFunction<int64(int64*)> Fn(LinkBuffer.FinalizeCode("ConvertibleLoadPtr"));
			int64 Slots[3] = {5, 6, 7};
			ExpectEq(*this, TEXT("load"), Fn(Slots), 7);
			TestTrue("location is the entry", Location.Get() == Fn.CodeRef().Code().Get());
		});
		It("FDataLabelCompact records a location", [this] {
			FMasm Masm;
			Masm.Nop();
			FMasm::FLabel Marker = Masm.Label();
			FMasm::FDataLabelCompact Compact(&Masm);
			FMasm::FDataLabelCompact FromLabel(Compact.Label());
			Masm.Move(Imm32(3), ReturnReg);
			Masm.Ret();
			FLinkBuffer LinkBuffer(Masm);
			TestTrue("compact at marker", LinkBuffer.LocationOf(Compact).Get() == LinkBuffer.LocationOf(Marker).Get());
			TestTrue("compact from label", LinkBuffer.LocationOf(FromLabel).Get() == LinkBuffer.LocationOf(Marker).Get());
			TestTrue("instruction at offset", LinkBuffer.LocationOf(Marker).InstructionAtOffset(0).Get() == LinkBuffer.LocationOf(Compact).LabelAtOffset(0).Get());
			TCompiledFunction<int64()> Fn(LinkBuffer.FinalizeCode("Compact"));
			ExpectEq(*this, TEXT("runs"), Fn(), 3);
		});
		It("patchable jumps and branches retarget after finalization", [this] {
			struct FCase
			{
				const TCHAR* Name;
				TFunction<FMasm::FPatchableJump(FMasm&, FMasm::FDataLabelPtr&)> Emit;
				int64 TakenArg;
				int64 NotTakenArg;
			};
			// Arg0 is the tested register, Arg1 points at a slot holding Arg0.
			const FCase Cases[] = {
				{TEXT("PatchableJump"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableJump(); }, 0, -1},
				{TEXT("PatchableBranch64(Reg, Imm64)"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranch64(FMasm::Equal, Arg0, Imm64(0x123456789ll)); }, 0x123456789ll, 1},
				{TEXT("PatchableBranch64(Reg, Reg)"), [](FMasm& M, FMasm::FDataLabelPtr&) { M.Move(Imm32(7), X86Registers::R10); return M.PatchableBranch64(FMasm::Equal, Arg0, X86Registers::R10); }, 7, 8},
				{TEXT("PatchableBranchPtr"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranchPtr(FMasm::Equal, Addr(Arg1), ImmPtr(reinterpret_cast<const void*>(static_cast<intptr_t>(42)))); }, 42, 43},
				{TEXT("PatchableBranchPtrWithPatch"), [](FMasm& M, FMasm::FDataLabelPtr& Label) { return M.PatchableBranchPtrWithPatch(FMasm::Equal, Addr(Arg1), Label, ImmPtr(reinterpret_cast<const void*>(static_cast<intptr_t>(42)))); }, 42, 43},
				{TEXT("PatchableBranchTest32"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranchTest32(FMasm::NonZero, Arg0, Imm32(0x10)); }, 0x30, 0x20},
				{TEXT("PatchableBranchTest32 default mask"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranchTest32(FMasm::Zero, Arg0); }, 0, 5},
				{TEXT("PatchableBranch32(Reg, Imm)"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranch32(FMasm::LessThan, Arg0, Imm32(10)); }, -5, 10},
				{TEXT("PatchableBranch32(FAddress, Imm)"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranch32(FMasm::GreaterThan, Addr(Arg1), Imm32(10)); }, 11, 10},
				{TEXT("PatchableBranch8"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranch8(FMasm::Equal, Addr(Arg1), Imm32(0x7f)); }, 0x7f, 0x7e},
				{TEXT("PatchableBranch16"), [](FMasm& M, FMasm::FDataLabelPtr&) { return M.PatchableBranch16(FMasm::Above, Addr(Arg1), Imm32(0x100)); }, 0x101, 0x100}};
			for (const FCase& Case : Cases)
			{
				FMasm Masm;
				FMasm::FDataLabelPtr DataLabel;
				FMasm::FPatchableJump Patchable = Case.Emit(Masm, DataLabel);
				FMasm::FLabel NotTaken = Masm.Label();
				Masm.Move(Imm32(1), ReturnReg);
				Masm.Ret();
				FMasm::FLabel Taken = Masm.Label();
				Masm.Move(Imm32(2), ReturnReg);
				Masm.Ret();
				FMasm::FLabel Alternate = Masm.Label();
				Masm.Move(Imm32(3), ReturnReg);
				Masm.Ret();
				FLinkBuffer LinkBuffer(Masm);
				LinkBuffer.Link(Patchable.Jump, LinkBuffer.LocationOf(Taken));
				FCodeLocationLabel JumpLocation = LinkBuffer.LocationOf(Patchable);
				FCodeLocationLabel AlternateLocation = LinkBuffer.LocationOf(Alternate);
				const uint32 PatchableOffset = LinkBuffer.OffsetOf(Patchable);
				TCompiledFunction<int64(int64, int64*)> Fn(LinkBuffer.FinalizeCode("Patchable"));
				int64 TakenSlot = Case.TakenArg;
				int64 NotTakenSlot = Case.NotTakenArg;
				ExpectEq(*this, FString(Case.Name) + TEXT(" taken"), Fn(Case.TakenArg, &TakenSlot), 2);
				if (Case.TakenArg != Case.NotTakenArg)
				{
					ExpectEq(*this, FString(Case.Name) + TEXT(" not taken"), Fn(Case.NotTakenArg, &NotTakenSlot), FCString::Strcmp(Case.Name, TEXT("PatchableJump")) == 0 ? 2 : 1);
				}
				FMasm::RepatchJump(JumpLocation.JumpAtOffset(0), AlternateLocation);
				ExpectEq(*this, FString(Case.Name) + TEXT(" repatched"), Fn(Case.TakenArg, &TakenSlot), 3);
				TestTrue(*(FString(Case.Name) + TEXT(" offset in range")), PatchableOffset < LinkBuffer.Size());
				(void)NotTaken;
			}
		});
		It("FLinkBuffer can rewrite an existing block in place", [this] {
			FMasm First;
			First.Move(Imm32(1), ReturnReg);
			First.EmitNops(40);
			First.Ret();
			FLinkBuffer FirstBuffer(First);
			TCompiledFunction<int64()> Fn(FirstBuffer.FinalizeCode("Original"));
			ExpectEq(*this, TEXT("original"), Fn(), 1);

			FMasm Second;
			Second.Move(Imm32(2), ReturnReg);
			Second.Ret();
			FLinkBuffer Rewrite(Second, Fn.CodeRef().Code(), Fn.CodeRef().Size());
			TestTrue("rewrite valid", Rewrite.IsValid());
			FCodeRef Rewritten = Rewrite.FinalizeCode("Rewritten");
			TestTrue("self managed", Rewritten.GetExecutableMemory() == nullptr);
			TestTrue("same address", Rewritten.Code() == Fn.CodeRef().Code());
			ExpectEq(*this, TEXT("rewritten"), Fn(), 2);
		});
	});
}

// ============================================================================
// Floating-Point Tests
// ============================================================================

// Double and float arithmetic, compares, branches, conditional moves, conversions, truncations and SSE moves.
BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerFloatTestFixture,
	"VerseVMMacroAssembler.Float",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerFloatTestFixture)

namespace
{
using namespace Verse;
using namespace Verse::MasmTest;

template <typename FloatType>
TArrayView<const FloatType> Values();

template <>
TArrayView<const double> Values<double>()
{
	return DoubleValues();
}

template <>
TArrayView<const float> Values<float>()
{
	return FloatValues();
}

FString FPName(FPRegisterID Reg)
{
	return FString(ANSI_TO_TCHAR(FMasm::FprName(Reg)));
}

template <typename FloatType>
FString FmtArgsF(const TCHAR* Op, FloatType A)
{
	return FmtArgs(Op, static_cast<double>(A));
}

template <typename FloatType>
FString FmtArgsF(const TCHAR* Op, FloatType A, FloatType B)
{
	return FmtArgs(Op, static_cast<double>(A), static_cast<double>(B));
}

// Bit pattern of the FloatType stored in the low lane of an XMM register loaded from an integer.
template <typename FloatType>
FloatType GarbageFloat()
{
	if constexpr (sizeof(FloatType) == 8)
	{
		return DoubleFromBits(Garbage64);
	}
	else
	{
		return FloatFromBits(Garbage32);
	}
}

void EmitGarbage(FMasm& Masm, FPRegisterID Reg)
{
	Masm.Move64ToDouble(Imm64(Garbage64), Reg);
}

struct FTwoFP
{
	FPRegisterID Src;
	FPRegisterID Dst;
};

TArrayView<const FTwoFP> TwoFPForms()
{
	static const FTwoFP Forms[] = {
		{X86Registers::XMM1, X86Registers::XMM0},
		{X86Registers::XMM9, X86Registers::XMM10},
		{X86Registers::XMM6, X86Registers::XMM6}};
	return Forms;
}

struct FThreeFP
{
	FPRegisterID Op1;
	FPRegisterID Op2;
	FPRegisterID Dst;
};

TArrayView<const FThreeFP> ThreeFPForms()
{
	static const FThreeFP Forms[] = {
		{X86Registers::XMM1, X86Registers::XMM2, X86Registers::XMM0},
		{X86Registers::XMM8, X86Registers::XMM9, X86Registers::XMM10},
		{X86Registers::XMM0, X86Registers::XMM1, X86Registers::XMM0},
		{X86Registers::XMM1, X86Registers::XMM0, X86Registers::XMM0},
		{X86Registers::XMM3, X86Registers::XMM3, X86Registers::XMM4},
		{X86Registers::XMM5, X86Registers::XMM5, X86Registers::XMM5}};
	return Forms;
}

// Emit(Masm, Src, Dst); Ref(DstBefore, SrcValue). Fn(A, B) with A in Dst and B in Src.
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFSrcDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FTwoFP& Regs : TwoFPForms())
	{
		const FString Form = FString::Printf(TEXT("%s [%s, %s]"), Name, *FPName(Regs.Src), *FPName(Regs.Dst));
		TCompiledFunction<FloatType(FloatType, FloatType)> Fn = CompileFramed<FloatType(FloatType, FloatType)>("RunFSrcDst", [&](FMasm& Masm) {
			EmitParallelMoveDouble(Masm, {{FPArg0, Regs.Dst}, {FPArg1, Regs.Src}});
			Emit(Masm, Regs.Src, Regs.Dst);
			Masm.MoveDouble(Regs.Dst, FPReturnReg);
		});
		for (FloatType A : Values<FloatType>())
		{
			for (FloatType B : Values<FloatType>())
			{
				const FloatType EffectiveA = Regs.Src == Regs.Dst ? B : A;
				ExpectBits(Test, Form + FmtArgsF(TEXT(""), EffectiveA, B), Fn(A, B), Ref(EffectiveA, B));
			}
		}
	}
}

// Emit(Masm, Op1, Op2, Dst); Ref(Op1Value, Op2Value).
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFOp1Op2Dst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (const FThreeFP& Regs : ThreeFPForms())
	{
		const FString Form = FString::Printf(TEXT("%s [%s, %s, %s]"), Name, *FPName(Regs.Op1), *FPName(Regs.Op2), *FPName(Regs.Dst));
		TCompiledFunction<FloatType(FloatType, FloatType)> Fn = CompileFramed<FloatType(FloatType, FloatType)>("RunFOp1Op2Dst", [&](FMasm& Masm) {
			EmitParallelMoveDouble(Masm, {{FPArg0, Regs.Op1}, {FPArg1, Regs.Op2}});
			if (Regs.Dst != Regs.Op1 && Regs.Dst != Regs.Op2)
			{
				EmitGarbage(Masm, Regs.Dst);
			}
			Emit(Masm, Regs.Op1, Regs.Op2, Regs.Dst);
			Masm.MoveDouble(Regs.Dst, FPReturnReg);
		});
		for (FloatType A : Values<FloatType>())
		{
			for (FloatType B : Values<FloatType>())
			{
				const FloatType EffectiveA = Regs.Op1 == Regs.Op2 ? B : A;
				ExpectBits(Test, Form + FmtArgsF(TEXT(""), EffectiveA, B), Fn(A, B), Ref(EffectiveA, B));
			}
		}
	}
}

// Emit(Masm, Src, Dst) with Dst write-only; Ref(SrcValue).
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFUnary(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref, TArrayView<const FTwoFP> Forms = TwoFPForms())
{
	for (const FTwoFP& Regs : Forms)
	{
		const FString Form = FString::Printf(TEXT("%s [%s, %s]"), Name, *FPName(Regs.Src), *FPName(Regs.Dst));
		TCompiledFunction<FloatType(FloatType)> Fn = CompileFramed<FloatType(FloatType)>("RunFUnary", [&](FMasm& Masm) {
			Masm.MoveDouble(FPArg0, Regs.Src);
			if (Regs.Dst != Regs.Src)
			{
				EmitGarbage(Masm, Regs.Dst);
			}
			Emit(Masm, Regs.Src, Regs.Dst);
			Masm.MoveDouble(Regs.Dst, FPReturnReg);
		});
		for (FloatType A : Values<FloatType>())
		{
			ExpectBits(Test, Form + FmtArgsF(TEXT(""), A), Fn(A), Ref(A));
		}
	}
}

inline TArrayView<const RegisterID> FPBaseRegisters()
{
	static const RegisterID Regs[] = {X86Registers::RBX, X86Registers::R13};
	return Regs;
}

inline TArrayView<const int32> FPOffsets()
{
	static const int32 Offsets[] = {0, 8, -0x80, 0x100};
	return Offsets;
}

// Emit(Masm, FAddress, Dst); Ref(MemValue). Fn(const FloatType*).
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFUnaryMem(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	for (RegisterID Base : FPBaseRegisters())
	{
		for (int32 Offset : FPOffsets())
		{
			for (FPRegisterID Dst : {X86Registers::XMM0, X86Registers::XMM11})
			{
				const FString Form = FormName(Name, Base, Offset) + FString::Printf(TEXT(" -> %s"), *FPName(Dst));
				TCompiledFunction<FloatType(uint8*)> Fn = CompileFramed<FloatType(uint8*)>("RunFUnaryMem", [&](FMasm& Masm) {
					EmitGarbage(Masm, Dst);
					Masm.Move(IntArg(0, 0), Base);
					Emit(Masm, Addr(Base, Offset), Dst);
					Masm.MoveDouble(Dst, FPReturnReg);
				});
				for (FloatType M : Values<FloatType>())
				{
					Buffer.Write<FloatType>(Offset, M);
					ExpectBits(Test, Form + FmtArgsF(TEXT(""), M), Fn(Buffer.At(0)), Ref(M));
				}
			}
		}
	}
}

// Emit(Masm, FAddress, Dst); Ref(DstBefore, MemValue). Fn(A, const FloatType*): A arrives in XMM0.
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFMemDst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	for (RegisterID Base : FPBaseRegisters())
	{
		for (int32 Offset : FPOffsets())
		{
			for (FPRegisterID Dst : {X86Registers::XMM0, X86Registers::XMM11})
			{
				const FString Form = FormName(Name, Base, Offset) + FString::Printf(TEXT(" -> %s"), *FPName(Dst));
				TCompiledFunction<FloatType(FloatType, uint8*)> Fn = CompileFramed<FloatType(FloatType, uint8*)>("RunFMemDst", [&](FMasm& Masm) {
					Masm.Move(IntArg(1, 0), Base);
					Masm.MoveDouble(FPArg(0, 0), Dst);
					Emit(Masm, Addr(Base, Offset), Dst);
					Masm.MoveDouble(Dst, FPReturnReg);
				});
				for (FloatType A : Values<FloatType>())
				{
					for (FloatType M : Values<FloatType>())
					{
						Buffer.Write<FloatType>(Offset, M);
						ExpectBits(Test, Form + FmtArgsF(TEXT(""), A, M), Fn(A, Buffer.At(0)), Ref(A, M));
					}
				}
			}
		}
	}
}

// Emit(Masm, FAddress Mem, Op2, Dst); Ref(MemValue, Op2Value), with Op2 == Dst and distinct.
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFMemOp2Dst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const FTwoFP Forms[] = {{X86Registers::XMM0, X86Registers::XMM0}, {X86Registers::XMM0, X86Registers::XMM9}, {X86Registers::XMM12, X86Registers::XMM1}};
	for (const FTwoFP& Regs : Forms)
	{
		for (int32 Offset : {0, 0x40})
		{
			const FString Form = FString::Printf(TEXT("%s [%d(rbx), %s, %s]"), Name, Offset, *FPName(Regs.Src), *FPName(Regs.Dst));
			TCompiledFunction<FloatType(FloatType, uint8*)> Fn = CompileFramed<FloatType(FloatType, uint8*)>("RunFMemOp2Dst", [&](FMasm& Masm) {
				Masm.Move(IntArg(1, 0), X86Registers::RBX);
				Masm.MoveDouble(FPArg(0, 0), Regs.Src);
				if (Regs.Src != Regs.Dst)
				{
					EmitGarbage(Masm, Regs.Dst);
				}
				Emit(Masm, Addr(X86Registers::RBX, Offset), Regs.Src, Regs.Dst);
				Masm.MoveDouble(Regs.Dst, FPReturnReg);
			});
			for (FloatType A : Values<FloatType>())
			{
				for (FloatType M : Values<FloatType>())
				{
					Buffer.Write<FloatType>(Offset, M);
					ExpectBits(Test, Form + FmtArgsF(TEXT(""), M, A), Fn(A, Buffer.At(0)), Ref(M, A));
				}
			}
		}
	}
}

// Emit(Masm, FBaseIndex Mem, Op2, Dst); Ref(MemValue, Op2Value), every scale.
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFIndexedOp2Dst(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	const FTwoFP Forms[] = {{X86Registers::XMM0, X86Registers::XMM0}, {X86Registers::XMM0, X86Registers::XMM9}};
	for (EScale Scale : AllScales())
	{
		for (const FTwoFP& Regs : Forms)
		{
			const int32 Offset = 24;
			const int64 Index = -3;
			const FString Form = FString::Printf(TEXT("%s [%d(rbx,r12,%d), %s, %s]"), Name, Offset, ScaleBytes(Scale), *FPName(Regs.Src), *FPName(Regs.Dst));
			TCompiledFunction<FloatType(FloatType, uint8*, int64)> Fn = CompileFramed<FloatType(FloatType, uint8*, int64)>("RunFIndexedOp2Dst", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{IntArg(1, 0), X86Registers::RBX}, {IntArg(2, 1), X86Registers::R12}});
				Masm.MoveDouble(FPArg(0, 0), Regs.Src);
				if (Regs.Src != Regs.Dst)
				{
					EmitGarbage(Masm, Regs.Dst);
				}
				Emit(Masm, Indexed(X86Registers::RBX, X86Registers::R12, Scale, Offset), Regs.Src, Regs.Dst);
				Masm.MoveDouble(Regs.Dst, FPReturnReg);
			});
			for (FloatType A : Values<FloatType>())
			{
				for (FloatType M : Values<FloatType>())
				{
					Buffer.Write<FloatType>(Offset, M);
					ExpectBits(Test, Form + FmtArgsF(TEXT(""), M, A), Fn(A, Buffer.At(0) - Index * ScaleBytes(Scale), Index), Ref(M, A));
				}
			}
		}
	}
}

struct FCompareFP
{
	FPRegisterID Left;
	FPRegisterID Right;
};

TArrayView<const FCompareFP> CompareForms()
{
	static const FCompareFP Forms[] = {
		{X86Registers::XMM0, X86Registers::XMM1},
		{X86Registers::XMM8, X86Registers::XMM9},
		{X86Registers::XMM1, X86Registers::XMM0},
		{X86Registers::XMM3, X86Registers::XMM3}};
	return Forms;
}

// Compare operands for the runners that also select between XMM2, XMM3, XMM4 and XMM9.
TArrayView<const FCompareFP> SelectCompareForms()
{
	static const FCompareFP Forms[] = {
		{X86Registers::XMM0, X86Registers::XMM1},
		{X86Registers::XMM8, X86Registers::XMM10},
		{X86Registers::XMM1, X86Registers::XMM0},
		{X86Registers::XMM5, X86Registers::XMM5}};
	return Forms;
}

// Emit(Masm, Cond, Left, Right, Dst) writes 0 or 1 to Dst.
template <typename FloatType, typename EmitFn>
void RunFCompare(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit)
{
	for (const FDoubleCondition& Cond : DoubleConditions())
	{
		for (const FCompareFP& Regs : CompareForms())
		{
			for (RegisterID Dst : {X86Registers::RAX, X86Registers::R12})
			{
				const FString Form = FString::Printf(TEXT("%s %s [%s, %s] -> %s"), Name, Cond.Name, *FPName(Regs.Left), *FPName(Regs.Right), *RegName(Dst));
				TCompiledFunction<int64(FloatType, FloatType)> Fn = CompileFramed<int64(FloatType, FloatType)>("RunFCompare", [&](FMasm& Masm) {
					Masm.Move(Imm64(Garbage64), Dst);
					EmitParallelMoveDouble(Masm, {{FPArg0, Regs.Left}, {FPArg1, Regs.Right}});
					Emit(Masm, Cond.Cond, Regs.Left, Regs.Right, Dst);
					Masm.Move(Dst, ReturnReg);
				});
				bool bOk = true;
				for (FloatType A : Values<FloatType>())
				{
					for (FloatType B : Values<FloatType>())
					{
						const FloatType EffectiveA = Regs.Left == Regs.Right ? B : A;
						bOk = Check(Test, Form + FmtArgsF(TEXT(""), EffectiveA, B), Fn(A, B), EvalDouble(Cond.Cond, EffectiveA, B) ? 1 : 0);
						if (!bOk)
						{
							break;
						}
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

// Emit(Masm, Cond, Left, Right) -> FJump.
template <typename FloatType, typename EmitFn>
void RunFBranch(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit)
{
	for (const FDoubleCondition& Cond : DoubleConditions())
	{
		for (const FCompareFP& Regs : CompareForms())
		{
			const FString Form = FString::Printf(TEXT("%s %s [%s, %s]"), Name, Cond.Name, *FPName(Regs.Left), *FPName(Regs.Right));
			TCompiledFunction<int64(FloatType, FloatType)> Fn = CompileFramed<int64(FloatType, FloatType)>("RunFBranch", [&](FMasm& Masm) {
				EmitParallelMoveDouble(Masm, {{FPArg0, Regs.Left}, {FPArg1, Regs.Right}});
				FMasm::FJump Taken = Emit(Masm, Cond.Cond, Regs.Left, Regs.Right);
				Masm.Move(Imm32(0), ReturnReg);
				FMasm::FJump Done = Masm.Jump();
				Taken.Link(Masm);
				Masm.Move(Imm32(1), ReturnReg);
				Done.Link(Masm);
			});
			bool bOk = true;
			for (FloatType A : Values<FloatType>())
			{
				for (FloatType B : Values<FloatType>())
				{
					const FloatType EffectiveA = Regs.Left == Regs.Right ? B : A;
					bOk = Check(Test, Form + FmtArgsF(TEXT(""), EffectiveA, B), Fn(A, B), EvalDouble(Cond.Cond, EffectiveA, B) ? 1 : 0);
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

struct FCMovGPR
{
	RegisterID Then;
	RegisterID Else;
	RegisterID Dst;
};

TArrayView<const FCMovGPR> CMovGPRForms()
{
	static const FCMovGPR Forms[] = {
		{X86Registers::RBX, X86Registers::R12, X86Registers::RAX},
		{X86Registers::RAX, X86Registers::R12, X86Registers::RAX},
		{X86Registers::RBX, X86Registers::RAX, X86Registers::RAX},
		{X86Registers::R13, X86Registers::R14, X86Registers::R15}};
	return Forms;
}

// Conditional move of GPRs on a floating point compare: Emit(Masm, Cond, Left, Right, Then, Else, Dst).
// Fn(A, B, Then, Else) returns Dst.
template <typename FloatType, typename EmitFn>
void RunFCMov(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit)
{
	for (const FDoubleCondition& Cond : DoubleConditions())
	{
		for (const FCompareFP& FPRegs : CompareForms())
		{
			for (const FCMovGPR& Regs : CMovGPRForms())
			{
				const FString Form = FString::Printf(TEXT("%s %s [%s, %s] [%s, %s, %s]"), Name, Cond.Name, *FPName(FPRegs.Left), *FPName(FPRegs.Right), *RegName(Regs.Then), *RegName(Regs.Else), *RegName(Regs.Dst));
				TCompiledFunction<int64(FloatType, FloatType, int64, int64)> Fn = CompileFramed<int64(FloatType, FloatType, int64, int64)>("RunFCMov", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{IntArg(2, 0), Regs.Then}, {IntArg(3, 1), Regs.Else}});
					if (Regs.Dst != Regs.Then && Regs.Dst != Regs.Else)
					{
						Masm.Move(Imm64(Garbage64), Regs.Dst);
					}
					EmitParallelMoveDouble(Masm, {{FPArg(0, 0), FPRegs.Left}, {FPArg(1, 1), FPRegs.Right}});
					Emit(Masm, Cond.Cond, FPRegs.Left, FPRegs.Right, Regs.Then, Regs.Else, Regs.Dst);
					Masm.Move(Regs.Dst, ReturnReg);
				});
				bool bOk = true;
				for (FloatType A : Values<FloatType>())
				{
					for (FloatType B : Values<FloatType>())
					{
						const FloatType EffectiveA = FPRegs.Left == FPRegs.Right ? B : A;
						bOk = Check(Test, Form + FmtArgsF(TEXT(""), EffectiveA, B), Fn(A, B, 0x1111, 0x2222), EvalDouble(Cond.Cond, EffectiveA, B) ? 0x1111 : 0x2222);
						if (!bOk)
						{
							break;
						}
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

struct FCMovFP
{
	FPRegisterID Then;
	FPRegisterID Else;
	FPRegisterID Dst;
};

TArrayView<const FCMovFP> CMovFPForms()
{
	static const FCMovFP Forms[] = {
		{X86Registers::XMM2, X86Registers::XMM3, X86Registers::XMM4},
		{X86Registers::XMM2, X86Registers::XMM3, X86Registers::XMM2},
		{X86Registers::XMM2, X86Registers::XMM3, X86Registers::XMM3},
		{X86Registers::XMM2, X86Registers::XMM3, X86Registers::XMM9}};
	return Forms;
}

// Select between FP registers on a floating point compare: Emit(Masm, Cond, Left, Right, Then, Else, Dst).
template <typename FloatType, typename EmitFn>
void RunFCMovFP(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit)
{
	for (const FDoubleCondition& Cond : DoubleConditions())
	{
		for (const FCompareFP& FPRegs : SelectCompareForms())
		{
			for (const FCMovFP& Regs : CMovFPForms())
			{
				const FString Form = FString::Printf(TEXT("%s %s [%s, %s] [%s, %s, %s]"), Name, Cond.Name, *FPName(FPRegs.Left), *FPName(FPRegs.Right), *FPName(Regs.Then), *FPName(Regs.Else), *FPName(Regs.Dst));
				TCompiledFunction<double(FloatType, FloatType, double, double)> Fn = CompileFramed<double(FloatType, FloatType, double, double)>("RunFCMovFP", [&](FMasm& Masm) {
					if (Regs.Dst != Regs.Then && Regs.Dst != Regs.Else)
					{
						EmitGarbage(Masm, Regs.Dst);
					}
					EmitParallelMoveDouble(Masm, {{FPArg(0, 0), FPRegs.Left}, {FPArg(1, 1), FPRegs.Right}});
					Emit(Masm, Cond.Cond, FPRegs.Left, FPRegs.Right, Regs.Then, Regs.Else, Regs.Dst);
					Masm.MoveDouble(Regs.Dst, FPReturnReg);
				});
				for (FloatType A : Values<FloatType>())
				{
					for (FloatType B : Values<FloatType>())
					{
						const FloatType EffectiveA = FPRegs.Left == FPRegs.Right ? B : A;
						ExpectBits(Test, Form + FmtArgsF(TEXT(""), EffectiveA, B), Fn(A, B, 111.0, 222.0), EvalDouble(Cond.Cond, EffectiveA, B) ? 111.0 : 222.0);
					}
				}
			}
		}
	}
}

// Select between FP registers on an integer compare or test: Emit(Masm, Cond, Left, Right, Then, Else, Dst) with
// Left and Right GPRs. Fn(L, R, Then, Else) returns Dst. Expected(Cond, L, R).
template <typename CondList, typename EmitFn, typename ExpectFn>
void RunIntCMovFP(FAutomationTestBase& Test, const TCHAR* Name, const CondList& Conds, EmitFn&& Emit, ExpectFn&& Expected)
{
	for (const auto& Cond : Conds)
	{
		for (const FCMovFP& Regs : CMovFPForms())
		{
			const FString Form = FString::Printf(TEXT("%s %s [%s, %s, %s]"), Name, Cond.Name, *FPName(Regs.Then), *FPName(Regs.Else), *FPName(Regs.Dst));
			TCompiledFunction<double(int64, int64, double, double)> Fn = CompileFramed<double(int64, int64, double, double)>("RunIntCMovFP", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{IntArg(0, 0), X86Registers::RBX}, {IntArg(1, 1), X86Registers::R12}});
				EmitParallelMoveDouble(Masm, {{FPArg(2, 0), X86Registers::XMM2}, {FPArg(3, 1), X86Registers::XMM3}});
				if (Regs.Dst != Regs.Then && Regs.Dst != Regs.Else)
				{
					EmitGarbage(Masm, Regs.Dst);
				}
				Emit(Masm, Cond.Cond, X86Registers::RBX, X86Registers::R12, Regs.Then, Regs.Else, Regs.Dst);
				Masm.MoveDouble(Regs.Dst, FPReturnReg);
			});
			for (int64 A : Int64Values())
			{
				for (int64 B : Int64Values())
				{
					ExpectBits(Test, Form + FmtArgs(TEXT(""), A, B), Fn(A, B, 111.0, 222.0), Expected(Cond.Cond, A, B) ? 111.0 : 222.0);
				}
			}
		}
	}
}

// Integer to floating point: Emit(Masm, SrcGPR, Dst); Ref(int64) -> FloatType.
template <typename FloatType, typename EmitFn, typename RefFn>
void RunIntToFloat(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (RegisterID Src : {X86Registers::RBX, X86Registers::R13})
	{
		for (FPRegisterID Dst : {X86Registers::XMM0, X86Registers::XMM9})
		{
			const FString Form = FString::Printf(TEXT("%s [%s -> %s]"), Name, *RegName(Src), *FPName(Dst));
			TCompiledFunction<FloatType(int64)> Fn = CompileFramed<FloatType(int64)>("RunIntToFloat", [&](FMasm& Masm) {
				EmitGarbage(Masm, Dst);
				Masm.Move(Arg0, Src);
				Emit(Masm, Src, Dst);
				Masm.MoveDouble(Dst, FPReturnReg);
			});
			for (int64 A : Int64Values())
			{
				ExpectBits(Test, Form + FmtArgs(TEXT(""), A), Fn(A), Ref(A));
			}
		}
	}
}

// Integer memory to floating point: Emit(Masm, FAddress, Dst); Ref(int64) -> FloatType.
template <typename FloatType, typename EmitFn, typename RefFn>
void RunIntMemToFloat(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	FMemoryBuffer Buffer;
	for (RegisterID Base : FPBaseRegisters())
	{
		for (int32 Offset : FPOffsets())
		{
			const FString Form = FormName(Name, Base, Offset);
			TCompiledFunction<FloatType(uint8*)> Fn = CompileFramed<FloatType(uint8*)>("RunIntMemToFloat", [&](FMasm& Masm) {
				EmitGarbage(Masm, X86Registers::XMM9);
				Masm.Move(Arg0, Base);
				Emit(Masm, Addr(Base, Offset), X86Registers::XMM9);
				Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
			});
			for (int64 A : Int64Values())
			{
				Buffer.Write<int64>(Offset, A);
				ExpectBits(Test, Form + FmtArgs(TEXT(""), A), Fn(Buffer.At(0)), Ref(A));
			}
		}
	}
}

// Floating point to integer: Emit(Masm, Src, DstGPR); Ref(FloatType) -> int64 (the full 64-bit register).
template <typename FloatType, typename EmitFn, typename RefFn>
void RunFloatToInt(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, RefFn&& Ref)
{
	for (FPRegisterID Src : {X86Registers::XMM0, X86Registers::XMM9})
	{
		for (RegisterID Dst : {X86Registers::RAX, X86Registers::R13})
		{
			const FString Form = FString::Printf(TEXT("%s [%s -> %s]"), Name, *FPName(Src), *RegName(Dst));
			TCompiledFunction<int64(FloatType)> Fn = CompileFramed<int64(FloatType)>("RunFloatToInt", [&](FMasm& Masm) {
				Masm.Move(Imm64(Garbage64), Dst);
				Masm.MoveDouble(FPArg0, Src);
				Emit(Masm, Src, Dst);
				Masm.Move(Dst, ReturnReg);
			});
			for (FloatType A : Values<FloatType>())
			{
				ExpectEq(Test, Form + FmtArgsF(TEXT(""), A), Fn(A), Ref(A));
			}
		}
	}
}

template <typename FloatType>
int64 TruncateToUint64(FloatType Value)
{
	const FloatType TwoPow63 = static_cast<FloatType>(9223372036854775808.0);
	const FloatType TwoPow64 = static_cast<FloatType>(18446744073709551616.0);
	if (!std::isnan(Value) && Value >= TwoPow63 && Value < TwoPow64)
	{
		return static_cast<int64>(static_cast<uint64>(Value));
	}
	return TruncateToInt64(Value);
}

template <typename FloatType>
FloatType Sqrt(FloatType Value)
{
	return std::sqrt(Value);
}
} // namespace

void FVerseVMMacroAssemblerFloatTestFixture::Define()
{
	Describe("Arithmetic", [this] {
		It("AddDouble forms", [this] {
			RunFSrcDst<double>(*this, TEXT("AddDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.AddDouble(S, D); }, [](double A, double B) { return A + B; });
			RunFOp1Op2Dst<double>(*this, TEXT("AddDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.AddDouble(A, B, D); }, [](double A, double B) { return A + B; });
			RunFMemDst<double>(*this, TEXT("AddDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.AddDouble(Mem, D); }, [](double A, double Mem) { return A + Mem; });
			RunFMemOp2Dst<double>(*this, TEXT("AddDouble(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op2, FPRegisterID D) { M.AddDouble(Mem, Op2, D); }, [](double Mem, double Op2) { return Mem + Op2; });
			RunFMemOp2Dst<double>(*this, TEXT("AddDouble(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op1, FPRegisterID D) { M.AddDouble(Op1, Mem, D); }, [](double Mem, double Op1) { return Op1 + Mem; });
			RunFIndexedOp2Dst<double>(*this, TEXT("AddDouble(FBaseIndex, Op2, Dst)"), [](FMasm& M, FBaseIndex Mem, FPRegisterID Op2, FPRegisterID D) { M.AddDouble(Mem, Op2, D); }, [](double Mem, double Op2) { return Mem + Op2; });
			FMemoryBuffer Buffer;
			TCompiledFunction<double(double)> AbsoluteFn = CompileFramed<double(double)>("AddDoubleAbsolute", [&](FMasm& Masm) {
				Masm.AddDouble(Absolute(Buffer.At(0)), FPArg0);
			});
			for (double A : DoubleValues())
			{
				for (double B : DoubleValues())
				{
					Buffer.Write<double>(0, B);
					ExpectBits(*this, FmtArgs(TEXT("AddDouble(FAbsoluteAddress, Dst)"), A, B), AbsoluteFn(A), A + B);
				}
			}
		});
		It("AddFloat forms", [this] {
			RunFSrcDst<float>(*this, TEXT("AddFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.AddFloat(S, D); }, [](float A, float B) { return A + B; });
			RunFOp1Op2Dst<float>(*this, TEXT("AddFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.AddFloat(A, B, D); }, [](float A, float B) { return A + B; });
			RunFMemDst<float>(*this, TEXT("AddFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.AddFloat(Mem, D); }, [](float A, float Mem) { return A + Mem; });
			RunFMemOp2Dst<float>(*this, TEXT("AddFloat(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op2, FPRegisterID D) { M.AddFloat(Mem, Op2, D); }, [](float Mem, float Op2) { return Mem + Op2; });
			RunFMemOp2Dst<float>(*this, TEXT("AddFloat(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op1, FPRegisterID D) { M.AddFloat(Op1, Mem, D); }, [](float Mem, float Op1) { return Op1 + Mem; });
			RunFIndexedOp2Dst<float>(*this, TEXT("AddFloat(FBaseIndex, Op2, Dst)"), [](FMasm& M, FBaseIndex Mem, FPRegisterID Op2, FPRegisterID D) { M.AddFloat(Mem, Op2, D); }, [](float Mem, float Op2) { return Mem + Op2; });
		});
		It("SubDouble and SubFloat forms", [this] {
			RunFSrcDst<double>(*this, TEXT("SubDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.SubDouble(S, D); }, [](double A, double B) { return A - B; });
			RunFOp1Op2Dst<double>(*this, TEXT("SubDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.SubDouble(A, B, D); }, [](double A, double B) { return A - B; });
			RunFMemDst<double>(*this, TEXT("SubDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.SubDouble(Mem, D); }, [](double A, double Mem) { return A - Mem; });
			RunFMemOp2Dst<double>(*this, TEXT("SubDouble(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op1, FPRegisterID D) { M.SubDouble(Op1, Mem, D); }, [](double Mem, double Op1) { return Op1 - Mem; });
			RunFIndexedOp2Dst<double>(*this, TEXT("SubDouble(Op1, FBaseIndex, Dst)"), [](FMasm& M, FBaseIndex Mem, FPRegisterID Op1, FPRegisterID D) { M.SubDouble(Op1, Mem, D); }, [](double Mem, double Op1) { return Op1 - Mem; });
			RunFSrcDst<float>(*this, TEXT("SubFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.SubFloat(S, D); }, [](float A, float B) { return A - B; });
			RunFOp1Op2Dst<float>(*this, TEXT("SubFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.SubFloat(A, B, D); }, [](float A, float B) { return A - B; });
			RunFMemDst<float>(*this, TEXT("SubFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.SubFloat(Mem, D); }, [](float A, float Mem) { return A - Mem; });
			RunFMemOp2Dst<float>(*this, TEXT("SubFloat(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op1, FPRegisterID D) { M.SubFloat(Op1, Mem, D); }, [](float Mem, float Op1) { return Op1 - Mem; });
			RunFIndexedOp2Dst<float>(*this, TEXT("SubFloat(Op1, FBaseIndex, Dst)"), [](FMasm& M, FBaseIndex Mem, FPRegisterID Op1, FPRegisterID D) { M.SubFloat(Op1, Mem, D); }, [](float Mem, float Op1) { return Op1 - Mem; });
		});
		It("MulDouble and MulFloat forms", [this] {
			RunFSrcDst<double>(*this, TEXT("MulDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.MulDouble(S, D); }, [](double A, double B) { return A * B; });
			RunFOp1Op2Dst<double>(*this, TEXT("MulDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.MulDouble(A, B, D); }, [](double A, double B) { return A * B; });
			RunFMemDst<double>(*this, TEXT("MulDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.MulDouble(Mem, D); }, [](double A, double Mem) { return A * Mem; });
			RunFMemOp2Dst<double>(*this, TEXT("MulDouble(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op2, FPRegisterID D) { M.MulDouble(Mem, Op2, D); }, [](double Mem, double Op2) { return Mem * Op2; });
			RunFMemOp2Dst<double>(*this, TEXT("MulDouble(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op1, FPRegisterID D) { M.MulDouble(Op1, Mem, D); }, [](double Mem, double Op1) { return Op1 * Mem; });
			RunFIndexedOp2Dst<double>(*this, TEXT("MulDouble(FBaseIndex, Op2, Dst)"), [](FMasm& M, FBaseIndex Mem, FPRegisterID Op2, FPRegisterID D) { M.MulDouble(Mem, Op2, D); }, [](double Mem, double Op2) { return Mem * Op2; });
			RunFSrcDst<float>(*this, TEXT("MulFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.MulFloat(S, D); }, [](float A, float B) { return A * B; });
			RunFOp1Op2Dst<float>(*this, TEXT("MulFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.MulFloat(A, B, D); }, [](float A, float B) { return A * B; });
			RunFMemDst<float>(*this, TEXT("MulFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.MulFloat(Mem, D); }, [](float A, float Mem) { return A * Mem; });
			RunFMemOp2Dst<float>(*this, TEXT("MulFloat(Mem, Op2, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op2, FPRegisterID D) { M.MulFloat(Mem, Op2, D); }, [](float Mem, float Op2) { return Mem * Op2; });
			RunFMemOp2Dst<float>(*this, TEXT("MulFloat(Op1, Mem, Dst)"), [](FMasm& M, FAddress Mem, FPRegisterID Op1, FPRegisterID D) { M.MulFloat(Op1, Mem, D); }, [](float Mem, float Op1) { return Op1 * Mem; });
			RunFIndexedOp2Dst<float>(*this, TEXT("MulFloat(FBaseIndex, Op2, Dst)"), [](FMasm& M, FBaseIndex Mem, FPRegisterID Op2, FPRegisterID D) { M.MulFloat(Mem, Op2, D); }, [](float Mem, float Op2) { return Mem * Op2; });
		});
		It("DivDouble and DivFloat forms", [this] {
			RunFSrcDst<double>(*this, TEXT("DivDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.DivDouble(S, D); }, [](double A, double B) { return A / B; });
			RunFOp1Op2Dst<double>(*this, TEXT("DivDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.DivDouble(A, B, D); }, [](double A, double B) { return A / B; });
			RunFMemDst<double>(*this, TEXT("DivDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.DivDouble(Mem, D); }, [](double A, double Mem) { return A / Mem; });
			RunFSrcDst<float>(*this, TEXT("DivFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.DivFloat(S, D); }, [](float A, float B) { return A / B; });
			RunFOp1Op2Dst<float>(*this, TEXT("DivFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.DivFloat(A, B, D); }, [](float A, float B) { return A / B; });
			RunFMemDst<float>(*this, TEXT("DivFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.DivFloat(Mem, D); }, [](float A, float Mem) { return A / Mem; });
		});
		It("bitwise And/Or/Xor on doubles and floats", [this] {
			RunFSrcDst<double>(*this, TEXT("AndDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.AndDouble(S, D); }, [](double A, double B) { return DoubleFromBits(BitsOf(A) & BitsOf(B)); });
			RunFOp1Op2Dst<double>(*this, TEXT("AndDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.AndDouble(A, B, D); }, [](double A, double B) { return DoubleFromBits(BitsOf(A) & BitsOf(B)); });
			RunFSrcDst<double>(*this, TEXT("OrDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.OrDouble(S, D); }, [](double A, double B) { return DoubleFromBits(BitsOf(A) | BitsOf(B)); });
			RunFOp1Op2Dst<double>(*this, TEXT("OrDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.OrDouble(A, B, D); }, [](double A, double B) { return DoubleFromBits(BitsOf(A) | BitsOf(B)); });
			RunFSrcDst<double>(*this, TEXT("XorDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.XorDouble(S, D); }, [](double A, double B) { return DoubleFromBits(BitsOf(A) ^ BitsOf(B)); });
			RunFOp1Op2Dst<double>(*this, TEXT("XorDouble"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.XorDouble(A, B, D); }, [](double A, double B) { return DoubleFromBits(BitsOf(A) ^ BitsOf(B)); });
			RunFSrcDst<float>(*this, TEXT("AndFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.AndFloat(S, D); }, [](float A, float B) { return FloatFromBits(BitsOf(A) & BitsOf(B)); });
			RunFOp1Op2Dst<float>(*this, TEXT("AndFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.AndFloat(A, B, D); }, [](float A, float B) { return FloatFromBits(BitsOf(A) & BitsOf(B)); });
			RunFSrcDst<float>(*this, TEXT("OrFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.OrFloat(S, D); }, [](float A, float B) { return FloatFromBits(BitsOf(A) | BitsOf(B)); });
			RunFOp1Op2Dst<float>(*this, TEXT("OrFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.OrFloat(A, B, D); }, [](float A, float B) { return FloatFromBits(BitsOf(A) | BitsOf(B)); });
			RunFSrcDst<float>(*this, TEXT("XorFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.XorFloat(S, D); }, [](float A, float B) { return FloatFromBits(BitsOf(A) ^ BitsOf(B)); });
			RunFOp1Op2Dst<float>(*this, TEXT("XorFloat"), [](FMasm& M, FPRegisterID A, FPRegisterID B, FPRegisterID D) { M.XorFloat(A, B, D); }, [](float A, float B) { return FloatFromBits(BitsOf(A) ^ BitsOf(B)); });
		});
		It("Sqrt and Abs and Negate", [this] {
			RunFUnary<double>(*this, TEXT("SqrtDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.SqrtDouble(S, D); }, [](double A) { return Sqrt(A); });
			RunFUnaryMem<double>(*this, TEXT("SqrtDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.SqrtDouble(Mem, D); }, [](double A) { return Sqrt(A); });
			RunFUnary<float>(*this, TEXT("SqrtFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.SqrtFloat(S, D); }, [](float A) { return Sqrt(A); });
			RunFUnaryMem<float>(*this, TEXT("SqrtFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.SqrtFloat(Mem, D); }, [](float A) { return Sqrt(A); });
			RunFUnary<double>(*this, TEXT("AbsDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.AbsDouble(S, D); }, [](double A) { return std::fabs(A); });
			RunFUnary<float>(*this, TEXT("AbsFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.AbsFloat(S, D); }, [](float A) { return std::fabs(A); });
			RunFUnary<double>(*this, TEXT("NegateDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.NegateDouble(S, D); }, [](double A) { return -A; });
			RunFUnary<float>(*this, TEXT("NegateFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.NegateFloat(S, D); }, [](float A) { return -A; });
			RunFUnary<double>(*this, TEXT("MoveDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.MoveDouble(S, D); }, [](double A) { return A; });
		});
		It("rounding", [this] {
			if (!FMasm::SupportsFloatingPointRounding())
			{
				AddInfo(TEXT("host CPU has no SSE4.1; skipping"));
				return;
			}
			RunFUnary<double>(*this, TEXT("CeilDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.CeilDouble(S, D); }, [](double A) { return std::ceil(A); });
			RunFUnaryMem<double>(*this, TEXT("CeilDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.CeilDouble(Mem, D); }, [](double A) { return std::ceil(A); });
			RunFUnary<float>(*this, TEXT("CeilFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.CeilFloat(S, D); }, [](float A) { return std::ceil(A); });
			RunFUnaryMem<float>(*this, TEXT("CeilFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.CeilFloat(Mem, D); }, [](float A) { return std::ceil(A); });
			RunFUnary<double>(*this, TEXT("FloorDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.FloorDouble(S, D); }, [](double A) { return std::floor(A); });
			RunFUnaryMem<double>(*this, TEXT("FloorDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.FloorDouble(Mem, D); }, [](double A) { return std::floor(A); });
			RunFUnary<float>(*this, TEXT("FloorFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.FloorFloat(S, D); }, [](float A) { return std::floor(A); });
			RunFUnaryMem<float>(*this, TEXT("FloorFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.FloorFloat(Mem, D); }, [](float A) { return std::floor(A); });
			RunFUnary<double>(*this, TEXT("TruncDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.TruncDouble(S, D); }, [](double A) { return std::trunc(A); });
			RunFUnaryMem<double>(*this, TEXT("TruncDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.TruncDouble(Mem, D); }, [](double A) { return std::trunc(A); });
			RunFUnary<float>(*this, TEXT("TruncFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.TruncFloat(S, D); }, [](float A) { return std::trunc(A); });
			RunFUnaryMem<float>(*this, TEXT("TruncFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.TruncFloat(Mem, D); }, [](float A) { return std::trunc(A); });
			RunFUnary<double>(*this, TEXT("RoundTowardZeroDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.RoundTowardZeroDouble(S, D); }, [](double A) { return std::trunc(A); });
			RunFUnaryMem<double>(*this, TEXT("RoundTowardZeroDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.RoundTowardZeroDouble(Mem, D); }, [](double A) { return std::trunc(A); });
			RunFUnary<float>(*this, TEXT("RoundTowardZeroFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.RoundTowardZeroFloat(S, D); }, [](float A) { return std::trunc(A); });
			RunFUnaryMem<float>(*this, TEXT("RoundTowardZeroFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.RoundTowardZeroFloat(Mem, D); }, [](float A) { return std::trunc(A); });
			RunFUnary<double>(*this, TEXT("RoundTowardNearestIntDouble"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.RoundTowardNearestIntDouble(S, D); }, [](double A) { return std::nearbyint(A); });
			RunFUnary<float>(*this, TEXT("RoundTowardNearestIntFloat"), [](FMasm& M, FPRegisterID S, FPRegisterID D) { M.RoundTowardNearestIntFloat(S, D); }, [](float A) { return std::nearbyint(A); });
		});
	});

	Describe("Compares, branches and conditional moves", [this] {
		It("CompareDouble and CompareFloat", [this] {
			RunFCompare<double>(*this, TEXT("CompareDouble"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, RegisterID D) { M.CompareDouble(C, L, R, D); });
			RunFCompare<float>(*this, TEXT("CompareFloat"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, RegisterID D) { M.CompareFloat(C, L, R, D); });
		});
		It("BranchDouble and BranchFloat", [this] {
			RunFBranch<double>(*this, TEXT("BranchDouble"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R) { return M.BranchDouble(C, L, R); });
			RunFBranch<float>(*this, TEXT("BranchFloat"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R) { return M.BranchFloat(C, L, R); });
		});
		It("BranchDoubleNonZero and BranchDoubleZeroOrNaN", [this] {
			for (FPRegisterID Scratch : {X86Registers::XMM1, X86Registers::XMM10})
			{
				TCompiledFunction<int64(double)> NonZero = CompileFramed<int64(double)>("BranchDoubleNonZero", [&](FMasm& Masm) {
					FMasm::FJump Taken = Masm.BranchDoubleNonZero(FPArg0, Scratch);
					Masm.Move(Imm32(0), ReturnReg);
					FMasm::FJump Done = Masm.Jump();
					Taken.Link(Masm);
					Masm.Move(Imm32(1), ReturnReg);
					Done.Link(Masm);
				});
				TCompiledFunction<int64(double)> ZeroOrNaN = CompileFramed<int64(double)>("BranchDoubleZeroOrNaN", [&](FMasm& Masm) {
					FMasm::FJump Taken = Masm.BranchDoubleZeroOrNaN(FPArg0, Scratch);
					Masm.Move(Imm32(0), ReturnReg);
					FMasm::FJump Done = Masm.Jump();
					Taken.Link(Masm);
					Masm.Move(Imm32(1), ReturnReg);
					Done.Link(Masm);
				});
				for (double A : DoubleValues())
				{
					const bool bZeroOrNaN = A == 0.0 || std::isnan(A);
					ExpectEq(*this, FmtArgs(TEXT("BranchDoubleNonZero"), A), NonZero(A), bZeroOrNaN ? 0 : 1);
					ExpectEq(*this, FmtArgs(TEXT("BranchDoubleZeroOrNaN"), A), ZeroOrNaN(A), bZeroOrNaN ? 1 : 0);
				}
			}
		});
		It("MoveConditionallyDouble and MoveConditionallyFloat", [this] {
			RunFCMov<double>(*this, TEXT("MoveConditionallyDouble(Then, Else, Dst)"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionallyDouble(C, L, R, T, E, D); });
			RunFCMov<double>(*this, TEXT("MoveConditionallyDouble(Src, Dst)"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, RegisterID T, RegisterID E, RegisterID D) {
				if (D != T)
				{
					M.Move(E, D);
					M.MoveConditionallyDouble(C, L, R, T, D);
				}
				else
				{
					// Dst aliases Then: select with the inverted condition from Else into a copy.
					M.Move(T, X86Registers::R10);
					M.Move(E, D);
					M.MoveConditionallyDouble(C, L, R, X86Registers::R10, D);
				}
			});
			RunFCMov<float>(*this, TEXT("MoveConditionallyFloat(Then, Else, Dst)"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, RegisterID T, RegisterID E, RegisterID D) { M.MoveConditionallyFloat(C, L, R, T, E, D); });
			RunFCMov<float>(*this, TEXT("MoveConditionallyFloat(Src, Dst)"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, RegisterID T, RegisterID E, RegisterID D) {
				M.Move(T, X86Registers::R10);
				M.Move(E, D);
				M.MoveConditionallyFloat(C, L, R, X86Registers::R10, D);
			});
		});
		It("MoveDoubleConditionallyDouble and MoveDoubleConditionallyFloat", [this] {
			RunFCMovFP<double>(*this, TEXT("MoveDoubleConditionallyDouble"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionallyDouble(C, L, R, T, E, D); });
			RunFCMovFP<float>(*this, TEXT("MoveDoubleConditionallyFloat"), [](FMasm& M, EDoubleCondition C, FPRegisterID L, FPRegisterID R, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionallyFloat(C, L, R, T, E, D); });
		});
		It("MoveDoubleConditionally32/64 and MoveDoubleConditionallyTest32/64", [this] {
			RunIntCMovFP(*this, TEXT("MoveDoubleConditionally32(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, RegisterID L, RegisterID R, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionally32(C, L, R, T, E, D); }, [](ERelationalCondition C, int64 A, int64 B) { return EvalRelational(C, A, B, 32); });
			RunIntCMovFP(*this, TEXT("MoveDoubleConditionally64(Reg, Reg)"), RelationalConditions(), [](FMasm& M, ERelationalCondition C, RegisterID L, RegisterID R, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionally64(C, L, R, T, E, D); }, [](ERelationalCondition C, int64 A, int64 B) { return EvalRelational(C, A, B, 64); });
			RunIntCMovFP(*this, TEXT("MoveDoubleConditionallyTest32(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, RegisterID L, RegisterID R, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionallyTest32(C, L, R, T, E, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, FlagsAfterLogic32(static_cast<uint32>(A) & static_cast<uint32>(B))); });
			RunIntCMovFP(*this, TEXT("MoveDoubleConditionallyTest64(Reg, Reg)"), TestResultConditions(), [](FMasm& M, EResultCondition C, RegisterID L, RegisterID R, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionallyTest64(C, L, R, T, E, D); }, [](EResultCondition C, int64 A, int64 B) { return EvalResult(C, FlagsAfterLogic64(static_cast<uint64>(A) & static_cast<uint64>(B))); });
			for (int32 Imm : {0, 1, -1, 0x7fffffff, 0x100})
			{
				RunIntCMovFP(*this, *FString::Printf(TEXT("MoveDoubleConditionally32(Reg, Imm %d)"), Imm), RelationalConditions(), [Imm](FMasm& M, ERelationalCondition C, RegisterID L, RegisterID, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionally32(C, L, Imm32(Imm), T, E, D); }, [Imm](ERelationalCondition C, int64 A, int64) { return EvalRelational(C, A, Imm, 32); });
				RunIntCMovFP(*this, *FString::Printf(TEXT("MoveDoubleConditionally64(Reg, Imm %d)"), Imm), RelationalConditions(), [Imm](FMasm& M, ERelationalCondition C, RegisterID L, RegisterID, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionally64(C, L, Imm32(Imm), T, E, D); }, [Imm](ERelationalCondition C, int64 A, int64) { return EvalRelational(C, A, Imm, 64); });
				RunIntCMovFP(*this, *FString::Printf(TEXT("MoveDoubleConditionallyTest32(Reg, Mask %d)"), Imm), ZeroResultConditions(), [Imm](FMasm& M, EResultCondition C, RegisterID L, RegisterID, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionallyTest32(C, L, Imm32(Imm), T, E, D); }, [Imm](EResultCondition C, int64 A, int64) { return EvalResult(C, FlagsAfterLogic32(static_cast<uint32>(A) & static_cast<uint32>(Imm))); });
				RunIntCMovFP(*this, *FString::Printf(TEXT("MoveDoubleConditionallyTest64(Reg, Mask %d)"), Imm), TestResultConditions(), [Imm](FMasm& M, EResultCondition C, RegisterID L, RegisterID, FPRegisterID T, FPRegisterID E, FPRegisterID D) { M.MoveDoubleConditionallyTest64(C, L, Imm32(Imm), T, E, D); }, [Imm](EResultCondition C, int64 A, int64) { return EvalResult(C, FlagsAfterLogic64(static_cast<uint64>(A) & static_cast<uint64>(static_cast<int64>(Imm)))); });
			}
		});
	});

	Describe("Conversions", [this] {
		It("integer to double and float", [this] {
			RunIntToFloat<double>(*this, TEXT("ConvertInt32ToDouble"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertInt32ToDouble(S, D); }, [](int64 A) { return static_cast<double>(static_cast<int32>(A)); });
			RunIntMemToFloat<double>(*this, TEXT("ConvertInt32ToDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.ConvertInt32ToDouble(Mem, D); }, [](int64 A) { return static_cast<double>(static_cast<int32>(A)); });
			RunIntToFloat<float>(*this, TEXT("ConvertInt32ToFloat"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertInt32ToFloat(S, D); }, [](int64 A) { return static_cast<float>(static_cast<int32>(A)); });
			RunIntMemToFloat<float>(*this, TEXT("ConvertInt32ToFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.ConvertInt32ToFloat(Mem, D); }, [](int64 A) { return static_cast<float>(static_cast<int32>(A)); });
			RunIntToFloat<double>(*this, TEXT("ConvertUInt32ToDouble"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertUInt32ToDouble(S, D); }, [](int64 A) { return static_cast<double>(static_cast<uint32>(A)); });
			RunIntToFloat<float>(*this, TEXT("ConvertUInt32ToFloat"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertUInt32ToFloat(S, D); }, [](int64 A) { return static_cast<float>(static_cast<uint32>(A)); });
			RunIntToFloat<double>(*this, TEXT("ConvertInt64ToDouble"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertInt64ToDouble(S, D); }, [](int64 A) { return static_cast<double>(A); });
			RunIntMemToFloat<double>(*this, TEXT("ConvertInt64ToDouble"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.ConvertInt64ToDouble(Mem, D); }, [](int64 A) { return static_cast<double>(A); });
			RunIntToFloat<float>(*this, TEXT("ConvertInt64ToFloat"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertInt64ToFloat(S, D); }, [](int64 A) { return static_cast<float>(A); });
			RunIntMemToFloat<float>(*this, TEXT("ConvertInt64ToFloat"), [](FMasm& M, FAddress Mem, FPRegisterID D) { M.ConvertInt64ToFloat(Mem, D); }, [](int64 A) { return static_cast<float>(A); });
			RunIntToFloat<double>(*this, TEXT("ConvertUInt64ToDouble scratch != src"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertUInt64ToDouble(S, D, X86Registers::R14); }, [](int64 A) { return static_cast<double>(static_cast<uint64>(A)); });
			RunIntToFloat<double>(*this, TEXT("ConvertUInt64ToDouble scratch == src"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertUInt64ToDouble(S, D, S); }, [](int64 A) { return static_cast<double>(static_cast<uint64>(A)); });
			RunIntToFloat<float>(*this, TEXT("ConvertUInt64ToFloat scratch != src"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertUInt64ToFloat(S, D, X86Registers::R14); }, [](int64 A) { return static_cast<float>(static_cast<uint64>(A)); });
			RunIntToFloat<float>(*this, TEXT("ConvertUInt64ToFloat scratch == src"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.ConvertUInt64ToFloat(S, D, S); }, [](int64 A) { return static_cast<float>(static_cast<uint64>(A)); });
			for (int32 Imm : Imm32Values())
			{
				TCompiledFunction<double()> Fn = CompileFramed<double()>("ConvertInt32ToDoubleImm", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.ConvertInt32ToDouble(Imm32(Imm), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				ExpectBits(*this, FString::Printf(TEXT("ConvertInt32ToDouble(Imm 0x%x)"), static_cast<uint32>(Imm)), Fn(), static_cast<double>(Imm));
			}
		});
		It("truncations to int32 and int64", [this] {
			RunFloatToInt<double>(*this, TEXT("TruncateDoubleToInt32"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.TruncateDoubleToInt32(S, D); }, [](double A) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(TruncateToInt32(A)))); });
			RunFloatToInt<double>(*this, TEXT("TruncateDoubleToUint32"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.TruncateDoubleToUint32(S, D); }, [](double A) { return TruncateToInt64(A); });
			RunFloatToInt<double>(*this, TEXT("TruncateDoubleToInt64"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.TruncateDoubleToInt64(S, D); }, [](double A) { return TruncateToInt64(A); });
			RunFloatToInt<float>(*this, TEXT("TruncateFloatToInt32"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.TruncateFloatToInt32(S, D); }, [](float A) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(TruncateToInt32(A)))); });
			RunFloatToInt<float>(*this, TEXT("TruncateFloatToUint32"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.TruncateFloatToUint32(S, D); }, [](float A) { return TruncateToInt64(A); });
			RunFloatToInt<float>(*this, TEXT("TruncateFloatToInt64"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.TruncateFloatToInt64(S, D); }, [](float A) { return TruncateToInt64(A); });
		});
		It("truncations to uint64", [this] {
			for (bool bScratchIsSrc : {false, true})
			{
				RunFloatToInt<double>(*this, bScratchIsSrc ? TEXT("TruncateDoubleToUint64 scratch == src") : TEXT("TruncateDoubleToUint64"), [bScratchIsSrc](FMasm& M, FPRegisterID S, RegisterID D) {
					M.Move64ToDouble(Imm64(0x43E0000000000000ll), X86Registers::XMM10);
					M.TruncateDoubleToUint64(S, D, bScratchIsSrc ? S : X86Registers::XMM11, X86Registers::XMM10); }, [](double A) { return TruncateToUint64(A); });
				RunFloatToInt<float>(*this, bScratchIsSrc ? TEXT("TruncateFloatToUint64 scratch == src") : TEXT("TruncateFloatToUint64"), [bScratchIsSrc](FMasm& M, FPRegisterID S, RegisterID D) {
					M.Move32ToFloat(Imm32(0x5f000000), X86Registers::XMM10);
					M.TruncateFloatToUint64(S, D, bScratchIsSrc ? S : X86Registers::XMM11, X86Registers::XMM10); }, [](float A) { return TruncateToUint64(A); });
			}
		});
		It("BranchTruncateDoubleToInt32 and BranchConvertDoubleToInt32", [this] {
			for (FMasm::EBranchTruncateType Type : {FMasm::BranchIfTruncateFailed, FMasm::BranchIfTruncateSuccessful})
			{
				TCompiledFunction<int64(double, int32*)> Fn = CompileFramed<int64(double, int32*)>("BranchTruncateDoubleToInt32", [&](FMasm& Masm) {
					Masm.Move(IntArg(1, 0), X86Registers::RBX);
					FMasm::FJump Taken = Masm.BranchTruncateDoubleToInt32(FPArg(0, 0), X86Registers::R12, Type);
					Masm.Move(Imm32(0), ReturnReg);
					FMasm::FJump Done = Masm.Jump();
					Taken.Link(Masm);
					Masm.Move(Imm32(1), ReturnReg);
					Done.Link(Masm);
					Masm.Store32(X86Registers::R12, Addr(X86Registers::RBX));
				});
				for (double A : DoubleValues())
				{
					int32 Out = 0;
					const int32 Truncated = TruncateToInt32(A);
					const bool bFailed = Truncated == std::numeric_limits<int32>::min();
					ExpectEq(*this, FmtArgs(Type == FMasm::BranchIfTruncateFailed ? TEXT("BranchIfTruncateFailed") : TEXT("BranchIfTruncateSuccessful"), A), Fn(A, &Out), (Type == FMasm::BranchIfTruncateFailed ? bFailed : !bFailed) ? 1 : 0);
					ExpectEq(*this, FmtArgs(TEXT("BranchTruncateDoubleToInt32 value"), A), Out, Truncated);
				}
			}
			for (bool bNegZeroCheck : {true, false})
			{
				TCompiledFunction<int64(double)> Fn = CompileFramed<int64(double)>("BranchConvertDoubleToInt32", [&](FMasm& Masm) {
					FMasm::FJumpList Failures;
					Masm.BranchConvertDoubleToInt32(FPArg0, X86Registers::R12, Failures, X86Registers::XMM9, bNegZeroCheck);
					Masm.Move(X86Registers::R12, ReturnReg);
					FMasm::FJump Done = Masm.Jump();
					Failures.Link(Masm);
					Masm.Move(Imm64(-1), ReturnReg);
					Done.Link(Masm);
				});
				for (double A : DoubleValues())
				{
					const int32 Truncated = TruncateToInt32(A);
					const bool bIntegral = !std::isnan(A) && static_cast<double>(Truncated) == A;
					const bool bNegZero = A == 0.0 && std::signbit(A);
					const bool bSuccess = bIntegral && !(bNegZeroCheck && bNegZero);
					ExpectEq(*this, FmtArgs(bNegZeroCheck ? TEXT("BranchConvertDoubleToInt32 negzero") : TEXT("BranchConvertDoubleToInt32"), A), Fn(A), bSuccess ? static_cast<int64>(ZeroExtend32(static_cast<uint32>(Truncated))) : -1);
				}
			}
		});
		It("double and float precision conversions", [this] {
			for (RegisterID Base : FPBaseRegisters())
			{
				FMemoryBuffer Buffer;
				TCompiledFunction<float(uint8*)> ToFloat = CompileFramed<float(uint8*)>("ConvertDoubleToFloatMem", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.Move(Arg0, Base);
					Masm.ConvertDoubleToFloat(Addr(Base, 16), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				TCompiledFunction<float(double)> ToFloatReg = CompileFramed<float(double)>("ConvertDoubleToFloatReg", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.ConvertDoubleToFloat(FPArg0, X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				TCompiledFunction<double(uint8*)> ToDouble = CompileFramed<double(uint8*)>("ConvertFloatToDoubleMem", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.Move(Arg0, Base);
					Masm.ConvertFloatToDouble(Addr(Base, 16), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				TCompiledFunction<double(float)> ToDoubleReg = CompileFramed<double(float)>("ConvertFloatToDoubleReg", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.ConvertFloatToDouble(FPArg0, X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				for (double A : DoubleValues())
				{
					Buffer.Write<double>(16, A);
					ExpectBits(*this, FmtArgs(TEXT("ConvertDoubleToFloat(FAddress)"), A), ToFloat(Buffer.At(0)), static_cast<float>(A));
					ExpectBits(*this, FmtArgs(TEXT("ConvertDoubleToFloat(Reg)"), A), ToFloatReg(A), static_cast<float>(A));
				}
				for (float A : FloatValues())
				{
					Buffer.Write<float>(16, A);
					ExpectBits(*this, FmtArgsF(TEXT("ConvertFloatToDouble(FAddress)"), A), ToDouble(Buffer.At(0)), static_cast<double>(A));
					ExpectBits(*this, FmtArgsF(TEXT("ConvertFloatToDouble(Reg)"), A), ToDoubleReg(A), static_cast<double>(A));
				}
			}
		});
	});

	Describe("SSE moves, loads and stores", [this] {
		It("Move32ToFloat and MoveFloatTo32 and Move64ToDouble and MoveDoubleTo64 and MoveZero", [this] {
			RunIntToFloat<float>(*this, TEXT("Move32ToFloat"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.Move32ToFloat(S, D); }, [](int64 A) { return FloatFromBits(static_cast<int32>(A)); });
			RunIntToFloat<double>(*this, TEXT("Move64ToDouble"), [](FMasm& M, RegisterID S, FPRegisterID D) { M.Move64ToDouble(S, D); }, [](int64 A) { return DoubleFromBits(A); });
			RunFloatToInt<float>(*this, TEXT("MoveFloatTo32"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.MoveFloatTo32(S, D); }, [](float A) { return static_cast<int64>(ZeroExtend32(static_cast<uint32>(BitsOf(A)))); });
			RunFloatToInt<double>(*this, TEXT("MoveDoubleTo64"), [](FMasm& M, FPRegisterID S, RegisterID D) { M.MoveDoubleTo64(S, D); }, [](double A) { return BitsOf(A); });
			for (int32 Imm : Imm32Values())
			{
				TCompiledFunction<float()> Fn = CompileFramed<float()>("Move32ToFloatImm", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.Move32ToFloat(Imm32(Imm), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				ExpectBits(*this, FString::Printf(TEXT("Move32ToFloat(Imm 0x%x)"), static_cast<uint32>(Imm)), Fn(), FloatFromBits(Imm));
			}
			for (int64 Imm : Imm64Values())
			{
				TCompiledFunction<double()> Fn = CompileFramed<double()>("Move64ToDoubleImm", [&](FMasm& Masm) {
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.Move64ToDouble(Imm64(Imm), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				ExpectBits(*this, FString::Printf(TEXT("Move64ToDouble(Imm 0x%llx)"), static_cast<uint64>(Imm)), Fn(), DoubleFromBits(Imm));
			}
			TCompiledFunction<double()> Zero = CompileFramed<double()>("MoveZeroToDouble", [](FMasm& Masm) {
				EmitGarbage(Masm, X86Registers::XMM0);
				Masm.MoveZeroToDouble(X86Registers::XMM0);
			});
			TCompiledFunction<float()> ZeroF = CompileFramed<float()>("MoveZeroToFloat", [](FMasm& Masm) {
				EmitGarbage(Masm, X86Registers::XMM0);
				Masm.MoveZeroToFloat(X86Registers::XMM0);
			});
			ExpectBits(*this, TEXT("MoveZeroToDouble"), Zero(), 0.0);
			ExpectBits(*this, TEXT("MoveZeroToFloat"), ZeroF(), 0.0f);
		});
		It("SwapDouble", [this] {
			for (const FTwoFP& Regs : TwoFPForms())
			{
				TCompiledFunction<double(double, double, double*)> Fn = CompileFramed<double(double, double, double*)>("SwapDouble", [&](FMasm& Masm) {
					EmitParallelMoveDouble(Masm, {{FPArg(0, 0), Regs.Dst}, {FPArg(1, 1), Regs.Src}});
					Masm.SwapDouble(Regs.Src, Regs.Dst);
					Masm.Move(IntArg(2, 0), X86Registers::RBX);
					Masm.StoreDouble(Regs.Src, Addr(X86Registers::RBX));
					Masm.MoveDouble(Regs.Dst, FPReturnReg);
				});
				double SrcAfter = 0.0;
				const double DstAfter = Fn(1.5, -2.25, &SrcAfter);
				if (Regs.Src == Regs.Dst)
				{
					ExpectBits(*this, TEXT("SwapDouble same"), DstAfter, -2.25);
				}
				else
				{
					ExpectBits(*this, TEXT("SwapDouble dst"), DstAfter, -2.25);
					ExpectBits(*this, TEXT("SwapDouble src"), SrcAfter, 1.5);
				}
			}
		});
		It("LoadDouble and LoadFloat and StoreDouble and StoreFloat", [this] {
			FMemoryBuffer Buffer;
			for (EScale Scale : AllScales())
			{
				const int32 Offset = 32;
				const int64 Index = 5;
				TCompiledFunction<double(uint8*, int64)> LoadD = CompileFramed<double(uint8*, int64)>("LoadDouble", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}});
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.LoadDouble(Indexed(X86Registers::RBX, X86Registers::R12, Scale, Offset), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				TCompiledFunction<float(uint8*, int64)> LoadF = CompileFramed<float(uint8*, int64)>("LoadFloat", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}});
					EmitGarbage(Masm, X86Registers::XMM9);
					Masm.LoadFloat(Indexed(X86Registers::RBX, X86Registers::R12, Scale, Offset), X86Registers::XMM9);
					Masm.MoveDouble(X86Registers::XMM9, FPReturnReg);
				});
				TCompiledFunction<void(double, uint8*, int64)> StoreD = CompileFramed<void(double, uint8*, int64)>("StoreDouble", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{IntArg(1, 0), X86Registers::RBX}, {IntArg(2, 1), X86Registers::R12}});
					Masm.StoreDouble(FPArg(0, 0), Indexed(X86Registers::RBX, X86Registers::R12, Scale, Offset));
				});
				TCompiledFunction<void(float, uint8*, int64)> StoreF = CompileFramed<void(float, uint8*, int64)>("StoreFloat", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{IntArg(1, 0), X86Registers::RBX}, {IntArg(2, 1), X86Registers::R12}});
					Masm.StoreFloat(FPArg(0, 0), Indexed(X86Registers::RBX, X86Registers::R12, Scale, Offset));
				});
				uint8* Base = Buffer.At(0) - Index * ScaleBytes(Scale);
				for (double A : DoubleValues())
				{
					Buffer.Write<double>(Offset, A);
					ExpectBits(*this, FmtArgs(TEXT("LoadDouble(FBaseIndex)"), A), LoadD(Base, Index), A);
					Buffer.Fill();
					StoreD(A, Base, Index);
					ExpectBits(*this, FmtArgs(TEXT("StoreDouble(FBaseIndex)"), A), Buffer.Read<double>(Offset), A);
					ExpectTrue(*this, FmtArgs(TEXT("StoreDouble neighbours"), A), Buffer.OthersUntouched(Offset, 8));
				}
				for (float A : FloatValues())
				{
					Buffer.Write<float>(Offset, A);
					ExpectBits(*this, FmtArgsF(TEXT("LoadFloat(FBaseIndex)"), A), LoadF(Base, Index), A);
					Buffer.Fill();
					StoreF(A, Base, Index);
					ExpectBits(*this, FmtArgsF(TEXT("StoreFloat(FBaseIndex)"), A), Buffer.Read<float>(Offset), A);
					ExpectTrue(*this, FmtArgsF(TEXT("StoreFloat neighbours"), A), Buffer.OthersUntouched(Offset, 4));
				}
			}
			for (RegisterID Base : FPBaseRegisters())
			{
				for (int32 Offset : FPOffsets())
				{
					TCompiledFunction<double(uint8*)> LoadD = CompileFramed<double(uint8*)>("LoadDoubleAddr", [&](FMasm& Masm) {
						Masm.Move(Arg0, Base);
						Masm.LoadDouble(Addr(Base, Offset), X86Registers::XMM0);
					});
					TCompiledFunction<float(uint8*)> LoadF = CompileFramed<float(uint8*)>("LoadFloatAddr", [&](FMasm& Masm) {
						Masm.Move(Arg0, Base);
						Masm.LoadFloat(Addr(Base, Offset), X86Registers::XMM0);
					});
					TCompiledFunction<void(double, uint8*)> StoreD = CompileFramed<void(double, uint8*)>("StoreDoubleAddr", [&](FMasm& Masm) {
						Masm.Move(IntArg(1, 0), Base);
						Masm.StoreDouble(FPArg(0, 0), Addr(Base, Offset));
					});
					TCompiledFunction<void(float, uint8*)> StoreF = CompileFramed<void(float, uint8*)>("StoreFloatAddr", [&](FMasm& Masm) {
						Masm.Move(IntArg(1, 0), Base);
						Masm.StoreFloat(FPArg(0, 0), Addr(Base, Offset));
					});
					for (double A : DoubleValues())
					{
						Buffer.Write<double>(Offset, A);
						ExpectBits(*this, FmtArgs(TEXT("LoadDouble(FAddress)"), A), LoadD(Buffer.At(0)), A);
						Buffer.Fill();
						StoreD(A, Buffer.At(0));
						ExpectBits(*this, FmtArgs(TEXT("StoreDouble(FAddress)"), A), Buffer.Read<double>(Offset), A);
						ExpectTrue(*this, FmtArgs(TEXT("StoreDouble(FAddress) neighbours"), A), Buffer.OthersUntouched(Offset, 8));
					}
					for (float A : FloatValues())
					{
						Buffer.Write<float>(Offset, A);
						ExpectBits(*this, FmtArgsF(TEXT("LoadFloat(FAddress)"), A), LoadF(Buffer.At(0)), A);
						Buffer.Fill();
						StoreF(A, Buffer.At(0));
						ExpectBits(*this, FmtArgsF(TEXT("StoreFloat(FAddress)"), A), Buffer.Read<float>(Offset), A);
						ExpectTrue(*this, FmtArgsF(TEXT("StoreFloat(FAddress) neighbours"), A), Buffer.OthersUntouched(Offset, 4));
					}
				}
			}
			// Absolute pointer forms.
			TCompiledFunction<double()> LoadDAbs = CompileFramed<double()>("LoadDoubleImmPtr", [&](FMasm& Masm) {
				Masm.LoadDouble(ImmPtr(Buffer.At(0)), X86Registers::XMM0);
			});
			TCompiledFunction<float()> LoadFAbs = CompileFramed<float()>("LoadFloatImmPtr", [&](FMasm& Masm) {
				Masm.LoadFloat(ImmPtr(Buffer.At(0)), X86Registers::XMM0);
			});
			TCompiledFunction<void(double)> StoreDAbs = CompileFramed<void(double)>("StoreDoubleImmPtr", [&](FMasm& Masm) {
				Masm.StoreDouble(FPArg0, ImmPtr(Buffer.At(0)));
			});
			for (double A : DoubleValues())
			{
				Buffer.Write<double>(0, A);
				ExpectBits(*this, FmtArgs(TEXT("LoadDouble(ImmPtr)"), A), LoadDAbs(), A);
				Buffer.Fill();
				StoreDAbs(A);
				ExpectBits(*this, FmtArgs(TEXT("StoreDouble(ImmPtr)"), A), Buffer.Read<double>(0), A);
				ExpectTrue(*this, FmtArgs(TEXT("StoreDouble(ImmPtr) neighbours"), A), Buffer.OthersUntouched(0, 8));
			}
			for (float A : FloatValues())
			{
				Buffer.Write<float>(0, A);
				ExpectBits(*this, FmtArgsF(TEXT("LoadFloat(ImmPtr)"), A), LoadFAbs(), A);
			}
		});
	});
}

// ============================================================================
// Memory, Register Pair, Stack, and Atomic Tests
// ============================================================================

// Loads, stores, transfers, register pairs, stack access, exchanges and atomics.
BEGIN_DEFINE_SPEC(FVerseVMMacroAssemblerMemoryTestFixture,
	"VerseVMMacroAssembler.Memory",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMMacroAssemblerMemoryTestFixture)

namespace
{
using namespace Verse;
using namespace Verse::MasmTest;

template <typename T>
int64 Zext(uint64 Mem)
{
	return static_cast<int64>(static_cast<T>(Mem));
}

template <typename T>
int64 Sext32(uint64 Mem)
{
	using Signed = std::make_signed_t<T>;
	return static_cast<int64>(ZeroExtend32(static_cast<uint32>(static_cast<int32>(static_cast<Signed>(static_cast<T>(Mem))))));
}

template <typename T>
int64 Sext64(uint64 Mem)
{
	using Signed = std::make_signed_t<T>;
	return static_cast<int64>(static_cast<Signed>(static_cast<T>(Mem)));
}

// A register-destination exchange of width T: the low bits take the old memory value, 32-bit zero extends, narrower
// widths keep the upper register bits.
template <typename T>
int64 ExchangeRegisterAfter(int64 RegBefore, uint64 OldMem)
{
	if constexpr (sizeof(T) == 8)
	{
		return static_cast<int64>(OldMem);
	}
	else if constexpr (sizeof(T) == 4)
	{
		return static_cast<int64>(static_cast<uint32>(OldMem));
	}
	else
	{
		const uint64 Mask = (1ull << (sizeof(T) * 8)) - 1;
		return static_cast<int64>((static_cast<uint64>(RegBefore) & ~Mask) | (OldMem & Mask));
	}
}

// Exchange-style emitters: Emit(Masm, Reg, FAddress) with Reg both an input and the output. Fn(Mem, RegValue) returns
// the register afterwards; memory is checked against MemAfter(OldMem, RegValue).
template <typename T, typename EmitFn, typename MemAfterFn>
void RunExchange(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, MemAfterFn&& MemAfter)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (RegisterID Reg : {X86Registers::RAX, X86Registers::RBP, X86Registers::R12})
	{
		for (RegisterID Base : {X86Registers::RBX, X86Registers::R13})
		{
			for (int32 Offset : {0, 16, -0x100})
			{
				const FString Form = FormName(Name, Base, Offset) + FString::Printf(TEXT(" <-> %s"), *RegName(Reg));
				TCompiledFunction<int64(uint8*, int64)> Fn = CompileFramed<int64(uint8*, int64)>("RunExchange", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, Base}, {Arg1, Reg}});
					Emit(Masm, Reg, Addr(Base, Offset));
					Masm.Move(Reg, ReturnReg);
				});
				bool bOk = true;
				for (int64 A : Int64Values())
				{
					for (T M : Values)
					{
						Buffer.Fill();
						Buffer.Write<T>(Offset, M);
						const int64 RegAfter = Fn(Buffer.At(0), A);
						const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M), A);
						bOk = Check(Test, What + TEXT(" register"), RegAfter, ExchangeRegisterAfter<T>(A, static_cast<uint64>(M)));
						bOk = Check(Test, What + TEXT(" memory"), static_cast<int64>(Buffer.Read<T>(Offset)), static_cast<int64>(static_cast<T>(MemAfter(static_cast<uint64>(M), A)))) && bOk;
						if (!Buffer.OthersUntouched(Offset, sizeof(T)))
						{
							Test.AddError(What + TEXT(": wrote outside the operand"));
							bOk = false;
						}
						if (!bOk)
						{
							break;
						}
					}
					if (!bOk)
					{
						break;
					}
				}
			}
		}
	}
}

// Same for the FBaseIndex forms.
template <typename T, typename EmitFn, typename MemAfterFn>
void RunExchangeBI(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit, MemAfterFn&& MemAfter)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	for (const FBaseIndexForm& BI : BaseIndexForms())
	{
		for (RegisterID Reg : {X86Registers::RAX, X86Registers::R14})
		{
			if (Reg == BI.Base || Reg == BI.Index)
			{
				continue;
			}
			const FString Form = FormName(Name, BI.Base, BI.Index, BI.Scale, BI.Offset) + FString::Printf(TEXT(" <-> %s"), *RegName(Reg));
			TCompiledFunction<int64(uint8*, int64, int64)> Fn = CompileFramed<int64(uint8*, int64, int64)>("RunExchangeBI", [&](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, BI.Base}, {Arg1, BI.Index}, {Arg2, Reg}});
				Emit(Masm, Reg, Indexed(BI.Base, BI.Index, BI.Scale, BI.Offset));
				Masm.Move(Reg, ReturnReg);
			});
			bool bOk = true;
			for (int64 A : Int64Values())
			{
				for (T M : Values)
				{
					Buffer.Fill();
					Buffer.Write<T>(BI.Offset, M);
					const int64 RegAfter = Fn(BaseForIndexed(Buffer, BI), BI.IndexValue, A);
					const FString What = Form + FmtArgs(TEXT(""), static_cast<int64>(M), A);
					bOk = Check(Test, What + TEXT(" register"), RegAfter, ExchangeRegisterAfter<T>(A, static_cast<uint64>(M)));
					bOk = Check(Test, What + TEXT(" memory"), static_cast<int64>(Buffer.Read<T>(BI.Offset)), static_cast<int64>(static_cast<T>(MemAfter(static_cast<uint64>(M), A)))) && bOk;
					if (!Buffer.OthersUntouched(BI.Offset, sizeof(T)))
					{
						Test.AddError(What + TEXT(": wrote outside the operand"));
						bOk = false;
					}
					if (!bOk)
					{
						break;
					}
				}
				if (!bOk)
				{
					break;
				}
			}
		}
	}
}

// Compare-and-swap register assignments, covering the RAX aliases the emitters rewrite around.
struct FCASRegs
{
	RegisterID Expected;
	RegisterID New;
	RegisterID Base;
	RegisterID Index;
};

TArrayView<const FCASRegs> CASForms()
{
	static const FCASRegs Values[] = {
		{X86Registers::RBX, X86Registers::R12, X86Registers::R13, X86Registers::R14},
		{X86Registers::RAX, X86Registers::R12, X86Registers::R13, X86Registers::R14},
		{X86Registers::RBX, X86Registers::RAX, X86Registers::R13, X86Registers::R14},
		{X86Registers::RBX, X86Registers::R12, X86Registers::RAX, X86Registers::R14},
		{X86Registers::RBX, X86Registers::R12, X86Registers::R13, X86Registers::RAX},
		{X86Registers::RBP, X86Registers::R14, X86Registers::RBX, X86Registers::R12}};
	return Values;
}

template <typename T>
int64 ExpectedRegisterAfterCAS(int64 ExpectedBefore, uint64 OldMem, bool bSuccess)
{
	return bSuccess ? ExpectedBefore : ExchangeRegisterAfter<T>(ExpectedBefore, OldMem);
}

enum class ECASForm
{
	WithResult,
	NoResult,
	Branch
};

// Emit(Masm, Form, Cond, Regs, Address) emits one of the three CAS shapes and, for Branch, returns the FJump.
// Fn(Mem, Expected, New, Out) stores the Expected register afterwards to Out and returns the result or taken flag.
template <typename T, typename AddressType, typename MakeAddressFn, typename EmitFn>
void RunCAS(FAutomationTestBase& Test, const TCHAR* Name, ECASForm Form, EStatusCondition Cond, MakeAddressFn&& MakeAddress, EmitFn&& Emit)
{
	FMemoryBuffer Buffer;
	const TArray<T> Values = MemoryValues<T>();
	constexpr int32 Offset = 16;
	constexpr int64 IndexValue = 3;
	for (const FCASRegs& Regs : CASForms())
	{
		const FString FormName = FString::Printf(TEXT("%s %s [exp %s, new %s, base %s, index %s]"), Name, Cond == FMasm::Success ? TEXT("Success") : TEXT("Failure"), *RegName(Regs.Expected), *RegName(Regs.New), *RegName(Regs.Base), *RegName(Regs.Index));
		TCompiledFunction<int64(uint8*, int64, int64, int64*)> Fn = CompileFramed<int64(uint8*, int64, int64, int64*)>("RunCAS", [&](FMasm& Masm) {
			EmitParallelMove(Masm, {{Arg0, Regs.Base}, {Arg1, Regs.Expected}, {Arg2, Regs.New}, {Arg3, X86Registers::R10}});
			Masm.Move(Imm64(IndexValue), Regs.Index);
			Masm.Move(Imm64(Garbage64), X86Registers::R15);
			AddressType Address = MakeAddress(Regs, Offset);
			if (Form == ECASForm::Branch)
			{
				FMasm::FJump Taken = Emit(Masm, Form, Cond, Regs, Address);
				Masm.Move(Imm32(0), X86Registers::R15);
				FMasm::FJump Done = Masm.Jump();
				Taken.Link(Masm);
				Masm.Move(Imm32(1), X86Registers::R15);
				Done.Link(Masm);
			}
			else
			{
				(void)Emit(Masm, Form, Cond, Regs, Address);
			}
			Masm.Store64(Regs.Expected, Addr(X86Registers::R10));
			Masm.Move(X86Registers::R15, ReturnReg);
		});
		bool bOk = true;
		for (T M : Values)
		{
			for (int32 Variant = 0; Variant < 3 && bOk; ++Variant)
			{
				// Match with identical upper bits, match with differing upper bits, mismatch.
				const int64 Expected = Variant == 0 ? static_cast<int64>(M) : Variant == 1 ? static_cast<int64>(static_cast<uint64>(M) | 0xA5A5A5A500000000ull | (sizeof(T) < 4 ? 0xFFFF0000ull : 0ull))
																						  : static_cast<int64>(~static_cast<uint64>(M));
				const int64 New = static_cast<int64>(0x3C3C3C3C3C3C3C3Cll ^ static_cast<int64>(M));
				Buffer.Fill();
				Buffer.Write<T>(Offset, M);
				const bool bMatch = static_cast<T>(Expected) == M;
				int64 ExpectedAfter = 0;
				uint8* Base = std::is_same_v<AddressType, FBaseIndex> ? Buffer.At(0) - IndexValue * 8 : Buffer.At(0);
				const int64 Result = Fn(Base, Expected, New, &ExpectedAfter);
				const FString What = FormName + FmtArgs(TEXT(""), static_cast<int64>(M), Expected, New);
				const bool bConditionHolds = Cond == FMasm::Success ? bMatch : !bMatch;
				if (Form != ECASForm::NoResult)
				{
					bOk = Check(Test, What + TEXT(" result"), Result, bConditionHolds ? 1 : 0);
				}
				bOk = Check(Test, What + TEXT(" memory"), static_cast<int64>(Buffer.Read<T>(Offset)), static_cast<int64>(bMatch ? static_cast<T>(New) : M)) && bOk;
				bOk = Check(Test, What + TEXT(" expected register"), ExpectedAfter, ExpectedRegisterAfterCAS<T>(Expected, static_cast<uint64>(M), bMatch)) && bOk;
				if (!Buffer.OthersUntouched(Offset, sizeof(T)))
				{
					Test.AddError(What + TEXT(": wrote outside the operand"));
					bOk = false;
				}
			}
			if (!bOk)
			{
				break;
			}
		}
	}
}

FAddress CASAddress(const FCASRegs& Regs, int32 Offset)
{
	return Addr(Regs.Base, Offset);
}

FBaseIndex CASIndexed(const FCASRegs& Regs, int32 Offset)
{
	return Indexed(Regs.Base, Regs.Index, FMasm::TimesEight, Offset);
}

#define MASM_CAS_EMITTER(Width)                                                                                                                                   \
	[](FMasm& M, ECASForm Form, EStatusCondition Cond, const FCASRegs& Regs, auto Address) -> FMasm::FJump {                                                   \
		switch (Form)                                                                                                                                              \
		{                                                                                                                                                          \
			case ECASForm::WithResult:                                                                                                                             \
				M.AtomicStrongCAS##Width(Cond, Regs.Expected, Regs.New, Address, X86Registers::R15);                                                               \
				return FMasm::FJump();                                                                                                                             \
			case ECASForm::NoResult:                                                                                                                               \
				M.AtomicStrongCAS##Width(Regs.Expected, Regs.New, Address);                                                                                        \
				return FMasm::FJump();                                                                                                                             \
			case ECASForm::Branch:                                                                                                                                 \
				return M.BranchAtomicStrongCAS##Width(Cond, Regs.Expected, Regs.New, Address);                                                                    \
		}                                                                                                                                                          \
		return FMasm::FJump();                                                                                                                                     \
	}

template <typename T, typename EmitFn>
void RunAllCASForms(FAutomationTestBase& Test, const TCHAR* Name, EmitFn&& Emit)
{
	for (ECASForm Form : {ECASForm::WithResult, ECASForm::NoResult, ECASForm::Branch})
	{
		for (EStatusCondition Cond : {FMasm::Success, FMasm::Failure})
		{
			if (Form == ECASForm::NoResult && Cond == FMasm::Failure)
			{
				continue;
			}
			RunCAS<T, FAddress>(Test, *FString::Printf(TEXT("%s form %d addr"), Name, static_cast<int32>(Form)), Form, Cond, CASAddress, Emit);
			RunCAS<T, FBaseIndex>(Test, *FString::Printf(TEXT("%s form %d indexed"), Name, static_cast<int32>(Form)), Form, Cond, CASIndexed, Emit);
		}
	}
}
} // namespace

void FVerseVMMacroAssemblerMemoryTestFixture::Define()
{
	Describe("Loads", [this] {
		It("Load8 and Load16 and Load32 and Load64 zero extend from FAddress and FBaseIndex", [this] {
			RunMemDst<uint8>(*this, TEXT("Load8"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load8(Mem, D); }, [](int64, uint64 Mem) { return Zext<uint8>(Mem); });
			RunMemDstBI<uint8>(*this, TEXT("Load8"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load8(Mem, D); }, [](int64, uint64 Mem) { return Zext<uint8>(Mem); });
			RunMemDst<uint16>(*this, TEXT("Load16"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load16(Mem, D); }, [](int64, uint64 Mem) { return Zext<uint16>(Mem); });
			RunMemDstBI<uint16>(*this, TEXT("Load16"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load16(Mem, D); }, [](int64, uint64 Mem) { return Zext<uint16>(Mem); });
			RunMemDst<uint32>(*this, TEXT("Load32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load32(Mem, D); }, [](int64, uint64 Mem) { return Zext<uint32>(Mem); });
			RunMemDstBI<uint32>(*this, TEXT("Load32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load32(Mem, D); }, [](int64, uint64 Mem) { return Zext<uint32>(Mem); });
			RunMemDst<uint64>(*this, TEXT("Load64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load64(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunMemDstBI<uint64>(*this, TEXT("Load64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load64(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
		});
		It("sign extending loads", [this] {
			RunMemDst<uint8>(*this, TEXT("Load8SignedExtendTo32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load8SignedExtendTo32(Mem, D); }, [](int64, uint64 Mem) { return Sext32<uint8>(Mem); });
			RunMemDstBI<uint8>(*this, TEXT("Load8SignedExtendTo32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load8SignedExtendTo32(Mem, D); }, [](int64, uint64 Mem) { return Sext32<uint8>(Mem); });
			RunMemDst<uint8>(*this, TEXT("Load8SignedExtendTo64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load8SignedExtendTo64(Mem, D); }, [](int64, uint64 Mem) { return Sext64<uint8>(Mem); });
			RunMemDstBI<uint8>(*this, TEXT("Load8SignedExtendTo64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load8SignedExtendTo64(Mem, D); }, [](int64, uint64 Mem) { return Sext64<uint8>(Mem); });
			RunMemDst<uint16>(*this, TEXT("Load16SignedExtendTo32"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load16SignedExtendTo32(Mem, D); }, [](int64, uint64 Mem) { return Sext32<uint16>(Mem); });
			RunMemDstBI<uint16>(*this, TEXT("Load16SignedExtendTo32"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load16SignedExtendTo32(Mem, D); }, [](int64, uint64 Mem) { return Sext32<uint16>(Mem); });
			RunMemDst<uint16>(*this, TEXT("Load16SignedExtendTo64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load16SignedExtendTo64(Mem, D); }, [](int64, uint64 Mem) { return Sext64<uint16>(Mem); });
			RunMemDstBI<uint16>(*this, TEXT("Load16SignedExtendTo64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load16SignedExtendTo64(Mem, D); }, [](int64, uint64 Mem) { return Sext64<uint16>(Mem); });
			RunMemDst<uint32>(*this, TEXT("Load32SignedExtendTo64"), [](FMasm& M, FAddress Mem, RegisterID D) { M.Load32SignedExtendTo64(Mem, D); }, [](int64, uint64 Mem) { return Sext64<uint32>(Mem); });
			RunMemDstBI<uint32>(*this, TEXT("Load32SignedExtendTo64"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.Load32SignedExtendTo64(Mem, D); }, [](int64, uint64 Mem) { return Sext64<uint32>(Mem); });
		});
		It("absolute address loads including the RAX fast paths", [this] {
			RunAbsDst<uint8>(*this, TEXT("Load8(const void*)"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.Load8(Mem.Ptr, D); }, [](int64, uint64 Mem) { return Zext<uint8>(Mem); });
			RunAbsDst<uint32>(*this, TEXT("Load32(const void*)"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.Load32(Mem.Ptr, D); }, [](int64, uint64 Mem) { return Zext<uint32>(Mem); });
			RunAbsDst<uint64>(*this, TEXT("Load64(const void*)"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.Load64(Mem.Ptr, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunAbsDst<uint64>(*this, TEXT("LoadPtr(const void*)"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.LoadPtr(Mem.Ptr, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunAbsDst<uint64>(*this, TEXT("LoadRegWord(const void*)"), [](FMasm& M, FAbsoluteAddress Mem, RegisterID D) { M.LoadRegWord(Mem.Ptr, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			// Load16(FExtendedAddress) addresses Offset + Base * 2 so the index register selects a 16-bit element.
			FMemoryBuffer Buffer;
			for (RegisterID Dst : {X86Registers::RAX, X86Registers::R12})
			{
				TCompiledFunction<int64(int64)> Fn = CompileFramed<int64(int64)>("Load16Extended", [&](FMasm& Masm) {
					Masm.Move(Arg0, X86Registers::RBX);
					Masm.Load16(FMasm::FExtendedAddress(X86Registers::RBX, reinterpret_cast<intptr_t>(Buffer.At(0))), Dst);
					Masm.Move(Dst, ReturnReg);
				});
				for (int64 Index : {int64(0), int64(1), int64(5), int64(-3)})
				{
					const uint16 Value = static_cast<uint16>(0xBEEF ^ Index);
					Buffer.Write<uint16>(static_cast<int32>(Index * 2), Value);
					ExpectEq(*this, FString::Printf(TEXT("Load16(FExtendedAddress) index %lld -> %s"), Index, *RegName(Dst)), Fn(Index), Value);
				}
			}
		});
		It("LoadPtr and LoadRegWord address forms", [this] {
			RunMemDst<uint64>(*this, TEXT("LoadPtr"), [](FMasm& M, FAddress Mem, RegisterID D) { M.LoadPtr(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunMemDstBI<uint64>(*this, TEXT("LoadPtr"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.LoadPtr(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunMemDst<uint64>(*this, TEXT("LoadRegWord"), [](FMasm& M, FAddress Mem, RegisterID D) { M.LoadRegWord(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
			RunMemDstBI<uint64>(*this, TEXT("LoadRegWord"), [](FMasm& M, FBaseIndex Mem, RegisterID D) { M.LoadRegWord(Mem, D); }, [](int64, uint64 Mem) { return static_cast<int64>(Mem); });
		});
	});

	Describe("Stores", [this] {
		It("register stores of every width", [this] {
			auto Keep = [](uint64, int64 S) { return static_cast<uint64>(S); };
			RunSrcMem<uint8>(*this, TEXT("Store8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Store8(S, Mem); }, Keep);
			RunSrcMemBI<uint8>(*this, TEXT("Store8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Store8(S, Mem); }, Keep);
			RunSrcMem<uint16>(*this, TEXT("Store16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Store16(S, Mem); }, Keep);
			RunSrcMemBI<uint16>(*this, TEXT("Store16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Store16(S, Mem); }, Keep);
			RunSrcMem<uint32>(*this, TEXT("Store32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Store32(S, Mem); }, Keep);
			RunSrcMemBI<uint32>(*this, TEXT("Store32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Store32(S, Mem); }, Keep);
			RunSrcMem<uint64>(*this, TEXT("Store64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.Store64(S, Mem); }, Keep);
			RunSrcMemBI<uint64>(*this, TEXT("Store64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.Store64(S, Mem); }, Keep);
			RunSrcMem<uint64>(*this, TEXT("StorePtr"), [](FMasm& M, RegisterID S, FAddress Mem) { M.StorePtr(S, Mem); }, Keep);
			RunSrcMemBI<uint64>(*this, TEXT("StorePtr"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.StorePtr(S, Mem); }, Keep);
			RunSrcMem<uint64>(*this, TEXT("StoreRegWord"), [](FMasm& M, RegisterID S, FAddress Mem) { M.StoreRegWord(S, Mem); }, Keep);
			RunSrcMemBI<uint64>(*this, TEXT("StoreRegWord"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.StoreRegWord(S, Mem); }, Keep);
		});
		It("immediate stores of every width", [this] {
			auto Imm = [](uint64, int32 I) { return static_cast<uint64>(static_cast<int64>(I)); };
			RunImmMem<uint8>(*this, TEXT("Store8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Store8(I, Mem); }, Imm);
			RunImmMemBI<uint8>(*this, TEXT("Store8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Store8(I, Mem); }, Imm);
			RunImmMem<uint16>(*this, TEXT("Store16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Store16(I, Mem); }, Imm);
			RunImmMemBI<uint16>(*this, TEXT("Store16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Store16(I, Mem); }, Imm);
			RunImmMem<uint32>(*this, TEXT("Store32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Store32(I, Mem); }, Imm);
			RunImmMemBI<uint32>(*this, TEXT("Store32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Store32(I, Mem); }, Imm);
			RunImmMem<uint64>(*this, TEXT("Store64(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.Store64(I, Mem); }, Imm);
			RunImmMemBI<uint64>(*this, TEXT("Store64(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.Store64(I, Mem); }, Imm);
			RunImmMem<uint64>(*this, TEXT("StorePtr(Imm32)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.StorePtr(I, Mem); }, Imm);
		});
		It("64-bit immediate stores take the sign-extendable and full paths", [this] {
			FMemoryBuffer Buffer;
			for (int64 Imm : Imm64Values())
			{
				for (int32 Offset : {0, 24, -0x100})
				{
					TCompiledFunction<void(uint8*)> ViaAddr = CompileFramed<void(uint8*)>("Store64Imm64", [&](FMasm& Masm) {
						Masm.Move(Arg0, X86Registers::RBX);
						Masm.Store64(Imm64(Imm), Addr(X86Registers::RBX, Offset));
					});
					TCompiledFunction<void(uint8*)> ViaPtr = CompileFramed<void(uint8*)>("Store64ImmPtr", [&](FMasm& Masm) {
						Masm.Move(Arg0, X86Registers::R13);
						Masm.Store64(ImmPtr(reinterpret_cast<const void*>(Imm)), Addr(X86Registers::R13, Offset));
					});
					TCompiledFunction<void(uint8*)> ViaStorePtr = CompileFramed<void(uint8*)>("StorePtrImmPtr", [&](FMasm& Masm) {
						Masm.Move(Arg0, X86Registers::R12);
						Masm.StorePtr(ImmPtr(reinterpret_cast<const void*>(Imm)), Addr(X86Registers::R12, Offset));
					});
					TCompiledFunction<void(uint8*, int64)> ViaIndexed = CompileFramed<void(uint8*, int64)>("Store64Imm64Indexed", [&](FMasm& Masm) {
						EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}});
						Masm.Store64(Imm64(Imm), Indexed(X86Registers::RBX, X86Registers::R12, FMasm::TimesFour, Offset));
					});
					TCompiledFunction<void(uint8*, int64)> ViaStorePtrIndexed = CompileFramed<void(uint8*, int64)>("StorePtrImmPtrIndexed", [&](FMasm& Masm) {
						EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}});
						Masm.StorePtr(ImmPtr(reinterpret_cast<const void*>(Imm)), Indexed(X86Registers::RBX, X86Registers::R12, FMasm::TimesFour, Offset));
					});
					TCompiledFunction<void(uint8*)> ViaRegWord = CompileFramed<void(uint8*)>("StoreRegWordImm64", [&](FMasm& Masm) {
						Masm.Move(Arg0, X86Registers::RBX);
						Masm.StoreRegWord(Imm64(Imm), Addr(X86Registers::RBX, Offset));
					});
					TCompiledFunction<void()> ViaAbsolute = CompileFramed<void()>("Store64Imm64Absolute", [&](FMasm& Masm) {
						Masm.Store64(Imm64(Imm), Buffer.At(Offset));
					});
					struct FVariant
					{
						const TCHAR* Name;
						TFunction<void()> Run;
					};
					const FVariant Variants[] = {
						{TEXT("Store64(Imm64, FAddress)"), [&] { ViaAddr(Buffer.At(0)); }},
						{TEXT("Store64(ImmPtr, FAddress)"), [&] { ViaPtr(Buffer.At(0)); }},
						{TEXT("StorePtr(ImmPtr, FAddress)"), [&] { ViaStorePtr(Buffer.At(0)); }},
						{TEXT("Store64(Imm64, FBaseIndex)"), [&] { ViaIndexed(Buffer.At(0) - 7 * 4, 7); }},
						{TEXT("StorePtr(ImmPtr, FBaseIndex)"), [&] { ViaStorePtrIndexed(Buffer.At(0) - 7 * 4, 7); }},
						{TEXT("StoreRegWord(Imm64, FAddress)"), [&] { ViaRegWord(Buffer.At(0)); }},
						{TEXT("Store64(Imm64, void*)"), [&] { ViaAbsolute(); }}};
					for (const FVariant& Variant : Variants)
					{
						Buffer.Fill();
						Variant.Run();
						const FString What = FString::Printf(TEXT("%s imm 0x%llx offset %d"), Variant.Name, static_cast<uint64>(Imm), Offset);
						ExpectEq(*this, What, static_cast<int64>(Buffer.Read<uint64>(Offset)), Imm);
						ExpectTrue(*this, What + TEXT(" neighbours"), Buffer.OthersUntouched(Offset, 8));
					}
				}
			}
		});
		It("absolute address stores including the RAX fast paths", [this] {
			auto Keep = [](uint64, int64 S) { return static_cast<uint64>(S); };
			auto Imm = [](uint64, int32 I) { return static_cast<uint64>(static_cast<int64>(I)); };
			RunSrcAbs<uint8>(*this, TEXT("Store8(Reg, void*)"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.Store8(S, const_cast<void*>(Mem.Ptr)); }, Keep);
			RunSrcAbs<uint32>(*this, TEXT("Store32(Reg, void*)"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.Store32(S, const_cast<void*>(Mem.Ptr)); }, Keep);
			RunSrcAbs<uint64>(*this, TEXT("Store64(Reg, void*)"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.Store64(S, const_cast<void*>(Mem.Ptr)); }, Keep);
			RunSrcAbs<uint64>(*this, TEXT("StorePtr(Reg, void*)"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.StorePtr(S, const_cast<void*>(Mem.Ptr)); }, Keep);
			RunSrcAbs<uint64>(*this, TEXT("StoreRegWord(Reg, void*)"), [](FMasm& M, RegisterID S, FAbsoluteAddress Mem) { M.StoreRegWord(S, const_cast<void*>(Mem.Ptr)); }, Keep);
			RunImmAbs<uint8>(*this, TEXT("Store8(Imm, void*)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Store8(I, const_cast<void*>(Mem.Ptr)); }, Imm);
			RunImmAbs<uint32>(*this, TEXT("Store32(Imm, void*)"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAbsoluteAddress Mem) { M.Store32(I, const_cast<void*>(Mem.Ptr)); }, Imm);
		});
	});

	Describe("Pairs and transfers", [this] {
		It("LoadPair32 and LoadPair64 and LoadPairPtr including the Src == Dest1 alias", [this] {
			struct FForm
			{
				RegisterID Src;
				RegisterID Dest1;
				RegisterID Dest2;
			};
			const FForm Forms[] = {
				{X86Registers::RBX, X86Registers::R12, X86Registers::R13},
				{X86Registers::RBX, X86Registers::RBX, X86Registers::R13},
				{X86Registers::RBX, X86Registers::R12, X86Registers::RBX}};
			int64 Pair64[4] = {0x1111111111111111ll, 0x2222222222222222ll, 0x3333333333333333ll, 0x4444444444444444ll};
			int32 Pair32[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
			for (const FForm& F : Forms)
			{
				for (int32 Variant = 0; Variant < 3; ++Variant)
				{
					const FString Form = FString::Printf(TEXT("[%s, %s, %s] variant %d"), *RegName(F.Src), *RegName(F.Dest1), *RegName(F.Dest2), Variant);
					TCompiledFunction<int64(void*, int64*)> Fn64 = CompileFramed<int64(void*, int64*)>("LoadPair64", [&](FMasm& Masm) {
						EmitParallelMove(Masm, {{Arg0, F.Src}, {Arg1, X86Registers::R10}});
						if (Variant == 0)
						{
							Masm.LoadPair64(F.Src, F.Dest1, F.Dest2);
						}
						else if (Variant == 1)
						{
							Masm.LoadPair64(F.Src, Imm32(8), F.Dest1, F.Dest2);
						}
						else
						{
							Masm.LoadPair64(Addr(F.Src, 16), F.Dest1, F.Dest2);
						}
						Masm.Store64(F.Dest2, Addr(X86Registers::R10));
						Masm.Move(F.Dest1, ReturnReg);
					});
					TCompiledFunction<int64(void*, int64*)> Fn32 = CompileFramed<int64(void*, int64*)>("LoadPair32", [&](FMasm& Masm) {
						EmitParallelMove(Masm, {{Arg0, F.Src}, {Arg1, X86Registers::R10}});
						if (Variant == 0)
						{
							Masm.LoadPair32(F.Src, F.Dest1, F.Dest2);
						}
						else if (Variant == 1)
						{
							Masm.LoadPair32(F.Src, Imm32(4), F.Dest1, F.Dest2);
						}
						else
						{
							Masm.LoadPair32(Addr(F.Src, 8), F.Dest1, F.Dest2);
						}
						Masm.Store64(F.Dest2, Addr(X86Registers::R10));
						Masm.Move(F.Dest1, ReturnReg);
					});
					TCompiledFunction<int64(void*, int64*)> FnPtr = CompileFramed<int64(void*, int64*)>("LoadPairPtr", [&](FMasm& Masm) {
						EmitParallelMove(Masm, {{Arg0, F.Src}, {Arg1, X86Registers::R10}});
						if (Variant == 0)
						{
							Masm.LoadPairPtr(F.Src, F.Dest1, F.Dest2);
						}
						else if (Variant == 1)
						{
							Masm.LoadPairPtr(F.Src, Imm32(8), F.Dest1, F.Dest2);
						}
						else
						{
							Masm.LoadPairPtr(Addr(F.Src, 16), F.Dest1, F.Dest2);
						}
						Masm.Store64(F.Dest2, Addr(X86Registers::R10));
						Masm.Move(F.Dest1, ReturnReg);
					});
					int64 Second = 0;
					ExpectEq(*this, TEXT("LoadPair64 first ") + Form, Fn64(Pair64, &Second), Pair64[Variant]);
					ExpectEq(*this, TEXT("LoadPair64 second ") + Form, Second, Pair64[Variant + 1]);
					ExpectEq(*this, TEXT("LoadPair32 first ") + Form, Fn32(Pair32, &Second), Pair32[Variant]);
					ExpectEq(*this, TEXT("LoadPair32 second ") + Form, Second, Pair32[Variant + 1]);
					ExpectEq(*this, TEXT("LoadPairPtr first ") + Form, FnPtr(Pair64, &Second), Pair64[Variant]);
					ExpectEq(*this, TEXT("LoadPairPtr second ") + Form, Second, Pair64[Variant + 1]);
				}
			}
		});
		It("StorePair32 and StorePair64 and StorePairPtr", [this] {
			for (int32 Variant = 0; Variant < 3; ++Variant)
			{
				TCompiledFunction<void(void*, int64, int64)> Fn64 = CompileFramed<void(void*, int64, int64)>("StorePair64", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
					if (Variant == 0)
					{
						Masm.StorePair64(X86Registers::R12, X86Registers::R13, X86Registers::RBX);
					}
					else if (Variant == 1)
					{
						Masm.StorePair64(X86Registers::R12, X86Registers::R13, X86Registers::RBX, Imm32(8));
					}
					else
					{
						Masm.StorePair64(X86Registers::R12, X86Registers::R13, Addr(X86Registers::RBX, 16));
					}
				});
				TCompiledFunction<void(void*, int64, int64)> Fn32 = CompileFramed<void(void*, int64, int64)>("StorePair32", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
					if (Variant == 0)
					{
						Masm.StorePair32(X86Registers::R12, X86Registers::R13, X86Registers::RBX);
					}
					else if (Variant == 1)
					{
						Masm.StorePair32(X86Registers::R12, X86Registers::R13, X86Registers::RBX, Imm32(4));
					}
					else
					{
						Masm.StorePair32(X86Registers::R12, X86Registers::R13, Addr(X86Registers::RBX, 8));
					}
				});
				TCompiledFunction<void(void*, int64, int64)> FnPtr = CompileFramed<void(void*, int64, int64)>("StorePairPtr", [&](FMasm& Masm) {
					EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}, {Arg2, X86Registers::R13}});
					if (Variant == 0)
					{
						Masm.StorePairPtr(X86Registers::R12, X86Registers::R13, X86Registers::RBX);
					}
					else if (Variant == 1)
					{
						Masm.StorePairPtr(X86Registers::R12, X86Registers::R13, X86Registers::RBX, Imm32(8));
					}
					else
					{
						Masm.StorePairPtr(X86Registers::R12, X86Registers::R13, Addr(X86Registers::RBX, 16));
					}
				});
				int64 Out64[4] = {0, 0, 0, 0};
				Fn64(Out64, 0x1234, -0x5678);
				ExpectEq(*this, FString::Printf(TEXT("StorePair64 variant %d first"), Variant), Out64[Variant], 0x1234);
				ExpectEq(*this, FString::Printf(TEXT("StorePair64 variant %d second"), Variant), Out64[Variant + 1], -0x5678);
				int64 OutPtr[4] = {0, 0, 0, 0};
				FnPtr(OutPtr, 0x1234, -0x5678);
				ExpectEq(*this, FString::Printf(TEXT("StorePairPtr variant %d first"), Variant), OutPtr[Variant], 0x1234);
				ExpectEq(*this, FString::Printf(TEXT("StorePairPtr variant %d second"), Variant), OutPtr[Variant + 1], -0x5678);
				int32 Out32[4] = {0, 0, 0, 0};
				Fn32(Out32, 0x1234, -0x5678);
				ExpectEq(*this, FString::Printf(TEXT("StorePair32 variant %d first"), Variant), Out32[Variant], 0x1234);
				ExpectEq(*this, FString::Printf(TEXT("StorePair32 variant %d second"), Variant), Out32[Variant + 1], -0x5678);
			}
		});
		It("Transfer8/16/32/64/Ptr/Float/Double and Move/Move32/MoveFloat/MoveDouble between addresses", [this] {
			struct FCase
			{
				const TCHAR* Name;
				int32 Width;
				TFunction<void(FMasm&, FAddress, FAddress, FBaseIndex, FBaseIndex, int32)> Emit;
			};
			// Variant 0: addr -> addr, 1: indexed -> addr, 2: addr -> indexed, 3: same address (a no-op).
			const FCase Cases[] = {
				{TEXT("Transfer8"), 1, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.Transfer8(S, D) : V == 1 ? M.Transfer8(SI, D) : V == 2 ? M.Transfer8(S, DI) : M.Transfer8(S, S); }},
				{TEXT("Transfer16"), 2, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.Transfer16(S, D) : V == 1 ? M.Transfer16(SI, D) : V == 2 ? M.Transfer16(S, DI) : M.Transfer16(S, S); }},
				{TEXT("Transfer32"), 4, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.Transfer32(S, D) : V == 1 ? M.Transfer32(SI, D) : V == 2 ? M.Transfer32(S, DI) : M.Transfer32(S, S); }},
				{TEXT("Transfer64"), 8, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.Transfer64(S, D) : V == 1 ? M.Transfer64(SI, D) : V == 2 ? M.Transfer64(S, DI) : M.Transfer64(S, S); }},
				{TEXT("TransferPtr"), 8, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.TransferPtr(S, D) : V == 1 ? M.TransferPtr(SI, D) : V == 2 ? M.TransferPtr(S, DI) : M.TransferPtr(S, S); }},
				{TEXT("TransferFloat"), 4, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.TransferFloat(S, D) : V == 1 ? M.TransferFloat(SI, D) : V == 2 ? M.TransferFloat(S, DI) : M.TransferFloat(S, S); }},
				{TEXT("TransferDouble"), 8, [](FMasm& M, FAddress S, FAddress D, FBaseIndex SI, FBaseIndex DI, int32 V) { V == 0 ? M.TransferDouble(S, D) : V == 1 ? M.TransferDouble(SI, D) : V == 2 ? M.TransferDouble(S, DI) : M.TransferDouble(S, S); }},
				{TEXT("Move(FAddress, FAddress)"), 8, [](FMasm& M, FAddress S, FAddress D, FBaseIndex, FBaseIndex, int32 V) { if (V == 0) M.Move(S, D, X86Registers::R15); else if (V == 3) M.Move(S, S, X86Registers::R15); }},
				{TEXT("Move32(FAddress, FAddress)"), 4, [](FMasm& M, FAddress S, FAddress D, FBaseIndex, FBaseIndex, int32 V) { if (V == 0) M.Move32(S, D, X86Registers::R15); else if (V == 3) M.Move32(S, S, X86Registers::R15); }},
				{TEXT("MoveFloat(FAddress, FAddress)"), 4, [](FMasm& M, FAddress S, FAddress D, FBaseIndex, FBaseIndex, int32 V) { if (V == 0) M.MoveFloat(S, D, X86Registers::XMM5); else if (V == 3) M.MoveFloat(S, S, X86Registers::XMM5); }},
				{TEXT("MoveDouble(FAddress, FAddress)"), 8, [](FMasm& M, FAddress S, FAddress D, FBaseIndex, FBaseIndex, int32 V) { if (V == 0) M.MoveDouble(S, D, X86Registers::XMM5); else if (V == 3) M.MoveDouble(S, S, X86Registers::XMM5); }}};
			constexpr int32 SrcOffset = -64;
			constexpr int32 DstOffset = 96;
			FMemoryBuffer Buffer;
			for (const FCase& Case : Cases)
			{
				for (int32 Variant = 0; Variant < 4; ++Variant)
				{
					const bool bMoveForm = FCString::Strstr(Case.Name, TEXT("Move")) != nullptr;
					if (bMoveForm && (Variant == 1 || Variant == 2))
					{
						continue;
					}
					TCompiledFunction<void(uint8*, int64)> Fn = CompileFramed<void(uint8*, int64)>("Transfer", [&](FMasm& Masm) {
						EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}});
						Case.Emit(Masm, Addr(X86Registers::RBX, SrcOffset), Addr(X86Registers::RBX, DstOffset), Indexed(X86Registers::RBX, X86Registers::R12, FMasm::TimesTwo, SrcOffset - 6), Indexed(X86Registers::RBX, X86Registers::R12, FMasm::TimesTwo, DstOffset - 6), Variant);
					});
					Buffer.Fill();
					const uint64 Value = 0x8877665544332211ull;
					Buffer.Write<uint64>(SrcOffset, Value);
					Fn(Buffer.At(0), 3);
					const FString What = FString::Printf(TEXT("%s variant %d"), Case.Name, Variant);
					if (Variant == 3)
					{
						ExpectTrue(*this, What + TEXT(" no-op"), Buffer.OthersUntouched(SrcOffset, 8));
					}
					else
					{
						const uint64 Mask = Case.Width == 8 ? ~0ull : ((1ull << (Case.Width * 8)) - 1);
						ExpectEqU(*this, What + TEXT(" copied"), Buffer.Read<uint64>(DstOffset) & Mask, Value & Mask);
						ExpectTrue(*this, What + TEXT(" rest untouched"), [&] {
							FMemoryBuffer Expected;
							Expected.Write<uint64>(SrcOffset, Value);
							for (int32 I = 0; I < Case.Width; ++I)
							{
								Expected.At(DstOffset)[I] = Buffer.At(SrcOffset)[I];
							}
							return FMemory::Memcmp(Expected.Bytes, Buffer.Bytes, MemoryBufferBytes) == 0;
						}());
					}
				}
			}
		});
	});

	Describe("Stack", [this] {
		It("Push and Pop registers, memory and immediates", [this] {
			TCompiledFunction<int64(int64, int64*)> Fn = CompileFramed<int64(int64, int64*)>("PushPop", [](FMasm& Masm) {
				EmitParallelMove(Masm, {{Arg0, X86Registers::RBX}, {Arg1, X86Registers::R12}});
				Masm.Push(X86Registers::RBX);     // [A]
				Masm.Push(Addr(X86Registers::R12)); // [A, Mem[0]]
				Masm.Push(Imm32(-7));              // [A, Mem[0], -7]
				Masm.PushPair(X86Registers::RBX, X86Registers::R12); // [.., A, Mem]
				Masm.PopPair(X86Registers::R13, X86Registers::R14);  // R13 = A, R14 = Mem
				Masm.Pop(X86Registers::R15);       // -7
				Masm.Pop(X86Registers::RBP);       // Mem[0]
				Masm.Pop(X86Registers::R10);       // A
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R14, 8));
				Masm.Store64(X86Registers::R15, Addr(X86Registers::R14, 16));
				Masm.Store64(X86Registers::RBP, Addr(X86Registers::R14, 24));
				Masm.Move(X86Registers::R10, ReturnReg);
			});
			int64 Mem[4] = {0x5555, 0, 0, 0};
			ExpectEq(*this, TEXT("popped A"), Fn(0x123456789ll, Mem), 0x123456789ll);
			ExpectEq(*this, TEXT("PopPair first"), Mem[1], 0x123456789ll);
			ExpectEq(*this, TEXT("Push(Imm32) sign extends"), Mem[2], -7);
			ExpectEq(*this, TEXT("Push(FAddress)"), Mem[3], 0x5555);
		});
		It("Peek and Poke and Pop() and AddressForPoke", [this] {
			TCompiledFunction<int64(int64, double, int64*)> Fn = CompileFramed<int64(int64, double, int64*)>("PeekPoke", [](FMasm& Masm) {
				const RegisterID ValueReg = IntArg(0, 0);
				const FPRegisterID DoubleReg = FPArg(1, 0);
				const RegisterID OutReg = IntArg(2, 1);
				EmitParallelMove(Masm, {{ValueReg, X86Registers::RBX}, {OutReg, X86Registers::R12}});
				Masm.SubPtr(Imm32(64), FMasm::StackPointerRegister);
				Masm.Poke(X86Registers::RBX, 0);
				Masm.Poke(Imm64(0), 1);
				Masm.Poke(Imm32(-3), 1);
				Masm.Poke(ImmPtr(reinterpret_cast<const void*>(static_cast<intptr_t>(0x7777))), 2);
				Masm.Poke(DoubleReg, 3);
				Masm.Poke(Imm64(0x123456789abcdef0ll), 4);
				Masm.Poke64(X86Registers::RBX, 5);
				Masm.Peek(X86Registers::R13, 0);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 0));
				Masm.Load32SignedExtendTo64(Masm.AddressForPoke(1), X86Registers::R13);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 8));
				Masm.Peek(X86Registers::R13, 2);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 16));
				Masm.Peek64(X86Registers::R13, 3);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 24));
				Masm.Peek64(X86Registers::R13, 4);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 32));
				Masm.Peek(X86Registers::R13, 5);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 40));
				Masm.Pop();
				Masm.Peek(X86Registers::R13, 0);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 48));
				Masm.AddPtr(Imm32(56), FMasm::StackPointerRegister);
				Masm.Move(X86Registers::RBX, ReturnReg);
			});
			int64 Out[7] = {0, 0, 0, 0, 0, 0, 0};
			ExpectEq(*this, TEXT("returns value"), Fn(0x4242, 2.5, Out), 0x4242);
			ExpectEq(*this, TEXT("Poke(Reg)/Peek"), Out[0], 0x4242);
			ExpectEq(*this, TEXT("Poke(Imm32)"), Out[1], -3);
			ExpectEq(*this, TEXT("Poke(ImmPtr)"), Out[2], 0x7777);
			ExpectEq(*this, TEXT("Poke(FPR)/Peek64"), Out[3], BitsOf(2.5));
			ExpectEq(*this, TEXT("Poke(Imm64)"), Out[4], 0x123456789abcdef0ll);
			ExpectEq(*this, TEXT("Poke64"), Out[5], 0x4242);
			ExpectEq(*this, TEXT("Pop() discards one slot"), Out[6], static_cast<int64>(0xFFFFFFFDu));
		});
		It("PushToSave and PopToRestore for GPRs and FPRs and PushToSaveImmediateWithoutTouchingRegisters", [this] {
			TCompiledFunction<int64(int64, double, int64*)> Fn = CompileFramed<int64(int64, double, int64*)>("PushToSave", [](FMasm& Masm) {
				const RegisterID ValueReg = IntArg(0, 0);
				const FPRegisterID DoubleReg = FPArg(1, 0);
				const RegisterID OutReg = IntArg(2, 1);
				EmitParallelMove(Masm, {{ValueReg, X86Registers::RBX}, {OutReg, X86Registers::R12}});
				Masm.PushToSave(X86Registers::RBX);
				Masm.PushToSave(DoubleReg);
				Masm.PushToSaveImmediateWithoutTouchingRegisters(Imm32(-11));
				Masm.Move(Imm32(0), X86Registers::RBX);
				Masm.MoveZeroToDouble(DoubleReg);
				Masm.PopToRestore(X86Registers::R13);
				Masm.PopToRestore(X86Registers::XMM7);
				Masm.PopToRestore(X86Registers::RBX);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 0));
				Masm.MoveDoubleTo64(X86Registers::XMM7, X86Registers::R13);
				Masm.Store64(X86Registers::R13, Addr(X86Registers::R12, 8));
				Masm.Move(X86Registers::RBX, ReturnReg);
			});
			int64 Out[2] = {0, 0};
			ExpectEq(*this, TEXT("restored GPR"), Fn(0x99, -0.75, Out), 0x99);
			ExpectEq(*this, TEXT("immediate"), Out[0], -11);
			ExpectEq(*this, TEXT("restored FPR"), Out[1], BitsOf(-0.75));
		});
	});

	Describe("Exchanges and atomics", [this] {
		It("Xchg8/16/32/64 and AtomicXchg8/16/32/64", [this] {
			auto MemTakesReg = [](uint64, int64 R) { return static_cast<uint64>(R); };
			RunExchange<uint8>(*this, TEXT("Xchg8"), [](FMasm& M, RegisterID R, FAddress Mem) { M.Xchg8(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint8>(*this, TEXT("Xchg8"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.Xchg8(R, Mem); }, MemTakesReg);
			RunExchange<uint16>(*this, TEXT("Xchg16"), [](FMasm& M, RegisterID R, FAddress Mem) { M.Xchg16(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint16>(*this, TEXT("Xchg16"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.Xchg16(R, Mem); }, MemTakesReg);
			RunExchange<uint32>(*this, TEXT("Xchg32"), [](FMasm& M, RegisterID R, FAddress Mem) { M.Xchg32(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint32>(*this, TEXT("Xchg32"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.Xchg32(R, Mem); }, MemTakesReg);
			RunExchange<uint64>(*this, TEXT("Xchg64"), [](FMasm& M, RegisterID R, FAddress Mem) { M.Xchg64(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint64>(*this, TEXT("Xchg64"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.Xchg64(R, Mem); }, MemTakesReg);
			RunExchange<uint8>(*this, TEXT("AtomicXchg8"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchg8(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint8>(*this, TEXT("AtomicXchg8"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchg8(R, Mem); }, MemTakesReg);
			RunExchange<uint16>(*this, TEXT("AtomicXchg16"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchg16(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint16>(*this, TEXT("AtomicXchg16"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchg16(R, Mem); }, MemTakesReg);
			RunExchange<uint32>(*this, TEXT("AtomicXchg32"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchg32(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint32>(*this, TEXT("AtomicXchg32"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchg32(R, Mem); }, MemTakesReg);
			RunExchange<uint64>(*this, TEXT("AtomicXchg64"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchg64(R, Mem); }, MemTakesReg);
			RunExchangeBI<uint64>(*this, TEXT("AtomicXchg64"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchg64(R, Mem); }, MemTakesReg);
		});
		It("AtomicXchgAdd8/16/32/64 return the old value and add", [this] {
			auto MemAdds = [](uint64 Mem, int64 R) { return Mem + static_cast<uint64>(R); };
			RunExchange<uint8>(*this, TEXT("AtomicXchgAdd8"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchgAdd8(R, Mem); }, MemAdds);
			RunExchangeBI<uint8>(*this, TEXT("AtomicXchgAdd8"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchgAdd8(R, Mem); }, MemAdds);
			RunExchange<uint16>(*this, TEXT("AtomicXchgAdd16"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchgAdd16(R, Mem); }, MemAdds);
			RunExchangeBI<uint16>(*this, TEXT("AtomicXchgAdd16"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchgAdd16(R, Mem); }, MemAdds);
			RunExchange<uint32>(*this, TEXT("AtomicXchgAdd32"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchgAdd32(R, Mem); }, MemAdds);
			RunExchangeBI<uint32>(*this, TEXT("AtomicXchgAdd32"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchgAdd32(R, Mem); }, MemAdds);
			RunExchange<uint64>(*this, TEXT("AtomicXchgAdd64"), [](FMasm& M, RegisterID R, FAddress Mem) { M.AtomicXchgAdd64(R, Mem); }, MemAdds);
			RunExchangeBI<uint64>(*this, TEXT("AtomicXchgAdd64"), [](FMasm& M, RegisterID R, FBaseIndex Mem) { M.AtomicXchgAdd64(R, Mem); }, MemAdds);
		});
		It("AtomicAdd8/16/32/64 immediate and register forms", [this] {
			auto RefImm = [](uint64 Mem, int32 I) { return Mem + static_cast<uint64>(static_cast<int64>(I)); };
			auto RefSrc = [](uint64 Mem, int64 S) { return Mem + static_cast<uint64>(S); };
			RunImmMem<uint8>(*this, TEXT("AtomicAdd8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.AtomicAdd8(I, Mem); }, RefImm);
			RunImmMemBI<uint8>(*this, TEXT("AtomicAdd8"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.AtomicAdd8(I, Mem); }, RefImm);
			RunSrcMem<uint8>(*this, TEXT("AtomicAdd8"), [](FMasm& M, RegisterID S, FAddress Mem) { M.AtomicAdd8(S, Mem); }, RefSrc);
			RunSrcMemBI<uint8>(*this, TEXT("AtomicAdd8"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.AtomicAdd8(S, Mem); }, RefSrc);
			RunImmMem<uint16>(*this, TEXT("AtomicAdd16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.AtomicAdd16(I, Mem); }, RefImm);
			RunImmMemBI<uint16>(*this, TEXT("AtomicAdd16"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.AtomicAdd16(I, Mem); }, RefImm);
			RunSrcMem<uint16>(*this, TEXT("AtomicAdd16"), [](FMasm& M, RegisterID S, FAddress Mem) { M.AtomicAdd16(S, Mem); }, RefSrc);
			RunSrcMemBI<uint16>(*this, TEXT("AtomicAdd16"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.AtomicAdd16(S, Mem); }, RefSrc);
			RunImmMem<uint32>(*this, TEXT("AtomicAdd32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.AtomicAdd32(I, Mem); }, RefImm);
			RunImmMemBI<uint32>(*this, TEXT("AtomicAdd32"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.AtomicAdd32(I, Mem); }, RefImm);
			RunSrcMem<uint32>(*this, TEXT("AtomicAdd32"), [](FMasm& M, RegisterID S, FAddress Mem) { M.AtomicAdd32(S, Mem); }, RefSrc);
			RunSrcMemBI<uint32>(*this, TEXT("AtomicAdd32"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.AtomicAdd32(S, Mem); }, RefSrc);
			RunImmMem<uint64>(*this, TEXT("AtomicAdd64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FAddress Mem) { M.AtomicAdd64(I, Mem); }, RefImm);
			RunImmMemBI<uint64>(*this, TEXT("AtomicAdd64"), Imm32Values(), [](FMasm& M, FMasm::FTrustedImm32 I, FBaseIndex Mem) { M.AtomicAdd64(I, Mem); }, RefImm);
			RunSrcMem<uint64>(*this, TEXT("AtomicAdd64"), [](FMasm& M, RegisterID S, FAddress Mem) { M.AtomicAdd64(S, Mem); }, RefSrc);
			RunSrcMemBI<uint64>(*this, TEXT("AtomicAdd64"), [](FMasm& M, RegisterID S, FBaseIndex Mem) { M.AtomicAdd64(S, Mem); }, RefSrc);
		});
		It("AtomicStrongCAS8 and BranchAtomicStrongCAS8", [this] {
			RunAllCASForms<uint8>(*this, TEXT("CAS8"), MASM_CAS_EMITTER(8));
		});
		It("AtomicStrongCAS16 and BranchAtomicStrongCAS16", [this] {
			RunAllCASForms<uint16>(*this, TEXT("CAS16"), MASM_CAS_EMITTER(16));
		});
		It("AtomicStrongCAS32 and BranchAtomicStrongCAS32", [this] {
			RunAllCASForms<uint32>(*this, TEXT("CAS32"), MASM_CAS_EMITTER(32));
		});
		It("AtomicStrongCAS64 and BranchAtomicStrongCAS64", [this] {
			RunAllCASForms<uint64>(*this, TEXT("CAS64"), MASM_CAS_EMITTER(64));
		});
		It("AtomicStrongCAS64 with ExpectedAndResult == NewValue != RAX", [this] {
			constexpr uint64 InitialValue = 42;
			constexpr uint64 Sentinel = 0x123456789abcdef0ULL;
			uint64 Slot = InitialValue;
			uint64 ResultReg = 0;

			auto Fn = Compile<void()>("AtomicStrongCAS64_AliasedExpectedNew", [&](FMasm& M) {
				M.Move(FMasm::FTrustedImmPtr(&Slot), X86Registers::R8);
				M.Move(FMasm::FTrustedImmPtr(&ResultReg), X86Registers::R9);
				M.Move(FMasm::FTrustedImm64(InitialValue), X86Registers::RCX);
				M.Move(FMasm::FTrustedImm64(Sentinel), X86Registers::RAX);
				M.AtomicStrongCAS64(X86Registers::RCX, X86Registers::RCX, FAddress(X86Registers::R8));
				M.Store64(X86Registers::RCX, FAddress(X86Registers::R9));
				M.Ret();
			});

			Fn();
			TestEqual(TEXT("Slot remains InitialValue when ExpectedAndResult == NewValue"), Slot, InitialValue);
			TestEqual(TEXT("ExpectedAndResult receives previous slot value"), ResultReg, InitialValue);
		});
	});
}

#undef MASM_CAS_EMITTER

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY
