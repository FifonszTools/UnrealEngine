// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Object.h"

#include "VerseDynamicallyTypedValueLibrary.generated.h"

#if WITH_VERSE_BPVM

UCLASS()
class UVerseDynamicallyTypedValueLibrary : public UObject
{
	GENERATED_BODY()

public:

	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeDynamic();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeLogic();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeFloat();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeChar8();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeChar32();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeInt64();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeRational();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeString();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeName();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeClass();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeObject();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeFunction();
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeArray(/*UE::Verse::FRuntimeType* */int ElementType);
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeMap(/*UE::Verse::FRuntimeType* */int KeyType, /*UE::Verse::FRuntimeType* */int ValueType);
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeOption(/*UE::Verse::FRuntimeType* */int ValueType);
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeReference(/*UE::Verse::FRuntimeType* */int ValueType);
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeTuple(TArray</*UE::Verse::FRuntimeType* */int> ValueType);
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeStruct(UStruct* Struct);
	UFUNCTION(CustomThunk) static void /*UE::Verse::FRuntimeType* */ MakeRuntimeTypeEnum(FName Name);

	UFUNCTION(CustomThunk) static void /*FDynamicallyTypedValue*/ ConvertToDynamicallyTypedValue(/*UE::Verse::FRuntimeType* */int RuntimeType, int Value);
	UFUNCTION(CustomThunk) static void /*T*/ ConvertFromDynamicallyTypedValue(/*UE::Verse::FRuntimeType* */int RuntimeType, /*UE::FDynamicallyTypedValue*/int Value);
	UFUNCTION(CustomThunk) static void /*T**/ DataOfDynamicallyTypedValue(/*UE::Verse::FRuntimeType* */int RuntimeType, /*UE::FDynamicallyTypedValue*/int Value, /*FProperty**/int Property);
	UFUNCTION(CustomThunk) static void /*FReferencePropertyValue*/ RefDataOfDynamicallyTypedValue(/*UE::Verse::FRuntimeType* */int RuntimeType, /*FReferencePropertyValue*/int BoxReference, /*FProperty**/int Property);

	UFUNCTION(CustomThunk) static void /*UE::FDynamicallyTypedValue*/ Equal(/*UE::FDynamicallyTypedValue*/int Left, /*UE::FDynamicallyTypedValue*/int Right);
	UFUNCTION(CustomThunk) static void /*UE::FDynamicallyTypedValue*/ NotEqual(/*UE::FDynamicallyTypedValue*/int Left, /*UE::FDynamicallyTypedValue*/int Right);

	DECLARE_FUNCTION(execMakeRuntimeTypeDynamic);
	DECLARE_FUNCTION(execMakeRuntimeTypeLogic);
	DECLARE_FUNCTION(execMakeRuntimeTypeFloat);
	DECLARE_FUNCTION(execMakeRuntimeTypeChar8);
	DECLARE_FUNCTION(execMakeRuntimeTypeChar32);
	DECLARE_FUNCTION(execMakeRuntimeTypeInt64);
	DECLARE_FUNCTION(execMakeRuntimeTypeRational);
	DECLARE_FUNCTION(execMakeRuntimeTypeString);
	DECLARE_FUNCTION(execMakeRuntimeTypeName);
	DECLARE_FUNCTION(execMakeRuntimeTypeClass);
	DECLARE_FUNCTION(execMakeRuntimeTypeObject);
	DECLARE_FUNCTION(execMakeRuntimeTypeArray);
	DECLARE_FUNCTION(execMakeRuntimeTypeMap);
	DECLARE_FUNCTION(execMakeRuntimeTypeOption);
	DECLARE_FUNCTION(execMakeRuntimeTypeReference);
	DECLARE_FUNCTION(execMakeRuntimeTypeFunction);
	DECLARE_FUNCTION(execMakeRuntimeTypeTuple);
	DECLARE_FUNCTION(execMakeRuntimeTypeStruct);
	DECLARE_FUNCTION(execMakeRuntimeTypeEnum);

	DECLARE_FUNCTION(execConvertToDynamicallyTypedValue);
	DECLARE_FUNCTION(execConvertFromDynamicallyTypedValue);
	DECLARE_FUNCTION(execDataOfDynamicallyTypedValue);
	DECLARE_FUNCTION(execRefDataOfDynamicallyTypedValue);

	DECLARE_FUNCTION(execEqual);
	DECLARE_FUNCTION(execNotEqual);
};

#endif // WITH_VERSE_BPVM
