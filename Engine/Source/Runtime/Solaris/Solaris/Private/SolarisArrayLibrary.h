// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Object.h"

#include "SolarisArrayLibrary.generated.h"

class UFunction;

// This type is used as a stand-in for unknown element types in the below CustomThunk signatures.
// The signatures of these generic CustomThunk functions aren't used in the compiled code, and are
// only written here for the benefit of the reader.
USTRUCT()
struct FGenericElementType
{
	GENERATED_BODY()
};

UCLASS()
class USolarisArrayLibrary : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CustomThunk) static int64 Add(const TArray<FGenericElementType>& array, const FGenericElementType& new_item);
	UFUNCTION(CustomThunk) static int64 Length(const TArray<FGenericElementType>& array);
	UFUNCTION(CustomThunk) static void Move(const TArray<FGenericElementType>& Target, const TArray<FGenericElementType>& Source);
	UFUNCTION(CustomThunk) static TArray<FGenericElementType> Concat(const TArray<FGenericElementType>& Lhs, const TArray<FGenericElementType>& Rhs);
	UFUNCTION(CustomThunk) static TArray<FGenericElementType> ConcatEquals(TArray<FGenericElementType>& Lhs, const TArray<FGenericElementType>& Rhs);
	UFUNCTION(CustomThunk) static /*TOptional<FGenericElementType>*/ void Call(const TArray<FGenericElementType>& Array, int64 Index);
	UFUNCTION(CustomThunk) static /*FGenericElementType*/ void UnsafeCall(const TArray<FGenericElementType>& Array, int64 Index);
	UFUNCTION(CustomThunk) static /*FReferenceProperty*/ void RefCall(const TArray<FGenericElementType>& Array, int64 Index);

	DECLARE_FUNCTION(execAdd);
	DECLARE_FUNCTION(execLength);
	DECLARE_FUNCTION(execCall);
	DECLARE_FUNCTION(execUnsafeCall);
	DECLARE_FUNCTION(execRefCall);
	DECLARE_FUNCTION(execMove);
	DECLARE_FUNCTION(execConcat);
	DECLARE_FUNCTION(execConcatEquals);

private:

	static void Internal_Empty(void* TargetArray, const FArrayProperty* ArrayProp);
	static int64 Internal_Add(void* TargetArray, const FArrayProperty* ArrayProp, const void* NewItem);
	static int64 Internal_Length(const void* TargetArray, const FArrayProperty* ArrayProp);
	static void Internal_Move(void* TargetArray, const void* SourceArray, const FArrayProperty* TargetProp);
	static void Internal_Copy(void* TargetArray, const void* SourceArray, const FArrayProperty* TargetProp);
	static void Internal_Concat(void* TargetArray, const void* LhsArray, const FArrayProperty* LhsProp, const void* RhsArray, const FArrayProperty* RhsProp);
};

