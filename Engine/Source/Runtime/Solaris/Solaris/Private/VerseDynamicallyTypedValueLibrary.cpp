// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "VerseDynamicallyTypedValueLibrary.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseDynamicallyTypedValueLibrary)

#if WITH_VERSE_BPVM
#include "UObject/PropertyOptional.h"
#include "ULangUEUtils.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/Script.h"
#include "UObject/ScriptMacros.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "PropertyReference.h"
#include "VerseRuntimeType.h"
#include "VerseRuntimeTypeProperty.h"
#include "VerseStm.h"
#include "VerseValue.h"
#include "VerseClassVarProxy.h"
#include "VerseVM/VVMRuntimeError.h"


#define IMPLEMENT_MAKE_RUNTIME_TYPE(TypeName) \
	DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeType##TypeName) \
	{ \
		P_FINISH; \
		UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM); \
		*Result = &UE::Verse::FRuntimeType##TypeName::Get(); \
	}

IMPLEMENT_MAKE_RUNTIME_TYPE(Dynamic);
IMPLEMENT_MAKE_RUNTIME_TYPE(Logic);
IMPLEMENT_MAKE_RUNTIME_TYPE(Float);
IMPLEMENT_MAKE_RUNTIME_TYPE(Char8);
IMPLEMENT_MAKE_RUNTIME_TYPE(Char32);
IMPLEMENT_MAKE_RUNTIME_TYPE(Int64);
IMPLEMENT_MAKE_RUNTIME_TYPE(Rational);
IMPLEMENT_MAKE_RUNTIME_TYPE(String);
IMPLEMENT_MAKE_RUNTIME_TYPE(Name);
IMPLEMENT_MAKE_RUNTIME_TYPE(Class);
IMPLEMENT_MAKE_RUNTIME_TYPE(Object);
IMPLEMENT_MAKE_RUNTIME_TYPE(Function);

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeArray)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, ElementType);
	P_FINISH;

	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = &UE::Verse::FRuntimeTypeArray::Get(*ElementType);
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeMap)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, KeyType);
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, ValueType);
	P_FINISH;

	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = &UE::Verse::FRuntimeTypeMap::Get(*KeyType, *ValueType);
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeOption)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, ValueType);
	P_FINISH;

	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = &UE::Verse::FRuntimeTypeOption::Get(*ValueType);
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeReference)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, ValueType);
	P_FINISH;

	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = &UE::Verse::FRuntimeTypeReference::Get(*ValueType);
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeTuple)
{
	// Read a variable number of UE::FDynamicallyTypedValue arguments.
	TArray<UE::Verse::FRuntimeType*> ElementTypes;
	ElementTypes.Reserve(8);

	while (*Stack.Code != EX_EndFunctionParms)
	{
		UE::Verse::FRuntimeType* ElementType = nullptr;
		Stack.StepCompiledIn<FVerseRuntimeTypeProperty>(&ElementType);
		ElementTypes.Add(ElementType);
	};
	P_FINISH;

	UE::Verse::FRuntimeType* ResultType = nullptr;
	UE_AUTORTFM_OPEN
	{
		TArray<UE::Verse::FRuntimeType*> OutElementTypes = ElementTypes;

		ResultType = &UE::Verse::FRuntimeTypeTuple::Get(MoveTemp(OutElementTypes));
	};

	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = ResultType;
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeStruct)
{
	P_GET_OBJECT(UScriptStruct, Struct);
	P_FINISH;
	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = &UE::Verse::FRuntimeTypeStruct::Get(Struct);
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execMakeRuntimeTypeEnum)
{
	P_GET_OBJECT(UEnum, Enum);
	P_FINISH;
	UE::Verse::FRuntimeType** Result = static_cast<UE::Verse::FRuntimeType**>(RESULT_PARAM);
	*Result = &UE::Verse::FRuntimeTypeEnum::Get(Enum);
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execConvertToDynamicallyTypedValue)
{
	UE::FDynamicallyTypedValue* Result = static_cast<UE::FDynamicallyTypedValue*>(RESULT_PARAM);

	P_GET_PROPERTY(FVerseRuntimeTypeProperty, RuntimeType);
	Result->InitializeAsType(*RuntimeType);

	if (UE::Verse::FRuntimeType::EKind::Reference == static_cast<UE::Verse::FRuntimeType&>(Result->GetType()).Kind)
	{
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.StepCompiledIn<FProperty>(nullptr);
		FProperty* PointeeProperty = Stack.MostRecentProperty;
		void* PointeeAddress = Stack.MostRecentPropertyAddress;
		P_FINISH;
		if (Stack.bAbortingExecution)
		{
			return;
		}
		auto& RefType = static_cast<UE::Verse::FRuntimeTypeReference&>(Result->GetType());
		RefType.SetRef(Result->GetDataPointer(), PointeeProperty, PointeeAddress);
		return;
	}

	Stack.StepCompiledIn<FProperty>(Result->GetDataPointer());
	P_FINISH;
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execConvertFromDynamicallyTypedValue)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, RuntimeType);
	P_GET_PROPERTY_REF(FVerseDynamicProperty, DynamicallyTypedValue);
	P_FINISH;
	if (Stack.bAbortingExecution || !RESULT_PARAM)
	{
		return;
	}

	RuntimeType->DestroyValue(RESULT_PARAM);
	if (!RuntimeType->TryInitializeValueFrom(RESULT_PARAM, &DynamicallyTypedValue, UE::Verse::FRuntimeTypeDynamic::Get()))
	{
		RAISE_VERSE_RUNTIME_ERROR_CODE(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidConversion);
	}
}

// Gives the box the representation `RuntimeType`, keeping its value. When an STM transaction is active, moves the
// old box into StmList before replacing its storage so earlier undo entries into that storage stay valid.
static bool ConvertDynamicallyTypedValue(
	UE::FDynamicallyTypedValue& DynamicallyTypedValue,
	UE::Verse::FRuntimeType& RuntimeType,
	FProperty* BoxProperty,
	bool bBoxInLocalFrame)
{
	if (&RuntimeType != &DynamicallyTypedValue.GetType())
	{
		if (&DynamicallyTypedValue.GetType() == &UE::FDynamicallyTypedValue::NullType())
		{
			RAISE_VERSE_RUNTIME_ERROR_CODE(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidConversion);
			return false;
		}
		UE::FDynamicallyTypedValue Converted;
		if (!Converted.TryInitializeFrom(RuntimeType, &DynamicallyTypedValue, UE::Verse::FRuntimeTypeDynamic::Get()))
		{
			RAISE_VERSE_RUNTIME_ERROR_CODE(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidConversion);
			return false;
		}
		if (BoxProperty && ::Verse::Stm::StmActive())
		{
			::Verse::Stm::StmSave(BoxProperty, &DynamicallyTypedValue, bBoxInLocalFrame);
		}
		DynamicallyTypedValue = MoveTemp(Converted);
	}
	return true;
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execDataOfDynamicallyTypedValue)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, RuntimeType);
	P_GET_PROPERTY_REF(FVerseDynamicProperty, DynamicallyTypedValue);
	P_GET_OBJECT(FProperty, Property);
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);
	uint8* ScratchAddress = Stack.MostRecentPropertyAddress;
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(Property);

	if (RuntimeType != &DynamicallyTypedValue.GetType() && ::Verse::Stm::StmActive())
	{
		// Leave the box untouched while an STM transaction is open so rvalue reads neither free storage
		// that earlier undo entries point into nor log read-only conversions into StmList.
		uint8* ConvertedAddress = RESULT_PARAM ? static_cast<uint8*>(RESULT_PARAM) : ScratchAddress;
		check(ConvertedAddress);
		RuntimeType->DestroyValue(ConvertedAddress);
		if (!RuntimeType->TryInitializeValueFrom(ConvertedAddress, &DynamicallyTypedValue, UE::Verse::FRuntimeTypeDynamic::Get()))
		{
			Stack.MostRecentProperty = nullptr;
			Stack.MostRecentPropertyAddress = nullptr;
			RAISE_VERSE_RUNTIME_ERROR_CODE(::Verse::ERuntimeDiagnostic::ErrRuntime_InvalidConversion);
			return;
		}
		Stack.MostRecentProperty = Property;
		Stack.MostRecentPropertyAddress = ConvertedAddress;
		return;
	}

	if (!ConvertDynamicallyTypedValue(DynamicallyTypedValue, *RuntimeType, nullptr, false))
	{
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		return;
	}

	Stack.MostRecentProperty = Property;
	Stack.MostRecentPropertyAddress = static_cast<uint8*>(DynamicallyTypedValue.GetDataPointer());

	if (RESULT_PARAM)
	{
		DynamicallyTypedValue.GetType().DestroyValue(RESULT_PARAM);
		DynamicallyTypedValue.GetType().InitializeValueFromCopy(RESULT_PARAM, DynamicallyTypedValue.GetDataPointer());
	}
}

// Steps from a reference to a box to a reference to its data, with the box given the representation `RuntimeType` as
// DataOfDynamicallyTypedValue gives it. The result records the data and is chained to the box's reference, so a use
// checks that the box still holds the data and the containers the box is in (FReferencePropertyValue::InitBoxData).
DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execRefDataOfDynamicallyTypedValue)
{
	P_GET_PROPERTY(FVerseRuntimeTypeProperty, RuntimeType);
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FReferenceProperty>(nullptr);
	const FReferencePropertyValue* BoxReference = reinterpret_cast<const FReferencePropertyValue*>(Stack.MostRecentPropertyAddress);
	P_GET_OBJECT(FProperty, Property);
	P_FINISH;
	if (Stack.bAbortingExecution)
	{
		return;
	}
	check(BoxReference && Property);
	check(BoxReference != RESULT_PARAM); // EmitDataOfDynamicLValueReference uses a separate source temporary.
	check(CastField<FVerseDynamicProperty>(BoxReference->Property));
	// A box is never reached through an accessor proxy: a field whose type is a type parameter cannot have accessors, and
	// a parametric interface cannot have mutable members. This would read the proxy's unpopulated result if it were.
	check(!CVerseClassVarProxy::FindProxyOf(BoxReference->PropertyAddress));
	if (BoxReference->RaiseRuntimeErrorIfInvalid())
	{
		return;
	}

	UE::FDynamicallyTypedValue& DynamicallyTypedValue = *reinterpret_cast<UE::FDynamicallyTypedValue*>(BoxReference->PropertyAddress);
	if (!ConvertDynamicallyTypedValue(DynamicallyTypedValue, *RuntimeType, BoxReference->Property, BoxReference->bInLocalFrame))
	{
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		return;
	}

	Stack.MostRecentProperty = Property;
	Stack.MostRecentPropertyAddress = static_cast<uint8*>(DynamicallyTypedValue.GetDataPointer());
	if (RESULT_PARAM)
	{
		static_cast<FReferencePropertyValue*>(RESULT_PARAM)->InitBoxData(BoxReference, Property);
	}
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execEqual)
{
	using UE::Verse::FRuntimeType;
	Stack.MostRecentProperty = nullptr;
	P_GET_PROPERTY_REF(FVerseDynamicProperty, Left);
	FVerseDynamicProperty* LeftProperty = CastField<FVerseDynamicProperty>(Stack.MostRecentProperty);
	P_GET_PROPERTY_REF(FVerseDynamicProperty, Right);
	P_FINISH;
	if (Stack.bAbortingExecution || !RESULT_PARAM)
	{
		return;
	}
	check(LeftProperty);
	FOptionalPropertyLayout ResultLayout(LeftProperty);
	if (static_cast<const UE::Verse::FRuntimeType&>(Left.GetType()).AreEquivalent(Left.GetDataPointer(), static_cast<const FRuntimeType&>(Right.GetType()), Right.GetDataPointer()))
	{
		UE::FDynamicallyTypedValue* Result = static_cast<UE::FDynamicallyTypedValue*>(ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM));
		*Result = Left;
	}
	else
	{
		ResultLayout.MarkUnset(RESULT_PARAM);
	}
}

DEFINE_FUNCTION(UVerseDynamicallyTypedValueLibrary::execNotEqual)
{
	using UE::Verse::FRuntimeType;
	Stack.MostRecentProperty = nullptr;
	P_GET_PROPERTY_REF(FVerseDynamicProperty, Left);
	FVerseDynamicProperty* LeftProperty = CastField<FVerseDynamicProperty>(Stack.MostRecentProperty);
	P_GET_PROPERTY_REF(FVerseDynamicProperty, Right);
	P_FINISH;
	if (Stack.bAbortingExecution || !RESULT_PARAM)
	{
		return;
	}
	check(LeftProperty);
	FOptionalPropertyLayout ResultLayout(LeftProperty);
	if (!static_cast<const FRuntimeType&>(Left.GetType()).AreEquivalent(Left.GetDataPointer(), static_cast<const FRuntimeType&>(Right.GetType()), Right.GetDataPointer()))
	{
		UE::FDynamicallyTypedValue* Result = static_cast<UE::FDynamicallyTypedValue*>(ResultLayout.MarkSetAndGetInitializedValuePointerToReplace(RESULT_PARAM));
		*Result = Left;
	}
	else
	{
		ResultLayout.MarkUnset(RESULT_PARAM);
	}
}
#endif
