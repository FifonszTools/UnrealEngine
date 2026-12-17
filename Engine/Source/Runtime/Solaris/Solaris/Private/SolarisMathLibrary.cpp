// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "SolarisMathLibrary.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisMathLibrary)

#if WITH_VERSE_BPVM
#include "Containers/UnrealString.h"
#include "UObject/PropertyOptional.h"
#include "PropertyReference.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseStm.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseClassVarProxy.h"
#include "Templates/NonNullPointer.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/Script.h"
#include "UObject/VerseStringProperty.h"
#include "uLang/Common/Misc/Arithmetic.h"
#include "VerseInteropTypes.h"
#include "VerseRuntimeType.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMRuntimeError.h"


#define DEFINE_FALLIBLE_BINARY_INTRINSIC(LibraryClass, OperandType, PropertyType, Predicate, Operation, Name, Message, ...) \
	DEFINE_FUNCTION(LibraryClass::exec##Name) \
	{ \
		PARAM_PASSED_BY_VAL_INITED(Lhs, PropertyType, OperandType, ##__VA_ARGS__); \
		PARAM_PASSED_BY_VAL_INITED(Rhs, PropertyType, OperandType, ##__VA_ARGS__); \
		P_FINISH; \
		if (Predicate) \
		{ \
			OperandType Result; \
			if (Operation(Lhs, Rhs, &Result)) \
			{ \
				*(TOptional<OperandType>*)RESULT_PARAM = TOptional<OperandType>{ (OperandType)Result }; \
			} \
			else \
			{ \
				RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_MathIntrinsicCallFailure, Message); \
			} \
		} \
		else \
		{ \
			*(TOptional<OperandType>*)RESULT_PARAM = TOptional<OperandType>{}; \
		} \
	}

#define DEFINE_OVERFLOW_UNARY_INTRINSIC(LibraryClass, ResultType, OperandType, PropertyType, Operation, Name, Message, ...) \
	DEFINE_FUNCTION(USolarisMathLibrary_Int::exec##Name) \
	{ \
		PARAM_PASSED_BY_VAL_INITED(Lhs, PropertyType, OperandType, ##__VA_ARGS__); \
		P_FINISH; \
		ResultType Result; \
		if (Operation(Lhs, &Result)) \
		{ \
			*(ResultType*)RESULT_PARAM = Result; \
		} \
		else \
		{ \
			RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_MathIntrinsicCallFailure, Message);	\
		} \
	}

#define DEFINE_OVERFLOW_BINARY_INTRINSIC(LibraryClass, OperandType, PropertyType, Operation, Name, Message, ...) \
	DEFINE_FUNCTION(USolarisMathLibrary_Int::exec##Name) \
	{ \
		PARAM_PASSED_BY_VAL_INITED(Lhs, PropertyType, OperandType, ##__VA_ARGS__); \
		PARAM_PASSED_BY_VAL_INITED(Rhs, PropertyType, OperandType, ##__VA_ARGS__); \
		P_FINISH; \
		OperandType Result; \
		if (Operation(Lhs, Rhs, &Result)) \
		{ \
			*(OperandType*)RESULT_PARAM = (OperandType)Result; \
		} \
		else \
		{ \
			RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_MathIntrinsicCallFailure, Message); \
		} \
	}

static FORCEINLINE void SaveCompoundAssignmentTarget(FFrame& Stack, FProperty* Property, void* Address, const void* DereferencedLocalAddress)
{
	if (::Verse::Stm::StmActive() && !CVerseClassVarProxy::FindProxyOf(Address))
	{
		const bool bLocal = (Address && DereferencedLocalAddress == Address) || FReferencePropertyValue::IsAddressInLocalFrame(Stack, Address);
		::Verse::Stm::StmSave(Property, Address, bLocal);
	}
}

#define DEFINE_OVERFLOW_BINARYEQUALS_INTRINSIC(LibraryClass, OperandType, PropertyType, Operation, Name, Message) \
	DEFINE_FUNCTION(USolarisMathLibrary_Int::exec##Name) \
	{ \
		OperandType LhsTemp; \
		OperandType* LhsPtr = nullptr; \
		const void* DereferencedLocalAddress = FReferencePropertyValue::StepDereferencedOperand([&Stack, &LhsTemp, &LhsPtr]() \
		{ \
			LhsPtr = &Stack.StepCompiledInRef<PropertyType, OperandType>(&LhsTemp); \
		}); \
		OperandType& Lhs = *LhsPtr; \
		FProperty* Property = Stack.MostRecentProperty; \
		PARAM_PASSED_BY_VAL(Rhs, PropertyType, OperandType); \
		P_FINISH; \
		/* Stepping Lhs raised an error (an invalidated reference) without AutoRTFM to unwind this, leaving no property. */ \
		if (Stack.bAbortingExecution) \
		{ \
			return; \
		} \
		OperandType Result; \
		if (Operation(Lhs, Rhs, &Result)) \
		{ \
			SaveCompoundAssignmentTarget(Stack, Property, &Lhs, DereferencedLocalAddress); \
			Lhs = Result; \
			*(OperandType*)RESULT_PARAM = Result; \
		} \
		else \
		{ \
			RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_MathIntrinsicCallFailure, Message); \
		} \
	}

#define DEFINE_BINARYEQUALS_INTRINSIC(LibraryClass, OperandType, PropertyType, Operation, Name) \
	DEFINE_FUNCTION(USolarisMathLibrary_Float::exec##Name) \
	{ \
		OperandType LhsTemp; \
		OperandType* LhsPtr = nullptr; \
		const void* DereferencedLocalAddress = FReferencePropertyValue::StepDereferencedOperand([&Stack, &LhsTemp, &LhsPtr]() \
		{ \
			LhsPtr = &Stack.StepCompiledInRef<PropertyType, OperandType>(&LhsTemp); \
		}); \
		OperandType& Lhs = *LhsPtr; \
		FProperty* Property = Stack.MostRecentProperty; \
		PARAM_PASSED_BY_VAL(Rhs, PropertyType, OperandType); \
		P_FINISH; \
		/* Stepping Lhs raised an error (an invalidated reference) without AutoRTFM to unwind this, leaving no property. */ \
		if (Stack.bAbortingExecution) \
		{ \
			return; \
		} \
		SaveCompoundAssignmentTarget(Stack, Property, &Lhs, DereferencedLocalAddress); \
		Lhs = Operation(Lhs, Rhs); \
		*(OperandType*)RESULT_PARAM = Lhs; \
	}

#define DEFINE_COMPARISON_INTRINSIC(LibraryClass, OperandType, PropertyType, Predicate, Name, ...) \
	DEFINE_FUNCTION(LibraryClass::exec##Name) \
	{ \
		PARAM_PASSED_BY_VAL_INITED(Lhs, PropertyType, OperandType, ##__VA_ARGS__); \
		PARAM_PASSED_BY_VAL_INITED(Rhs, PropertyType, OperandType, ##__VA_ARGS__); \
		P_FINISH; \
        *static_cast<TOptional<OperandType>*>(RESULT_PARAM) = \
            (Predicate \
            ? TOptional<OperandType>{ Lhs } \
            : TOptional<OperandType>{}); \
	}

// Writes the result of an equality intrinsic: Lhs, as a value of RuntimeType, if bCondition is true, and failure
// otherwise. The result destination is an FOptionalProperty of FVerseDynamicProperty, written here as a TOptional.
template<typename OperandType>
static FORCEINLINE void SetEqualityResult(void* ResultAddress, bool bCondition, UE::FDynamicallyTypedValueType& RuntimeType, const OperandType& Lhs)
{
	static_assert(!HasIntrusiveUnsetOptionalState<UE::FDynamicallyTypedValue>());
	static_assert(sizeof(TOptional<UE::FDynamicallyTypedValue>) == Align(sizeof(UE::FDynamicallyTypedValue) + 1, alignof(UE::FDynamicallyTypedValue)));
	TOptional<UE::FDynamicallyTypedValue>& Result = *static_cast<TOptional<UE::FDynamicallyTypedValue>*>(ResultAddress);
	if (bCondition)
	{
		UE::FDynamicallyTypedValue& Value = Result.Emplace();
		Value.InitializeAsType(RuntimeType);
		*static_cast<OperandType*>(Value.GetDataPointer()) = Lhs;
	}
	else
	{
		Result.Reset();
	}
}

#define DEFINE_EQUALITY_INTRINSIC(LibraryClass, OperandType, PropertyType, RuntimeType, Condition, Name) \
	DEFINE_FUNCTION(LibraryClass::exec##Name) \
	{ \
		PARAM_PASSED_BY_VAL_INITED(Lhs, PropertyType, OperandType); \
		PARAM_PASSED_BY_VAL_INITED(Rhs, PropertyType, OperandType); \
		P_FINISH; \
		if (!RESULT_PARAM) \
		{ \
			return; \
		} \
		SetEqualityResult(RESULT_PARAM, Condition, RuntimeType::Get(), Lhs); \
	}

DEFINE_OVERFLOW_UNARY_INTRINSIC(USolarisMathLibrary_Int, int64_t, int64_t, FInt64Property, uLang::CheckedI64Negate, Negate, "integer negate overflow")
DEFINE_OVERFLOW_UNARY_INTRINSIC(USolarisMathLibrary_Int, int64_t, int64_t, FInt64Property, uLang::CheckedI64Abs, Abs, "integer abs overflow")

DEFINE_OVERFLOW_BINARY_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, uLang::CheckedI64Add, Add, "integer add overflow")
DEFINE_OVERFLOW_BINARY_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, uLang::CheckedI64Subtract, Subtract, "integer subtract overflow")
DEFINE_OVERFLOW_BINARY_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, uLang::CheckedI64Multiply, Multiply, "integer multiply overflow")

DEFINE_FUNCTION(USolarisMathLibrary_Int::execBitAnd)
{
	PARAM_PASSED_BY_VAL_INITED(Lhs, FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Rhs, FInt64Property, int64_t);
	P_FINISH;
	*(int64_t*)RESULT_PARAM = Lhs & Rhs;
}

DEFINE_FUNCTION(USolarisMathLibrary_Int::execBitOr)
{
	PARAM_PASSED_BY_VAL_INITED(Lhs, FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Rhs, FInt64Property, int64_t);
	P_FINISH;
	*(int64_t*)RESULT_PARAM = Lhs | Rhs;
}

DEFINE_FUNCTION(USolarisMathLibrary_Int::execBitXor)
{
	PARAM_PASSED_BY_VAL_INITED(Lhs, FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Rhs, FInt64Property, int64_t);
	P_FINISH;
	*(int64_t*)RESULT_PARAM = Lhs ^ Rhs;
}

DEFINE_FUNCTION(USolarisMathLibrary_Int::execBitNot)
{
	PARAM_PASSED_BY_VAL_INITED(Value, FInt64Property, int64_t);
	P_FINISH;
	*(int64_t*)RESULT_PARAM = ~Value;
}

static bool VerseCheckedShiftLeft(int64_t Value, int64_t Count, int64_t* OutResult)
{
	if (Value == 0)
	{
		*OutResult = 0;
		return true;
	}
	if (Count >= 64 || Value > (TNumericLimits<int64>::Max() >> Count) || Value < -(TNumericLimits<int64>::Max() >> Count) - 1)
	{
		return false;
	}
	*OutResult = Value << Count;
	return true;
}

DEFINE_FALLIBLE_BINARY_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, Rhs >= 0, VerseCheckedShiftLeft, BitShiftLeft, "integer shift left overflow")

DEFINE_FUNCTION(USolarisMathLibrary_Int::execBitShiftRight)
{
	PARAM_PASSED_BY_VAL_INITED(Value, FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Count, FInt64Property, int64_t);
	P_FINISH;
	*static_cast<TOptional<int64_t>*>(RESULT_PARAM) = Count >= 0 ? Value >> FMath::Min<int64_t>(Count, 63) : TOptional<int64_t>();
}

DEFINE_FUNCTION(USolarisMathLibrary_Int::execDivide)
{
	PARAM_PASSED_BY_VAL_INITED(Left, FInt64Property, int64);
	PARAM_PASSED_BY_VAL_INITED(Right, FInt64Property, int64);
	P_FINISH;
	*static_cast<TOptional<FVerseRational>*>(RESULT_PARAM) = Right == 0? TOptional<FVerseRational>{} : TOptional<FVerseRational>{{Left, Right}};
}

DEFINE_OVERFLOW_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, uLang::CheckedI64Add, AddEquals, "integer add overflow")
DEFINE_OVERFLOW_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, uLang::CheckedI64Subtract, SubtractEquals, "integer subtract overflow")
DEFINE_OVERFLOW_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Int, int64_t, FInt64Property, uLang::CheckedI64Multiply, MultiplyEquals, "integer multiply overflow")

DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Int, int64, FInt64Property, Lhs >  Rhs, Greater)
DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Int, int64, FInt64Property, Lhs >= Rhs, GreaterEqual)
DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Int, int64, FInt64Property, Lhs <  Rhs, Less)
DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Int, int64, FInt64Property, Lhs <= Rhs, LessEqual)
DEFINE_EQUALITY_INTRINSIC(USolarisMathLibrary_Int, int64, FInt64Property, UE::Verse::FRuntimeTypeInt64, Lhs == Rhs, Equal)
DEFINE_EQUALITY_INTRINSIC(USolarisMathLibrary_Int, int64, FInt64Property, UE::Verse::FRuntimeTypeInt64, Lhs != Rhs, NotEqual)

DEFINE_FUNCTION(USolarisMathLibrary_Int::execCheckConstrainedInt)
{
	Stack.MostRecentProperty = nullptr;
	PARAM_PASSED_BY_VAL_INITED(Min,   FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Max,   FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Value, FInt64Property, int64_t);

	P_FINISH;
	*static_cast<TOptional<int64_t>*>(RESULT_PARAM) = (Min <= Value && Value <= Max) ? Value : TOptional<int64_t>();
}

DEFINE_FUNCTION(USolarisMathLibrary_Rational::execMakeRationalFromInt)
{
	PARAM_PASSED_BY_VAL_INITED(Int, FInt64Property, int64_t);
	P_FINISH;
	*static_cast<FVerseRational*>(RESULT_PARAM) = FVerseRational{Int, 1};
}

DEFINE_FUNCTION(USolarisMathLibrary_Rational::execCeil)
{
	PARAM_PASSED_BY_VAL_INITED(Val, FStructProperty, FVerseRational);
	P_FINISH;
	if (auto Result = uLang::CheckedI64DivideAndRoundUp(Val.Numerator, Val.Denominator))
	{
		*static_cast<int64_t*>(RESULT_PARAM) = *Result;
	}
	else
	{
		RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_IntegerOverflow, "integer divide overflow");
	}
}

DEFINE_FUNCTION(USolarisMathLibrary_Rational::execFloor)
{
	PARAM_PASSED_BY_VAL_INITED(Val, FStructProperty, FVerseRational);
	P_FINISH;
	if (auto Result = uLang::CheckedI64DivideAndRoundDown(Val.Numerator, Val.Denominator))
	{
		*static_cast<int64_t*>(RESULT_PARAM) = *Result;
	}
	else
	{
		RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_IntegerOverflow, "integer divide overflow");
	}
}

DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatGreater(Lhs, Rhs), Greater)
DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatGreaterEqual(Lhs, Rhs), GreaterEqual)
DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatLess(Lhs, Rhs), Less)
DEFINE_COMPARISON_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatLessEqual(Lhs, Rhs), LessEqual)
DEFINE_EQUALITY_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, UE::Verse::FRuntimeTypeFloat, uLang::CMath::FloatEqual(Lhs, Rhs), Equal)
DEFINE_EQUALITY_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, UE::Verse::FRuntimeTypeFloat, !uLang::CMath::FloatEqual(Lhs, Rhs), NotEqual)

DEFINE_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatAdd, AddEquals)
DEFINE_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatSubtract, SubtractEquals)
DEFINE_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatMultiply, MultiplyEquals)
DEFINE_BINARYEQUALS_INTRINSIC(USolarisMathLibrary_Float, double, FDoubleProperty, uLang::CMath::FloatDivide, DivideEquals)

DEFINE_FUNCTION(USolarisMathLibrary_Float::execCheckConstrainedFloat)
{
	Stack.MostRecentProperty = nullptr;
	PARAM_PASSED_BY_VAL_INITED(Min, FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Max, FInt64Property, int64_t);
	PARAM_PASSED_BY_VAL_INITED(Value, FDoubleProperty, double);

	P_FINISH;
	int64_t ValueRank = uLang::CMath::FloatRanking(Value);
	*static_cast<TOptional<double>*>(RESULT_PARAM) = (Min <= ValueRank && ValueRank <= Max) ? Value : TOptional<double>();
}

static FORCEINLINE void ExecEnumEquality(FFrame& Stack, RESULT_DECL, bool bEqual)
{
	P_GET_OBJECT(UEnum, Enum);
	PARAM_PASSED_BY_VAL_INITED(Lhs, FByteProperty, UE::Verse::EVerseAnyEnum);
	PARAM_PASSED_BY_VAL_INITED(Rhs, FByteProperty, UE::Verse::EVerseAnyEnum);
	P_FINISH;
	if (!RESULT_PARAM || Stack.bAbortingExecution)
	{
		return;
	}

	// The code generator only calls this for two operands of the same enum type.
	UE::Verse::FRuntimeTypeEnum& RuntimeType = UE::Verse::FRuntimeTypeEnum::Get(Enum);
	SetEqualityResult(RESULT_PARAM, RuntimeType.AreIdentical(Lhs, Rhs) == bEqual, RuntimeType, Lhs);
}

DEFINE_FUNCTION(USolarisMathLibrary_Enum::execEqual)
{
	ExecEnumEquality(Stack, RESULT_PARAM, true);
}

DEFINE_FUNCTION(USolarisMathLibrary_Enum::execNotEqual)
{
	ExecEnumEquality(Stack, RESULT_PARAM, false);
}

DEFINE_FUNCTION(USolarisMathLibrary_Float::execFloatToBits)
{
	PARAM_PASSED_BY_VAL_INITED(X, FDoubleProperty, double);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	const uint64 Bits = ::Verse::VFloat(X).ToCanonicalBits();
	if (Bits > static_cast<uint64>(INT64_MAX))
	{
		RAISE_VERSE_RUNTIME_ERROR(Verse::ERuntimeDiagnostic::ErrRuntime_IntegerOverflow, "the encoding of a negative float exceeds the range of a 64-bit integer");
		*(int64*)RESULT_PARAM = 0;
		return;
	}
	*(int64*)RESULT_PARAM = static_cast<int64>(Bits);
}

DEFINE_FUNCTION(USolarisMathLibrary_Float::execBitsToFloat)
{
	PARAM_PASSED_BY_VAL_INITED(Bits, FInt64Property, int64);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	*static_cast<TOptional<double>*>(RESULT_PARAM) = Bits >= 0
		? TOptional<double>(::Verse::VFloat::FromBitsCanonical(static_cast<uint64>(Bits)).AsDouble())
		: TOptional<double>();
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execMakeLiteral)
{
	verse::string* ResultString;
	FVerseStringProperty* StringProperty = nullptr;
	const bool bWriteToResultParam = (*Stack.Code == EX_StringConst);
	if (bWriteToResultParam)
	{
		// No destination operand was emitted so write to the address provided by the enclosing
		// expression (ie, a field of an EX_StructConst)
		ResultString = static_cast<verse::string*>(RESULT_PARAM);
	}
	else
	{
		Stack.MostRecentProperty = nullptr;
		Stack.StepCompiledIn<FVerseStringProperty>(NULL);
		void* StringAddr = Stack.MostRecentPropertyAddress;
		ResultString = reinterpret_cast<verse::string*>(StringAddr);
		StringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);
	}

	if (bWriteToResultParam || (!Stack.bAbortingExecution && StringProperty))
	{
		ResultString->Reset();
	}

	// Expect a variable number of EX_StringConst arguments.
	// The resulting string is created by joining them with '\0' characters in between.
	while (*Stack.Code == EX_StringConst)
	{
		++Stack.Code;

		int32 StringLength = 0;
		const uint8* StringStart = Stack.Code;

		while (*Stack.Code != '\0')
		{
			++Stack.Code;
			++StringLength;
		}
		++Stack.Code; // skip null terminator

		if (bWriteToResultParam || (!Stack.bAbortingExecution && StringProperty))
		{
			FUtf8StringView InputString((const char*)StringStart, StringLength);
			*ResultString += InputString;

			if (*Stack.Code == EX_StringConst)
			{
				UTF8CHAR ZeroSeparator[1] = {UTF8TEXT('\0')};
				*ResultString += FUtf8StringView(ZeroSeparator, 1);
			}
		}
	};

	P_FINISH;
	if (!bWriteToResultParam && !Stack.bAbortingExecution)
	{
		check(StringProperty);
	}
}

namespace {
struct SChar8Link
{
	verse::char8 Value;
	SChar8Link* Next;
};
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execMake)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(nullptr);
	void* StringAddress = Stack.MostRecentPropertyAddress;
	FVerseStringProperty* StringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);
	// Unroll one iteration to avoid special casing the first iteration.
	if (*Stack.Code != EX_EndFunctionParms)
	{
		FFieldClass* CharPropertyClass = StringProperty ? StringProperty->Inner->GetClass() : FByteProperty::StaticClass();
		SChar8Link First;
		Stack.StepCompiledIn(&First.Value, CharPropertyClass);
		SChar8Link* Prev = &First;
		std::size_t Length = 1;
		for (; *Stack.Code != EX_EndFunctionParms; ++Length)
		{
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable:6263)
#endif
			SChar8Link* Current = static_cast<SChar8Link*>(FMemory_Alloca_Aligned(sizeof(SChar8Link), alignof(SChar8Link)));
#ifdef _MSC_VER
#pragma warning(pop)
#endif
			Stack.StepCompiledIn(&Current->Value, CharPropertyClass);
			Prev->Next = Current;
			Prev = Current;
		}
		P_FINISH;
		if (Stack.bAbortingExecution)
		{
			return;
		}
		check(StringProperty);
		verse::string& String = *static_cast<verse::string*>(StringAddress);
		String.Reset(Length);
		{
			SChar8Link* Current = &First;
			for (std::size_t I = Length; I; --I)
			{
				String += FUtf8StringView(&Current->Value, 1);
				Current = Current->Next;
			}
		}
		return;
	}
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(StringProperty);
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execLength)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	void* StringAddr = Stack.MostRecentPropertyAddress;
	FVerseStringProperty* StringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(StringProperty);

	const verse::string* String = (const verse::string*)StringAddr;
	*(int64*)RESULT_PARAM = String->Len();
}

static verse::string ConcatVerseStrings(const verse::string& Lhs, const verse::string& Rhs, int32 SummedCount)
{
	FUtf8String Sum;
	Sum.Reserve(SummedCount);
	Sum.AppendChars(GetData(Lhs), Lhs.Len());
	Sum.AppendChars(GetData(Rhs), Rhs.Len());
	return verse::string(MoveTemp(Sum));
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execConcat)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	void* LhsStringAddr = Stack.MostRecentPropertyAddress;
	FVerseStringProperty* LhsStringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);

	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	void* RhsStringAddr = Stack.MostRecentPropertyAddress;
	FVerseStringProperty* RhsStringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(LhsStringProperty && RhsStringProperty);

	const verse::string* LhsString = (const verse::string*)LhsStringAddr;
	const verse::string* RhsString = (const verse::string*)RhsStringAddr;

	size_t SummedCount = static_cast<size_t>(LhsString->Len()) + static_cast<size_t>(RhsString->Len());
	if (UNLIKELY(SummedCount > INT32_MAX))
	{
		RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_InvalidStringLength);
		return;
	}
	*(verse::string*)RESULT_PARAM = ConcatVerseStrings(*LhsString, *RhsString, IntCastChecked<int32>(SummedCount));
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execConcatEquals)
{
	Stack.MostRecentProperty = nullptr;
	const void* DereferencedLocalAddress = FReferencePropertyValue::StepDereferencedOperand([&Stack]()
	{
		Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	});
	void* LhsStringAddr = Stack.MostRecentPropertyAddress;
	FVerseStringProperty* LhsStringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);

	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	void* RhsStringAddr = Stack.MostRecentPropertyAddress;

	P_FINISH;
	// Stepping the left side raises ErrRuntime_InvalidRef, leaving no property, if a container it goes through changed
	// during the right side. Without AutoRTFM the error doesn't unwind, so this returns instead.
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(LhsStringProperty);
	check(Stack.MostRecentProperty->IsA<FVerseStringProperty>());

	verse::string* LhsString = (verse::string*)LhsStringAddr;
	const verse::string* RhsString = (const verse::string*)RhsStringAddr;

	size_t SummedCount = static_cast<size_t>(LhsString->Len()) + static_cast<size_t>(RhsString->Len());
	if (UNLIKELY(SummedCount > INT32_MAX))
	{
		RAISE_VERSE_RUNTIME_ERROR_CODE(Verse::ERuntimeDiagnostic::ErrRuntime_InvalidStringLength);
		return;
	}

	if (!Verse::Stm::StmActive())
	{
		if (LhsString == RhsString)
		{
			*LhsString = ConcatVerseStrings(*LhsString, *RhsString, IntCastChecked<int32>(SummedCount));
		}
		else
		{
			*LhsString += *RhsString;
		}
	}
	else
	{
		verse::string Concatenated = ConcatVerseStrings(*LhsString, *RhsString, IntCastChecked<int32>(SummedCount));
		SaveCompoundAssignmentTarget(Stack, LhsStringProperty, LhsStringAddr, DereferencedLocalAddress);
		*LhsString = MoveTemp(Concatenated);
	}

	LhsStringProperty->CopySingleValue(RESULT_PARAM, LhsStringAddr);
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execCall)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	void* StringAddr = Stack.MostRecentPropertyAddress;
	FVerseStringProperty* StringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);

	P_GET_PROPERTY(FInt64Property, Index);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(StringProperty);
	const verse::string* String = (const verse::string*)StringAddr;
	P_NATIVE_BEGIN;

	Stack.MostRecentProperty = StringProperty->Inner;
	FOptionalPropertyLayout ResultLayout(StringProperty->Inner);

	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(StringAddr))
	{
		Proxy->AppendArg(Index);
		Proxy->SetResultTypeOptionOf(StringProperty->Inner);
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		void* ResultValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(Proxy->GetResultAddress());
		StringProperty->Inner->InitializeValue(ResultValuePointer);
		if (RESULT_PARAM)
		{
			Proxy->MapTo(RESULT_PARAM);
			StringProperty->Inner->CopySingleValue(RESULT_PARAM, Proxy->GetResultAddress());
		}
		return;
	}

	if (Index >= 0 && Index < String->Len())
	{
		using StringIndexType = decltype(String->Len());
		const verse::char8* ElementPointer = &(*String)[IntCastChecked<StringIndexType>(Index)];
		Stack.MostRecentPropertyAddress = (uint8*)ElementPointer;
		if (RESULT_PARAM)
		{
			void* ResultValuePointer = ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM);
			StringProperty->Inner->CopySingleValue(ResultValuePointer, ElementPointer);
		}
	}
	else if (RESULT_PARAM)
	{
		ResultLayout.MarkUnset(RESULT_PARAM);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execRefCall)
{
	const TReferenceOperand<FVerseStringProperty> StringOperand = TReferenceOperand<FVerseStringProperty>::Step(Stack);
	FVerseStringProperty* StringProperty = StringOperand.Property;
	void* StringAddr = StringOperand.Address;

	P_GET_PROPERTY(FInt64Property, Index);

	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(StringProperty);
	const verse::string* String = (const verse::string*)StringAddr;
	P_NATIVE_BEGIN;

	if (StringOperand.RaiseRuntimeErrorIfInvalid())
	{
		return;
	}

	Stack.MostRecentProperty = StringProperty->Inner;
	FReferencePropertyHelper ResultHelper;

	if (auto* Proxy = CVerseClassVarProxy::FindProxyOf(StringAddr))
	{
		Proxy->AppendArg(Index);
		Proxy->SetResultTypeReferenceTo(StringProperty->Inner);
		Stack.MostRecentPropertyAddress = Proxy->GetResultAddress();

		if (RESULT_PARAM)
		{
			Proxy->MapTo(RESULT_PARAM);
			ResultHelper.Set(RESULT_PARAM, StringProperty->Inner, Stack.MostRecentPropertyAddress);
		}

		return;
	}

	if (Index >= 0 && Index < String->Len())
	{
		using StringIndexType = decltype(String->Len());
		const verse::char8* ElementPointer = &(*String)[IntCastChecked<StringIndexType>(Index)];
		Stack.MostRecentPropertyAddress = (uint8*)ElementPointer;
		if (RESULT_PARAM)
		{
			ResultHelper.SetElement(RESULT_PARAM, StringOperand.Reference, StringProperty, StringAddr, StringProperty->Inner, Stack.MostRecentPropertyAddress, IntCastChecked<int32>(Index), StringOperand.bInLocalFrame);
		}
	}
	else if (RESULT_PARAM)
	{
		ResultHelper.Set(RESULT_PARAM, StringProperty->Inner, nullptr);
	}
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execUncheckedCall)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(nullptr);
	FVerseStringProperty* StringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);
	const verse::string* String = (const verse::string*)Stack.MostRecentPropertyAddress;
	P_GET_PROPERTY(FInt64Property, Index);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(StringProperty);
	P_NATIVE_BEGIN;
	check(Index < String->Len());
	using StringIndexType = decltype(String->Len());
	*(verse::char8*)RESULT_PARAM = (*String)[IntCastChecked<StringIndexType>(Index)];
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execAdd)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(nullptr);
	FVerseStringProperty* StringProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);
	verse::string* String = (verse::string*)Stack.MostRecentPropertyAddress;
	P_GET_PROPERTY(FByteProperty, Character);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(StringProperty);

	P_NATIVE_BEGIN;
	*String += FUtf8StringView((const char*)&Character, 1);
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisMathLibrary_String::execMove)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(nullptr);
	FVerseStringProperty* DestProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);
	verse::string* Destination = (verse::string*)Stack.MostRecentPropertyAddress;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(nullptr);
	FVerseStringProperty* SourceProperty = ExactCastField<FVerseStringProperty>(Stack.MostRecentProperty);
	verse::string* Source = (verse::string*)Stack.MostRecentPropertyAddress;
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(DestProperty && SourceProperty);

	P_NATIVE_BEGIN;
	*Destination = uLang::Move(*Source);
	P_NATIVE_END;
}

//
// Character conversion intrinsics, exposed in Verse as extension data members:
//
//   C.ToCodeUnit()      char   -> int      always succeeds
//   C.ToCodePoint()     char32 -> int      always succeeds
//   N.ToChar[]          int    -> char     fails outside 0-255
//   N.ToChar32[]        int    -> char32   fails above 0x10FFFF or on a surrogate
//   C.ToAsciiChar32[]   char   -> char32   fails above 0x7F
//   C.ToChars()         char32 -> []char   UTF-8, 1-4 bytes
//
// `char` is an FByteProperty (uint8) and `char32` an FIntProperty (int32); see the
// traits in VersePropertyGenerator.cpp. These must stay behaviourally identical to
// the VerseVM implementations in VVMIntrinsics.cpp -- both backends are covered by
// Tests/Intrinsics/CharConversionExtensionMethods.versetest.
//
// Each is called as `Receiver.Method()`, so the code generator emits the receiver as
// the implicit first argument and then the call's own argument tuple. That tuple is
// empty, but it is still emitted as a parameter, so every thunk below steps over it
// before P_FINISH. The VerseVM implementations see the same two arguments.
//

DEFINE_FUNCTION(USolarisMathLibrary_Char::execToCodeUnit)
{
	P_GET_PROPERTY(FByteProperty, Byte);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	*(int64*)RESULT_PARAM = static_cast<int64>(Byte);
}

DEFINE_FUNCTION(USolarisMathLibrary_Char::execToCodePoint)
{
	P_GET_PROPERTY(FIntProperty, Character);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	*(int64*)RESULT_PARAM = static_cast<int64>(Character);
}

DEFINE_FUNCTION(USolarisMathLibrary_Char::execToChar)
{
	P_GET_PROPERTY(FInt64Property, Value);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	*(TOptional<uint8>*)RESULT_PARAM = (Value >= 0 && Value <= 255)
		? TOptional<uint8>{static_cast<uint8>(Value)}
		: TOptional<uint8>{};
}

DEFINE_FUNCTION(USolarisMathLibrary_Char::execToChar32)
{
	P_GET_PROPERTY(FInt64Property, CodePoint);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	// ENCODED_SURROGATE_END_CODEPOINT is 0x10FFFF, the last Unicode code point. Surrogates
	// are excluded because they are a UTF-16 encoding device, not scalar values of their own.
	// Deliberately not StringConv::IsValidCodepoint, which also rejects the noncharacters
	// U+FFFE and U+FFFF; those are perfectly good scalar values. Keep in step with
	// VIntrinsics::ToChar32FromIntImpl.
	const bool bIsScalar = CodePoint >= 0
		&& CodePoint <= ENCODED_SURROGATE_END_CODEPOINT
		&& !StringConv::IsHighSurrogate(static_cast<uint32>(CodePoint))
		&& !StringConv::IsLowSurrogate(static_cast<uint32>(CodePoint));
	*(TOptional<int32>*)RESULT_PARAM = bIsScalar
		? TOptional<int32>{static_cast<int32>(CodePoint)}
		: TOptional<int32>{};
}

DEFINE_FUNCTION(USolarisMathLibrary_Char::execToAsciiChar32)
{
	P_GET_PROPERTY(FByteProperty, Byte);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;
	// ASCII only: `char` is a UTF-8 byte, and 128-255 are multi-byte sequence
	// components rather than characters in their own right.
	*(TOptional<int32>*)RESULT_PARAM = (Byte <= 0x7F)
		? TOptional<int32>{static_cast<int32>(Byte)}
		: TOptional<int32>{};
}

DEFINE_FUNCTION(USolarisMathLibrary_Char::execToChars)
{
	P_GET_PROPERTY(FIntProperty, Character);
	Stack.StepCompiledIn<FStructProperty>(nullptr); // Empty argument tuple
	P_FINISH;

	// A `char32` is a valid scalar by construction, so no range check is needed.
	//
	// Hand-rolled rather than calling FPlatformString::Convert or Utf8FromCodepoint, because
	// those substitute '?' for anything StringConv::IsValidCodepoint rejects -- which includes
	// the noncharacters U+FFFE and U+FFFF. `ToChar32[]` accepts those, so going through the
	// engine helper would silently break the `C.ToChars()` round trip for them.
	//
	// UTF-8 spreads a code point over a lead byte carrying a length prefix followed by
	// continuation bytes, each holding the next six bits:
	//
	//   <= 0x7F      0xxxxxxx                                the code point unchanged
	//   <= 0x7FF     110xxxxx 10xxxxxx                       11 payload bits
	//   <= 0xFFFF    1110xxxx 10xxxxxx 10xxxxxx              16 payload bits
	//   otherwise    11110xxx 10xxxxxx 10xxxxxx 10xxxxxx     21 payload bits
	//
	// So each lead byte ors in its prefix (0xC0, 0xE0, 0xF0) over the top bits, and every
	// continuation byte is 0x80 or'd with the next six bits down, masked with 0x3F.
	// int32 rather than uint32 here (unlike the VerseVM copy): verse::string::Reset and
	// FUtf8StringView both take int32, whereas VArray::New takes uint32.
	const uint32 CodePoint = static_cast<uint32>(Character);
	verse::char8 Utf8Bytes[4];
	int32 NumBytes;
	if (CodePoint <= 0x7F)
	{
		Utf8Bytes[0] = static_cast<verse::char8>(CodePoint);
		NumBytes = 1;
	}
	else if (CodePoint <= 0x7FF)
	{
		Utf8Bytes[0] = static_cast<verse::char8>(0xC0 | ((CodePoint >> 6) & 0x1F));
		Utf8Bytes[1] = static_cast<verse::char8>(0x80 | (CodePoint & 0x3F));
		NumBytes = 2;
	}
	else if (CodePoint <= 0xFFFF)
	{
		Utf8Bytes[0] = static_cast<verse::char8>(0xE0 | ((CodePoint >> 12) & 0x0F));
		Utf8Bytes[1] = static_cast<verse::char8>(0x80 | ((CodePoint >> 6) & 0x3F));
		Utf8Bytes[2] = static_cast<verse::char8>(0x80 | (CodePoint & 0x3F));
		NumBytes = 3;
	}
	else
	{
		Utf8Bytes[0] = static_cast<verse::char8>(0xF0 | ((CodePoint >> 18) & 0x07));
		Utf8Bytes[1] = static_cast<verse::char8>(0x80 | ((CodePoint >> 12) & 0x3F));
		Utf8Bytes[2] = static_cast<verse::char8>(0x80 | ((CodePoint >> 6) & 0x3F));
		Utf8Bytes[3] = static_cast<verse::char8>(0x80 | (CodePoint & 0x3F));
		NumBytes = 4;
	}

	verse::string& Result = *static_cast<verse::string*>(RESULT_PARAM);
	Result.Reset(NumBytes);
	Result += FUtf8StringView(Utf8Bytes, NumBytes);
}

DEFINE_FUNCTION(USolarisMathLibrary_Bool::execQuery)
{
	P_GET_UBOOL(Bool);
	P_FINISH;
	// It's weird, but because e?=:e, and :true=false, this should return false or fail.
	*(TOptional<bool>*)RESULT_PARAM = Bool ? TOptional<bool>{false} : TOptional<bool>{};
}

DEFINE_FUNCTION(USolarisMathLibrary_Option::execQuery)
{
	// Just pass through the option value. The fallible call ABI will do the actual work.
	Stack.StepCompiledIn<FOptionalProperty>(RESULT_PARAM);
	P_FINISH;
}
#endif
