// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/Optional.h"
#include "uLang/Common/Misc/MathUtils.h"
#include "UObject/Object.h"
#include "VerseRational.h"
#include "VerseString.h"
#include "SolarisMathLibrary.generated.h"

#if WITH_VERSE_BPVM

UCLASS()
class USolarisMathLibrary_Bool : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION() static bool PredicateEqual(bool LHS, bool RHS) { return LHS == RHS; }
	UFUNCTION() static bool PredicateNotEqual(bool LHS, bool RHS) { return LHS != RHS; }

	UFUNCTION(CustomThunk) static /*TOptional<T>*/void Query(/*T LHS, T RHS*/);
	DECLARE_FUNCTION(execQuery);
};

UCLASS()
class USolarisMathLibrary_Int : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CustomThunk) static /*int64*/void Negate(int64 Value);
	UFUNCTION(CustomThunk) static /*int64*/void Abs(int64 Value);
	UFUNCTION(CustomThunk) static /*int64*/void Add(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void Subtract(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void Multiply(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void BitAnd(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void BitOr(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void BitXor(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void BitNot(int64 Value);
	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void BitShiftLeft(int64 Value, int64 Count);  // Negative count fails; int64 overflow is a runtime error
	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void BitShiftRight(int64 Value, int64 Count); // Negative count fails
	UFUNCTION(CustomThunk) static /*TOptional<FVerseRat>*/void Divide(int64 LHS, int64 RHS); // Integer divide by zero fails
	UFUNCTION(CustomThunk) static /*int64*/void AddEquals(int64& LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void SubtractEquals(int64& LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*int64*/void MultiplyEquals(int64& LHS, int64 RHS);
	
	DECLARE_FUNCTION(execNegate);
	DECLARE_FUNCTION(execAbs);
	DECLARE_FUNCTION(execAdd);
	DECLARE_FUNCTION(execSubtract);
	DECLARE_FUNCTION(execMultiply);
	DECLARE_FUNCTION(execBitAnd);
	DECLARE_FUNCTION(execBitOr);
	DECLARE_FUNCTION(execBitXor);
	DECLARE_FUNCTION(execBitNot);
	DECLARE_FUNCTION(execBitShiftLeft);
	DECLARE_FUNCTION(execBitShiftRight);
	DECLARE_FUNCTION(execDivide);
	DECLARE_FUNCTION(execAddEquals);
	DECLARE_FUNCTION(execSubtractEquals);
	DECLARE_FUNCTION(execMultiplyEquals);
	
	UFUNCTION() static bool PredicateGreater(int64 LHS, int64 RHS) { return LHS > RHS; }
	UFUNCTION() static bool PredicateGreaterEqual(int64 LHS, int64 RHS) { return LHS >= RHS; }
	UFUNCTION() static bool PredicateLess(int64 LHS, int64 RHS) { return LHS < RHS; }
	UFUNCTION() static bool PredicateEqual(int64 LHS, int64 RHS) { return LHS == RHS; }
	UFUNCTION() static bool PredicateLessEqual(int64 LHS, int64 RHS) { return LHS <= RHS; }
	UFUNCTION() static bool PredicateNotEqual(int64 LHS, int64 RHS) { return LHS != RHS; }

	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void Greater(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void GreaterEqual(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void Less(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void LessEqual(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*TOptional<UE::FDynamicallyTypedValue>*/void Equal(int64 LHS, int64 RHS);
	UFUNCTION(CustomThunk) static /*TOptional<UE::FDynamicallyTypedValue>*/void NotEqual(int64 LHS, int64 RHS);
	DECLARE_FUNCTION(execGreater);
	DECLARE_FUNCTION(execGreaterEqual);
	DECLARE_FUNCTION(execLess);
	DECLARE_FUNCTION(execLessEqual);
	DECLARE_FUNCTION(execEqual);
	DECLARE_FUNCTION(execNotEqual);

	UFUNCTION() static int32 UncheckedConvertI32I64(int64 RHS) { return static_cast<int32>(RHS); }

	UFUNCTION(CustomThunk) static /*TOptional<int64>*/void CheckConstrainedInt(int64 Min, int64 Max, int64 Value);
	DECLARE_FUNCTION(execCheckConstrainedInt);
};

UCLASS()
class USolarisMathLibrary_Rational : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CustomThunk) static /*FVerseRational*/void MakeRationalFromInt(int64 Int);
	UFUNCTION(CustomThunk) static /*int64*/void Ceil(FVerseRational Val);
	UFUNCTION(CustomThunk) static /*int64*/void Floor(FVerseRational Val);
	DECLARE_FUNCTION(execMakeRationalFromInt);
	DECLARE_FUNCTION(execCeil);
	DECLARE_FUNCTION(execFloor);
};

UCLASS()
class USolarisMathLibrary_Float : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION() static double  Negate(double Value)                    { return -Value; }
	UFUNCTION() static double  Add(double LHS, double RHS)             { return uLang::CMath::FloatAdd(LHS, RHS); }
	UFUNCTION() static double  Subtract(double LHS, double RHS)        { return uLang::CMath::FloatSubtract(LHS, RHS); }
	UFUNCTION() static double  Multiply(double LHS, double RHS)        { return uLang::CMath::FloatMultiply(LHS, RHS); }
	UFUNCTION() static double  MultiplyIntFloat(int64 LHS, double RHS) { return uLang::CMath::FloatMultiply(uLang::CMath::ToFloat(LHS), RHS); }
	UFUNCTION() static double  MultiplyFloatInt(double LHS, int64 RHS) { return uLang::CMath::FloatMultiply(LHS, uLang::CMath::ToFloat(RHS)); }
	UFUNCTION() static double  Divide(double LHS, double RHS)          { return uLang::CMath::FloatDivide(LHS, RHS); }
	UFUNCTION(CustomThunk) static /*double*/ void AddEquals(double& LHS, double RHS);
	UFUNCTION(CustomThunk) static /*double*/ void SubtractEquals(double& LHS, double RHS);
	UFUNCTION(CustomThunk) static /*double*/ void MultiplyEquals(double& LHS, double RHS);
	UFUNCTION(CustomThunk) static /*double*/ void DivideEquals(double& LHS, double RHS);
	UFUNCTION() static double  Abs(double Value)                       { return fabs(Value); }

	DECLARE_FUNCTION(execAddEquals);
	DECLARE_FUNCTION(execSubtractEquals);
	DECLARE_FUNCTION(execMultiplyEquals);
	DECLARE_FUNCTION(execDivideEquals);

	UFUNCTION() static bool PredicateGreater(double LHS, double RHS) { return uLang::CMath::FloatGreater(LHS, RHS); }
	UFUNCTION() static bool PredicateGreaterEqual(double LHS, double RHS) { return uLang::CMath::FloatGreaterEqual(LHS, RHS); }
	UFUNCTION() static bool PredicateLess(double LHS, double RHS) { return uLang::CMath::FloatLess(LHS, RHS); }
	UFUNCTION() static bool PredicateEqual(double LHS, double RHS) { return uLang::CMath::FloatEqual(LHS, RHS); }
	UFUNCTION() static bool PredicateLessEqual(double LHS, double RHS) { return uLang::CMath::FloatLessEqual(LHS, RHS); }
	UFUNCTION() static bool PredicateNotEqual(double LHS, double RHS) { return !uLang::CMath::FloatEqual(LHS, RHS); }

	UFUNCTION(CustomThunk) static /*TOptional<double>*/void Greater(double LHS, double RHS);
	UFUNCTION(CustomThunk) static /*TOptional<double>*/void GreaterEqual(double LHS, double RHS);
	UFUNCTION(CustomThunk) static /*TOptional<double>*/void Less(double LHS, double RHS);
	UFUNCTION(CustomThunk) static /*TOptional<double>*/void LessEqual(double LHS, double RHS);
	UFUNCTION(CustomThunk) static /*TOptional<UE::FDynamicallyTypedValue>*/void Equal(double LHS, double RHS);
	UFUNCTION(CustomThunk) static /*TOptional<UE::FDynamicallyTypedValue>*/void NotEqual(double LHS, double RHS);
	DECLARE_FUNCTION(execGreater);
	DECLARE_FUNCTION(execGreaterEqual);
	DECLARE_FUNCTION(execLess);
	DECLARE_FUNCTION(execLessEqual);
	DECLARE_FUNCTION(execEqual);
	DECLARE_FUNCTION(execNotEqual);

	UFUNCTION(CustomThunk) static /*TOptional<double>*/void CheckConstrainedFloat(double Min, double Max, double Value);
	DECLARE_FUNCTION(execCheckConstrainedFloat);

	// Extension methods `X.ToBits()` and `Bits.BitsToFloat[]`: each is passed its receiver followed by the
	// call's empty argument tuple, which the thunk steps over, so only the receiver is declared.
	UFUNCTION(CustomThunk) static /*int64*/void FloatToBits(double X);
	UFUNCTION(CustomThunk) static /*TOptional<double>*/void BitsToFloat(int64 Bits);
	DECLARE_FUNCTION(execFloatToBits);
	DECLARE_FUNCTION(execBitsToFloat);
};


UCLASS()
class USolarisMathLibrary_Enum : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION() static bool PredicateEqual(uint8 LHS, uint8 RHS) { return LHS == RHS; }
	UFUNCTION() static bool PredicateNotEqual(uint8 LHS, uint8 RHS) { return LHS != RHS; }
	UFUNCTION() static bool PredicateEqualChar32(int32 LHS, int32 RHS) { return LHS == RHS; }
	UFUNCTION() static bool PredicateNotEqualChar32(int32 LHS, int32 RHS) { return LHS != RHS; }

	UFUNCTION(CustomThunk) static /*TOptional<UE::FDynamicallyTypedValue>*/void Equal(UEnum* Enum, uint8 LHS, uint8 RHS);
	UFUNCTION(CustomThunk) static /*TOptional<UE::FDynamicallyTypedValue>*/void NotEqual(UEnum* Enum, uint8 LHS, uint8 RHS);
	DECLARE_FUNCTION(execEqual);
	DECLARE_FUNCTION(execNotEqual);
};

UCLASS()
class USolarisMathLibrary_String : public UObject
{
	GENERATED_BODY()

	// note: UHT can't parse verse::string in these signatures, so it's
	// replaced with 'int32'
public:
	UFUNCTION(CustomThunk) static int32 MakeLiteral();
	UFUNCTION(CustomThunk) static void Make();
	UFUNCTION(CustomThunk) static int64 Length(const int32& array);
	UFUNCTION(CustomThunk) static int32 Concat(const int32& Lhs, const int32& Rhs);
	UFUNCTION(CustomThunk) static int32 ConcatEquals(int32& Lhs, const int32& Rhs);
	UFUNCTION(CustomThunk) static /*TOptional<FGenericElementType>*/ void Call(const int32& String, int64 Index);
	UFUNCTION(CustomThunk) static /*FReferenceProperty*/ void RefCall(const int32& String, int64 Index);
	UFUNCTION(CustomThunk) static /*verse::char8*/void UncheckedCall(const int32& String, int64 Index);
	UFUNCTION(CustomThunk) static void Add(const int32& String, int8 Character);
	UFUNCTION(CustomThunk) static void Move(const int32& Destination, const int32& Source);

	DECLARE_FUNCTION(execMakeLiteral);
	DECLARE_FUNCTION(execMake);
	DECLARE_FUNCTION(execLength);
	DECLARE_FUNCTION(execConcat);
	DECLARE_FUNCTION(execConcatEquals);
	DECLARE_FUNCTION(execCall);
	DECLARE_FUNCTION(execRefCall);
	DECLARE_FUNCTION(execUncheckedCall);
	DECLARE_FUNCTION(execAdd);
	DECLARE_FUNCTION(execMove);
};

UCLASS()
class USolarisMathLibrary_Char : public UObject
{
	GENERATED_BODY()

	// Character conversion intrinsics, exposed in Verse as extension data members:
	// `'A'.ToCodeUnit()`, `65.ToChar[]`, etc. Each is emitted with the receiver as the
	// first argument followed by the call's own (empty) argument tuple, which the
	// thunks step over; only the receiver is declared here.
	//
	// note: UHT can't parse verse::string in these signatures, so the `ToChars`
	// return is declared void and written through RESULT_PARAM, as in
	// USolarisMathLibrary_String.
public:
	UFUNCTION(CustomThunk) static /*int64*/void ToCodeUnit(uint8 Byte);
	UFUNCTION(CustomThunk) static /*int64*/void ToCodePoint(int32 Character);
	UFUNCTION(CustomThunk) static /*TOptional<uint8>*/void ToChar(int64 Value);
	UFUNCTION(CustomThunk) static /*TOptional<int32>*/void ToChar32(int64 CodePoint);
	UFUNCTION(CustomThunk) static /*TOptional<int32>*/void ToAsciiChar32(uint8 Byte);
	UFUNCTION(CustomThunk) static /*verse::string*/void ToChars(int32 Character);

	DECLARE_FUNCTION(execToCodeUnit);
	DECLARE_FUNCTION(execToCodePoint);
	DECLARE_FUNCTION(execToChar);
	DECLARE_FUNCTION(execToChar32);
	DECLARE_FUNCTION(execToAsciiChar32);
	DECLARE_FUNCTION(execToChars);
};

UCLASS()
class USolarisMathLibrary_Option : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CustomThunk) static /*TOptional<T>*/void Query(/*T LHS, T RHS*/);
	DECLARE_FUNCTION(execQuery);
};

#endif // WITH_VERSE_BPVM