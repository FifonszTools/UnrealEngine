// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseValue.h"

#if !WITH_VERSE_VM_LAYOUT
#include "CoreMinimal.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/UnrealType.h"

bool operator==(const FVerseValue& Lhs, const FVerseValue& Rhs)
{
	using namespace UE::Verse;
	FRuntimeTypeDynamic& Type = FRuntimeTypeDynamic::Get();
	return Type.AreEquivalent(&Lhs.Value, Type, &Rhs.Value);
}

namespace
{
DEFINE_LOG_CATEGORY_STATIC(LogVerseDynamicallyTypedValue, Display, All);
}

FVerseValue FVerseValue::MakeFromProperty(FProperty* Property, const void* Data)
{
	using namespace UE::Verse;
	UE::FDynamicallyTypedValueType* RuntimeType = nullptr;
	if (FVerseDynamicProperty* DynamicProperty = CastField<FVerseDynamicProperty>(Property))
	{
		const UE::FDynamicallyTypedValue* Value = static_cast<const UE::FDynamicallyTypedValue*>(Data);
		RuntimeType = &Value->GetType();
		Data = Value->GetDataPointer();
	}
	else
	{
		RuntimeType = &GetRuntimeTypeFromProperty(Property);
	}
	FVerseValue Result{FVerseValue::EConstruct::UninitializedValue};
	Result.Value.InitializeAsType(*RuntimeType);
	RuntimeType->InitializeValueFromCopy(Result.Value.GetDataPointer(), Data);
	return Result;
}

FVerseFunction FVerseValue::AsFunctionChecked() const
{
	return AsChecked<FVerseFunction>();
}

bool FVerseValue::IsUObject() const
{
	return Is<TObjectPtr<UObject>>();
}

TNonNullPtr<UObject> FVerseValue::AsUObjectChecked() const
{
	checkf(&Value.GetType() == &UE::Verse::FRuntimeTypeObject::Get()
		|| &Value.GetType() == &UE::Verse::FRuntimeTypeClass::Get(),
		TEXT("Called AsObjectChecked on non-object FDynamicallyTypedValue %s"),
		*WriteToString<64>(GetDiagnosticString()));
	return *BitCast<const TNonNullPtr<UObject>*>(Value.GetDataPointer());
}
#endif
